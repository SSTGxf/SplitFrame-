#include "depth_light.h"
#include <fstream>
#include <iostream>
#include <memory>
#include <random>
#include <thread>
using namespace zero::geometry;
// A cellDepth room seen from the origin with the projection lighting.h assumes.
struct Room {
    rt::World world;std::vector<V> colors;
    void quad(V a,V b,V c,V d,V color){int m=int(colors.size());colors.push_back(color);world.triangle(a,b,c,m);world.triangle(a,c,d,m);}
    void box(V lo,V hi,V c){V x{hi.x-lo.x,0,0},y{0,hi.y-lo.y,0},z{0,0,hi.z-lo.z};quad(lo,lo+x,lo+x+y,lo+y,c);quad(lo+z,lo+z+x,hi,lo+z+y,c);quad(lo,lo+y,lo+y+z,lo+z,c);quad(lo+x,lo+x+y,hi,lo+x+z,c);quad(lo+y,lo+y+x,hi,lo+y+z,c);quad(lo,lo+x,lo+x+z,lo+z,c);}
    Room(){
        quad({-4,-1.2f,1},{4,-1.2f,1},{4,-1.2f,9},{-4,-1.2f,9},{.62f,.60f,.56f});quad({-4,-1.2f,9},{4,-1.2f,9},{4,3,9},{-4,3,9},{.55f,.58f,.62f});
        quad({-4,-1.2f,1},{-4,-1.2f,9},{-4,3,9},{-4,3,1},{.72f,.16f,.12f});quad({4,-1.2f,1},{4,-1.2f,9},{4,3,9},{4,3,1},{.14f,.50f,.20f});
        box({-1.7f,-1.2f,4.2f},{-.5f,.5f,5.3f},{.80f,.76f,.66f});box({.5f,-1.2f,3.4f},{1.5f,-.3f,4.3f},{.25f,.35f,.75f});
        world.build(0,int(world.tris.size()));
    }
};
int main(int argc,char** argv) try {
    const bool fermi=argc==2&&std::string(argv[1])=="--fermi";const UINT W=1152,H=720;
    Room room;std::vector<float> z(size_t(W)*H);std::vector<uint32_t> rgb(z.size());
    for(UINT y=0;y<H;y++)for(UINT x=0;x<W;x++){
        V d{(2*x+1.f-W)*.78f/W,(float(H)-2.f*y-1)*.78f/W,1};auto hit=room.world.trace({{0,0,0},d});size_t i=size_t(y)*W+x;
        if(hit.id<0){z[i]=0;rgb[i]=0xffc8a078;continue;}
        z[i]=(.1f/hit.t-.0001f)/.9999f; // d.z is 1, so t is the view distance
        V c=room.colors[room.world.tris[hit.id].material];auto b=[](float v){return uint32_t(v*255+.5f);};rgb[i]=0xff000000|b(c.z)<<16|b(c.y)<<8|b(c.x);
    }
    GpuQuery source(fermi);DepthLight fx(source.device);
    {   // 1. Every ray must agree with ZERO's BVH over the same depth mesh.
        const UINT w=256,h=160;fx.size(w,h);std::vector<float> cellDepth(w*h);rt::World mesh;std::vector<V> p(w*h);
        for(UINT y=0;y<h;y++)for(UINT x=0;x<w;x++){float a=z[size_t((2*y+1)*H/(2*h))*W+(2*x+1)*W/(2*w)];cellDepth[y*w+x]=a>0&&a<1?std::min(a,1-a):0;if(cellDepth[y*w+x]>0)p[y*w+x]=V{(2*x+1.f-w)*.78f/w,(float(h)-2*y-1)*.78f/w,1}*(.1f/(.0001f+.9999f*cellDepth[y*w+x]));}
        auto face=[&](int a,int b,int c){float lo=std::min({p[a].z,p[b].z,p[c].z});if(lo>0&&std::max({p[a].z,p[b].z,p[c].z})<lo*1.2f)mesh.triangle(p[a],p[b],p[c],a);};
        for(UINT y=0;y+1<h;y++)for(UINT x=0;x+1<w;x++){int i=y*w+x;face(i,i+1,i+w);face(i+w+1,i+w,i+1);}
        mesh.build(0,int(mesh.tris.size()));
        struct TestRay{V o;float reach;V d;float pad;};std::vector<TestRay> rays;std::mt19937 rng(570);std::uniform_real_distribution<float> u(-1,1);
        while(rays.size()<40000){int i=int(rng()%p.size());if(!p[i].z)continue;V d=rt::unit({u(rng),u(rng),u(rng)});V o=p[i]*(.55f+.44f*std::abs(u(rng)));rays.push_back({o,200*o.z,d,0});}
        fx.ctx->UpdateSubresource(fx.upDepth.Get(),0,nullptr,cellDepth.data(),w*4,0);fx.build();
        auto input=source.upload(rays);D3D11_BUFFER_DESC b{};b.ByteWidth=UINT(rays.size()*4);b.BindFlags=D3D11_BIND_UNORDERED_ACCESS;b.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;b.StructureByteStride=4;
        ComPtr<ID3D11Buffer> out;require(fx.dev->CreateBuffer(&b,nullptr,&out));ComPtr<ID3D11UnorderedAccessView> uav;require(fx.dev->CreateUnorderedAccessView(out.Get(),nullptr,&uav));
        fx.ctx->CSSetShaderResources(7,1,input.GetAddressOf());fx.pass(fx.csProbe.Get(),UINT((rays.size()+63)/64),1,{uav.Get()},0,nullptr,nullptr,UINT(rays.size()));
        auto bytes=readback(fx.ctx.Get(),out.Get());auto got=reinterpret_cast<const float*>(bytes.data());size_t hits=0,wrong=0;
        for(size_t i=0;i<rays.size();i++){
            auto ref=mesh.trace({rays[i].o,rays[i].d},rays[i].reach);bool a=ref.id>=0,g=got[i]>=0;hits+=a;
            if(a!=g||(a&&std::abs(ref.t-got[i])>.01f*std::max(.2f,ref.t)))++wrong;
        }
        std::cout<<"Rays 40000, BVH hits "<<hits<<", triangles "<<mesh.tris.size()<<", disagreements "<<wrong<<"\n";
        if(hits<8000||wrong>rays.size()/500)throw std::runtime_error("depth tracer disagrees with ZERO's BVH");
        std::cout<<"PASS: depth pyramid tracer matches the ZERO BVH\n";
    }
    // 2. The whole loop, with the game on one device and tracing on the other.
    ComPtr<ID3D11Device> game;ComPtr<ID3D11DeviceContext> ctx;require(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&game,nullptr,&ctx));
    auto back=DepthLight::tex(game.Get(),W,H,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_RENDER_TARGET),read=DepthLight::tex(game.Get(),W,H,DXGI_FORMAT_R8G8B8A8_UNORM,0);
    auto depth=DepthLight::tex(game.Get(),W,H,DXGI_FORMAT_R32_TYPELESS,D3D11_BIND_SHADER_RESOURCE);ctx->UpdateSubresource(depth.Get(),0,nullptr,z.data(),W*4,0);
    auto present=[&](unsigned frame,std::vector<uint32_t> const& picture){ctx->UpdateSubresource(back.Get(),0,nullptr,picture.data(),W*4,0);return fx.tick(back.Get(),depth.Get(),100,frame);};
    auto fetch=[&]{ctx->CopyResource(read.Get(),back.Get());D3D11_MAPPED_SUBRESOURCE m{};require(ctx->Map(read.Get(),0,D3D11_MAP_READ,0,&m));std::vector<uint32_t> o(rgb.size());for(UINT y=0;y<H;y++)memcpy(&o[size_t(y)*W],static_cast<char*>(m.pData)+size_t(y)*m.RowPitch,W*4);ctx->Unmap(read.Get(),0);return o;};
    fx.maxAgeMs=1e6;unsigned frame=0;bool lit=false;for(;frame<600&&fx.stats.updates<4;frame++){lit=present(frame,rgb);ctx->Flush();Sleep(2);}
    if(!lit)throw std::runtime_error("no light arrived");
    auto one=fetch();size_t changed=0,sky=0;for(size_t i=0;i<rgb.size();i++){changed+=one[i]!=rgb[i];sky+=z[i]==0&&one[i]!=rgb[i];}
    for(unsigned n=fx.stats.updates;fx.stats.updates<n+3;){present(frame++,rgb);ctx->Flush();Sleep(2);}
    auto two=fetch();size_t flicker=0;for(size_t i=0;i<one.size();i++)flicker+=one[i]!=two[i];
    if(changed<rgb.size()/3||sky||flicker)throw std::runtime_error("lighting missing, on sky, or flickering: "+std::to_string(changed)+" "+std::to_string(sky)+" "+std::to_string(flicker));
    std::cout<<"PASS: two-device lighting, "<<changed<<" pixels lit, no flicker on a still picture\n";
    for(auto [name,p]:{std::pair{"../build/depth-light-off.ppm",&rgb},std::pair{"../build/depth-light-on.ppm",&one}}){std::ofstream f(name,std::ios::binary);if(!f)f.open(std::string(name).substr(9),std::ios::binary);f<<"P6\n"<<W<<" "<<H<<"\n255\n";for(auto v:*p){char c[3]{char(v),char(v>>8),char(v>>16)};f.write(c,3);}}
    std::vector<uint32_t> other(rgb.size(),0xff102030u);present(frame++,other);auto stale=fetch();size_t leaks=0;for(auto v:stale)leaks+=v!=0xff102030u;
    if(leaks>rgb.size()/200)throw std::runtime_error("old light stayed on a changed picture: "+std::to_string(leaks));std::cout<<"PASS: old light is dropped when the picture changes\n";
    std::cout<<"Grid "<<fx.w<<"x"<<fx.h<<", in "<<fx.stats.bytesIn/1024<<" KB, out "<<fx.stats.bytesOut/1024<<" KB per update, trace "<<fx.stats.traceMs<<" ms on "<<(fermi?"GTX 570":"WARP")<<", present-thread cost "<<fx.stats.submitMs<<" ms\n";
    if(fermi){ // speed only: repeat the trace without the game in the loop
        auto start=std::chrono::steady_clock::now();int n=0;double sum=0;while(std::chrono::steady_clock::now()-start<std::chrono::seconds(4)){fx.trace();fx.ctx->Flush();while(fx.timing){fx.pollTimer();std::this_thread::yield();}sum+=fx.stats.traceMs;++n;}
        std::cout<<"GTX 570 average trace "<<sum/n<<" ms over "<<n<<" runs\n";
    }
    return 0;
} catch(const std::exception& e){std::cerr<<"FAILED: "<<e.what()<<'\n';return 1;}
