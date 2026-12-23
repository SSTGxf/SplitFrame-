#include "live.h"
#include "depth_light.h"
#include <reshade.hpp>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>
using namespace zero::geometry;
namespace api=reshade::api;
using Event=reshade::addon_event;
using Clock=std::chrono::steady_clock;
namespace {
struct Layout {UINT slot,pos,format;};
std::recursive_mutex guard;
std::atomic<bool> lighting{};
bool fermiMode=false;
std::unique_ptr<Live> live;
std::unique_ptr<DepthLight> light; // GTX 570: everything but one small image each way stays on it
std::ofstream effects;
Texture depthTex;
unsigned retryAt=0;
unsigned width=0,height=0,depthScore=0;
std::map<ID3D11Texture2D*,unsigned> scores;
void observeDepth(api::command_list* cmd){
    auto ctx=reinterpret_cast<ID3D11DeviceContext*>(cmd->get_native());
    if(!ctx||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return;
    ComPtr<ID3D11DepthStencilView> view;ctx->OMGetRenderTargets(0,nullptr,&view);
    if(!view)return;
    ComPtr<ID3D11Resource> resource;view->GetResource(&resource);
    Texture t;if(FAILED(resource.As(&t)))return;
    D3D11_TEXTURE2D_DESC a{};t->GetDesc(&a);
    std::lock_guard lock(guard);
    if(a.Width!=width||a.Height!=height||a.SampleDesc.Count!=1||a.ArraySize!=1||a.MipLevels!=1)return;
    unsigned score=++scores[t.Get()];
    if(score>depthScore){depthTex=t;depthScore=score;}
}
std::unordered_map<uint64_t,Layout> layouts;
std::atomic<unsigned> draws{},indices{},instanced{},skipped{};
std::atomic<bool> sample{},inventory{};
std::ofstream frames,detail,bindings;
std::filesystem::path root;
Controller control;
unsigned frame=0;
Clock::time_point previous;
void init(api::device* dev,api::pipeline_layout,uint32_t count,const api::pipeline_subobject* parts,api::pipeline p) noexcept {
    if(dev->get_api()!=api::device_api::d3d11)return;
    try {
        for(unsigned i=0;i<count;i++)if(parts[i].type==api::pipeline_subobject_type::input_layout){
            auto elements=static_cast<const api::input_element*>(parts[i].data);
            for(unsigned j=0;j<parts[i].count;j++){
                auto& e=elements[j];
                if(e.semantic && !_stricmp(e.semantic,"POSITION") && !e.semantic_index && !e.instance_step_rate){
                    std::lock_guard lock(guard);
                    layouts[p.handle]={e.buffer_binding,e.offset,unsigned(e.format)};
                }
            }
        }
    }catch(...){}
}
void destroy(api::device*,api::pipeline p){
    std::lock_guard lock(guard);layouts.erase(p.handle);
}
bool draw(api::command_list* cmd,uint32_t count,uint32_t instances,uint32_t first,int32_t base,uint32_t) noexcept {
    ++draws;indices+=count*instances;
    if(lighting&&draws.load()%16==1&&cmd->get_device()->get_api()==api::device_api::d3d11){
        try{observeDepth(cmd);}catch(...){}
    }
    if(instances!=1){++instanced;return false;}
    if(!sample.load()||count<30||count>60000||count%3)return false;
    try{
        if(cmd->get_device()->get_api()!=api::device_api::d3d11)return false;
        auto ctx=reinterpret_cast<ID3D11DeviceContext*>(cmd->get_native());
        if(!ctx||ctx->GetType()!=D3D11_DEVICE_CONTEXT_IMMEDIATE)return false;
        ComPtr<ID3D11InputLayout> layout;ctx->IAGetInputLayout(&layout);
        Layout info{};
        {
            std::lock_guard lock(guard);
            auto it=layouts.find(reinterpret_cast<uint64_t>(layout.Get()));
            if(it==layouts.end()){++skipped;return false;}
            info=it->second;
        }
        // Inventory one candidate per sampled frame, including unsupported layouts.

        if(!inventory.exchange(true)){
            std::lock_guard lock(guard);
            bindings<<frame<<','<<info.slot<<','<<info.pos<<','<<info.format;
            ID3D11Buffer* constants[14]{};
            ctx->VSGetConstantBuffers(0,14,constants);
            for(auto* cb:constants){
                D3D11_BUFFER_DESC d{};
                if(cb){cb->GetDesc(&d);cb->Release();}
                bindings<<','<<d.ByteWidth;
            }
            bindings<<'\n'<<std::flush;
        }
        if(info.format!=unsigned(api::format::r32g32b32_float)||info.slot>=32||info.pos==UINT_MAX){++skipped;return false;}
        ComPtr<ID3D11Buffer> vb,ib;UINT stride=0,off=0;DXGI_FORMAT fmt;
        ctx->IAGetVertexBuffers(info.slot,1,&vb,&stride,&off);ctx->IAGetIndexBuffer(&ib,&fmt,&off);
        if(!vb||!ib)return false;
        D3D11_BUFFER_DESC a{},b{};vb->GetDesc(&a);ib->GetDesc(&b);
        if(uint64_t(a.ByteWidth)+b.ByteWidth>8*1024*1024){++skipped;return false;}
        if(!sample.exchange(false))return false;
        auto t=Clock::now();
        Scene scene;scene.materials.push_back({});
        scene.store(1,capture_indexed(ctx,info.slot,info.pos,count,first,base));
        scene.instances={{1,{},0}};
        auto start=Clock::now();scene.build();auto end=Clock::now();
        unsigned hits=0,rays=0;
        if(!scene.world.nodes.empty()){
            auto box=scene.world.nodes[0].box;
            for(int i=0;i<64;i++){
                auto origin=V{box.lo.x+(box.hi.x-box.lo.x)*((i%8+.5f)/8),box.lo.y+(box.hi.y-box.lo.y)*((i/8+.5f)/8),box.lo.z-1};
                hits+=scene.world.trace({origin,{0,0,1}}).id>=0;++rays;
            }
        }
        auto done=Clock::now();
        std::lock_guard lock(guard);
        detail<<frame<<','<<stride<<','<<info.pos<<','<<scene.world.tris.size()<<','<<std::chrono::duration<double,std::milli>(start-t).count()<<','<<std::chrono::duration<double,std::milli>(end-start).count()<<','<<rays<<','<<hits<<','<<std::chrono::duration<double,std::micro>(done-end).count()<<",ok\n"<<std::flush;
    }catch(const std::exception& e){std::lock_guard lock(guard);detail<<frame<<",,,,,,,,,"<<e.what()<<'\n'<<std::flush;}
    catch(...){++skipped;}
    return false;
}
void present(api::command_queue*,api::swapchain* swap,const api::rect*,const api::rect*,uint32_t,const api::rect*) noexcept {
    try {
        if(swap->get_device()->get_api()!=api::device_api::d3d11)return;
        std::lock_guard lock(guard);
        auto now=Clock::now();
        if(!frame){
            wchar_t path[32768]{};
            auto n=GetEnvironmentVariableW(L"ZERO_SESSION",path,32768);
            if(n&&n<32768)root=path;
            else{
                auto key=std::wstring(L"Local\\ZERO.Prey.")+std::to_wstring(GetCurrentProcessId());
                HANDLE link=OpenFileMappingW(FILE_MAP_READ,FALSE,key.c_str());
                if(!link)return;
                auto view=MapViewOfFile(link,FILE_MAP_READ,0,0,256);
                CloseHandle(link);
                if(!view)return;
                wchar_t leaf[129]{};
                memcpy(leaf,view,256);
                UnmapViewOfFile(view);
                if(wcslen(leaf)!=21||wcsspn(leaf,L"0123456789abcdef-")!=21)return;
                n=GetEnvironmentVariableW(L"LOCALAPPDATA",path,32768);
                if(!n||n>=32768)return;
                root=std::filesystem::path(path)/(std::filesystem::is_regular_file(std::filesystem::path(path)/"ZERO")?"ZERO-Reports":"ZERO")/leaf;
                if(!std::filesystem::exists(root/"controls.txt"))return;
            }
            frames.open(root/"frames.csv");detail.open(root/"geometry.csv");bindings.open(root/"bindings.csv");
            if(!frames||!detail)return;
            frames<<"frame,present_interval_ms,indexed_draws,submitted_indices,instanced_draws,skips,advised_scale,advised_segments,composited\n";
            detail<<"frame,stride,position_offset,local_triangles,read_ms,bvh_ms,probe_rays,hits,trace_us,status\n";
            bindings<<"frame,position_slot,offset,format";
            for(int i=0;i<14;i++)bindings<<",vs_cb"<<i<<"_bytes";
            bindings<<'\n';
            effects.open(root/"lighting.csv");
            effects<<"frame,backend,update,triangles,rays,reflection_hits,shadow_hits,ao_hits,indirect_hits,secondary_hits,history_pixels,cpu_submit_ms,status\n";
            previous=now;
        }
        double ms=std::chrono::duration<double,std::milli>(now-previous).count();previous=now;
        if(frame%15==0){
            int target=0,enabled=0;
            std::ifstream cfg(root/"controls.txt");
            if(cfg>>target>>enabled){
                control.settings.target=std::clamp(target,30,144);
                int all=0,gpu=0;cfg>>all>>gpu;
                if(fermiMode!=(gpu==1)||!all){live.reset();light.reset();retryAt=0;}
                lighting=all==1;fermiMode=gpu==1;
                if(!enabled)sample=false;
                else if(frame%60==0){inventory=false;sample=true;}
            }else sample=false;
        }
        control.observe(ms);
        bool composed=false;
        if(lighting&&frame>=retryAt){
            try{
                auto back=reinterpret_cast<ID3D11Texture2D*>(swap->get_current_back_buffer().handle);
                if(!back)throw std::runtime_error("missing back buffer");
                D3D11_TEXTURE2D_DESC a{};back->GetDesc(&a);width=a.Width;height=a.Height;
                if(!depthTex)throw std::runtime_error("waiting for matching depth");
                if(fermiMode){
                    if(!light)light=std::make_unique<DepthLight>(GpuQuery(true).device);
                    auto before=light->stats.updates;composed=light->tick(back,depthTex.Get(),control.settings.scale,frame);auto& s=light->stats;
                    if(before!=s.updates)effects<<frame+1<<",570-depth,"<<s.updates<<','<<s.points<<",,,,,,,,"<<s.submitMs<<",trace_ms="<<s.traceMs<<" age_frames="<<s.age<<" grid="<<light->w<<'x'<<light->h<<" in_kb="<<s.bytesIn/1024<<" out_kb="<<s.bytesOut/1024<<'\n';
                }else{
                if(!live)live=std::make_unique<Live>();
                auto prior=live->serial;
                composed=live->tick(back,depthTex.Get(),control.settings,false,frame);
                auto& f=live->fx;
                if(prior!=live->serial){
                    effects<<frame+1<<",cpu,"<<','<<live->serial<<','<<f.triangles<<','<<f.rays<<','<<f.reflection<<','<<f.shadow<<','<<f.ao<<','<<f.gi<<','<<f.secondary<<','<<f.history<<','<<std::chrono::duration<double,std::milli>(Clock::now()-now).count()<<",submitted\n";
                }
                }
            }catch(const std::exception& e){
                if(frame%30==0||live||light)effects<<frame+1<<",,,,,,,,,,,,"<<e.what()<<'\n';
                if(live||light)retryAt=frame+30;
                live.reset();light.reset();
            }
        }
        depthTex.Reset();depthScore=0;scores.clear();
        if(frame%30==0)effects.flush();
        frames<<++frame<<','<<ms<<','<<draws.exchange(0)<<','<<indices.exchange(0)<<','<<instanced.exchange(0)<<','<<skipped.exchange(0)<<','<<control.settings.scale<<','<<control.settings.segments<<','<<int(composed)<<'\n';
        if(frame%30==0)frames.flush();
    }catch(...){sample=false;}
}
}
extern "C" __declspec(dllexport) const char* NAME="ZERO Geometry Probe";
BOOL WINAPI DllMain(HMODULE module,DWORD reason,LPVOID){
    if(reason==DLL_PROCESS_ATTACH){
        wchar_t path[MAX_PATH]{};
        GetModuleFileNameW(nullptr,path,MAX_PATH);
        if(_wcsicmp(std::filesystem::path(path).filename().c_str(),L"Prey.exe"))return FALSE;
        if(!reshade::register_addon(module))return FALSE;
        reshade::register_event<Event::init_pipeline>(init);
        reshade::register_event<Event::destroy_pipeline>(destroy);
        reshade::register_event<Event::draw_indexed>(draw);
        reshade::register_event<Event::present>(present);
    }else if(reason==DLL_PROCESS_DETACH)reshade::unregister_addon(module);
    return TRUE;
}
