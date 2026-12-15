#pragma once
#include <windows.h>
#include <dxgi.h>
#include <algorithm>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <vector>
#include <string>
#include <set>

// Read-only, optional vendor driver APIs. Unknown or ambiguous data is -1.
// NVAPI ABI/interface IDs: NVIDIA public NVAPI documentation.
// ADL ABI: AMD Display Library public AdapterInfo, ODN and OD5 documentation.
// No vendor DLL is distributed and no power, clock, or driver setting is changed.
struct SensorReading { double temp=-1,util=-1; };
class DriverSensor {
    HMODULE dll=nullptr;
    UINT vendor=0;
    void* context=nullptr;
    void* nvGpu=nullptr;
    bool nvInit=false;
    int amdIndex=-1;
    using Query=void* (__cdecl*)(unsigned);
    Query query=nullptr;
    template<class T> T nv(unsigned id) const {return query?reinterpret_cast<T>(query(id)):nullptr;}
    template<class T> T adl(const char* n) const {return dll?reinterpret_cast<T>(GetProcAddress(dll,n)):nullptr;}
    using VoidStatus=int(__cdecl*)();
    struct NvThermal {
        unsigned version,count;
        struct { int controller;unsigned min,max,current;int target; } sensor[3];
    };
    struct NvUtil {
        unsigned version,flags;
        struct {unsigned flags,percent;} domain[8];
    };
    struct AdlInfo {
        int size,index;char udid[256];int bus,device,function,vendor;
        char name[256],display[256];int present,exist;
        char driver[256],driverExt[256],pnp[256];int osDisplay;
    };
    using Alloc=void* (__stdcall*)(int);
    static void* __stdcall allocate(int n){return n>0?std::malloc(static_cast<size_t>(n)):nullptr;}
    static std::string bounded(const char* s,size_t n){auto e=std::find(s,s+n,'\0');return std::string(s,e);}
    static std::string upper(std::string s){for(char& c:s)if(c>='a'&&c<='z')c=char(c-'a'+'A');return s;}
public:
    explicit DriverSensor(DXGI_ADAPTER_DESC1 const& d):vendor(d.VendorId) {
        if(vendor==0x10de){
            dll=LoadLibraryExW(L"nvapi64.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
            if(!dll)return;
            query=reinterpret_cast<Query>(GetProcAddress(dll,"nvapi_QueryInterface"));
            auto init=nv<VoidStatus>(0x0150e828);
            if(!init||init()!=0)return;nvInit=true;
            auto enumerate=nv<int(__cdecl*)(void**,int*)>(0xe5ac921f);
            auto ids=nv<int(__cdecl*)(void*,unsigned*,unsigned*,unsigned*,unsigned*)>(0x2ddfb66e);
            if(!enumerate||!ids)return;
            void* handles[64]{};int count=0;
            if(enumerate(handles,&count)!=0||count<1||count>64)return;
            int matches=0;
            for(int i=0;i<count;++i){
                unsigned device=0,sub=0,rev=0,ext=0;
                if(ids(handles[i],&device,&sub,&rev,&ext)==0&&device==((d.DeviceId<<16)|d.VendorId)&&sub==d.SubSysId){
                    nvGpu=handles[i];++matches;
                }
            }
            if(matches!=1)nvGpu=nullptr;
        }else if(vendor==0x1002){
            dll=LoadLibraryExW(L"atiadlxx.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
            if(!dll)return;
            auto create=adl<int(__cdecl*)(Alloc,int,void**)>("ADL2_Main_Control_Create");
            auto countFn=adl<int(__cdecl*)(void*,int*)>("ADL2_Adapter_NumberOfAdapters_Get");
            auto infoFn=adl<int(__cdecl*)(void*,AdlInfo*,int)>("ADL2_Adapter_AdapterInfo_Get");
            if(!create||!countFn||!infoFn||create(allocate,1,&context)!=0||!context)return;
            int count=0;if(countFn(context,&count)!=0||count<=0||count>128)return;
            std::vector<AdlInfo> info(static_cast<size_t>(count));for(auto& i:info)i.size=sizeof(AdlInfo);
            if(infoFn(context,info.data(),static_cast<int>(info.size()*sizeof(AdlInfo)))!=0)return;
            char key[64]{};sprintf_s(key,"VEN_%04X&DEV_%04X&SUBSYS_%08X",d.VendorId,d.DeviceId,d.SubSysId);
            std::set<std::string> physical;
            for(auto const& i:info){
                auto pnp=upper(bounded(i.pnp,sizeof(i.pnp)));
                auto udid=upper(bounded(i.udid,sizeof(i.udid)));
                if(i.bus>=0&&(pnp.find(key)!=std::string::npos||udid.find(key)!=std::string::npos)){
                    physical.insert(std::to_string(i.bus)+":"+std::to_string(i.device)+":"+std::to_string(i.function));
                    amdIndex=i.index;
                }
            }
            if(physical.size()!=1)amdIndex=-1;
        }
    }
    ~DriverSensor(){
        if(context){auto destroy=adl<int(__cdecl*)(void*)>("ADL2_Main_Control_Destroy");if(destroy)destroy(context);}
        if(nvInit){auto unload=nv<VoidStatus>(0xd22bdd7e);if(unload)unload();}
        if(dll)FreeLibrary(dll);
    }
    DriverSensor(DriverSensor const&)=delete;DriverSensor& operator=(DriverSensor const&)=delete;
    SensorReading sample() const {
        SensorReading r;
        if(nvGpu){
            auto temp=nv<int(__cdecl*)(void*,unsigned,NvThermal*)>(0xe3640a56);
            auto util=nv<int(__cdecl*)(void*,NvUtil*)>(0x60ded2ed);
            NvThermal t{};t.version=sizeof(t)|(1u<<16);
            if(temp&&temp(nvGpu,15,&t)==0)for(unsigned i=0;i<std::min(t.count,3u);++i)
                if(t.sensor[i].target==1&&t.sensor[i].current<=150)r.temp=t.sensor[i].current;
            NvUtil u{};u.version=sizeof(u)|(1u<<16);
            if(util&&util(nvGpu,&u)==0&&(u.domain[0].flags&1)&&u.domain[0].percent<=100)r.util=u.domain[0].percent;
        }else if(context&&amdIndex>=0){
            auto odnTemp=adl<int(__cdecl*)(void*,int,int,int*)>("ADL2_OverdriveN_Temperature_Get");
            int v=0;
            if(odnTemp&&odnTemp(context,amdIndex,1,&v)==0&&v>0&&v<=150000)r.temp=double(v)/1000.0;
            if(r.temp<0){
                struct Temp {int size,temperature;} t{sizeof(Temp),0};
                auto get=adl<int(__cdecl*)(void*,int,int,Temp*)>("ADL2_Overdrive5_Temperature_Get");
                if(get&&get(context,amdIndex,0,&t)==0&&t.temperature>0&&t.temperature<=150000)r.temp=double(t.temperature)/1000.0;
            }
            // OD5 reports activity on supported adapters. Newer drivers may return unsupported.
            struct Activity {int size,engine,memory,vddc,percent,level,bus,lanes,maxLanes,reserved;} a{sizeof(Activity)};
            auto get=adl<int(__cdecl*)(void*,int,Activity*)>("ADL2_Overdrive5_CurrentActivity_Get");
            if(get&&get(context,amdIndex,&a)==0&&a.percent>=0&&a.percent<=100)r.util=a.percent;
        }
        return r;
    }
};
