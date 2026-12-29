// The à trous filter of ../filter.c, on the device that traced the frame.
// Only finished light crosses the bus, not the samples and guides behind it.
#include "internal.h"

static const uint32_t code[]={
#include "filter.spv.inc"
};

enum { FilterBuffers=6 };
typedef struct { uint32_t origin,rows,index,last; } Pass;
static_assert(sizeof(Pass)==16);

static const char *initialize(Vulkan *v) {
  Denoiser *d=&v->denoiser;
  VkDescriptorSetLayoutBinding bindings[FilterBuffers]={0};
  for (unsigned i=0;i<FilterBuffers;i++)
    bindings[i]=(VkDescriptorSetLayoutBinding){.binding=i,.descriptorCount=1,
      .descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.stageFlags=VK_SHADER_STAGE_COMPUTE_BIT};
  VkDescriptorSetLayoutCreateInfo set={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
                                      .bindingCount=FilterBuffers,.pBindings=bindings};
  BS_VK(v->fn.CreateDescriptorSetLayout(v->device,&set,NULL,&d->bindings));
  VkDescriptorPoolSize size={VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,2*FilterBuffers};
  VkDescriptorPoolCreateInfo pool={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
                                  .maxSets=2,.poolSizeCount=1,.pPoolSizes=&size};
  BS_VK(v->fn.CreateDescriptorPool(v->device,&pool,NULL,&d->descriptors));
  VkDescriptorSetLayout both[2]={d->bindings,d->bindings};
  VkDescriptorSetAllocateInfo desc={.sType=VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
    .descriptorPool=d->descriptors,.descriptorSetCount=2,.pSetLayouts=both};
  BS_VK(v->fn.AllocateDescriptorSets(v->device,&desc,d->sets));
  VkPushConstantRange range={VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof(Pass)};
  VkPipelineLayoutCreateInfo layout={.sType=VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
    .setLayoutCount=1,.pSetLayouts=&d->bindings,.pushConstantRangeCount=1,.pPushConstantRanges=&range};
  BS_VK(v->fn.CreatePipelineLayout(v->device,&layout,NULL,&d->layout));
  VkShaderModuleCreateInfo module={.sType=VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
                                   .codeSize=sizeof code,.pCode=code};
  BS_VK(v->fn.CreateShaderModule(v->device,&module,NULL,&d->shader));
  VkSpecializationMapEntry field={0,0,4};
  for (uint32_t gather=0;gather<2;gather++) {
    VkSpecializationInfo spec={1,&field,sizeof gather,&gather};
    VkComputePipelineCreateInfo compute={.sType=VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
      .stage={.sType=VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,.stage=VK_SHADER_STAGE_COMPUTE_BIT,
              .module=d->shader,.pName="main",.pSpecializationInfo=&spec},.layout=d->layout};
    BS_VK(v->fn.CreateComputePipelines(v->device,v->cache,1,&compute,NULL,gather ? &d->gather : &d->smooth));
  }
  bs_vk_save(v);
  return NULL;
}

// Allocate and bind before the frame's first dispatch, while the device is idle.
const char *bs_vk_filter_begin(Vulkan *v,size_t pixels) {
  Denoiser *d=&v->denoiser;
  if (!d->gather) BS_CHECK(initialize(v));
  BS_CHECK(bs_vk_buffer(v,&d->guides,pixels*sizeof(V4)*3,BS_STORAGE,false));
  for (unsigned i=0;i<2;i++)
    BS_CHECK(bs_vk_buffer(v,d->light+i,pixels*sizeof(V4)*2,BS_STORAGE|VK_BUFFER_USAGE_TRANSFER_SRC_BIT,false));
  BS_CHECK(bs_vk_buffer(v,&d->status,4,BS_STORAGE,true));
  memset(d->status.host,0,4);
  // Set i reads light[i] and writes the other.
  for (unsigned i=0;i<2;i++) {
    const Buffer *order[FilterBuffers]={&v->camera,&v->pixels,&d->guides,d->light+i,d->light+!i,&d->status};
    VkDescriptorBufferInfo info[FilterBuffers];
    VkWriteDescriptorSet writes[FilterBuffers];
    for (unsigned j=0;j<FilterBuffers;j++) {
      info[j]=(VkDescriptorBufferInfo){order[j]->handle,0,order[j]->size};
      writes[j]=(VkWriteDescriptorSet){.sType=VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,.dstSet=d->sets[i],
        .dstBinding=j,.descriptorCount=1,.descriptorType=VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,.pBufferInfo=info+j};
    }
    v->fn.UpdateDescriptorSets(v->device,FilterBuffers,writes,0,NULL);
  }
  return NULL;
}

// One submission per pass: a large plate must not hold the queue for long.
static const char *dispatch(Vulkan *v,const Exposure *e,VkPipeline pipeline,unsigned set,Pass pass) {
  Denoiser *d=&v->denoiser;
  BS_CHECK(bs_vk_begin(v));
  bs_vk_barrier(v,BS_COMPUTE,VK_ACCESS_SHADER_WRITE_BIT,BS_COMPUTE,
                VK_ACCESS_SHADER_READ_BIT|VK_ACCESS_SHADER_WRITE_BIT);
  v->fn.CmdBindPipeline(v->cmd,VK_PIPELINE_BIND_POINT_COMPUTE,pipeline);
  v->fn.CmdBindDescriptorSets(v->cmd,VK_PIPELINE_BIND_POINT_COMPUTE,d->layout,0,1,&d->sets[set],0,NULL);
  for (unsigned most=65535*8; pass.origin<e->height; pass.origin+=most) {
    pass.rows=e->height-pass.origin<most ? e->height-pass.origin : most;
    v->fn.CmdPushConstants(v->cmd,d->layout,VK_SHADER_STAGE_COMPUTE_BIT,0,sizeof pass,&pass);
    v->fn.CmdDispatch(v->cmd,(e->width+7)/8,(pass.rows+7)/8,1);
  }
  if (pass.last) {
    bs_vk_barrier(v,BS_COMPUTE,VK_ACCESS_SHADER_WRITE_BIT,BS_TRANSFER|VK_PIPELINE_STAGE_HOST_BIT,
                  VK_ACCESS_TRANSFER_READ_BIT|VK_ACCESS_HOST_READ_BIT);
    VkBufferCopy copy={0,0,(size_t)e->width*e->height*sizeof(V4)};
    v->fn.CmdCopyBuffer(v->cmd,d->light[!set].handle,v->read.handle,1,&copy);
    bs_vk_barrier(v,BS_TRANSFER,VK_ACCESS_TRANSFER_WRITE_BIT,VK_PIPELINE_STAGE_HOST_BIT,VK_ACCESS_HOST_READ_BIT);
  }
  return bs_vk_submit(v);
}

const char *bs_vk_filter(Vulkan *v,const Exposure *e) {
  Denoiser *d=&v->denoiser;
  unsigned passes=e->world->c[BS_CAM_DENOISE_PASSES];
  BS_CHECK(dispatch(v,e,d->gather,1,(Pass){0}));
  for (unsigned i=0;i<passes;i++)
    BS_CHECK(dispatch(v,e,d->smooth,i%2,(Pass){.index=i,.last=i+1==passes}));
  return NULL;
}

void bs_vk_free_filter(Vulkan *v) {
  Denoiser *d=&v->denoiser;
  if (d->gather) v->fn.DestroyPipeline(v->device,d->gather,NULL);
  if (d->smooth) v->fn.DestroyPipeline(v->device,d->smooth,NULL);
  if (d->shader) v->fn.DestroyShaderModule(v->device,d->shader,NULL);
  if (d->layout) v->fn.DestroyPipelineLayout(v->device,d->layout,NULL);
  if (d->descriptors) v->fn.DestroyDescriptorPool(v->device,d->descriptors,NULL);
  if (d->bindings) v->fn.DestroyDescriptorSetLayout(v->device,d->bindings,NULL);
  bs_vk_free(v,&d->guides);
  bs_vk_free(v,d->light);
  bs_vk_free(v,d->light+1);
  bs_vk_free(v,&d->status);
}
