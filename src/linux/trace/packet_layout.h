#pragma once
#include "transport.h"

// Shared by film.wgsl.inc and vk/shaders/frame.glsl. wgpu selects chunks
// by aligned uniform offset. Vulkan overrides the tile via push constants.
typedef struct {
  float camera[CameraWords];
  uint32_t width,height,top,lights,origin,rows,first,end,sky,align,sw,sh,mode;
  float env_p;
  uint32_t backdrop,di_base,di_origin,di_rows,di_fields,cells,iteration,panes;
  uint32_t stellar,draws,orbit,count,coal,clusters;
  V4 domain;
  float map_pitch;
  uint32_t pilots,mists;
  float contact_range,contact_loss;
  float fog_sun_inscatter,fog_anisotropy,fog_pad;
  V4 fog0,fog1;
} Batch;
typedef struct {
  Material m;
  V4 nx,ny,nz;
  uint32_t mesh,mask,span,light;
} DrawPacket;
typedef struct {
  V4 total,normal_z,tint_rough;
  uint32_t id,samples;
  float second,third;
  V4 worst,next;
} Pixel;
static_assert(sizeof(Batch)==512 && offsetof(Batch,sw)==360 && offsetof(Batch,backdrop)==376 && offsetof(Batch,domain)==432 && offsetof(Batch,fog0)==480);
static_assert(sizeof(DrawPacket)==4*DrawWords+64 && sizeof(DrawPacket)==480 && sizeof(Pixel)==96);
static inline bool pt_ext_active(const BsMatExt *ext,bool visible) {
  // pt_mediums_attach clears mask on optically inactive ior==1 null-medium boxes
  // so they can stay on the GPU; guard any still-visible medium_id defensively.
  return ext && (ext->present_bits || ext->matte_group || ext->weather_flags ||
                 (visible && ext->medium_id) ||
                 ext->triplanar_scale!=0.f || ext->dielectric_priority ||
                 ext->weave_warp || ext->weft_finish || ext->weft_anisotropy!=0.f ||
                 ext->specular_aa!=0.f || ext->sheer || ext->fiber_tt || ext->fiber_tint);
}
