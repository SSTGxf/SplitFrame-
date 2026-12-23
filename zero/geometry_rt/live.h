#pragma once
#include "gpu_query.h"
#include "lighting.h"
#include "../build/zero_vs.h"
#include "../build/zero_ps.h"
#include <memory>
namespace zero::geometry {
using Texture=ComPtr<ID3D11Texture2D>;
struct Live {
    Lighting fx;
    std::unique_ptr<GpuQuery> gpu;
    Texture zcopy,colors,original,patch,guide,currentZ;
    ComPtr<ID3D11DeviceContext> deferred;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;

    D3D11_TEXTURE2D_DESC desc{};
    DXGI_FORMAT zfmt{},inputFormat{};
    bool pending=false,ready=false;
    unsigned serial=0,captured=0,litFrame=0;
    struct Read {
        ID3D11DeviceContext* c; ID3D11Texture2D* t;
        D3D11_MAPPED_SUBRESOURCE m{};
        Read(ID3D11DeviceContext* ctx,Texture& tex):c(ctx),t(tex.Get()){
            auto hr=c->Map(t,0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
            if(hr!=DXGI_ERROR_WAS_STILL_DRAWING)require(hr);
            else m.pData=nullptr;
        }
        ~Read(){if(m.pData)c->Unmap(t,0);}
        uint32_t at(unsigned x,unsigned y){return reinterpret_cast<uint32_t*>(static_cast<char*>(m.pData)+m.RowPitch*y)[x];}
    };
    static Texture make(ID3D11Device* d,D3D11_TEXTURE2D_DESC a,UINT flags){
        a.BindFlags=flags;a.MiscFlags=0;a.CPUAccessFlags=flags?0:D3D11_CPU_ACCESS_READ;
        a.Usage=flags?D3D11_USAGE_DEFAULT:D3D11_USAGE_STAGING;
        Texture t;require(d->CreateTexture2D(&a,nullptr,&t));return t;
    }
    void setup(ID3D11Device* d,D3D11_TEXTURE2D_DESC a,D3D11_TEXTURE2D_DESC z){
        if(a.Format!=DXGI_FORMAT_R8G8B8A8_UNORM&&a.Format!=DXGI_FORMAT_B8G8R8A8_UNORM)
            throw std::runtime_error("requires RGBA8 or BGRA8 SDR");
        if(a.Width!=z.Width||a.Height!=z.Height||a.ArraySize!=1||z.ArraySize!=1||a.MipLevels!=1||z.MipLevels!=1||
           a.SampleDesc.Count!=1||z.SampleDesc.Count!=1||uint64_t(a.Width)*a.Height>9000000)
            throw std::runtime_error("unsupported depth or color dimensions");
        inputFormat=z.Format;
        if(z.Format==DXGI_FORMAT_D24_UNORM_S8_UINT)z.Format=DXGI_FORMAT_R24G8_TYPELESS;
        if(z.Format==DXGI_FORMAT_D32_FLOAT)z.Format=DXGI_FORMAT_R32_TYPELESS;
        if(z.Format!=DXGI_FORMAT_R24G8_TYPELESS&&z.Format!=DXGI_FORMAT_R32_TYPELESS)
            throw std::runtime_error("unsupported depth format");
        zcopy=make(d,z,0);colors=make(d,a,0);original=make(d,a,D3D11_BIND_SHADER_RESOURCE);
        require(d->CreateDeferredContext(0,&deferred));
        require(d->CreateVertexShader(zero_vs,sizeof(zero_vs),nullptr,&vs));
        require(d->CreatePixelShader(zero_ps,sizeof(zero_ps),nullptr,&ps));
        currentZ=make(d,z,D3D11_BIND_SHADER_RESOURCE);
        desc=a;zfmt=z.Format;
    }
    void compute(ID3D11Device* d,Read& depth,Read& rgb,Settings cfg,bool fermi){
        int w=32+cfg.scale*16/25,h=std::clamp(int(w*desc.Height/desc.Width),12,100);
        std::vector<Surface> grid(w*h);int low=0,valid=0;
        for(int y=0;y<h;y++)for(int x=0;x<w;x++){
            UINT u=(2*x+1)*desc.Width/(2*w),v=(2*y+1)*desc.Height/(2*h);
            auto raw=depth.at(u,v),c=rgb.at(u,v);
            float z=zfmt==DXGI_FORMAT_R24G8_TYPELESS?(raw&0xffffff)/16777215.f:std::bit_cast<float>(raw);
            if(!(z>0&&z<1))continue;
            ++valid;low+=z<.5f;
            V col{float(c&255),float((c>>8)&255),float((c>>16)&255)};
            if(desc.Format==DXGI_FORMAT_B8G8R8A8_UNORM)std::swap(col.x,col.z);
            grid[y*w+x]={{(2*x+1-w)*.78f/w,(h-2*y-1)*.78f/w,z},col*(1/255.f)};
        }
        if(valid<w*h/20)throw std::runtime_error("depth empty or cleared");
        for(auto& a:grid)if(a.p.z){
            float distance=.1f/(.0001f+.9999f*(low*2>valid?a.p.z:1-a.p.z));
            a.p=V{a.p.x,a.p.y,1}*distance;
        }
        if(fermi&&!gpu)gpu=std::make_unique<GpuQuery>(true);
        auto out=fx.render(grid,w,h,cfg.segments,++serial,[&](const rt::World& world,const std::vector<rt::Ray>& paths){
            if(!fermi)return cpuBatch(world,paths);
            std::vector<GpuRay> batch;for(auto& r:paths)batch.push_back({r.o,0,r.d,0});
            std::vector<rt::Hit> hits;
            for(auto hit:gpu->trace(world,batch))hits.push_back({hit.distance,hit.id==UINT_MAX?-1:int(hit.id)});
            return hits;
        });
        std::vector<std::array<float,4>> pixels;
        for(auto& p:out)pixels.push_back({p.color.x,p.color.y,p.color.z,p.depth});
        auto a=desc;a.Width=w;a.Height=h;a.Format=DXGI_FORMAT_R32G32B32A32_FLOAT;
        a.MiscFlags=0;a.BindFlags=D3D11_BIND_SHADER_RESOURCE;a.Usage=D3D11_USAGE_IMMUTABLE;a.CPUAccessFlags=0;
        D3D11_SUBRESOURCE_DATA init{pixels.data(),UINT(w*16),0};
        require(d->CreateTexture2D(&a,&init,patch.ReleaseAndGetAddressOf()));for(size_t i=0;i<grid.size();++i){
            auto c=grid[i].color;
            pixels[i]={c.x,c.y,c.z,low*2>valid?1.f:0.f};
        }
        require(d->CreateTexture2D(&a,&init,guide.ReleaseAndGetAddressOf()));
        ready=true;litFrame=captured;
    }
    void blend(ID3D11Device* d,ID3D11DeviceContext* ctx,ID3D11Texture2D* back,ID3D11Texture2D* depth){
        ComPtr<ID3D11ShaderResourceView> base,delta,ref,zview;
        ComPtr<ID3D11RenderTargetView> target;
        require(d->CreateShaderResourceView(original.Get(),nullptr,&base));
        require(d->CreateShaderResourceView(patch.Get(),nullptr,&delta));
        require(d->CreateRenderTargetView(back,nullptr,&target));
        require(d->CreateShaderResourceView(guide.Get(),nullptr,&ref));
        D3D11_SHADER_RESOURCE_VIEW_DESC view{};
        view.Format=zfmt==DXGI_FORMAT_R24G8_TYPELESS?DXGI_FORMAT_R24_UNORM_X8_TYPELESS:DXGI_FORMAT_R32_FLOAT;
        view.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;view.Texture2D.MipLevels=1;
        require(d->CreateShaderResourceView(currentZ.Get(),&view,&zview));
        auto c=deferred.Get();c->CopyResource(currentZ.Get(),depth);c->CopyResource(original.Get(),back);
        c->OMSetRenderTargets(1,target.GetAddressOf(),nullptr);
        D3D11_VIEWPORT viewport{0,0,float(desc.Width),float(desc.Height),0,1};c->RSSetViewports(1,&viewport);
        c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vs.Get(),nullptr,0);c->PSSetShader(ps.Get(),nullptr,0);
        ID3D11ShaderResourceView* views[]{base.Get(),delta.Get(),ref.Get(),zview.Get()};
        c->PSSetShaderResources(0,4,views);c->Draw(3,0);
        ComPtr<ID3D11CommandList> list;require(c->FinishCommandList(FALSE,&list));ctx->ExecuteCommandList(list.Get(),TRUE);
    }
    bool tick(ID3D11Texture2D* back,ID3D11Texture2D* depth,Settings cfg,bool fermi,unsigned index){
        ComPtr<ID3D11Device> d;back->GetDevice(&d);
        ComPtr<ID3D11DeviceContext> c;d->GetImmediateContext(&c);
        D3D11_TEXTURE2D_DESC a{},z{};back->GetDesc(&a);depth->GetDesc(&z);
        if(!desc.Width)setup(d.Get(),a,z);
        if(inputFormat!=z.Format||desc.Width!=a.Width||desc.Height!=a.Height||desc.Format!=a.Format||a.Width!=z.Width||a.Height!=z.Height)
            throw std::runtime_error("resolution changed");
        if(pending){
            Read zr(c.Get(),zcopy),cr(c.Get(),colors);
            if(zr.m.pData&&cr.m.pData){pending=false;compute(d.Get(),zr,cr,cfg,fermi);}
        }
        if(!pending&&index%unsigned(cfg.scale<=25?4:2)==0){
            c->CopyResource(zcopy.Get(),depth);c->CopyResource(colors.Get(),back);pending=true;captured=index;
        }
        if(index-litFrame>4)ready=false;
        if(ready)blend(d.Get(),c.Get(),back,depth);
        return ready;
    }
};
}
