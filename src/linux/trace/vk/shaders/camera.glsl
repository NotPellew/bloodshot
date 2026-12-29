// The packet every kernel reads, and the pixels the tracer leaves behind.
// Mirrors packet_layout.h.
struct Pixel {
    vec4 total,normalZ,tintRough;
    uint id,samples;
    float second,third;
    vec4 worst,next;
};
layout(std430,binding=0) readonly buffer Camera {
    vec4 eye,aim,sky,quality,limits,tuning,dome,air,dust,env,reuse;
    vec4 closeEye,closeAim,shutter,lattice,probes,history,bank,box,extent;
    uvec2 size;
    uint top,lights,origin,rows,first,end,skyOffset;
    uvec2 skySize;
    uint mode;
    float envP;
    uint backdrop,diBase,diOrigin,diRows,diFields,cells,iteration,panes;
    uint stellar,draws,orbit,count,coal,clusters;
    vec4 domain;
    float mapPitch;
    uint pilots,mists;
    float contactRange,contactLoss,fogSunInscatter,fogAnisotropy,fogPad;
    vec4 fog0,fog1;
} cam;
const uint none=0xffffffffu;
float peak(vec3 v) { return max(v.x,max(v.y,v.z)); }
float sq(float x) { return x*x; }
float luma(vec3 v) { return dot(v,vec3(.2126,.7152,.0722)); }
float saturate(float x) { return clamp(x,0.,1.); }
vec3 saturate(vec3 x) { return clamp(x,0.,1.); }
