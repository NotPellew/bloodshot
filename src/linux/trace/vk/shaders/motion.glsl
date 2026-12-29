// One instant of the open shutter. Mirrors pt_lens and at_time in the reference
// tracer, so every backend sees the same picture at the same sample.
float shutter=0.;

struct Lens { vec3 eye; mat3 axes; float slope,focus,radius; };
vec3 rightOf(vec3 f,float roll) {
    vec3 r=vec3(-f.z,0,f.x);
    r=dot(r,r)>1.e-12 ? unit(r) : vec3(1,0,0);
    return roll==0. ? r : cos(radians(roll))*r-sin(radians(roll))*cross(r,f);
}
Lens lensAt(float t) {
    vec3 a=cam.aim.xyz-cam.eye.xyz;
    if (!hasShutter || cam.closeEye.w==0.) {
        vec3 f=unit(a),r=rightOf(f,cam.bank.x);
        return Lens(cam.eye.xyz,mat3(r,cross(r,f),f),cam.eye.w,cam.aim.w,cam.sky.w);
    }
    vec3 eye=mix(cam.eye.xyz,cam.closeEye.xyz,t);
    vec3 f=unit(mix(cam.aim.xyz,cam.closeAim.xyz,t)-eye);
    float spin=(cam.bank.y-cam.bank.x)/360.;
    spin-=sign(spin)*floor(abs(spin)+.5);
    vec3 r=rightOf(f,cam.bank.x+t*360.*spin);
    a=unit(a);
    if (t>0. && max(abs(a.y),abs(f.y))>.997) {
        // Near the pole the horizon spins. Carry it from the end poses.
        vec3 b=unit(cam.closeAim.xyz-cam.closeEye.xyz);
        vec3 q=mix(rightOf(a,cam.bank.x),rightOf(b,cam.bank.y),t);
        if (dot(q,q)>1.e-9) r=unit(q-f*dot(q,f));
    }
    return Lens(eye,mat3(r,cross(r,f),f),mix(cam.eye.w,cam.closeEye.w,t),
                mix(cam.aim.w,cam.closeAim.w,t),mix(cam.sky.w,cam.shutter.x,t));
}

vec4 turnOf(vec3 x,vec3 y,vec3 z,out vec3 size) {
    size=vec3(length(x),length(y),length(z));
    x/=max(size.x,1.e-8); y/=max(size.y,1.e-8); z/=max(size.z,1.e-8);
    if (dot(x,cross(y,z))<0.) { x=-x; size.x=-size.x; }
    float tr=x.x+y.y+z.z,s;
    vec4 q;
    if (tr>0.) {
        s=sqrt(tr+1.)*2.;
        q=vec4((y.z-z.y)/s,(z.x-x.z)/s,(x.y-y.x)/s,.25*s);
    } else if (x.x>y.y && x.x>z.z) {
        s=sqrt(max(0.,1.+x.x-y.y-z.z))*2.;
        q=vec4(.25*s,(y.x+x.y)/s,(z.x+x.z)/s,(y.z-z.y)/s);
    } else if (y.y>z.z) {
        s=sqrt(max(0.,1.+y.y-x.x-z.z))*2.;
        q=vec4((y.x+x.y)/s,.25*s,(z.y+y.z)/s,(z.x-x.z)/s);
    } else {
        s=sqrt(max(0.,1.+z.z-x.x-y.y))*2.;
        q=vec4((z.x+x.z)/s,(z.y+y.z)/s,.25*s,(x.y-y.x)/s);
    }
    return normalize(q);
}
mat3 turned(vec4 a,vec4 b,vec3 from,vec3 to,float t) {
    float d=dot(a,b);
    vec4 q;
    if (d>.9995) q=normalize(mix(a,b,t));
    else {
        float th=acos(clamp(d,-1.,1.));
        q=(a*sin((1.-t)*th)+b*sin(t*th))/sin(th);
    }
    vec3 s=mix(from,to,t),v=q.xyz*q.xyz,w=q.w*q.xyz;
    float xy=q.x*q.y,xz=q.x*q.z,yz=q.y*q.z;
    return mat3(vec3(1.-2.*(v.y+v.z),2.*(xy+w.z),2.*(xz-w.y))*s.x,
                vec3(2.*(xy-w.z),1.-2.*(v.x+v.z),2.*(yz+w.x))*s.y,
                vec3(2.*(xz+w.y),2.*(yz-w.x),1.-2.*(v.x+v.y))*s.z);
}
// Replace a moving draw's transform with its pose at this instant.
void pose(inout Object m) {
    if (!hasShutter || m.closeOffset.w==0.) return;
    mat3 p;
    if (m.closeOffset.w==3.) {
        vec3 s0,s1;
        vec4 a=turnOf(m.x.xyz,m.y.xyz,m.z.xyz,s0),b=turnOf(m.closeX.xyz,m.closeY.xyz,m.closeZ.xyz,s1);
        if (dot(a,b)<0.) b=-b;
        // Eight straight segments between poses on the arc, as in the reference.
        float u=clamp(shutter,0.,1.)*8.,k=min(floor(u),7.);
        mat3 from=turned(a,b,s0,s1,k*.125),to=turned(a,b,s0,s1,(k+1.)*.125);
        p=from+(to-from)*(u-k);
    } else {
        p=mat3(mix(m.x.xyz,m.closeX.xyz,shutter),mix(m.y.xyz,m.closeY.xyz,shutter),mix(m.z.xyz,m.closeZ.xyz,shutter));
    }
    m.x.xyz=p[0]; m.y.xyz=p[1]; m.z.xyz=p[2];
    m.offset.xyz+=shutter*(m.closeOffset.xyz-m.offset.xyz);
    vec3 k=cross(p[1],p[2]);
    float inv=1./dot(p[0],k);
    m.nx.xyz=k*inv; m.ny.xyz=cross(p[2],p[0])*inv; m.nz.xyz=cross(p[0],p[1])*inv;
}
