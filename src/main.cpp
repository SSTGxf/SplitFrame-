#include <windows.h>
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
#include "shaders.h"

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
static void list(std::vector<Adapter> const& all) {
    for(size_t i=0;i<all.size();++i) {
        auto const& a=all[i]; auto const& d=a.desc;
        std::wcout<<i<<L": "<<d.Description<<L" vendor=0x"<<std::hex<<d.VendorId
          <<L" device=0x"<<d.DeviceId<<std::dec<<L" dedicated MiB="<<d.DedicatedVideoMemory/(1024*1024)
          <<((d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)?L" [software]":L"")<<L"\n";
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
    com_ptr<ID3DBlob> code,errors;
    HRESULT hr=D3DCompile(kShaders,sizeof(kShaders)-1,"mirage.hlsl",nullptr,nullptr,entry,"cs_5_0",
      D3DCOMPILE_ENABLE_STRICTNESS|D3DCOMPILE_OPTIMIZATION_LEVEL3,0,code.put(),errors.put());
    if(FAILED(hr)&&errors)std::cerr<<static_cast<const char*>(errors->GetBufferPointer())<<"\n";
    check_hresult(hr); com_ptr<ID3D11ComputeShader> cs;
    check_hresult(g.dev->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,cs.put()));
    return cs;
}

struct Pipeline {
    Gpu const& source; Gpu const& fg; UINT w,h,bw,bh;
    com_ptr<ID3D11Texture2D> stage,frames[2],motion,result;
    com_ptr<ID3D11ShaderResourceView> input[2],motionView;
    com_ptr<ID3D11UnorderedAccessView> motionWrite,resultWrite;
    com_ptr<ID3D11ComputeShader> estimate,interpolate;
    com_ptr<ID3D11Buffer> constants;
    Pipeline(Gpu const& s,Gpu const& f,UINT width,UINT height):source(s),fg(f),w(width),h(height),
      bw((w+15)/16),bh((h+15)/16) {
        require(w>0&&h>0&&w<=4096&&h<=4096,"Unsupported capture dimensions.");
        stage=texture(s,w,h,DXGI_FORMAT_B8G8R8A8_UNORM,0,true);
        for(int i=0;i<2;++i) {
            frames[i]=texture(f,w,h,DXGI_FORMAT_B8G8R8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);
            input[i]=srv(f,frames[i].get());
        }
        motion=texture(f,bw,bh,DXGI_FORMAT_R32G32B32A32_FLOAT,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS);
        motionView=srv(f,motion.get()); motionWrite=uav(f,motion.get());
        result=texture(f,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_UNORDERED_ACCESS);
        resultWrite=uav(f,result.get());
        estimate=shader(f,"Estimate"); interpolate=shader(f,"Interpolate");
        D3D11_BUFFER_DESC d{}; d.ByteWidth=16; d.Usage=D3D11_USAGE_DEFAULT; d.BindFlags=D3D11_BIND_CONSTANT_BUFFER;
        check_hresult(f.dev->CreateBuffer(&d,nullptr,constants.put()));
    }
    double upload(ID3D11Texture2D* src,int slot) {
        D3D11_TEXTURE2D_DESC d{}; src->GetDesc(&d);
        require(d.Width>=w&&d.Height>=h&&d.Format==DXGI_FORMAT_B8G8R8A8_UNORM&&d.SampleDesc.Count==1,
                "Capture texture changed format or size; restart.");
        auto t=Clock::now(); D3D11_BOX box{0,0,0,w,h,1};
        source.ctx->CopySubresourceRegion(stage.get(),0,0,0,0,src,0,&box);
        D3D11_MAPPED_SUBRESOURCE m{};
        check_hresult(source.ctx->Map(stage.get(),0,D3D11_MAP_READ,0,&m));
        fg.ctx->UpdateSubresource(frames[slot].get(),0,nullptr,m.pData,m.RowPitch,0);
        source.ctx->Unmap(stage.get(),0);
        check_hresult(source.dev->GetDeviceRemovedReason());
        check_hresult(fg.dev->GetDeviceRemovedReason());
        return ms(Clock::now()-t);
    }
    void clear() {
        ID3D11ShaderResourceView* nulls[3]{};
        ID3D11UnorderedAccessView* u[2]{};
        fg.ctx->CSSetShaderResources(0,3,nulls);
        fg.ctx->CSSetUnorderedAccessViews(0,2,u,nullptr);
        fg.ctx->CSSetShader(nullptr,nullptr,0);
    }
    void generate(int prev,int next,bool midpoint) {
        UINT config[4]{w,h,midpoint?1u:0u,0};
        fg.ctx->UpdateSubresource(constants.get(),0,nullptr,config,0,0);
        ID3D11Buffer* c=constants.get(); fg.ctx->CSSetConstantBuffers(0,1,&c);
        ID3D11ShaderResourceView* in[3]{input[prev].get(),input[next].get(),nullptr};
        if(midpoint) {
            ID3D11UnorderedAccessView* o=motionWrite.get();
            fg.ctx->CSSetShaderResources(0,2,in); fg.ctx->CSSetUnorderedAccessViews(0,1,&o,nullptr);
            fg.ctx->CSSetShader(estimate.get(),nullptr,0);
            fg.ctx->Dispatch((bw+7)/8,(bh+7)/8,1); clear();
            in[2]=motionView.get();
        }
        ID3D11UnorderedAccessView* o=resultWrite.get();
        fg.ctx->CSSetShaderResources(0,3,in); fg.ctx->CSSetUnorderedAccessViews(1,1,&o,nullptr);
        fg.ctx->CSSetShader(interpolate.get(),nullptr,0);
        fg.ctx->Dispatch((w+15)/16,(h+7)/8,1); clear();
        check_hresult(fg.dev->GetDeviceRemovedReason());
    }
};

static uint8_t pattern(int x,int y) {
    uint32_t v=static_cast<uint32_t>(x)*374761393u+static_cast<uint32_t>(y)*668265263u;
    v=(v^(v>>13))*1274126177u; return static_cast<uint8_t>((v^(v>>16))&255u);
}
static int self_test(Gpu const& s,Gpu const& f) {
    constexpr UINT W=128,H=96;
    Pipeline p(s,f,W,H);
    auto t=texture(s,W,H,DXGI_FORMAT_B8G8R8A8_UNORM,0);
    std::vector<uint8_t> pixels(W*H*4);
    for(int i=0;i<2;++i) {
        for(UINT y=0;y<H;++y)for(UINT x=0;x<W;++x) {
            auto v=pattern(static_cast<int>(x)-i*8,static_cast<int>(y));
            size_t k=(static_cast<size_t>(y)*W+x)*4;
            pixels[k]=pixels[k+1]=pixels[k+2]=v; pixels[k+3]=255;
        }
        s.ctx->UpdateSubresource(t.get(),0,nullptr,pixels.data(),W*4,0); p.upload(t.get(),i);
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
    f.ctx->Unmap(read.get(),0);
    double fraction=double(pass)/double(total);
    std::cout<<"Synthetic 8-pixel motion, midpoint interior accuracy: "<<pass<<"/"<<total
      <<" ("<<fraction*100<<"%)\n";
    require(fraction>=0.95,"Synthetic motion correctness check failed."); return 0;
}

struct Options {
    bool list=false,test=false,warp=false,automatic=false,fullscreen=false,sameMonitor=false;
    int source=-1,fg=-1,base=30,duration=0;
    std::wstring title;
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
        else if(a==L"--auto")o.automatic=true; else if(a==L"--fullscreen")o.fullscreen=true;
        else if(a==L"--allow-same-monitor")o.sameMonitor=true;
        else if(a==L"--base-fps")o.base=integer(); else if(a==L"--duration")o.duration=integer();
        else throw std::runtime_error("Unknown argument. Use --list, --self-test, --window or --auto.");
    }
    require(o.base>=10&&o.base<=60&&o.duration>=0&&o.source>=-1&&o.fg>=-1,"Invalid option range.");
    require(!o.warp||o.test,"WARP is self-test only.");
    require(o.title.empty()||!o.automatic,"Choose --window or --auto, not both.");
    return o;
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
    return DefWindowProcW(w,m,a,b);
}
static bool pump() {
    MSG m{}; while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)) {
        if(m.message==WM_QUIT)return false;TranslateMessage(&m);DispatchMessageW(&m);
    }
    return (GetAsyncKeyState(VK_F12)&0x8000)==0;
}
static HWND preview(Options const& opt,Adapter const& a,HWND source,UINT w,UINT h) {
    auto out=outputs(a);
    HMONITOR sm=MonitorFromWindow(source,MONITOR_DEFAULTTONEAREST);
    RECT rect{80,80,1040,620};
    bool onFg=false;
    for(auto const& o:out) {
        if(o.Monitor!=sm||opt.sameMonitor) {
            rect=o.DesktopCoordinates;onFg=true;break;
        }
    }
    if(opt.fullscreen)require(onFg,"Fullscreen needs an attached FG output distinct from the source monitor, or explicit --allow-same-monitor.");
    else {
        if(!onFg)std::cout<<"No separate FG monitor; preview may involve compositor transfers and occlude source.\n";
        rect.right=rect.left+static_cast<LONG>(std::min(w,960u));
        rect.bottom=rect.top+static_cast<LONG>(std::max(1u,std::min(w,960u)*h/w));
    }
    WNDCLASSW cls{};cls.lpfnWndProc=preview_proc;cls.hInstance=GetModuleHandleW(nullptr);cls.lpszClassName=L"SplitFrameMirage";
    cls.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    require(RegisterClassW(&cls)!=0,"RegisterClass failed.");
    DWORD style=opt.fullscreen?WS_POPUP:(WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX);
    HWND hwnd=CreateWindowExW(WS_EX_NOACTIVATE,cls.lpszClassName,L"SplitFrame Mirage - F12 to stop",style,
      rect.left,rect.top,rect.right-rect.left,rect.bottom-rect.top,nullptr,nullptr,cls.hInstance,nullptr);
    require(hwnd!=nullptr,"Preview window creation failed.");ShowWindow(hwnd,SW_SHOWNOACTIVATE);return hwnd;
}
static IDirect3DDevice winrt_device(Gpu const& g) {
    auto dxgi=g.dev.as<IDXGIDevice>();com_ptr<::IInspectable> inspect;
    check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.get(),inspect.put()));
    return inspect.as<IDirect3DDevice>();
}
static int live(Options const& opt,Adapter const& a,Gpu const& source,Gpu const& fg) {
    require(GraphicsCaptureSession::IsSupported(),"Windows Graphics Capture unsupported.");
    HWND src=target_window(opt);
    auto factory=winrt::get_activation_factory<GraphicsCaptureItem,IGraphicsCaptureItemInterop>();
    GraphicsCaptureItem item{nullptr};
    check_hresult(factory->CreateForWindow(src,winrt::guid_of<GraphicsCaptureItem>(),winrt::put_abi(item)));
    auto size=item.Size();require(size.Width>0&&size.Height>0,"Empty capture item.");
    UINT w=static_cast<UINT>(size.Width),h=static_cast<UINT>(size.Height);
    Pipeline p(source,fg,w,h);
    HWND dest=preview(opt,a,src,w,h);
    auto dxgi=fg.dev.as<IDXGIDevice>();com_ptr<IDXGIAdapter> adapter;
    check_hresult(dxgi->GetAdapter(adapter.put()));com_ptr<IDXGIFactory> fact;
    check_hresult(adapter->GetParent(__uuidof(IDXGIFactory),fact.put_void()));
    DXGI_SWAP_CHAIN_DESC d{};d.BufferDesc.Width=w;d.BufferDesc.Height=h;d.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
    d.SampleDesc.Count=1;d.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;d.BufferCount=2;
    d.OutputWindow=dest;d.Windowed=TRUE;d.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
    com_ptr<IDXGISwapChain> swap;check_hresult(fact->CreateSwapChain(fg.dev.get(),&d,swap.put()));
    check_hresult(fact->MakeWindowAssociation(dest,DXGI_MWA_NO_ALT_ENTER));
    auto pool=Direct3D11CaptureFramePool::CreateFreeThreaded(winrt_device(source),
      DirectXPixelFormat::B8G8R8A8UIntNormalized,3,size);
    auto session=pool.CreateCaptureSession(item);
    try {session.IsCursorCaptureEnabled(false);}catch(winrt::hresult_error const&) {}
    session.StartCapture();
    auto start=Clock::now(),last=start-10s,lastLog=start;
    auto interval=std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0/opt.base));
    int next=0; bool first=true; unsigned captured=0,presents=0,dropped=0;
    double transfer=0,pair=0;
    auto present=[&](){
        com_ptr<ID3D11Texture2D> back;
        check_hresult(swap->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()));
        fg.ctx->CopyResource(back.get(),p.result.get());
        HRESULT hr=swap->Present(1,0);
        if(hr==DXGI_STATUS_OCCLUDED)throw std::runtime_error("Preview occluded; stop and restart.");
        check_hresult(hr);++presents;
    };
    std::cout<<"Capture "<<w<<"x"<<h<<" target sampling cap "<<opt.base<<" FPS. F12 stops.\n";
    while(pump()&&IsWindow(src)) {
        auto now=Clock::now();
        if(opt.duration&&now-start>=std::chrono::seconds(opt.duration))break;
        if(first&&now-start>10s)throw std::runtime_error("No captured frames after 10 seconds.");
        auto frame=pool.TryGetNextFrame();
        if(!frame){std::this_thread::sleep_for(1ms);continue;}
        // Drain stale captures rather than accumulating a latency queue.
        for(int i=0;i<3;++i) {
            auto newer=pool.TryGetNextFrame();if(!newer)break;
            frame.Close();frame=std::move(newer);++dropped;
        }
        if(!first&&now-last<interval){frame.Close();++dropped;continue;}
        auto content=frame.ContentSize();
        require(content.Width==size.Width&&content.Height==size.Height,"Source resized; restart Mirage.");
        auto surface=frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        com_ptr<ID3D11Texture2D> tex;check_hresult(surface->GetInterface(__uuidof(ID3D11Texture2D),tex.put_void()));
        auto began=Clock::now();transfer+=p.upload(tex.get(),next);frame.Close();tex=nullptr;surface=nullptr;
        auto elapsed=first?interval:now-last;
        last=now;++captured;
        if(!first) {
            p.generate(1-next,next,true);
            auto mid=Clock::now();present();
            auto half=std::min(elapsed,interval*2)/2;
            std::this_thread::sleep_until(mid+half);
        }
        p.generate(next,next,false);present();pair+=ms(Clock::now()-began);
        first=false;next=1-next;
        auto end=Clock::now();
        if(end-lastLog>=2s) {
            double seconds=std::chrono::duration<double>(end-lastLog).count();
            std::cout<<std::fixed<<std::setprecision(2)<<"captured/s="<<captured/seconds
              <<" Present calls/s="<<presents/seconds<<" skipped="<<dropped
              <<" readback+upload CPU ms="<<transfer/std::max(1u,captured)
              <<" pair wall ms="<<pair/std::max(1u,captured)<<"\n";
            captured=presents=dropped=0;transfer=pair=0;lastLog=end;
        }
    }
    session.Close();pool.Close();if(IsWindow(dest))DestroyWindow(dest);
    return 0;
}
int wmain(int argc,wchar_t** argv) {
    try {
        SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        auto opt=parse(argc,argv);auto all=adapters();
        if(opt.list||(!opt.test&&opt.title.empty()&&!opt.automatic)){list(all);return 0;}
        if(opt.warp) {
            std::cout<<"WARP synthetic test: no physical hardware validation.\n";
            return self_test(make_gpu(nullptr,true),make_gpu(nullptr,true));
        }
        if(opt.source<0)opt.source=unique_vendor(all,0x1002);
        if(opt.fg<0)opt.fg=unique_vendor(all,0x10de);
        require(static_cast<size_t>(opt.source)<all.size()&&static_cast<size_t>(opt.fg)<all.size(),"Adapter index out of range.");
        require(opt.source!=opt.fg,"Select two distinct hardware adapters.");
        auto const& a=all[opt.source];auto const& b=all[opt.fg];
        require(!(a.desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)&&!(b.desc.Flags&DXGI_ADAPTER_FLAG_SOFTWARE),"Software adapter not allowed.");
        std::wcout<<L"Source: "<<a.desc.Description<<L"\nFG: "<<b.desc.Description<<L"\n";
        auto s=make_gpu(a.ptr.get(),false),f=make_gpu(b.ptr.get(),false);
        return opt.test?self_test(s,f):live(opt,b,s,f);
    }catch(winrt::hresult_error const& e){
        std::wcerr<<L"Mirage HRESULT 0x"<<std::hex<<static_cast<unsigned>(e.code())<<L": "<<e.message().c_str()<<L"\n";
    }catch(std::exception const& e){std::cerr<<"Mirage: "<<e.what()<<"\n";}
    return 1;
}
