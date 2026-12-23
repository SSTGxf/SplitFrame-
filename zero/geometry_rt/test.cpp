#include "lighting.h"
#include "core.h"
#include <iostream>
#include <fstream>
using namespace zero::geometry;
void check(bool value){if(!value)throw std::runtime_error("assertion failed");}
int main(int argc,char** argv) try {
    Lighting fx;std::vector<Surface> grid;
    for(int y=0;y<24;y++)for(int x=0;x<32;x++){float z=2+.22f*cosf(x*.6f)+.15f*sinf(y*.7f);grid.push_back({{(x-16)*.07f,(y-12)*.07f,z},{.8f,x/32.f,.4f}});}
    fx.render(grid,32,24,3,42,cpuBatch);
    auto lit=fx.render(grid,32,24,3,43,cpuBatch);
    check(fx.shadow&&fx.gi&&fx.reflection&&fx.ao&&fx.secondary&&fx.history);
    for(auto p:lit)check(finite(p.color));
    float peak=0;int unstable=0;
    for(unsigned step=44;step<76;step++){
        auto next=fx.render(grid,32,24,3,step,cpuBatch);
        for(size_t i=0;i<next.size();i++){
            V diff=next[i].color-lit[i].color;
            float change=std::max({std::abs(diff.x),std::abs(diff.y),std::abs(diff.z)});
            peak=std::max(peak,change);unstable+=change>1.f/255;
        }
        lit=std::move(next);
    }
    std::cout<<"Static scene 32 updates: peak RGB delta "<<peak<<", pixel changes above 1/255 "<<unstable<<"\n";
    check(unstable==0&&peak<1e-6f);
    for(auto& p:grid)p.p.z*=1.5f;
    fx.render(grid,32,24,2,44,cpuBatch);check(!fx.history);
    std::vector<V> v{{-3,-3,2},{3,-3,2},{0,3,2},{-3,-3,-2},{3,-3,-2},{0,3,-2}};
    std::vector<uint16_t> ix{0,1,2,3,4,5};
    Draw d;d.count=3;d.indexBytes=2;
    Scene s;s.materials={{{0,0,0},1},{{1,0,0},0}};
    s.store(1,decode(std::as_bytes(std::span(v)),std::as_bytes(std::span(ix)),d));
    d.first=3;s.store(2,decode(std::as_bytes(std::span(v)),std::as_bytes(std::span(ix)),d));
    s.instances={{1,{},0},{2,{},1}};s.build();
    auto a=shade(s,{{0,0,0},{0,0,1}},2);
    check(a.rays==2&&a.color.x>.99f&&a.depth==2&&a.material==0);
    auto k=shade(s,{{0,0,0},{0,0,1}},1);check(k.color.x==0);
    s.instances[1].transform.m[3]=100;s.build();
    auto miss=shade(s,{{0,0,0},{0,0,1}},2);check(miss.color.x<.1f);
    s.instances[1].transform.m[3]=0;s.build();
    bool rejected=false;try{d.count=9;decode(std::as_bytes(std::span(v)),std::as_bytes(std::span(ix)),d);}catch(...){rejected=true;}check(rejected);
    auto edge=a;edge.material=1;edge.color={0,1,0};auto filtered=denoise({a,edge},2,1);check(filtered[0].color.x==a.color.x);
    Controller c;for(int i=0;i<8;i++)c.observe(30);check(c.settings.scale==25);for(int i=0;i<120;i++)c.observe(5);check(c.settings.scale==50);
    s.begin();s.build();check(s.world.trace({{0,0,0},{0,0,1}}).id<0);
    s.instances={{1,{},0},{2,{},1}};s.build();
    // Optional diagnostic image (geometry-only, not a game frame).
    if(argc==2){std::ofstream f(argv[1],std::ios::binary);f<<"P6\n320 180\n255\n"; for(int y=0;y<180;y++)for(int x=0;x<320;x++){auto p=shade(s,{{0,0,0},rt::unit({(x-160)/160.f,(90-y)/160.f,1})},2);for(float c1:{p.color.x,p.color.y,p.color.z})f.put(char(rt::saturate(c1)*255));}if(!f)throw std::runtime_error("image write");}
    std::cout<<"PASS: indexed decode, BVH, off-camera reflection, dynamic transform, invalid bounds, material-edge filtering, controller, empty scene\n";
    return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
