#include <windows.h>
#include <mmsystem.h>
#include <dwmapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <d3dcompiler.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <algorithm>
#include <shellapi.h>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <cwctype>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#include <array>
#include <atomic>
#include <deque>
#include <memory>
#include <cmath>
#include <dxgi1_4.h>
#include <setupapi.h>
#include <devpropdef.h>
#include <sstream>
#include <mutex>
#include <map>
#include <optional>
#include <exception>
#include <stop_token>
#include <fstream>
#include <filesystem>
#include "scheduler.h"
#include "shaders.h"
#include "sensors.h"
#include "cpu_motion.h"

using winrt::com_ptr;
using winrt::check_hresult;
using namespace winrt::Windows::Graphics::Capture;
using namespace winrt::Windows::Graphics::DirectX;
using namespace winrt::Windows::Graphics::DirectX::Direct3D11;
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;

static void require(bool ok,const char* message) { if(!ok) throw std::runtime_error(message); }
static double ms(Clock::duration d) { return std::chrono::duration<double,std::milli>(d).count(); }
static std::wstring lower(std::wstring s) { for(auto& c:s)c=static_cast<wchar_t>(std::towlower(c)); return s; }

struct Adapter { com_ptr<IDXGIAdapter1> ptr; DXGI_ADAPTER_DESC1 desc{}; };
static std::vector<Adapter> adapters() {
    com_ptr<IDXGIFactory1> f;
    check_hresult(CreateDXGIFactory1(__uuidof(IDXGIFactory1),f.put_void()));
    std::vector<Adapter> result;
    for(UINT i=0;;++i) {
        Adapter a; HRESULT hr=f->EnumAdapters1(i,a.ptr.put());
        if(hr==DXGI_ERROR_NOT_FOUND) break;
        check_hresult(hr); check_hresult(a.ptr->GetDesc1(&a.desc)); result.push_back(std::move(a));
    }
    return result;
}
static std::vector<DXGI_OUTPUT_DESC> outputs(Adapter const& a) {
    std::vector<DXGI_OUTPUT_DESC> out;
    for(UINT i=0;;++i) {
        com_ptr<IDXGIOutput> o; HRESULT hr=a.ptr->EnumOutputs(i,o.put());
        if(hr==DXGI_ERROR_NOT_FOUND)break;
        check_hresult(hr); DXGI_OUTPUT_DESC d{}; check_hresult(o->GetDesc(&d));
        if(d.AttachedToDesktop)out.push_back(d);
    }
    return out;
}
// Read PCI bus properties only if the display device uniquely matches the DXGI PCI IDs.
// Device properties are snapshots, not a throughput benchmark.
static std::wstring pci_link(DXGI_ADAPTER_DESC1 const& d,bool print=true,const char* role=nullptr) {
    constexpr GUID display{0x4d36e968,0xe325,0x11ce,{0xbf,0xc1,0x08,0x00,0x2b,0xe1,0x03,0x18}};
    constexpr GUID pci{0x3ab22e31,0x8264,0x4b4e,{0x9a,0xf5,0xa8,0xd2,0xd8,0xe3,0x3e,0x62}};
    HDEVINFO set=SetupDiGetClassDevsW(&display,nullptr,nullptr,DIGCF_PRESENT);
    if(set==INVALID_HANDLE_VALUE)return L"PCIe unavailable";
    struct Guard { HDEVINFO h; ~Guard(){SetupDiDestroyDeviceInfoList(h);} } guard{set};
    wchar_t key[64]{};swprintf_s(key,L"PCI\\VEN_%04X&DEV_%04X&SUBSYS_%08X",d.VendorId,d.DeviceId,d.SubSysId);
    SP_DEVINFO_DATA chosen{};unsigned matches=0;
    for(DWORD i=0;;++i){
        SP_DEVINFO_DATA item{};item.cbSize=sizeof(item);
        if(!SetupDiEnumDeviceInfo(set,i,&item))break;
        wchar_t id[1024]{};
        if(SetupDiGetDeviceInstanceIdW(set,&item,id,1024,nullptr)&&lower(id).starts_with(lower(key))){chosen=item;++matches;}
    }
    if(matches!=1){if(print)std::wcout<<L"    PCIe snapshot unavailable (no unique PnP match)\n";return L"PCIe unavailable";}
    auto prop=[&](DWORD index){
        DEVPROPKEY k{pci,index};DEVPROPTYPE type=0;DWORD value=0;
        return SetupDiGetDevicePropertyW(set,&chosen,&k,&type,reinterpret_cast<PBYTE>(&value),sizeof(value),nullptr,0)
            &&type==DEVPROP_TYPE_UINT32?value:0u;
    };
    DWORD speed=prop(9),width=prop(10),maxSpeed=prop(11),maxWidth=prop(12);
    if(role)std::cout<<"PCIE "<<role<<" genCode="<<speed<<" lanes="<<width<<" maxCode="<<maxSpeed<<" maxLanes="<<maxWidth<<std::endl;
    if(print){if(speed&&width)std::wcout<<L"    PCIe current generation code="<<speed<<L" x"<<width<<L" (PnP snapshot; may idle down)\n";else std::wcout<<L"    PCIe current link unavailable\n";if(maxSpeed&&maxWidth)std::wcout<<L"    PCIe maximum device link code="<<maxSpeed<<L" x"<<maxWidth<<L"\n";}
    return speed&&width?L"PCIe G"+std::to_wstring(speed)+L" ×"+std::to_wstring(width)+L" snapshot":L"PCIe unavailable";
}
static void list(std::vector<Adapter> const& all) {
    for(size_t i=0;i<all.size();++i) {
        auto const& a=all[i]; auto const& d=a.desc;
        std::wcout<<i<<L": "<<d.Description<<L" vendor=0x"<<std::hex<<d.VendorId
          <<L" device=0x"<<d.DeviceId<<L" subsys=0x"<<d.SubSysId<<std::dec<<L" dedicated MiB="<<d.DedicatedVideoMemory/(1024*1024)
          <<((d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)?L" [software]":L"")<<L"\n";
        if(!(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)) {
            pci_link(d);
            auto desc=lower(d.Description);
            if(desc.find(L"gtx 570")!=std::wstring::npos)std::wcout<<L"    Architecture: Fermi (model identification)\n";
            if(desc.find(L"rx 5700")!=std::wstring::npos)std::wcout<<L"    Architecture: RDNA 1 (model identification)\n";
            D3D_FEATURE_LEVEL request=D3D_FEATURE_LEVEL_11_0,actual{};
            com_ptr<ID3D11Device> test;
            HRESULT hr=D3D11CreateDevice(a.ptr.get(),D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,&request,1,D3D11_SDK_VERSION,test.put(),&actual,nullptr);
            std::wcout<<L"    FL11_0 device creation: "<<(SUCCEEDED(hr)?L"passed":L"failed")<<L"\n";
        }
        com_ptr<IDXGIAdapter3> modern;
        if(SUCCEEDED(a.ptr->QueryInterface(__uuidof(IDXGIAdapter3),modern.put_void()))){
            DXGI_QUERY_VIDEO_MEMORY_INFO info{};
            if(SUCCEEDED(modern->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info)))
                std::wcout<<L"    budget MiB="<<info.Budget/(1024*1024)<<L" used by enumerator MiB="<<info.CurrentUsage/(1024*1024)<<L"\n";
        }
        for(auto const& o:outputs(a))std::wcout<<L"    output "<<o.DeviceName<<L" ("
          <<o.DesktopCoordinates.left<<L","<<o.DesktopCoordinates.top<<L")\n";
    }
}
static int unique_vendor(std::vector<Adapter> const& all,UINT vendor) {
    int found=-1;
    for(size_t i=0;i<all.size();++i)if(all[i].desc.VendorId==vendor && !(all[i].desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)) {
        require(found<0,"Multiple matching GPUs; specify indices from --list."); found=static_cast<int>(i);
    }
    require(found>=0,"Required vendor not found; specify indices from --list."); return found;
}
struct Gpu { com_ptr<ID3D11Device> dev; com_ptr<ID3D11DeviceContext> ctx; };
// Ask the scheduler to run our short copies ahead of the game's queued work.
// Relative thread priority only; no process priority class or elevation.
static void raise_priority(Gpu const& g,const char* role){
    auto dxgi=g.dev.as<IDXGIDevice>();INT before=0,after=0;
    dxgi->GetGPUThreadPriority(&before);HRESULT hr=dxgi->SetGPUThreadPriority(7);dxgi->GetGPUThreadPriority(&after);
    std::cout<<"GPU PRIORITY "<<role<<" before="<<before<<" after="<<after<<" result=0x"<<std::hex<<static_cast<unsigned>(hr)<<std::dec<<std::endl;
}
static Gpu make_gpu(IDXGIAdapter* adapter,bool warp) {
    Gpu g; D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0, got{};
    check_hresult(D3D11CreateDevice(adapter,warp?D3D_DRIVER_TYPE_WARP:D3D_DRIVER_TYPE_UNKNOWN,
      nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,&level,1,D3D11_SDK_VERSION,g.dev.put(),&got,g.ctx.put()));
    require(got>=D3D_FEATURE_LEVEL_11_0,"Feature level 11_0 required."); return g;
}
static com_ptr<ID3D11Texture2D> texture(Gpu const& g,UINT w,UINT h,DXGI_FORMAT fmt,UINT binds,
                                     bool staging=false) {
    D3D11_TEXTURE2D_DESC d{}; d.Width=w; d.Height=h; d.MipLevels=1; d.ArraySize=1;
    d.Format=fmt; d.SampleDesc.Count=1; d.Usage=staging?D3D11_USAGE_STAGING:D3D11_USAGE_DEFAULT;
    d.BindFlags=binds; d.CPUAccessFlags=staging?D3D11_CPU_ACCESS_READ:0;
    com_ptr<ID3D11Texture2D> t; check_hresult(g.dev->CreateTexture2D(&d,nullptr,t.put())); return t;
}
static com_ptr<ID3D11ShaderResourceView> srv(Gpu const& g,ID3D11Texture2D* t) {
    com_ptr<ID3D11ShaderResourceView> v; check_hresult(g.dev->CreateShaderResourceView(t,nullptr,v.put())); return v;
}
static com_ptr<ID3D11UnorderedAccessView> uav(Gpu const& g,ID3D11Texture2D* t) {
    com_ptr<ID3D11UnorderedAccessView> v; check_hresult(g.dev->CreateUnorderedAccessView(t,nullptr,v.put())); return v;
}
static com_ptr<ID3D11ComputeShader> shader(Gpu const& g,const char* entry) {
    // Bytecode is device independent. Reuse it across capture-size changes and adapters.
    static std::mutex mutex;static std::map<std::string,com_ptr<ID3DBlob>> cache;
    com_ptr<ID3DBlob> code;
    {std::lock_guard lock(mutex);auto found=cache.find(entry);
        if(found!=cache.end())code=found->second;
        else{com_ptr<ID3DBlob> errors;
            HRESULT hr=D3DCompile(kShaders,sizeof(kShaders)-1,"mirage.hlsl",nullptr,nullptr,entry,"cs_5_0",
                D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_OPTIMIZATION_LEVEL3,0,code.put(),errors.put());
            if(FAILED(hr)&&errors)std::cerr<<static_cast<const char*>(errors->GetBufferPointer())<<"\n";
            check_hresult(hr);cache.emplace(entry,code);
        }
    }
    com_ptr<ID3D11ComputeShader> cs;
    check_hresult(g.dev->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,cs.put()));
    return cs;
}

static com_ptr<ID3D11SamplerState> linear_clamp(Gpu const& g){
    D3D11_SAMPLER_DESC d{};d.Filter=D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
    d.AddressU=d.AddressV=d.AddressW=D3D11_TEXTURE_ADDRESS_CLAMP;
    d.ComparisonFunc=D3D11_COMPARISON_NEVER;d.MaxAnisotropy=1;d.MaxLOD=D3D11_FLOAT32_MAX;
    com_ptr<ID3D11SamplerState> sampler;check_hresult(g.dev->CreateSamplerState(&d,sampler.put()));return sampler;
}

static double budget_usage(Gpu const& g){
    auto dxgi=g.dev.as<IDXGIDevice>();com_ptr<IDXGIAdapter> a;check_hresult(dxgi->GetAdapter(a.put()));
    com_ptr<IDXGIAdapter3> modern;DXGI_QUERY_VIDEO_MEMORY_INFO m{};
    if(SUCCEEDED(a->QueryInterface(__uuidof(IDXGIAdapter3),modern.put_void()))&&SUCCEEDED(modern->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&m))&&m.Budget>0)return double(m.CurrentUsage)/double(m.Budget);
    return -1;
}
struct MemorySample{
    double local=-1,nonlocal=-1,localBudget=-1,capacity=-1;
    int resident=-1,shared=-1,evicted=-1;
};
static MemorySample memory_sample(Gpu const& g,std::vector<IDXGIResource*> const& resources){
    MemorySample out;auto device=g.dev.as<IDXGIDevice>();com_ptr<IDXGIAdapter> adapter;
    if(FAILED(device->GetAdapter(adapter.put())))return out;
    DXGI_ADAPTER_DESC desc{};if(SUCCEEDED(adapter->GetDesc(&desc)))out.capacity=double(desc.DedicatedVideoMemory)/1048576.0;
    auto modern=adapter.try_as<IDXGIAdapter3>();
    if(modern){
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if(SUCCEEDED(modern->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&info))){out.local=double(info.CurrentUsage)/1048576.0;out.localBudget=double(info.Budget)/1048576.0;}
        if(SUCCEEDED(modern->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL,&info)))out.nonlocal=double(info.CurrentUsage)/1048576.0;
    }
    if(!resources.empty()){
        std::vector<IUnknown*> unknown(resources.begin(),resources.end());
        std::vector<DXGI_RESIDENCY> status(resources.size());
        if(SUCCEEDED(device->QueryResourceResidency(unknown.data(),status.data(),static_cast<UINT>(status.size())))){
            out.resident=out.shared=out.evicted=0;
            for(auto value:status){if(value==DXGI_RESIDENCY_FULLY_RESIDENT)++out.resident;else if(value==DXGI_RESIDENCY_RESIDENT_IN_SHARED_MEMORY)++out.shared;else if(value==DXGI_RESIDENCY_EVICTED_TO_DISK)++out.evicted;}
        }
    }
    return out;
}
static void budget_guard(Gpu const& g,UINT64 needed) {
    auto dxgi=g.dev.as<IDXGIDevice>();com_ptr<IDXGIAdapter> a;check_hresult(dxgi->GetAdapter(a.put()));
    com_ptr<IDXGIAdapter3> modern;
    if(SUCCEEDED(a->QueryInterface(__uuidof(IDXGIAdapter3),modern.put_void()))){
        DXGI_QUERY_VIDEO_MEMORY_INFO m{};
        if(SUCCEEDED(modern->QueryVideoMemoryInfo(0,DXGI_MEMORY_SEGMENT_GROUP_LOCAL,&m))&&m.Budget>0)
            require(m.CurrentUsage<m.Budget&&needed<=m.Budget-m.CurrentUsage,"Insufficient reported local video memory budget for capture buffers.");
    }
}
struct GpuTimer {
    struct Slot { com_ptr<ID3D11Query> disjoint,begin,end;bool pending=false; };
    Gpu const& g;std::array<Slot,8> slots;int active=-1;size_t cursor=0;
    unsigned missed=0,failed=0,disjointCount=0;
    bool init(Slot& s){
        s=Slot{};
        D3D11_QUERY_DESC d{D3D11_QUERY_TIMESTAMP_DISJOINT,0};
        if(FAILED(g.dev->CreateQuery(&d,s.disjoint.put())))return false;
        d.Query=D3D11_QUERY_TIMESTAMP;
        return SUCCEEDED(g.dev->CreateQuery(&d,s.begin.put()))&&SUCCEEDED(g.dev->CreateQuery(&d,s.end.put()));
    }
    explicit GpuTimer(Gpu const& gpu):g(gpu){for(auto& s:slots)if(!init(s))++failed;}
    void start(){
        for(size_t n=0;n<slots.size();++n){
            auto i=(cursor+n)%slots.size();auto& s=slots[i];
            if(s.pending||!s.disjoint||!s.begin||!s.end)continue;
            active=static_cast<int>(i);cursor=i;g.ctx->Begin(s.disjoint.get());g.ctx->End(s.begin.get());return;
        }
        ++missed;
    }
    unsigned pending_count()const{unsigned n=0;for(auto const& s:slots)if(s.pending)++n;return n;}
    void stop(){
        if(active<0)return;auto& s=slots[static_cast<size_t>(active)];
        g.ctx->End(s.end.get());g.ctx->End(s.disjoint.get());s.pending=true;active=-1;cursor=(cursor+1)%slots.size();
    }
    void collect(double& total,unsigned& count){
        for(auto& s:slots)if(s.pending){
            D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};UINT64 a=0,b=0;
            auto flags=D3D11_ASYNC_GETDATA_DONOTFLUSH;
            HRESULT hr=g.ctx->GetData(s.disjoint.get(),&d,sizeof(d),flags);
            if(hr==S_OK)hr=g.ctx->GetData(s.begin.get(),&a,sizeof(a),flags);
            if(hr==S_OK)hr=g.ctx->GetData(s.end.get(),&b,sizeof(b),flags);
            if(hr==S_FALSE)continue;
            s.pending=false;
            if(hr!=S_OK){++failed;init(s);continue;}
            if(!d.Disjoint&&d.Frequency&&b>a){total+=double(b-a)*1000.0/double(d.Frequency);++count;}else ++disjointCount;
        }
    }
};
struct Pipeline {
    Gpu const& source; Gpu const& fg; UINT w,h,bw,bh;
    com_ptr<ID3D11Texture2D> stage,frames[3],uploadFrames[3],motion,result;
    com_ptr<ID3D11ShaderResourceView> input[3],motionView;
    com_ptr<ID3D11UnorderedAccessView> motionWrite,resultWrite;
    com_ptr<ID3D11ComputeShader> estimate,estimateFast,estimateCache,interpolate;
    com_ptr<ID3D11Buffer> constants;
    bool dynamicUpload=false;
    Pipeline(Gpu const& s,Gpu const& f,UINT width,UINT height,bool diagnostic=true,bool preferDynamic=true):source(s),fg(f),w(width),h(height),
      bw((w+15)/16),bh((h+15)/16) {
        require(w>0&&h>0&&w<=4096&&h<=4096,"Unsupported capture dimensions.");
        // Conservative allocation preflight; not a reservation or a complete WDDM budget controller.
        UINT64 frameBytes=UINT64(w)*h*4;
        if(diagnostic)budget_guard(s,frameBytes*2);
        budget_guard(f,frameBytes*8+UINT64(bw)*bh*16);
        if(diagnostic)stage=texture(s,w,h,DXGI_FORMAT_B8G8R8A8_UNORM,0,true);
        // Keep shader inputs in DEFAULT resources regardless of CPU upload strategy.
        // DYNAMIC allocations are upload-only; the immediate context orders their GPU copy
        // before any shader reads. DEFAULT is a GPU-friendly usage, not a VRAM residency guarantee.
        if(preferDynamic){
            D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=h;d.MipLevels=1;d.ArraySize=1;
            d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DYNAMIC;
            d.BindFlags=D3D11_BIND_SHADER_RESOURCE;d.CPUAccessFlags=D3D11_CPU_ACCESS_WRITE;
            dynamicUpload=true;
            for(int i=0;i<3;++i){
                if(FAILED(f.dev->CreateTexture2D(&d,nullptr,uploadFrames[i].put()))){
                    dynamicUpload=false;break;
                }
            }
        }
        if(!dynamicUpload)for(auto& t:uploadFrames)t=nullptr;
        for(int i=0;i<3;++i){
            frames[i]=texture(f,w,h,DXGI_FORMAT_B8G8R8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);
            input[i]=srv(f,frames[i].get());
        }
        motion=texture(f,bw,bh,DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS);
        motionView=srv(f,motion.get()); motionWrite=uav(f,motion.get());
        result=texture(f,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_UNORDERED_ACCESS|D3D11_BIND_SHADER_RESOURCE);
        resultWrite=uav(f,result.get());
        interpolate=shader(f,"Interpolate");
        D3D11_BUFFER_DESC d{}; d.ByteWidth=32; d.Usage=D3D11_USAGE_DEFAULT; d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        check_hresult(f.dev->CreateBuffer(&d,nullptr,constants.put()));
    }
    UINT quality=0,block=16;bool fastKernel=true,blendFallback=false,refine=false,occlusion=false,cacheKernel=false,edges=false;
    void warm_estimator(bool enhanced=false){
        bool fast=fastKernel&&quality==0&&block==32&&!enhanced;
        if(cacheKernel&&fast){if(!estimateCache)estimateCache=shader(fg,"EstimateCache");}
        else{auto& kernel=fast?estimateFast:estimate;if(!kernel)kernel=shader(fg,fast?"EstimateFast":"Estimate");}
    }
    // Replace the estimated field with CPU vectors, one per 16-pixel block.
    // The caller sets block=16 and generates with reuseMotion.
    void set_motion(CpuMotion const& cpu){
        require(UINT(cpu.width())==bw&&UINT(cpu.height())==bh,"CPU motion size mismatch.");
        fg.ctx->UpdateSubresource(motion.get(),0,nullptr,cpu.texels.data(),bw*16,0);
    }
    void upload_cpu(const uint8_t* bytes,int slot,UINT pitch=0) {
        if(!pitch)pitch=w*4;
        if(dynamicUpload){
            D3D11_MAPPED_SUBRESOURCE map{};
            check_hresult(fg.ctx->Map(uploadFrames[slot].get(),0,D3D11_MAP_WRITE_DISCARD,0,&map));
            const size_t row=size_t(w)*4;
            if(map.RowPitch==row&&pitch==row)std::memcpy(map.pData,bytes,row*h);
            else for(UINT y=0;y<h;++y)std::memcpy(static_cast<uint8_t*>(map.pData)+size_t(y)*map.RowPitch,bytes+size_t(y)*pitch,row);
            fg.ctx->Unmap(uploadFrames[slot].get(),0);
            fg.ctx->CopyResource(frames[slot].get(),uploadFrames[slot].get());
        }else fg.ctx->UpdateSubresource(frames[slot].get(),0,nullptr,bytes,pitch,0);
        check_hresult(fg.dev->GetDeviceRemovedReason());
    }
    double upload(ID3D11Texture2D* src,int slot) {
        D3D11_TEXTURE2D_DESC d{}; src->GetDesc(&d);
        require(d.Width>=w&&d.Height>=h&&d.Format==DXGI_FORMAT_B8G8R8A8_UNORM&&d.SampleDesc.Count==1,
                "Capture texture changed format or size; restart.");
        auto t=Clock::now(); D3D11_BOX box{0,0,0,w,h,1};
        source.ctx->CopySubresourceRegion(stage.get(),0,0,0,0,src,0,&box);
        D3D11_MAPPED_SUBRESOURCE m{};
        check_hresult(source.ctx->Map(stage.get(),0,D3D11_MAP_READ,0,&m));
        try{upload_cpu(static_cast<const uint8_t*>(m.pData),slot,m.RowPitch);}
        catch(...){source.ctx->Unmap(stage.get(),0);throw;}
        source.ctx->Unmap(stage.get(),0);
        check_hresult(source.dev->GetDeviceRemovedReason());
        check_hresult(fg.dev->GetDeviceRemovedReason());
        return ms(Clock::now()-t);
    }
    void clear() {
        ID3D11ShaderResourceView* nulls[3]{};
        ID3D11UnorderedAccessView* u[2]{};
        fg.ctx->CSSetShaderResources(0,3,nulls);
        ID3D11ShaderResourceView* none=nullptr;fg.ctx->CSSetShaderResources(5,1,&none);
        fg.ctx->CSSetUnorderedAccessViews(0,2,u,nullptr);
        fg.ctx->CSSetShader(nullptr,nullptr,0);
    }
    void generate(int prev,int next,bool midpoint,UINT marker=0,UINT phase=0,bool reuseMotion=false,int history=-1,ID3D11UnorderedAccessView* target=nullptr) {
        require(phase<=4&&(!reuseMotion||midpoint),"Invalid temporal phase.");
        UINT flags=(blendFallback?1u:0u)|(refine?2u:0u)|(occlusion?4u:0u)|(occlusion&&history>=0?8u:0u)|(edges?16u:0u);
        UINT config[8]{w,h,midpoint?1u:0u,quality,block,marker,flags,phase};
        fg.ctx->UpdateSubresource(constants.get(),0,nullptr,config,0,0);
        ID3D11Buffer* c=constants.get(); fg.ctx->CSSetConstantBuffers(0,1,&c);
        ID3D11ShaderResourceView* in[3]{input[prev].get(),input[next].get(),nullptr};
        if(midpoint&&!reuseMotion) {
            ID3D11UnorderedAccessView* o=motionWrite.get();
            fg.ctx->CSSetShaderResources(0,2,in); fg.ctx->CSSetUnorderedAccessViews(0,1,&o,nullptr);
            bool fast=fastKernel&&quality==0&&block==32&&!refine;
            if(cacheKernel&&fast){
                if(!estimateCache)estimateCache=shader(fg,"EstimateCache");
                fg.ctx->CSSetShader(estimateCache.get(),nullptr,0);fg.ctx->Dispatch((w+31)/32,(h+31)/32,1);
            }else{
                auto& kernel=fast?estimateFast:estimate;
                if(!kernel)kernel=shader(fg,fast?"EstimateFast":"Estimate");
                fg.ctx->CSSetShader(kernel.get(),nullptr,0);
                const UINT groupY=fast?4u:8u;
                fg.ctx->Dispatch(((w+block-1)/block+7)/8,((h+block-1)/block+groupY-1)/groupY,1);
            }clear();
        }
        if(midpoint)in[2]=motionView.get();
        if(midpoint&&occlusion&&history>=0){auto historyView=input[history].get();fg.ctx->CSSetShaderResources(5,1,&historyView);}
        ID3D11UnorderedAccessView* o=target?target:resultWrite.get();
        fg.ctx->CSSetShaderResources(0,3,in); fg.ctx->CSSetUnorderedAccessViews(1,1,&o,nullptr);
        fg.ctx->CSSetShader(interpolate.get(),nullptr,0);
        fg.ctx->Dispatch((w+15)/16,(h+7)/8,1); clear();
        check_hresult(fg.dev->GetDeviceRemovedReason());
    }
};

// Compare the untagged RGB content of a completed midpoint against both CPU
// endpoints. Source payloads are BGRA; shader output is RGBA.
struct ContentDifference{uint64_t pixels=0,differentPrev=0,differentNext=0;};
static ContentDifference measure_content(const uint8_t* rgba,UINT pitch,UINT w,UINT h,
    const std::vector<uint8_t>& prev,const std::vector<uint8_t>& next,bool marked){
    require(prev.size()==size_t(w)*h*4&&next.size()==prev.size(),"Content probe endpoint size mismatch.");
    ContentDifference d;
    for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){
        if(marked&&x<64&&y<24)continue;
        size_t k=(size_t(y)*w+x)*4;auto v=rgba+size_t(y)*pitch+x*4;
        auto same=[&](const std::vector<uint8_t>& p){return v[0]==p[k+2]&&v[1]==p[k+1]&&v[2]==p[k];};
        ++d.pixels;if(!same(prev))++d.differentPrev;if(!same(next))++d.differentNext;
    }
    return d;
}
struct Captured {
    UINT w=0,h=0;
    double readbackMs=0,copyMs=0,submitMs=0;
    Clock::time_point at{},sourceAt{};
    std::vector<uint8_t> pixels;
    std::vector<uint8_t> fingerprint;
};
static std::pair<UINT,UINT> transfer_size(UINT w,UINT h,int limit){
    if(limit==0||h<=static_cast<UINT>(limit))return {w,h};
    UINT nh=static_cast<UINT>(limit),nw=std::max(1u,static_cast<UINT>(UINT64(w)*nh/h));return {nw,nh};
}
// The source context is owned by the capture thread during live use.
class ReadbackRing {
    Gpu const& g;UINT w,h,iw,ih;
    bool scaled=false;
    com_ptr<ID3D11Texture2D> scaleIn,scaleOut;
    com_ptr<ID3D11ShaderResourceView> scaleView;
    com_ptr<ID3D11UnorderedAccessView> scaleWrite;
    com_ptr<ID3D11ComputeShader> scaleShader;
    com_ptr<ID3D11SamplerState> scaleSampler;
    com_ptr<ID3D11Buffer> scaleConstants;
    std::vector<std::vector<uint8_t>> recycled;
    struct Entry {com_ptr<ID3D11Texture2D> texture;com_ptr<ID3D11Query> fence;Clock::time_point at,sourceAt;double submitMs=0;};
    std::array<Entry,3> slots;
    std::deque<size_t> queue;
    size_t pendingLimit=3;
public:
    void set_pending_limit(size_t limit){pendingLimit=std::clamp(limit,size_t(1),slots.size());}
    ReadbackRing(Gpu const& gpu,UINT width,UINT height,int limit=0):g(gpu),iw(width),ih(height){
        auto size=transfer_size(iw,ih,limit);w=size.first;h=size.second;scaled=w!=iw||h!=ih;
        require(w>0&&h>0&&iw<=8192&&ih<=8192&&w<=4096&&h<=4096,"Unsupported capture size.");
        budget_guard(g,UINT64(w)*h*4*4+UINT64(iw)*ih*4*(scaled?4:3));
        for(auto& s:slots){
            s.texture=texture(g,w,h,scaled?DXGI_FORMAT_R8G8B8A8_UNORM:DXGI_FORMAT_B8G8R8A8_UNORM,0,true);
            D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};
            if(FAILED(g.dev->CreateQuery(&q,s.fence.put())))s.fence=nullptr;
        }
        if(scaled){
            scaleIn=texture(g,iw,ih,DXGI_FORMAT_B8G8R8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);
            scaleOut=texture(g,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_UNORDERED_ACCESS);
            scaleView=srv(g,scaleIn.get());scaleWrite=uav(g,scaleOut.get());scaleShader=shader(g,"Downsample");scaleSampler=linear_clamp(g);
            D3D11_BUFFER_DESC bd{};bd.ByteWidth=32;bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            check_hresult(g.dev->CreateBuffer(&bd,nullptr,scaleConstants.put()));
            UINT data[8]{w,h,0,0,0,0,0,0};g.ctx->UpdateSubresource(scaleConstants.get(),0,nullptr,data,0,0);
        }
    }
    void recycle(std::vector<uint8_t>&& pixels){if(recycled.size()<4)recycled.push_back(std::move(pixels));}
    bool enqueue(ID3D11Texture2D* input,Clock::time_point at,Clock::time_point sourceAt=Clock::time_point{}){
        if(sourceAt==Clock::time_point{})sourceAt=at;
        if(queue.size()>=pendingLimit)return false;
        auto submitStart=Clock::now();
        D3D11_TEXTURE2D_DESC d{};input->GetDesc(&d);
        require(d.Width>=iw&&d.Height>=ih&&d.Format==DXGI_FORMAT_B8G8R8A8_UNORM&&d.SampleDesc.Count==1,"Unexpected source texture.");
        size_t i=0;while(std::find(queue.begin(),queue.end(),i)!=queue.end())++i;
        D3D11_BOX box{0,0,0,iw,ih,1};
        if(scaled){
            com_ptr<ID3D11ShaderResourceView> direct;
            if(d.Width==iw&&d.Height==ih&&(d.BindFlags&D3D11_BIND_SHADER_RESOURCE))g.dev->CreateShaderResourceView(input,nullptr,direct.put());
            if(!direct)g.ctx->CopySubresourceRegion(scaleIn.get(),0,0,0,0,input,0,&box);
            ID3D11ShaderResourceView* view=direct?direct.get():scaleView.get();ID3D11UnorderedAccessView* out=scaleWrite.get();
            ID3D11Buffer* cb=scaleConstants.get();g.ctx->CSSetConstantBuffers(0,1,&cb);
            auto sampler=scaleSampler.get();g.ctx->CSSetSamplers(0,1,&sampler);
            g.ctx->CSSetShaderResources(3,1,&view);g.ctx->CSSetUnorderedAccessViews(2,1,&out,nullptr);
            g.ctx->CSSetShader(scaleShader.get(),nullptr,0);g.ctx->Dispatch((w+15)/16,(h+7)/8,1);
            view=nullptr;out=nullptr;g.ctx->CSSetShaderResources(3,1,&view);g.ctx->CSSetUnorderedAccessViews(2,1,&out,nullptr);
            g.ctx->CSSetShader(nullptr,nullptr,0);g.ctx->CopyResource(slots[i].texture.get(),scaleOut.get());
        }else g.ctx->CopySubresourceRegion(slots[i].texture.get(),0,0,0,0,input,0,&box);
        if(slots[i].fence)g.ctx->End(slots[i].fence.get());
        g.ctx->Flush();slots[i].submitMs=ms(Clock::now()-submitStart);slots[i].at=at;slots[i].sourceAt=sourceAt;queue.push_back(i);return true;
    }
    std::optional<Captured> poll(bool newest=false,unsigned* superseded=nullptr,const std::vector<uint8_t>* dedupePrior=nullptr){
        if(queue.empty())return {};
        D3D11_MAPPED_SUBRESOURCE m{};
        size_t selected=newest?queue.size()-1:0;
        // Try the newest submitted copy first; never wait for GPU completion.
        // If it is still busy, fall back to an older completed copy.
        for(;;){
            auto& slot=slots[queue[selected]];
            if(slot.fence){
                BOOL complete=FALSE;auto status=g.ctx->GetData(slot.fence.get(),&complete,sizeof(complete),D3D11_ASYNC_GETDATA_DONOTFLUSH);
                if(FAILED(status))slot.fence=nullptr;
                else if(status!=S_OK||!complete){if(selected==0)return {};--selected;continue;}
            }
            auto hr=g.ctx->Map(slot.texture.get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m);
            if(hr!=DXGI_ERROR_WAS_STILL_DRAWING){check_hresult(hr);break;}
            if(selected==0)return {};
            --selected;
        }
        auto& s=slots[queue[selected]];
        struct Unmap {ID3D11DeviceContext* c;ID3D11Texture2D* t;~Unmap(){c->Unmap(t,0);}} unmap{g.ctx.get(),s.texture.get()};
        Captured f;f.w=w;f.h=h;f.at=s.at;f.sourceAt=s.sourceAt;f.readbackMs=ms(Clock::now()-s.at);f.submitMs=s.submitMs;auto copyStart=Clock::now();
        size_t pitch=size_t(w)*4;
        auto mapped=static_cast<const uint8_t*>(m.pData);
        f.fingerprint.resize(32*18*3);
        for(UINT y=0;y<18;++y)for(UINT x=0;x<32;++x){
            auto p=mapped+size_t(y*h/18)*m.RowPitch+size_t(x*w/32)*4;
            std::memcpy(f.fingerprint.data()+(y*32+x)*3,p,3);
        }
        // Opt-in approximate dedupe: skip the full CPU payload copy for matching samples.
        if(!dedupePrior||f.fingerprint!=*dedupePrior){
            if(!recycled.empty()){f.pixels=std::move(recycled.back());recycled.pop_back();}
            f.pixels.resize(pitch*h);
            if(m.RowPitch==pitch)std::memcpy(f.pixels.data(),m.pData,pitch*h);
            else for(UINT y=0;y<h;++y)std::memcpy(f.pixels.data()+y*pitch,mapped+size_t(y)*m.RowPitch,pitch);
        }
        f.copyMs=ms(Clock::now()-copyStart);
        if(superseded)*superseded+=static_cast<unsigned>(selected);
        // All copies and any subsequent reuse are issued on this same immediate context.
        for(size_t i=0;i<=selected;++i)queue.pop_front();
        check_hresult(g.dev->GetDeviceRemovedReason());return f;
    }
};
static unsigned difference(std::vector<uint8_t> const& a,std::vector<uint8_t> const& b){
    if(a.size()!=b.size())return UINT_MAX;
    unsigned diff=0;
    for(size_t i=0;i<a.size();++i)diff+=unsigned(std::abs(int(a[i])-int(b[i])));
    return diff;
}
static uint8_t pattern(int x,int y) {
    uint32_t v=static_cast<uint32_t>(x)*374761393u+static_cast<uint32_t>(y)*668265263u;
    v=(v^(v>>13))*1274126177u; return static_cast<uint8_t>((v^(v>>16))&255u);
}
static int self_test(Gpu const& s,Gpu const& f,UINT quality=0) {
    constexpr UINT W=128,H=96;
    Pipeline p(s,f,W,H);p.quality=quality;p.block=quality==0?32u:16u;
    auto t=texture(s,W,H,DXGI_FORMAT_B8G8R8A8_UNORM,0);
    std::vector<uint8_t> pixels(W*H*4);
    ReadbackRing transport(s,W,H);
    for(int i=0;i<2;++i) {
        for(UINT y=0;y<H;++y)for(UINT x=0;x<W;++x) {
            auto v=pattern(static_cast<int>(x)-i*8,static_cast<int>(y));
            size_t k=(static_cast<size_t>(y)*W+x)*4;
            pixels[k]=pixels[k+1]=pixels[k+2]=v; pixels[k+3]=255;
        }
        s.ctx->UpdateSubresource(t.get(),0,nullptr,pixels.data(),W*4,0);
        require(transport.enqueue(t.get(),Clock::now()),"Synthetic readback queue rejected a frame.");
        auto deadline=Clock::now()+10s;
        std::optional<Captured> packet;
        while(!(packet=transport.poll())&&Clock::now()<deadline)std::this_thread::sleep_for(1ms);
        require(packet.has_value()&&packet->pixels==pixels,"Asynchronous staging round-trip mismatch.");
        p.upload_cpu(packet->pixels.data(),i);
    }
    if(quality==0){
        // Complete a burst before polling; newest-wins must skip the two older copies.
        for(unsigned i=0;i<3;++i){
            std::fill(pixels.begin(),pixels.end(),static_cast<uint8_t>(31+i));
            s.ctx->UpdateSubresource(t.get(),0,nullptr,pixels.data(),W*4,0);
            require(transport.enqueue(t.get(),Clock::now()),"Burst enqueue failed.");
        }
        D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT,0};com_ptr<ID3D11Query> done;
        check_hresult(s.dev->CreateQuery(&qd,done.put()));
        s.ctx->End(done.get());s.ctx->Flush();
        auto deadline=Clock::now()+10s;
        HRESULT ready=S_FALSE;
        while((ready=s.ctx->GetData(done.get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH))==S_FALSE&&Clock::now()<deadline)std::this_thread::sleep_for(1ms);
        check_hresult(ready);require(ready==S_OK,"Burst completion timeout.");
        unsigned stale=0;auto newest=transport.poll(true,&stale);
        require(newest&&newest->pixels==pixels&&stale==2&&!transport.poll(),"Newest-wins burst readback failed.");
        std::cout<<"Newest-wins staging burst passed (2 superseded copies)\n";
    }
    p.generate(0,1,true);
    auto read=texture(f,W,H,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
    f.ctx->CopyResource(read.get(),p.result.get());
    D3D11_MAPPED_SUBRESOURCE m{}; check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
    size_t pass=0,total=0;
    for(UINT y=16;y<H-16;++y)for(UINT x=16;x<W-16;++x) {
        auto row=static_cast<const uint8_t*>(m.pData)+static_cast<size_t>(y)*m.RowPitch;
        int expected=pattern(static_cast<int>(x)-4,static_cast<int>(y));
        if(std::abs(int(row[x*4])-expected)<=1&&std::abs(int(row[x*4+1])-expected)<=1&&
           std::abs(int(row[x*4+2])-expected)<=1&&row[x*4+3]==255)++pass;
        ++total;
    }
    std::vector<uint8_t> fastPixels;
    if(quality==0){
        std::vector<uint8_t> a(size_t(W)*H*4),b(a.size());
        for(UINT y=0;y<H;++y)for(UINT x=0;x<W;++x){
            size_t k=(size_t(y)*W+x)*4;auto va=pattern(int(x),int(y)),vb=pattern(int(x)-8,int(y));
            a[k]=a[k+1]=a[k+2]=va;a[k+3]=255;b[k]=b[k+1]=b[k+2]=vb;b[k+3]=255;
        }
        auto unique=measure_content(static_cast<const uint8_t*>(m.pData),m.RowPitch,W,H,a,b,false);
        require(unique.differentPrev>unique.pixels/2&&unique.differentNext>unique.pixels/2,"Synthetic midpoint did not differ from both endpoints.");
        fastPixels.resize(size_t(W)*H*4);
        for(UINT y=0;y<H;++y)std::memcpy(fastPixels.data()+size_t(y)*W*4,static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch,W*4);
    }
    f.ctx->Unmap(read.get(),0);
    if(quality==0){
        p.fastKernel=false;p.generate(0,1,true);
        f.ctx->CopyResource(read.get(),p.result.get());
        check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
        bool match=true;
        for(UINT y=0;y<H;++y)if(std::memcmp(fastPixels.data()+size_t(y)*W*4,static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch,W*4)!=0)match=false;
        f.ctx->Unmap(read.get(),0);
        require(match,"Performance estimator output diverged from generic estimator.");
        std::cout<<"Performance estimator / generic output parity passed.\n";
        p.fastKernel=true;p.cacheKernel=true;p.generate(0,1,true);
        f.ctx->CopyResource(read.get(),p.result.get());check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
        bool cacheMatch=true;for(UINT y=0;y<H;++y)if(std::memcmp(fastPixels.data()+size_t(y)*W*4,static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch,W*4)!=0)cacheMatch=false;
        f.ctx->Unmap(read.get(),0);require(cacheMatch,"Fermi tiled estimator parity failed.");p.cacheKernel=false;
        std::cout<<"Fermi cache estimator parity passed.\n";
        for(UINT phase:{1u,2u,3u,4u}){
            p.generate(0,1,true,0,phase,true);
            f.ctx->CopyResource(read.get(),p.result.get());
            check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
            size_t correct=0,tested=0;int shift=phase==1?3:phase==2?5:phase==3?2:6;
            for(UINT y=16;y<H-16;++y)for(UINT x=16;x<W-16;++x){
                auto v=static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch+x*4;
                int expected=pattern(int(x)-shift,int(y));
                if(std::abs(int(v[0])-expected)<=1&&std::abs(int(v[1])-expected)<=1&&std::abs(int(v[2])-expected)<=1&&v[3]==255)++correct;
                ++tested;
            }
            f.ctx->Unmap(read.get(),0);
            require(tested&&double(correct)/double(tested)>=0.95,"Reused-motion temporal phase regression.");
        }
        std::cout<<"Third and quarter phase motion reuse passed (diagnostic only).\n";
        for(UINT y=0;y<H;++y)for(UINT x=0;x<W;++x){
            size_t k=(size_t(y)*W+x)*4;auto v=pattern(int(x)+8,int(y));
            pixels[k]=pixels[k+1]=pixels[k+2]=v;pixels[k+3]=255;
        }
        p.upload_cpu(pixels.data(),2);p.refine=true;p.occlusion=true;p.generate(0,1,true,0,0,false,2);
        f.ctx->CopyResource(read.get(),p.result.get());check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
        size_t enhancedCorrect=0,enhancedTotal=0;
        for(UINT y=16;y<H-16;++y)for(UINT x=24;x<W-24;++x){
            auto v=static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch+x*4;
            int expected=pattern(int(x)-4,int(y));
            if(std::abs(int(v[0])-expected)<=1&&std::abs(int(v[1])-expected)<=1&&std::abs(int(v[2])-expected)<=1&&v[3]==255)++enhancedCorrect;
            ++enhancedTotal;
        }
        f.ctx->Unmap(read.get(),0);require(enhancedTotal&&double(enhancedCorrect)/double(enhancedTotal)>=0.95,"Enhanced motion/history regression.");
        p.refine=false;p.occlusion=false;std::cout<<"Enhanced motion/history synthetic translation passed.\n";
        for(size_t i=0;i<pixels.size();i+=4){pixels[i]=17;pixels[i+1]=101;pixels[i+2]=231;pixels[i+3]=77;}
        p.upload_cpu(pixels.data(),1);
        auto directOutput=texture(f,W,H,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_UNORDERED_ACCESS);
        auto directWrite=uav(f,directOutput.get());p.generate(1,1,false,0,0,false,-1,directWrite.get());
        f.ctx->CopyResource(read.get(),directOutput.get());
        check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
        bool color=true;
        for(UINT y=0;y<H;++y)for(UINT x=0;x<W;++x){
            auto v=static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch+x*4;
            if(v[0]!=231||v[1]!=101||v[2]!=17||v[3]!=255)color=false;
        }
        f.ctx->Unmap(read.get(),0);require(color,"Real-frame RGBA output mismatch.");
        std::cout<<"Real-frame color and alpha passed.\n";
        std::fill(pixels.begin(),pixels.end(),0);p.upload_cpu(pixels.data(),0);
        std::fill(pixels.begin(),pixels.end(),255);p.upload_cpu(pixels.data(),1);
        for(bool blend:{false,true}){
            p.blendFallback=blend;p.generate(0,1,true);
            f.ctx->CopyResource(read.get(),p.result.get());
            check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
            auto v=static_cast<const uint8_t*>(m.pData);
            bool ok=blend?(v[0]>=127&&v[0]<=128&&v[1]==v[0]&&v[2]==v[0]&&v[3]==255):(v[0]==255&&v[1]==255&&v[2]==255&&v[3]==255);
            f.ctx->Unmap(read.get(),0);require(ok,"Low-confidence fallback regression.");
        }
        p.blendFallback=false;
        std::cout<<"Endpoint and optional blend fallback passed.\n";
    }
    if(quality==0){
        p.generate(0,1,true,2);f.ctx->CopyResource(read.get(),p.result.get());
        check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
        auto v=static_cast<const uint8_t*>(m.pData);
        bool purple=v[0]>=165&&v[0]<=167&&v[1]==0&&v[2]==255&&v[3]==255;
        f.ctx->Unmap(read.get(),0);require(purple,"Diagnostic midpoint marker mismatch.");
    }
    double fraction=double(pass)/double(total);
    std::cout<<"Synthetic 8-pixel motion, midpoint interior accuracy: "<<pass<<"/"<<total
      <<" ("<<fraction*100<<"%)\n";
    require(fraction>=0.95,"Synthetic motion correctness check failed."); return 0;
}

struct Options {
    bool list=false,test=false,warp=false,automatic=false,fullscreen=false,sameMonitor=false;
    int source=-1,fg=-1,base=30,duration=0,quality=0,transferHeight=720,pacing=1,multiplier=2,outputHeight=0,enhance=0;
    bool overlay=false,overlayAuto=false,previewWindow=false,vsync=false,hud=false,legacyPresent=false,fastLegacy=false,dedupe=false,legacyUpload=false,fabricBenchmark=false;
    bool captureOnly=false,sameAdapterTest=false;
    bool blockingPresent=false,dynamicLiveUpload=false,blendFallback=false,serialDelivery=false,deliveryTest=false,outputBufferTest=false,postTest=false,fermiNative=false,fermiCache=false,nativeTest=false,showOptions=false,motionTest=false;
    int gpuPriority=1,cpuMotion=1,edgeMotion=1;bool sharedDelivery=false,queuedPresent=false,directPresent=false,realViaFg=false;
    int hudScale=100,hudOpacity=94,hudCorner=1;
    uintptr_t hwnd=0; bool benchmark=false,scaleTest=false,compare=false; int benchWidth=1280,benchHeight=720;
    std::wstring title,output,stopEvent,tracePath;
};
static Options parse(int argc,wchar_t** argv) {
    Options o;
    for(int i=1;i<argc;++i) {
        std::wstring a=argv[i];
        auto value=[&](){require(i+1<argc,"Missing argument value.");return std::wstring(argv[++i]);};
        auto integer=[&](){auto v=value();size_t n=0;int j=std::stoi(v,&n);require(n==v.size(),"Invalid integer.");return j;};
        if(a==L"--list")o.list=true; else if(a==L"--self-test")o.test=true;
        else if(a==L"--warp")o.warp=true; else if(a==L"--source")o.source=integer();
        else if(a==L"--fg")o.fg=integer(); else if(a==L"--window")o.title=value();
        else if(a==L"--hwnd")o.hwnd=static_cast<uintptr_t>(std::stoull(value()));
        else if(a==L"--quality")o.quality=integer();
        else if(a==L"--multiplier")o.multiplier=integer();
        else if(a==L"--output-height")o.outputHeight=integer();
        else if(a==L"--enhance")o.enhance=integer();
        else if(a==L"--pacing")o.pacing=integer();
        else if(a==L"--transfer-height")o.transferHeight=integer();
        else if(a==L"--overlay")o.overlay=true;
        else if(a==L"--real-via-fg")o.realViaFg=true;
        else if(a==L"--preview-window")o.previewWindow=true;
        else if(a==L"--hud")o.hud=true;
        else if(a==L"--fast-legacy"){o.fastLegacy=true;o.legacyPresent=true;}
        else if(a==L"--dedupe")o.dedupe=true;
        else if(a==L"--legacy-upload")o.legacyUpload=true;
        else if(a==L"--dynamic-upload")o.dynamicLiveUpload=true;
        else if(a==L"--blocking-present")o.blockingPresent=true;
        else if(a==L"--serial-delivery")o.serialDelivery=true;
        else if(a==L"--delivery-test")o.deliveryTest=true;
        else if(a==L"--output-buffer-test")o.outputBufferTest=true;
        else if(a==L"--post-test")o.postTest=true;
        else if(a==L"--capture-only")o.captureOnly=true;
        else if(a==L"--same-adapter-test")o.sameAdapterTest=true;
        else if(a==L"--fermi-native")o.fermiNative=true;
        else if(a==L"--fermi-cache")o.fermiCache=true;
        else if(a==L"--native-test")o.nativeTest=true;
        else if(a==L"--gpu-priority")o.gpuPriority=integer();
        else if(a==L"--shared-delivery")o.sharedDelivery=true;
        else if(a==L"--direct-present")o.directPresent=true;
        else if(a==L"--queued-present")o.queuedPresent=true;
        else if(a==L"--edge-motion")o.edgeMotion=integer();
        else if(a==L"--cpu-motion")o.cpuMotion=integer();
        else if(a==L"--motion-test")o.motionTest=true;
        else if(a==L"--show-options")o.showOptions=true;
        else if(a==L"--blend-fallback")o.blendFallback=true;
        else if(a==L"--fabric-benchmark")o.fabricBenchmark=true;
        else if(a==L"--hud-scale")o.hudScale=integer();
        else if(a==L"--hud-opacity")o.hudOpacity=integer();
        else if(a==L"--hud-corner")o.hudCorner=integer();
        else if(a==L"--vsync")o.vsync=true;
        else if(a==L"--legacy-present")o.legacyPresent=true;
        else if(a==L"--output")o.output=value();
        else if(a==L"--stop-event")o.stopEvent=value();
        else if(a==L"--present-trace")o.tracePath=value();
        else if(a==L"--benchmark")o.benchmark=true;
        else if(a==L"--compare"){o.compare=true;o.benchmark=true;}
        else if(a==L"--scale-test")o.scaleTest=true;
        else if(a==L"--width")o.benchWidth=integer();
        else if(a==L"--height")o.benchHeight=integer();
        else if(a==L"--auto")o.automatic=true; else if(a==L"--fullscreen")o.fullscreen=true;
        else if(a==L"--allow-same-monitor")o.sameMonitor=true;
        else if(a==L"--base-fps")o.base=integer(); else if(a==L"--duration")o.duration=integer();
        else throw std::runtime_error("Unknown argument. Use --list, --self-test, --window or --auto.");
    }
    require(o.hudScale>=50&&o.hudScale<=150&&o.hudOpacity>=35&&o.hudOpacity<=100&&o.hudCorner>=0&&o.hudCorner<=3,"Invalid HUD configuration.");
    require(o.base>=10&&o.base<=60&&o.duration>=0&&o.source>=-1&&o.fg>=-1,"Invalid option range.");
    require(o.quality>=0&&o.quality<=2&&o.benchWidth>=64&&o.benchWidth<=4096&&o.benchHeight>=64&&o.benchHeight<=4096,"Invalid quality or benchmark dimensions.");
    require(o.pacing>=0&&o.pacing<=2,"Invalid pacing mode.");
    require(o.transferHeight==-2||o.transferHeight==360||o.transferHeight==-1||o.transferHeight==0||o.transferHeight==540||o.transferHeight==720||o.transferHeight==1080,"Invalid transfer height.");
    require(o.multiplier>=0&&o.multiplier<=4&&o.gpuPriority>=0&&o.gpuPriority<=1&&o.cpuMotion>=0&&o.cpuMotion<=1&&(o.outputHeight==0||o.outputHeight==720||o.outputHeight==1080)&&o.enhance>=0&&o.enhance<=2,"Invalid multiplier or enhancement.");
    require(!o.warp||o.test||o.benchmark||o.scaleTest||o.fabricBenchmark||o.outputBufferTest||o.postTest||o.nativeTest||o.motionTest,"WARP is diagnostic only.");
    require(!(o.fermiNative&&o.serialDelivery),"Choose Fermi Native or serial compatibility, not both.");
    require(o.title.empty()||!o.automatic,"Choose --window or --auto, not both.");
    // Native delivery is the tested pacing path. Studio profiles default to the older
    // shared worker, so live sessions opt out explicitly instead of opting in.
    bool live=o.hwnd||!o.title.empty()||o.automatic;
    if(live&&!o.serialDelivery&&!o.sharedDelivery)o.fermiNative=true;
    if(live&&o.multiplier==0)o.base=60; // auto has to see the real game rate
    if(o.sharedDelivery)o.fermiNative=false;
    if(o.multiplier==4&&!o.fermiNative&&!o.benchmark){
        o.multiplier=3;std::cout<<"MODE 4x needs Fermi Native; using 3x."<<std::endl;
    }
    if(o.fermiNative&&o.multiplier!=1&&!o.fastLegacy)o.vsync=true;
    return o;
}
static std::filesystem::path beside_exe(const wchar_t* name){
    std::wstring path(32768,L'\0');DWORD n=GetModuleFileNameW(nullptr,path.data(),static_cast<DWORD>(path.size()));
    path.resize(n);return std::filesystem::path(path).parent_path()/name;
}
// Test overrides for live sessions: plain-text arguments in mirage-options.txt next
// to Mirage.exe, appended after Studio's so they win. Lines starting with # are ignored.
static std::vector<std::wstring> option_file(std::filesystem::path const& path){
    std::vector<std::wstring> out;std::ifstream file(path);std::string line;bool head=true;
    while(std::getline(file,line)){
        if(head&&line.starts_with("\xEF\xBB\xBF"))line.erase(0,3);
        head=false;
        auto start=line.find_first_not_of(" \t\r");if(start==std::string::npos||line[start]=='#')continue;
        std::istringstream words(line);std::string word;
        while(words>>word)out.emplace_back(word.begin(),word.end());
    }
    return out;
}
static Options parse_with_file(int argc,wchar_t** argv){
    std::vector<std::wstring> args(argv,argv+argc);
    bool live=std::any_of(args.begin(),args.end(),[](auto const& a){return a==L"--hwnd"||a==L"--window"||a==L"--auto";});
    if(live){
        auto extra=option_file(beside_exe(L"mirage-options.txt"));
        if(!extra.empty()){
            std::wcout<<L"OPTIONS mirage-options.txt:";for(auto const& e:extra)std::wcout<<L" "<<e;std::wcout<<std::endl;
            args.insert(args.end(),extra.begin(),extra.end());
        }
    }
    std::vector<wchar_t*> raw;for(auto& a:args)raw.push_back(a.data());
    auto o=parse(static_cast<int>(raw.size()),raw.data());
    // With one monitor the game covers an ordinary Mirage window as soon as it is
    // focused, and the compositor then shows no generated frame. Cover the game instead.
    if(live&&overlay_needed(o.overlay,o.fullscreen,o.previewWindow,GetSystemMetrics(SM_CMONITORS))){
        o.overlay=o.overlayAuto=true;
        std::cout<<"OUTPUT one monitor: showing Mirage over the game. --preview-window restores the separate window."<<std::endl;
    }
    return o;
}
// True when the game's own window sits above ours and hides most of it.
static bool covered(HWND window,HWND game){
    RECT mine{},r{},both{};
    if(!GetWindowRect(window,&mine)||!GetWindowRect(game,&r)||!IntersectRect(&both,&r,&mine))return false;
    if(!mostly_covered(int64_t(both.right-both.left)*(both.bottom-both.top),int64_t(mine.right-mine.left)*(mine.bottom-mine.top)))return false;
    for(HWND w=GetWindow(window,GW_HWNDPREV);w;w=GetWindow(w,GW_HWNDPREV))if(w==game)return true;
    return false;
}
struct Search { std::wstring query; std::vector<HWND> matches; };
static BOOL CALLBACK find_window(HWND w,LPARAM l) {
    if(!IsWindowVisible(w)||IsIconic(w))return TRUE;
    DWORD pid=0;GetWindowThreadProcessId(w,&pid);if(pid==GetCurrentProcessId())return TRUE;
    wchar_t title[1024]{}; if(!GetWindowTextW(w,title,1024))return TRUE;
    auto& s=*reinterpret_cast<Search*>(l);
    if(lower(title).find(s.query)!=std::wstring::npos)s.matches.push_back(w);return TRUE;
}
static HWND target_window(Options const& o) {
    if(o.hwnd){auto w=reinterpret_cast<HWND>(o.hwnd);require(IsWindow(w)&&IsWindowVisible(w)&&!IsIconic(w),"Source hidden or minimized. Restore the game in borderless or windowed mode.");return w;}
    if(o.automatic) {
        std::cout<<"Focus the intended game window within five seconds.\n";
        std::this_thread::sleep_for(5s); HWND w=GetForegroundWindow();
        DWORD pid=0; GetWindowThreadProcessId(w,&pid);
        require(w&&pid!=GetCurrentProcessId()&&!IsIconic(w),"No valid foreground source.");
        return w;
    }
    Search s{lower(o.title),{}};EnumWindows(find_window,reinterpret_cast<LPARAM>(&s));
    require(s.matches.size()==1,"Window title must match exactly one visible, non-minimized window.");
    return s.matches.front();
}
static LRESULT CALLBACK preview_proc(HWND w,UINT m,WPARAM a,LPARAM b) {
    if(m==WM_CLOSE){DestroyWindow(w);return 0;}
    if(m==WM_DESTROY){PostQuitMessage(0);return 0;}
    if(m==WM_MOUSEACTIVATE)return MA_NOACTIVATE;
    if(m==WM_NCHITTEST&&(GetWindowLongPtrW(w,GWL_EXSTYLE)&WS_EX_TRANSPARENT))return HTTRANSPARENT;
    return DefWindowProcW(w,m,a,b);
}
static bool pump() {
    MSG m{}; while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) {
        if(m.message==WM_QUIT)return false;TranslateMessage(&m);DispatchMessageW(&m);
    }
    return (GetAsyncKeyState(VK_F12)&0x8000)==0;
}
static void report_output_route(HWND dest,Adapter const& fg){
    auto monitor=MonitorFromWindow(dest,MONITOR_DEFAULTTONEAREST);
    auto all=adapters();
    for(auto const& adapter:all)for(auto const& out:outputs(adapter))if(out.Monitor==monitor){
        bool same=adapter.desc.AdapterLuid.HighPart==fg.desc.AdapterLuid.HighPart&&adapter.desc.AdapterLuid.LowPart==fg.desc.AdapterLuid.LowPart;
        std::wcout<<L"OUTPUT ROUTE "<<out.DeviceName<<L" owner="<<adapter.desc.Description
            <<L" fg="<<fg.desc.Description<<L" route="<<(same?L"FG-attached":L"cross-adapter (compositor cost possible)")<<std::endl;
        return;
    }
    std::cout<<"OUTPUT ROUTE unavailable: no matching attached DXGI output."<<std::endl;
}
static HWND preview(Options const& opt,Adapter const& a,HWND source,UINT w,UINT h) {
    auto out=outputs(a);
    HMONITOR sm=MonitorFromWindow(source,MONITOR_DEFAULTTONEAREST);
    RECT rect{80,80,1040,620};
    bool onFg=false;
    for(auto const& o:out) {
        if((opt.output.empty()||lower(opt.output)==lower(o.DeviceName))&&(o.Monitor!=sm||opt.sameMonitor)) {
            rect=o.DesktopCoordinates;onFg=true;break;
        }
    }
    if(opt.overlay){GetWindowRect(source,&rect);onFg=true;}
    if(!opt.overlay&&!opt.output.empty())require(onFg,"Selected FG output is unavailable or is the source monitor.");
    if(opt.fullscreen||opt.overlay)require(onFg,"Fullscreen needs an attached FG output distinct from the source monitor, or explicit --allow-same-monitor.");
    else {
        if(!onFg)std::cout<<"No separate FG monitor; preview may involve compositor transfers and occlude source.\n";
        rect.right=rect.left+static_cast<LONG>(std::min(w,960u));
        rect.bottom=rect.top+static_cast<LONG>(std::max(1u,std::min(w,960u)*h/w));
    }
    WNDCLASSW cls{};cls.lpfnWndProc=preview_proc;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"SplitFrameMirage";
    cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    require(RegisterClassW(&cls)!=0,"RegisterClass failed.");
    DWORD style=(opt.fullscreen||opt.overlay)?WS_POPUP:(WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX);
    DWORD ex=WS_EX_NOACTIVATE|(opt.overlay?(WS_EX_TOPMOST|WS_EX_LAYERED|WS_EX_TRANSPARENT|WS_EX_TOOLWINDOW):0);
    HWND hwnd=CreateWindowExW(ex,cls.lpszClassName,L"SplitFrame Mirage - F12 to stop",style,
      rect.left,rect.top,rect.right-rect.left,rect.bottom-rect.top,nullptr,nullptr,cls.hInstance,nullptr);
    require(hwnd!=nullptr,"Preview window creation failed.");
    // Layered plus transparent is what lets clicks reach a game in another process.
    if(opt.overlay)SetLayeredWindowAttributes(hwnd,0,255,LWA_ALPHA);
    if(opt.overlay&&!SetWindowDisplayAffinity(hwnd,0x11))
        std::cout<<"WARNING: output capture exclusion unavailable; verify overlay capture is not feeding back."<<std::endl;
    ShowWindow(hwnd,SW_SHOWNOACTIVATE);return hwnd;
}
static IDirect3DDevice winrt_device(Gpu const& g) {
    auto dxgi=g.dev.as<IDXGIDevice>();com_ptr<::IInspectable> inspect;
    check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(),inspect.put()));
    return inspect.as<IDirect3DDevice>();
}
// Capture and source readback run independently of interpolation and Present.
// Only the newest completed CPU packet can be consumed.
class CaptureProducer {
    Gpu const& source;GraphicsCaptureItem item;HWND hwnd;int cap;
    std::atomic_int requestedHeight;bool dedupe;
    std::vector<std::vector<uint8_t>> returned;
    std::mutex mutex;
    std::deque<Captured> ready;
    std::exception_ptr failure;
    std::atomic_uint skipped{0},dupes{0},arrivals{0},uniqueReady{0},ringFull{0},ringSuperseded{0},pendingLimit{3};
    std::atomic_bool finished{false},suspended{false};
    std::atomic<double> sourceCadence{0};
    std::atomic_uint timestampSamples{0};
    std::jthread thread;
    void run(std::stop_token stop){
        try{
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            auto size=item.Size();
            require(size.Width>0&&size.Height>0,"Empty source window.");
            int limit=requestedHeight.load();
            auto ring=std::make_unique<ReadbackRing>(source,UINT(size.Width),UINT(size.Height),limit);
            auto pool=Direct3D11CaptureFramePool::CreateFreeThreaded(winrt_device(source),DirectXPixelFormat::B8G8R8A8UIntNormalized,3,size);
            auto session=pool.CreateCaptureSession(item);
            try{session.IsCursorCaptureEnabled(false);}catch(winrt::hresult_error const&){}
            session.StartCapture();
            auto next=Clock::now()-1s;
            auto interval=std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0/cap));
            std::vector<uint8_t> prior;
            ReadbackAdmission admission;
            LARGE_INTEGER frequency{};QueryPerformanceFrequency(&frequency);
            int64_t priorSourceTicks=0;Clock::time_point priorArrival{};
            auto observe=[&](Direct3D11CaptureFrame const& frame){
                auto now=Clock::now();double arrivalDelta=priorArrival==Clock::time_point{}?0:ms(now-priorArrival);priorArrival=now;
                auto fallback=[&](){if(arrivalDelta>=1&&arrivalDelta<=500&&timestampSamples.load()==0){double old=sourceCadence.load();sourceCadence=old>0?0.85*old+0.15*arrivalDelta:arrivalDelta;}return now;};
                try{
                    auto ticks=frame.SystemRelativeTime().count(); // 100 ns QPC-relative units
                    if(ticks<=0||frequency.QuadPart<=0)return fallback();
                    if(priorSourceTicks&&ticks>priorSourceTicks){
                        double delta=double(ticks-priorSourceTicks)/10000.0;
                        if(delta>=1&&delta<=500){
                            double old=sourceCadence.load();sourceCadence=old>0?0.85*old+0.15*delta:delta;++timestampSamples;
                        }
                    }
                    priorSourceTicks=ticks;
                    LARGE_INTEGER current{};QueryPerformanceCounter(&current);
                    double age=double(current.QuadPart)*1000.0/double(frequency.QuadPart)-double(ticks)/10000.0;
                    if(age>=0&&age<5000)return now-std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double,std::milli>(age));
                }catch(winrt::hresult_error const&){return fallback();}
                return now;
            };
            auto resetPressure=[&](){admission=ReadbackAdmission{};pendingLimit=3;ring->set_pending_limit(3);};
            auto lastArrival=Clock::now();
            bool restarted=false,wasSuspended=false;
            while(!stop.stop_requested()&&IsWindow(hwnd)){
                if(suspended.load()||IsIconic(hwnd)){
                    if(!wasSuspended){std::lock_guard lock(mutex);ready.clear();wasSuspended=true;}
                    // Drain the frame pool but do not submit source GPU work while hidden.
                    for(int i=0;i<4;++i){auto stale=pool.TryGetNextFrame();if(!stale)break;stale.Close();}
                    lastArrival=Clock::now();std::this_thread::sleep_for(15ms);continue;
                }
                if(wasSuspended){
                    ring=std::make_unique<ReadbackRing>(source,UINT(size.Width),UINT(size.Height),limit);
                    prior.clear();priorSourceTicks=0;priorArrival={};sourceCadence=0;
                    resetPressure();next=Clock::now();wasSuspended=false;restarted=false;lastArrival=next;
                }
                if(!restarted&&Clock::now()-lastArrival>4s){
                    std::cout<<"CAPTURE WARNING: stalled source, restarting capture once. Use borderless or windowed mode."<<std::endl;
                    restarted=true;session.Close();pool.Close();
                    pool=Direct3D11CaptureFramePool::CreateFreeThreaded(winrt_device(source),DirectXPixelFormat::B8G8R8A8UIntNormalized,3,size);
                    session=pool.CreateCaptureSession(item);
                    try{session.IsCursorCaptureEnabled(false);}catch(winrt::hresult_error const&){}
                    session.StartCapture();
                    ring=std::make_unique<ReadbackRing>(source,UINT(size.Width),UINT(size.Height),limit);
                    {std::lock_guard lock(mutex);ready.clear();}
                    prior.clear();priorSourceTicks=0;priorArrival={};sourceCadence=0;
                    resetPressure();next=Clock::now();
                }
                {std::lock_guard lock(mutex);for(auto& b:returned)ring->recycle(std::move(b));returned.clear();}
                int requested=requestedHeight.load();
                if(requested!=limit){
                    limit=requested;ring.reset();ring=std::make_unique<ReadbackRing>(source,UINT(size.Width),UINT(size.Height),limit);
                    {std::lock_guard lock(mutex);skipped+=static_cast<unsigned>(ready.size());ready.clear();}
                    prior.clear();resetPressure();next=Clock::now();
                }
                unsigned stale=0;
                bool delivered=false;
                if(auto p=ring->poll(true,&stale,dedupe?&prior:nullptr)){
                    delivered=true;
                    skipped+=stale;ringSuperseded+=stale;
                    admission.completed(p->readbackMs);
                    bool same=!prior.empty()&&difference(prior,p->fingerprint)==0;
                    if(same)++dupes;
                    if(same&&dedupe){if(!p->pixels.empty())ring->recycle(std::move(p->pixels));}
                    else{
                        prior=p->fingerprint;++uniqueReady;
                        std::lock_guard lock(mutex);
                        if(!ready.empty()){ring->recycle(std::move(ready.front().pixels));ready.pop_front();++skipped;}
                        ready.push_back(std::move(*p));
                    }
                }
                auto now=Clock::now();auto frame=pool.TryGetNextFrame();
                if(frame){
                    lastArrival=now;++arrivals;auto sourceAt=observe(frame);
                    for(int i=0;i<3;++i){auto n=pool.TryGetNextFrame();if(!n)break;++arrivals;frame.Close();frame=std::move(n);sourceAt=observe(frame);++skipped;}
                    auto content=frame.ContentSize();
                    if(content.Width!=size.Width||content.Height!=size.Height){
                        frame.Close();
                        if(content.Width<=0||content.Height<=0){std::this_thread::sleep_for(10ms);continue;}
                        size=content;ring.reset();
                        ring=std::make_unique<ReadbackRing>(source,UINT(size.Width),UINT(size.Height),limit);
                        pool.Recreate(winrt_device(source),DirectXPixelFormat::B8G8R8A8UIntNormalized,3,size);
                        {std::lock_guard lock(mutex);skipped+=static_cast<unsigned>(ready.size());ready.clear();}
                        prior.clear();resetPressure();next=now;continue;
                    }
                    if(now+1ms>=next){
                        auto surface=frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                        com_ptr<ID3D11Texture2D> tex;check_hresult(surface->GetInterface(__uuidof(ID3D11Texture2D),tex.put_void()));
                        auto spacing=std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double,std::milli>(admission.spacing(ms(interval),sourceCadence.load())));
                        if(ring->enqueue(tex.get(),now,sourceAt)){
                            if(admission.pressure||spacing>interval||next<now-interval)next=now+spacing;
                            else {next+=spacing;if(next<now)next=now;}
                        }else {++skipped;++ringFull;admission.full();next=now+spacing;}
                    }else ++skipped;
                    frame.Close();
                }
                if(!frame&&!delivered)std::this_thread::sleep_for(1ms);
            }
            session.Close();pool.Close();source.ctx->ClearState();source.ctx->Flush();
        }catch(...){std::lock_guard lock(mutex);failure=std::current_exception();}
        finished=true;
    }
public:
    CaptureProducer(Gpu const& g,GraphicsCaptureItem const& i,HWND w,int fps,int height,bool filter):source(g),item(i),hwnd(w),cap(fps),requestedHeight(height),dedupe(filter),thread([this](std::stop_token s){run(s);}){}
    std::optional<Captured> take(){
        std::lock_guard lock(mutex);
        if(failure)std::rethrow_exception(failure);
        if(ready.empty())return {};
        auto p=std::move(ready.back());
        skipped+=static_cast<unsigned>(ready.size()-1);ready.pop_back();for(auto& old:ready)if(returned.size()<4)returned.push_back(std::move(old.pixels));ready.clear();return p;
    }
    void recycle(std::vector<uint8_t>&& pixels){std::lock_guard lock(mutex);if(returned.size()<4)returned.push_back(std::move(pixels));}
    void set_height(int height){requestedHeight.store(height);}
    void set_suspended(bool value){suspended.store(value);}
    double cadence_ms()const{return sourceCadence.load();}
    unsigned get_timestamp_samples(){return timestampSamples.exchange(0);}
    unsigned get_skipped(){return skipped.exchange(0);}
    unsigned get_duplicates(){return dupes.exchange(0);}
    unsigned get_arrivals(){return arrivals.exchange(0);}
    unsigned get_ready(){return uniqueReady.exchange(0);}
    unsigned get_pending_limit()const{return pendingLimit.load();}
    unsigned get_ring_full(){return ringFull.exchange(0);}
    unsigned get_ring_superseded(){return ringSuperseded.exchange(0);}
    bool has_ready(){std::lock_guard lock(mutex);return !ready.empty();}
    void request_stop(){thread.request_stop();}
    bool done()const{return finished.load();}
};
#include "hud.h"
class SensorWorker {
    std::mutex mutex;SensorReading src{},fg{};std::jthread thread;
public:
    SensorWorker(DXGI_ADAPTER_DESC1 s,DXGI_ADAPTER_DESC1 f):thread([this,s,f](std::stop_token stop){
        try{DriverSensor a(s),b(f);while(!stop.stop_requested()){
            auto x=a.sample(),y=b.sample();{std::lock_guard lock(mutex);src=x;fg=y;}
            for(int i=0;i<10&&!stop.stop_requested();++i)std::this_thread::sleep_for(100ms);
        }}catch(...){}
    }){}
    std::pair<SensorReading,SensorReading> sample(){std::lock_guard lock(mutex);return {src,fg};}
};
struct TimerPeriod{
    bool active=timeBeginPeriod(1)==TIMERR_NOERROR;
    ~TimerPeriod(){if(active)timeEndPeriod(1);}
};
struct EventGuard{
    HANDLE handle=nullptr;
    explicit EventGuard(std::wstring const& name){
        if(!name.empty()){handle=OpenEventW(SYNCHRONIZE,FALSE,name.c_str());require(handle!=nullptr,"Cannot open Studio stop event.");}
    }
    ~EventGuard(){if(handle)CloseHandle(handle);}
    bool stopped()const{return handle&&WaitForSingleObject(handle,0)==WAIT_OBJECT_0;}
};
// A late source frame is not a reason to disable interpolation indefinitely.
// The bounded producer queue already discards superseded packets.
static constexpr bool should_interpolate(bool first,bool paused,bool cut){return !first&&!paused&&!cut;}
static_assert(should_interpolate(false,false,false));
static_assert(!should_interpolate(true,false,false)&&!should_interpolate(false,true,false)&&!should_interpolate(false,false,true));
// Output size is independent of source transfer size; preserve aspect and atlas limit.
static std::pair<UINT,UINT> output_size(UINT w,UINT h,int requested,UINT planes){
    UINT oh=std::max(h,static_cast<UINT>(requested));
    oh=std::min(oh,static_cast<UINT>(D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION/planes));
    UINT ow=std::max(1u,static_cast<UINT>(UINT64(w)*oh/h));
    if(ow>4096){ow=4096;oh=std::max(1u,static_cast<UINT>(UINT64(h)*ow/w));}
    return {ow,oh};
}
struct PostProcessor{
    Gpu const& g;com_ptr<ID3D11ComputeShader> kernel;com_ptr<ID3D11Buffer> constants;com_ptr<ID3D11SamplerState> sampler;
    com_ptr<ID3D11Texture2D> image;com_ptr<ID3D11UnorderedAccessView> write;
    UINT w=0,h=0;
    explicit PostProcessor(Gpu const& gpu):g(gpu){}
    ID3D11Texture2D* apply(ID3D11Texture2D* input,UINT ow,UINT oh,bool sharpen,ID3D11Texture2D* target=nullptr,ID3D11UnorderedAccessView* targetWrite=nullptr){
        D3D11_TEXTURE2D_DESC desc{};input->GetDesc(&desc);
        if(!sharpen&&desc.Width==ow&&desc.Height==oh&&!target)return input;
        if(!kernel){
            kernel=shader(g,"PostProcess");sampler=linear_clamp(g);D3D11_BUFFER_DESC bd{};bd.ByteWidth=32;bd.Usage=D3D11_USAGE_DEFAULT;bd.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
            check_hresult(g.dev->CreateBuffer(&bd,nullptr,constants.put()));
        }
        if(!target&&(!image||w!=ow||h!=oh)){
            budget_guard(g,UINT64(ow)*oh*4);image=texture(g,ow,oh,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_UNORDERED_ACCESS);write=uav(g,image.get());w=ow;h=oh;
        }
        auto view=srv(g,input);UINT config[8]{ow,oh,sharpen?1u:0u,0,0,0,0,0};g.ctx->UpdateSubresource(constants.get(),0,nullptr,config,0,0);
        auto cb=constants.get();auto in=view.get();auto out=target?targetWrite:write.get();
        require(out!=nullptr,"Missing postprocess output UAV.");auto filter=sampler.get();g.ctx->CSSetSamplers(0,1,&filter);
        g.ctx->CSSetConstantBuffers(0,1,&cb);g.ctx->CSSetShaderResources(4,1,&in);g.ctx->CSSetUnorderedAccessViews(3,1,&out,nullptr);
        g.ctx->CSSetShader(kernel.get(),nullptr,0);g.ctx->Dispatch((ow+15)/16,(oh+7)/8,1);
        in=nullptr;out=nullptr;g.ctx->CSSetShaderResources(4,1,&in);g.ctx->CSSetUnorderedAccessViews(3,1,&out,nullptr);g.ctx->CSSetShader(nullptr,nullptr,0);
        return target?target:image.get();
    }
};
#include "delivery.h"
static int live(Options const& opt,Adapter const& a,Adapter const& srcAdapter,Gpu const& source,Gpu const& fg) {
    require(GraphicsCaptureSession::IsSupported(),"Windows Graphics Capture unsupported.");
    HWND src=target_window(opt);
    EventGuard stop(opt.stopEvent);TimerPeriod timing;
    auto factory=winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
    GraphicsCaptureItem item{nullptr};
    check_hresult(factory->CreateForWindow(src,winrt::guid_of<GraphicsCaptureItem>(),winrt::put_abi(item)));
    auto size=item.Size();require(size.Width>0&&size.Height>0,"Empty capture item.");
    std::cout<<"BUILD v1-beta5 (real frames skip the FG link, camera-aware motion, over-game output, display bridge, auto mode, edge-aware frames, lower delay, refresh-aligned delivery, CPU motion, 4x, GPU priority, LIMIT readout) cpu-motion="<<opt.cpuMotion<<std::endl;
    if(opt.gpuPriority){raise_priority(source,"source");raise_priority(fg,"fg");}
    else std::cout<<"GPU PRIORITY off"<<std::endl;
    int chosenHeight=opt.transferHeight<0?540:opt.transferHeight;
    if(opt.captureOnly){
        CaptureProducer capture(source,item,src,opt.base,chosenHeight,opt.dedupe);
        auto begin=Clock::now(),last=begin;
        unsigned consumed=0,total=0;
        std::cout<<"elapsed_s,wgc_arrivals_fps,source_ready_fps,consumed_fps,source_cadence_ms\n";
        while(pump()&&IsWindow(src)&&!stop.stopped()&&!capture.done()){
            if(auto frame=capture.take()){capture.recycle(std::move(frame->pixels));++consumed;++total;}
            else std::this_thread::sleep_for(1ms);
            auto now=Clock::now();
            if(now-last>=1s){
                double seconds=ms(now-last)/1000.;
                std::cout<<ms(now-begin)/1000.<<','<<capture.get_arrivals()/seconds<<','<<capture.get_ready()/seconds<<','<<consumed/seconds<<','<<capture.cadence_ms()<<std::endl;
                last=now;consumed=0;
            }
            if(now-begin>=std::chrono::seconds(opt.duration?opt.duration:20)||(GetAsyncKeyState(VK_F12)&0x8000))break;
        }
        require(total>0,"Capture-only diagnostic received no frames.");
        return 0;
    }
    auto dimensions=transfer_size(UINT(size.Width),UINT(size.Height),chosenHeight);
    UINT w=dimensions.first,h=dimensions.second;
    UINT atlasPlanes=multiplier_planes(opt.multiplier);
    auto outputDimensions=output_size(w,h,opt.outputHeight,atlasPlanes);
    UINT ow=outputDimensions.first,oh=outputDimensions.second;
    PostProcessor post(fg);AdaptiveWork work;unsigned historyCount=0;
    auto p=std::make_unique<Pipeline>(source,fg,w,h,false,opt.dynamicLiveUpload&&!opt.legacyUpload);
    std::cout<<"FABRIC upload="<<(p->dynamicUpload?"write-discard-to-default":"update-subresource-default")<<std::endl;
    p->quality=static_cast<UINT>(opt.quality);p->block=opt.quality==0?32u:16u;p->blendFallback=opt.blendFallback;p->cacheKernel=opt.fermiCache;
    if(opt.multiplier!=1){p->warm_estimator();if(opt.enhance)p->warm_estimator(true);}
    HWND dest=preview(opt,a,src,UINT(size.Width),UINT(size.Height));
    report_output_route(dest,a);auto outputMonitor=MonitorFromWindow(dest,MONITOR_DEFAULTTONEAREST);
    Hud hud(opt.hud,opt.hudScale,opt.hudOpacity,opt.hudCorner,srcAdapter.desc.Description,a.desc.Description,pci_link(srcAdapter.desc,false,"source"),pci_link(a.desc,false,"fg"));
    // Wait handle outlives the worker on normal and exceptional exits.
    struct WaitHandle{HANDLE h=nullptr;~WaitHandle(){if(h)CloseHandle(h);}} capacity;
    std::unique_ptr<FrameDelivery> delivery;
    if(!opt.serialDelivery){
        try{delivery=std::make_unique<FrameDelivery>(fg,opt.fermiNative?fg:make_gpu(a.ptr.get(),false),opt,ow,oh);}
        catch(...){std::cout<<"DELIVERY: shared output unavailable; using serial compatibility path."<<std::endl;}
    }
    if(!delivery){ow=w;oh=h;if(opt.multiplier>=3||opt.multiplier==0||opt.outputHeight||opt.enhance)std::cout<<"DELIVERY: serial fallback limited to 2x/Off and unprocessed output."<<std::endl;}
    std::cout<<"MODE requested="<<opt.multiplier<<" transfer="<<w<<"x"<<h<<" output="<<ow<<"x"<<oh<<" enhancement="<<opt.enhance<<std::endl;
    // Present on the GPU that owns the monitor whenever that is not the FG GPU.
    Gpu monitorGpu;
    if(delivery&&delivery->is_native()&&!opt.directPresent){
        for(auto const& candidate:adapters())for(auto const& out:outputs(candidate))if(out.Monitor==outputMonitor&&!monitorGpu.dev&&
            (candidate.desc.AdapterLuid.LowPart!=a.desc.AdapterLuid.LowPart||candidate.desc.AdapterLuid.HighPart!=a.desc.AdapterLuid.HighPart)){
            monitorGpu=make_gpu(candidate.ptr.get(),false);if(opt.gpuPriority)raise_priority(monitorGpu,"display");
            delivery->bridge_to(monitorGpu);
            std::wcout<<L"DISPLAY BRIDGE: frames are carried to "<<candidate.desc.Description<<L" and presented there."<<std::endl;
        }
    }
    const bool bridge=bool(monitorGpu.dev);
    Gpu const& outputGpu=bridge?monitorGpu:delivery?delivery->output_gpu():fg;
    auto dxgi=outputGpu.dev.as<IDXGIDevice>();com_ptr<IDXGIAdapter> adapter;
    check_hresult(dxgi->GetAdapter(adapter.put()));com_ptr<IDXGIFactory> fact;
    check_hresult(adapter->GetParent(__uuidof(IDXGIFactory),fact.put_void()));
    DXGI_SWAP_CHAIN_DESC d{};d.BufferDesc.Width=ow;d.BufferDesc.Height=oh;d.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count=1;d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;d.BufferCount=2;
    d.OutputWindow=dest;d.Windowed=TRUE;d.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
    com_ptr<IDXGISwapChain> swap;
    com_ptr<IDXGIFactory2> factory2;
    UINT swapFlags=0;
    if((bridge||!opt.legacyPresent)&&SUCCEEDED(fact->QueryInterface(__uuidof(IDXGIFactory2),factory2.put_void()))){
        DXGI_SWAP_CHAIN_DESC1 f{};f.Width=ow;f.Height=oh;f.Format=d.BufferDesc.Format;f.SampleDesc.Count=1;f.BufferUsage=d.BufferUsage;f.BufferCount=bridge?3:2;f.Scaling=DXGI_SCALING_STRETCH;f.SwapEffect=bridge?DXGI_SWAP_EFFECT_FLIP_DISCARD:DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;f.AlphaMode=DXGI_ALPHA_MODE_IGNORE;
        com_ptr<IDXGISwapChain1> flip;
        f.Flags=DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
        HRESULT hr=factory2->CreateSwapChainForHwnd(outputGpu.dev.get(),dest,&f,nullptr,nullptr,flip.put());
        if(FAILED(hr)){flip=nullptr;f.Flags=0;hr=factory2->CreateSwapChainForHwnd(outputGpu.dev.get(),dest,&f,nullptr,nullptr,flip.put());}
        if(SUCCEEDED(hr)){swap=flip.as<IDXGISwapChain>();swapFlags=f.Flags;}
    }
    bool flipModel=bool(swap);
    if(!swap)check_hresult(fact->CreateSwapChain(outputGpu.dev.get(),&d,swap.put()));
    if(swapFlags){
        auto sc2=swap.try_as<IDXGISwapChain2>();
        if(sc2&&SUCCEEDED(sc2->SetMaximumFrameLatency(bridge&&opt.pacing!=0?2:1)))capacity.h=sc2->GetFrameLatencyWaitableObject();
    }
    std::cout<<(flipModel?(bridge?"PRESENT flip-discard on display GPU":"PRESENT flip-sequential"):"PRESENT legacy-discard")<<" waitable="<<(capacity.h?"yes":"no")<<std::endl;
    auto dxgiDev=outputGpu.dev.as<IDXGIDevice1>();
    if(!swapFlags)dxgiDev->SetMaximumFrameLatency(opt.legacyPresent&&!(delivery&&delivery->is_native()&&opt.pacing==0)?2:1);
    bool forceBlocking=opt.blockingPresent;
    std::cout<<"SCHEDULER paced-real-retry syncInterval="<<(opt.vsync&&!opt.fastLegacy?1:0)<<" blocking="<<(forceBlocking?"yes":"no")<<std::endl;
    check_hresult(fact->MakeWindowAssociation(dest,DXGI_MWA_NO_ALT_ENTER));
    if(delivery)delivery->start(swap,swapFlags,capacity.h);
    std::cout<<"DELIVERY "<<(delivery?(delivery->is_native()?"Fermi Native single-device individual texture pool":"independent shared-output worker; two pair slots"):"serial compatibility")<<std::endl;
    SensorWorker sensors(srcAdapter.desc,a.desc);
    CaptureProducer producer(source,item,src,opt.base,chosenHeight,opt.dedupe);
    auto start=Clock::now(),last=start-10s,lastLog=start,lastReal=start;
    auto interval=std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0/opt.base));
    // This thread mostly sleeps, but a late wake-up costs a whole refresh.
    SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_HIGHEST);
    // While a game has focus Windows may run this process at reduced clocks and ignore
    // its 1 ms timer request. Opt out of both; this does not raise its priority class.
    bool unthrottled=false;
    {
        struct Throttle{ULONG version,control,state;} off{1,0x1|0x4,0};
        using Set=BOOL(WINAPI*)(HANDLE,int,void*,DWORD);
        auto set=reinterpret_cast<Set>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"),"SetProcessInformation")));
        if(set){unthrottled=set(GetCurrentProcess(),4,&off,sizeof(off))!=FALSE;if(!unthrottled){off.control=0x1;unthrottled=set(GetCurrentProcess(),4,&off,sizeof(off))!=FALSE;}}
    }
    int next=0;bool first=true;
    std::optional<Captured> latestCpu;unsigned cpuSuperseded=0;
    unsigned captured=0,presents=0,dropped=0,generated=0,duplicates=0,cuts=0,gpuCount=0,overBudget=0;
    double transfer=0,pair=0,bytes=0,gpuMs=0,cadence=ms(interval),readbackMs=0,copyMs=0,uploadMs=0,presentMs=0,queueMs=0,sourceSubmitMs=0,backCopyMs=0,midpointCpuMs=0,realCpuMs=0;
    unsigned realDispatches=0;
    unsigned presentDrops=0,attempts=0,poor=0,good=0,blackSamples=0;
    unsigned fgAttempts=0,fgPresentDrops=0,lateFrames=0,warmupFrames=0,pausedFrames=0;
    bool reportedFirstMidpoint=false;
    bool paused=false,keyWasDown=false,hudKeyWasDown=false;
    RECT lastOverlay{};auto trackAt=Clock::now()-1s;
    GpuTimer gpuTimer(fg);std::vector<uint8_t> prior,priorPixels;
    bool marker=false,markerKeyWasDown=false,hiddenForFocus=false;
    uint64_t sourceId=0,presentId=0;
    unsigned schedulerSkips=0,skipRepeat=0,skipCapacity=0,realAccepted=0,realAbandoned=0,realRejected=0,realRetries=0,realDeadlineAttempts=0,completionCount=0,completionUntracked=0,pairCount=0;
    std::array<com_ptr<ID3D11Query>,8> completionQueries;
    std::deque<size_t> completions;
    D3D11_QUERY_DESC completionDesc{D3D11_QUERY_EVENT,0};
    for(auto& q:completionQueries)if(FAILED(fg.dev->CreateQuery(&completionDesc,q.put())))q=nullptr;
    auto trackCompletion=[&](){
        for(size_t i=0;i<completionQueries.size();++i){
            if(completionQueries[i]&&std::find(completions.begin(),completions.end(),i)==completions.end()){
                fg.ctx->End(completionQueries[i].get());completions.push_back(i);return;
            }
        }
        ++completionUntracked;
    };
    auto collectCompletions=[&](){
        while(!completions.empty()){
            HRESULT hr=fg.ctx->GetData(completionQueries[completions.front()].get(),nullptr,0,D3D11_ASYNC_GETDATA_DONOTFLUSH);
            if(hr==S_FALSE)break;
            if(hr==S_OK)++completionCount;else ++completionUntracked;
            completions.pop_front();
        }
    };
    std::ofstream trace;
    if(!delivery&&!opt.tracePath.empty()){
        trace.open(std::filesystem::path(opt.tracePath),std::ios::out|std::ios::trunc);
        if(trace.is_open())trace<<"pid,present_id,source_id,kind,qpc_begin,qpc_end,accepted,hresult,marker\n";
        else std::cout<<"WARNING: presentation trace unavailable; capture continues."<<std::endl;
    }
    std::ofstream contentTrace;
    if(!opt.tracePath.empty()){
        auto path=std::filesystem::path(opt.tracePath);path+=L".content.csv";
        contentTrace.open(path,std::ios::out|std::ios::trunc);
        if(contentTrace.is_open())contentTrace<<"present_id,pixels,different_prev,different_next,confident_pixels,motion_pixels,blend_fallback\n";
        else std::cout<<"WARNING: content trace unavailable; capture continues."<<std::endl;
    }
    std::ofstream metricsFile;
    if(!opt.tracePath.empty()){
        auto path=std::filesystem::path(opt.tracePath);path+=L".metrics.csv";
        metricsFile.open(path,std::ios::out|std::ios::trunc);
        if(metricsFile.is_open())metricsFile<<"elapsed_s,captured_fps,midpoint_present_fps,present_accepted_fps,skipped,probable_duplicates,cuts,capture_to_upload_ms,pair_wall_ms,payload_MBps,fg_gpu_ms,source_util_pct,source_temp_c,fg_util_pct,fg_temp_c,source_budget_pct,fg_budget_pct,readback_ready_ms,cpu_copy_ms,upload_call_ms,present_call_ms,handoff_queue_ms,present_drops,width,height,wgc_arrivals_fps,source_ready_fps,source_submit_ms,backbuffer_copy_call_ms,midpoint_cpu_submit_ms,real_cpu_submit_ms,gpu_timer_samples,gpu_timer_missed,gpu_timer_failed,gpu_timer_disjoint,gpu_timer_pending,completion_pending,staging_full,staging_superseded,real_accepted,midpoint_accepted,real_abandoned,skip_capacity,skip_repeat,blocking_present,delivery_worker,delivery_queue_full,delivery_stale_midpoints,delivery_pair_age_ms,delivery_publish_ms,delivery_gpu_wait_ms,delivery_present_inflight_ms,delivery_slots_busy,delivery_output_pending,delivery_buffer_stalls,delivery_buffer_stall_ms,delivery_capacity_skips,delivery_mid_capacity_waits,accepted_multiplier,requested_multiplier,active_multiplier,output_width,output_height,enhancement_active,refresh_hz,fermi_native,source_timestamp_samples,source_cadence_ms,cpu_superseded,fg_local_mib,fg_nonlocal_mib,fg_local_budget_mib,fg_dedicated_capacity_mib,residency_full,residency_shared,residency_evicted,native_pool_mib,first_generated,second_generated,reader_mutex_misses,reader_mutex_call_ms,writer_mutex_misses,writer_mutex_call_ms,native_max_poll_gap_ms,native_max_fence_age_ms,native_shed_pairs,generated_attempts,native_dispatches_avoided,native_deadline_misses,native_rejected_phases,native_delivery_pct,native_wasted_phases,native_present_interval_p95_ms,distinct_input_fps,exact_repeats_suppressed,distinct_period_ms,age_bypasses,queue_bypasses,pacing_mode,native_present_interval_p99_ms,native_real_age_ms,native_expired_real_due,native_expired_deadline,native_production_ready_ms,native_production_samples,native_fence_watchdog_flushes,third_generated,limit_code\n";
        else std::cout<<"WARNING: persistent metrics unavailable."<<std::endl;
    }
    struct ContentProbe {
        com_ptr<ID3D11Texture2D> staging,motionStaging;std::vector<uint8_t> prev,next;
        UINT w=0,h=0,block=32,bw=0,bh=0;uint64_t id=0;bool pending=false,marked=false,blend=false;
    } probe;
    auto nextProbeAt=Clock::now();bool probeSecond=false;
    auto collectProbe=[&](){
        if(!probe.pending)return;
        D3D11_MAPPED_SUBRESOURCE map{};
        auto hr=fg.ctx->Map(probe.staging.get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&map);
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING)return;
        check_hresult(hr);
        D3D11_MAPPED_SUBRESOURCE motionMap{};
        auto motionHr=fg.ctx->Map(probe.motionStaging.get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&motionMap);
        if(motionHr!=S_OK){fg.ctx->Unmap(probe.staging.get(),0);if(motionHr==DXGI_ERROR_WAS_STILL_DRAWING)return;check_hresult(motionHr);return;}
        ContentDifference d;uint64_t confident=0,motionPixels=0;
        for(UINT by=0;by<(probe.h+probe.block-1)/probe.block;++by){
            auto row=reinterpret_cast<const float*>(static_cast<const uint8_t*>(motionMap.pData)+size_t(by)*motionMap.RowPitch);
            for(UINT bx=0;bx<(probe.w+probe.block-1)/probe.block;++bx){
                uint64_t area=uint64_t(std::min(probe.block,probe.w-bx*probe.block))*std::min(probe.block,probe.h-by*probe.block);
                motionPixels+=area;if(row[bx*4+2]<0.12f)confident+=area;
            }
        }
        fg.ctx->Unmap(probe.motionStaging.get(),0);
        try{d=measure_content(static_cast<const uint8_t*>(map.pData),map.RowPitch,probe.w,probe.h,probe.prev,probe.next,probe.marked);}
        catch(...){fg.ctx->Unmap(probe.staging.get(),0);throw;}
        fg.ctx->Unmap(probe.staging.get(),0);probe.pending=false;
        std::cout<<"FG CONTENT presentId="<<probe.id<<" comparedPixels="<<d.pixels<<" differentPrev="<<d.differentPrev<<" differentNext="<<d.differentNext<<" confidentPixels="<<confident<<"/"<<motionPixels<<" fallback="<<(probe.blend?"blend":"endpoint")<<std::endl;
        if(contentTrace.is_open()){contentTrace<<probe.id<<','<<d.pixels<<','<<d.differentPrev<<','<<d.differentNext<<','<<confident<<','<<motionPixels<<','<<(probe.blend?1:0)<<'\n';contentTrace.flush();}
        probe.prev.clear();probe.next.clear();
    };
    auto qpc=[](){LARGE_INTEGER t{};QueryPerformanceCounter(&t);return t.QuadPart;};
    auto available=[&](){return !capacity.h||WaitForSingleObject(capacity.h,0)==WAIT_OBJECT_0;};
    FrameSchedule schedule;
    bool pendingRepeat=false,pendingRendered=false,pendingMarker=false;Clock::time_point pairStart{};
    auto present=[&](bool midpoint,bool repeat=false,bool forceNonblocking=false){
        auto copyStart=Clock::now();com_ptr<ID3D11Texture2D> back;
        check_hresult(swap->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()));
        fg.ctx->CopyResource(back.get(),p->result.get());
        auto before=Clock::now();backCopyMs+=ms(before-copyStart);++attempts;
        auto qb=qpc();
        UINT sync=opt.vsync&&!opt.fastLegacy?1u:0u;
        bool blocking=forceBlocking&&!forceNonblocking;
        HRESULT hr=swap->Present(sync,blocking?0:DXGI_PRESENT_DO_NOT_WAIT);
        auto qe=qpc();
        presentMs+=ms(Clock::now()-before);
        ++presentId;
        if(trace.is_open()&&presentId<=1000000)trace<<GetCurrentProcessId()<<','<<presentId<<','<<sourceId<<','<<(midpoint?"midpoint":repeat?"repeat":"real")<<','<<qb<<','<<qe<<','<<(hr==S_OK?1:0)<<','<<static_cast<long>(hr)<<','<<(marker?1:0)<<'\n';
        if(!blocking&&!forceBlocking&&(hr==DXGI_ERROR_INVALID_CALL||hr==DXGI_ERROR_UNSUPPORTED||hr==E_INVALIDARG)){
            forceBlocking=true;
            std::cout<<"PRESENT FALLBACK: driver rejected nonblocking flags; subsequent attempts use blocking compatibility."<<std::endl;
            ++presentDrops;return false;
        }
        if(hr==DXGI_ERROR_WAS_STILL_DRAWING||hr==DXGI_STATUS_OCCLUDED){++presentDrops;return false;}
        check_hresult(hr);
        if(hr!=S_OK){++presentDrops;return false;}
        ++presents;if(!midpoint)++realAccepted;return true;
    };
    std::cout<<"Capture "<<w<<"x"<<h<<" cap "<<opt.base<<" FPS; dedicated source worker. F12 stops."<<std::endl;
    RefreshBudget phaseBudget;AutoGate autoGate;const bool autoMode=opt.multiplier==0&&opt.overlay&&delivery;
    std::unique_ptr<CpuMotion> cpuMotion;if(opt.cpuMotion&&opt.multiplier!=1)cpuMotion=std::make_unique<CpuMotion>();
    double cpuMotionMs=0;unsigned cpuMotionCount=0;
    DistinctCadence distinct;
    Clock::time_point changedAt{};
    unsigned changed=0,suppressed=0,ageSkips=0,queueSkips=0;
    auto observeChange=[&](Captured const& sample){
        auto stamp=sample.sourceAt;
        if(changedAt!=Clock::time_point{}&&stamp>changedAt)distinct.observe(ms(stamp-changedAt));
        changedAt=stamp;++changed;
    };
    unsigned avoided=0;
    bool minimized=false;
    bool warnedFullscreen=false;
    unsigned deliveryFull=0;double deliveryPublishMs=0;unsigned deliveryPublished=0;
    auto narrow=[](std::wstring const& text){std::string out;for(wchar_t c:text)out+=c==L'\u00d7'?'x':c<128?static_cast<char>(c):'?';return out;};
    bool linkSampled=false;std::ofstream limitLog(beside_exe(L"mirage-limit-log.txt"),std::ios::out|std::ios::trunc);
    if(limitLog.is_open())limitLog<<"Mirage v1-beta5\nsource "<<narrow(srcAdapter.desc.Description)<<"\nfg "<<narrow(a.desc.Description)
        <<"\nmultiplier "<<opt.multiplier<<" pacing "<<opt.pacing<<" transfer "<<w<<"x"<<h<<" output "<<ow<<"x"<<oh<<" cap "<<opt.base
        <<" gpu-priority "<<opt.gpuPriority<<" fermi-native "<<opt.fermiNative<<" cpu-motion "<<opt.cpuMotion<<" edge-motion "<<opt.edgeMotion<<" over-game "<<(opt.overlay?(opt.overlayAuto?"auto":"yes"):"NO")<<" display-bridge "<<bridge<<" flip "<<flipModel<<" waitable "<<(capacity.h!=nullptr)<<" background-throttle "<<(unthrottled?"off":"unknown")<<'\n';
    while(pump()&&IsWindow(src)&&!stop.stopped()){
        if(delivery)delivery->check_failure();
        auto now=Clock::now();
        if(opt.duration&&now-start>=std::chrono::seconds(opt.duration))break;
        bool key=(GetAsyncKeyState(VK_CONTROL)&0x8000)&&(GetAsyncKeyState(VK_F10)&0x8000);
        if(key&&!keyWasDown){paused=!paused;std::cout<<(paused?"FG paused; real frames only":"FG resumed")<<std::endl;}
        keyWasDown=key;
        bool markerKey=(GetAsyncKeyState(VK_CONTROL)&0x8000)&&(GetAsyncKeyState(VK_F9)&0x8000);
        if(markerKey&&!markerKeyWasDown){marker=!marker;if(marker)nextProbeAt=Clock::now();std::cout<<"FRAME MARKERS "<<(marker?"on: green real, purple midpoint, yellow byte-identical capture":"off")<<std::endl;}
        markerKeyWasDown=markerKey;
        bool hudKey=(GetAsyncKeyState(VK_CONTROL)&0x8000)&&(GetAsyncKeyState(VK_F11)&0x8000);
        if(hudKey&&!hudKeyWasDown)hud.toggle();hudKeyWasDown=hudKey;
        if(!warnedFullscreen&&GetForegroundWindow()==src&&now-lastReal>2s){
            QUERY_USER_NOTIFICATION_STATE state{};
            if(SUCCEEDED(SHQueryUserNotificationState(&state))&&state==QUNS_RUNNING_D3D_FULL_SCREEN){
                warnedFullscreen=true;
                std::cout<<"CAPTURE WARNING: Windows reports fullscreen Direct3D. Switch to Borderless or Windowed mode."<<std::endl;
            }
        }
        if(!opt.overlay&&IsIconic(src)){
            if(!minimized){
                minimized=true;producer.set_suspended(true);if(delivery)delivery->set_visible(false);
                schedule.clear();latestCpu.reset();first=true;historyCount=0;prior.clear();priorPixels.clear();
                std::cout<<"CAPTURE WARNING: game minimized. Restore its window to resume."<<std::endl;
            }
            lastReal=now;std::this_thread::sleep_for(30ms);continue;
        }
        if(minimized){minimized=false;producer.set_suspended(false);if(delivery)delivery->set_visible(true);}
        if(opt.overlay){
            HWND foreground=GetForegroundWindow();
            bool focused=foreground==src||(foreground&&GetAncestor(foreground,GA_ROOTOWNER)==src);
            if(!focused||IsIconic(src)){
                if(!hiddenForFocus){
                    hiddenForFocus=true;producer.set_suspended(true);if(delivery)delivery->set_visible(false);
                    std::cout<<"WAITING FOR GAME FOCUS: focus the game window to resume Mirage."<<std::endl;
                    if(schedule.pending){schedule.clear();++realAbandoned;}
                    if(latestCpu){producer.recycle(std::move(latestCpu->pixels));latestCpu.reset();}
                    first=true;next=0;historyCount=0;prior.clear();
                    if(!priorPixels.empty())producer.recycle(std::move(priorPixels));priorPixels.clear();
                    ShowWindow(dest,SW_HIDE);hud.hide();autoGate.reset();distinct={};changedAt={};
                }
                std::this_thread::sleep_for(15ms);lastReal=now;continue;
            }
            if(hiddenForFocus){hiddenForFocus=false;producer.set_suspended(false);if(delivery)delivery->set_visible(true);std::cout<<"GAME FOCUSED: Mirage resumed."<<std::endl;}
            if(!autoGate.off&&(now-trackAt>=100ms||!IsWindowVisible(dest))){
                RECT r{};GetWindowRect(src,&r);
                if(!EqualRect(&r,&lastOverlay)||!IsWindowVisible(dest))SetWindowPos(dest,HWND_TOPMOST,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOACTIVATE|SWP_SHOWWINDOW);
                lastOverlay=r;trackAt=now;
            }
        }
        auto currentMonitor=MonitorFromWindow(dest,MONITOR_DEFAULTTONEAREST);
        if(currentMonitor!=outputMonitor){outputMonitor=currentMonitor;report_output_route(dest,a);}
        hud.move(dest);
        // Keep one real frame pending after an accepted midpoint. Never consume
        // a newer source until the pending real has been attempted or expired.
        collectCompletions();collectProbe();
        if(delivery)delivery->tick();
        if(!delivery&&schedule.pending){
            auto tick=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
            bool deadline=schedule.expired(tick);
            // Deadline is a final nonblocking real-frame attempt, not a silent discard.
            if(deadline||(schedule.due(tick)&&available())){
                if(schedule.attempts)++realRetries;
                if(deadline)++realDeadlineAttempts;
                if(!pendingRendered||pendingMarker!=marker){
                    auto realStart=Clock::now();p->generate(next,next,false,marker?(pendingRepeat?3u:1u):0u);
                    realCpuMs+=ms(Clock::now()-realStart);++realDispatches;
                    pendingRendered=true;pendingMarker=marker;
                }
                bool accepted=present(false,pendingRepeat,deadline&&!forceBlocking);
                if(!accepted)++realRejected;
                if(accepted||deadline){
                    pair+=ms(Clock::now()-pairStart);++pairCount;schedule.clear();next=(next+1)%3;
                    if(!accepted)++realAbandoned;
                }else schedule.retry(tick);
            }
        }
        // Keep consuming fresh CPU packets only when a bounded output slot is available.
        // No compute dispatch is submitted merely to wait behind a blocked Present.
        unsigned requested=opt.multiplier==0?work.multiplier:static_cast<unsigned>(opt.multiplier);
        int deliverySlot=-1;
        std::optional<Captured> frame;
        if(autoMode&&!paused&&autoGate.update(distinct.period,distinct.samples,delivery->refresh_hz(),std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count())){
            std::cout<<"AUTO "<<(autoGate.off?"off: the game already nearly fills the display":"on: generating frames")<<" (game "<<1000.0/distinct.period<<" FPS)"<<std::endl;
            if(latestCpu){producer.recycle(std::move(latestCpu->pixels));latestCpu.reset();}
            first=true;next=0;historyCount=0;phaseBudget={};if(cpuMotion)cpuMotion->reset();
            prior.clear();if(!priorPixels.empty())producer.recycle(std::move(priorPixels));priorPixels.clear();
            delivery->set_visible(!autoGate.off);
            if(autoGate.off)ShowWindow(dest,SW_HIDE); // tracking shows it again when generation resumes
        }
        if(autoGate.off){
            // Keep measuring distinct game frames, but show the game itself.
            if(auto fresh=producer.take()){
                lastReal=now;
                if(prior==fresh->fingerprint&&priorPixels==fresh->pixels){producer.recycle(std::move(fresh->pixels));++suppressed;}
                else{
                    observeChange(*fresh);prior=std::move(fresh->fingerprint);
                    if(!priorPixels.empty())producer.recycle(std::move(priorPixels));
                    priorPixels=std::move(fresh->pixels);
                }
            }
        }else if(delivery){
            if(auto fresh=producer.take()){
                // Check the pending packet first. A repeated capture must not replace
                // its timestamp or use an upload, reservation or presentation slot.
                bool same=latestCpu?
                    (latestCpu->w==fresh->w&&latestCpu->h==fresh->h&&latestCpu->fingerprint==fresh->fingerprint&&latestCpu->pixels==fresh->pixels):
                    (!first&&w==fresh->w&&h==fresh->h&&prior==fresh->fingerprint&&priorPixels==fresh->pixels);
                lastReal=now;
                if(same){producer.recycle(std::move(fresh->pixels));++suppressed;}
                else{
                    if(first&&!latestCpu){distinct={};changedAt={};}
                    observeChange(*fresh);
                    if(latestCpu){producer.recycle(std::move(latestCpu->pixels));++cpuSuperseded;++dropped;}
                    latestCpu=std::move(fresh);
                }
            }
            // An occupied pool must not stall a real frame just to reserve extra phases.
            if(latestCpu)deliverySlot=delivery->reserve(paused?1u:requested,delivery->is_native()||opt.multiplier==0);
            if(deliverySlot>=0&&latestCpu){frame=std::move(latestCpu);latestCpu.reset();}
            else if(deliverySlot<0&&latestCpu)++deliveryFull;
        }else if(!schedule.pending){
            frame=producer.take();
            if(frame&&!first&&frame->w==w&&frame->h==h&&frame->fingerprint==prior&&frame->pixels==priorPixels){
                producer.recycle(std::move(frame->pixels));frame.reset();++suppressed;lastReal=now;
            }
            if(frame){if(first){distinct={};changedAt={};}observeChange(*frame);}
        }
        dropped+=producer.get_skipped();auto newDupes=producer.get_duplicates();duplicates+=newDupes;
        if(newDupes)lastReal=now;
        if(!frame&&!latestCpu&&!schedule.pending&&producer.done()&&!producer.has_ready())break;
        if(!frame&&!schedule.pending&&!latestCpu&&now-lastReal>10s)throw std::runtime_error("No new source frames for 10 seconds. Switch to borderless or windowed mode and retry.");
        if(frame){
            bool black=!frame->fingerprint.empty()&&std::all_of(frame->fingerprint.begin(),frame->fingerprint.end(),[](uint8_t x){return x<=2;});
            if(black){if(++blackSamples==1)std::cout<<"CAPTURE WARNING: source sample is black; check target window, capture support and visibility."<<std::endl;}
            else blackSamples=0;
            if(frame->w!=w||frame->h!=h){
                // Invalidate old-size frames before allocating the replacement pipeline.
                if(delivery){delivery->set_visible(false);delivery->set_visible(true);}
                w=frame->w;h=frame->h;
                probe=ContentProbe{};nextProbeAt=Clock::now();
                fg.ctx->ClearState();p.reset();
                p=std::make_unique<Pipeline>(source,fg,w,h,false,opt.dynamicLiveUpload&&!opt.legacyUpload);p->quality=static_cast<UINT>(opt.quality);p->block=opt.quality==0?32u:16u;p->blendFallback=opt.blendFallback;
                if(delivery){auto dims=output_size(w,h,opt.outputHeight,delivery->planes());ow=dims.first;oh=dims.second;}
                else{ow=w;oh=h;check_hresult(swap->ResizeBuffers(0,w,h,DXGI_FORMAT_UNKNOWN,swapFlags));}
                first=true;next=0;historyCount=0;prior.clear();if(!priorPixels.empty())producer.recycle(std::move(priorPixels));priorPixels.clear();cadence=ms(interval);
                std::cout<<"RESIZE "<<w<<"x"<<h<<" FABRIC upload="<<(p->dynamicUpload?"write-discard-to-default":"update-subresource-default")<<std::endl;
            }
            if(delivery&&!delivery->is_native()&&!delivery->prepare(deliverySlot,ow,oh)){
                delivery->cancel(deliverySlot);producer.recycle(std::move(frame->pixels));++dropped;
                std::this_thread::sleep_for(1ms);continue;
            }
            auto began=Clock::now();readbackMs+=frame->readbackMs;sourceSubmitMs+=frame->submitMs;copyMs+=frame->copyMs;queueMs+=std::max(0.0,ms(began-frame->at)-frame->readbackMs-frame->copyMs);
            p->upload_cpu(frame->pixels.data(),next);uploadMs+=ms(Clock::now()-began);transfer+=ms(Clock::now()-frame->at);
            bytes+=double(w)*h*4;
            auto elapsed=first?interval:frame->sourceAt-last;last=frame->sourceAt;lastReal=now;++captured;++sourceId;
            double sourcePeriod=distinct.period;
            if(sourcePeriod>0)cadence=std::clamp(sourcePeriod,ms(interval),200.0);
            else if(!first)cadence=0.8*cadence+0.2*std::clamp(ms(elapsed),ms(interval),200.0);
            bool cut=false;
            if(prior.size()==frame->fingerprint.size()&&!prior.empty()){
                unsigned large=0;
                for(size_t k=0;k<prior.size();k+=3){
                    int rgb=0;
                    for(size_t c=0;c<3;++c)rgb+=std::abs(int(prior[k+c])-int(frame->fingerprint[k+c]));
                    if(rgb>180)++large;
                }
                // A bright local effect should not reset the entire history.
                cut=large*6>prior.size()&&double(difference(prior,frame->fingerprint))/prior.size()>58.0;
            }
            bool expired=ms(Clock::now()-frame->at)>std::max(100.0,2.0*cadence);
            if(expired)++lateFrames;
            bool discontinuity=!first&&(elapsed<=Clock::duration::zero()||ms(elapsed)>std::max(100.0,2.5*cadence));
            if(cut||discontinuity||first){distinct={};changedAt=frame->sourceAt;historyCount=0;phaseBudget={};}
            cut=cut||discontinuity;
            bool repeat=!prior.empty()&&prior==frame->fingerprint&&priorPixels==frame->pixels;
            bool midpointAccepted=false;auto midpointStart=Clock::now();
            unsigned mode=delivery?delivery->admitted(requested):requested;
            if(!delivery&&mode>2)mode=2;
            if(delivery&&delivery->is_native()){
                if(first||paused||cut||repeat)phaseBudget={};
                else {
                    bool backlog=delivery->overdue_real();
                    bool tooOld=ms(Clock::now()-frame->sourceAt)>std::max(80.0,cadence*(opt.pacing==0?1.75:opt.pacing==1?2.5:3.0));
                    if(mode>1&&tooOld)++ageSkips;
                    else if(mode>1&&backlog)++queueSkips;
                    unsigned ceiling=opt.pacing==0?std::min(2u,mode):mode;
                    unsigned allowed=phaseBudget.choose(ceiling,cadence,delivery->refresh_hz(),backlog||tooOld);
                    allowed=delivery->fit_phases(allowed,cadence);
                    avoided+=requested-allowed;
                    mode=allowed;
                }
            }
            bool extra=delivery&&(opt.enhance==1||(opt.enhance==2&&work.enhanced));
            p->refine=extra;p->occlusion=extra;p->cacheKernel=opt.fermiCache;
            bool eligible=mode>1&&midpoint_eligible(first,paused,cut,repeat);
            if(delivery&&delivery->is_native()){
                delivery->trim_reservation(eligible?mode:1u);
                require(delivery->prepare(deliverySlot,ow,oh),"Native output preparation failed.");
            }
            bool midpointCapacity=eligible&&(delivery||available());
            uint64_t midpointId=0,secondId=0,thirdId=0;
            // Native unscaled phases can write directly to their private output texture.
            auto direct=[&](UINT plane)->DeliveryOutputBuffer*{
                return delivery&&w==ow&&h==oh&&!extra?delivery->direct_target(plane):nullptr;
            };
            auto firstTarget=eligible?direct(0):nullptr;
            // Every real frame enters in order so the pair always matches prior -> frame.
            bool cpuVectors=false;const UINT gpuBlock=p->block;
            if(cpuMotion){
                if(paused)cpuMotion->reset();
                else{
                    auto motionStart=Clock::now();
                    cpuMotion->begin(frame->pixels.data(),int(w),int(h),eligible&&midpointCapacity);
                    // Queued images keep their refresh slots while the pair is searched.
                    while(!cpuMotion->ready()){if(delivery)delivery->tick();std::this_thread::sleep_for(300us);}
                    cpuVectors=cpuMotion->result()&&eligible&&midpointCapacity;
                    if(cpuVectors){p->set_motion(*cpuMotion);p->block=16;p->edges=opt.edgeMotion!=0;cpuMotionMs+=ms(Clock::now()-motionStart);++cpuMotionCount;}
                }
            }
            auto finishPhase=[&](UINT plane){
                auto target=delivery->direct_target(plane);
                if(target)post.apply(p->result.get(),ow,oh,extra,target->image.get(),target->write.get());
                else delivery->copy_image(deliverySlot,post.apply(p->result.get(),ow,oh,extra),plane);
            };
            int previous=(next+2)%3,older=historyCount>=2&&!cut?(next+1)%3:-1;
            if(eligible&&midpointCapacity){
                midpointId=delivery?delivery->allocate_id():presentId+1;
                ++fgAttempts;auto dispatchStart=Clock::now();gpuTimer.start();p->generate(previous,next,true,marker?2u:0u,phase_code(mode,0),cpuVectors,older,firstTarget?firstTarget->write.get():nullptr);
                gpuTimer.stop();trackCompletion();
                midpointCpuMs+=ms(Clock::now()-dispatchStart);
                // Periodic nonblocking evidence, even without diagnostic markers.
                // Bound readback overhead to one sample per five seconds, one in flight.
                auto sampleMidpoint=[&](uint64_t id,ID3D11Texture2D* rendered){
                    if(probe.pending||Clock::now()<nextProbeAt||priorPixels.size()!=frame->pixels.size())return;
                    if(!probe.staging||probe.w!=w||probe.h!=h){
                        probe.staging=texture(fg,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
                        probe.motionStaging=texture(fg,p->bw,p->bh,DXGI_FORMAT_R32G32B32A32_FLOAT,0,true);
                        probe.w=w;probe.h=h;
                    }
                    probe.prev=priorPixels;probe.next=frame->pixels;probe.id=id;probe.pending=true;
                    probe.block=p->block;probe.marked=marker;probe.blend=p->blendFallback;
                    fg.ctx->CopyResource(probe.staging.get(),rendered);
                    fg.ctx->CopyResource(probe.motionStaging.get(),p->motion.get());nextProbeAt=Clock::now()+5s;probeSecond=!probeSecond;
                };
                bool sampleLater=mode>=3&&probeSecond;
                if(!sampleLater)sampleMidpoint(midpointId,firstTarget?firstTarget->image.get():p->result.get());
                midpointStart=Clock::now();
                if(delivery){
                    if(!firstTarget)finishPhase(0);midpointAccepted=true;
                    // Remaining phases reuse the motion field estimated for the first.
                    for(unsigned plane=1;plane+1<mode;++plane){
                        auto extraId=delivery->allocate_id();(plane==1?secondId:thirdId)=extraId;
                        ++fgAttempts;auto extraStart=Clock::now();auto extraTarget=direct(plane);
                        gpuTimer.start();p->generate(previous,next,true,marker?2u:0u,phase_code(mode,plane),true,older,extraTarget?extraTarget->write.get():nullptr);gpuTimer.stop();trackCompletion();
                        midpointCpuMs+=ms(Clock::now()-extraStart);
                        if(sampleLater&&plane==1)sampleMidpoint(extraId,extraTarget?extraTarget->image.get():p->result.get());
                        if(!extraTarget)finishPhase(plane);
                    }
                }
                else if(present(true)){++generated;midpointAccepted=true;if(!reportedFirstMidpoint){reportedFirstMidpoint=true;std::cout<<"FG: first midpoint accepted (not proof of display)."<<std::endl;}}else ++fgPresentDrops;
                p->block=gpuBlock;p->edges=false;
            }else if(first)++warmupFrames;else if(paused||mode==1)++pausedFrames;else if(cut)++cuts;else {
                ++schedulerSkips;if(repeat)++skipRepeat;else ++skipCapacity;
            }
            // Even on legacy chains, do not immediately replace a midpoint.
            // Real frames take priority after any rejection. Bound the wait.
            auto tick=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
            auto halfUs=static_cast<int64_t>(std::clamp(cadence*500.0,4000.0,50000.0));
            auto spent=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now()-midpointStart).count();
            auto hold=midpointAccepted?std::max<int64_t>(0,halfUs-spent):0;
            auto budget=static_cast<int64_t>(std::clamp(cadence*1000.0,25000.0,100000.0));
            if(delivery){
                auto realStart=Clock::now();
                const bool skipLink=delivery->is_bridged()&&!marker&&!opt.realViaFg&&delivery->real_direct(frame->pixels.data(),w,h,ow,oh,extra);
                auto realTarget=skipLink?nullptr:direct(delivery->planes()-1);
                if(!skipLink)p->generate(next,next,false,marker?(repeat?3u:1u):0u,0,false,-1,realTarget?realTarget->write.get():nullptr);
                realCpuMs+=ms(Clock::now()-realStart);++realDispatches;
                if(!skipLink&&!realTarget)finishPhase(delivery->planes()-1);
                auto publishStart=Clock::now();
                delivery->publish(deliverySlot,sourceId,midpointId,secondId,repeat,marker,halfUs,frame->sourceAt,thirdId);
                deliveryPublishMs+=ms(Clock::now()-publishStart);++deliveryPublished;
                if(delivery->is_native())delivery->tick();
                pair+=ms(Clock::now()-began);++pairCount;next=(next+1)%3;
            }else{
                schedule.arm(tick,hold,hold+budget);
                pendingRepeat=repeat;pendingRendered=false;pairStart=began;
            }
            historyCount=cut?1u:std::min(3u,historyCount+1);prior=std::move(frame->fingerprint);if(!priorPixels.empty())producer.recycle(std::move(priorPixels));priorPixels=std::move(frame->pixels);first=false;
        }else std::this_thread::sleep_for(1ms);
        gpuTimer.collect(gpuMs,gpuCount);collectCompletions();collectProbe();
        auto end=Clock::now();
        if(end-lastLog>=1s){
            double seconds=std::chrono::duration<double>(end-lastLog).count();
            check_hresult(fg.dev->GetDeviceRemovedReason());
            check_hresult(source.dev->GetDeviceRemovedReason());
            auto [ss,fs]=sensors.sample();
            double sb=budget_usage(source),fb=budget_usage(fg);
            std::vector<com_ptr<IDXGIResource>> owned;
            for(auto const& t:p->frames)if(t)owned.push_back(t.as<IDXGIResource>());
            owned.push_back(p->motion.as<IDXGIResource>());owned.push_back(p->result.as<IDXGIResource>());
            if(delivery)delivery->memory_resources(owned);
            std::vector<IDXGIResource*> resources;for(auto const& resource:owned)resources.push_back(resource.get());
            // Sample at report cadence; never query residency on every frame.
            auto memory=memory_sample(fg,resources);
            unsigned timestampSamples=producer.get_timestamp_samples();
            DeliveryStats deliveryStats{};
            if(delivery){
                deliveryStats=delivery->take_stats();
                presents=deliveryStats.accepted;generated=deliveryStats.midpoints;realAccepted=deliveryStats.real;
                presentDrops=deliveryStats.rejected;attempts=deliveryStats.attempts;presentMs=deliveryStats.presentMs;backCopyMs=deliveryStats.copyMs;
                realAbandoned+=deliveryStats.abandoned;realRejected+=deliveryStats.realRejected;realRetries+=deliveryStats.retries;
                forceBlocking=deliveryStats.blocking;
            }
            unsigned wasted=deliveryStats.stale+deliveryStats.capacitySkips+deliveryStats.failedPhases;
            bool nativeMetrics=delivery&&delivery->is_native();
            double efficiency=nativeMetrics&&(generated+wasted)?100.0*generated/(generated+wasted):-1.0;
            auto full=producer.get_ring_full(),stale=producer.get_ring_superseded();
            auto arrivals=producer.get_arrivals(),ready=producer.get_ready();
            if(delivery&&(opt.multiplier==0||opt.enhance==2)){
                double captureRate=distinct.samples?1000.0/std::max(ms(interval),distinct.period):changed/seconds;
                bool pressure=cpuSuperseded>1||deliveryStats.shedPairs||deliveryStats.abandoned||deliveryStats.capacitySkips||deliveryStats.bufferStallMs>cadence||deliveryStats.stale||presentDrops||full;
                bool headroom=gpuCount>0&&gpuMs/gpuCount<cadence*0.12&&captured>=3&&realAccepted>=captured*0.8;
                bool fits=opt.multiplier!=0||(delivery->is_native()?captureRate>0&&captureRate*2.05<delivery->refresh_hz():triple_fits(captureRate,delivery->refresh_hz()));
                work.update(pressure,headroom,fits);
            }
            if(opt.transferHeight<0&&(captured||arrivals||full)){
                double meanTransfer=transfer/std::max(1u,captured),meanPair=pair/std::max(1u,pairCount);
                double targetMs=std::max(ms(interval),std::min(cadence,50.0));
                bool stressed=full>0||cpuSuperseded>1||deliveryStats.bufferStallMs>cadence||(captured&&meanTransfer>targetMs*1.5)||(pairCount&&meanPair>targetMs)||presentDrops>captured/2||(changed>=3&&captured*2<changed);
                bool comfortable=captured/seconds>=800.0/targetMs&&pairCount>0&&meanTransfer<targetMs*0.75&&meanPair<targetMs*0.65&&presentDrops==0&&full==0&&deliveryFull==0;
                poor=stressed?poor+1:0;good=comfortable?good+1:0;
                int nextHeight=chosenHeight;
                if(poor>=3)nextHeight=next_transfer(chosenHeight,true,opt.transferHeight==-2);
                else if(good>=8)nextHeight=next_transfer(chosenHeight,false,opt.transferHeight==-2);
                if(nextHeight!=chosenHeight){chosenHeight=nextHeight;producer.set_height(chosenHeight);poor=good=0;std::cout<<"Adaptive transfer height "<<chosenHeight<<std::endl;}
            }
            HudSample hudData;hudData.capture=captured/seconds;hudData.generated=generated/seconds;hudData.present=presents/seconds;hudData.sourceUtil=ss.util;hudData.sourceTemp=ss.temp;hudData.fgUtil=fs.util;hudData.fgTemp=fs.temp;hudData.sourceBudget=sb>=0?sb*100:-1;hudData.fgBudget=fb>=0?fb*100:-1;hudData.transfer=bytes/seconds/1000000.0;hudData.gpu=gpuCount?gpuMs/gpuCount:-1;hudData.pair=pairCount?pair/pairCount:-1;hudData.width=w;hudData.height=h;hudData.quality=opt.quality;hudData.paused=paused;hud.update(hudData);
            if(opt.quality==1&&gpuCount){double ratio=(gpuMs/gpuCount)/cadence;if(ratio>0.40)p->block=32;else if(ratio<0.18)p->block=16;}
            if(sb>1.0||fb>1.0){if(++overBudget>=3)throw std::runtime_error("Local VRAM budget exceeded for three consecutive samples; capture stopped.");}else overBudget=0;
            std::ostringstream metric;metric<<std::fixed<<std::setprecision(2)<<captured/seconds<<","<<generated/seconds<<","<<presents/seconds
              <<","<<dropped<<","<<duplicates<<","<<cuts<<","<<transfer/std::max(1u,captured)
              <<","<<pair/std::max(1u,pairCount)<<","<<bytes/seconds/1000000.0<<","<<(gpuCount?gpuMs/gpuCount:-1.0)
              <<","<<ss.util<<","<<ss.temp<<","<<fs.util<<","<<fs.temp<<","<<(sb>=0?sb*100:-1)<<","<<(fb>=0?fb*100:-1)<<","<<readbackMs/std::max(1u,captured)<<","<<copyMs/std::max(1u,captured)<<","<<uploadMs/std::max(1u,captured)<<","<<presentMs/std::max(1u,attempts)<<","<<queueMs/std::max(1u,captured)<<","<<presentDrops<<","<<w<<","<<h<<","<<arrivals/seconds<<","<<ready/seconds;
            std::cout<<"METRIC "<<metric.str()<<std::endl;
            auto avg=[](double sum,unsigned count){return count?sum/count:-1.0;};
            LoadSample load;load.arrivals=arrivals/seconds;load.ready=ready/seconds;load.distinct=changed/seconds;
            load.readbackMs=captured?readbackMs/captured:0;load.cadenceMs=cadence;load.presents=presents/seconds;
            load.fgMs=gpuCount&&captured?gpuMs/gpuCount*fgAttempts/captured:0;
            load.cap=static_cast<unsigned>(opt.base);load.hz=delivery?delivery->refresh_hz():60u;load.ringFull=full;
            load.multiplier=paused||autoGate.off?1u:delivery?(opt.multiplier==0?work.multiplier:static_cast<unsigned>(opt.multiplier)):(opt.multiplier==1?1u:2u);
            load.generated=generated;load.wasted=wasted;
            auto limit=classify(load);
            const bool hiddenBehind=!opt.overlay&&covered(dest,src);
            std::ostringstream limitLine;limitLine<<std::fixed<<std::setprecision(1)<<"LIMIT "<<(hiddenBehind?"HIDDEN: the game covers Mirage, so generated frames are not visible":autoGate.off?"AUTO OFF: the game already nearly fills the display":limit_text(limit))
                <<" | game="<<load.arrivals<<" new="<<load.distinct<<" generated="<<generated/seconds<<" sent="<<load.presents<<" SHOWN="<<(deliveryStats.shownKnown?deliveryStats.shown/seconds:-1.0)<<"/"<<load.hz<<"Hz mode="<<load.multiplier
                <<"x | copyMs="<<load.readbackMs<<" cpuMotionMs="<<(cpuMotionCount?cpuMotionMs/cpuMotionCount:0.0)<<" fgMsPerFrame="<<load.fgMs<<" frameTimeMs="<<load.cadenceMs<<" late="<<wasted
                <<" delayMs="<<(realAccepted&&nativeMetrics?deliveryStats.realAge/realAccepted:-1.0)<<" gapP95Ms="<<deliveryStats.p95()<<" retries="<<deliveryStats.midRetries+deliveryStats.retries<<" presentMs="<<avg(presentMs,attempts)<<"/"<<deliveryStats.maxPresentMs<<" loopGapMs="<<deliveryStats.maxPollGapMs
                <<" bridgeMs="<<(deliveryStats.bridged?deliveryStats.bridgeMs/deliveryStats.bridged:-1.0)<<"/"<<deliveryStats.maxBridgeMs
                <<" link570MBs="<<bytes/seconds/1e6<<"/"<<double(deliveryStats.linkBytes)/seconds/1e6
                <<" refreshMs="<<std::setprecision(3)<<(delivery?delivery->refresh_ms():0.0)<<std::setprecision(1)
                <<" skipped(old/queue/cut/same)="<<ageSkips<<'/'<<queueSkips<<'/'<<cuts<<'/'<<suppressed
                <<" unmatched="<<(cpuMotion?cpuMotion->unmatched:0u)<<" gpu%="<<ss.util<<"/"<<fs.util;if(cpuMotion)cpuMotion->unmatched=0;cpuMotionMs=0;cpuMotionCount=0;
            std::cout<<limitLine.str()<<std::endl;
            if(limitLog.is_open()){limitLog<<ms(end-start)/1000.0<<"s "<<limitLine.str()<<'\n';limitLog.flush();}
            // The link idles down on the desktop, so sample it again under game load.
            if(!linkSampled&&end-start>10s){linkSampled=true;
                auto a1=pci_link(srcAdapter.desc,false,"source-under-load"),b1=pci_link(a.desc,false,"fg-under-load");
                if(limitLog.is_open())limitLog<<"PCIE under load: source "<<narrow(a1)<<", fg "<<narrow(b1)<<'\n';
            }
            if(metricsFile.is_open()){
                metricsFile<<ms(end-start)/1000.0<<','<<metric.str()<<','<<avg(sourceSubmitMs,captured)<<','<<avg(backCopyMs,attempts)<<','<<avg(midpointCpuMs,fgAttempts)<<','<<avg(realCpuMs,realDispatches)
                    <<','<<gpuCount<<','<<gpuTimer.missed<<','<<gpuTimer.failed<<','<<gpuTimer.disjointCount<<','<<gpuTimer.pending_count()<<','<<completions.size()<<','<<full<<','<<stale<<','<<realAccepted<<','<<generated<<','<<realAbandoned<<','<<skipCapacity<<','<<skipRepeat<<','<<(forceBlocking?1:0)<<','<<(delivery?1:0)<<','<<deliveryFull<<','<<deliveryStats.stale<<','<<avg(deliveryStats.ageMs,deliveryStats.pairs)<<','<<avg(deliveryPublishMs,deliveryPublished)<<','<<avg(deliveryStats.gpuWaitMs,deliveryStats.gpuWaits)<<','<<(delivery?delivery->inflight_ms():0.0)<<','<<(delivery?delivery->busy_slots():0)<<','<<(delivery?delivery->pending_output():0)<<','<<deliveryStats.bufferStalls<<','<<avg(deliveryStats.bufferStallMs,deliveryStats.bufferStalls)<<','<<deliveryStats.capacitySkips<<','<<deliveryStats.midRetries<<','<<(realAccepted?double(presents)/realAccepted:-1.0)<<','<<opt.multiplier<<','<<(delivery?(opt.multiplier==0?work.multiplier:static_cast<unsigned>(opt.multiplier)):(opt.multiplier==1?1u:2u))<<','<<ow<<','<<oh<<','<<(delivery&&(opt.enhance==1||(opt.enhance==2&&work.enhanced))?1:0)<<','<<(delivery?delivery->refresh_hz():0)<<','<<(delivery&&delivery->is_native()?1:0)<<','<<timestampSamples<<','<<producer.cadence_ms()<<','<<cpuSuperseded<<','<<memory.local<<','<<memory.nonlocal<<','<<memory.localBudget<<','<<memory.capacity<<','<<memory.resident<<','<<memory.shared<<','<<memory.evicted<<','<<(delivery?delivery->allocated_mib():-1)<<','<<deliveryStats.firstGenerated<<','<<deliveryStats.secondGenerated<<','<<deliveryStats.mutexMisses<<','<<deliveryStats.mutexMs<<','<<deliveryStats.producerMutexMisses<<','<<deliveryStats.producerMutexMs<<','<<deliveryStats.maxPollGapMs<<','<<deliveryStats.maxFenceAgeMs<<','<<deliveryStats.shedPairs
                    <<','<<fgAttempts<<','<<avoided<<','<<deliveryStats.deadlineMisses<<','<<deliveryStats.failedPhases
                    <<','<<efficiency<<','<<(nativeMetrics?int(wasted):-1)<<','<<deliveryStats.p95()
                    <<','<<changed/seconds<<','<<suppressed<<','<<distinct.period<<','<<ageSkips<<','<<queueSkips<<','<<opt.pacing
                    <<','<<deliveryStats.p95(99)<<','<<(nativeMetrics&&realAccepted?deliveryStats.realAge/realAccepted:-1.0)
                    <<','<<deliveryStats.realDueMisses<<','<<deliveryStats.deadlineMisses-deliveryStats.realDueMisses
                    <<','<<avg(deliveryStats.productionMs,deliveryStats.productionSamples)<<','<<deliveryStats.productionSamples<<','<<deliveryStats.watchdogFlushes
                    <<','<<deliveryStats.thirdGenerated<<','<<static_cast<int>(limit)<<'\n';
                metricsFile.flush();
            }
            std::cout<<std::fixed<<std::setprecision(2)<<"PIPELINE wgcFps="<<arrivals/seconds<<" readyFps="<<ready/seconds<<" captureFps="<<captured/seconds
                <<" sourceSubmitMs="<<avg(sourceSubmitMs,captured)<<" readbackReadyMs="<<avg(readbackMs,captured)<<" cpuCopyMs="<<avg(copyMs,captured)<<" uploadMs="<<avg(uploadMs,captured)
                <<" handoffMs="<<avg(queueMs,captured)<<" midpointCpuMs="<<avg(midpointCpuMs,fgAttempts)<<" realCpuMs="<<avg(realCpuMs,realDispatches)<<" gpuMs="<<avg(gpuMs,gpuCount)
                <<" backCopyMs="<<avg(backCopyMs,attempts)<<" presentMs="<<avg(presentMs,attempts)<<" pairMs="<<avg(pair,pairCount)
                <<" gpuSamples="<<gpuCount<<" gpuMissed="<<gpuTimer.missed<<" gpuFailed="<<gpuTimer.failed<<" gpuDisjoint="<<gpuTimer.disjointCount<<" gpuPending="<<gpuTimer.pending_count()<<" completionPending="<<completions.size()<<std::endl;
            if(delivery)std::cout<<"DELIVERY STATUS queueFullPolls="<<deliveryFull<<" published="<<deliveryPublished<<" workerPairs="<<deliveryStats.pairs<<" staleMidpoints="<<deliveryStats.stale<<" pairAgeMs="<<avg(deliveryStats.ageMs,deliveryStats.pairs)<<" publishMs="<<avg(deliveryPublishMs,deliveryPublished)<<" outputFenceMs="<<avg(deliveryStats.gpuWaitMs,deliveryStats.gpuWaits)<<" presentInFlightMs="<<delivery->inflight_ms()<<" busySlots="<<delivery->busy_slots()<<" outputPending="<<delivery->pending_output()<<" outputBufferStalls="<<deliveryStats.bufferStalls<<" outputBufferStallMs="<<avg(deliveryStats.bufferStallMs,deliveryStats.bufferStalls)<<" midpointCapacitySkips="<<deliveryStats.capacitySkips<<" midpointCapacityWaits="<<deliveryStats.midRetries<<" mode="<<(opt.multiplier==0?work.multiplier:static_cast<unsigned>(opt.multiplier))<<" output="<<ow<<"x"<<oh<<" enhanced="<<(opt.enhance==1||(opt.enhance==2&&work.enhanced))<<std::endl;
            std::cout<<"MEMORY FG localMiB="<<memory.local<<" nonlocalMiB="<<memory.nonlocal<<" budgetMiB="<<memory.localBudget<<" capacityMiB="<<memory.capacity<<" resident/shared/evicted="<<memory.resident<<"/"<<memory.shared<<"/"<<memory.evicted<<" nativePoolMiB="<<(delivery?delivery->allocated_mib():-1)<<std::endl;
            std::cout<<"FERMI STAGES distinctFps="<<changed/seconds<<" repeatsSuppressed="<<suppressed<<" generatedDeliveryPct="<<efficiency<<" sourceCadenceMs="<<producer.cadence_ms()<<" timestampSamples="<<timestampSamples<<" cpuSuperseded="<<cpuSuperseded<<" generated1="<<deliveryStats.firstGenerated<<" generated2="<<deliveryStats.secondGenerated<<" readerMutexMisses="<<deliveryStats.mutexMisses<<" readerMutexCallMs="<<deliveryStats.mutexMs<<" writerMutexMisses="<<deliveryStats.producerMutexMisses<<" writerMutexCallMs="<<deliveryStats.producerMutexMs<<" productionReadyMs="<<avg(deliveryStats.productionMs,deliveryStats.productionSamples)<<" productionSamples="<<deliveryStats.productionSamples<<" fenceWatchdogFlushes="<<deliveryStats.watchdogFlushes<<std::endl;
            changed=suppressed=ageSkips=queueSkips=0;avoided=0;cpuSuperseded=0;deliveryFull=deliveryPublished=0;deliveryPublishMs=0;
            gpuTimer.missed=gpuTimer.failed=gpuTimer.disjointCount=0;
            sourceSubmitMs=backCopyMs=midpointCpuMs=realCpuMs=0;realDispatches=0;
            if(trace.is_open()){trace.flush();if(presentId>=1000000){trace.close();std::cout<<"PRESENT TRACE capped at one million attempts; restart for further correlation."<<std::endl;}}
            std::cout<<"PRESENT STATUS realAccepted="<<realAccepted<<" midpointAccepted="<<generated<<" schedulerSkips="<<schedulerSkips<<" skipRepeat="<<skipRepeat<<" skipCapacity="<<skipCapacity<<" realRejected="<<realRejected<<" realRetries="<<realRetries<<" deadlineAttempts="<<realDeadlineAttempts<<" abandonedReal="<<realAbandoned<<" midpointGpuCompletions="<<completionCount<<" completionUntracked="<<completionUntracked<<" displayed=unavailable_without_ETW"<<std::endl;
            realAccepted=schedulerSkips=skipRepeat=skipCapacity=realAbandoned=realRejected=realRetries=realDeadlineAttempts=completionCount=completionUntracked=pairCount=0;
            if(full||stale||producer.get_pending_limit()<3)std::cout<<"CAPTURE STATUS stagingFullDrops="<<full<<" supersededReadbacks="<<stale<<" pendingLimit="<<producer.get_pending_limit()<<std::endl;
            if(captured&&generated==0)std::cout<<"FG STATUS zero accepted midpoint presents: captured="<<captured<<" attempted="<<fgAttempts<<" presentRejected="<<fgPresentDrops<<" warmup="<<warmupFrames<<" paused="<<pausedFrames<<" sceneCuts="<<cuts<<" late="<<lateFrames<<std::endl;
            else if(lateFrames&&fgAttempts)std::cout<<"FG STATUS late source frames="<<lateFrames<<" midpoint attempts="<<fgAttempts<<" accepted="<<generated<<" rejected="<<fgPresentDrops<<std::endl;
            fgAttempts=fgPresentDrops=lateFrames=warmupFrames=pausedFrames=0;
            captured=presents=dropped=generated=duplicates=cuts=gpuCount=0;transfer=pair=bytes=gpuMs=readbackMs=copyMs=uploadMs=presentMs=queueMs=0;presentDrops=attempts=0;lastLog=end;
        }
    }
    bool targetGone=!IsWindow(src)&&!stop.stopped();
    producer.request_stop();std::cout<<"SHUTDOWN source stop requested"<<std::endl;
    if(delivery){delivery->shutdown();delivery->check_failure();}
    std::cout<<"SHUTDOWN delivery stopped; draining capture worker"<<std::endl;
    while(!producer.done()){pump();std::this_thread::sleep_for(1ms);}
    std::cout<<"SHUTDOWN capture worker stopped"<<std::endl;
    if(IsWindow(dest))DestroyWindow(dest);return targetGone?42:0;
}
// A 48-pixel pan is outside the shader search. CPU vectors must reconstruct every phase.
static int motion_test(Gpu const& s,Gpu const& f){
    constexpr int W=640,H=360,travel=48;
    auto value=[](int x,int y){ // smooth texture so all pyramid levels carry signal
        auto cell=[](int cx,int cy){return int(pattern(cx,cy));};
        int gx=x>=0?x/16:-((15-x)/16),gy=y/16,fx=x-gx*16,fy=y-gy*16;
        return uint8_t((cell(gx,gy)*(16-fx)*(16-fy)+cell(gx+1,gy)*fx*(16-fy)+cell(gx,gy+1)*(16-fx)*fy+cell(gx+1,gy+1)*fx*fy)/256);
    };
    auto image=[&](int shift){std::vector<uint8_t> out(size_t(W)*H*4);
        for(int y=0;y<H;++y)for(int x=0;x<W;++x){auto k=(size_t(y)*W+x)*4;out[k]=out[k+1]=out[k+2]=value(x-shift,y);out[k+3]=255;}return out;};
    auto a=image(0),b=image(travel);CpuMotion cpu;
    require(!cpu.frame(a.data(),W,H),"CPU motion reported vectors without a pair.");
    auto start=Clock::now();require(cpu.frame(b.data(),W,H),"CPU motion produced no vectors.");double took=ms(Clock::now()-start);
    Pipeline p(s,f,W,H);p.block=16;p.upload_cpu(a.data(),0);p.upload_cpu(b.data(),1);p.set_motion(cpu);
    auto read=texture(f,W,H,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
    const int shifts[5]{24,16,32,12,36};
    for(UINT phase=0;phase<5;++phase){
        p.generate(0,1,true,0,phase,true);f.ctx->CopyResource(read.get(),p.result.get());
        D3D11_MAPPED_SUBRESOURCE m{};check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
        size_t good=0,total=0;
        for(int y=32;y<H-32;++y)for(int x=80;x<W-80;++x){
            int got=static_cast<const uint8_t*>(m.pData)[size_t(y)*m.RowPitch+x*4];
            if(std::abs(got-int(value(x-shifts[phase],y)))<=3)++good;++total;
        }
        f.ctx->Unmap(read.get(),0);
        std::cout<<"CPU MOTION phase="<<phase<<" correct="<<100.0*good/total<<"%"<<std::endl;
        require(double(good)/total>=0.95,"CPU motion reconstruction failed.");
    }
    {   // A foreground box moves against the background; edge selection must help and never hurt the pan.
        auto scene=[&](int half){std::vector<uint8_t> out(size_t(W)*H*4);
            for(int y=0;y<H;++y)for(int x=0;x<W;++x){auto k=(size_t(y)*W+x)*4;int cx=300+half*10;
                bool box=std::abs(x-cx)<61&&std::abs(y-180)<53;
                uint8_t v=box?uint8_t(value(x-half*10+900,y+400)/2+120):uint8_t(value(x+half*6,y)/2);
                out[k]=out[k+1]=out[k+2]=v;out[k+3]=255;}return out;};
        auto s0=scene(0),s1=scene(1),s2=scene(2);cpu.reset();cpu.frame(s0.data(),W,H);require(cpu.frame(s2.data(),W,H),"Edge scene has no vectors.");
        p.upload_cpu(s0.data(),0);p.upload_cpu(s2.data(),1);p.set_motion(cpu);double error[2]{};
        for(int mode=0;mode<2;++mode){
            p.edges=mode==1;p.generate(0,1,true,0,0,true);f.ctx->CopyResource(read.get(),p.result.get());
            D3D11_MAPPED_SUBRESOURCE m{};check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
            for(int y=32;y<H-32;++y)for(int x=32;x<W-32;++x){double d=double(static_cast<const uint8_t*>(m.pData)[size_t(y)*m.RowPitch+x*4])-s1[(size_t(y)*W+x)*4];error[mode]+=d*d;}
            f.ctx->Unmap(read.get(),0);error[mode]/=double(W-64)*(H-64);
        }
        p.edges=false;std::cout<<"EDGE MOTION mean squared error block="<<error[0]<<" edge-aware="<<error[1]<<std::endl;
        require(error[1]<error[0]*0.95,"Edge-aware motion did not reduce error.");
    }
    {   // A hard camera turn behind a weapon that holds still. A pair with nothing in common must repeat a real frame.
        constexpr int FW=1280,FH=720,turn=300;
        auto fixed=[](int x,int y){return x>=800&&y>=432;};
        auto scene=[&](int shift,int seed){std::vector<uint8_t> out(size_t(FW)*FH*4);
            for(int y=0;y<FH;++y)for(int x=0;x<FW;++x){auto k=(size_t(y)*FW+x)*4;
                out[k]=out[k+1]=out[k+2]=fixed(x,y)?uint8_t(value(x+5000,y+900)/2+100):value(x-shift+seed,y);out[k+3]=255;}return out;};
        auto s0=scene(0,0),middle=scene(turn/2,0),s1=scene(turn,0),other=scene(0,70000);
        for(auto k=size_t(0);k<other.size();k+=4)other[k]=other[k+1]=other[k+2]=uint8_t(255-other[k]);
        CpuMotion fast;fast.frame(s0.data(),FW,FH);require(fast.frame(s1.data(),FW,FH),"Fast turn has no vectors.");
        Pipeline q(s,f,FW,FH);q.block=16;q.edges=true;auto back=texture(f,FW,FH,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
        q.upload_cpu(s0.data(),0);q.upload_cpu(s1.data(),1);q.set_motion(fast);q.generate(0,1,true,0,0,true);f.ctx->CopyResource(back.get(),q.result.get());
        size_t good[2]{},total[2]{};D3D11_MAPPED_SUBRESOURCE m{};check_hresult(f.ctx->Map(back.get(),0,D3D11_MAP_READ,0,&m));
        for(int y=32;y<FH-32;++y)for(int x=192;x<FW-32;++x){
            bool still=fixed(x,y);if(!still&&(x>FW-192||fixed(x+182,y+32)))continue;if(still&&!fixed(x-32,y-32))continue;
            int got=static_cast<const uint8_t*>(m.pData)[size_t(y)*m.RowPitch+x*4];++total[still];good[still]+=std::abs(got-int(middle[(size_t(y)*FW+x)*4]))<=4;
        }
        f.ctx->Unmap(back.get(),0);
        std::cout<<"FAST TURN "<<turn<<" px: scene="<<100.0*good[0]/total[0]<<"% weapon="<<100.0*good[1]/total[1]<<"% unexplained="<<fast.unexplained<<std::endl;
        require(double(good[0])/total[0]>=0.95&&double(good[1])/total[1]>=0.95,"Fast camera turn reconstruction failed.");
        require(fast.frame(other.data(),FW,FH)&&fast.texels[2]>=0.12f,"An unmatched pair was not repeated.");
    }
    std::cout<<"CPU MOTION TEST: 48-pixel pan reconstructed for all phases; search_ms="<<took<<std::endl;return 0;
}
static int post_test(Gpu const& g){
    constexpr UINT w=64,h=32,ow=128,oh=64;
    auto input=texture(g,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);
    auto read=texture(g,ow,oh,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
    std::vector<uint8_t> bytes(size_t(w)*h*4);
    for(size_t i=0;i<bytes.size();i+=4){bytes[i]=31;bytes[i+1]=123;bytes[i+2]=217;bytes[i+3]=255;}
    g.ctx->UpdateSubresource(input.get(),0,nullptr,bytes.data(),w*4,0);
    PostProcessor post(g);
    auto target=texture(g,ow,oh,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_UNORDERED_ACCESS);auto targetWrite=uav(g,target.get());
    for(bool sharpen:{false,true}){
        g.ctx->CopyResource(read.get(),post.apply(input.get(),ow,oh,sharpen,sharpen?target.get():nullptr,sharpen?targetWrite.get():nullptr));
        D3D11_MAPPED_SUBRESOURCE map{};check_hresult(g.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&map));bool ok=true;
        for(UINT y=0;y<oh;++y)for(UINT x=0;x<ow;++x){auto v=static_cast<const uint8_t*>(map.pData)+size_t(y)*map.RowPitch+x*4;
            if(v[0]!=31||v[1]!=123||v[2]!=217||v[3]!=255)ok=false;}
        g.ctx->Unmap(read.get(),0);require(ok,"Postprocess constant color mismatch.");
    }
    std::cout<<"FG POST TEST: upscale and bounded sharpening preserve constant RGBA.\n";return 0;
}
static int scale_test(Gpu const& g){
    constexpr UINT w=1280,h=720;
    std::vector<uint8_t> pixels(size_t(w)*h*4);
    for(size_t i=0;i<pixels.size();i+=4){pixels[i]=17;pixels[i+1]=101;pixels[i+2]=231;pixels[i+3]=255;}
    for(UINT bind:{0u,static_cast<UINT>(D3D11_BIND_SHADER_RESOURCE)}){
    auto src=texture(g,w,h,DXGI_FORMAT_B8G8R8A8_UNORM,bind);
    g.ctx->UpdateSubresource(src.get(),0,nullptr,pixels.data(),w*4,0);
    ReadbackRing ring(g,w,h,540);require(ring.enqueue(src.get(),Clock::now()),"Scale enqueue failed.");
    auto until=Clock::now()+10s;std::optional<Captured> p;
    while(!(p=ring.poll())&&Clock::now()<until)std::this_thread::sleep_for(1ms);
    require(p&&p->w==960&&p->h==540,"Scaled frame dimensions incorrect.");
    for(size_t i=0;i<p->pixels.size();i+=4)require(p->pixels[i]==17&&p->pixels[i+1]==101&&p->pixels[i+2]==231&&p->pixels[i+3]==255,"Scaled BGRA color incorrect.");
    }
    std::cout<<"GPU downscale 1280x720 -> 960x540 BGRA passed (direct SRV and copy fallback)\n";return 0;
}
static double benchmark_score(Gpu const& s,Gpu const& f,Options const& o){
    auto setupStart=Clock::now();
    UINT w=static_cast<UINT>(o.benchWidth),h=static_cast<UINT>(o.benchHeight);
    Pipeline p(s,f,w,h);p.cacheKernel=o.fermiCache;p.quality=static_cast<UINT>(o.quality);p.block=o.quality==0?32u:16u;
    auto src=texture(s,w,h,DXGI_FORMAT_B8G8R8A8_UNORM,0);
    auto shifted=texture(s,w,h,DXGI_FORMAT_B8G8R8A8_UNORM,0);
    auto read=texture(f,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
    std::vector<uint8_t> pixels(size_t(w)*h*4,0);
    for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){size_t k=(size_t(y)*w+x)*4;pixels[k]=pixels[k+1]=pixels[k+2]=pattern(int(x),int(y));pixels[k+3]=255;}
    s.ctx->UpdateSubresource(src.get(),0,nullptr,pixels.data(),w*4,0);p.upload(src.get(),0);
    // A moving pattern exercises the motion search rather than measuring only the stationary fast path.
    for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){size_t k=(size_t(y)*w+x)*4;pixels[k]=pixels[k+1]=pixels[k+2]=pattern(int(x)-8,int(y));}
    s.ctx->UpdateSubresource(shifted.get(),0,nullptr,pixels.data(),w*4,0);
    p.warm_estimator();
    std::cout<<"BENCH_SETUP_MS "<<ms(Clock::now()-setupStart)<<std::endl;
    constexpr int n=12;double upload=0,compute=0;
    for(int i=0;i<n;++i){
        upload+=p.upload(shifted.get(),1);
        auto begin=Clock::now();p.generate(0,1,true,0,phase_code(o.multiplier,0));
        f.ctx->CopyResource(read.get(),p.result.get());D3D11_MAPPED_SUBRESOURCE m{};
        check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));f.ctx->Unmap(read.get(),0);
        for(int plane=1;plane+1<o.multiplier;++plane){p.generate(0,1,true,0,phase_code(o.multiplier,plane),true);f.ctx->CopyResource(read.get(),p.result.get());
            check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));f.ctx->Unmap(read.get(),0);}
        compute+=ms(Clock::now()-begin);
    }
    std::cout<<"BENCH "<<w<<","<<h<<","<<upload/n<<","<<compute/n<<","<<(double(w)*h*4)/std::max(0.001,upload/n)/1000.0<<std::endl;
    if(o.multiplier>=3)std::cout<<"MULTIFRAME BENCH "<<o.multiplier<<"x: "<<o.multiplier-1<<" intermediate readbacks per motion estimate; wall_ms="<<compute/n<<std::endl;
    return (upload+compute)/n;
}
// Probe opening a legacy shared resource only. Cross-adapter use needs verified
// synchronization and actual content transfer; never select a live route from this probe.
static void fabric_shared_probe(Gpu const& s,Gpu const& f){
    D3D11_TEXTURE2D_DESC d{};d.Width=64;d.Height=64;d.MipLevels=1;d.ArraySize=1;
    d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;
    d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;d.MiscFlags=D3D11_RESOURCE_MISC_SHARED;
    com_ptr<ID3D11Texture2D> src,dst;HANDLE handle=nullptr;
    HRESULT hr=s.dev->CreateTexture2D(&d,nullptr,src.put());
    if(SUCCEEDED(hr)){
        auto resource=src.try_as<IDXGIResource>();
        hr=resource?resource->GetSharedHandle(&handle):E_NOINTERFACE;
        if(SUCCEEDED(hr))hr=f.dev->OpenSharedResource(handle,__uuidof(ID3D11Texture2D),dst.put_void());
    }
    std::cout<<"FABRIC shared-open probe "<<(SUCCEEDED(hr)&&dst?"opened (not validated for transfer)":"unavailable")<<" HRESULT=0x"<<std::hex<<static_cast<unsigned>(hr)<<std::dec<<"; CPU route retained\n";
}
static int fabric_benchmark(Gpu const& s,Gpu const& f,Options const& o){
    UINT w=static_cast<UINT>(o.benchWidth),h=static_cast<UINT>(o.benchHeight);
    fabric_shared_probe(s,f);
    auto src=texture(s,w,h,DXGI_FORMAT_B8G8R8A8_UNORM,0);
    auto read=texture(f,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
    std::vector<uint8_t> pixels(size_t(w)*h*4);
    constexpr int warmups=2,n=12;
    for(bool prefer:{false,true}){
        Pipeline p(s,f,w,h,false,prefer);
        ReadbackRing ring(s,w,h);
        double readback=0,cpu=0,upload=0,endToEnd=0;
        for(int i=0;i<warmups+n;++i){
            // Distinct contents on every iteration and alternating input slots.
            for(size_t k=0;k<pixels.size();k+=4){
                pixels[k]=static_cast<uint8_t>(17+i);pixels[k+1]=101;pixels[k+2]=231;pixels[k+3]=255;
            }
            s.ctx->UpdateSubresource(src.get(),0,nullptr,pixels.data(),w*4,0);
            auto start=Clock::now();require(ring.enqueue(src.get(),start),"Fabric enqueue failed.");
            auto deadline=start+10s;std::optional<Captured> packet;
            while(!(packet=ring.poll())&&Clock::now()<deadline)std::this_thread::sleep_for(1ms);
            require(packet&&packet->pixels==pixels,"Fabric source payload mismatch.");
            auto before=Clock::now();int slot=i%2;p.upload_cpu(packet->pixels.data(),slot);
            double uploadCall=ms(Clock::now()-before);
            p.generate(slot,slot,false);f.ctx->CopyResource(read.get(),p.result.get());
            D3D11_MAPPED_SUBRESOURCE map{};check_hresult(f.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&map));
            double total=ms(Clock::now()-start);
            bool equal=true;
            for(UINT y=0;y<h;++y)for(UINT x=0;x<w;++x){
                auto v=static_cast<const uint8_t*>(map.pData)+size_t(y)*map.RowPitch+x*4;
                if(v[0]!=231||v[1]!=101||v[2]!=17+i||v[3]!=255)equal=false;
            }
            f.ctx->Unmap(read.get(),0);require(equal,"Fabric destination color mismatch.");
            if(i>=warmups){readback+=packet->readbackMs;cpu+=packet->copyMs;upload+=uploadCall;endToEnd+=total;}
            ring.recycle(std::move(packet->pixels));
        }
        std::cout<<std::fixed<<std::setprecision(3)<<"FABRIC BENCH requested="<<(prefer?"write-discard":"update-subresource")
            <<" actual="<<(p.dynamicUpload?"write-discard-to-default":"update-subresource-default")<<" readback_ms="<<readback/n<<" cpu_copy_ms="<<cpu/n
            <<" upload_call_ms="<<upload/n<<" verified_roundtrip_ms="<<endToEnd/n<<" payload_MBps="<<(double(w)*h*4)/std::max(0.001,endToEnd/n)/1000.0<<std::endl;
    }
    // Exercise source-side copy avoidance and enforce bounded pending admissions.
    ReadbackRing ring(s,w,h);ring.set_pending_limit(1);
    require(ring.enqueue(src.get(),Clock::now()),"Fabric limit initial enqueue failed.");
    require(!ring.enqueue(src.get(),Clock::now()),"Fabric pending limit failed.");
    auto deadline=Clock::now()+10s;std::optional<Captured> first;
    while(!(first=ring.poll())&&Clock::now()<deadline)std::this_thread::sleep_for(1ms);
    require(first&&first->pixels==pixels,"Fabric limit payload mismatch.");
    require(ring.enqueue(src.get(),Clock::now()),"Fabric limit recovery failed.");
    deadline=Clock::now()+10s;std::optional<Captured> repeat;
    while(!(repeat=ring.poll(false,nullptr,&first->fingerprint))&&Clock::now()<deadline)std::this_thread::sleep_for(1ms);
    require(repeat&&repeat->pixels.empty()&&repeat->fingerprint==first->fingerprint,"Fabric duplicate copy avoidance failed.");
    std::cout<<"FABRIC validation passed: both upload routes (or reported fallback), bounded admission, duplicate copy avoidance.\n";return 0;
}
static int benchmark(Gpu const& s,Gpu const& f,Options const& o){benchmark_score(s,f,o);return 0;}
static int compare_roles(Gpu const& s,Gpu const& f,Options const& o){
    double scores[2][3]{};
    for(int dir=0;dir<2;++dir)for(int q=0;q<3;++q){
        Options trial=o;trial.quality=q;
        std::cout<<(dir?"Reversed":"Selected")<<" GPU roles; preset "<<q<<std::endl;
        scores[dir][q]=dir?benchmark_score(f,s,trial):benchmark_score(s,f,trial);
    }
    int bestDir=scores[0][0]<=scores[1][0]?0:1,bestQuality=0;
    for(int q=0;q<3;++q)if(scores[bestDir][q]<25.0)bestQuality=q;
    std::cout<<"RECOMMEND "<<(bestDir?"reversed":"selected")<<" roles, preset "<<bestQuality<<" (synthetic 30 FPS budget heuristic; validate actual game compatibility and latency)"<<std::endl;
    return 0;
}
int wmain(int argc,wchar_t** argv) {
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        auto opt=parse_with_file(argc,argv);
        if(opt.showOptions){
            std::cout<<"OPTIONS multiplier="<<opt.multiplier<<" pacing="<<opt.pacing<<" transferHeight="<<opt.transferHeight<<" baseFps="<<opt.base
                <<" fermiNative="<<opt.fermiNative<<" vsync="<<opt.vsync<<" gpuPriority="<<opt.gpuPriority<<" cpuMotion="<<opt.cpuMotion<<std::endl;return 0;
        }
        auto all=adapters();
        if(opt.list||(!opt.test&&!opt.benchmark&&!opt.scaleTest&&!opt.fabricBenchmark&&!opt.deliveryTest&&!opt.outputBufferTest&&!opt.postTest&&!opt.nativeTest&&!opt.motionTest&&opt.title.empty()&&!opt.automatic&&!opt.hwnd)){list(all);return 0;}
        if(opt.warp) {
            require(!opt.deliveryTest,"Shared delivery test requires physical hardware; WARP is not a shared-resource compatibility gate.");
            std::cout<<"WARP synthetic test: no physical hardware validation.\n";
            auto s=make_gpu(nullptr,true),f=make_gpu(nullptr,true);if(opt.motionTest)return motion_test(s,f);if(opt.nativeTest)return native_test(f);if(opt.postTest)return post_test(f);if(opt.outputBufferTest)return output_buffer_test(f);if(opt.fabricBenchmark)return fabric_benchmark(s,f,opt);if(opt.scaleTest)return scale_test(s);if(opt.compare)return compare_roles(s,f,opt);return opt.benchmark?benchmark(s,f,opt):self_test(s,f,static_cast<UINT>(opt.quality));
        }
        if(opt.source<0)opt.source=unique_vendor(all,0x1002);
        if(opt.fg<0)opt.fg=unique_vendor(all,0x10de);
        require(static_cast<size_t>(opt.source)<all.size()&&static_cast<size_t>(opt.fg)<all.size(),"Adapter index out of range.");
        require(opt.sameAdapterTest||opt.captureOnly||opt.source!=opt.fg,"Select two distinct hardware adapters.");
        auto const& a=all[opt.source];auto const& b=all[opt.fg];
        require(!(a.desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)&&!(b.desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE),"Software adapter not allowed.");
        std::wcout<<L"Source: "<<a.desc.Description<<L"\nFG: "<<b.desc.Description<<L"\n";
        auto s=make_gpu(a.ptr.get(),false),f=make_gpu(b.ptr.get(),false);
        if(opt.motionTest)return motion_test(s,f);
        if(opt.nativeTest)return native_test(f);if(opt.postTest)return post_test(f);if(opt.outputBufferTest)return output_buffer_test(f);
        if(opt.deliveryTest)return delivery_test(f,make_gpu(b.ptr.get(),false));
        if(opt.fabricBenchmark)return fabric_benchmark(s,f,opt);
        if(opt.scaleTest)return scale_test(s);
        if(opt.compare)return compare_roles(s,f,opt);
        return opt.test?self_test(s,f,static_cast<UINT>(opt.quality)):opt.benchmark?benchmark(s,f,opt):live(opt,b,a,s,f);
    }catch(winrt::hresult_error const& e){
        std::wcerr<<L"Mirage HRESULT 0x"<<std::hex<<static_cast<unsigned>(e.code())<<L": "<<e.message().c_str()<<L"\n";
    }catch(std::exception const& e){std::cerr<<"Mirage: "<<e.what()<<"\n";}
    return 1;
}
