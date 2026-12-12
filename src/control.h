#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
namespace fc {
using namespace std;
using Packet=array<unsigned char,9>;
constexpr int Interval=2;
constexpr int FixedMin=325, FixedMax=1500;
constexpr int Duty[]={40,55,70,85,100};
constexpr int OpenCpu[]={3383,4301,5166,5889,6528};
constexpr int OpenGpu[]={2965,3870,4739,5508,6260};
constexpr int SeatedCpu[]={3346,4255,5096,5841,6454};
constexpr int SeatedGpu[]={2940,3847,4709,5491,6230};
enum Mode {Observe=0, Auto=1, Fixed=2};
struct Fans {
    // Negative RPM means no trustworthy reading. Zero is a reported stop.
    int cpu=-1,gpu=-1,cp=0,gp=0,ct=-1,gt=-1;
    bool ok=false;
};
inline int percent(int duty){return (duty*100+127)/255;}
inline int pwmBase(const Fans& f){
    const int demand=max(percent(f.cp),percent(f.gp));
    return clamp(((demand*10+112)/25)*25,500,1100);
}
inline int baseFor(const Fans& f){return f.ok?pwmBase(f):1100;}
// An EC can change PWM one sample before the tachometer catches up. Allow
// only the first incomplete frame at an actual on/off edge on ONE side.
inline bool fanTransition(const Fans& prev,const Fans& now,int64_t elapsed){
    if(!prev.ok || now.ok || elapsed>3500 || now.ct<0)return false;
    if(now.cpu<0 && now.gpu>=0)return (prev.cp==0)!=(now.cp==0);
    if(now.gpu<0 && now.cpu>=0)return (prev.gp==0)!=(now.gp==0);
    return false;
}
inline int binFor(const Fans& f){
    if(!f.ok)return -1;
    for(int i=0;i<5;i++){
        // A different PWM pair is not comparable to a calibrated pair.
        const int raw=(Duty[i]*255+50)/100;
        if(f.cp==raw&&f.gp==raw)return i;
    }
    return -1;
}
inline bool valid(const Packet& p){
    unsigned sum=0;for(auto v:p)sum+=v;
    return (sum&255)==255 && p[0]==0 && (p[1]==0x80||p[1]==0x88)
        && p[2]<=100 && p[3]==0;
}
inline int setting(const Packet& p){return 300+25*p[2];}
inline bool encode(const Packet& p,int rpm,Packet& next){
    if(!valid(p)||rpm<FixedMin||rpm>FixedMax||rpm%25)return false;
    next=p; next[1]=p[1]==0x88?1:0; next[2]=(unsigned char)((rpm-300)/25);
    int sum=0;for(int i=0;i<8;i++)sum+=next[i]; next[8]=(unsigned char)(255-(sum&255));
    return true;
}
inline bool confirmed(const Packet& prev,const Packet& now,int rpm){
    return valid(prev)&&valid(now)&&now[1]==0x80&&setting(now)==rpm&&
        equal(prev.begin()+3,prev.begin()+8,now.begin()+3);
}
struct Curve {
    int trim[5]{};
    int bin=-1,stable=0,down=0,downGoal=0,avgCpu=0,avgGpu=0,lastRpm=0;
    int csum=0,gsum=0,n=0,cool=0;
    bool good=false, evaluated=false;
    void resetWindow(){
        bin=-1; stable=down=downGoal=avgCpu=avgGpu=csum=gsum=n=cool=lastRpm=0;good=evaluated=false;
    }
    int next(const Fans& f,int actual){
        evaluated=false;
        if(!f.ok){resetWindow();return max(1100,actual);}
        int ix=binFor(f),base=baseFor(f);
        if(bin!=ix||lastRpm!=actual){
            bin=ix; lastRpm=actual; stable=csum=gsum=n=cool=0;good=false;
        }
        if(ix>=0 && actual==base+trim[ix]){
            stable+=Interval;
            if(stable>10){
                csum+=f.cpu; gsum+=f.gpu; ++n;
                if(n>=10){
                    avgCpu=(csum+n/2)/n;avgGpu=(gsum+n/2)/n;good=evaluated=true;
                    int dc=avgCpu-OpenCpu[ix],dg=avgGpu-OpenGpu[ix];
                    // Excess RPM may indicate restricted intake. Avoid reacting to a single sample.
                    if(dc>20||dg>16){trim[ix]=min(150,trim[ix]+25);cool=0;}
                    else if(dc < -35 && dg < -25 && trim[ix]>0){
                        if(++cool>=3){trim[ix]-=25;cool=0;}
                    }else cool=0;
                    csum=gsum=n=0;
                }
            }
        }
        int goal=base+(ix>=0?trim[ix]:0);
        if(goal>=actual){down=downGoal=0;return goal;}
        if(!down)downGoal=goal;
        else downGoal=max(goal,downGoal);
        down+=Interval;
        if(down<16)return actual;
        down=0;
        return max(downGoal,actual-100);
    }
};
// Operation-time and drift are independent indicators. No estimate of dust mass or pressure.
inline bool validPeriod(int v){return v==0||v==100||v==200||v==400;}
struct Filter {
    struct Cell {
        int ref=0, score=0, hits=0, total=0, high=0, learning=0, sum=0;
        int64_t last=0;
    };
    Cell cell[5]{};
    int64_t seconds=0;
    bool flagged=false;
    int trigger=-1;
    int serviceHours=200;
    bool ageDue() const {return serviceHours>0&&seconds>=int64_t(serviceHours)*3600;}
    unsigned alerts()const{return (ageDue()?1u:0u)|(flagged?2u:0u);}
    void clean(){
        int hours=serviceHours;*this=Filter{};serviceHours=hours;
        for(auto &c:cell)c.learning=3;
    }
    void expire(int64_t time){
        for(auto& c:cell)if(time<c.last||time-c.last>86400){
            c.hits=c.total=c.high=c.score=0;c.last=0;
        }
    }
    struct Evidence {bool counted=false,extra=false,drift=false;int seconds=0,high=0,sum=0;};
    void observe(int64_t now,int ix,int correction,int dc,int dg,Evidence* evidence=nullptr){
        if(ix<0||ix>=5)return;
        auto &c=cell[ix];
        // Aggregate five minutes of qualified samples per calibrated duty.
        if(c.last && (now-c.last>86400||now<c.last)){
            c.total=c.high=c.score=c.hits=0;
        }
        c.last=now;
        c.total+=Interval; c.hits+=correction*Interval;
        // At elevated trim, compare against the learned extra RPM. Also watch for
        // sustained drift of BOTH rotors away from their original seated values.
        bool extra=correction>=c.ref+100, drift=correction>=c.ref&&dc>=40&&dg>=25;
        if(extra||drift)c.high+=Interval;
        if(evidence)*evidence={true,extra,drift,c.total,c.high,c.hits};
        if(c.total<300)return;
        if(c.learning){
            c.sum+=c.hits/c.total;
            if(--c.learning==0)c.ref=min(150,c.sum/3);
            c.score=0;
        }else{
            if(c.high*4>=c.total*3)c.score=min(6,c.score+1);
            else c.score=0;
            if(c.score>=6&&!flagged){flagged=true;trigger=ix;}
        }
        c.hits=c.total=c.high=0;
    }
    int maxScore() const {int s=0;for(auto& c:cell)s=max(s,c.score);return s;}
};
} // namespace fc
