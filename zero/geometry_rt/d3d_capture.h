#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <d3d11.h>
#include <wrl/client.h>
#undef near
#undef far
#include "core.h"
namespace zero::geometry {
using Microsoft::WRL::ComPtr;
inline void require(HRESULT hr){if(FAILED(hr))throw std::runtime_error("D3D11 capture failure: "+std::to_string(uint32_t(hr)));}
inline std::vector<std::byte> readback(ID3D11DeviceContext* ctx, ID3D11Buffer* buffer){
    if(!ctx||!buffer||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)throw std::runtime_error("immediate context required");
    D3D11_BUFFER_DESC desc{};buffer->GetDesc(&desc);
    if(!desc.ByteWidth||desc.ByteWidth>128u*1024*1024)throw std::runtime_error("buffer budget");
    std::vector<std::byte> bytes(desc.ByteWidth);
    ComPtr<ID3D11Device> device;ctx->GetDevice(&device);
    desc.Usage=D3D11_USAGE_STAGING;desc.BindFlags=0;desc.CPUAccessFlags=D3D11_CPU_ACCESS_READ;desc.MiscFlags=0;desc.StructureByteStride=0;
    ComPtr<ID3D11Buffer> staging;require(device->CreateBuffer(&desc,nullptr,&staging));
    ctx->CopyResource(staging.Get(),buffer);
    D3D11_MAPPED_SUBRESOURCE mapped{};require(ctx->Map(staging.Get(),0,D3D11_MAP_READ,0,&mapped));
    std::memcpy(bytes.data(),mapped.pData,bytes.size());ctx->Unmap(staging.Get(),0);
    return bytes;
}
// Call before a known indexed draw, on its owning render thread. Explicitly
// supplied position slot and byte offset must be verified against the input layout.
inline Mesh capture_indexed(ID3D11DeviceContext* ctx,UINT slot,UINT position,UINT count,UINT first,INT base){
    if(!ctx||slot>=D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT)throw std::runtime_error("invalid context/slot");
    D3D11_PRIMITIVE_TOPOLOGY topo{};ctx->IAGetPrimitiveTopology(&topo);
    if(topo!=D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST)throw std::runtime_error("unsupported topology");
    ComPtr<ID3D11Buffer> vb,ib;UINT stride=0,vo=0,io=0;DXGI_FORMAT format{};
    ctx->IAGetVertexBuffers(slot,1,vb.GetAddressOf(),&stride,&vo);
    ctx->IAGetIndexBuffer(ib.GetAddressOf(),&format,&io);
    if(format!=DXGI_FORMAT_R16_UINT&&format!=DXGI_FORMAT_R32_UINT)throw std::runtime_error("unsupported index format");
    Draw d{stride,position,first,count,format==DXGI_FORMAT_R16_UINT?2u:4u,base,vo,io};
    auto v=readback(ctx,vb.Get()),i=readback(ctx,ib.Get());return decode(v,i,d);
}
}
