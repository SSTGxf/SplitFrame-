#include "live.h"
#include <iostream>
using namespace zero::geometry;
int main(int argc,char** argv) try {
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> ctx;
    require(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&ctx));
    V vertices[]={{-1,-1,2},{1,-1,2},{0,1,2}};
    uint16_t indices[]={0,1,2};
    auto make=[&](const void* p,UINT n,UINT flags){
        D3D11_BUFFER_DESC d{};d.ByteWidth=n;d.BindFlags=flags;d.Usage=D3D11_USAGE_DEFAULT;
        D3D11_SUBRESOURCE_DATA init{p,0,0};ComPtr<ID3D11Buffer> b;require(device->CreateBuffer(&d,&init,&b));return b;
    };
    auto vb=make(vertices,sizeof(vertices),D3D11_BIND_VERTEX_BUFFER);
    auto ib=make(indices,sizeof(indices),D3D11_BIND_INDEX_BUFFER);
    UINT stride=sizeof(V),offset=0;
    ctx->IASetVertexBuffers(0,1,vb.GetAddressOf(),&stride,&offset);
    ctx->IASetIndexBuffer(ib.Get(),DXGI_FORMAT_R16_UINT,0);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    Scene s;s.materials.push_back({});s.store(1,capture_indexed(ctx.Get(),0,0,3,0,0));s.instances={{1,{},0}};s.build();
    auto hit=s.world.trace({{0,0,0},{0,0,1}});
    if(hit.id<0||hit.t!=2)throw std::runtime_error("capture mismatch");
    std::cout<<"PASS: D3D11 WARP buffers -> mesh -> existing ZERO BVH -> ray hit\n";
    bool fermi=argc==2 && std::string(argv[1])=="--fermi";
    GpuQuery gpu(fermi);
    std::vector<GpuRay> rays{{{0,0,0},0,{0,0,1},0},{{5,0,0},0,{0,0,1},0}};
    auto hits=gpu.trace(s.world,rays);
    for(size_t i=0;i<rays.size();i++){
        auto c=s.world.trace({rays[i].o,rays[i].d});
        if((c.id<0)!=(hits[i].id==0xffffffff)||!std::isfinite(hits[i].distance)||std::abs(c.t-hits[i].distance)>.0005f)
            throw std::runtime_error("GPU intersection mismatch");
    }
    std::cout<<"PASS: generic GPU ray query parity ("<<(fermi?"GTX 570":"WARP")<<")\n";
    // Exercise staging, depth reconstruction, queries, history and actual RTV writes.
    D3D11_TEXTURE2D_DESC a{};a.Width=64;a.Height=36;a.MipLevels=a.ArraySize=a.SampleDesc.Count=1;
    a.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    auto back=Live::make(device.Get(),a,D3D11_BIND_RENDER_TARGET);
    auto read=Live::make(device.Get(),a,0);
    a.Format=DXGI_FORMAT_R32_TYPELESS;
    auto depth=Live::make(device.Get(),a,D3D11_BIND_DEPTH_STENCIL);
    std::vector<float> z(64*36);
    std::vector<unsigned> color(64*36,0xff808080u);
    for(int i=0;i<64*36;i++)z[i]=.05f+.005f*cosf((i%64)*.6f)+.003f*sinf((i/64)*.7f);
    ctx->UpdateSubresource(back.Get(),0,nullptr,color.data(),256,0);
    a.BindFlags=0;
    Texture src;D3D11_SUBRESOURCE_DATA initial{z.data(),256,0};
    require(device->CreateTexture2D(&a,&initial,&src));ctx->CopyResource(depth.Get(),src.Get());
    Live live;
    for(unsigned i=0;i<120&&live.serial<2;i++){
        live.tick(back.Get(),depth.Get(),Settings{},fermi,i);
        ctx->Flush();Sleep(2);
    }
    if(!live.ready||live.serial<2||!live.fx.history)throw std::runtime_error("lighting history failed");
    ctx->CopyResource(read.Get(),back.Get());
    D3D11_MAPPED_SUBRESOURCE image{};require(ctx->Map(read.Get(),0,D3D11_MAP_READ,0,&image));
    int changed=0;
    for(int y=0;y<36;y++)for(int x=0;x<64;x++)
        changed+=reinterpret_cast<unsigned*>(static_cast<char*>(image.pData)+image.RowPitch*y)[x]!=0xff808080u;
    ctx->Unmap(read.Get(),0);
    if(!changed)throw std::runtime_error("composite unchanged");
    auto reject=[&](unsigned expected){
        std::fill(color.begin(),color.end(),expected);
        ctx->UpdateSubresource(back.Get(),0,nullptr,color.data(),256,0);
        live.blend(device.Get(),ctx.Get(),back.Get(),depth.Get());
        ctx->CopyResource(read.Get(),back.Get());
        D3D11_MAPPED_SUBRESOURCE m{};require(ctx->Map(read.Get(),0,D3D11_MAP_READ,0,&m));
        int leaks=0;
        for(int y=0;y<36;y++)for(int x=0;x<64;x++)
            leaks+=reinterpret_cast<unsigned*>(static_cast<char*>(m.pData)+m.RowPitch*y)[x]!=expected;
        ctx->Unmap(read.Get(),0);
        if(leaks)throw std::runtime_error("stale lighting leaked");
    };
    reject(0xff102030u);
    std::fill(z.begin(),z.end(),.25f);
    require(device->CreateTexture2D(&a,&initial,src.ReleaseAndGetAddressOf()));
    ctx->CopyResource(depth.Get(),src.Get());
    reject(0xff808080u);
    std::cout<<"PASS: color and depth changes reject stale lighting\n";
    std::cout<<"PASS: combined depth BVH, temporal history and RTV composite, changed pixels "<<changed<<"\n";
    return 0;
} catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
