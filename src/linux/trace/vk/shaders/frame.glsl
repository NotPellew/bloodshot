// Mirrors packet_layout.h. Only the tile changes between submissions.
layout(constant_id=0) const bool hasMaps=false;
layout(constant_id=1) const bool hasGloss=false;
layout(constant_id=2) const bool hasGlass=false;
layout(constant_id=3) const bool hasCoat=false;
layout(constant_id=4) const bool hasSun=false;
layout(constant_id=5) const bool hasAlpha=false;
layout(constant_id=6) const bool hasFog=false;
layout(constant_id=7) const bool clearShadows=false;
layout(constant_id=8) const bool hasPaint=false;
layout(constant_id=9) const bool hasShutter=false;

#include "camera.glsl"

struct Object {
    vec4 x,y,z,offset,base,emit,medium,finish,optic,detail,maps,pbr,coat,film;
    vec4 closeX,closeY,closeZ,closeOffset,cone,lamp,media,scatter;
    vec4 fuzz,surface,aux_maps,spec_tint,nx,ny,nz;
    uint mesh,mask,span,light;
};
struct Vertex { vec4 a,b; };
layout(std430,binding=1) readonly buffer Instances { Object objects[]; };
layout(std430,binding=2) readonly buffer Indices { uint indices[]; };
layout(std430,binding=3) readonly buffer Vertices { Vertex vertices[]; };
layout(std430,binding=4) readonly buffer Metadata { vec4 metadata[]; };
layout(std430,binding=5) readonly buffer Tables { uint net[65536]; vec2 energy[]; } tables;
layout(std430,binding=6) buffer OutputPixels { Pixel pixels[]; };
layout(std430,binding=7) readonly buffer Backdrop { vec4 aux[]; };
layout(binding=8) uniform accelerationStructureEXT scene;
layout(binding=9) uniform sampler2D atlas;
layout(push_constant) uniform Tile { uint origin,rows,first,end; } tile;

const float pi=3.141592653589793,tau=2.*pi,far=1.e30;
struct Ray { vec3 o,d; };
struct Hit { float t; vec2 uv; uint id,tri; };
struct Net { uint seed,index; };
struct Surface {
    mat3 axes,coatAxes;
    vec3 point,geometric,base,emission;
    float rough,coatRough,metal,ao,footprint;
    bool front;
    float err; // how far rounding may put the point off its triangle
};
vec3 unit(vec3 x) { return x*inversesqrt(max(1.e-32,dot(x,x))); }
mat3 basis(vec3 z) {
    vec3 x=unit(abs(z.y)<.99 ? vec3(z.z,0,-z.x) : vec3(0,z.z,-z.y));
    return mat3(x,cross(z,x),z);
}
vec3 offset(vec3 p,vec3 n) {
    ivec3 delta=ivec3(256.*n);
    vec3 bumped=intBitsToFloat(floatBitsToInt(p)+mix(delta,-delta,lessThan(p,vec3(0))));
    return mix(bumped,p+n/65536.,lessThan(abs(p),vec3(.03125)));
}
// Start past a large triangle's own rounding, as pt_offset does.
vec3 offset(Surface s,vec3 n) {
    vec3 q=offset(s.point,n);
    return dot(q-s.point,n)>=s.err ? q : offset(s.point+n*s.err,n);
}
float dielectric(float ci,float eta,float ct) {
    if (ct<=0.) return 1.;
    return .5*(sq((eta*ci-ct)/(eta*ci+ct))+sq((eta*ct-ci)/(eta*ct+ci)));
}
uint hash32(uint x) {
    x=(x^(x>>16))*0x7feb352du;
    x=(x^(x>>15))*0x846ca68bu;
    return x^(x>>16);
}
float number(uint x) { return (float(x>>9)+.5)/8388608.; }
float draw(Net n,uint axis) {
    uint k=n.seed+axis;
    if ((cam.mode&4u)!=0u || axis>=96u) return number(hash32(k+0x9e3779b9u*n.index));
    k=hash32(k);
    uint x=(tables.net[64u*n.index+axis/2u]>>(16u*(axis&1u)))&65535u;
    x^=x*0x3d20adeau;
    x=(x+k)*((k>>16)|1u);
    x^=x*0x05526c56u;
    x^=x*0x53a22864u;
    return number(bitfieldReverse(x));
}
vec2 disk(float a,float b) { return vec2(cos(tau*a),sin(tau*a))*sqrt(b); }
#include "motion.glsl"
vec3 pinhole(Lens l,vec2 p) {
    vec2 uv=(p*2.-vec2(cam.size))*vec2(1,-1)*l.slope/float(cam.size.y);
    return l.axes*vec3(uv,1);
}
Ray primary(Lens l,vec2 p,Net n) {
    vec3 d=pinhole(l,p+vec2(draw(n,0u),draw(n,1u)));
    if (l.radius<=0.) return Ray(l.eye,unit(d));
    float a=draw(n,2u),b=draw(n,3u),blades=cam.bank.z;
    vec2 q=disk(a,b);
    if (blades>=3.) {
        float k=a*blades,r=floor(k)/blades+cam.bank.w/360.;
        q=mix(disk(r,1.),disk(r+1./blades,1.),fract(k))*sqrt(b);
    }
    vec3 delta=(l.axes[0]*q.x+l.axes[1]*q.y)*l.radius;
    return Ray(l.eye+delta,unit(d*l.focus-delta));
}
