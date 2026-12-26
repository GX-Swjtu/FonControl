#pragma once
#include "control.h"
#include <ctime>
#include <cstddef>

namespace fc {
enum QuietChoice { QuietOff, QuietSteady, QuietFast, QuietTrial };
inline const wchar_t* quietName(int choice){
    switch(choice){
    case QuietSteady:return L"A 组 · 最低 325";
    case QuietFast:return L"B 组 · 最低 300";
    case QuietTrial:return L"六天对照";
    default:return L"关闭";
    }
}
// Independent of state.bin. Upgrading or losing this file cannot start a trial.
struct QuietPlan {
    static constexpr int64_t Arm=72*3600;
    uint32_t signature=0x51464303;
    int choice=QuietOff;
    int64_t started=0,change=0,end=0;
    uint32_t check=0,reserved=0;
    uint32_t hash()const{
        auto p=reinterpret_cast<const unsigned char*>(this);
        uint32_t h=2166136261u;
        for(size_t i=0;i<offsetof(QuietPlan,check);++i)h=(h^p[i])*16777619u;
        return h;
    }
    bool valid()const{
        if(signature!=0x51464303||choice<QuietOff||choice>QuietTrial||reserved||hash()!=check)return false;
        if(choice!=QuietTrial)return !started&&!change&&!end;
        return started>0&&started<change&&change<end&&change-started==Arm&&end-change==Arm;
    }
    bool choose(int value,time_t now){
        if(value<QuietOff||value>QuietTrial||now<=0||now>INT64_MAX-2*Arm)return false;
        choice=value;started=value==QuietTrial?now:0;
        change=started?started+Arm:0;end=started?change+Arm:0;
        check=hash();return valid();
    }
    int target(int64_t now)const{
        if(choice==QuietTrial){
            if(now<started||now>=end)return 0;
            return now<change?325:300;
        }
        return choice==QuietSteady?325:choice==QuietFast?300:0;
    }
};
static_assert(sizeof(QuietPlan)==40);

struct Quiet {
    QuietPlan plan{};
    int rpm=0,seconds=0,prior=-1,last=500;
    int64_t since=-1,coldSince=-1;
    bool active=false,rejected=false,nightCool=false,warmFrame=false;
    // At least 1000 ms between eligible samples. Keep the last minute only.
    struct Point {int64_t at; int speed;};
    array<Point,62> recent{};
    int head=0,count=0,sum=0;
    const char* event="off";
    void clearNight(){
        coldSince=-1;head=count=sum=0;nightCool=warmFrame=false;
    }
    void reset(const char* reason="off"){
        since=-1;seconds=0;active=false;prior=-1;event=reason;last=500;
        clearNight();
    }
    bool schedule(int64_t now){
        int next=plan.target(now);
        if(next==rpm)return false;
        rpm=next;reset("switch");return true;
    }
    static bool stopped(const Fans& f){
        return f.ok&&!f.cp&&!f.gp&&!f.cpu&&!f.gpu&&f.cpuPeriod==0&&f.gpuPeriod==0;
    }
    // Equal raw duty only for dual-fan interpolation.
    int candidate(const Fans& f)const{
        if(stopped(f))return rpm;
        if(f.cpu<=0||f.cpuPeriod<=0)return 500;
        if(f.cp==102&&!f.gp&&!f.gpu&&!f.gpuPeriod)return 475;
        if(f.cp!=f.gp||f.cp<71||f.cp>102||f.gpu<=0||f.gpuPeriod<=0)return 500;
        if(f.cp==71&&rpm==300)return 375;
        return 400+25*((percent(f.cp)-28+2)/3);
    }
    static bool night(time_t wall){
        tm local{};
        return wall>0&&!localtime_s(&local,&wall)&&local.tm_hour<7;
    }
    void updateNight(const Fans& f,int64_t mono){
        // Strict entry. Once qualified, tolerate one isolated 43-46 C
        // reading at unchanged PWM. All other protections remain immediate.
        if(f.ct>42&&(!nightCool||warmFrame||f.ct>=47)){clearNight();return;}
        warmFrame=f.ct>42;
        if(coldSince<0)coldSince=mono;
        while(count&&mono-recent[head].at>60000){
            sum-=recent[head].speed;head=(head+1)%recent.size();--count;
        }
        recent[(head+count)%recent.size()]={mono,f.cpu};++count;sum+=f.cpu;
        if(sum>3350*count&&nightCool){clearNight();return;}
        nightCool=mono-coldSince>=60000&&sum<=3350*count;
    }
    int next(const Fans& f,int actual,int normal,int64_t dt,int64_t mono,time_t wall){
        auto skip=[&](const char* reason){reset(reason);return normal;};
        if(!rpm)return skip("off");
        if(dt<1000||dt>3500||mono<since)return skip("gap");
        if(!f.ok)return skip("invalid");
        int target=candidate(f);
        if(target>=500)return skip("demand");
        if(target==300&&rejected)return skip("rejected");
        const bool idle=stopped(f);
        if(f.ct<=0||f.ct>(idle?36:50)||f.gt<=0||f.gt>40)return skip("warm");
        if(f.cp==102&&f.cpu>OpenCpu[0]+20)return skip("rpm_high");
        if(normal!=500||actual!=last)return skip("normal");
        const int pair=f.cp*256+f.gp;
        if(pair!=prior){
            reset("change");
            if(actual<500)return normal;
            prior=pair;since=mono;
        }
        seconds=int(min<int64_t>((mono-since)/1000,86400));
        bool singleNight=f.cp==102&&!f.gp&&night(wall);
        if(singleNight)updateNight(f,mono);
        else if(coldSince>=0)clearNight();
        if(!active&&seconds<(idle?120:singleNight?60:16)){event="wait";return normal;}
        if(nightCool&&rpm==300)target=400;
        event=warmFrame?"night_spike":actual==target?"hold":"enter";
        if(actual==400&&target==475)
            event=!singleNight?"morning":f.ct>42?"night_warm":"night_rpm";
        active=true;last=target;
        return target;
    }
};
} // namespace fc
