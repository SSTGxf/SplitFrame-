#pragma once
// Included after the D3D11, Options, Clock and window helpers in main.cpp.
// Desktop composition clock, in the same microseconds as Clock.
struct VBlank{int64_t at=0,period=0;};
static VBlank compositor_vblank(){
    static auto query=reinterpret_cast<HRESULT(WINAPI*)(HWND,DWM_TIMING_INFO*)>(reinterpret_cast<void*>(GetProcAddress(LoadLibraryW(L"dwmapi.dll"),"DwmGetCompositionTimingInfo")));
    DWM_TIMING_INFO info{};info.cbSize=sizeof(info);LARGE_INTEGER frequency{},now{};
    if(!query||FAILED(query(nullptr,&info))||!info.qpcRefreshPeriod||!QueryPerformanceFrequency(&frequency)||!QueryPerformanceCounter(&now))return {};
    auto steady=std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();
    double scale=1000000.0/double(frequency.QuadPart);
    VBlank v;v.period=static_cast<int64_t>(double(info.qpcRefreshPeriod)*scale+0.5);
    v.at=steady-static_cast<int64_t>(double(now.QuadPart-static_cast<LONGLONG>(info.qpcVBlank))*scale);
    if(v.period<3000||v.period>50000||steady-v.at>2000000||v.at-steady>2000000)return {};
    return v;
}
struct DeliveryStats {
    unsigned accepted=0,midpoints=0,real=0,rejected=0,attempts=0,abandoned=0,realRejected=0,retries=0,stale=0,pairs=0,gpuWaits=0,capacitySkips=0,midRetries=0,bufferStalls=0;
    double maxPresentMs=0,bridgeMs=0,maxBridgeMs=0;unsigned bridged=0,shown=0;uint64_t linkBytes=0;bool shownKnown=false;double maxPollGapMs=0,maxFenceAgeMs=0;unsigned shedPairs=0,deadlineMisses=0,failedPhases=0;
    std::vector<double> intervals;
    double realAge=0;unsigned realDueMisses=0;
    double productionMs=0;unsigned productionSamples=0,watchdogFlushes=0;
    double p95(unsigned percentile=95){
        if(intervals.empty())return -1;
        std::sort(intervals.begin(),intervals.end());
        return intervals[(intervals.size()*percentile-1)/100];
    }
    double presentMs=0,copyMs=0,ageMs=0,gpuWaitMs=0,bufferStallMs=0;
    unsigned firstGenerated=0,secondGenerated=0,thirdGenerated=0,mutexMisses=0,producerMutexMisses=0;
    double mutexMs=0,producerMutexMs=0;
    bool blocking=false;
};
struct SharedPair {
    com_ptr<ID3D11Texture2D> write,read;
    com_ptr<IDXGIKeyedMutex> writer,reader;
    UINT w=0,h=0,planes=2;
    SharedPair()=default;
    SharedPair(Gpu const& fg,Gpu const& output,UINT width,UINT height,UINT count=2):w(width),h(height),planes(count){
        require(planes>=2&&planes<=3&&h<=D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION/planes,"Invalid shared image layout.");
        D3D11_TEXTURE2D_DESC d{};
        d.Width=w;d.Height=h*planes;d.MipLevels=1;d.ArraySize=1;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
        d.SampleDesc.Count=1;d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_RENDER_TARGET;
        d.MiscFlags=D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX;
        check_hresult(fg.dev->CreateTexture2D(&d,nullptr,write.put()));
        auto resource=write.as<IDXGIResource>();HANDLE handle=nullptr;
        check_hresult(resource->GetSharedHandle(&handle));require(handle!=nullptr,"Missing legacy shared handle.");
        check_hresult(output.dev->OpenSharedResource(handle,__uuidof(ID3D11Texture2D),read.put_void()));
        writer=write.as<IDXGIKeyedMutex>();reader=read.as<IDXGIKeyedMutex>();
    }
};
static bool acquire_pair(IDXGIKeyedMutex* mutex,UINT64 key,DWORD timeout=0){
    HRESULT hr=mutex->AcquireSync(key,timeout);
    if(hr==WAIT_TIMEOUT)return false;
    if(hr!=S_OK)throw std::runtime_error("Shared output keyed-mutex acquisition failed or abandoned.");
    return true;
}
// A private output image is reusable only after its own event has completed.
struct DeliveryOutputBuffer{
    com_ptr<ID3D11Texture2D> image;
    com_ptr<ID3D11UnorderedAccessView> write;
    com_ptr<ID3D11Query> fence;
    UINT w=0,h=0,planes=2;
    bool pending=false;
    Clock::time_point submitted{};
    void init(Gpu const& g){
        D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT,0};
        check_hresult(g.dev->CreateQuery(&qd,fence.put()));
    }
    void prepare(Gpu const& g,UINT width,UINT height,UINT count=2){
        require(!pending,"Attempt to reuse a pending output texture.");
        if(!image||width!=w||height!=h||planes!=count){
            write=nullptr;image=texture(g,width,height*count,DXGI_FORMAT_R8G8B8A8_UNORM,count==1?D3D11_BIND_UNORDERED_ACCESS:0);
            if(count==1)write=uav(g,image.get());w=width;h=height;planes=count;
        }
    }
    bool poll(Gpu const& g){
        if(!pending)return true;
        BOOL completed=FALSE;
        auto hr=g.ctx->GetData(fence.get(),&completed,sizeof(completed),D3D11_ASYNC_GETDATA_DONOTFLUSH);
        check_hresult(hr);
        if(hr==S_OK&&completed)pending=false;
        return !pending;
    }
    void submit(Gpu const& g){
        require(!pending,"Attempt to resubmit a pending output fence.");
        g.ctx->End(fence.get());submitted=Clock::now();pending=true;
    }
};
class FrameDelivery {
    struct Slot{
        // 0 free, 1 producer-owned, 2 published, 3 consumer-owned.
        std::atomic_int state{0};
        SharedPair shared;
        bool locked=false;
        uint64_t source=0,midpoint=0,second=0,epoch=0;
        bool repeat=false,marker=false;
        int64_t halfUs=0;
        Clock::time_point capture{},published{};
    };
    Gpu const& fg;Gpu output;Options opt;
    // Native mode: one immediate context, individual texture lifetimes, no keyed mutex.
    // 0 free, 1 reserved, 2 queued for presentation, 3 GPU copy completion pending.
    struct NativeImage{
        DeliveryOutputBuffer buffer;
        unsigned state=0,phase=0,retries=0;
        uint64_t source=0,id=0,epoch=0;
        bool repeat=false,marker=false;
        com_ptr<ID3D11Query> productionFence;
        bool productionPending=false;
        Clock::time_point productionAt{};
        Clock::time_point capture{},published{},due{},deadline{};
        int64_t step=0;
        // Host bridge to the adapter that owns the monitor.
        com_ptr<ID3D11Texture2D> staging,shown;UINT bw=0,bh=0,sw=0,sh=0;bool copying=false,ready=false,direct=false;
        Clock::time_point copyAt{};
    };
    // Three packets of the largest multiplier; sized once in the constructor.
    std::vector<NativeImage> nativeImages;
    std::array<int,4> reservation{-1,-1,-1,-1};
    bool native=false,nativeBlocking=false;
    Clock::time_point nativeLastAccepted=Clock::now()-1s,nativeMonitorCheck{},nativeBlockedAt{};
    SourceTimeline timeline;
    // When the monitor hangs off another GPU, carry finished images across ourselves
    // and present on that GPU. Leaving it to the compositor displayed about half of them.
    Gpu display;bool bridged=false,capacityHeld=false;UINT lastShownCount=0;bool shownSeen=false;
    // Real frames start in system memory, so they skip the generating GPU and its link.
    com_ptr<ID3D11Texture2D> realInput;UINT realW=0,realH=0;std::unique_ptr<PostProcessor> displayPost;
    void ensure_shown(NativeImage& i,UINT w,UINT h){
        if(i.shown&&i.sw==w&&i.sh==h)return;
        i.shown=nullptr;i.shown=texture(display,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,D3D11_BIND_SHADER_RESOURCE|D3D11_BIND_UNORDERED_ACCESS);i.sw=w;i.sh=h;
    }
    void bridge_begin(NativeImage& i){
        if(!bridged)return;
        ensure_shown(i,i.buffer.w,i.buffer.h);
        if(!i.staging||i.bw!=i.buffer.w||i.bh!=i.buffer.h){
            i.bw=i.buffer.w;i.bh=i.buffer.h;i.staging=nullptr;
            i.staging=texture(fg,i.bw,i.bh,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
        }
        fg.ctx->CopyResource(i.staging.get(),i.buffer.image.get());i.copying=true;i.ready=false;i.copyAt=Clock::now();
    }
    void bridge_poll(){
        if(!bridged)return;
        bool sent=false;
        for(auto& i:nativeImages)if(i.state==2&&i.copying){
            D3D11_MAPPED_SUBRESOURCE map{};auto hr=fg.ctx->Map(i.staging.get(),0,D3D11_MAP_READ,D3D11_MAP_FLAG_DO_NOT_WAIT,&map);
            if(hr==DXGI_ERROR_WAS_STILL_DRAWING)continue;
            check_hresult(hr);
            display.ctx->UpdateSubresource(i.shown.get(),0,nullptr,map.pData,map.RowPitch,0);fg.ctx->Unmap(i.staging.get(),0);
            i.copying=false;i.ready=true;sent=true;
            auto took=ms(Clock::now()-i.copyAt);stats.bridgeMs+=took;++stats.bridged;stats.linkBytes+=uint64_t(i.bw)*i.bh*4;stats.maxBridgeMs=std::max(stats.maxBridgeMs,took);
        }
        if(sent)display.ctx->Flush();
        // Flip-model statistics advance when a frame really reaches a refresh.
        DXGI_FRAME_STATISTICS f{};
        if(swap&&SUCCEEDED(swap->GetFrameStatistics(&f))){
            if(shownSeen&&f.PresentCount!=lastShownCount)++stats.shown;
            lastShownCount=f.PresentCount;shownSeen=true;stats.shownKnown=true;
        }
    }
    VBlank vblank;Clock::time_point vblankCheck{};int64_t lastSubmit=0;
    unsigned queuedReals()const{return opt.pacing==0?2u:3u;}
    int64_t nativeRefreshUs=16667,timelineOffset=0;
    std::ofstream nativeTrace;
    unsigned nativeCount()const{unsigned n=0;for(auto const& i:nativeImages)if(i.state)++n;return n;}
    Clock::time_point previousPoll{};
    Clock::time_point lastReturn{};
    Clock::time_point lastFenceFlush{};
    void flush_native(){fg.ctx->Flush();lastFenceFlush=Clock::now();}
    void native_poll(){
        // No pending image can be reused. Successful Present submits its copy;
        // publication and rejected copies already flush, with a bounded watchdog.
        auto tick=Clock::now();
        if(previousPoll!=Clock::time_point{})stats.maxPollGapMs=std::max(stats.maxPollGapMs,ms(tick-previousPoll));
        previousPoll=tick;
        bool oldPending=false;
        for(auto& i:nativeImages)if(i.state==2||i.state==3){
            if(i.productionPending){
                BOOL complete=FALSE;auto hr=fg.ctx->GetData(i.productionFence.get(),&complete,sizeof(complete),D3D11_ASYNC_GETDATA_DONOTFLUSH);
                check_hresult(hr);
                if(hr==S_OK&&complete){stats.productionMs+=ms(Clock::now()-i.productionAt);++stats.productionSamples;i.productionPending=false;}
                else if(tick-i.productionAt>std::chrono::microseconds(2*nativeRefreshUs))oldPending=true;
            }
            if(i.buffer.pending){
                if(i.buffer.poll(fg)){
                    double age=ms(Clock::now()-i.buffer.submitted);
                    stats.maxFenceAgeMs=std::max(stats.maxFenceAgeMs,age);stats.gpuWaitMs+=age;++stats.gpuWaits;
                }else if(tick-i.buffer.submitted>std::chrono::microseconds(2*nativeRefreshUs))oldPending=true;
            }
            if(i.state==3&&!i.productionPending&&!i.buffer.pending)i.state=0;
        }
        // A long-lived event can reflect driver submission batching or GPU scheduling.
        // Bound explicit recovery flushes instead of flushing every polling iteration.
        if(oldPending&&tick-lastFenceFlush>std::chrono::microseconds(2*nativeRefreshUs)){flush_native();++stats.watchdogFlushes;}
    }
    void native_retire(NativeImage& i){
        // End is issued immediately after the last texture read/write, BEFORE Present.
        // On skipped frames it follows the producer copy already queued on this context.
        // Skipped images have no additional reader; their production event is enough.
        // Accepted or rejected copies retain their independent retirement event.
        i.state=3;
        if(!i.buffer.pending&&!i.productionPending)i.state=0;
    }
    void native_clear(){
        for(auto& i:nativeImages)if(i.state==2){if(i.phase)++stats.stale;else ++stats.abandoned;native_retire(i);}
    }
    void native_tick(){
        native_poll();bridge_poll();auto now=Clock::now();
        if(now>=nativeMonitorCheck){
            DXGI_SWAP_CHAIN_DESC desc{};if(SUCCEEDED(swap->GetDesc(&desc))){
                MONITORINFOEXW info{};info.cbSize=sizeof(info);DEVMODEW mode{};mode.dmSize=sizeof(mode);
                if(GetMonitorInfoW(MonitorFromWindow(desc.OutputWindow,MONITOR_DEFAULTTONEAREST),reinterpret_cast<MONITORINFO*>(&info))&&EnumDisplaySettingsW(info.szDevice,ENUM_CURRENT_SETTINGS,&mode)&&mode.dmDisplayFrequency>1){
                    refreshHz=mode.dmDisplayFrequency;nativeRefreshUs=1000000/mode.dmDisplayFrequency;
                }
            }
            nativeMonitorCheck=now+1s;
        }
        if(now>=vblankCheck){vblank=(opt.vsync&&!opt.fastLegacy&&!opt.queuedPresent&&!bridged)?vblankSource():VBlank{};vblankCheck=now+200ms;}
        if(!visible){native_clear();return;}
        NativeImage* selected=nullptr;
        for(auto& i:nativeImages)if(i.state==2&&(!selected||i.source<selected->source||(i.source==selected->source&&native_order(i.phase)<native_order(selected->phase))))selected=&i;
        if(!selected)return;
        auto& i=*selected;bool real=i.phase==0;
        if(i.epoch!=epoch.load()){if(real)++stats.abandoned;else ++stats.stale;native_retire(i);return;}
        bool newer=false;for(auto const& q:nativeImages)if(q.state==2&&q.source>i.source)newer=true;
        bool sync=opt.vsync&&!opt.fastLegacy;
        // Allow bounded wake-up jitter without pushing every later slot back.
        auto spacing=std::chrono::microseconds(native_spacing_us(nativeRefreshUs,sync));
        auto due=std::max(i.due,nativeLastAccepted+spacing);
        // Composed mode: an image goes to the refresh nearest its due time.
        bool composed=vblank.period>0;
        if(composed)due=i.due-std::chrono::microseconds(vblank.period/2);
        // Compare with the usable slot, but never displace the associated real frame.
        auto late=std::chrono::duration_cast<std::chrono::microseconds>(now-(composed?i.due:due)).count();
        bool realDue=false;
        if(!real)for(auto const& q:nativeImages)
            if(q.state==2&&!q.phase&&q.source==i.source&&now>=q.due+std::chrono::microseconds(nativeRefreshUs/2))realDue=true;
        if(!real&&(now>=i.deadline||realDue||phase_expired(late,i.step,newer))){
            ++stats.stale;++stats.deadlineMisses;if(realDue)++stats.realDueMisses;
            native_retire(i);return;
        }
        if(now<due)return;
        if(composed&&!refresh_slot_open(std::chrono::duration_cast<std::chrono::microseconds>(now.time_since_epoch()).count(),vblank.at,vblank.period,lastSubmit))return;
        if(i.buffer.pending){
            // Only an earlier rejected copy blocks retry. Production and the next copy
            // share one ordered immediate context; CPU waiting for production is unnecessary.
            // Retire an expired real only if a newer real can replace it.
            if(real&&newer&&now>=i.deadline){++stats.abandoned;native_retire(i);}
            return;
        }
        if(bridged&&!i.ready){if(real&&newer&&now>=i.deadline){++stats.abandoned;native_retire(i);}return;}
        // A waitable signal is one present credit. Keep it if nothing is submitted.
        if(capacity&&!capacityHeld)capacityHeld=WaitForSingleObject(capacity,0)==WAIT_OBJECT_0;
        bool ready=!capacity||capacityHeld;
        if(!ready&&now<i.deadline)return;
        if(!ready&&!real){++stats.capacitySkips;native_retire(i);return;}
        if(i.buffer.w!=swapW||i.buffer.h!=swapH){
            (bridged?display:fg).ctx->ClearState();check_hresult(swap->ResizeBuffers(0,i.buffer.w,i.buffer.h,DXGI_FORMAT_UNKNOWN,flags));swapW=i.buffer.w;swapH=i.buffer.h;
        }
        auto copyStart=Clock::now();
        {com_ptr<ID3D11Texture2D> back;check_hresult(swap->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()));
            if(bridged)display.ctx->CopyResource(back.get(),i.shown.get());else fg.ctx->CopyResource(back.get(),i.buffer.image.get());}
        // The event tracks the texture copy, not the entire packet or a subsequent Present.
        // Real retries re-copy the image and keep it queued until accepted/abandoned.
        if(!bridged)i.buffer.submit(fg);
        stats.copyMs+=ms(Clock::now()-copyStart);
        auto before=Clock::now();auto qb=qpc();++stats.attempts;
        presentStarted=monotonic_us();
        auto hr=swap->Present(sync&&!composed?1u:0u,nativeBlocking?0:DXGI_PRESENT_DO_NOT_WAIT);
        presentStarted=0;auto qe=qpc();{auto spent=ms(Clock::now()-before);stats.presentMs+=spent;stats.maxPresentMs=std::max(stats.maxPresentMs,spent);}
        auto id=i.retries?allocate_id():i.id;
        if(nativeTrace.is_open()&&id<=1000000){nativeTrace<<GetCurrentProcessId()<<','<<id<<','<<i.source<<','<<(real?(i.repeat?"repeat":"real"):"midpoint")<<','<<qb<<','<<qe<<','<<(hr==S_OK?1:0)<<','<<static_cast<long>(hr)<<','<<(i.marker?1:0)<<'\n';}
        if(!nativeBlocking&&(hr==DXGI_ERROR_INVALID_CALL||hr==DXGI_ERROR_UNSUPPORTED||hr==E_INVALIDARG)){nativeBlocking=true;std::cout<<"FERMI NATIVE: driver requires blocking Present."<<std::endl;}
        else if(FAILED(hr)&&hr!=DXGI_ERROR_WAS_STILL_DRAWING)check_hresult(hr);
        if(hr==S_OK){
            capacityHeld=false;
            auto returned=Clock::now();
            lastSubmit=std::chrono::duration_cast<std::chrono::microseconds>(before.time_since_epoch()).count();
            if(lastReturn!=Clock::time_point{}&&stats.intervals.size()<4096)
                stats.intervals.push_back(ms(returned-lastReturn));
            lastReturn=returned;
            // Space accepted submissions even after a driver stall; the waitable chain
            // remains the final capacity gate.
            nativeLastAccepted=sync&&nativeBlocking?before:returned;++stats.accepted;
            if(real){++stats.real;stats.realAge+=ms(returned-i.capture);}else{++stats.midpoints;if(i.phase==1)++stats.firstGenerated;else if(i.phase==2)++stats.secondGenerated;else ++stats.thirdGenerated;}
            // Keep the absolute deadlines assigned at publication. The spacing
            // guard above still prevents back-to-back presents after a stall.
            native_retire(i);
        }else{
            // A rejected Present need not submit queued copy/retirement work.
            flush_native();++stats.rejected;
            if(real){++stats.realRejected;++i.retries;if(now<i.deadline){++stats.retries;i.due=Clock::now()+2ms;}else{++stats.abandoned;native_retire(i);}}
            // The display queue was full. Try again until this phase really is late.
            else if(now<i.deadline){++i.retries;++stats.midRetries;i.due=Clock::now()+2ms;}
            else {++stats.failedPhases;native_retire(i);}
        }
        stats.blocking=nativeBlocking;
    }
    std::array<Slot,2> slots;
    struct Packet{
        bool active=false,repeat=false,marker=false;
        uint64_t source=0,epoch=0;
        UINT w=0,h=0,planes=2,count=0,cursor=0,retries=0;
        std::array<uint64_t,3> ids{};
        int64_t cadenceUs=0;
        Clock::time_point capture{},published{},due{},deadline{};
    };
    std::array<DeliveryOutputBuffer,2> outputBuffers;
    std::array<Packet,2> packets;
    UINT atlasPlanes=2;
    std::atomic_uint outputPending{0},refreshHz{60};
    com_ptr<IDXGISwapChain> swap;
    UINT flags=0,swapW=0,swapH=0;
    HANDLE capacity=nullptr; // borrowed, stays alive until shutdown
    std::atomic_uint64_t ids{0},epoch{0};
    std::atomic_int64_t presentStarted{0};
    std::atomic_bool visible{true},done{true};
    std::mutex mutex;
    DeliveryStats stats;
    std::exception_ptr failure;
    std::jthread worker;
    bool stopping(std::stop_token token)const{return token.stop_requested();}
    static int64_t qpc(){LARGE_INTEGER t{};QueryPerformanceCounter(&t);return t.QuadPart;}
    static int64_t monotonic_us(){return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count();}
    void merge(DeliveryStats const& x){
        std::lock_guard lock(mutex);
        stats.accepted+=x.accepted;stats.midpoints+=x.midpoints;stats.real+=x.real;stats.rejected+=x.rejected;
        stats.attempts+=x.attempts;stats.abandoned+=x.abandoned;stats.realRejected+=x.realRejected;stats.retries+=x.retries;
        stats.stale+=x.stale;stats.pairs+=x.pairs;stats.gpuWaits+=x.gpuWaits;
        stats.firstGenerated+=x.firstGenerated;stats.secondGenerated+=x.secondGenerated;stats.mutexMisses+=x.mutexMisses;stats.mutexMs+=x.mutexMs;
        stats.capacitySkips+=x.capacitySkips;stats.midRetries+=x.midRetries;stats.bufferStalls+=x.bufferStalls;stats.bufferStallMs+=x.bufferStallMs;
        stats.presentMs+=x.presentMs;stats.copyMs+=x.copyMs;stats.ageMs+=x.ageMs;stats.gpuWaitMs+=x.gpuWaitMs;stats.blocking=x.blocking;
    }
    void run(std::stop_token stop){
        try{
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            std::ofstream trace;
            if(!opt.tracePath.empty()){
                trace.open(std::filesystem::path(opt.tracePath),std::ios::out|std::ios::trunc);
                if(trace.is_open())trace<<"pid,present_id,source_id,kind,qpc_begin,qpc_end,accepted,hresult,marker\n";
            }
            bool blocking=opt.blockingPresent;
            double refreshMs=1000.0/60.0;
            auto lastAccepted=Clock::now()-1s;
            auto nextMonitorCheck=Clock::now();HWND dest=nullptr;
            DXGI_SWAP_CHAIN_DESC chainDesc{};check_hresult(swap->GetDesc(&chainDesc));dest=chainDesc.OutputWindow;
            std::optional<Clock::time_point> blockedAt;
            while(!stopping(stop)){
                DeliveryStats stat;stat.blocking=blocking;
                if(Clock::now()>=nextMonitorCheck){
                    auto monitor=MonitorFromWindow(dest,MONITOR_DEFAULTTONEAREST);
                    MONITORINFOEXW info{};info.cbSize=sizeof(info);DEVMODEW mode{};mode.dmSize=sizeof(mode);
                    if(GetMonitorInfoW(monitor,reinterpret_cast<MONITORINFO*>(&info))&&EnumDisplaySettingsW(info.szDevice,ENUM_CURRENT_SETTINGS,&mode)&&mode.dmDisplayFrequency>1){
                        refreshHz=mode.dmDisplayFrequency;refreshMs=1000.0/mode.dmDisplayFrequency;
                    }
                    nextMonitorCheck=Clock::now()+1s;
                }
                unsigned pending=0;int freeBuffer=-1;
                for(int i=0;i<static_cast<int>(outputBuffers.size());++i){
                    auto& b=outputBuffers[i];
                    if(b.pending){if(b.poll(output)){stat.gpuWaitMs+=ms(Clock::now()-b.submitted);++stat.gpuWaits;}else ++pending;}
                    if(!b.pending&&!packets[i].active&&freeBuffer<0)freeBuffer=i;
                }
                outputPending=pending;
                int selected=-1;
                for(int i=0;i<static_cast<int>(slots.size());++i)
                    if(slots[i].state.load(std::memory_order_acquire)==2&&(selected<0||slots[i].source<slots[selected].source))selected=i;
                // Prefetch one complete atlas into a free private texture even while another
                // packet is waiting for its next per-frame deadline.
                bool frameDue=false;
                for(auto const& packet:packets)if(packet.active){
                    auto refreshGap=std::chrono::microseconds(opt.vsync&&!opt.fastLegacy?static_cast<int64_t>(refreshMs*1000.0):1000);
                    if(Clock::now()+2ms>=std::max(packet.due,lastAccepted+refreshGap))frameDue=true;
                }
                if(freeBuffer>=0&&selected>=0&&!frameDue){
                    auto& slot=slots[selected];
                    auto mutexStart=Clock::now();
                    bool acquired=acquire_pair(slot.shared.reader.get(),1);stat.mutexMs+=ms(Clock::now()-mutexStart);
                    if(!acquired)++stat.mutexMisses;
                    if(acquired){
                        slot.state.store(3,std::memory_order_release);
                        auto& packet=packets[freeBuffer];auto& b=outputBuffers[freeBuffer];packet=Packet{};
                        packet.source=slot.source;packet.epoch=slot.epoch;packet.w=slot.shared.w;packet.h=slot.shared.h;packet.planes=slot.shared.planes;
                        packet.repeat=slot.repeat;packet.marker=slot.marker;packet.capture=slot.capture;packet.published=slot.published;packet.cadenceUs=2*slot.halfUs;
                        if(slot.midpoint)packet.ids[packet.count++]=slot.midpoint;
                        if(slot.second)packet.ids[packet.count++]=slot.second;
                        packet.ids[packet.count++]=allocate_id();
                        b.prepare(output,packet.w,packet.h,packet.planes);
                        output.ctx->CopyResource(b.image.get(),slot.shared.read.get());output.ctx->Flush();
                        check_hresult(slot.shared.reader->ReleaseSync(0));slot.state.store(0,std::memory_order_release);
                        packet.active=true;packet.due=Clock::now();packet.deadline=packet.published+std::chrono::microseconds(std::max<int64_t>(100000,packet.cadenceUs*2));
                        ++stat.pairs;stat.ageMs+=ms(Clock::now()-packet.capture);
                    }
                }
                if(freeBuffer<0&&selected>=0){if(!blockedAt)blockedAt=Clock::now();}
                else if(blockedAt){++stat.bufferStalls;stat.bufferStallMs+=ms(Clock::now()-*blockedAt);blockedAt.reset();}
                // Exactly one chronological packet can submit frames; a newer packet can
                // be GPU-prepared but never presented ahead of an older real image.
                int active=-1;
                for(int i=0;i<static_cast<int>(packets.size());++i)
                    if(packets[i].active&&(active<0||packets[i].source<packets[active].source))active=i;
                if(active>=0){
                    auto& p=packets[active];auto& b=outputBuffers[active];auto now=Clock::now();
                    bool valid=visible.load()&&epoch.load()==p.epoch;
                    bool real=p.cursor+1==p.count;
                    bool newer=false;
                    for(auto const& slot:slots)if(slot.state.load(std::memory_order_acquire)==2&&slot.source>p.source)newer=true;
                    for(auto const& other:packets)if(other.active&&other.source>p.source)newer=true;
                    auto retire=[&](){p.active=false;b.submit(output);output.ctx->Flush();};
                    if(!valid){stat.stale+=p.count-p.cursor-1;++stat.abandoned;retire();}
                    else{
                        if(p.w!=swapW||p.h!=swapH){
                            // Resize is a single-owner operation; no backbuffer reference survives a call.
                            output.ctx->ClearState();check_hresult(swap->ResizeBuffers(0,p.w,p.h,DXGI_FORMAT_UNKNOWN,flags));swapW=p.w;swapH=p.h;
                        }
                        int64_t refreshUs=static_cast<int64_t>(refreshMs*1000.0);
                        int64_t step=frame_step_us(p.cadenceUs,p.count,refreshUs,opt.vsync&&!opt.fastLegacy);
                        auto gap=std::chrono::microseconds(p.cursor==0&&!newer?step:(opt.vsync&&!opt.fastLegacy?refreshUs:1000));
                        auto due=std::max(p.due,lastAccepted+gap);
                        // Drop only optional images if an older packet has missed its
                        // time budget and newer work exists. A real frame always gets a chance.
                        if(!real&&newer&&now>=p.deadline){++stat.stale;++p.cursor;p.retries=0;p.due=now;}
                        else if(now>=due){
                            bool capacityReady=!capacity||WaitForSingleObject(capacity,0)==WAIT_OBJECT_0;
                            bool expired=now>=p.deadline;
                            if(capacityReady||(real&&expired)){
                                auto beforeCopy=Clock::now();com_ptr<ID3D11Texture2D> back;
                                check_hresult(swap->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()));
                                UINT plane=real?p.planes-1:p.cursor;
                                D3D11_BOX box{0,plane*p.h,0,p.w,(plane+1)*p.h,1};
                                output.ctx->CopySubresourceRegion(back.get(),0,0,0,0,b.image.get(),0,&box);
                                auto before=Clock::now();stat.copyMs+=ms(before-beforeCopy);++stat.attempts;
                                auto id=p.retries?allocate_id():p.ids[p.cursor];
                                auto qb=qpc();presentStarted=monotonic_us();
                                HRESULT hr=swap->Present(opt.vsync&&!opt.fastLegacy?1u:0u,blocking?0:DXGI_PRESENT_DO_NOT_WAIT);
                                presentStarted=0;auto qe=qpc();stat.presentMs+=ms(Clock::now()-before);
                                if(trace.is_open()&&id<=1000000){trace<<GetCurrentProcessId()<<','<<id<<','<<p.source<<','<<(real?(p.repeat?"repeat":"real"):"midpoint")<<','<<qb<<','<<qe<<','<<(hr==S_OK?1:0)<<','<<static_cast<long>(hr)<<','<<(p.marker?1:0)<<'\n';trace.flush();}
                                if(!blocking&&(hr==DXGI_ERROR_INVALID_CALL||hr==DXGI_ERROR_UNSUPPORTED||hr==E_INVALIDARG)){blocking=true;std::cout<<"DELIVERY: blocking compatibility fallback."<<std::endl;}
                                else if(FAILED(hr)&&hr!=DXGI_ERROR_WAS_STILL_DRAWING)check_hresult(hr);
                                if(hr==S_OK){
                                    ++stat.accepted;lastAccepted=Clock::now();
                                    if(real){++stat.real;retire();}
                                    else{++stat.midpoints;if(p.cursor==0)++stat.firstGenerated;else ++stat.secondGenerated;++p.cursor;p.retries=0;p.due=lastAccepted+std::chrono::microseconds(step);}
                                }else{
                                    ++stat.rejected;
                                    if(real){
                                        ++stat.realRejected;++p.retries;
                                        if(p.retries>=3||expired){++stat.abandoned;retire();}
                                        else{++stat.retries;p.due=Clock::now()+2ms;}
                                    }else{++p.cursor;p.retries=0;p.due=Clock::now();}
                                }
                            }else if(!real&&expired){++stat.capacitySkips;++p.cursor;p.retries=0;p.due=now;}
                        }
                    }
                }
                stat.blocking=blocking;
                if(stat.attempts||stat.pairs||stat.gpuWaits||stat.stale||stat.abandoned||stat.capacitySkips||stat.bufferStalls||stat.mutexMisses)merge(stat);
                std::this_thread::sleep_for(1ms);
            }
        }catch(...){std::lock_guard lock(mutex);failure=std::current_exception();}
        done=true;
    }
public:
    VBlank (*vblankSource)()=compositor_vblank;
    bool composed()const{return vblank.period>0;}
    void bridge_to(Gpu other){require(native,"The display bridge needs native delivery.");display=std::move(other);bridged=true;}
    bool is_bridged()const{return bridged;}
    double refresh_ms()const{return vblank.period/1000.0;}
    FrameDelivery(Gpu const& producer,Gpu consumer,Options const& o,UINT w,UINT h):fg(producer),output(std::move(consumer)),opt(o),swapW(w),swapH(h){
        atlasPlanes=multiplier_planes(o.multiplier);
        native=o.fermiNative;nativeBlocking=o.blockingPresent;
        timeline.decay=o.pacing==0?12:o.pacing==1?32:64;
        require(native||atlasPlanes<=3,"4x requires Fermi Native delivery.");
        if(native){
            nativeImages=std::vector<NativeImage>(atlasPlanes==4?16:12);
            budget_guard(fg,UINT64(w)*h*4*nativeImages.size());
            for(auto& i:nativeImages){i.buffer.init(fg);D3D11_QUERY_DESC q{D3D11_QUERY_EVENT,0};check_hresult(fg.dev->CreateQuery(&q,i.productionFence.put()));}
            stats.blocking=nativeBlocking;return;
        }
        budget_guard(fg,UINT64(w)*h*4*atlasPlanes*4);
        for(auto& buffer:outputBuffers)buffer.init(output);
        for(auto& s:slots)s.shared=SharedPair(fg,output,w,h,atlasPlanes);
        // Preflight actual keyed handoff in both directions, not just OpenSharedResource.
        for(auto& s:slots){
            require(acquire_pair(s.shared.writer.get(),0,1000),"Initial shared writer unavailable.");
            check_hresult(s.shared.writer->ReleaseSync(1));
            require(acquire_pair(s.shared.reader.get(),1,1000),"Initial shared reader unavailable.");
            check_hresult(s.shared.reader->ReleaseSync(0));
        }
        stats.blocking=o.blockingPresent;
    }
    ~FrameDelivery(){shutdown();}
    Gpu const& output_gpu()const{return output;}
    uint64_t allocate_id(){return ++ids;}
    double inflight_ms()const{auto t=presentStarted.load();return t?double(std::max<int64_t>(0,monotonic_us()-t))/1000.0:0.0;}
    bool is_native()const{return native;}
    void tick(){if(native)native_tick();}
    unsigned pending_output()const{if(native){unsigned n=0;for(auto const& i:nativeImages)if(i.buffer.pending||i.productionPending)++n;return n;}return outputPending.load();}
    double allocated_mib()const{
        if(!native)return -1;
        uint64_t bytes=0;for(auto const& i:nativeImages)if(i.buffer.image)bytes+=UINT64(i.buffer.w)*i.buffer.h*4;
        return double(bytes)/1048576.0;
    }
    void memory_resources(std::vector<com_ptr<IDXGIResource>>& out)const{
        if(native)for(auto const& i:nativeImages)if(i.buffer.image)out.push_back(i.buffer.image.as<IDXGIResource>());
        // Shared textures are owned by two threads; do not read mutable slots from here.
    }
    bool overdue_real()const{
        if(native)for(auto const& i:nativeImages)
            if(i.state==2&&!i.phase&&i.due+std::chrono::microseconds(nativeRefreshUs/2)<=Clock::now())return true;
        return false;
    }
    unsigned fit_phases(unsigned count,double)const{
        if(!native||count<2)return count;
        auto now=Clock::now();
        auto limit=std::chrono::microseconds(2*nativeRefreshUs);
        // The refresh budget already limits the count. Only a stuck output overrides it.
        for(auto const& i:nativeImages)if(i.state&&i.buffer.pending&&now-i.buffer.submitted>limit)return 1;
        return count;
    }
    void trim_reservation(unsigned count){
        if(!native)return;
        for(UINT n=count-1;n+1<atlasPlanes;++n)if(reservation[n]>=0){
            nativeImages[reservation[n]].state=0;
            reservation[n]=-1;
        }
    }
    unsigned refresh_hz()const{return refreshHz.load();}
    UINT planes()const{return atlasPlanes;}
    unsigned busy_slots()const{if(native)return nativeCount();unsigned n=0;for(auto const& s:slots)if(s.state.load()!=0)++n;return n;}
    void start(com_ptr<IDXGISwapChain> chain,UINT f,HANDLE c){swap=std::move(chain);flags=f;capacity=c;
        if(native){
            if(!opt.tracePath.empty()){nativeTrace.open(std::filesystem::path(opt.tracePath),std::ios::out|std::ios::trunc);if(nativeTrace.is_open())nativeTrace<<"pid,present_id,source_id,kind,qpc_begin,qpc_end,accepted,hresult,marker\n";}
            return;
        }
        done=false;worker=std::jthread([this](std::stop_token token){run(token);});}
    int reserve(unsigned wanted=4,bool automatic=false){
        if(native){
            unsigned queuedReal=0,free=0;
            for(auto const& i:nativeImages){if(i.state==2&&i.phase==0)++queuedReal;if(!i.state)++free;}
            wanted=std::min(wanted,atlasPlanes);
            unsigned count=native_admit(wanted,free,automatic);
            if(queuedReal>=queuedReals()||!count){
                if(nativeBlockedAt==Clock::time_point{})nativeBlockedAt=Clock::now();return -1;
            }
            if(nativeBlockedAt!=Clock::time_point{}){++stats.bufferStalls;stats.bufferStallMs+=ms(Clock::now()-nativeBlockedAt);nativeBlockedAt={};}
            if(count<wanted)++stats.shedPairs;
            reservation.fill(-1);unsigned n=0;
            for(int i=0;i<static_cast<int>(nativeImages.size())&&n<count;++i)if(!nativeImages[i].state){
                nativeImages[i].state=1;
                reservation[n==count-1?atlasPlanes-1:n]=i;
                ++n;
            }
            return 0;
        }
        for(int i=0;i<static_cast<int>(slots.size());++i){int free=0;if(slots[i].state.compare_exchange_strong(free,1))return i;}
        return -1;
    }
    unsigned admitted(unsigned requested)const{
        if(!native)return requested;
        unsigned n=0;for(int index:reservation)if(index>=0)++n;
        return n;
    }
    bool prepare(int i,UINT w,UINT h){
        if(native){
            UINT64 needed=0;for(int index:reservation)if(index>=0){auto const& b=nativeImages[index].buffer;if(!b.image||b.w!=w||b.h!=h)needed+=UINT64(w)*h*4;}
            if(needed)budget_guard(fg,needed);
            for(int index:reservation)if(index>=0)nativeImages[index].buffer.prepare(fg,w,h,1);
            return true;
        }
        auto& s=slots[i];
        if(s.shared.w!=w||s.shared.h!=h)s.shared=SharedPair(fg,output,w,h,atlasPlanes);
        auto before=Clock::now();s.locked=acquire_pair(s.shared.writer.get(),0);
        {std::lock_guard lock(mutex);stats.producerMutexMs+=ms(Clock::now()-before);if(!s.locked)++stats.producerMutexMisses;}
        return s.locked;
    }
    void cancel(int i){if(native){for(int index:reservation)if(index>=0)nativeImages[index].state=0;reservation.fill(-1);return;}auto& s=slots[i];if(s.locked){check_hresult(s.shared.writer->ReleaseSync(0));s.locked=false;}s.state.store(0,std::memory_order_release);}
    DeliveryOutputBuffer* direct_target(UINT plane){
        if(!native||plane>=atlasPlanes||reservation[plane]<0)return nullptr;
        return &nativeImages[reservation[plane]].buffer;
    }
    void copy_image(int i,ID3D11Texture2D* image,UINT plane){
        if(native){require(plane<atlasPlanes&&reservation[plane]>=0,"Invalid native reservation.");fg.ctx->CopyResource(nativeImages[reservation[plane]].buffer.image.get(),image);return;}
        auto& s=slots[i];require(s.locked&&plane<s.shared.planes,"Output slot or plane invalid.");
        fg.ctx->CopySubresourceRegion(s.shared.write.get(),0,0,plane*s.shared.h,0,image,0,nullptr);
    }
    // Put the real image on the display GPU without crossing the generating GPU's link.
    // The same scaling and sharpening keeps it identical in treatment to generated images.
    bool real_direct(const uint8_t* bgra,UINT w,UINT h,UINT ow,UINT oh,bool sharpen){
        if(!native||!bridged||reservation[atlasPlanes-1]<0)return false;
        auto& i=nativeImages[reservation[atlasPlanes-1]];
        if(!realInput||realW!=w||realH!=h){realInput=nullptr;realInput=texture(display,w,h,DXGI_FORMAT_B8G8R8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);realW=w;realH=h;}
        if(!displayPost)displayPost=std::make_unique<PostProcessor>(display);
        ensure_shown(i,ow,oh);display.ctx->UpdateSubresource(realInput.get(),0,nullptr,bgra,w*4,0);
        auto write=uav(display,i.shown.get());displayPost->apply(realInput.get(),ow,oh,sharpen,i.shown.get(),write.get());
        display.ctx->Flush();i.direct=true;return true;
    }
    void publish(int i,uint64_t source,uint64_t midpoint,uint64_t second,bool repeat,bool marker,int64_t half,Clock::time_point capture,uint64_t third=0){
        if(native){
            auto now=Clock::now();unsigned count=1+(midpoint?1:0)+(second?1:0)+(third?1:0);
            using us=std::chrono::microseconds;
            // Phases follow source time; VSync resolves slots shorter than a refresh.
            int64_t step=std::max<int64_t>(half*2/count,nativeRefreshUs*9/10);
            auto stamp=[](Clock::time_point t){return std::chrono::duration_cast<us>(t.time_since_epoch()).count();};
            auto anchorUs=timeline.anchor(stamp(capture),stamp(now),half*2,nativeRefreshUs,count==1?timelineOffset:0);
            auto anchor=Clock::time_point(std::chrono::duration_cast<Clock::duration>(us(anchorUs)));
            // A lone real frame keeps the offset it would have after generated phases.
            auto tail=anchor+us(step*(count-1));
            if(count>1)timelineOffset=step*(count-1);else if(half*2<=nativeRefreshUs*11/10)timelineOffset=0;
            timeline.tail=stamp(tail);
            auto slack=us(opt.pacing==0?nativeRefreshUs:opt.pacing==1?nativeRefreshUs*2:nativeRefreshUs*3);
            for(UINT plane=0;plane<atlasPlanes;++plane){
                bool real=plane==atlasPlanes-1;
                uint64_t id=real?allocate_id():(plane==0?midpoint:plane==1?second:third);
                if(reservation[plane]<0){require(!id,"Missing reserved phase.");continue;}
                auto& img=nativeImages[reservation[plane]];
                if(!id){img.state=0;continue;}
                const bool direct=img.direct;img.direct=false;img.copying=false;img.ready=direct;
                require(!img.productionPending&&!img.buffer.pending,"Native image reused before GPU retirement.");img.phase=real?0:plane+1;img.source=source;img.id=id;img.epoch=epoch.load();img.repeat=repeat;img.marker=marker;img.retries=0;
                img.capture=capture;img.published=now;img.step=step;
                img.due=real?tail:anchor+us(step*plane);
                // A phase over half a refresh late is skipped, which also drains any backlog.
                img.deadline=real?tail+slack:img.due+us(vblank.period>0?nativeRefreshUs*5/4:opt.pacing==0?nativeRefreshUs/2:nativeRefreshUs*3/4);
                // Production is measured independently. The immediate context guarantees
                // write -> backbuffer copy ordering without waiting for this event on CPU.
                if(!direct)bridge_begin(img); // before the fence, so retirement covers this reader
                fg.ctx->End(img.productionFence.get());img.productionAt=Clock::now();img.productionPending=true;img.state=2;
            }
            reservation.fill(-1);flush_native();++stats.pairs;stats.ageMs+=ms(now-capture);return;
        }
        auto& s=slots[i];s.source=source;s.midpoint=midpoint;s.second=second;s.repeat=repeat;s.marker=marker;s.halfUs=half;s.capture=capture;s.published=Clock::now();s.epoch=epoch.load();
        fg.ctx->Flush();check_hresult(s.shared.writer->ReleaseSync(1));s.locked=false;s.state.store(2,std::memory_order_release);
    }
    void set_visible(bool v){visible=v;++epoch;if(native&&!v){native_clear();lastReturn={};timeline.reset();timelineOffset=0;}}
    DeliveryStats take_stats(){if(native&&nativeTrace.is_open())nativeTrace.flush();std::lock_guard lock(mutex);auto result=stats;stats=DeliveryStats{};stats.blocking=result.blocking;return result;}
    void check_failure(){std::lock_guard lock(mutex);if(failure)std::rethrow_exception(failure);}
    // Exercises the actual native allocator, publication and retirement without
    // relying on desktop composition or a physical display in CI.
    int test_native_pool(){
        require(native&&atlasPlanes==3,"Native triple diagnostic requires 3x.");
        constexpr UINT w=64,h=32;
        auto input=texture(fg,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0);
        auto read=texture(fg,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
        std::vector<uint8_t> pixels(size_t(w)*h*4);
        for(unsigned round=0;round<4;++round){
            int slot=reserve();require(slot>=0&&prepare(slot,w,h),"Native reservation failed.");
            for(UINT phase=0;phase<3;++phase){
                std::fill(pixels.begin(),pixels.end(),static_cast<uint8_t>(round*17+phase*53));
                fg.ctx->UpdateSubresource(input.get(),0,nullptr,pixels.data(),w*4,0);
                copy_image(slot,input.get(),phase);
            }
            auto mid=allocate_id(),second=allocate_id();publish(slot,round+1,mid,second,false,false,25000,Clock::now());
            unsigned checked=0;
            for(unsigned phase:{1u,2u,0u}){
                NativeImage* found=nullptr;for(auto& img:nativeImages)if(img.state==2&&img.phase==phase)found=&img;
                require(found!=nullptr,"Native phase missing.");
                require(found->productionPending&&!found->buffer.pending,"Production incorrectly blocks ordered backbuffer copy.");
                fg.ctx->CopyResource(read.get(),found->buffer.image.get());
                D3D11_MAPPED_SUBRESOURCE map{};check_hresult(fg.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&map));
                bool match=true;auto expected=static_cast<uint8_t>(round*17+(phase?phase-1:2)*53);
                for(UINT row=0;row<h;++row)for(UINT x=0;x<w*4;++x)if(static_cast<const uint8_t*>(map.pData)[size_t(row)*map.RowPitch+x]!=expected)match=false;
                fg.ctx->Unmap(read.get(),0);require(match,"Native phase payload mismatch.");
                native_retire(*found);++checked;
            }
            require(checked==3,"Native phase count mismatch.");
            auto deadline=Clock::now()+10s;while(nativeCount()&&Clock::now()<deadline){native_poll();std::this_thread::sleep_for(1ms);}
            require(nativeCount()==0,"Native texture fence retirement timed out.");
            require(stats.productionSamples>=(round+1)*3,"Production fence samples were lost.");
        }
        for(unsigned count:{1u,2u}){
            int slot=reserve(count,true);
            require(slot>=0&&admitted(3)==count&&reservation[2]>=0&&reservation[1]<0,"Sparse native reservation failed.");
            require(prepare(slot,w,h),"Sparse prepare failed.");
            if(count==2)copy_image(slot,input.get(),0);
            copy_image(slot,input.get(),2);
            publish(slot,8,count==2?allocate_id():0,0,false,false,25000,Clock::now());
            require(nativeCount()==count,"Sparse publish failed.");
            native_clear();
            auto until=Clock::now()+10s;
            while(nativeCount()&&Clock::now()<until){native_poll();std::this_thread::sleep_for(1ms);}
            require(!nativeCount(),"Sparse pool failed to drain.");
        }
        for(unsigned phases:{1u,2u,3u}){
            int slot=reserve(3,true);require(slot>=0,"Cannot reserve native triple.");
            trim_reservation(phases);
            require(admitted(3)==phases&&nativeCount()==phases&&reservation[2]>=0,"Phase trim changed real slot.");
            require(prepare(slot,w,h),"Trimmed prepare failed.");
            for(UINT j=0;j<phases-1;j++)copy_image(slot,input.get(),j);
            copy_image(slot,input.get(),2);
            publish(slot,9,phases>=2?allocate_id():0,phases==3?allocate_id():0,false,false,25000,Clock::now());
            native_clear();
            auto until=Clock::now()+10s;
            while(nativeCount()&&Clock::now()<until){native_poll();std::this_thread::sleep_for(1ms);}
            require(!nativeCount(),"Trimmed texture retirement failed.");
        }
        // Three real frames maximum, even with spare physical buffers.
        for(unsigned i=0;i<3;++i){int slot=reserve();require(slot>=0&&prepare(slot,w,h),"Native queue reservation failed.");copy_image(slot,input.get(),2);publish(slot,10+i,0,0,false,false,25000,Clock::now());}
        require(reserve()<0,"Native admission exceeded three queued real frames.");native_clear();
        auto deadline=Clock::now()+10s;while(nativeCount()&&Clock::now()<deadline){native_poll();std::this_thread::sleep_for(1ms);}
        require(nativeCount()==0,"Native queue cleanup timed out.");
        std::cout<<"FERMI NATIVE TEST: three independent phases, payloads, query retirement and queue bound verified.\n";return 0;
    }
    // Payloads must survive the trip to a second device, for real and generated planes.
    int test_bridge(){
        require(native&&bridged&&atlasPlanes==3,"Bridge diagnostic requires a bridged 3x pool.");
        constexpr UINT w=70,h=34; // forces a padded row pitch
        auto input=texture(fg,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0);auto read=texture(display,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
        std::vector<uint8_t> pixels(size_t(w)*h*4);
        auto value=[](unsigned round,UINT plane,size_t at){return static_cast<uint8_t>(round*31+plane*67+at*13);};
        for(unsigned round=0;round<4;++round){
            int slot=reserve();require(slot>=0&&prepare(slot,w,h),"Bridge reservation failed.");
            for(UINT plane=0;plane<3;++plane){for(size_t k=0;k<pixels.size();++k)pixels[k]=value(round,plane,k);fg.ctx->UpdateSubresource(input.get(),0,nullptr,pixels.data(),w*4,0);copy_image(slot,input.get(),plane);}
            auto a=allocate_id(),b=allocate_id();publish(slot,round+1,a,b,false,false,16667,Clock::now());
            auto until=Clock::now()+10s;auto waiting=[&]{for(auto& i:nativeImages)if(i.state==2&&!i.ready)return true;return false;};
            while(waiting()&&Clock::now()<until){native_poll();bridge_poll();std::this_thread::sleep_for(1ms);}
            require(!waiting(),"Bridge copy timed out.");unsigned checked=0;
            for(auto& i:nativeImages)if(i.state==2){
                display.ctx->CopyResource(read.get(),i.shown.get());D3D11_MAPPED_SUBRESOURCE m{};check_hresult(display.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
                bool match=true;UINT plane=i.phase?i.phase-1:2;
                for(UINT y=0;y<h;++y)for(UINT x=0;x<w*4;++x)if(static_cast<const uint8_t*>(m.pData)[size_t(y)*m.RowPitch+x]!=value(round,plane,size_t(y)*w*4+x))match=false;
                display.ctx->Unmap(read.get(),0);require(match,"Bridge payload mismatch.");native_retire(i);++checked;
            }
            require(checked==3,"Bridge lost a phase.");
            until=Clock::now()+10s;while(nativeCount()&&Clock::now()<until){native_poll();std::this_thread::sleep_for(1ms);}
            require(!nativeCount(),"Bridge pool failed to drain.");
        }
        std::cout<<"DISPLAY BRIDGE TEST: real and generated payloads verified on a second device.\n";return 0;
    }
    // A direct real image must match one that went through the generating GPU, byte for byte.
    int test_real_direct(){
        constexpr UINT w=70,h=34;std::vector<uint8_t> bgra(size_t(w)*h*4);
        for(size_t k=0;k<bgra.size();++k)bgra[k]=k%4==3?255:static_cast<uint8_t>(k*37+k/280*11);
        auto input=texture(fg,w,h,DXGI_FORMAT_B8G8R8A8_UNORM,D3D11_BIND_SHADER_RESOURCE);fg.ctx->UpdateSubresource(input.get(),0,nullptr,bgra.data(),w*4,0);
        PostProcessor post(fg);
        for(int pass=0;pass<4;++pass){
            const bool sharpen=pass&1;const UINT ow=pass<2?w:105,oh=pass<2?h:51;std::vector<uint8_t> got[2];
            for(int direct=0;direct<2;++direct){
                int slot=reserve(1,true);require(slot>=0&&prepare(slot,ow,oh),"Direct reservation failed.");
                if(direct)require(real_direct(bgra.data(),w,h,ow,oh,sharpen),"Direct real image was refused.");
                else{auto target=direct_target(atlasPlanes-1);post.apply(input.get(),ow,oh,sharpen,target->image.get(),target->write.get());}
                auto linkBefore=stats.linkBytes;publish(slot,uint64_t(pass*2+direct+1),0,0,false,false,16667,Clock::now());
                NativeImage* image=nullptr;for(auto& i:nativeImages)if(i.state==2)image=&i;require(image!=nullptr,"Direct image missing.");
                auto until=Clock::now()+10s;while(!image->ready&&Clock::now()<until){native_poll();bridge_poll();std::this_thread::sleep_for(1ms);}
                require(image->ready&&(stats.linkBytes==linkBefore)==(direct==1),"Real image used the wrong path.");
                auto read=texture(display,ow,oh,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);display.ctx->CopyResource(read.get(),image->shown.get());
                D3D11_MAPPED_SUBRESOURCE m{};check_hresult(display.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&m));
                for(UINT y=0;y<oh;++y){auto row=static_cast<const uint8_t*>(m.pData)+size_t(y)*m.RowPitch;got[direct].insert(got[direct].end(),row,row+ow*4);}
                display.ctx->Unmap(read.get(),0);
                if(direct&&pass==0)for(size_t k=0;k<bgra.size();k+=4)require(got[1][k]==bgra[k+2]&&got[1][k+1]==bgra[k+1]&&got[1][k+2]==bgra[k],"Direct real colors changed.");
                native_retire(*image);until=Clock::now()+10s;while(nativeCount()&&Clock::now()<until){native_poll();std::this_thread::sleep_for(1ms);}require(!nativeCount(),"Direct image failed to drain.");
            }
            require(got[0]==got[1],"Direct real image differs from the round trip.");
        }
        std::cout<<"DIRECT REAL TEST: identical to the round trip at native size, scaled and sharpened, with no link traffic.\n";return 0;
    }
    // 4x: four ordered payloads per packet, two full packets queued at once, clean drain.
    int test_native_quad(){
        require(native&&atlasPlanes==4&&nativeImages.size()==16,"Native quad diagnostic requires 4x.");
        constexpr UINT w=64,h=32;
        auto input=texture(fg,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0);
        auto read=texture(fg,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
        std::vector<uint8_t> pixels(size_t(w)*h*4);
        auto value=[](unsigned round,unsigned packet,unsigned plane){return static_cast<uint8_t>(round*7+packet*70+plane*15+1);};
        for(unsigned round=0;round<4;++round){
            for(unsigned packet=0;packet<3;++packet){
                int slot=reserve(4,true);require(slot>=0&&admitted(4)==4&&prepare(slot,w,h),"Quad reservation failed.");
                for(UINT plane=0;plane<4;++plane){
                    std::fill(pixels.begin(),pixels.end(),value(round,packet,plane));
                    fg.ctx->UpdateSubresource(input.get(),0,nullptr,pixels.data(),w*4,0);copy_image(slot,input.get(),plane);
                }
                auto a=allocate_id(),b=allocate_id(),c=allocate_id();
                publish(slot,round*3+packet+1,a,b,false,false,16667,Clock::now(),c);
            }
            require(nativeCount()==12&&reserve(4,true)<0,"Quad queue bound failed.");
            Clock::time_point lastDue{};
            for(unsigned n=0;n<12;++n){
                NativeImage* best=nullptr;
                for(auto& i:nativeImages)if(i.state==2&&(!best||i.source<best->source||(i.source==best->source&&native_order(i.phase)<native_order(best->phase))))best=&i;
                require(best&&best->phase==(n%4==3?0u:n%4+1),"Quad display order failed.");
                require(best->due>=lastDue&&best->deadline>=best->due,"Quad deadlines are not chronological.");lastDue=best->due;
                fg.ctx->CopyResource(read.get(),best->buffer.image.get());
                D3D11_MAPPED_SUBRESOURCE map{};check_hresult(fg.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&map));
                bool match=true;for(UINT y=0;y<h;++y)for(UINT x=0;x<w*4;++x)if(static_cast<const uint8_t*>(map.pData)[size_t(y)*map.RowPitch+x]!=value(round,n/4,n%4))match=false;
                fg.ctx->Unmap(read.get(),0);require(match,"Quad payload mismatch.");native_retire(*best);
            }
            auto until=Clock::now()+10s;while(nativeCount()&&Clock::now()<until){native_poll();std::this_thread::sleep_for(1ms);}
            require(!nativeCount(),"Quad pool failed to drain.");
        }
        for(unsigned phases:{1u,2u,3u,4u}){
            int slot=reserve(4,true);require(slot>=0,"Quad trim reservation failed.");trim_reservation(phases);
            require(admitted(4)==phases&&reservation[3]>=0&&prepare(slot,w,h),"Quad trim changed the real slot.");
            for(UINT j=0;j+1<phases;++j)copy_image(slot,input.get(),j);copy_image(slot,input.get(),3);
            publish(slot,99,phases>1?allocate_id():0,phases>2?allocate_id():0,false,false,16667,Clock::now(),phases>3?allocate_id():0);
            require(nativeCount()==phases,"Quad trimmed publish failed.");native_clear();
            auto until=Clock::now()+10s;while(nativeCount()&&Clock::now()<until){native_poll();std::this_thread::sleep_for(1ms);}
            require(!nativeCount(),"Quad trimmed drain failed.");
        }
        std::cout<<"FERMI NATIVE 4X TEST: ordered payloads, three-packet bound, trimming and retirement verified.\n";return 0;
    }
    void shutdown(){
        if(native){if(nativeTrace.is_open()){nativeTrace.flush();nativeTrace.close();}return;}
        if(!worker.joinable())return;
        worker.request_stop();
        // DXGI can depend on the HWND message thread. Keep pumping during shutdown.
        while(!done.load()){pump();std::this_thread::sleep_for(1ms);}
        worker.join();
    }
};
static int native_test(Gpu const& g){
    Options o;o.fermiNative=true;o.multiplier=3;
    {FrameDelivery delivery(g,g,o,64,32);delivery.test_native_pool();}
    {FrameDelivery delivery(g,g,o,70,34);delivery.bridge_to(make_gpu(nullptr,true));delivery.test_bridge();delivery.test_real_direct();}
    o.multiplier=4;FrameDelivery quad(g,g,o,64,32);return quad.test_native_quad();
}
static int delivery_test(Gpu const& producer,Gpu const& output){
    constexpr UINT w=64,h=32;
    auto input=texture(producer,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0);
    for(UINT planes:{2u,3u}){
    SharedPair shared(producer,output,w,h,planes);
    auto readback=texture(output,w,h*planes,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
    std::vector<uint8_t> pixels(size_t(w)*h*4);
    for(unsigned iteration=0;iteration<8;++iteration){
        require(acquire_pair(shared.writer.get(),0,5000),"Shared writer timed out.");
        for(unsigned part=0;part<planes;++part){
            std::fill(pixels.begin(),pixels.end(),static_cast<uint8_t>(iteration*17+part*53));
            producer.ctx->UpdateSubresource(input.get(),0,nullptr,pixels.data(),w*4,0);
            producer.ctx->CopySubresourceRegion(shared.write.get(),0,0,part*h,0,input.get(),0,nullptr);
        }
        producer.ctx->Flush();check_hresult(shared.writer->ReleaseSync(1));
        require(acquire_pair(shared.reader.get(),1,5000),"Shared reader timed out.");
        output.ctx->CopyResource(readback.get(),shared.read.get());output.ctx->Flush();
        check_hresult(shared.reader->ReleaseSync(0));
        D3D11_MAPPED_SUBRESOURCE mapped{};check_hresult(output.ctx->Map(readback.get(),0,D3D11_MAP_READ,0,&mapped));
        bool match=true;
        for(UINT y=0;y<h*planes;++y)for(UINT x=0;x<w*4;++x)if(static_cast<const uint8_t*>(mapped.pData)[size_t(y)*mapped.RowPitch+x]!=static_cast<uint8_t>(iteration*17+(y/h)*53))match=false;
        output.ctx->Unmap(readback.get(),0);require(match,"Shared pair color/ordering mismatch.");
    }
    }
    std::cout<<"DELIVERY TEST: eight same-adapter keyed handoffs each for two and three image planes verified."<<std::endl;return 0;
}

// WARP-compatible regression of the actual private output-buffer implementation.
// No swap chain or shared keyed resource is required; this is not a display test.
static int output_buffer_test(Gpu const& g){
    constexpr UINT w=64,h=32;
    std::array<DeliveryOutputBuffer,2> buffers;
    for(auto& b:buffers)b.init(g);
    for(UINT planes:{1u,2u,3u,2u}){
    auto read=texture(g,w,h*planes,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
    std::vector<uint8_t> pixels(size_t(w)*h*planes*4);
    for(auto& b:buffers)b.prepare(g,w,h,planes);
    for(unsigned cycle=0;cycle<4;++cycle){
        for(unsigned i=0;i<buffers.size();++i){
            auto& b=buffers[i];require(!b.pending,"Output buffer still pending before new submission.");
            for(UINT plane=0;plane<planes;++plane){
                auto begin=pixels.begin()+size_t(plane)*w*h*4;
                std::fill(begin,begin+size_t(w)*h*4,static_cast<uint8_t>(cycle*31+i*71+plane*23));
            }
            g.ctx->UpdateSubresource(b.image.get(),0,nullptr,pixels.data(),w*4,0);b.submit(g);
            require(b.pending,"Output fence failed to mark buffer pending.");
        }
        // Both may be in flight; only a completed buffer is eligible for reuse.
        require(buffers[0].pending&&buffers[1].pending,"Independent fence state lost.");
        g.ctx->Flush();
        auto deadline=Clock::now()+10s;
        for(unsigned i=0;i<buffers.size();++i){
            auto& b=buffers[i];while(!b.poll(g)&&Clock::now()<deadline)std::this_thread::sleep_for(1ms);
            require(!b.pending,"Output fence timeout.");
            g.ctx->CopyResource(read.get(),b.image.get());
            D3D11_MAPPED_SUBRESOURCE map{};check_hresult(g.ctx->Map(read.get(),0,D3D11_MAP_READ,0,&map));
            bool match=true;
            for(UINT y=0;y<h*planes;++y)for(UINT x=0;x<w*4;++x)
                if(static_cast<const uint8_t*>(map.pData)[size_t(y)*map.RowPitch+x]!=static_cast<uint8_t>(cycle*31+i*71+(y/h)*23))match=false;
            g.ctx->Unmap(read.get(),0);require(match,"Rotating output texture data mismatch.");
        }
    }
    }
    std::cout<<"OUTPUT BUFFER TEST: independent fences, two/three/two-plane reallocation and distinct plane payloads verified.\n";return 0;
}
