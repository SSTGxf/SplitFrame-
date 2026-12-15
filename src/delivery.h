#pragma once
// Included after the D3D11, Options, Clock and window helpers in main.cpp.
struct DeliveryStats {
    unsigned accepted=0,midpoints=0,real=0,rejected=0,attempts=0,abandoned=0,realRejected=0,retries=0,stale=0,pairs=0,gpuWaits=0;
    double presentMs=0,copyMs=0,ageMs=0,gpuWaitMs=0;
    bool blocking=false;
};
struct SharedPair {
    com_ptr<ID3D11Texture2D> write,read;
    com_ptr<IDXGIKeyedMutex> writer,reader;
    UINT w=0,h=0;
    SharedPair()=default;
    SharedPair(Gpu const& fg,Gpu const& output,UINT width,UINT height):w(width),h(height){
        D3D11_TEXTURE2D_DESC d{};
        d.Width=w;d.Height=h*2;d.MipLevels=1;d.ArraySize=1;d.Format=DXGI_FORMAT_R8G8B8A8_UNORM;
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
class FrameDelivery {
    struct Slot{
        // 0 free, 1 producer-owned, 2 published, 3 consumer-owned.
        std::atomic_int state{0};
        SharedPair shared;
        bool locked=false;
        uint64_t source=0,midpoint=0,epoch=0;
        bool repeat=false,marker=false;
        int64_t halfUs=0;
        Clock::time_point capture{},published{};
    };
    Gpu const& fg;Gpu output;Options opt;
    std::array<Slot,2> slots;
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
            com_ptr<ID3D11Texture2D> local;
            UINT localW=0,localH=0;
            D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT,0};com_ptr<ID3D11Query> fence;
            if(FAILED(output.dev->CreateQuery(&qd,fence.put())))fence=nullptr;
            bool fencePending=false,blocking=opt.blockingPresent;
            auto fenceAt=Clock::now();
            while(!stopping(stop)){
                DeliveryStats d;d.blocking=blocking;
                // Do not accumulate an unbounded output GPU command queue even if Present returns early.
                if(fencePending){
                    BOOL completed=FALSE;
                    auto hr=output.ctx->GetData(fence.get(),&completed,sizeof(completed),D3D11_ASYNC_GETDATA_DONOTFLUSH);
                    if(FAILED(hr))check_hresult(hr);
                    if(hr!=S_OK||!completed){std::this_thread::sleep_for(1ms);continue;}
                    d.gpuWaitMs=ms(Clock::now()-fenceAt);d.gpuWaits=1;fencePending=false;
                }
                int selected=-1;
                for(int i=0;i<static_cast<int>(slots.size());++i){
                    if(slots[i].state.load(std::memory_order_acquire)==2&&(selected<0||slots[i].source<slots[selected].source))selected=i;
                }
                if(selected<0){if(d.gpuWaits)merge(d);std::this_thread::sleep_for(1ms);continue;}
                auto& s=slots[selected];
                if(!acquire_pair(s.shared.reader.get(),1)){if(d.gpuWaits)merge(d);std::this_thread::sleep_for(1ms);continue;}
                s.state.store(3,std::memory_order_release);
                // Copy metadata before releasing ownership; the producer can reuse the slot immediately.
                UINT w=s.shared.w,h=s.shared.h;
                auto source=s.source,midpoint=s.midpoint,pairEpoch=s.epoch;
                bool repeat=s.repeat,marker=s.marker;auto half=s.halfUs;auto captured=s.capture;auto published=s.published;
                auto valid=[&](){return visible.load()&&epoch.load()==pairEpoch&&!stop.stop_requested();};
                if(!valid()){
                    check_hresult(s.shared.reader->ReleaseSync(0));s.state.store(0,std::memory_order_release);
                    d.abandoned=1;if(midpoint)d.stale=1;merge(d);continue;
                }
                if(!local||w!=localW||h!=localH){
                    local=texture(output,w,h*2,DXGI_FORMAT_R8G8B8A8_UNORM,0);
                    localW=w;localH=h;
                }
                output.ctx->CopyResource(local.get(),s.shared.read.get());
                output.ctx->Flush();
                check_hresult(s.shared.reader->ReleaseSync(0));s.state.store(0,std::memory_order_release);
                if(w!=swapW||h!=swapH){
                    output.ctx->ClearState();
                    check_hresult(swap->ResizeBuffers(0,w,h,DXGI_FORMAT_UNKNOWN,flags));swapW=w;swapH=h;
                }
                d.pairs=1;d.ageMs=ms(Clock::now()-captured);
                auto attempt=[&](bool mid,uint64_t id)->bool{
                    auto started=Clock::now();
                    com_ptr<ID3D11Texture2D> back;
                    check_hresult(swap->GetBuffer(0,__uuidof(ID3D11Texture2D),back.put_void()));
                    D3D11_BOX box{0,mid?0u:h,0,w,mid?h:2*h,1};
                    output.ctx->CopySubresourceRegion(back.get(),0,0,0,0,local.get(),0,&box);
                    auto before=Clock::now();d.copyMs+=ms(before-started);++d.attempts;
                    auto qb=qpc();
                    UINT sync=opt.vsync&&!opt.fastLegacy?1u:0u;
                    presentStarted=monotonic_us();
                    HRESULT hr=swap->Present(sync,blocking?0:DXGI_PRESENT_DO_NOT_WAIT);
                    presentStarted=0;auto qe=qpc();d.presentMs+=ms(Clock::now()-before);
                    if(trace.is_open()&&id<=1000000){trace<<GetCurrentProcessId()<<','<<id<<','<<source<<','<<(mid?"midpoint":repeat?"repeat":"real")<<','<<qb<<','<<qe<<','<<(hr==S_OK?1:0)<<','<<static_cast<long>(hr)<<','<<(marker?1:0)<<'\n';trace.flush();}
                    if(!blocking&&(hr==DXGI_ERROR_INVALID_CALL||hr==DXGI_ERROR_UNSUPPORTED||hr==E_INVALIDARG)){
                        blocking=true;std::cout<<"DELIVERY: nonblocking Present unsupported, worker uses blocking compatibility."<<std::endl;
                    }else if(FAILED(hr)&&hr!=DXGI_ERROR_WAS_STILL_DRAWING)check_hresult(hr);
                    if(hr==S_OK){++d.accepted;if(mid)++d.midpoints;else ++d.real;return true;}
                    ++d.rejected;if(!mid)++d.realRejected;return false;
                };
                auto capacity_ready=[&](){return !capacity||WaitForSingleObject(capacity,0)==WAIT_OBJECT_0;};
                // A normally queued pair is not stale merely because another is ready.
                // Only drop a midpoint after it has waited a full source cadence (minimum 100 ms)
                // AND a newer pair is queued. Preserve chronology and don't starve FG at steady load.
                bool newer=false;for(auto const& slot:slots)if(slot.state.load(std::memory_order_acquire)==2)newer=true;
                auto start=Clock::now();bool midAccepted=false;
                bool stale=delivery_midpoint_stale(newer,ms(start-published),double(half)/1000.0);
                if(midpoint&&valid()&&!stale&&capacity_ready())midAccepted=attempt(true,midpoint);
                else if(midpoint)++d.stale;
                if(midAccepted){
                    auto due=start+std::chrono::microseconds(half);
                    while(valid()&&Clock::now()<due)std::this_thread::sleep_for(1ms);
                }
                bool realAccepted=false;unsigned count=0;
                auto deadline=Clock::now()+std::chrono::milliseconds(50);
                while(valid()&&Clock::now()<deadline){
                    if(capacity_ready()){
                        if(count++)++d.retries;
                        if(attempt(false,allocate_id())){realAccepted=true;break;}
                    }
                    std::this_thread::sleep_for(2ms);
                }
                // Capacity handle can fail to signal on an older driver; attempt once
                // at the deadline if no real attempt was made, rather than silently dropping it.
                if(!realAccepted&&count==0&&valid())realAccepted=attempt(false,allocate_id());
                if(!realAccepted)++d.abandoned;
                if(fence){output.ctx->End(fence.get());fenceAt=Clock::now();fencePending=true;}
                output.ctx->Flush();d.blocking=blocking;merge(d);
            }
        }catch(...){std::lock_guard lock(mutex);failure=std::current_exception();}
        done=true;
    }
public:
    FrameDelivery(Gpu const& producer,Gpu consumer,Options const& o,UINT w,UINT h):fg(producer),output(std::move(consumer)),opt(o),swapW(w),swapH(h){
        budget_guard(fg,UINT64(w)*h*4*6);
        for(auto& s:slots)s.shared=SharedPair(fg,output,w,h);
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
    unsigned busy_slots()const{unsigned n=0;for(auto const& s:slots)if(s.state.load()!=0)++n;return n;}
    void start(com_ptr<IDXGISwapChain> chain,UINT f,HANDLE c){swap=std::move(chain);flags=f;capacity=c;done=false;worker=std::jthread([this](std::stop_token token){run(token);});}
    int reserve(){
        for(int i=0;i<static_cast<int>(slots.size());++i){int free=0;if(slots[i].state.compare_exchange_strong(free,1))return i;}
        return -1;
    }
    bool prepare(int i,UINT w,UINT h){
        auto& s=slots[i];
        if(s.shared.w!=w||s.shared.h!=h)s.shared=SharedPair(fg,output,w,h);
        s.locked=acquire_pair(s.shared.writer.get(),0);
        return s.locked;
    }
    void cancel(int i){auto& s=slots[i];if(s.locked){check_hresult(s.shared.writer->ReleaseSync(0));s.locked=false;}s.state.store(0,std::memory_order_release);}
    void copy_image(int i,ID3D11Texture2D* image,bool midpoint){
        auto& s=slots[i];require(s.locked,"Output slot not acquired.");
        fg.ctx->CopySubresourceRegion(s.shared.write.get(),0,0,midpoint?0:s.shared.h,0,image,0,nullptr);
    }
    void publish(int i,uint64_t source,uint64_t midpoint,bool repeat,bool marker,int64_t half,Clock::time_point capture){
        auto& s=slots[i];s.source=source;s.midpoint=midpoint;s.repeat=repeat;s.marker=marker;s.halfUs=half;s.capture=capture;s.published=Clock::now();s.epoch=epoch.load();
        fg.ctx->Flush();check_hresult(s.shared.writer->ReleaseSync(1));s.locked=false;s.state.store(2,std::memory_order_release);
    }
    void set_visible(bool v){visible=v;++epoch;}
    DeliveryStats take_stats(){std::lock_guard lock(mutex);auto result=stats;stats=DeliveryStats{};stats.blocking=result.blocking;return result;}
    void check_failure(){std::lock_guard lock(mutex);if(failure)std::rethrow_exception(failure);}
    void shutdown(){
        if(!worker.joinable())return;
        worker.request_stop();
        // DXGI can depend on the HWND message thread. Keep pumping during shutdown.
        while(!done.load()){pump();std::this_thread::sleep_for(1ms);}
        worker.join();
    }
};
static int delivery_test(Gpu const& producer,Gpu const& output){
    constexpr UINT w=64,h=32;
    SharedPair shared(producer,output,w,h);
    auto input=texture(producer,w,h,DXGI_FORMAT_R8G8B8A8_UNORM,0);
    auto readback=texture(output,w,h*2,DXGI_FORMAT_R8G8B8A8_UNORM,0,true);
    std::vector<uint8_t> pixels(size_t(w)*h*4);
    for(unsigned iteration=0;iteration<8;++iteration){
        require(acquire_pair(shared.writer.get(),0,5000),"Shared writer timed out.");
        for(unsigned part=0;part<2;++part){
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
        for(UINT y=0;y<h*2;++y)for(UINT x=0;x<w*4;++x)if(static_cast<const uint8_t*>(mapped.pData)[size_t(y)*mapped.RowPitch+x]!=static_cast<uint8_t>(iteration*17+(y/h)*53))match=false;
        output.ctx->Unmap(readback.get(),0);require(match,"Shared pair color/ordering mismatch.");
    }
    std::cout<<"DELIVERY TEST: eight same-adapter keyed handoffs with both image payloads verified."<<std::endl;return 0;
}
