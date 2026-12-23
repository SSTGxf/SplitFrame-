#pragma once
#include <cstdint>
// Previous Present acceptance is deliberately NOT an eligibility input.
constexpr bool midpoint_eligible(bool first,bool paused,bool cut,bool repeat){
    return !first&&!paused&&!cut&&!repeat;
}
static_assert(midpoint_eligible(false,false,false,false));
static_assert(!midpoint_eligible(true,false,false,false)&&!midpoint_eligible(false,true,false,false)&&!midpoint_eligible(false,false,true,false)&&!midpoint_eligible(false,false,false,true));
// Single-owner bounded scheduler. Time is monotonic microseconds.
struct FrameSchedule {
    bool pending=false;
    int64_t readyAt=0,expireAt=0;
    unsigned attempts=0;
    constexpr void arm(int64_t now,int64_t delay,int64_t ttl){pending=true;readyAt=now+delay;expireAt=now+ttl;attempts=0;}
    constexpr bool due(int64_t now)const{return pending&&now>=readyAt&&now<expireAt;}
    constexpr bool expired(int64_t now)const{return pending&&now>=expireAt;}
    constexpr void retry(int64_t now){++attempts;readyAt=now+2000;}
    constexpr void clear(){pending=false;}
};
// High readback age alone must not shrink a ring that is already dropping admissions.
// After a full ring, restore depth 3 and wait 60 completed copies before reconsidering.
struct CapturePressure {
    unsigned limit=3,cooldown=0,high=0,low=0;
    double age=0;
    constexpr void full(){limit=3;cooldown=60;high=low=0;}
    constexpr void completed(double ms,double interval){
        age=age==0?ms:0.8*age+0.2*ms;
        if(cooldown){--cooldown;return;}
        high=age>2*interval?high+1:0;
        low=age<0.75*interval?low+1:0;
        if(high>=8){limit=2;high=0;}
        if(low>=20){limit=3;low=0;}
    }
};
constexpr bool frame_schedule_test(){
    FrameSchedule s;
    if(s.due(0)||s.expired(0))return false;
    s.arm(100,10,4000);
    if(s.due(109)||!s.due(110))return false;
    s.retry(110);
    if(s.attempts!=1||s.due(2109)||!s.due(2110)||s.expired(4099)||!s.expired(4100)||s.due(4100))return false;
    s.clear();return !s.due(4200)&&!s.expired(4200);
}
constexpr bool pressure_test(){
    CapturePressure p;
    for(int i=0;i<8;++i)p.completed(100,16);
    if(p.limit!=2)return false;
    p.full();if(p.limit!=3)return false;
    for(int i=0;i<60;++i)p.completed(100,16);
    if(p.limit!=3)return false;
    for(int i=0;i<8;++i)p.completed(100,16);
    if(p.limit!=2)return false;
    for(int i=0;i<80;++i)p.completed(1,16);
    return p.limit==3;
}
static_assert(frame_schedule_test());
static_assert(pressure_test());

// Estimate the sustainable source submission rate without increasing the number
// of outstanding readbacks. Age includes source GPU scheduling, not just PCIe.
struct ReadbackAdmission {
    double age=0;unsigned pressure=0;
    constexpr void completed(double ms){age=age==0?ms:age*0.8+ms*0.2;if(pressure)--pressure;}
    constexpr void full(){if(pressure<8)pressure+=2;}
    constexpr double spacing(double target,double sourceMs=0)const{
        double paced=age/3.0;
        if(pressure&&paced<target*1.25)paced=target*1.25;
        // With a slow source, a throttle just above its cadence can skip
        // every second arrival. Preserve cadence until the ring fills.
        if(!pressure&&sourceMs>=target&&paced>sourceMs&&paced<sourceMs*1.15)paced=sourceMs;
        if(paced<target)paced=target;
        return paced>100.0&&target<=100.0?100.0:paced;
    }
};
constexpr bool admission_test(){
    ReadbackAdmission a;if(a.spacing(16)!=16)return false;
    a.completed(240);if(a.spacing(16)!=80)return false;
    if(a.spacing(16,75)!=75)return false;
    a.full();if(a.spacing(16,75)!=80)return false;
    for(int i=0;i<40;++i)a.completed(1);
    return a.spacing(16)==16;
}
static_assert(admission_test());

// Avoid starving midpoints just because a healthy producer is ahead by one pair.
constexpr bool delivery_midpoint_stale(bool newer,double ageMs,double halfMs){
    return newer&&ageMs>=(2*halfMs>100.0?2*halfMs:100.0);
}
static_assert(!delivery_midpoint_stale(true,30,16));
static_assert(!delivery_midpoint_stale(false,300,16));
static_assert(delivery_midpoint_stale(true,101,16));

constexpr int64_t midpoint_retry_budget(int64_t half){return half/4<1000?1000:half/4>6000?6000:half/4;}
constexpr int64_t delivery_hold_us(int64_t half,int64_t refresh,bool backlog){
    if(!backlog)return half;
    auto shortened=half*2/3;
    if(shortened<refresh)shortened=refresh;
    return shortened>half?half:shortened;
}
static_assert(midpoint_retry_budget(20000)==5000);
static_assert(midpoint_retry_budget(50000)==6000);
static_assert(delivery_hold_us(30000,16667,true)==20000);
static_assert(delivery_hold_us(12000,16667,true)==12000);
static_assert(delivery_hold_us(30000,16667,false)==30000);

constexpr int64_t frame_step_us(int64_t cadence,unsigned count,int64_t refresh,bool sync){
    auto step=cadence/static_cast<int64_t>(count?count:1);
    if(step<1000)step=1000;
    return sync&&step<refresh?refresh:step;
}
constexpr bool triple_fits(double sourceFps,unsigned hz){return sourceFps>0&&sourceFps*3.0<=double(hz)*1.02;}
struct AdaptiveWork{
    unsigned multiplier=2,good=0,bad=0;bool enhanced=false;
    constexpr void update(bool pressure,bool headroom,bool fits){
        if(pressure||!fits){++bad;good=0;if(bad>=2){multiplier=2;enhanced=false;}}
        else if(headroom){bad=0;if(++good>=4){multiplier=3;enhanced=true;good=4;}}
        else{good=bad=0;}
    }
};
static_assert(frame_step_us(50000,3,16667,true)==16667);
static_assert(frame_step_us(50000,2,16667,true)==25000);
static_assert(triple_fits(20,60)&&!triple_fits(30,60));
constexpr bool adaptive_work_test(){AdaptiveWork a;for(int i=0;i<4;++i)a.update(false,true,true);if(a.multiplier!=3||!a.enhanced)return false;for(int i=0;i<2;++i)a.update(true,false,true);return a.multiplier==2&&!a.enhanced;}
static_assert(adaptive_work_test());

// Auto may shed generated phases to admit a fresh real image.
constexpr unsigned native_admit(unsigned wanted,unsigned freeSlots,bool automatic){
    return freeSlots>=wanted?wanted:(automatic?freeSlots:0u);
}
static_assert(native_admit(3,2,true)==2 && native_admit(2,1,true)==1);
static_assert(native_admit(3,2,false)==0 && native_admit(2,0,true)==0);
// Spend only the fractional display slots left after reserving a real frame.
// No credit survives a missed source, scene change or busy output queue.
struct RefreshBudget {
    double remainder=0;
    bool saturated=false;
    constexpr unsigned choose(unsigned ceiling,double cadenceMs,unsigned hz,bool congested){
        if(!hz||cadenceMs<=0)return ceiling;
        double slots=cadenceMs*hz/1000.0;
        if(slots<=1.01)saturated=true;
        if(slots>=1.06)saturated=false;
        if(ceiling<=1||congested||saturated){remainder=0;return 1;}
        double extra=slots-1.0;
        // Cadence estimates wobble around exact ratios such as 30 into 60 Hz.
        // The display queue absorbs a few percent; do not shed a phase for it.
        if(extra>=ceiling-1-0.05){remainder=0;return ceiling;}
        remainder+=extra;
        unsigned n=static_cast<unsigned>(remainder+0.000001);
        remainder=remainder>n?remainder-n:0;
        return 1+n;
    }
};
constexpr unsigned budget_test(unsigned fps,unsigned hz,unsigned limit){
    RefreshBudget b;unsigned total=0;
    for(unsigned i=0;i<fps;++i)total+=b.choose(limit,1000.0/fps,hz,false);
    return total;
}
static_assert(budget_test(20,60,3)==60&&budget_test(18,60,2)==36);
static_assert(budget_test(24,60,3)==60&&budget_test(40,60,2)==60);
static_assert(budget_test(60,60,3)==60&&budget_test(50,120,3)==120);
static_assert(budget_test(30,120,4)==120&&budget_test(30,144,4)==120&&budget_test(40,144,4)==144&&budget_test(30,60,4)==60);
constexpr bool budget_recovery(){
    RefreshBudget b;
    return b.choose(3,50,60,true)==1&&b.choose(3,50,60,false)==3
        &&b.choose(2,16,60,false)==1&&b.choose(2,17,60,false)==1&&b.saturated
        &&b.choose(2,34,60,false)==2;
}
static_assert(budget_recovery());

constexpr bool phase_expired(int64_t lateUs,int64_t stepUs,bool newer){
    return lateUs>=stepUs+(newer?0:stepUs/2);
}
static_assert(!phase_expired(9000,16000,true)&&phase_expired(16000,16000,true));
static_assert(!phase_expired(16000,16000,false)&&phase_expired(24000,16000,false));

// Presentation timeline for native delivery. Source times are smoothed and shown
// after a small adaptive delay, so arrival jitter does not become motion judder.
struct SourceTimeline{
    int64_t clock=0,delay=0,tail=0,decay=32;bool active=false;
    constexpr void reset(){auto keep=decay;*this=SourceTimeline{};decay=keep;}
    // Returns the due time of the first image in this packet.
    constexpr int64_t anchor(int64_t capture,int64_t now,int64_t cadence,int64_t refresh,int64_t offset=0){
        if(cadence<1000)cadence=1000;
        int64_t error=capture-(clock+cadence);
        // Capture is quantized to desktop composition: 30 FPS on 59.8 Hz periodically
        // alternates one- and three-refresh intervals. That is jitter, not a new clock.
        if(!active||error>cadence||error<-cadence){clock=capture;delay=now-capture;active=true;}
        else clock+=cadence+error/12;
        int64_t need=now-clock;
        // Waiting for a queue slot also makes a frame look late. Without a bound that
        // feeds back: more delay, a fuller queue, later frames. Cap it near one period.
        int64_t most=cadence+refresh/2;if(need>most)need=most;
        if(delay>most)delay=most;
        if(need>delay)delay=need;else delay-=(delay-need)/decay;
        // The offset belongs inside the floor. Adding it afterwards spaces lone real
        // frames wider than their source period, and the queue never drains.
        int64_t at=clock+delay+offset,floor=tail+refresh/2;if(at<now)at=now;
        return tail&&at<floor?floor:at;
    }
};
// VSync paces output. Software spacing only prevents two images in one instant and
// must stay well below a refresh, or timer overhead caps output under the monitor rate.
constexpr int64_t native_spacing_us(int64_t refresh,bool sync){
    return sync?(refresh>2000?refresh/2:1000):1000;
}
constexpr bool timeline_test(){
    SourceTimeline t;int64_t last=0;
    // 30 FPS with +-3 ms alternating jitter: due intervals settle to the cadence.
    for(int i=0;i<200;++i){
        int64_t capture=1000000+i*33333+(i%2?3000:-3000);
        auto due=t.anchor(capture,capture+4000,33333,16667);
        if(due<capture+3999)return false;
        if(i>100&&(due-last<32000||due-last>34700))return false;
        last=due;t.tail=due+16667;
    }
    // A stall rebases instead of replaying lost time.
    auto due=t.anchor(20000000,20004000,33333,16667);
    return due>=20004000&&due<=20004001;
}
static_assert(timeline_test());
constexpr bool timeline_drain_test(){
    // 50 FPS real frames with an established phase offset must keep a 20 ms spacing.
    SourceTimeline t;int64_t due=0,capture=0;
    for(int i=0;i<200;++i){capture=1000000+i*20000;due=t.anchor(capture,capture+5000,20000,16667,15000);t.tail=due;}
    return due-capture<=22000;
}
static_assert(timeline_drain_test());
// One submission per desktop refresh, in the part of the interval that is safely
// after the previous composition and before the next one.
constexpr bool refresh_slot_open(int64_t now,int64_t vblank,int64_t period,int64_t lastSubmit){
    if(period<=0)return true;
    int64_t since=(now-vblank)%period;if(since<0)since+=period;
    return since>=period/8&&since<=period*7/8&&lastSubmit<now-since;
}
static_assert(refresh_slot_open(1005000,1000000,16667,990000)&&!refresh_slot_open(1005000,1000000,16667,1003000));
static_assert(!refresh_slot_open(1000500,1000000,16667,980000)&&!refresh_slot_open(1016000,1000000,16667,980000));
static_assert(refresh_slot_open(1005000,1050000,16667,980000));
constexpr bool native_recovery_test(){
    for(int64_t stall=25000;stall<=200000;stall*=2){
        auto now=1000000+stall;SourceTimeline t;t.anchor(900000,900000,33333,16667);t.anchor(933333,933333,33333,16667);
        if(t.anchor(now+100000,now+100000,33333,16667)!=now+100000)return false;
    }
    return native_spacing_us(16667,true)==8333;
}
static_assert(native_recovery_test());
// Generated phases precede their associated real image; chronological source IDs win.
constexpr unsigned native_order(unsigned phase){return phase?phase:4;}
static_assert(native_order(1)<native_order(2)&&native_order(2)<native_order(3)&&native_order(3)<native_order(0));

// Intervals between changed inputs, independent of raw WGC events.
struct DistinctCadence {
    double period=0,recent=0;
    unsigned samples=0;
    constexpr void observe(double delta){
        if(delta<=0)return;
        if(delta>250){period=recent=0;samples=0;return;}
        // Composition-quantized capture alternates long and short intervals, so the
        // working estimate is slow. A sustained change in game FPS takes over quickly.
        double fast=samples<8?1.0/(samples+1):0.125,slow=samples<48?1.0/(samples+1):1.0/48;
        recent+=(delta-recent)*fast;period+=(delta-period)*slow;
        if(samples<48)++samples;
        if(samples>=8&&(recent>period*1.3||recent<period*0.7)){period=recent;samples=8;}
    }
};
constexpr bool test_distinct_cadence(){
    DistinctCadence c;RefreshBudget budget;
    for(int i=0;i<4;i++){c.observe(1000.0/60);c.observe(2000.0/60);}
    unsigned total=0;
    for(int i=0;i<40;i++)total+=budget.choose(3,c.period,60,false);
    c.observe(500);
    return total==60&&c.samples==0&&c.period==0;
}
static_assert(test_distinct_cadence());
constexpr bool cadence_stability_test(){
    DistinctCadence c;
    for(int i=0;i<60;++i)c.observe(33.33);
    // Beat window: one-, two- and three-refresh intervals with an unchanged average.
    for(int i=0;i<10;++i){c.observe(16.7);if(c.period<32.4)return false;c.observe(50.1);c.observe(33.4);}
    if(c.period<32.4||c.period>34.4)return false;
    for(int i=0;i<20;++i)c.observe(16.7);
    return c.period<20;
}
static_assert(cadence_stability_test());
constexpr int next_transfer(int current,bool down,bool allow360){
    if(down)return current>720?720:current>540?540:allow360?360:540;
    return current<540?540:current<720?720:1080;
}
static_assert(next_transfer(540,true,false)==540&&next_transfer(540,true,true)==360&&next_transfer(360,false,true)==540);
// Temporal phase submitted for each generated plane. Plane order is display order.
constexpr unsigned phase_code(unsigned multiplier,unsigned plane){
    if(multiplier==3)return plane==0?1u:2u;
    if(multiplier==4)return plane==0?3u:plane==1?0u:4u;
    return 0u;
}
static_assert(phase_code(2,0)==0&&phase_code(3,0)==1&&phase_code(3,1)==2);
static_assert(phase_code(4,0)==3&&phase_code(4,1)==0&&phase_code(4,2)==4);
constexpr unsigned multiplier_planes(int multiplier){return multiplier==4?4u:multiplier==0||multiplier==3?3u:2u;}

// One-second classification of what currently limits output. Heuristic: it names
// the first saturated stage, using accepted presents rather than displayed frames.
enum class Limit{Off,NoFrames,SourceCopy,FgGpu,Late,Refresh,CaptureCap,Multiplier,Pacing};
struct LoadSample{
    double arrivals=0,ready=0,distinct=0,readbackMs=0,cadenceMs=0,fgMs=0,presents=0;
    unsigned cap=60,hz=60,multiplier=2,ringFull=0,generated=0,wasted=0;
};
constexpr Limit classify(LoadSample const& s){
    if(s.arrivals<1||s.distinct<=0)return Limit::NoFrames;
    double expected=s.arrivals<s.cap?s.arrivals:double(s.cap);
    if(s.ringFull||s.readbackMs>1.5*s.cadenceMs||s.ready<0.7*expected)return Limit::SourceCopy;
    if(s.multiplier<2)return Limit::Off;
    if(s.fgMs>0.8*s.cadenceMs)return Limit::FgGpu;
    if(s.presents>=0.93*s.hz||s.hz<1.1*s.distinct)return Limit::Refresh;
    if(s.wasted>1&&s.wasted*4>s.generated+s.wasted)return Limit::Late;
    if(s.presents>=0.9*s.distinct*s.multiplier)
        return s.arrivals>1.3*s.cap?Limit::CaptureCap:Limit::Multiplier;
    return Limit::Pacing;
}
constexpr const char* limit_text(Limit l){
    switch(l){
        case Limit::Off:return "generation off or paused";
        case Limit::NoFrames:return "no new game frames (check borderless/visible window)";
        case Limit::SourceCopy:return "SOURCE COPY: frames wait on the game GPU or its PCIe slot (cap game FPS, check slot)";
        case Limit::FgGpu:return "FG GPU: generation card is out of time (lower transfer height or enhancement)";
        case Limit::Late:return "LATE FRAMES: generated in time but missed their display slot";
        case Limit::Refresh:return "MONITOR: refresh rate is full (only a faster refresh adds frames)";
        case Limit::CaptureCap:return "CAPTURE CAP: game runs faster than the capture FPS setting";
        case Limit::Multiplier:return "MULTIPLIER: everything keeps up, a higher multiplier can add frames";
        case Limit::Pacing:return "PACING: phases skipped to protect real frames";
    }
    return "unknown";
}
constexpr LoadSample load_case(double fps,double presents,unsigned hz,unsigned mult){
    LoadSample s;s.arrivals=s.ready=s.distinct=fps;s.cadenceMs=1000/fps;s.readbackMs=8;s.fgMs=5;s.presents=presents;s.hz=hz;s.multiplier=mult;return s;
}
constexpr bool limit_test(){
    if(classify(load_case(30,60,144,2))!=Limit::Multiplier||classify(load_case(30,60,60,4))!=Limit::Refresh)return false;
    if(classify(load_case(60,60,60,2))!=Limit::Refresh||classify(load_case(30,80,144,4))!=Limit::Pacing)return false;
    auto s=load_case(30,60,144,2);s.readbackMs=260;if(classify(s)!=Limit::SourceCopy)return false;
    s=load_case(30,40,144,2);s.fgMs=30;if(classify(s)!=Limit::FgGpu)return false;
    s=load_case(30,40,144,2);s.generated=10;s.wasted=20;if(classify(s)!=Limit::Late)return false;
    s=load_case(30,60,144,2);s.cap=30;s.arrivals=60;if(classify(s)!=Limit::CaptureCap)return false;
    return classify(LoadSample{})==Limit::NoFrames&&classify(load_case(30,30,60,1))==Limit::Off;
}
static_assert(limit_test());
constexpr bool overlay_needed(bool overlay,bool fullscreen,bool previewWindow,int monitors){
    return !overlay&&!fullscreen&&!previewWindow&&monitors==1;
}
static_assert(overlay_needed(false,false,false,1)&&!overlay_needed(false,false,false,2)&&!overlay_needed(false,false,true,1)&&!overlay_needed(false,true,false,1)&&!overlay_needed(true,false,false,1));
constexpr bool mostly_covered(long long overlap,long long area){return area>0&&overlap*4>=area*3;}
static_assert(mostly_covered(80,100)&&!mostly_covered(50,100)&&!mostly_covered(0,0));
// Auto mode: once the game nearly fills the display there is nothing useful to add,
// so generation steps aside and the game is shown directly. The gap between the two
// thresholds and the hold times keep it from switching back and forth.
struct AutoGate{
    bool off=false;int64_t since=0;
    constexpr void reset(){off=false;since=0;}
    // Returns true when the state changed. Times are in microseconds.
    constexpr bool update(double periodMs,unsigned samples,unsigned hz,int64_t now){
        if(!hz||samples<8||periodMs<=0){since=0;return false;}
        double fps=1000.0/periodMs;
        bool wants=off?fps<=0.70*hz:fps>=0.80*hz;
        if(!wants){since=0;return false;}
        if(!since){since=now;return false;}
        if(now-since<(off?750000:1500000))return false;
        off=!off;since=0;return true;
    }
};
constexpr bool auto_gate_test(){
    AutoGate g;int64_t t=1000000;auto run=[&](double fps,int64_t ms){int changes=0;for(int64_t i=0;i<ms;i+=10){t+=10000;changes+=g.update(1000/fps,20,60,t);}return changes;};
    if(run(30,3000)||g.off)return false;            // 30 FPS keeps generating
    if(run(55,1000)||g.off)return false;            // a short burst is ignored
    if(run(30,100)||run(55,1600)!=1||!g.off)return false;
    if(run(45,5000)||!g.off)return false;           // between thresholds nothing changes
    if(run(38,500)||run(38,400)!=1||g.off)return false;
    return !run(45,5000)&&!g.off;
}
static_assert(auto_gate_test());
