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
    constexpr double spacing(double target)const{
        double paced=age/3.0;
        if(pressure&&paced<target*1.25)paced=target*1.25;
        if(paced<target)paced=target;
        return paced>100.0&&target<=100.0?100.0:paced;
    }
};
constexpr bool admission_test(){
    ReadbackAdmission a;if(a.spacing(16)!=16)return false;
    a.completed(240);if(a.spacing(16)!=80)return false;
    a.full();for(int i=0;i<40;++i)a.completed(1);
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
constexpr bool phase_expired(int64_t lateUs,int64_t stepUs,bool newer){
    return lateUs>=stepUs || (newer && lateUs>=stepUs/2);
}
static_assert(phase_expired(8000,16000,true)&&!phase_expired(8000,16000,false));
static_assert(phase_expired(16000,16000,false)&&!phase_expired(-1,16000,true));

// Generated phases precede their associated real image; chronological source IDs win.
constexpr unsigned native_order(unsigned phase){return phase?phase:3;}
static_assert(native_order(1)<native_order(2)&&native_order(2)<native_order(0));
