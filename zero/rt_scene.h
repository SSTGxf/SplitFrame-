#pragma once
#include "rt_geometry.h"
#include <cstdint>

namespace rt {
enum Material { sand, clay, ivory, bronze, water, mirror, slate, gold };
constexpr V center{0,1.53f,2.1f};
inline void courtyard(World& world) {
    auto quad=[&](V a,V b,V c,V d,int m) {
        world.triangle(a,b,c,m);world.triangle(a,c,d,m);
    };
    auto box=[&](V a,V b,int m) {
        V x{b.x-a.x,0,0},y{0,b.y-a.y,0},z{0,0,b.z-a.z};
        quad(a,a+x,a+x+y,a+y,m);quad(b,b-x,b-x-y,b-y,m);
        quad(a,a+y,a+y+z,a+z,m);quad(b,b-y,b-y-z,b-z,m);
        quad(a,a+z,a+z+x,a+x,m);quad(b,b-z,b-z-x,b-x,m);
    };
    // A semicircular opening extruded through a wall.
    auto arch=[&](V o,V across,V depth,float radius,float h,float span,float roof,int mat) {
        V up{0,1,0};
        auto point=[&](float x,float y){return o+across*x+up*y;};
        for(int side:{-1,1}) {
            V p=point(side*radius,-.1f),q=point(side*span,roof)+depth;
            box(p,q,mat);
        }
        for(int i=0;i<24;i++) {
            auto edge=[&](int j){float angle=pi*j/24;return point(radius*cosf(angle),h+radius*sinf(angle));};
            V a=edge(i),b=edge(i+1),c=b+up*(roof-b.y),d=a+up*(roof-a.y);
            quad(a,b,c,d,mat);
            quad(a+depth,b+depth,c+depth,d+depth,mat);
            quad(a,b,b+depth,a+depth,mat);
            quad(c,d,d+depth,c+depth,mat);
        }
    };
    for(int j=-4;j<9;j++) for(int i=-4;i<4;i++) {
        float x=float(i*2),z=float(j*2);
        quad({x,0,z},{x+2,0,z},{x+2,0,z+2},{x,0,z+2},sand);
    }
    for(int side:{-1,1}) {
        float s=float(side);
        for(int j=-1;j<4;j++) {
            float z=4.5f*j;
            arch({s*3.8f,0,z},{0,0,1},{s*.6f,0,0},1.86f,2.2f,2.25f,5.6f,clay);
            box({s*3.71f,.02f,z+1.8f},{s*4.48f,.28f,z+2.7f},ivory);
            box({s*3.68f,4.75f,z-2.25f},{s*4.5f,4.88f,z+2.25f},ivory);
        }
        box({s*1.72f,0,-6},{s*1.93f,.16f,8.5f},ivory);
        box({s*1.68f,.04f,-6},{s*1.72f,.13f,8.5f},gold);
    }
    arch({0,0,9},{1,0,0},{0,0,.65f},2.45f,2.15f,4.4f,6.35f,ivory);
    arch({0,0,14},{1,0,0},{0,0,.6f},1.42f,1.8f,4.8f,4.6f,clay);
    quad({-1.72f,.085f,-6},{1.72f,.085f,-6},{1.72f,.085f,8.5f},{-1.72f,.085f,8.5f},water);
    for(int i=0;i<5;i++) {
        float z=6.5f+i*.5f;
        box({-3.8f,0,z},{3.8f,.16f+i*.13f,z+.5f},sand);
    }
    for(int i=0;i<48;i++) {
        auto ring=[](int j,float radius,float y){
            float angle=j*2*pi/48;
            return V{radius*cosf(angle),y,center.z+radius*sinf(angle)};
        };
        for(int layer=0;layer<3;layer++) {
            float r=1.21f-.09f*layer,h=.1f+layer*.12f;
            int m=layer==1?gold:slate;
            quad(ring(i,r,h),ring(i+1,r,h),ring(i+1,r,h+.12f),ring(i,r,h+.12f),m);
            world.triangle({0,h+.12f,center.z},ring(i,r,h+.12f),ring(i+1,r,h+.12f),m);
        }
    }
    auto sphere=[](int i,int j) {
        float u=2*pi*i/64,v=pi*(float(j)/32-.5f);
        return center+V{cosf(v)*cosf(u),sinf(v),cosf(v)*sinf(u)}*.98f;
    };
    for(int j=0;j<32;j++) for(int i=0;i<64;i++)
        quad(sphere(i,j),sphere(i+1,j),sphere(i+1,j+1),sphere(i,j+1),mirror);
    world.build(0,int(world.tris.size()));
}

struct View {
    float yaw=-.21f,pitch=.075f,distance=7.3f,light=.15f;
    bool reflections=true,ao=false,shadows=true;
};
struct Camera {
    V eye,forward,right,up,sun;
    int width,height;
    float scale;
    View settings;
    Camera(View v,int w,int h):width(w),height(h),scale(1.05f/h),settings(v) {
        forward={sinf(v.yaw)*cosf(v.pitch),-sinf(v.pitch),cosf(v.yaw)*cosf(v.pitch)};
        right={cosf(v.yaw),0,-sinf(v.yaw)};
        up=cross(forward,right);
        eye=center-forward*v.distance;
        sun=unit({-cosf(v.light),.84f,sinf(v.light)+.29f});
    }
    Ray ray(float x,float y) const {
        return {eye,unit(forward+right*((x-.5f*width)*scale)+up*((.5f*height-y)*scale))};
    }
};
inline V sky(V d) {
    V horizon{1.50f,1.30f,1.02f};
    if(d.y<-.012f) {
        float ripple=.02f*sinf(4.f/d.y+23*d.x);
        return mix({.09f,.42f,.49f},{.50f,.86f,.89f},saturate(1+6*d.y))+V{ripple,ripple,ripple};
    }
    if(d.y<.15f) {
        float ridge=.045f+.035f*sinf(13*d.x+5*d.z)+.012f*sinf(37*d.z-24*d.x)+.005f*sinf(91*d.x);
        if(d.y<ridge) return mix({.55f,.74f,.79f},{.28f,.47f,.59f},saturate(9*d.y));
    }
    return mix(horizon,{.04f,.30f,.67f},saturate(1-expf(-5*max(0.f,d.y))));
}
inline unsigned hash32(unsigned p) {
    p^=p>>16;p*=0x7feb352du;p^=p>>15;p*=0x846ca68bu;return p^(p>>16);
}
inline float rnd(unsigned& p) {p=hash32(p+1);return float(p>>8)/16777216.f;}
struct Counts {
    uint64_t primary=0,shadow=0,bounce=0,ao=0;
    uint64_t total() const {return primary+shadow+bounce+ao;}
    void add(Counts v){primary+=v.primary;shadow+=v.shadow;bounce+=v.bounce;ao+=v.ao;}
};
inline V shade(const World& world,const Camera& cam,Ray ray,Counts& count,unsigned& seed,int depth=0) {
    auto hit=world.trace(ray);
    if(hit.id<0) return sky(ray.d);
    auto& tri=world.tris[hit.id];
    V p=ray.o+ray.d*hit.t;
    int mat=tri.material;
    V n=mat==mirror?unit(p-center):tri.n;
    if(dot(n,ray.d)>0) n=n*(-1);
    if(mat==water) n=unit({.012f*sinf(17*p.x+3*p.z),1,.018f*cosf(26*p.z+5*p.x)+.009f*sinf(60*p.z)});
    V origin=p+n*.002f;
    constexpr V colors[]={{.68f,.48f,.31f},{.72f,.195f,.088f},{.95f,.79f,.59f},{.32f,.14f,.05f},
                          {.012f,.20f,.22f},{.09f,.108f,.13f},{.028f,.047f,.056f},{.85f,.40f,.083f}};
    V base=colors[mat];
    if(mat==sand) {
        float gx=fabsf(p.x-roundf(p.x)),gz=fabsf(p.z-roundf(p.z));
        if(min(gx,gz)<.006f) base=base*.62f;
    }
    float direct=max(0.f,dot(n,cam.sun));
    if(cam.settings.shadows && direct>0) {
        ++count.shadow;
        if(world.trace<true>({origin,cam.sun}).id>=0) direct=0;
    }
    float ao=1;
    if(cam.settings.ao && !depth) {
        float a=2*pi*rnd(seed),z=2*rnd(seed)-1,r=sqrtf(max(0.f,1-z*z));
        V dir=unit(n+V{cosf(a)*r,z,sinf(a)*r});
        ++count.ao;
        if(world.trace<true>({origin,dir},1.8f).id>=0) ao=.24f;
    }
    V ambient=mix({.43f,.23f,.16f},{.27f,.42f,.59f},n.y*.5f+.5f);
    V color=base*(ambient*ao+V{2.5f,2.12f,1.58f}*direct);
    if(cam.settings.reflections && !depth && (mat==mirror || mat==water || mat==gold)) {
        V d=ray.d-n*(2*dot(n,ray.d));
        ++count.bounce;
        V reflected=shade(world,cam,{origin,d},count,seed,1);
        float f=1+dot(n,ray.d);
        float w=mat==mirror?.97f:mat==gold?.45f:.32f+.63f*f*f*f;
        color=mix(color,reflected,w);
    }
    return color;
}
inline unsigned channel(float x) {
    return unsigned(255.99f*sqrtf(saturate(x*(2.51f*x+.03f)/(x*(2.43f*x+.59f)+.14f))));
}
inline unsigned pixel(V color) {
    color=color*.72f;
    return (channel(color.x)<<16)|(channel(color.y)<<8)|channel(color.z);
}
}
