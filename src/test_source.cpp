#include <windows.h>
#include <mmsystem.h>
#include <d3d11.h>
#include <wrl/client.h>
#include <chrono>
#include <thread>
#include <vector>
#include <string>
#include <iostream>
#include <cstdint>
#include <stdexcept>
#include <algorithm>
using Microsoft::WRL::ComPtr;
using Clock=std::chrono::steady_clock;
using namespace std::chrono_literals;
static LRESULT CALLBACK Proc(HWND w,UINT msg,WPARAM wp,LPARAM lp){
    if(msg==WM_KEYDOWN&&wp==VK_ESCAPE){DestroyWindow(w);return 0;}
    if(msg==WM_DESTROY){PostQuitMessage(0);return 0;}
    return DefWindowProcW(w,msg,wp,lp);
}
static void check(HRESULT hr){if(FAILED(hr))throw std::runtime_error("DX11 operation failed: "+std::to_string(static_cast<unsigned>(hr)));}
int wmain(int argc,wchar_t** argv){
    try{
        int fps=20,seconds=120;
        for(int i=1;i<argc;++i){
            std::wstring arg=argv[i];if(i+1==argc)throw std::runtime_error("Missing argument.");
            int v=std::stoi(argv[++i]);if(arg==L"--fps")fps=v;else if(arg==L"--seconds")seconds=v;else throw std::runtime_error("Unknown argument.");
        }
        if((fps!=20&&fps!=30)||seconds<10||seconds>3600)throw std::runtime_error("Choose 20 or 30 FPS, duration 10–3600 seconds.");
        constexpr UINT W=640,H=360;
        WNDCLASSW wc{};wc.lpfnWndProc=Proc;wc.hInstance=GetModuleHandleW(nullptr);wc.lpszClassName=L"MirageControlledSource";
        wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
        if(!RegisterClassW(&wc))throw std::runtime_error("RegisterClass failed.");
        DWORD style=WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX;
        RECT r{0,0,W,H};AdjustWindowRect(&r,style,FALSE);
        std::wstring title=L"Mirage Controlled Source - "+std::to_wstring(fps)+L" FPS target";
        HWND window=CreateWindowW(wc.lpszClassName,title.c_str(),style,CW_USEDEFAULT,CW_USEDEFAULT,r.right-r.left,r.bottom-r.top,nullptr,nullptr,wc.hInstance,nullptr);
        if(!window)throw std::runtime_error("Window creation failed.");
        DXGI_SWAP_CHAIN_DESC desc{};desc.BufferDesc.Width=W;desc.BufferDesc.Height=H;desc.BufferDesc.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count=1;desc.BufferUsage=DXGI_USAGE_RENDER_TARGET_OUTPUT;desc.BufferCount=2;desc.OutputWindow=window;desc.Windowed=TRUE;desc.SwapEffect=DXGI_SWAP_EFFECT_DISCARD;
        ComPtr<IDXGISwapChain> swap;ComPtr<ID3D11Device> device;ComPtr<ID3D11DeviceContext> context;
        D3D_FEATURE_LEVEL level=D3D_FEATURE_LEVEL_11_0,got{};
        check(D3D11CreateDeviceAndSwapChain(nullptr,D3D_DRIVER_TYPE_HARDWARE,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,&level,1,D3D11_SDK_VERSION,&desc,&swap,&device,&got,&context));
        ComPtr<ID3D11Texture2D> back;check(swap->GetBuffer(0,IID_PPV_ARGS(&back)));
        ShowWindow(window,SW_SHOW);
        struct Timer{Timer(){timeBeginPeriod(1);}~Timer(){timeEndPeriod(1);}} timer;
        std::vector<uint32_t> pixels(size_t(W)*H);uint64_t frame=0,accepted=0;
        auto start=Clock::now(),next=start;
        auto period=std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0/fps));
        bool quit=false;
        while(!quit&&Clock::now()-start<std::chrono::seconds(seconds)){
            MSG msg{};while(PeekMessageW(&msg,nullptr,0,0,PM_REMOVE)){if(msg.message==WM_QUIT){quit=true;break;}TranslateMessage(&msg);DispatchMessageW(&msg);}
            if(quit)break;
            auto now=Clock::now();if(now<next){std::this_thread::sleep_for(1ms);continue;}
            if(now-next>period)next=now;next+=period;
            // A predictable 8-pixel horizontal translation of a textured pattern.
            for(UINT y=0;y<H;++y)for(UINT x=0;x<W;++x){
                uint32_t u=x-static_cast<uint32_t>(frame*8),v=y;
                uint32_t checker=((u/16)^(v/16))&1;
                uint32_t red=checker?230u:25u,green=(u*13u+v*3u)&255u,blue=(v*11u+u*5u)&255u;
                pixels[size_t(y)*W+x]=0xff000000u|(blue<<16)|(green<<8)|red;
            }
            context->UpdateSubresource(back.Get(),0,nullptr,pixels.data(),W*4,0);
            HRESULT hr=swap->Present(1,0);check(hr);if(hr==S_OK)++accepted;++frame;
        }
        auto elapsed=std::chrono::duration<double>(Clock::now()-start).count();
        std::cout<<"Controlled source: "<<accepted<<" accepted presents in "<<elapsed<<" seconds (target "<<fps<<", not displayed FPS).\n";
        if(IsWindow(window))DestroyWindow(window);return 0;
    }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
