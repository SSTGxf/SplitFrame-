// ZERO Link: one GPU draws, another traces. Scene and rays come from ZERO RT.
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_3.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#undef near
#undef far
#include "rt_scene.h"
#include "link_shaders.h"
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
static double ms(Clock::time_point a){return std::chrono::duration<double,std::milli>(Clock::now()-a).count();}
static void ok(HRESULT h,const char* what){if(FAILED(h)){std::ostringstream s;s<<what<<" failed (0x"<<std::hex<<unsigned(h)<<")";throw std::runtime_error(s.str());}}
struct Params{rt::V eye;unsigned width;rt::V forward;unsigned height;rt::V right;float scale;rt::V up;unsigned mode;rt::V sun;unsigned end;unsigned traceW,traceH,spare[2];};
static_assert(sizeof(Params)==96);
struct GpuNode{rt::V lo;unsigned skip;rt::V hi;unsigned leaf;};
struct GpuFace{rt::V a;unsigned material;rt::V e;float p1;rt::V f;float p2;rt::V n;float p3;};
struct Scene{
    std::vector<GpuNode> nodes;std::vector<GpuFace> faces;
    explicit Scene(rt::World const& world){
        for(auto& t:world.tris)faces.push_back({t.a,unsigned(t.material),t.e,0,t.f,0,t.n,0});
        nodes.resize(world.nodes.size());unsigned end=unsigned(faces.size());
        for(int i=int(nodes.size())-1;i>=0;--i){ // stackless skip links, as in ZERO's rt_gpu.h
            auto& n=world.nodes[i];unsigned skip=unsigned(i+1),leaf=0;
            if(n.packet>=0){unsigned length=end-unsigned(n.first);if(!length||length>8)throw std::runtime_error("Invalid leaf");end=unsigned(n.first);leaf=(end<<4)|length;}
            else{if(n.left!=i+1||nodes[n.left].skip!=unsigned(n.right))throw std::runtime_error("Non-preorder BVH");skip=nodes[n.right].skip;}
            nodes[i]={n.box.lo,skip,n.box.hi,leaf};
        }
    }
};
struct GpuTimer{
    struct Slot{ComPtr<ID3D11Query> disjoint,a,b;bool busy=false;} slots[6];unsigned next=0;double last=-1,sum=0;unsigned count=0;
    void init(ID3D11Device* d){for(auto& s:slots){D3D11_QUERY_DESC q{D3D11_QUERY_TIMESTAMP_DISJOINT,0};ok(d->CreateQuery(&q,&s.disjoint),"Timer");q.Query=D3D11_QUERY_TIMESTAMP;ok(d->CreateQuery(&q,&s.a),"Timer");ok(d->CreateQuery(&q,&s.b),"Timer");}}
    Slot* begin(ID3D11DeviceContext* c){auto& s=slots[next%6];if(s.busy)return nullptr;++next;c->Begin(s.disjoint.Get());c->End(s.a.Get());return &s;}
    void end(ID3D11DeviceContext* c,Slot* s){if(!s)return;c->End(s->b.Get());c->End(s->disjoint.Get());s->busy=true;}
    void poll(ID3D11DeviceContext* c){for(auto& s:slots)if(s.busy){
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT d{};UINT64 a=0,b=0;const UINT F=D3D11_ASYNC_GETDATA_DONOTFLUSH;
        if(c->GetData(s.disjoint.Get(),&d,sizeof d,F)!=S_OK||c->GetData(s.a.Get(),&a,8,F)!=S_OK||c->GetData(s.b.Get(),&b,8,F)!=S_OK)continue;
        s.busy=false;if(!d.Disjoint&&d.Frequency){last=1000.0*double(b-a)/double(d.Frequency);sum+=last;++count;}}}
    double mean(){double v=count?sum/count:-1;sum=0;count=0;return v;}
};
struct Gpu{
    ComPtr<ID3D11Device> dev;ComPtr<ID3D11DeviceContext> ctx;std::string name;
    ComPtr<ID3D11Buffer> constants;ComPtr<ID3D11ShaderResourceView> nodes,faces;ComPtr<ID3D11ComputeShader> trace;GpuTimer timer;
    Gpu(IDXGIAdapter* adapter,bool warp,Scene const& scene){
        D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0;
        ok(D3D11CreateDevice(adapter,warp?D3D_DRIVER_TYPE_WARP:D3D_DRIVER_TYPE_UNKNOWN,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,&level,1,D3D11_SDK_VERSION,&dev,nullptr,&ctx),"Direct3D 11 device");
        if(adapter){DXGI_ADAPTER_DESC d{};adapter->GetDesc(&d);for(wchar_t c:std::wstring(d.Description))name+=c<128?char(c):'?';}else name="WARP";
        D3D11_BUFFER_DESC b{};b.ByteWidth=sizeof(Params);b.BindFlags=D3D11_BIND_CONSTANT_BUFFER;ok(dev->CreateBuffer(&b,nullptr,&constants),"Camera buffer");
        nodes=buffer(scene.nodes);faces=buffer(scene.faces);
        auto code=compile(std::string(kCommon)+kTrace,"main","cs_5_0");
        ok(dev->CreateComputeShader(code->GetBufferPointer(),code->GetBufferSize(),nullptr,&trace),"Trace shader");timer.init(dev.Get());
    }
    template<class T> ComPtr<ID3D11ShaderResourceView> buffer(std::vector<T> const& v){
        D3D11_BUFFER_DESC b{};b.ByteWidth=UINT(sizeof(T)*v.size());b.StructureByteStride=sizeof(T);b.Usage=D3D11_USAGE_IMMUTABLE;b.BindFlags=D3D11_BIND_SHADER_RESOURCE;b.MiscFlags=D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
        D3D11_SUBRESOURCE_DATA d{v.data(),0,0};ComPtr<ID3D11Buffer> o;ComPtr<ID3D11ShaderResourceView> view;
        ok(dev->CreateBuffer(&b,&d,&o),"Scene buffer");ok(dev->CreateShaderResourceView(o.Get(),nullptr,&view),"Scene view");return view;
    }
    static ComPtr<ID3DBlob> compile(std::string const& s,const char* entry,const char* target){
        ComPtr<ID3DBlob> code,errors;HRESULT h=D3DCompile(s.data(),s.size(),entry,nullptr,nullptr,entry,target,D3DCOMPILE_OPTIMIZATION_LEVEL3,0,&code,&errors);
        if(FAILED(h))throw std::runtime_error(std::string("Shader ")+entry+": "+(errors?static_cast<const char*>(errors->GetBufferPointer()):"unknown error"));return code;
    }
    ComPtr<ID3D11Texture2D> texture(UINT w,UINT h,DXGI_FORMAT f,UINT bind,bool staging=false){
        D3D11_TEXTURE2D_DESC d{};d.Width=w;d.Height=h;d.MipLevels=d.ArraySize=1;d.Format=f;d.SampleDesc.Count=1;d.BindFlags=bind;
        d.Usage=staging?D3D11_USAGE_STAGING:D3D11_USAGE_DEFAULT;d.CPUAccessFlags=staging?D3D11_CPU_ACCESS_READ:0;
        ComPtr<ID3D11Texture2D> t;ok(dev->CreateTexture2D(&d,nullptr,&t),"Texture");return t;
    }
    void camera(Params const& p){ctx->UpdateSubresource(constants.Get(),0,nullptr,&p,0,0);}
    void dispatch(Params const& p,ID3D11UnorderedAccessView* out){
        camera(p);ID3D11ShaderResourceView* in[2]{nodes.Get(),faces.Get()};
        ctx->CSSetShader(trace.Get(),nullptr,0);ctx->CSSetConstantBuffers(0,1,constants.GetAddressOf());ctx->CSSetShaderResources(0,2,in);
        ctx->CSSetUnorderedAccessViews(0,1,&out,nullptr);ctx->Dispatch((p.traceW+7)/8,(p.traceH+15)/16,1);
        ID3D11UnorderedAccessView* none=nullptr;ctx->CSSetUnorderedAccessViews(0,1,&none,nullptr);
    }
};
enum class Mode:unsigned{off=0,second=1,display=2};
static const char* modeName(Mode m){return m==Mode::off?"no tracing":m==Mode::second?"tracing on second GPU":"tracing on display GPU";}
struct Link{
    Gpu& show;Gpu& tracer;UINT w,h,tw,th;
    ComPtr<ID3D11Texture2D> position,normal,depth,light,color;ComPtr<ID3D11RenderTargetView> positionRtv,normalRtv,colorRtv;ComPtr<ID3D11DepthStencilView> depthView;
    ComPtr<ID3D11ShaderResourceView> positionSrv,normalSrv,lightSrv;ComPtr<ID3D11UnorderedAccessView> lightUav;
    ComPtr<ID3D11VertexShader> sceneVS,screenVS;ComPtr<ID3D11PixelShader> scenePS,screenPS;ComPtr<ID3D11RasterizerState> raster;ComPtr<ID3D11DepthStencilState> depthOn,depthOff;
    struct Job{ComPtr<ID3D11Texture2D> image,staging;ComPtr<ID3D11UnorderedAccessView> uav;rt::View view;Clock::time_point at;} jobs[3];
    unsigned head=0,tail=0;UINT faceCount,nodeCount;
    double waitMs=0,uploadMs=0,ageMs=0;unsigned samples=0;
    Link(Gpu& s,Gpu& t,UINT width,UINT height,UINT traceHeight,Scene const& scene):show(s),tracer(t),w(width),h(height),tw(std::max(8u,traceHeight*width/height)),th(traceHeight),faceCount(UINT(scene.faces.size())),nodeCount(UINT(scene.nodes.size())){
        auto d=s.dev.Get();const UINT RT=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
        position=s.texture(w,h,DXGI_FORMAT_R32G32B32A32_FLOAT,RT);normal=s.texture(w,h,DXGI_FORMAT_R16G16B16A16_FLOAT,RT);depth=s.texture(w,h,DXGI_FORMAT_D32_FLOAT,D3D11_BIND_DEPTH_STENCIL);
        color=s.texture(w,h,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_RENDER_TARGET);light=s.texture(tw,th,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS);
        ok(d->CreateRenderTargetView(position.Get(),nullptr,&positionRtv),"Target");ok(d->CreateRenderTargetView(normal.Get(),nullptr,&normalRtv),"Target");ok(d->CreateRenderTargetView(color.Get(),nullptr,&colorRtv),"Target");
        ok(d->CreateDepthStencilView(depth.Get(),nullptr,&depthView),"Depth");ok(d->CreateShaderResourceView(position.Get(),nullptr,&positionSrv),"View");ok(d->CreateShaderResourceView(normal.Get(),nullptr,&normalSrv),"View");
        ok(d->CreateShaderResourceView(light.Get(),nullptr,&lightSrv),"View");ok(d->CreateUnorderedAccessView(light.Get(),nullptr,&lightUav),"View");
        std::string source=std::string(kCommon)+kDraw;
        auto vs=[&](const char* n,ComPtr<ID3D11VertexShader>& o){auto c=Gpu::compile(source,n,"vs_5_0");ok(d->CreateVertexShader(c->GetBufferPointer(),c->GetBufferSize(),nullptr,&o),n);};
        auto ps=[&](const char* n,ComPtr<ID3D11PixelShader>& o){auto c=Gpu::compile(source,n,"ps_5_0");ok(d->CreatePixelShader(c->GetBufferPointer(),c->GetBufferSize(),nullptr,&o),n);};
        vs("sceneVS",sceneVS);vs("screenVS",screenVS);ps("scenePS",scenePS);ps("screenPS",screenPS);
        D3D11_RASTERIZER_DESC r{};r.FillMode=D3D11_FILL_SOLID;r.CullMode=D3D11_CULL_NONE;r.DepthClipEnable=TRUE;ok(d->CreateRasterizerState(&r,&raster),"Raster state");
        D3D11_DEPTH_STENCIL_DESC z{};z.DepthEnable=TRUE;z.DepthWriteMask=D3D11_DEPTH_WRITE_MASK_ALL;z.DepthFunc=D3D11_COMPARISON_LESS;ok(d->CreateDepthStencilState(&z,&depthOn),"Depth state");z.DepthEnable=FALSE;ok(d->CreateDepthStencilState(&z,&depthOff),"Depth state");
        for(auto& j:jobs){j.image=t.texture(tw,th,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_UNORDERED_ACCESS);j.staging=t.texture(tw,th,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);ok(t.dev->CreateUnorderedAccessView(j.image.Get(),nullptr,&j.uav),"Trace target");}
    }
    Params params(rt::View const& v,Mode m)const{rt::Camera c(v,int(w),int(h));return {c.eye,w,c.forward,h,c.right,c.scale,c.up,unsigned(m),c.sun,nodeCount,tw,th,{0,0}};}
    unsigned pending()const{return head-tail;}
    void submit(rt::View const& v){
        auto& j=jobs[head%3];j.view=v;j.at=Clock::now();auto t=tracer.timer.begin(tracer.ctx.Get());tracer.dispatch(params(v,Mode::second),j.uav.Get());tracer.timer.end(tracer.ctx.Get(),t);
        tracer.ctx->CopyResource(j.staging.Get(),j.image.Get());tracer.ctx->Flush();++head;
    }
    // Waits for the oldest traced image and moves it to the display GPU. The picture is
    // always drawn with the camera that was traced, so lighting never slides.
    rt::View collect(){
        auto& j=jobs[tail%3];auto start=Clock::now();D3D11_MAPPED_SUBRESOURCE m{};HRESULT r;
        while((r=tracer.ctx->Map(j.staging.Get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&m))==DXGI_ERROR_WAS_STILL_DRAWING){if(ms(start)>5000)throw std::runtime_error("The tracing GPU stopped answering");std::this_thread::yield();}
        ok(r,"Read traced image");waitMs+=ms(start);auto up=Clock::now();
        show.ctx->UpdateSubresource(light.Get(),0,nullptr,m.pData,m.RowPitch,0);tracer.ctx->Unmap(j.staging.Get(),0);uploadMs+=ms(up);ageMs+=ms(j.at);++samples;++tail;return j.view;
    }
    void draw(rt::View const& v,Mode m){
        auto c=show.ctx.Get();auto p=params(v,m);auto t=show.timer.begin(c);
        if(m==Mode::display)show.dispatch(p,lightUav.Get());
        show.camera(p);D3D11_VIEWPORT port{0,0,float(w),float(h),0,1};c->RSSetViewports(1,&port);c->RSSetState(raster.Get());c->IASetInputLayout(nullptr);c->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11ShaderResourceView* in[5]{show.nodes.Get(),show.faces.Get(),nullptr,nullptr,nullptr};
        c->VSSetConstantBuffers(0,1,show.constants.GetAddressOf());c->PSSetConstantBuffers(0,1,show.constants.GetAddressOf());c->VSSetShaderResources(0,2,in);c->PSSetShaderResources(0,5,in);
        float zero[4]{};ID3D11RenderTargetView* targets[2]{positionRtv.Get(),normalRtv.Get()};c->OMSetRenderTargets(2,targets,depthView.Get());c->OMSetDepthStencilState(depthOn.Get(),0);
        c->ClearRenderTargetView(targets[0],zero);c->ClearRenderTargetView(targets[1],zero);c->ClearDepthStencilView(depthView.Get(),D3D11_CLEAR_DEPTH,1,0);
        c->VSSetShader(sceneVS.Get(),nullptr,0);c->PSSetShader(scenePS.Get(),nullptr,0);c->Draw(faceCount*3,0);
        c->OMSetRenderTargets(1,colorRtv.GetAddressOf(),nullptr);c->OMSetDepthStencilState(depthOff.Get(),0);
        in[2]=positionSrv.Get();in[3]=normalSrv.Get();in[4]=lightSrv.Get();c->PSSetShaderResources(0,5,in);c->VSSetShader(screenVS.Get(),nullptr,0);c->PSSetShader(screenPS.Get(),nullptr,0);c->Draw(3,0);
        ID3D11ShaderResourceView* none[5]{};c->PSSetShaderResources(0,5,none);c->OMSetRenderTargets(0,nullptr,nullptr);show.timer.end(c,t);
    }
    std::vector<uint8_t> pixels(){
        auto s=show.texture(w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);show.ctx->CopyResource(s.Get(),color.Get());D3D11_MAPPED_SUBRESOURCE m{};ok(show.ctx->Map(s.Get(),0,D3D11_MAP_READ,0,&m),"Read picture");
        std::vector<uint8_t> o(size_t(w)*h*4);for(UINT y=0;y<h;++y)memcpy(o.data()+size_t(y)*w*4,static_cast<uint8_t*>(m.pData)+size_t(y)*m.RowPitch,size_t(w)*4);show.ctx->Unmap(s.Get(),0);return o;
    }
};
static void bmp(std::string const& path,std::vector<uint8_t> rgba,UINT w,UINT h){
    for(size_t i=0;i<rgba.size();i+=4)std::swap(rgba[i],rgba[i+2]);
    BITMAPFILEHEADER f{};BITMAPINFOHEADER b{};b.biSize=sizeof b;b.biWidth=LONG(w);b.biHeight=-LONG(h);b.biPlanes=1;b.biBitCount=32;f.bfType=0x4d42;f.bfOffBits=sizeof f+sizeof b;f.bfSize=DWORD(f.bfOffBits+rgba.size());
    std::ofstream o(path,std::ios::binary);o.write(reinterpret_cast<char*>(&f),sizeof f);o.write(reinterpret_cast<char*>(&b),sizeof b);o.write(reinterpret_cast<char*>(rgba.data()),std::streamsize(rgba.size()));
}
// Compares against ZERO's CPU renderer, which traces every pixel at full resolution.
static int test(rt::World const& world,Link& link,std::string const& shot){
    rt::View v;v.yaw=-.05f;v.light=.3f;std::vector<uint8_t> reference(size_t(link.w)*link.h*4);rt::Camera cam(v,int(link.w),int(link.h));rt::Counts counts;
    for(UINT y=0;y<link.h;++y)for(UINT x=0;x<link.w;++x){unsigned seed=1;auto p=rt::pixel(rt::shade(world,cam,cam.ray(x+.5f,y+.5f),counts,seed));auto o=&reference[(size_t(y)*link.w+x)*4];o[0]=uint8_t(p>>16);o[1]=uint8_t(p>>8);o[2]=uint8_t(p);o[3]=255;}
    auto error=[&](std::vector<uint8_t> const& a){double e=0;size_t far=0;for(size_t i=0;i<a.size();i+=4){int peak=0;for(int k=0;k<3;++k){int d=std::abs(int(a[i+k])-int(reference[i+k]));e+=double(d)*d;peak=std::max(peak,d);}far+=peak>24;}return std::pair(e/(double(link.w)*link.h*3),100.0*far/(double(link.w)*link.h));};
    double off=0;std::vector<uint8_t> split;
    for(auto m:{Mode::off,Mode::second,Mode::display}){
        rt::View seen=v;if(m==Mode::second){link.submit(v);seen=link.collect();}
        link.draw(seen,m);auto got=link.pixels();auto [mse,bad]=error(got);std::cout<<"ZERO LINK "<<modeName(m)<<": mse="<<mse<<" wrong_pixels="<<bad<<"%"<<std::endl;
        if(m==Mode::off)off=mse;else if(mse>off*.35||bad>4)throw std::runtime_error("Traced picture differs too much from ZERO's CPU renderer.");
        if(m==Mode::second)split=got;if(m==Mode::display){size_t differ=0;for(size_t i=0;i<got.size();++i)differ+=std::abs(int(got[i])-int(split[i]))>2;if(differ*1000>got.size())throw std::runtime_error("The two GPUs disagree.");}
        if(!shot.empty())bmp(shot+(m==Mode::off?"-off.bmp":m==Mode::second?"-traced.bmp":"-local.bmp"),got,link.w,link.h);
    }
    if(!shot.empty())bmp(shot+"-reference.bmp",reference,link.w,link.h);std::cout<<"ZERO LINK TEST: split and single-GPU pictures match the CPU reference."<<std::endl;return 0;
}
static bool closing=false;
static LRESULT CALLBACK proc(HWND w,UINT m,WPARAM a,LPARAM b){if(m==WM_CLOSE||m==WM_DESTROY||(m==WM_KEYDOWN&&a==VK_ESCAPE)){closing=true;return 0;}return DefWindowProcW(w,m,a,b);}
static int run(int argc,char** argv){
    UINT w=1920,h=1080,th=360;bool warp=false,testing=false,bench=false;std::string shot;
    for(int i=1;i<argc;++i){std::string a=argv[i];auto next=[&]{if(++i>=argc)throw std::runtime_error("Missing value after "+a);return std::string(argv[i]);};
        if(a=="--warp")warp=true;else if(a=="--test")testing=true;else if(a=="--bench")bench=true;else if(a=="--shot")shot=next();else if(a=="--width")w=UINT(std::stoi(next()));else if(a=="--height")h=UINT(std::stoi(next()));else if(a=="--trace-height")th=UINT(std::stoi(next()));else throw std::runtime_error("Unknown option "+a);}
    if(w<64||h<64||w>3840||h>2160||th<32||th>h)throw std::runtime_error("Unsupported size");
    SetProcessDPIAware();rt::World world;rt::courtyard(world);Scene scene(world);ComPtr<IDXGIFactory2> factory;ok(CreateDXGIFactory1(IID_PPV_ARGS(&factory)),"DXGI");
    ComPtr<IDXGIAdapter1> amd,nvidia;for(UINT i=0;!warp;++i){ComPtr<IDXGIAdapter1> a;if(factory->EnumAdapters1(i,&a)!=S_OK)break;DXGI_ADAPTER_DESC1 d{};a->GetDesc1(&d);if(d.Flags&DXGI_ADAPTER_FLAG_SOFTWARE)continue;if(d.VendorId==0x1002&&!amd)amd=a;if(d.VendorId==0x10de&&!nvidia)nvidia=a;}
    if(!warp&&(!amd||!nvidia))throw std::runtime_error("Needs an AMD and an NVIDIA GPU.");
    Gpu show(amd.Get(),warp,scene),tracer(nvidia.Get(),warp,scene);Link link(show,tracer,w,h,th,scene);
    std::ofstream log("zero-link-log.txt");auto say=[&](std::string const& s){std::cout<<s<<std::endl;log<<s<<std::endl;};
    {std::ostringstream s;s<<"ZERO Link 0.1\ndraws "<<show.name<<" "<<w<<"x"<<h<<"\ntraces "<<tracer.name<<" "<<link.tw<<"x"<<link.th<<"\ntriangles "<<scene.faces.size();say(s.str());}
    if(testing)return test(world,link,shot);
    WNDCLASSW c{};c.lpfnWndProc=proc;c.hInstance=GetModuleHandleW(nullptr);c.lpszClassName=L"ZeroLink";c.hCursor=LoadCursorW(nullptr,MAKEINTRESOURCEW(32512));RegisterClassW(&c);
    HWND wnd=CreateWindowW(c.lpszClassName,L"ZERO Link",WS_POPUP|WS_VISIBLE,0,0,int(w),int(h),nullptr,nullptr,c.hInstance,nullptr);if(!wnd)throw std::runtime_error("Window unavailable");
    DXGI_SWAP_CHAIN_DESC1 sd{};sd.Width=w;sd.Height=h;sd.Format=DXGI_FORMAT_R8G8B8A8_UNORM;sd.SampleDesc.Count=1;sd.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;sd.BufferCount=3;sd.SwapEffect=DXGI_SWAP_EFFECT_FLIP_DISCARD;
    ComPtr<IDXGISwapChain1> swap;ok(factory->CreateSwapChainForHwnd(show.dev.Get(),wnd,&sd,nullptr,nullptr,&swap),"Swap chain");factory->MakeWindowAssociation(wnd,DXGI_MWA_NO_ALT_ENTER);
    Mode mode=Mode::second;rt::View view;bool vsync=!bench,orbit=true;int cap=0;auto last=Clock::now(),second=last,began=last;unsigned frames=0;double clock=0;int stage=0;std::ostringstream summary;
    auto deadline=Clock::now();
    if(bench)mode=Mode::off;
    while(!closing){
        MSG m{};while(PeekMessageW(&m,nullptr,0,0,PM_REMOVE)){if(m.message==WM_KEYDOWN&&!(m.lParam&(1<<30))&&!bench){
            auto set=[&](Mode x){while(link.pending())link.collect();mode=x;};
            if(m.wParam=='1')set(Mode::off);if(m.wParam=='2')set(Mode::second);if(m.wParam=='3')set(Mode::display);if(m.wParam=='V')vsync=!vsync;if(m.wParam=='C')cap=cap?0:30;if(m.wParam==VK_SPACE)orbit=!orbit;}
            TranslateMessage(&m);DispatchMessageW(&m);}
        double dt=std::min(.1,ms(last)/1000);last=Clock::now();if(orbit)clock+=dt;
        auto held=[&](int k){return GetForegroundWindow()==wnd&&(GetAsyncKeyState(k)&0x8000)?1.f:0.f;};
        if(orbit){view.yaw=float(.36*sin(clock*.6));view.light=float(.15+.5*sin(clock*.25));}
        else{view.yaw=std::clamp(view.yaw+float(dt)*.6f*(held('D')-held('A')),-.40f,.40f);view.light+=float(dt)*(held('E')-held('Q'));}
        view.pitch=std::clamp(view.pitch+float(dt)*.45f*(held(VK_UP)-held(VK_DOWN)),-.13f,.50f);view.distance=std::clamp(view.distance+float(dt)*3*(held('S')-held('W')),2.5f,8.f);
        rt::View shown=view;
        if(mode==Mode::second){link.submit(view);if(link.pending()<2){show.timer.poll(show.ctx.Get());continue;}shown=link.collect();}
        link.draw(shown,mode);ComPtr<ID3D11Texture2D> back;ok(swap->GetBuffer(0,IID_PPV_ARGS(&back)),"Back buffer");show.ctx->CopyResource(back.Get(),link.color.Get());ok(swap->Present(vsync?1:0,0),"Present");++frames;
        show.timer.poll(show.ctx.Get());tracer.timer.poll(tracer.ctx.Get());
        if(cap){deadline+=std::chrono::microseconds(1000000/cap);auto now=Clock::now();if(deadline<now)deadline=now;else std::this_thread::sleep_until(deadline);}
        double span=ms(second);
        if(span>=(bench?4000:1000)){
            std::ostringstream s;double n=std::max(1u,link.samples);s<<std::fixed<<std::setprecision(2)<<modeName(mode)<<" | fps="<<1000*frames/span<<" display_gpu_ms="<<show.timer.mean();
            if(mode==Mode::second)s<<" trace_gpu_ms="<<tracer.timer.mean()<<" wait_ms="<<link.waitMs/n<<" upload_ms="<<link.uploadMs/n<<" trace_age_ms="<<link.ageMs/n;
            say(s.str());auto title=s.str()+"   |  1 off  2 second GPU  3 display GPU  C cap 30  V vsync  Space stop orbit  Esc quit";SetWindowTextA(wnd,title.c_str());
            frames=0;second=Clock::now();link.waitMs=link.uploadMs=link.ageMs=0;link.samples=0;
            if(bench){summary<<s.str()<<"\n";if(++stage>=6)break;while(link.pending())link.collect();const Mode order[6]{Mode::off,Mode::second,Mode::display,Mode::display,Mode::second,Mode::off};mode=order[stage];second=Clock::now();frames=0;show.timer.mean();tracer.timer.mean();link.waitMs=link.uploadMs=link.ageMs=0;link.samples=0;}
        }
    }
    (void)began;DestroyWindow(wnd);return 0;
}
int main(int argc,char** argv){try{return run(argc,argv);}catch(std::exception const& e){std::cerr<<"ZERO Link: "<<e.what()<<std::endl;std::ofstream("zero-link-log.txt",std::ios::app)<<"ERROR "<<e.what()<<std::endl;if(argc<2)MessageBoxA(nullptr,e.what(),"ZERO Link",MB_ICONERROR);return 1;}}
