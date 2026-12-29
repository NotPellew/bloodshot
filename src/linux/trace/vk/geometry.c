// Local triangle indices and positions stay in mesh space. Changing a pose
// or a visibility set only changes the instance record in the next TLAS.
#include "internal.h"

static void destroy(Vulkan *v,Accel *a) {
  if (a->handle) v->fn.DestroyAccelerationStructureKHR(v->device,a->handle,NULL);
  bs_vk_free(v,&a->storage);
  *a=(Accel){0};
}

static void drop(Vulkan *v,Bottom *m) {
  destroy(v,&m->solo);
  destroy(v,&m->tree);
}

void bs_vk_free_geometry(Vulkan *v) {
  Geometry *g=&v->geo;
  destroy(v,&g->top);
  destroy(v,&g->box);
  for (unsigned i=0;i<g->count;i++) drop(v,g->meshes+i);
  free(g->meshes);
  bs_vk_free(v,&g->vertices);
  bs_vk_free(v,&g->indices);
  bs_vk_free(v,&g->vertexCopy);
  bs_vk_free(v,&g->indexCopy);
  bs_vk_free(v,&g->scratch);
  bs_vk_free(v,&g->instances);
  *g=(Geometry){0};
}

static const char *upload(Vulkan *v,Buffer *src,Buffer *dst,const void *p,size_t first,size_t end) {
  BS_CHECK(bs_vk_buffer(v,src,end,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,true));
  BS_CHECK(bs_vk_buffer(v,dst,end,BS_INPUT|BS_ADDRESS|BS_STORAGE|VK_BUFFER_USAGE_TRANSFER_DST_BIT,false));
  memcpy((char *)src->host+first,(const char *)p+first,end-first);
  VkBufferCopy copy={first,first,end-first};
  v->fn.CmdCopyBuffer(v->cmd,src->handle,dst->handle,1,&copy);
  return NULL;
}

static const char *bank(Vulkan *v,const Bank *b,uint64_t owner) {
  Geometry *g=&v->geo;
  unsigned n=b->ns/4;
  if (g->owner!=owner) bs_vk_free_geometry(v);
  if (g->count!=n) {
    Bottom *meshes=calloc(n,sizeof *meshes);
    if (!meshes) return "Vulkan mesh table allocation failed";
    for (unsigned i=n;i<g->count;i++) drop(v,g->meshes+i);
    if (g->count) memcpy(meshes,g->meshes,(g->count<n ? g->count : n)*sizeof *meshes);
    free(g->meshes);
    g->meshes=meshes;
    g->count=n;
    g->owner=owner;
  }
  if (g->version==b->version) return NULL;
  // A sampled suffix can change independently. On arbitrary edits compare
  // against our staging copies before replacing them, so a changed mesh
  // never evicts a different mesh whose geometry is still byte-identical.
  bool all=g->version<b->prefix;
  for (unsigned i=all ? 0 : n-1;i<n;i++) {
    Bottom *m=g->meshes+i;
    Span s=b->meshes[i].span;
    if (m->tree.handle && (!all || memcmp(&s,&m->span,sizeof s) ||
        memcmp((float *)g->vertexCopy.host+8ull*s.start,b->vertices+8ull*s.start,32ull*(s.count&CountMask)) ||
        memcmp((uint32_t *)g->indexCopy.host+s.index,b->indices+s.index,4ull*s.length)))
      drop(v,m);
    m->span=s;
  }
  if (all) BS_CHECK(upload(v,&g->indexCopy,&g->indices,b->indices,0,4ull*b->ni));
  size_t first=all ? 0 : 32ull*g->meshes[n-1].span.start;
  BS_CHECK(upload(v,&g->vertexCopy,&g->vertices,b->vertices,first,4ull*b->packed_nv));
  bs_vk_barrier(v,BS_TRANSFER,VK_ACCESS_TRANSFER_WRITE_BIT,BS_BUILD|BS_COMPUTE,VK_ACCESS_SHADER_READ_BIT);
  g->version=b->version;
  return NULL;
}

typedef struct {
  VkAccelerationStructureGeometryKHR shape;
  VkAccelerationStructureBuildGeometryInfoKHR info;
  VkAccelerationStructureBuildRangeInfoKHR range;
} Build;

static VkAccelerationStructureGeometryKHR triangles(const Geometry *g,Span s) {
  return (VkAccelerationStructureGeometryKHR){.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
    .geometryType=VK_GEOMETRY_TYPE_TRIANGLES_KHR,.flags=VK_GEOMETRY_OPAQUE_BIT_KHR,
    .geometry.triangles={
      .sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR,
      .vertexFormat=VK_FORMAT_R32G32B32_SFLOAT,.vertexData.deviceAddress=g->vertices.address+32ull*s.start,
      .vertexStride=32,.maxVertex=(s.count&CountMask)-1,
      .indexType=VK_INDEX_TYPE_UINT32,.indexData.deviceAddress=g->indices.address+4ull*s.index}};
}
static VkAccelerationStructureGeometryKHR unit_box(VkDeviceAddress at) {
  return (VkAccelerationStructureGeometryKHR){.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
    .geometryType=VK_GEOMETRY_TYPE_AABBS_KHR,
    .geometry.aabbs={.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_AABBS_DATA_KHR,
      .data.deviceAddress=at,.stride=sizeof(VkAabbPositionsKHR)}};
}
static VkAccelerationStructureGeometryKHR instances(VkDeviceAddress at) {
  return (VkAccelerationStructureGeometryKHR){.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR,
    .geometryType=VK_GEOMETRY_TYPE_INSTANCES_KHR,
    .geometry.instances={.sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR,
      .data.deviceAddress=at}};
}

static const char *plan(Vulkan *v,Accel *a,Build *b,VkAccelerationStructureGeometryKHR shape,
                        unsigned count,size_t *scratch) {
  if (count>v->limits.maxPrimitiveCount) return "Vulkan mesh exceeds device primitive count";
  b->shape=shape;
  bool top=shape.geometryType==VK_GEOMETRY_TYPE_INSTANCES_KHR;
  b->info=(VkAccelerationStructureBuildGeometryInfoKHR){
    .sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR,
    .type=top ? VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR : VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR,
    .flags=VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR,
    .mode=VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR,.geometryCount=1,.pGeometries=&b->shape};
  b->range.primitiveCount=count;
  VkAccelerationStructureBuildSizesInfoKHR sizes={
    .sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
  v->fn.GetAccelerationStructureBuildSizesKHR(v->device,VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR,
                                             &b->info,&count,&sizes);
  if (sizes.buildScratchSize>*scratch) *scratch=sizes.buildScratchSize;
  if (a->storage.size<sizes.accelerationStructureSize) {
    destroy(v,a);
    BS_CHECK(bs_vk_buffer(v,&a->storage,sizes.accelerationStructureSize,
                          VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR|BS_ADDRESS,false));
    VkAccelerationStructureCreateInfoKHR create={
      .sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR,.type=b->info.type,
      .buffer=a->storage.handle,.size=a->storage.size};
    VkAccelerationStructureKHR handle=NULL;
    BS_VK(v->fn.CreateAccelerationStructureKHR(v->device,&create,NULL,&handle));
    a->handle=handle;
    VkAccelerationStructureDeviceAddressInfoKHR addr={
      .sType=VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR,.accelerationStructure=handle};
    a->address=v->fn.GetAccelerationStructureDeviceAddressKHR(v->device,&addr);
    if (!a->address) return "Vulkan missing acceleration structure address";
  }
  b->info.dstAccelerationStructure=a->handle;
  return NULL;
}

typedef VkAccelerationStructureInstanceKHR Instance;
static void place(Instance *to,Pose p) {
  for (unsigned k=0;k<3;k++) {
    float *row=to->transform.matrix[k];
    row[0]=p.b.x[k]; row[1]=p.b.y[k]; row[2]=p.b.z[k]; row[3]=p.o[k];
  }
}
// The unit box, stretched over a draw's sweep. Never flat: a moving sheet
// must not slip between the two sides of its own bounds.
static Pose stretch(Box b) {
  V pad=1.e-5f*(b.max-b.min+vmax(vabs(b.min),vabs(b.max)))+rgb(1.e-6f);
  V low=b.min-pad,size=b.max+pad-low;
  return (Pose){{v3(size.x,0,0),v3(0,size.y,0),v3(0,0,size.z)},low};
}

static const char *record(Vulkan *v,const World *w,Build *builds,unsigned *built) {
  Geometry *g=&v->geo;
  // The scene's instances, one for each mesh's own top level, then the unit box.
  size_t solo=w->count,box=(solo+g->count)*sizeof(Instance);
  BS_CHECK(bs_vk_buffer(v,&g->instances,box+sizeof(VkAabbPositionsKHR),BS_INPUT|BS_ADDRESS,true));
  Instance *list=g->instances.host;
  size_t scratch=0;
  unsigned count=0,made=0;
  for (unsigned i=0;i<w->count;i++) {
    const Object *o=w->objects+i;
    if (!o->mask) continue;
    Bottom *m=&g->meshes[o->mesh];
    if (!m->tree.handle) {
      BS_CHECK(plan(v,&m->tree,builds+made,triangles(g,m->span),m->span.length/3,&scratch));
      made++;
      (*built)++;
    }
    Instance instance={.instanceCustomIndex=i,.mask=o->mask,.accelerationStructureReference=m->tree.address,
      .flags=fabsf(o->m.pbr.w)>1 ? VK_GEOMETRY_INSTANCE_FORCE_NO_OPAQUE_BIT_KHR : 0};
    place(&instance,o->open);
    if (o->moves) {
      if (!g->box.handle) {
        VkAabbPositionsKHR unit={0,0,0,1,1,1};
        memcpy((char *)g->instances.host+box,&unit,sizeof unit);
        BS_CHECK(plan(v,&g->box,builds+made,unit_box(g->instances.address+box),1,&scratch));
        made++;
      }
      if (!m->solo.handle) {
        Instance alone={.mask=255,.accelerationStructureReference=m->tree.address};
        place(&alone,(Pose){{v3(1,0,0),v3(0,1,0),v3(0,0,1)},rgb(0)});
        list[solo+o->mesh]=alone;
        BS_CHECK(plan(v,&m->solo,builds+made,
                      instances(g->instances.address+(solo+o->mesh)*sizeof(Instance)),1,&scratch));
        made++;
      }
      instance.accelerationStructureReference=g->box.address;
      instance.flags=0;
      place(&instance,stretch(o->sweep));
    }
    list[count++]=instance;
  }
  BS_CHECK(plan(v,&g->top,builds+made,instances(g->instances.address),count,&scratch));
  // Reuse one aligned scratch range. Each barrier protects both scratch
  // reuse and the read of completed bottom levels by the top-level build.
  size_t align=v->limits.minAccelerationStructureScratchOffsetAlignment;
  BS_CHECK(bs_vk_buffer(v,&g->scratch,scratch+align,BS_STORAGE|BS_ADDRESS,false));
  unsigned triangles=0;
  for (unsigned i=0;i<=made;i++) {
    // Break long cold builds between meshes. The scratch dependency also
    // applies across submissions to this queue.
    if (i && (i%32==0 || triangles>=262144)) {
      BS_CHECK(bs_vk_submit(v));
      BS_CHECK(bs_vk_begin(v));
      triangles=0;
    }
    Build *b=builds+i;
    const VkAccelerationStructureBuildRangeInfoKHR *range=&b->range;
    triangles+=range->primitiveCount;
    b->info.scratchData.deviceAddress=(g->scratch.address+align-1)&~(align-1);
    v->fn.CmdBuildAccelerationStructuresKHR(v->cmd,1,&b->info,&range);
    if (i<made) bs_vk_barrier(v,BS_BUILD,BS_AS_READ|BS_AS_WRITE,BS_BUILD,BS_AS_READ|BS_AS_WRITE);
  }
  bs_vk_barrier(v,BS_BUILD,BS_AS_WRITE,BS_COMPUTE,BS_AS_READ);
  return NULL;
}

const char *bs_vk_geometry(Vulkan *v,const World *w,uint64_t owner,unsigned *built) {
  BS_CHECK(bank(v,w->bank,owner));
  unsigned max=w->count<v->geo.count ? w->count : v->geo.count;
  // Each mesh can need its tree and a top level. The box and the scene follow.
  Build *builds=calloc(2ull*max+2,sizeof *builds);
  if (!builds) return "Vulkan AS plan allocation failed";
  const char *error=record(v,w,builds,built);
  free(builds);
  return error;
}
