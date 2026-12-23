#pragma once
#include "d3d_capture.h"
#include <dxgi.h>
#include "../build/geometry_shader.h"
namespace zero::geometry {
struct GpuNode {V lo;uint32_t skip;V hi;uint32_t leaf;};
struct GpuFace {V a;uint32_t material;V e;float pad;V f;float pad2;};
struct GpuRay {V o;float pad;V d;float pad2;};
struct GpuHit {float distance;uint32_t id,material,pad;};
static_assert(sizeof(GpuNode)==32 && sizeof(GpuFace)==48 && sizeof(GpuRay)==32 && sizeof(GpuHit)==16);
struct GpuQuery {
    ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> ctx;
    explicit GpuQuery(bool fermi){
        if(!fermi){require(D3D11CreateDevice(nullptr,D3D_DRIVER_TYPE_WARP,nullptr,0,nullptr,0,D3D11_SDK_VERSION,&device,nullptr,&ctx));return;}
        ComPtr<IDXGIFactory1> factory;require(CreateDXGIFactory1(IID_PPV_ARGS(&factory)));
        for(UINT i=0;;i++){
            ComPtr<IDXGIAdapter1> adapter;auto hr=factory->EnumAdapters1(i,&adapter);
            if(hr==DXGI_ERROR_NOT_FOUND)break;require(hr);
            DXGI_ADAPTER_DESC1 desc{};require(adapter->GetDesc1(&desc));
            if(desc.VendorId!=0x10de||desc.DeviceId!=0x1081||desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;
            D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
            require(D3D11CreateDevice(adapter.Get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,0,&level,1,D3D11_SDK_VERSION,&device,nullptr,&ctx));return;
        }
        throw std::runtime_error("GTX 570 unavailable; no fallback");
    }
    template<class T> ComPtr<ID3D11ShaderResourceView> upload(const std::vector<T>& a) {
        D3D11_BUFFER_DESC d{};d.ByteWidth=UINT(a.size()*sizeof(T));d.BindFlags=D3D11_BIND_SHADER_RESOURCE;d.Usage=D3D11_USAGE_IMMUTABLE;
        d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;d.StructureByteStride=sizeof(T);
        D3D11_SUBRESOURCE_DATA init{a.data(),0,0};ComPtr<ID3D11Buffer> b;require(device->CreateBuffer(&d,&init,&b));
        D3D11_SHADER_RESOURCE_VIEW_DESC desc{};desc.ViewDimension=D3D11_SRV_DIMENSION_BUFFER;desc.Buffer.NumElements=UINT(a.size());
        ComPtr<ID3D11ShaderResourceView> v;require(device->CreateShaderResourceView(b.Get(),&desc,&v));return v;
    }
    std::vector<GpuHit> trace(const rt::World& world,const std::vector<GpuRay>& rays){
        if(world.nodes.empty()||rays.empty()||rays.size()>1000000)throw std::runtime_error("empty/budget");
        std::vector<GpuNode> nodes(world.nodes.size());
        std::vector<GpuFace> faces;for(auto& t:world.tris)faces.push_back({t.a,uint32_t(t.material),t.e,0,t.f,0});
        uint32_t end=uint32_t(faces.size());
        for(int i=int(nodes.size())-1;i>=0;i--){
            auto& n=world.nodes[i];uint32_t leaf=0,skip=uint32_t(i+1);
            if(n.packet>=0){auto first=uint32_t(n.first),len=end-first;if(!len||len>8)throw std::runtime_error("leaf");leaf=(first<<4)|len;end=first;}
            else{if(n.left!=i+1||nodes[n.left].skip!=uint32_t(n.right))throw std::runtime_error("preorder");skip=nodes[n.right].skip;}
            nodes[i]={n.box.lo,skip,n.box.hi,leaf};
        }
        if(end||nodes.front().skip!=nodes.size())throw std::runtime_error("root");
        auto n=upload(nodes),f=upload(faces),r=upload(rays);
        ComPtr<ID3D11ComputeShader> shader;require(device->CreateComputeShader(geometry_shader,sizeof(geometry_shader),nullptr,&shader));
        D3D11_BUFFER_DESC d{};d.ByteWidth=UINT(rays.size()*sizeof(GpuHit));d.BindFlags=D3D11_BIND_UNORDERED_ACCESS;d.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;d.StructureByteStride=sizeof(GpuHit);
        ComPtr<ID3D11Buffer> out;require(device->CreateBuffer(&d,nullptr,&out));
        D3D11_UNORDERED_ACCESS_VIEW_DESC ud{};ud.ViewDimension=D3D11_UAV_DIMENSION_BUFFER;ud.Buffer.NumElements=UINT(rays.size());
        ComPtr<ID3D11UnorderedAccessView> u;require(device->CreateUnorderedAccessView(out.Get(),&ud,&u));
        uint32_t cfg[4]{uint32_t(nodes.size()),uint32_t(rays.size()),0,0};
        D3D11_BUFFER_DESC cd{};cd.ByteWidth=16;cd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA init{cfg,0,0};ComPtr<ID3D11Buffer> cb;require(device->CreateBuffer(&cd,&init,&cb));
        ID3D11ShaderResourceView* views[]{n.Get(),f.Get(),r.Get()};
        ctx->CSSetShader(shader.Get(),nullptr,0);ctx->CSSetShaderResources(0,3,views);ctx->CSSetConstantBuffers(0,1,cb.GetAddressOf());ctx->CSSetUnorderedAccessViews(0,1,u.GetAddressOf(),nullptr);
        ctx->Dispatch(UINT((rays.size()+63)/64),1,1);
        ctx->ClearState();
        auto bytes=readback(ctx.Get(),out.Get());std::vector<GpuHit> result(rays.size());std::memcpy(result.data(),bytes.data(),bytes.size());return result;
    }
};
}
