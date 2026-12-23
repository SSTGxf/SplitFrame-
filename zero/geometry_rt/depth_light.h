#pragma once
// ZERO depth lighting with all tracing on a second GPU. Never waits: every readback is
// polled, and a frame without a finished result shows the previous one or none.
#include "gpu_query.h"
#include "../build/light_shaders.h"
#include <chrono>
namespace zero::geometry {
struct DepthLight {
    using Clock=std::chrono::steady_clock;
    using Tex=ComPtr<ID3D11Texture2D>;using Srv=ComPtr<ID3D11ShaderResourceView>;using Uav=ComPtr<ID3D11UnorderedAccessView>;
    struct Config{UINT w,h,level,frame,cw,ch,rays,pad;};
    struct Stats{unsigned updates=0;double traceMs=-1,submitMs=0;unsigned age=0,points=0;size_t bytesIn=0,bytesOut=0;} stats;
    // Tracing GPU
    ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11ComputeShader> csInvert,csLeaves,csReduce,csLight,csSmooth1,csSmooth2,csProbe;
    ComPtr<ID3D11Buffer> config;Tex upDepth,upColor,inverse,pyramid,lightA,lightB,normals,result;
    Srv upDepthS,upColorS,inverseS,pyramidS,lightAS,lightBS,normalsS,levelS[6];Uav inverseU,levelU[6],lightAU,lightBU,normalsU,resultU;
    ComPtr<ID3D11Query> disjoint,stampA,stampB;bool timing=false;
    UINT w=0,h=0,cw=0,ch=0;
    // Game GPU
    ComPtr<ID3D11Device> game;ComPtr<ID3D11DeviceContext> gameCtx,deferred;ComPtr<ID3D11VertexShader> vs;ComPtr<ID3D11PixelShader> psShrink,psBlend;
    ComPtr<ID3D11Buffer> shrinkSize;Tex original,fullDepth;Srv originalS,fullDepthS;D3D11_TEXTURE2D_DESC backDesc{},depthDesc{};
    // 0 free, 1 leaving the game GPU, 2 on the tracing GPU, 3 usable
    struct Slot{int state=0;unsigned frame=0;Clock::time_point at{};Tex depth,color,light,depthRead,colorRead,lightRead;Srv depthS,colorS,lightS;ComPtr<ID3D11RenderTargetView> depthR,colorR;} slots[3];
    int current=-1;bool tracing=false;double maxAgeMs=250; // time, not frames: a fast game must not make light blink

    explicit DepthLight(ComPtr<ID3D11Device> tracer):dev(std::move(tracer)){
        dev->GetImmediateContext(&ctx);
        auto cs=[&](const BYTE* code,size_t n,ComPtr<ID3D11ComputeShader>& o){require(dev->CreateComputeShader(code,n,nullptr,&o));};
        cs(light_invert,sizeof light_invert,csInvert);cs(light_leaves,sizeof light_leaves,csLeaves);cs(light_reduce,sizeof light_reduce,csReduce);cs(light_light,sizeof light_light,csLight);
        cs(light_smooth1,sizeof light_smooth1,csSmooth1);cs(light_smooth2,sizeof light_smooth2,csSmooth2);cs(light_probe,sizeof light_probe,csProbe);
        D3D11_BUFFER_DESC b{};b.ByteWidth=sizeof(Config);b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;require(dev->CreateBuffer(&b,nullptr,&config));
        D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT,0};require(dev->CreateQuery(&q,&disjoint));q.Query=D3D11_QUERY_TIMESTAMP;require(dev->CreateQuery(&q,&stampA));require(dev->CreateQuery(&q,&stampB));
    }
    static Tex tex(ID3D11Device* d,UINT w,UINT h,DXGI_FORMAT f,UINT bind,UINT mips=1){
        D3D11_TEXTURE2D_DESC a{};a.Width=w;a.Height=h;a.MipLevels=mips;a.ArraySize=1;a.Format=f;a.SampleDesc.Count=1;a.BindFlags=bind;
        a.Usage=bind?D3D11_USAGE_DEFAULT:D3D11_USAGE_STAGING;a.CPUAccessFlags=bind?0:D3D11_CPU_ACCESS_READ;Tex t;require(d->CreateTexture2D(&a,nullptr,&t));return t;
    }
    static Srv view(ID3D11Device* d,Tex const& t){Srv s;require(d->CreateShaderResourceView(t.Get(),nullptr,&s));return s;}
    void size(UINT width,UINT height){
        if(width==w&&height==h)return;
        w=width;h=height;cw=(w+31)/32*32;ch=(h+31)/32*32;const UINT SU=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS;
        auto d=dev.Get();auto uav=[&](Tex const& t,Uav& u){require(d->CreateUnorderedAccessView(t.Get(),nullptr,u.ReleaseAndGetAddressOf()));};
        upDepth=tex(d,w,h,DXGI_FORMAT_R32_FLOAT,D3D11_BIND_SHADER_RESOURCE);upDepthS=view(d,upDepth);upColor=tex(d,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);upColorS=view(d,upColor);
        inverse=tex(d,w,h,DXGI_FORMAT_R32_FLOAT,SU);inverseS=view(d,inverse);uav(inverse,inverseU);
        lightA=tex(d,w,h,DXGI_FORMAT_R16G16B16A16_FLOAT,SU);lightAS=view(d,lightA);uav(lightA,lightAU);lightB=tex(d,w,h,DXGI_FORMAT_R16G16B16A16_FLOAT,SU);lightBS=view(d,lightB);uav(lightB,lightBU);
        normals=tex(d,w,h,DXGI_FORMAT_R32G32B32A32_FLOAT,SU);normalsS=view(d,normals);uav(normals,normalsU);result=tex(d,w,h,DXGI_FORMAT_R10G10B10A2_UNORM,D3D11_BIND_UNORDERED_ACCESS);uav(result,resultU);
        pyramid=tex(d,cw,ch,DXGI_FORMAT_R32G32_FLOAT,SU,6);pyramidS=view(d,pyramid);
        for(UINT l=0;l<6;l++){
            D3D11_SHADER_RESOURCE_VIEW_DESC s{};s.Format=DXGI_FORMAT_R32G32_FLOAT;s.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;s.Texture2D.MostDetailedMip=l;s.Texture2D.MipLevels=1;require(d->CreateShaderResourceView(pyramid.Get(),&s,levelS[l].ReleaseAndGetAddressOf()));
            D3D11_UNORDERED_ACCESS_VIEW_DESC u{};u.Format=s.Format;u.ViewDimension=D3D11_UAV_DIMENSION_TEXTURE2D;u.Texture2D.MipSlice=l;require(d->CreateUnorderedAccessView(pyramid.Get(),&u,levelU[l].ReleaseAndGetAddressOf()));
        }
    }
    void pass(ID3D11ComputeShader* s,UINT x,UINT y,std::initializer_list<ID3D11UnorderedAccessView*> outs,UINT level=0,ID3D11ShaderResourceView* finer=nullptr,ID3D11ShaderResourceView* light=nullptr,UINT rays=0,bool geometry=true){
        Config c{w,h,level,stats.updates,cw,ch,rays,0};ctx->UpdateSubresource(config.Get(),0,nullptr,&c,0,0);
        ID3D11ShaderResourceView* in[7]{upDepthS.Get(),upColorS.Get(),geometry?pyramidS.Get():nullptr,s==csInvert.Get()?nullptr:inverseS.Get(),finer,light,light?normalsS.Get():nullptr};
        ctx->CSSetShaderResources(0,7,in);ctx->CSSetConstantBuffers(0,1,config.GetAddressOf());std::vector<ID3D11UnorderedAccessView*> u(outs);ctx->CSSetUnorderedAccessViews(0,UINT(u.size()),u.data(),nullptr);
        ctx->CSSetShader(s,nullptr,0);ctx->Dispatch(x,y,1);
        ID3D11ShaderResourceView* noS[7]{};ID3D11UnorderedAccessView* noU[2]{};ctx->CSSetShaderResources(0,7,noS);ctx->CSSetUnorderedAccessViews(0,2,noU,nullptr);
    }
    void build(){
        pass(csInvert.Get(),(w+7)/8,(h+7)/8,{inverseU.Get()},0,nullptr,nullptr,0,false);
        pass(csLeaves.Get(),cw/8,ch/8,{levelU[0].Get()},0,nullptr,nullptr,0,false);
        for(UINT l=1;l<6;l++)pass(csReduce.Get(),((cw>>l)+7)/8,((ch>>l)+7)/8,{levelU[l].Get()},l,levelS[l-1].Get(),nullptr,0,false);
    }
    void trace(){
        const UINT x=(w+7)/8,y=(h+7)/8;
        if(!timing){ctx->Begin(disjoint.Get());ctx->End(stampA.Get());}
        build();pass(csLight.Get(),x,y,{lightAU.Get(),normalsU.Get()});pass(csSmooth1.Get(),x,y,{lightBU.Get()},0,nullptr,lightAS.Get());pass(csSmooth2.Get(),x,y,{resultU.Get()},0,nullptr,lightBS.Get());
        if(!timing){ctx->End(stampB.Get());ctx->End(disjoint.Get());timing=true;}
    }
    void pollTimer(){
        if(!timing)return;D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};UINT64 a=0,b=0;const UINT F=D3D11_ASYNC_GETDATA_DONOTFLUSH;
        if(ctx->GetData(disjoint.Get(),&d,sizeof d,F)!=S_OK||ctx->GetData(stampA.Get(),&a,8,F)!=S_OK||ctx->GetData(stampB.Get(),&b,8,F)!=S_OK)return;
        timing=false;if(!d.Disjoint&&d.Frequency)stats.traceMs=1000.0*double(b-a)/double(d.Frequency);
    }
    static bool map(ID3D11DeviceContext* c,Tex const& t,D3D11_MAPPED_SUBRESOURCE& m){auto r=c->Map(t.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);if(r==DXGI_ERROR_WAS_STILL_DRAWING)return false;require(r);return true;}

    void attach(ID3D11Texture2D* back,ID3D11Texture2D* depth,UINT gw){
        D3D11_TEXTURE2D_DESC a{},z{};back->GetDesc(&a);depth->GetDesc(&z);
        if(game&&a.Width==backDesc.Width&&a.Height==backDesc.Height&&a.Format==backDesc.Format&&z.Format==depthDesc.Format&&gw==w)return;
        if(a.Format!=DXGI_FORMAT_R8G8B8A8_UNORM&&a.Format!=DXGI_FORMAT_B8G8R8A8_UNORM)throw std::runtime_error("requires RGBA8 or BGRA8 SDR");
        if(a.Width!=z.Width||a.Height!=z.Height||a.ArraySize!=1||z.ArraySize!=1||a.MipLevels!=1||z.MipLevels!=1||a.SampleDesc.Count!=1||z.SampleDesc.Count!=1)throw std::runtime_error("unsupported depth or color dimensions");
        const bool d24=z.Format==DXGI_FORMAT_R24G8_TYPELESS||z.Format==DXGI_FORMAT_D24_UNORM_S8_UINT;
        if(!d24&&z.Format!=DXGI_FORMAT_R32_TYPELESS&&z.Format!=DXGI_FORMAT_D32_FLOAT)throw std::runtime_error("unsupported depth format");
        back->GetDevice(game.ReleaseAndGetAddressOf());game->GetImmediateContext(gameCtx.ReleaseAndGetAddressOf());backDesc=a;depthDesc=z;auto d=game.Get();
        require(d->CreateDeferredContext(0,deferred.ReleaseAndGetAddressOf()));
        require(d->CreateVertexShader(light_vs,sizeof light_vs,nullptr,vs.ReleaseAndGetAddressOf()));require(d->CreatePixelShader(light_shrink,sizeof light_shrink,nullptr,psShrink.ReleaseAndGetAddressOf()));require(d->CreatePixelShader(light_blend,sizeof light_blend,nullptr,psBlend.ReleaseAndGetAddressOf()));
        original=tex(d,a.Width,a.Height,a.Format,D3D11_BIND_SHADER_RESOURCE);originalS=view(d,original);fullDepth=tex(d,a.Width,a.Height,d24?DXGI_FORMAT_R24G8_TYPELESS:DXGI_FORMAT_R32_TYPELESS,D3D11_BIND_SHADER_RESOURCE);
        D3D11_SHADER_RESOURCE_VIEW_DESC v{};v.Format=d24?DXGI_FORMAT_R24_UNORM_X8_TYPELESS:DXGI_FORMAT_R32_FLOAT;v.ViewDimension=D3D11_SRV_DIMENSION_TEXTURE2D;v.Texture2D.MipLevels=1;require(d->CreateShaderResourceView(fullDepth.Get(),&v,fullDepthS.ReleaseAndGetAddressOf()));
        size(gw,std::clamp(gw*a.Height/a.Width,16u,512u));
        UINT dims[4]{w,h,0,0};D3D11_BUFFER_DESC b{};b.ByteWidth=16;b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;D3D11_SUBRESOURCE_DATA init{dims,0,0};require(d->CreateBuffer(&b,&init,shrinkSize.ReleaseAndGetAddressOf()));
        const UINT RS=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        for(auto& s:slots){
            s=Slot{};s.depth=tex(d,w,h,DXGI_FORMAT_R32_FLOAT,RS);s.color=tex(d,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,RS);s.light=tex(d,w,h,DXGI_FORMAT_R10G10B10A2_UNORM,D3D11_BIND_SHADER_RESOURCE);
            s.depthS=view(d,s.depth);s.colorS=view(d,s.color);s.lightS=view(d,s.light);require(d->CreateRenderTargetView(s.depth.Get(),nullptr,&s.depthR));require(d->CreateRenderTargetView(s.color.Get(),nullptr,&s.colorR));
            s.depthRead=tex(d,w,h,DXGI_FORMAT_R32_FLOAT,0);s.colorRead=tex(d,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0);s.lightRead=tex(dev.Get(),w,h,DXGI_FORMAT_R10G10B10A2_UNORM,0);
        }
        current=-1;tracing=false;stats.bytesIn=size_t(w)*h*8;stats.bytesOut=size_t(w)*h*4;
    }
    void screen(ID3D11PixelShader* ps,UINT vw,UINT vh,std::initializer_list<ID3D11RenderTargetView*> targets,std::initializer_list<ID3D11ShaderResourceView*> in){
        auto c=deferred.Get();std::vector<ID3D11RenderTargetView*> t(targets);std::vector<ID3D11ShaderResourceView*> r(in);
        c->ClearState();c->OMSetRenderTargets(UINT(t.size()),t.data(),nullptr);D3D11_VIEWPORT port{0,0,float(vw),float(vh),0,1};c->RSSetViewports(1,&port);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        c->VSSetShader(vs.Get(),nullptr,0);c->PSSetShader(ps,nullptr,0);c->PSSetConstantBuffers(0,1,shrinkSize.GetAddressOf());c->PSSetShaderResources(0,UINT(r.size()),r.data());c->Draw(3,0);c->ClearState();
    }
    void poll(){
        for(int i=0;i<3;i++){auto& s=slots[i];
            if(s.state==1&&!tracing){
                D3D11_MAPPED_SUBRESOURCE z{},c{};if(!map(gameCtx.Get(),s.depthRead,z))continue;
                if(!map(gameCtx.Get(),s.colorRead,c)){gameCtx->Unmap(s.depthRead.Get(),0);continue;}
                unsigned valid=0;for(UINT y=0;y<h;y+=2){auto row=reinterpret_cast<const float*>(static_cast<const char*>(z.pData)+size_t(z.RowPitch)*y);for(UINT x=0;x<w;x+=2)valid+=row[x]>0;}
                stats.points=valid*4;const bool usable=valid*20>=(w/2)*(h/2);
                if(usable){ctx->UpdateSubresource(upDepth.Get(),0,nullptr,z.pData,z.RowPitch,0);ctx->UpdateSubresource(upColor.Get(),0,nullptr,c.pData,c.RowPitch,0);}
                gameCtx->Unmap(s.depthRead.Get(),0);gameCtx->Unmap(s.colorRead.Get(),0);
                if(!usable){s.state=0;throw std::runtime_error("depth empty or cleared");}
                trace();ctx->CopyResource(s.lightRead.Get(),result.Get());ctx->Flush();s.state=2;tracing=true;
            }else if(s.state==2){
                D3D11_MAPPED_SUBRESOURCE m{};if(!map(ctx.Get(),s.lightRead,m))continue;
                gameCtx->UpdateSubresource(s.light.Get(),0,nullptr,m.pData,m.RowPitch,0);ctx->Unmap(s.lightRead.Get(),0);
                if(current>=0)slots[current].state=0;current=i;s.state=3;tracing=false;++stats.updates;
            }
        }
        pollTimer();
    }
    // Call once per present on the game's render thread. Returns true when light was blended.
    bool tick(ID3D11Texture2D* back,ID3D11Texture2D* depth,int scale,unsigned frame){
        auto began=Clock::now();attach(back,depth,scale<=25?192u:scale<=50?256u:320u);poll();
        auto c=deferred.Get();c->CopyResource(fullDepth.Get(),depth);c->CopyResource(original.Get(),back);
        for(auto& s:slots)if(!s.state){
            screen(psShrink.Get(),w,h,{s.depthR.Get(),s.colorR.Get()},{originalS.Get(),nullptr,nullptr,fullDepthS.Get()});
            c->CopyResource(s.depthRead.Get(),s.depth.Get());c->CopyResource(s.colorRead.Get(),s.color.Get());s.state=1;s.frame=frame;s.at=began;break;
        }
        bool shown=false;
        if(current>=0&&std::chrono::duration<double,std::milli>(began-slots[current].at).count()<=maxAgeMs){
            auto& s=slots[current];stats.age=frame-s.frame;ComPtr<ID3D11RenderTargetView> target;require(game->CreateRenderTargetView(back,nullptr,&target));
            screen(psBlend.Get(),backDesc.Width,backDesc.Height,{target.Get()},{originalS.Get(),s.lightS.Get(),s.colorS.Get(),fullDepthS.Get(),s.depthS.Get()});shown=true;
        }
        ComPtr<ID3D11CommandList> list;require(c->FinishCommandList(FALSE,&list));gameCtx->ExecuteCommandList(list.Get(),TRUE);
        stats.submitMs=std::chrono::duration<double,std::milli>(Clock::now()-began).count();return shown;
    }
};
}
