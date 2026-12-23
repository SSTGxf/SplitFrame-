#pragma once
#include "core.h"

namespace zero::geometry {
struct Surface { V p,color; };
struct Lighting {
    int w=0,h=0,history=0;
    size_t triangles=0,rays=0,shadow=0,ao=0,gi=0,reflection=0,secondary=0;
    std::vector<Sample> last;
    std::vector<V> source;
    // Delta in display space. Positive camera Z, approximate perspective.
    template<class Batch>
    std::vector<Sample> render(const std::vector<Surface>& grid,int width,int height,int segments,unsigned /*update*/,Batch query){
        if(width<3||height<3||width>256||height>256||grid.size()!=size_t(width*height))
            throw std::runtime_error("grid dimensions");
        if(w!=width||h!=height){last.clear();w=width;h=height;}
        history=0;rays=shadow=ao=gi=reflection=secondary=0;
        rt::World world;
        auto face=[&](int a,int b,int c){
            V p=grid[a].p,q=grid[b].p,r=grid[c].p;
            float z=std::min({p.z,q.z,r.z});
            if(z>0&&std::max({p.z,q.z,r.z})<z*1.20f)world.triangle(p,q,r,a);
        };
        for(int y=0;y<h-1;y++)for(int x=0;x<w-1;x++){
            int i=y*w+x;face(i,i+1,i+w);face(i+w+1,i+w,i+1);
        }
        triangles=world.tris.size();
        if(!triangles){last.clear();throw std::runtime_error("no continuous depth surfaces");}
        world.build(0,int(triangles));
        std::vector<Sample> result(grid.size());
        struct Work {int i,kind;V weight;};
        std::vector<Work> jobs;
        std::vector<rt::Ray> paths;
        auto emit=[&](V o,V d,Work job){jobs.push_back(job);paths.emplace_back(o,d);};
        // Keep each ray independent of frame number, BVH ordering and earlier misses.
        auto diffuse=[](V n,unsigned pixel,unsigned stream){
            uint32_t seed=(pixel+1u)*0x9e3779b9u ^ stream*0x85ebca6bu;
            auto random=[&](){
                seed^=seed>>16;seed*=0x7feb352du;seed^=seed>>15;
                seed*=0x846ca68bu;seed^=seed>>16;
                return float(seed>>8)/16777216.f;
            };
            float z=random()*2-1,a=random()*2*rt::pi,r=sqrtf(1-z*z);
            return rt::unit(n+V{r*cosf(a),r*sinf(a),z});
        };
        V light=rt::unit({-.55f,.75f,-.65f});
        for(auto& t:world.tris){
            int i=t.material;auto& s=result[i];if(s.material>=0)continue;
            auto [p,c]=grid[i];V n=t.n,d=rt::unit(p);
            if(rt::dot(n,d)>0)n=n*-1;
            s.normal=n;s.depth=p.z;s.material=0;
            V o=p+n*(.002f*p.z);
            emit(o,light,{i,0,c*(-.28f*rt::saturate(rt::dot(n,light)))});
            emit(o,diffuse(n,i,1),{i,1,c*-.32f});
            emit(o,diffuse(n,i,2),{i,2,c*.33f});
            float f=.12f+.35f*std::pow(1+std::clamp(rt::dot(n,d),-1.f,0.f),5.f);
            emit(o,rt::unit(d-n*(2*rt::dot(d,n))),{i,3,{f,f,f}});
        }
        for(int bounce=0;bounce<std::clamp(segments,2,4)&&!paths.empty();bounce++){
            auto hits=query(world,paths);
            if(hits.size()!=paths.size())throw std::runtime_error("ray count mismatch");
            rays+=paths.size();
            auto old=std::move(paths);auto work=std::move(jobs);paths.clear();jobs.clear();
            for(size_t j=0;j<hits.size();j++){
                auto hit=hits[j];auto [i,k,weight]=work[j];auto& s=result[i];++s.rays;
                if(hit.id<0)continue;
                auto& t=world.tris.at(hit.id);V c=grid[t.material].color;
                if(k==0){s.color=s.color+weight;++shadow;continue;}
                if(k==1){float v=rt::saturate(1-hit.t/(.35f*s.depth));s.color=s.color+weight*v;ao+=v>0;continue;}
                if(k==2){++gi;s.color=s.color+c*weight;}
                else{++reflection;s.color=s.color+(c-grid[i].color)*weight;}
                if(bounce)++secondary;
                V d=old[j].d,n=t.n;if(rt::dot(n,d)>0)n=n*-1;
                V p=old[j].o+d*hit.t;
                emit(p+n*(.002f*p.z),k==2?diffuse(n,i,3+bounce):rt::unit(d-n*(2*rt::dot(d,n))),{i,k,weight*c*.36f});
            }
        }
        result=denoise(result,w,h);
        bool reuse=last.size()==grid.size();source.resize(grid.size());
        for(size_t i=0;i<result.size();i++){
            auto& s=result[i];V diff=grid[i].color-source[i];
            if(reuse&&s.material>=0&&rt::dot(diff,diff)<.008f&&rt::dot(s.normal,last[i].normal)>.97f&&
               std::abs(s.depth-last[i].depth)<s.depth*.012f){
                s.color=rt::mix(s.color,last[i].color,.60f);++history;
            }
            source[i]=grid[i].color;
        }
        last=result;return result;
    }
};
inline auto cpuBatch(const rt::World& world,const std::vector<rt::Ray>& paths){
    std::vector<rt::Hit> hits;hits.reserve(paths.size());
    for(auto& r:paths)hits.push_back(world.trace(r));
    return hits;
}
}
