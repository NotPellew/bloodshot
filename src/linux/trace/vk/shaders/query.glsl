// TLAS custom index = draw, primitive index = local triangle. Opaque
// instances stay on the fixed-function path. Cutouts, moving instances and
// a light's own housing need candidate inspection. So does a false hit.
uint coverageSeed;
bool skippedCaster=false; // A shadow ray hit an ignored casing and went on.
uvec3 corners(uint id,uint tri) {
    uint i=objects[id].mesh+3u*tri;
    return objects[id].span+uvec3(indices[i],indices[i+1u],indices[i+2u]);
}
// Rounding can make a driver report the flat surface a ray just left, or its
// coplanar neighbour. Such a hit does not rise from that surface with the ray.
struct Origin { uint id; vec3 point,normal; };
Origin left=Origin(none,vec3(0),vec3(0));
bool inspect=false;
bool rounding(uint id,uint tri,vec2 uv,float t,Ray r) {
    if (id!=left.id) return false;
    Object m=objects[id];
    pose(m);
    uvec3 ix=corners(id,tri);
    vec3 local=(1.-uv.x-uv.y)*vertices[ix.x].a.xyz+uv.x*vertices[ix.y].a.xyz+uv.y*vertices[ix.z].a.xyz;
    vec3 at=m.offset.xyz+mat3(m.x.xyz,m.y.xyz,m.z.xyz)*local;
    vec3 up=left.normal*sign(dot(left.normal,r.o-left.point));
    return dot(up,r.d)>0. && dot(up,at-left.point)<.5*dot(up,r.o+t*r.d-left.point);
}
bool covered(uint id,uint tri,vec2 q,Ray r) {
    Object m=objects[id];
    float bindingId=abs(m.pbr.w)-1.;
    if (!hasAlpha || bindingId==0.) return true;
    uvec3 ix=corners(id,tri);
    vec2 st=vertices[ix.x].b.zw;
    st+=(vertices[ix.y].b.zw-st)*q.x+(vertices[ix.z].b.zw-st)*q.y;
    vec2 uv=st*vec2(1,-1)*m.maps.w+vec2(0,1);
    float alpha=clamp(textureMap(bindingId,false,uv,0.).r,0.,1.);
    if (hasPaint && (m.mask&0x40000000u)!=0u) {
        uvec3 p=ix+(m.mask&0x1fffffffu);
        vec3 a=vec3(vertices[p.x].b.w,vertices[p.y].b.w,vertices[p.z].b.w);
        a=mix(vec3(1),a-2.,greaterThanEqual(a,vec3(2)));
        alpha*=clamp(a.x+q.x*(a.y-a.x)+q.y*(a.z-a.x),0.,1.);
    }
    if (m.optic.w>0.) return alpha>=m.optic.w;
    // Independent layers, invariant to traversal order. A probe and the
    // continuation of the same reflected ray must see the same coverage.
    uvec3 a=floatBitsToUint(r.o),b=floatBitsToUint(r.d);
    uint key=hash32(coverageSeed^id);
    key=hash32((key+tri)^a.x^hash32(b.x));
    key=hash32((key+a.y)^b.y);
    return alpha>number(hash32((key+a.z)^b.z));
}
// A moving draw enters the scene as a box around its whole sweep. Trace its own
// mesh where it is right now. The packet carries that structure's address in
// sixteen-bit parts, in the slots of the fixed dual a moving draw cannot have.
// A caster the light ignores ends here, so its false hits cannot wait for a second look.
Hit traceMoving(uint id,Ray r,float start,float end,bool ignored,bool anyHit) {
    Object m=objects[id];
    uvec4 k=uvec4(m.nx.xyz,m.ny.x);
    pose(m);
    mat3 dual=mat3(m.nx.xyz,m.ny.xyz,m.nz.xyz);
    uint flags=inspect || (ignored && id==left.id) || abs(m.pbr.w)>1. ? gl_RayFlagsNoOpaqueEXT : gl_RayFlagsOpaqueEXT;
    if (anyHit || ignored) flags|=gl_RayFlagsTerminateOnFirstHitEXT;
    rayQueryEXT query;
    rayQueryInitializeEXT(query,accelerationStructureEXT(k.xz|(k.yw<<16u)),flags,255u,
                          (r.o-m.offset.xyz)*dual,start,r.d*dual,end);
    while (rayQueryProceedEXT(query)) {
        uint tri=rayQueryGetIntersectionPrimitiveIndexEXT(query,false);
        vec2 uv=rayQueryGetIntersectionBarycentricsEXT(query,false);
        if (!rounding(id,tri,uv,rayQueryGetIntersectionTEXT(query,false),r) && covered(id,tri,uv,r))
            rayQueryConfirmIntersectionEXT(query);
    }
    if (rayQueryGetIntersectionTypeEXT(query,true)==gl_RayQueryCommittedIntersectionNoneEXT)
        return Hit(end,vec2(0),none,none);
    return Hit(rayQueryGetIntersectionTEXT(query,true),rayQueryGetIntersectionBarycentricsEXT(query,true),
               id,rayQueryGetIntersectionPrimitiveIndexEXT(query,true));
}
Hit traceRay(Ray r,uint mask,float start,float end,uint skip,bool anyHit) {
    start=max(start,1.e-30);
    if (!(end>start)) return Hit(end,vec2(0),none,none);
    rayQueryEXT query;
    uint flags=anyHit ? gl_RayFlagsTerminateOnFirstHitEXT : 0u;
    if (skip!=0u || inspect) flags|=gl_RayFlagsNoOpaqueEXT;
    rayQueryInitializeEXT(query,scene,flags,mask,r.o,start,r.d,end);
    Hit moving=Hit(end,vec2(0),none,none);
    while (rayQueryProceedEXT(query)) {
        uint id=rayQueryGetIntersectionInstanceCustomIndexEXT(query,false);
        bool ignored=skip!=0u && objects[id].finish.w==0. && ((uint(objects[id].offset.w)>>1)&255u)==skip;
        if (hasShutter && rayQueryGetIntersectionTypeEXT(query,false)==gl_RayQueryCandidateIntersectionAABBEXT) {
            float nearest=rayQueryGetIntersectionTypeEXT(query,true)==gl_RayQueryCommittedIntersectionNoneEXT ?
                end : rayQueryGetIntersectionTEXT(query,true);
            Hit h=traceMoving(id,r,start,nearest,ignored,anyHit);
            if (h.id==none) continue;
            if (ignored) skippedCaster=true;
            else { moving=h; rayQueryGenerateIntersectionEXT(query,h.t); }
            continue;
        }
        uint tri=rayQueryGetIntersectionPrimitiveIndexEXT(query,false);
        vec2 uv=rayQueryGetIntersectionBarycentricsEXT(query,false);
        if (!rounding(id,tri,uv,rayQueryGetIntersectionTEXT(query,false),r) && covered(id,tri,uv,r)) {
            if (ignored) skippedCaster=true;
            else rayQueryConfirmIntersectionEXT(query);
        }
    }
    uint kind=rayQueryGetIntersectionTypeEXT(query,true);
    if (kind==gl_RayQueryCommittedIntersectionNoneEXT) return Hit(end,vec2(0),none,none);
    if (hasShutter && kind==gl_RayQueryCommittedIntersectionGeneratedEXT) return moving;
    return Hit(rayQueryGetIntersectionTEXT(query,true),rayQueryGetIntersectionBarycentricsEXT(query,true),
               rayQueryGetIntersectionInstanceCustomIndexEXT(query,true),rayQueryGetIntersectionPrimitiveIndexEXT(query,true));
}
// Only a false hit pays for a second look that checks every candidate.
Hit traceFrom(Origin from,Ray r,uint mask,float end,uint skip,bool anyHit) {
    left=from;
    Hit h=traceRay(r,mask,0.,end,skip,anyHit);
    if (h.id!=none && rounding(h.id,h.tri,h.uv,h.t,r)) {
        inspect=true;
        h=traceRay(r,mask,0.,end,skip,anyHit);
        inspect=false;
    }
    left.id=none;
    return h;
}

vec3 normalOf(Vertex v) { return vec3(v.a.w,v.b.xy); }
vec3 normalAt(Object m,Vertex a,Vertex b,Vertex c,vec2 uv,vec3 geometric) {
    vec3 na=normalOf(a),nb=normalOf(b),nc=normalOf(c);
    vec3 n=na==nb && na==nc ? na : na*(1.-uv.x-uv.y)+nb*uv.x+nc*uv.y;
    n=unit(mat3(m.nx.xyz,m.ny.xyz,m.nz.xyz)*n);
    return dot(n,n)<.5 ? geometric : n;
}
vec3 visibility(Origin from,Ray r,float dist,uint skip) {
    float end=dist*(1.-1./262144.);
    if (end<=1.e-30) return vec3(1);
    if (!clearShadows) return vec3(traceFrom(from,r,2u,end,skip,true).id==none ? 1. : 0.);
    vec3 transmission=vec3(1);
    uint solid=none,seen=0u;
    float entry=0.,start=0.;
    bool automatic=cam.quality.z>0. && cam.limits.x>0. && cam.quality.y>=4.;
    for (int k=0;k<32;k++) {
        Hit h=k==0 ? traceFrom(from,r,2u,end,skip,false) : traceRay(r,2u,start,end,skip,false);
        if (h.id==none) return transmission;
        Object m=objects[h.id];
        pose(m);
        bool tinted=m.finish.w==0. && (uint(m.offset.w)&512u)!=0u && m.lamp.w>0.;
        if (m.medium.w<=1. || (!tinted && !automatic)) return vec3(0);
        if (tinted && ++seen>8u) return vec3(0);
        float f0=sq((m.medium.w-1.)/(m.medium.w+1.));
        if (m.finish.w==0. && m.media.w>0.) {
            float R=f0*saturate(m.surface.z);
            vec3 T=exp(-m.medium.xyz*m.media.w);
            transmission*=m.lamp.w*sq(1.-R)*T/max(1.-sq(R)*T*T,vec3(1.e-6));
        } else {
            uvec3 ix=corners(h.id,h.tri);
            Vertex a=vertices[ix.x],b=vertices[ix.y],c=vertices[ix.z];
            mat3 tr=mat3(m.x.xyz,m.y.xyz,m.z.xyz);
            vec3 g=unit(cross(tr*(b.a.xyz-a.a.xyz),tr*(c.a.xyz-a.a.xyz)));
            bool front=dot(r.d,normalAt(m,a,b,c,h.uv,g))<=0.;
            float d=1.-saturate(abs(dot(g,r.d)));
            transmission*=1.-(tinted ? min(f0+(1.-f0)*sq(sq(d))*d,.92) : f0);
            if (front) {
                if (tinted) { solid=h.id; entry=h.t; }
            } else {
                float lengthInSolid=max(0.,h.t-(tinted && h.id==solid ? entry : start));
                if (tinted && solid==h.id) solid=none;
                if (tinted) transmission*=m.lamp.w;
                transmission*=peak(m.medium.xyz)>0. ? exp(-m.medium.xyz*lengthInSolid) : m.base.xyz;
            }
        }
        start=h.t+max(1./524288.,h.t/262144.);
        if (start>=end) return transmission;
    }
    return vec3(0);
}
