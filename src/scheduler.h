#pragma once
#include <cstdint>
// Single-owner bounded scheduler. Time is monotonic microseconds.
struct FrameSchedule {
    bool pending=false;
    int64_t readyAt=0,expireAt=0;
    constexpr void arm(int64_t now,int64_t delay,int64_t ttl){pending=true;readyAt=now+delay;expireAt=now+ttl;}
    constexpr bool due(int64_t now)const{return pending&&now>=readyAt&&now<expireAt;}
    constexpr bool expired(int64_t now)const{return pending&&now>=expireAt;}
    constexpr void clear(){pending=false;}
};
constexpr bool frame_schedule_test(){
    FrameSchedule s;
    if(s.due(0)||s.expired(0))return false;
    s.arm(100,10,30);
    if(s.due(109)||!s.due(110)||s.expired(129)||!s.expired(130)||s.due(130))return false;
    s.clear();return !s.due(140)&&!s.expired(140);
}
static_assert(frame_schedule_test());
