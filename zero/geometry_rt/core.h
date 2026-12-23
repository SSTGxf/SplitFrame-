#pragma once
#include "../rt_geometry.h"
#include <span>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <chrono>
#include <string>
namespace zero::geometry {
using rt::V;
using Bytes = std::span<const std::byte>;
struct Matrix {
    // Row-major affine 3x4, column-vector convention.
    float m[12]{1,0,0,0,0,1,0,0,0,0,1,0};
    V transform(V p) const {
        return {m[0]*p.x+m[1]*p.y+m[2]*p.z+m[3],
                m[4]*p.x+m[5]*p.y+m[6]*p.z+m[7],
                m[8]*p.x+m[9]*p.y+m[10]*p.z+m[11]};
    }
};
inline bool finite(V v) {return std::isfinite(v.x)&&std::isfinite(v.y)&&std::isfinite(v.z);}
struct Draw {
    uint32_t stride=12, position=0, first=0, count=0, indexBytes=4;
    int32_t base=0;
    size_t vertexOffset=0,indexOffset=0;
};
struct Mesh {std::vector<V> vertices;};
template<class T> T read(Bytes b,size_t off) {
    if(off>b.size() || sizeof(T)>b.size()-off) throw std::runtime_error("buffer range");
    T x; std::memcpy(&x,b.data()+off,sizeof(x)); return x;
}
inline Mesh decode(Bytes vb,Bytes ib,Draw d) {
    if(d.stride<12 || d.position>d.stride-12 || d.count%3 || d.count>3000000 ||
       (d.indexBytes!=2 && d.indexBytes!=4) || d.vertexOffset>vb.size() || d.indexOffset>ib.size())
        throw std::runtime_error("unsupported draw");
    Mesh out; out.vertices.reserve(d.count);
    for(uint32_t i=0;i<d.count;i++) {
        uint64_t off=uint64_t(d.indexOffset)+(uint64_t(d.first)+i)*d.indexBytes;
        if(off>ib.size()) throw std::runtime_error("index range");
        int64_t idx=(d.indexBytes==2?read<uint16_t>(ib,size_t(off)):read<uint32_t>(ib,size_t(off)));
        idx+=d.base;
        if(idx<0 || uint64_t(idx)>(vb.size()-d.vertexOffset)/d.stride) throw std::runtime_error("vertex range");
        uint64_t pos=uint64_t(d.vertexOffset)+uint64_t(idx)*d.stride+d.position;
        if(pos>vb.size()) throw std::runtime_error("vertex range");
        V v=read<V>(vb,size_t(pos));
        if(!finite(v)) throw std::runtime_error("nonfinite vertex");
        out.vertices.push_back(v);
    }
    return out;
}
struct Material {V color{.7f,.7f,.7f}; float reflectivity=0;};
struct Instance {uint64_t mesh; Matrix transform; int material;};
struct Scene {
    std::map<uint64_t,Mesh> cache;
    std::vector<Instance> instances;
    std::vector<Material> materials;
    rt::World world;
    void begin() {instances.clear();}
    void store(uint64_t id,Mesh mesh) {cache.insert_or_assign(id,std::move(mesh));}
    void build() {
        rt::World next;
        for(auto& instance:instances) {
            auto& m=cache.at(instance.mesh);
            if(instance.material<0 || size_t(instance.material)>=materials.size()) throw std::runtime_error("material range");
            if(m.vertices.size()%3 || next.tris.size()+m.vertices.size()/3>1000000) throw std::runtime_error("scene budget");
            for(size_t i=0;i<m.vertices.size();i+=3) {
                V a=instance.transform.transform(m.vertices[i]),b=instance.transform.transform(m.vertices[i+1]),c=instance.transform.transform(m.vertices[i+2]);
                if(!finite(a)||!finite(b)||!finite(c)) throw std::runtime_error("invalid transform");
                next.triangle(a,b,c,instance.material);
            }
        }
        if(!next.tris.empty()) next.build(0,int(next.tris.size()));
        world=std::move(next);
    }
};
struct Sample {V color{}, normal{}; float depth=0; int material=-1; uint32_t rays=0;};
inline Sample shade(const Scene& s,rt::Ray r,int segments) {
    Sample out; float weight=1;
    for(int i=0;i<std::clamp(segments,1,8);i++) {
        ++out.rays;
        auto h=s.world.trace(r);
        if(h.id<0) {out.color=out.color+V{.08f,.12f,.18f}*weight;break;}
        auto& t=s.world.tris[size_t(h.id)];
        auto& m=s.materials[size_t(t.material)];
        V n=t.n;if(rt::dot(n,r.d)>0)n=n*-1;
        if(i==0){out.depth=h.t;out.normal=n;out.material=t.material;}
        float refl=std::clamp(m.reflectivity,0.f,1.f);
        if(i+1==segments) refl=0;
        out.color=out.color+m.color*(weight*(1-refl));
        weight*=refl;if(weight<.001f)break;
        r=rt::Ray(r.o+r.d*h.t+n*.002f,rt::unit(r.d-n*(2*rt::dot(r.d,n))));
    }
    return out;
}
inline std::vector<Sample> denoise(const std::vector<Sample>& in,int w,int h) {
    if(w<=0||h<=0||size_t(w)*size_t(h)!=in.size())throw std::runtime_error("image shape");
    auto out=in;
    for(int y=0;y<h;y++)for(int x=0;x<w;x++){
        auto i=size_t(y)*w+x;auto& c=in[i]; if(c.material<0)continue;
        V sum=c.color;float n=1;
        for(int dy=-1;dy<=1;dy++)for(int dx=-1;dx<=1;dx++){
            int xx=x+dx,yy=y+dy;if((!dx&&!dy)||xx<0||xx>=w||yy<0||yy>=h)continue;
            auto& p=in[size_t(yy)*w+xx];
            if(p.material!=c.material||rt::dot(p.normal,c.normal)<.95f||std::abs(p.depth-c.depth)>.02f*std::max(1.f,c.depth))continue;
            sum=sum+p.color;n++;
        }
        out[i].color=sum*(1/n);
    }
    return out;
}
struct Settings {int scale=50,segments=2,target=60;};
struct Controller {
    Settings settings;int slow=0,fast=0;
    // Caller supplies measured application frame time, not synthetic throughput.
    bool observe(double ms) {
        if(!std::isfinite(ms)||ms<=0)return false;
        double budget=1000.0/std::clamp(settings.target,30,144);
        slow=ms>budget*1.12?slow+1:0;fast=ms<budget*.75?fast+1:0;
        if(slow>=8){slow=fast=0;if(settings.segments>2){--settings.segments;return true;}if(settings.scale>25){settings.scale-=25;return true;}}
        if(fast>=120){slow=fast=0;if(settings.scale<100){settings.scale+=25;return true;}if(settings.segments<4){++settings.segments;return true;}}
        return false;
    }
};
}
