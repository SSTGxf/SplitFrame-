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
#include <cmath>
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
    static constexpr int kPad=64,kLevels=5;
    static constexpr int kGood=256*3; // mean luma error below 3/255 after refinement
    static constexpr int kLeave=256*4; // luma levels a block must gain to leave the camera motion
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
    std::vector<Vec> field,smooth,past;bool havePast=false;std::vector<Vec> coarse,wide;std::vector<int> error,wideCost;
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
    int coarseHeight()const{return (bh+1)/2;}
    int wideWidth()const{return (bw+3)/4;}
    int wideHeight()const{return (bh+3)/4;}
    static int apart(Vec a,Vec b){return std::abs(a.x-b.x)+std::abs(a.y-b.y);}
    // One-sixteenth scale, one vector per 64 pixels from a 128-pixel window:
    // +-224 by +-80 each way, 448 by 160 pixels of travel. Fast turns live here.
    void searchWide(int j0,int j1){
        constexpr int RX=14,RY=5,count=(2*RX+1)*(2*RY+1);
        for(int j=j0;j<j1;++j)for(int i=0;i<wideWidth();++i){
            Vec best;int score=1<<30,sum=0;
            for(int y=-RY;y<=RY;++y)for(int x=-RX;x<=RX;++x){
                int s=cost8(4,i*4-2,j*4-2,{x,y})+2*(std::abs(x)+std::abs(y));sum+=s;
                if(s<score){score=s;best={x,y};}
            }
            size_t k=size_t(j)*wideWidth()+i;wide[k]=best;
            wideCost[k]=std::max(0,sum/count-score-2*(RX+RY)/2); // contrast: how much the match stands out
        }
    }
    // A turning camera moves the picture by a smooth quadratic of screen position.
    // Fit it to the distinct matches, ignoring the weapon, HUD and moving objects.
    struct Camera{bool valid=false;double u[6]{},v[6]{};} camera;Vec leading{};
    static void basis(double x,double y,double* b){b[0]=1;b[1]=x;b[2]=y;b[3]=x*x;b[4]=x*y;b[5]=y*y;}
    static bool solve(double (&m)[6][8]){
        for(int c=0;c<6;++c){
            int p=c;for(int r=c+1;r<6;++r)if(std::abs(m[r][c])>std::abs(m[p][c]))p=r;
            if(std::abs(m[p][c])<1e-9)return false;
            if(p!=c)for(int k=0;k<8;++k)std::swap(m[p][k],m[c][k]);
            for(int r=0;r<6;++r)if(r!=c){double f=m[r][c]/m[c][c];for(int k=c;k<8;++k)m[r][k]-=f*m[c][k];}
        }
        return true;
    }
    // Position in units of half the picture width; result in full pixels.
    Vec cameraAt(double px,double py)const{
        double b[6],x=0,y=0;basis((px-w*0.5)/(w*0.5),(py-h*0.5)/(w*0.5),b);
        for(int k=0;k<6;++k){x+=camera.u[k]*b[k];y+=camera.v[k]*b[k];}
        return {int(std::lround(std::clamp(x,-240.0,240.0))),int(std::lround(std::clamp(y,-120.0,120.0)))};
    }
    void findCamera(){
        const int ww=wideWidth(),wh=wideHeight();camera={};
        constexpr int RX=14,RY=5,S=2*RX+3,T=2*RY+3;std::vector<int> votes(size_t(S)*T,0);
        double all=0;
        for(size_t k=0;k<wide.size();++k){int c=std::min(wideCost[k],640);votes[size_t(wide[k].y+RY+1)*S+wide[k].x+RX+1]+=c;all+=c;}
        if(all<=0)return;
        int top=-1;Vec lead{};
        for(int y=1;y<T-1;++y)for(int x=1;x<S-1;++x){int n=0;for(int b=-1;b<=1;++b)for(int a=-1;a<=1;++a)n+=votes[size_t(y+b)*S+x+a]*(a||b?1:2);if(n>top){top=n;lead={x-RX-1,y-RY-1};}}
        camera.u[0]=lead.x*16;camera.v[0]=lead.y*16;leading={lead.x*16,lead.y*16};double inside=0;
        for(int pass=0;pass<9;++pass){
            double reach=pass<2?56:pass<4?48:pass<7?36:24,m[6][8]{};inside=0;
            for(int j=0;j<wh;++j)for(int i=0;i<ww;++i){
                size_t k=size_t(j)*ww+i;double c=std::min(wideCost[k],640);if(c<=0)continue;
                double px=i*64+32,py=j*64+32;Vec at=cameraAt(px,py);
                double r=std::hypot(double(wide[k].x*16-at.x),double(wide[k].y*16-at.y));if(r>=reach)continue;
                double q=1-r*r/(reach*reach);c*=q*q;inside+=c;
                double b[6];basis((px-w*0.5)/(w*0.5),(py-h*0.5)/(w*0.5),b);
                for(int a=0;a<6;++a){for(int d=0;d<6;++d)m[a][d]+=c*b[a]*b[d];m[a][6]+=c*b[a]*wide[k].x*16;m[a][7]+=c*b[a]*wide[k].y*16;}
            }
            double few=std::max(1.0,500.0/double(wide.size())); // small pictures give less evidence
            // Damp the bending terms so a few matches cannot invent extreme corners.
            for(int a=0;a<6;++a)m[a][a]+=inside*few*(a==0?1e-6:a<3?0.0005:0.002)+1e-6;
            if(!solve(m))return;
            for(int a=0;a<6;++a){camera.u[a]=m[a][6]/m[a][a];camera.v[a]=m[a][7]/m[a][a];}
        }
        camera.valid=inside>all*0.15;
    }
    Vec expectedAt(int px,int py,Vec fallback)const{return camera.valid?cameraAt(px,py):fallback;}
    // One-eighth scale, one vector per 32 pixels: camera, rest and nearby wide matches.
    void searchCoarse(int j0,int j1){
        const int cw=coarseWidth(),ww=wideWidth(),wh=wideHeight();
        for(int j=j0;j<j1;++j)for(int i=0;i<cw;++i){
            int wi=std::min(i/2,ww-1),wj=std::min(j/2,wh-1);
            int ni=std::clamp(wi+((i&1)?1:-1),0,ww-1),nj=std::clamp(wj+((j&1)?1:-1),0,wh-1);
            auto twice=[](Vec d){return Vec{d.x*2,d.y*2};};
            Vec own=twice(wide[size_t(wj)*ww+wi]),e=expectedAt(i*32+16,j*32+16,{own.x*8,own.y*8});
            Vec expected{int(std::lround(e.x/8.0)),int(std::lround(e.y/8.0))};
            Vec starts[5]={expected,own,twice(wide[size_t(wj)*ww+ni]),twice(wide[size_t(nj)*ww+wi]),{}};
            Vec best=expected;int score=1<<30;
            for(int k=0;k<5;++k){
                bool seen=false;for(int q=0;q<k;++q)seen|=starts[q]==starts[k];if(seen)continue;
                for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){
                    Vec d{starts[k].x+x,starts[k].y+y};
                    int s=cost8(3,i*4-2,j*4-2,d)+std::min(24*std::max(0,apart(d,expected)-1),k==4?kLeave/8:kLeave/4)+2*apart(d,expected);
                    if(s<score){score=s;best=d;}
                }
            }
            coarse[size_t(j)*cw+i]=best;
        }
    }
    // Each block may follow the camera, hold still (weapon, HUD) or move on its own.
    // Settle one starting vector to a full-resolution match.
    Vec refine(int px,int py,Vec start,int reach,int& cost)const{
        Vec s{int(std::lround(start.x/4.0)),int(std::lround(start.y/4.0))},c=s;int q=1<<30;
        for(int y=-reach;y<=reach;++y)for(int x=-reach;x<=reach;++x){Vec d{s.x+x,s.y+y};int e=cost8(2,px/4-2,py/4-2,d)+4*apart(d,s);if(e<q){q=e;c=d;}}
        s={c.x*2,c.y*2};q=1<<30;
        for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){Vec d{s.x+x,s.y+y};int e=cost8(1,px/2,py/2,d)+2*apart(d,s);if(e<q){q=e;c=d;}}
        s={c.x*2,c.y*2};Vec best=start;cost=cost16(px,py,start);
        for(int y=-1;y<=1;++y)for(int x=-1;x<=1;++x){Vec d{s.x+x,s.y+y};int e=cost16(px,py,d)+8;if(e<cost){cost=e;best=d;}}
        return best;
    }
    struct Choice{Vec v[3];int cost[3];};
    std::vector<Choice> choices;std::vector<uint8_t> label,relabel,held;
    // Mean absolute deviation, in the same units as a match error.
    int contrast(int px,int py)const{
        auto const& n=images[current][0];const uint8_t* p=n.at(px,py,16);auto zero=_mm_setzero_si128();
        auto sum=zero;for(int y=0;y<16;++y)sum=_mm_add_epi64(sum,_mm_sad_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+y*n.stride)),zero));
        auto mean=_mm_set1_epi8(char((total(sum)+128)>>8));sum=zero;
        for(int y=0;y<16;++y)sum=_mm_add_epi64(sum,_mm_sad_epu8(_mm_loadu_si128(reinterpret_cast<const __m128i*>(p+y*n.stride)),mean));
        return total(sum);
    }
    bool outside(int px,int py,Vec d)const{
        int x=std::abs(d.x),y=std::abs(d.y);return px-x<-8||py-y<-8||px+16+x>w+8||py+16+y>h+8;
    }
    // While the camera turns fast, holding still has to be earned: by detail, or by having held before.
    int rest(size_t k,Vec expected)const{return apart(expected,{})<16?0:(4-int(held[k]))*96;}
    void searchFine(int j0,int j1){
        const int cw=coarseWidth(),ch=coarseHeight();
        for(int j=j0;j<j1;++j)for(int i=0;i<bw;++i){
            int px=i*16,py=j*16;size_t k=size_t(j)*bw+i;auto& c=choices[k];
            Vec near0=coarse[size_t(std::min(j/2,ch-1))*cw+std::min(i/2,cw-1)],local{near0.x*8,near0.y*8};
            Vec expected=expectedAt(px+8,py+8,local);
            int still=cost16(px,py,{});
            // Exact static content needs no search; neighbours decide whether it follows them.
            if(still<96){int fixed=contrast(px,py)>512?640:0;c={{expected,{},{}},{still+64+fixed,still+rest(k,expected),1<<20}};continue;}
            c.v[0]=refine(px,py,expected,2,c.cost[0]);
            if(c.cost[0]>kGood&&camera.valid&&apart(leading,expected)>12&&apart(leading,expected)<56){
                int e;Vec d=refine(px,py,leading,2,e);if(e+64<c.cost[0]){c.v[0]=d;c.cost[0]=e;} // where the fit is locally off
            }
            if(apart(expected,{})<=6){c.v[1]=c.v[0];c.cost[1]=c.cost[0];if(still<=c.cost[1]+16){c.v[1]={};c.cost[1]=still;}}
            else c.v[1]=refine(px,py,{},2,c.cost[1]);
            c.v[2]=c.v[1];c.cost[2]=1<<20;
            int known=std::min(c.cost[0],c.cost[1]);
            if(known>kGood){
                auto attempt=[&](Vec d,int reach){
                    // Objects move a little relative to the world or to the screen. Far from both is a false match.
                    if(std::min(apart(d,expected),apart(d,{}))>56)return;
                    if(apart(d,c.v[0])<=6||apart(d,c.v[1])<=6)return;
                    int e;Vec found=refine(px,py,d,reach,e);if(e<c.cost[2]){c.cost[2]=e;c.v[2]=found;}
                };
                attempt(local,1);
                if(havePast&&!(past[k]==local))attempt(past[k],1);
                c.cost[2]+=kLeave;
            }
            // Detail that repeats exactly in place is attached to the screen.
            int fixed=still*3<contrast(px,py)&&still<1024?768:0;c.cost[0]+=fixed;c.cost[2]+=fixed;
            c.cost[1]+=rest(k,expected);
            // Flat areas agree with anything. The choice that explains more detail is the better evidence.
            if(apart(c.v[0],c.v[1])>8){
                int moving=contrast(px+c.v[0].x,py+c.v[0].y),resting=contrast(px+c.v[1].x,py+c.v[1].y);
                c.cost[1]+=std::max(0,moving-resting)*3/4;c.cost[0]+=std::max(0,resting-moving)*3/4;
            }
            // Content entering or leaving the picture cannot be matched: trust the camera.
            if(outside(px,py,c.v[0])){c.v[0]=expected;c.cost[0]=std::min(c.cost[0],std::min(c.cost[1],c.cost[2])-64+fixed);}
        }
    }
    // Neighbours vote: first by summing evidence over 80-pixel windows, then block by block.
    void agree(int j0,int j1,int pass){
        for(int j=j0;j<j1;++j)for(int i=0;i<bw;++i){
            size_t k=size_t(j)*bw+i;auto const& own=choices[k];
            if(pass<0){
                int sum[2]{};
                for(int y=std::max(0,j-2);y<=std::min(bh-1,j+2);++y)for(int x=std::max(0,i-2);x<=std::min(bw-1,i+2);++x){
                    auto const& c=choices[size_t(y)*bw+x];int low=std::min(c.cost[0],c.cost[1]);
                    for(int a=0;a<2;++a)sum[a]+=std::min(c.cost[a]-low,2048);
                }
                relabel[k]=sum[1]<sum[0];continue;
            }
            int low=1<<30,pick=0;
            for(int a=0;a<3;++a){
                int e=std::min(own.cost[a],1<<20);
                for(int y=std::max(0,j-1);y<=std::min(bh-1,j+1);++y)for(int x=std::max(0,i-1);x<=std::min(bw-1,i+1);++x)if(x!=i||y!=j){
                    size_t n=size_t(y)*bw+x;int away=apart(own.v[a],choices[n].v[label[n]]);
                    e+=std::min(away*8,x==i||y==j?192:96);
                }
                if(e<low){low=e;pick=a;}
            }
            relabel[k]=uint8_t(pick);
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
    static constexpr double kGiveUp=0.45;
    double unexplained=0;unsigned unmatched=0; // pairs shown as repeats since last read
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
            coarse.assign(size_t(coarseWidth())*coarseHeight(),{});wide.assign(size_t(wideWidth())*wideHeight(),{});wideCost.assign(wide.size(),0);choices.assign(field.size(),{});label.assign(field.size(),0);relabel=label;held.assign(field.size(),0);texels.assign(field.size()*4,0.f);
        }
        current^=1;input=bgra;
        both([](CpuMotion& m,int s){m.build(m.input,m.images[m.current],s);});
        auto& image=images[current];image[0].extend();
        for(int l=1;l<kLevels;++l){half(image[l-1],image[l]);image[l].extend();}
        bool ready=previousValid&&search;previousValid=true;
        if(!ready){havePast=false;return false;}
        both([](CpuMotion& m,int s){int n=m.wideHeight();m.searchWide(s*n/2,(s+1)*n/2);});
        findCamera();
        both([](CpuMotion& m,int s){int n=m.coarseHeight();m.searchCoarse(s*n/2,(s+1)*n/2);});
        both([](CpuMotion& m,int s){m.searchFine(s*m.bh/2,(s+1)*m.bh/2);});
        agree(0,bh,-1);label.swap(relabel);for(int pass=0;pass<4;++pass){agree(0,bh,pass);label.swap(relabel);}
        for(size_t k=0;k<field.size();++k){auto const& c=choices[k];field[k]=c.v[label[k]];
            if(apart(c.v[0],{})>=16){if(label[k]==1)held[k]=std::min(held[k]+1,6);else if(held[k])--held[k];}
            error[k]=cost16(int(k%bw)*16,int(k/bw)*16,field[k]);}
        // Neighbours that made the same choice settle on the exact vector together.
        for(int pass=0;pass<2;++pass)for(size_t n=0;n<field.size();++n){
            size_t k=pass?field.size()-1-n:n;int i=int(k%bw),j=int(k/bw);if(error[k]<64)continue;
            auto attempt=[&](size_t from){
                Vec d=field[from];if(d==field[k]||(apart(d,field[k])>10&&(label[from]||label[k])))return;
                int e=cost16(i*16,j*16,d);if(e<error[k]){error[k]=e;field[k]=d;}
            };
            if(i)attempt(k-1);if(i+1<bw)attempt(k+1);if(j)attempt(k-bw);if(j+1<bh)attempt(k+bw);
        }
        both([](CpuMotion& m,int s){m.filter(s*m.bh/2,(s+1)*m.bh/2);});
        {   // How much of the picture's detail is left unexplained: 0 perfect, 1 nothing matched.
            double wrong=0,detail=0;
            for(size_t k=0;k<smooth.size();++k){
                int x=int(k%bw)*16,y=int(k/bw)*16;if(outside(x,y,smooth[k]))continue;
                int have=contrast(x+smooth[k].x,y+smooth[k].y);wrong+=std::min(error[k],have+256);detail+=have+256;
            }
            unexplained=detail>0?wrong/detail:0;
        }
        // Too little matched, for example a hard flick or a cut. An error of 1 makes the shader
        // repeat a clean real frame instead of assembling one from false matches.
        if(unexplained>kGiveUp){
            for(size_t k=0;k<smooth.size();++k){texels[k*4]=texels[k*4+1]=0;texels[k*4+2]=texels[k*4+3]=1.f;}
            ++unmatched;havePast=false;return true;
        }
        past=smooth;havePast=true;
        for(size_t k=0;k<smooth.size();++k){
            texels[k*4]=float(smooth[k].x);texels[k*4+1]=float(smooth[k].y);
            // The shader repeats a real pixel above 0.12, which shows as square patches mid-turn.
            texels[k*4+2]=std::min(float(error[k])/(256.f*255.f),0.11f);texels[k*4+3]=1.f;
        }
        return true;
    }
};
