#pragma once
// CPU motion estimation on frames that already pass through system memory.
// Same convention as the Estimate shader: content moves by 2*d between frames,
// so previous(p-d) matches next(p+d). Output texel: dx, dy, mean luma error, 1.
#include <emmintrin.h>
#include <algorithm>
#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <stop_token>
#include <thread>
#include <atomic>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif
class CpuMotion {
    static constexpr int kPad=64,kLevels=4;
    static constexpr int kGood=256*3; // mean luma error below 3/255 after refinement
    struct Plane {
        int w=0,h=0,stride=0;std::vector<uint8_t> memory;
        uint8_t* row(int y){return memory.data()+size_t(y+kPad)*stride+kPad;}
        const uint8_t* at(int x,int y,int n)const{
            x=std::clamp(x,-kPad,w+kPad-n);y=std::clamp(y,-kPad,h+kPad-n);
            return memory.data()+size_t(y+kPad)*stride+kPad+x;
        }
        void size(int width,int height){w=width;h=height;stride=w+2*kPad;memory.resize(size_t(stride)*(h+2*kPad));}
        void extend(){
            for(int y=0;y<h;++y){auto r=row(y);std::memset(r-kPad,r[0],kPad);std::memset(r+w,r[w-1],kPad);}
            for(int y=1;y<=kPad;++y){std::memcpy(row(-y)-kPad,row(0)-kPad,stride);std::memcpy(row(h-1+y)-kPad,row(h-1)-kPad,stride);}
        }
    };
    using Pyramid=std::array<Plane,kLevels>;
    struct Vec{int x=0,y=0;bool operator==(Vec const& o)const{return x==o.x&&y==o.y;}};
    Pyramid images[2];int current=0;bool previousValid=false;
    int w=0,h=0,bw=0,bh=0;
    std::vector<Vec> field,smooth,past;bool havePast=false;std::vector<Vec> coarse;std::vector<int> error;
    static int total(__m128i v){return _mm_cvtsi128_si32(v)+_mm_cvtsi128_si32(_mm_srli_si128(v,8));}
    static int sad8(const uint8_t* a,int as,const uint8_t* b,int bs){
        auto sum=_mm_setzero_si128();
        for(int y=0;y<8;y+=2){
            auto x=_mm_unpacklo_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(a+y*as)),_mm_loadl_epi64(reinterpret_cast<const __m128i*>(a+(y+1)*as)));
            auto z=_mm_unpacklo_epi64(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(b+y*bs)),_mm_loadl_epi64(reinterpret_cast<const __m128i*>(b+(y+1)*bs)));
            sum=_mm_add_epi64(sum,_mm_sad_epu8(x,z));
        }
        return total(sum);
    }
    static int sad16(const uint8_t* a,int as,const uint8_t* b,int bs){
        auto sum=_mm_setzero_si128();
        for(int y=0;y<16;++y)sum=_mm_add_epi64(sum,_mm_sad_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(a+y*as)),_mm_loadu_si128(reinterpret_cast<const __m128i*>(b+y*bs))));
        return total(sum);
    }
    int cost8(int level,int x,int y,Vec d)const{
        auto const& p=images[current^1][level];auto const& n=images[current][level];
        return sad8(p.at(x-d.x,y-d.y,8),p.stride,n.at(x+d.x,y+d.y,8),n.stride);
    }
    int cost16(int x,int y,Vec d)const{
        auto const& p=images[current^1][0];auto const& n=images[current][0];
        return sad16(p.at(x-d.x,y-d.y,16),p.stride,n.at(x+d.x,y+d.y,16),n.stride);
    }
    void build(const uint8_t* bgra,Pyramid& out,int slice){
        auto& base=out[0];
        for(int y=slice*h/2;y<(slice+1)*h/2;++y){
            const uint8_t* s=bgra+size_t(y)*w*4;auto d=base.row(y);
            for(int x=0;x<w;++x)d[x]=static_cast<uint8_t>((s[4*x]*18+s[4*x+1]*183+s[4*x+2]*55)>>8);
        }
    }
    static void half(Plane& in,Plane& out){
        for(int y=0;y<out.h;++y){
            const uint8_t* a=in.row(2*y);const uint8_t* b=in.row(2*y+1);auto d=out.row(y);
            for(int x=0;x<out.w;++x)d[x]=static_cast<uint8_t>((a[2*x]+a[2*x+1]+b[2*x]+b[2*x+1]+2)>>2);
        }
    }
    int coarseWidth()const{return (bw+1)/2;}
    // One-eighth scale, one vector per 32 pixels: +-48 each way, 96 pixels of travel.
    void searchCoarse(int j0,int j1){
        for(int j=j0;j<j1;++j)for(int i=0;i<coarseWidth();++i){
            Vec best;int score=1<<30;
            for(int y=-6;y<=6;++y)for(int x=-6;x<=6;++x){
                int s=cost8(3,i*4-2,j*4-2,{x,y})+3*(std::abs(x)+std::abs(y));
                if(s<score){score=s;best={x,y};}
            }
            coarse[size_t(j)*coarseWidth()+i]=best;
        }
    }
    void searchFine(int j0,int j1){
        for(int j=j0;j<j1;++j)for(int i=0;i<bw;++i){
            int px=i*16,py=j*16;
            // Exact static content (HUD, letterbox, menus) needs no search.
            int still=cost16(px,py,{});
            if(still<96){field[size_t(j)*bw+i]={};error[size_t(j)*bw+i]=still;continue;}
            // Motion usually continues. Try last pair's vector and solved neighbours first,
            // and search widely only where none of them explains the block.
            {
                Vec guess{};int cost=still;
                auto attempt=[&](Vec d){int e=cost16(px,py,d);if(e<cost){cost=e;guess=d;}};
                if(havePast)attempt(past[size_t(j)*bw+i]);
                if(i)attempt(field[size_t(j)*bw+i-1]);
                if(j>j0){attempt(field[size_t(j-1)*bw+i]);if(i+1<bw)attempt(field[size_t(j-1)*bw+i+1]);}
                if(cost<kGood*4){
                    for(int pass=0;pass<2;++pass){Vec c=guess;for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x)if(x||y)attempt({c.x+x,c.y+y});if(guess==c)break;}
                    if(cost<kGood){field[size_t(j)*bw+i]=guess;error[size_t(j)*bw+i]=cost;continue;}
                }
            }
            // Quarter scale full search, then the coarse vector as an independent start.
            Vec closeStart{};int score=1<<30;
            for(int y=-5;y<=5;++y)for(int x=-5;x<=5;++x){
                int s=cost8(2,i*4-2,j*4-2,{x,y})+2*(std::abs(x)+std::abs(y));
                if(s<score){score=s;closeStart={x,y};}
            }
            Vec wideStart=coarse[size_t(j/2)*coarseWidth()+i/2];wideStart={wideStart.x*2,wideStart.y*2};
            Vec best{};int bestCost=still-64; // small preference for no motion
            for(int start=0;start<(closeStart==wideStart?1:2);++start){
                Vec c=start?wideStart:closeStart;
                if(start){ // the wide start is coarser: settle it at quarter scale first
                    Vec s=c;int q=1<<30;
                    for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){Vec d{s.x+x,s.y+y};int e=cost8(2,i*4-2,j*4-2,d);if(e<q){q=e;c=d;}}
                }
                Vec s{c.x*2,c.y*2};int q=1<<30;
                for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){Vec d{s.x+x,s.y+y};int e=cost8(1,i*8,j*8,d);if(e<q){q=e;c=d;}}
                s={c.x*2,c.y*2};
                for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){Vec d{s.x+x,s.y+y};int e=cost16(px,py,d);if(e<bestCost){bestCost=e;best=d;}}
            }
            // Neighbours already solved in this slice keep surfaces moving together.
            auto consider=[&](Vec d){int e=cost16(px,py,d)-96;if(e<bestCost){bestCost=e;best=d;}};
            if(i)consider(field[size_t(j)*bw+i-1]);
            if(j>j0){consider(field[size_t(j-1)*bw+i]);if(i+1<bw)consider(field[size_t(j-1)*bw+i+1]);}
            field[size_t(j)*bw+i]=best;error[size_t(j)*bw+i]=cost16(px,py,best);
        }
    }
    // Replace isolated vectors when their neighbourhood explains the block nearly as well.
    void filter(int j0,int j1){
        for(int j=j0;j<j1;++j)for(int i=0;i<bw;++i){
            size_t k=size_t(j)*bw+i;Vec v=field[k];smooth[k]=v;
            int xs[9],ys[9],n=0;
            for(int y=std::max(0,j-1);y<=std::min(bh-1,j+1);++y)for(int x=std::max(0,i-1);x<=std::min(bw-1,i+1);++x){xs[n]=field[size_t(y)*bw+x].x;ys[n++]=field[size_t(y)*bw+x].y;}
            std::nth_element(xs,xs+n/2,xs+n);std::nth_element(ys,ys+n/2,ys+n);
            Vec m{xs[n/2],ys[n/2]};
            if(std::abs(m.x-v.x)+std::abs(m.y-v.y)<3)continue;
            int e=cost16(i*16,j*16,m);
            if(e<=error[k]+error[k]/4+160){smooth[k]=m;error[k]=e;}
        }
    }
    // One helper thread; the caller runs the other half.
    std::mutex mutex;std::condition_variable_any wake;std::condition_variable done;
    void (*job)(CpuMotion&,int)=nullptr;bool busy=false;const uint8_t* input=nullptr;
    std::jthread helper;
    void both(void(*work)(CpuMotion&,int)){
        {std::lock_guard lock(mutex);job=work;busy=true;}
        wake.notify_one();work(*this,0);
        std::unique_lock lock(mutex);done.wait(lock,[&]{return !busy;});
    }
    // Short bursts with a deadline: do not queue behind the game's worker threads.
    static void urgent(){
#ifdef _WIN32
        SetThreadPriority(GetCurrentThread(),THREAD_PRIORITY_HIGHEST);
#endif
    }
    void run(std::stop_token stop){
        urgent();
        for(;;){
            void(*work)(CpuMotion&,int);
            {std::unique_lock lock(mutex);if(!wake.wait(lock,stop,[&]{return job!=nullptr;}))return;work=job;job=nullptr;}
            work(*this,1);
            {std::lock_guard lock(mutex);busy=false;}
            done.notify_one();
        }
    }
    // Optional driver thread so the presenter keeps ticking while a pair is searched.
    std::mutex asyncMutex;std::condition_variable_any asyncWake;
    struct Request{const uint8_t* data=nullptr;int w=0,h=0;bool search=false;} request;
    std::atomic_bool finished{true};bool outcome=false;std::jthread driver;
    void drive(std::stop_token stop){
        urgent();
        for(;;){
            Request r;
            {std::unique_lock lock(asyncMutex);if(!asyncWake.wait(lock,stop,[&]{return request.data!=nullptr;}))return;r=request;request={};}
            outcome=frame(r.data,r.w,r.h,r.search);finished.store(true,std::memory_order_release);
        }
    }
public:
    // The pixels must stay valid until ready() returns true.
    void begin(const uint8_t* bgra,int width,int height,bool search){
        finished=false;{std::lock_guard lock(asyncMutex);request={bgra,width,height,search};}asyncWake.notify_one();
    }
    bool ready()const{return finished.load(std::memory_order_acquire);}
    bool result()const{return outcome;}
    std::vector<float> texels; // RGBA32F, one per 16-pixel block
    CpuMotion():helper([this](std::stop_token s){run(s);}),driver([this](std::stop_token s){drive(s);}){}
    ~CpuMotion(){driver.request_stop();if(driver.joinable())driver.join();}
    CpuMotion(CpuMotion const&)=delete;CpuMotion& operator=(CpuMotion const&)=delete;
    int width()const{return bw;}
    int height()const{return bh;}
    void reset(){previousValid=false;}
    // Feed every real frame in order. Returns true when texels describe previous -> this.
    bool frame(const uint8_t* bgra,int width,int height,bool search=true){
        if(width!=w||height!=h){
            w=width;h=height;bw=(w+15)/16;bh=(h+15)/16;previousValid=false;
            for(auto& image:images)for(int l=0;l<kLevels;++l)image[l].size(std::max(1,w>>l),std::max(1,h>>l));
            field.assign(size_t(bw)*bh,{});smooth=past=field;havePast=false;error.assign(field.size(),0);
            coarse.assign(size_t(coarseWidth())*((bh+1)/2),{});texels.assign(field.size()*4,0.f);
        }
        current^=1;input=bgra;
        both([](CpuMotion& m,int s){m.build(m.input,m.images[m.current],s);});
        auto& image=images[current];image[0].extend();
        for(int l=1;l<kLevels;++l){half(image[l-1],image[l]);image[l].extend();}
        bool ready=previousValid&&search;previousValid=true;
        if(!ready){havePast=false;return false;}
        both([](CpuMotion& m,int s){int n=(m.bh+1)/2;m.searchCoarse(s*n/2,(s+1)*n/2);});
        both([](CpuMotion& m,int s){m.searchFine(s*m.bh/2,(s+1)*m.bh/2);});
        both([](CpuMotion& m,int s){m.filter(s*m.bh/2,(s+1)*m.bh/2);});
        past=smooth;havePast=true;
        for(size_t k=0;k<smooth.size();++k){
            texels[k*4]=float(smooth[k].x);texels[k*4+1]=float(smooth[k].y);
            texels[k*4+2]=float(error[k])/(256.f*255.f);texels[k*4+3]=1.f;
        }
        return true;
    }
};
