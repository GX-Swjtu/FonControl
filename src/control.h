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
    // Keep the EC period even when PWM and tach disagree. Never infer
    // a driven RPM or a confirmed stop from a nonzero period at zero PWM.
    int cpuPeriod=-1,gpuPeriod=-1;
};
inline int percent(int duty){return (duty*100+127)/255;}
inline int pwmBase(const Fans& f){
    const int demand=max(percent(f.cp),percent(f.gp));
    return clamp(((demand*10+112)/25)*25,500,1100);
}
inline int baseFor(const Fans& f){return f.ok?pwmBase(f):1100;}
// 1/2 cover a PWM edge and an optional coast-down frame. A passive
// pulse without an observed edge has its own stricter follow-up.
// FinalCheck is terminal, even if the next invalid frame changes sides.
enum Transition { NoEdge=0, PwmEdge=1, Coasting=2, FinalCheck=3, PassivePulse=4 };
inline int fanTransition(const Fans& prev,const Fans& now,int64_t elapsed,int priorFrames=0){
    if(now.ok||elapsed<0||elapsed>3500||now.ct<=0||now.ct>125)return 0;
    const bool cpu=now.cpu<0,gpu=now.gpu<0;
    if(cpu==gpu)return 0;
    const int duty=cpu?now.cp:now.gp;
    const int priorDuty=cpu?prev.cp:prev.gp;
    const int before=cpu?prev.cpuPeriod:prev.gpuPeriod;
    const int current=cpu?now.cpuPeriod:now.gpuPeriod;
    auto cool=[](const Fans& f,int limit=42){
        return f.ct>0&&f.ct<=limit&&f.gt>0&&f.gt<=40&&max(f.cp,f.gp)<=102;
    };
    const bool timely=elapsed>=1000&&elapsed<=2500;
    if(prev.ok){
        if((priorDuty==0)!=(duty==0))return PwmEdge;
        // GPU remained unpowered while CPU was steady at 40%. A plausible
        // pulse can occur between polls. Never treat this as a valid stop.
        if(gpu&&!duty&&!before&&current>=200&&current<=6000&&timely&&
           prev.cp==102&&now.cp==102&&cool(prev,50)&&cool(now))return PassivePulse;
        return NoEdge;
    }
    const bool sameSide=cpu?(prev.cpu<0&&prev.gpu>=0):(prev.gpu<0&&prev.cpu>=0);
    if(!sameSide||priorFrames==FinalCheck||priorFrames==NoEdge)return NoEdge;
    if(priorFrames==PwmEdge&&!duty)return Coasting;
    if(priorDuty||!timely)return NoEdge;
    if(priorFrames==PassivePulse){
        return gpu&&!duty&&prev.cp==102&&now.cp==102&&cool(prev)&&cool(now)&&
               before>=200&&before<=6000&&current>6000&&current<65535?FinalCheck:NoEdge;
    }
    if(priorFrames!=PwmEdge&&priorFrames!=Coasting)return NoEdge;
    if(!cool(prev)||!cool(now))return 0;
    if(before<200||before>=65535)return 0;
    // A period growing past the tach range is consistent with a slowing
    // rotor. A restart can still show the last slow pulse.
    const bool coast=!duty&&before<=6000&&current>6000&&current<65535;
    const bool restart=duty>0&&duty<=71&&
        (current==0||(before<=6000&&current>6000&&current<65535));
    // A short out-of-range CPU period at the end of a known stop.
    // Both PWM channels and the GPU tach must remain zero throughout.
    const bool tail=cpu&&priorFrames==Coasting&&!duty&&before<=6000&&current>0&&current<200&&
        !prev.gp&&!now.gp&&!prev.gpuPeriod&&!now.gpuPeriod&&prev.ct<=36&&now.ct<=36;
    return coast||restart||tail?FinalCheck:NoEdge;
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
inline bool validStatus(const Packet& p){
    unsigned sum=0;for(auto v:p)sum+=v;
    return (sum&255)==255 && p[0]==0 && (p[1]==0x80||p[1]==0x88)
        && p[2]<=100 && p[3]<=1;
}
// A powered-down pad is readable, but NEVER a valid speed-control target.
inline bool valid(const Packet& p){return validStatus(p)&&p[3]==0;}
inline void checksum(Packet& p){
    int sum=0;for(int i=0;i<8;i++)sum+=p[i];p[8]=(unsigned char)(255-(sum&255));
}
inline int setting(const Packet& p){return 300+25*p[2];}
inline bool encode(const Packet& p,int rpm,Packet& next){
    if(!valid(p)||rpm<300||rpm>FixedMax||rpm%25)return false;
    next=p; next[1]=p[1]==0x88?1:0; next[2]=(unsigned char)((rpm-300)/25);
    checksum(next);
    return true;
}
// Windows HID feature report bytes 4-7. A compact 16-bit UI payload
// preserves the exact brightness and the hardware's reversed speed index.
struct Light {
    int effect=0,color=0,speed=0,brightness=0;
    bool off=true;
    bool supported()const{
        return effect>=0&&effect<=3&&color>=0&&color<=4&&speed>=0&&speed<=3&&
               brightness>=0&&brightness<=255;
    }
    static Light from(const Packet& p){
        return {p[4]&127,p[5],p[6],p[7],bool(p[4]&128)};
    }
    int pack()const{
        return supported()?effect|(color<<2)|(speed<<5)|(int(off)<<7)|(brightness<<8):-1;
    }
    static Light unpack(int v){
        return {v&3,(v>>2)&7,(v>>5)&3,(v>>8)&255,bool(v&128)};
    }
    bool apply(Packet& p)const{
        if(!valid(p)||!supported()||!from(p).supported())return false;
        p[4]=(unsigned char)(effect|(off?128:0));p[5]=(unsigned char)color;
        p[6]=(unsigned char)speed;p[7]=(unsigned char)brightness;checksum(p);
        return true;
    }
};
// A physical LED change can coincide with a speed write or a power cycle.
// Do not ignore unknown changes or relax ownership, speed or power checks.
inline bool compatibleLight(const Packet& a,const Packet& b){
    return equal(a.begin()+4,a.begin()+8,b.begin()+4)||
        (Light::from(a).supported()&&Light::from(b).supported());
}
inline bool sameControl(const Packet& a,const Packet& b){
    return validStatus(a)&&validStatus(b)&&a[1]==b[1]&&a[2]==b[2]&&a[3]==b[3]&&compatibleLight(a,b);
}
inline bool confirmed(const Packet& prev,const Packet& now,int rpm){
    return valid(prev)&&valid(now)&&now[1]==0x80&&setting(now)==rpm&&compatibleLight(prev,now);
}
inline bool accessoryAck(const Packet& previous,const Packet& expected,const Packet& actual){
    // Light commands require exact readback. Power transitions may reset LEDs.
    return previous[3]!=expected[3]?sameControl(expected,actual):validStatus(actual)&&actual==expected;
}
// Power and lighting use the mode-preserving command. Validate the entire
// desired response before translating it to a write. Never transfer the dial.
inline bool accessoryCommand(const Packet& current,const Packet& desired,Packet& cmd){
    if(!validStatus(current)||!validStatus(desired)||current[1]!=desired[1]||
       current[2]!=desired[2]||!Light::from(current).supported()||!Light::from(desired).supported())return false;
    if(current[3]!=desired[3]){
        if(!equal(current.begin()+4,current.begin()+8,desired.begin()+4))return false;
    }else if(current[3])return false;
    cmd=desired;cmd[1]=0;checksum(cmd);return true;
}
// AC loss reset the RGB-off bit. Touch-off also reset the effect index
// (0x82 -> 0x80). Lighting is not a speed ownership signal. On this one
// confirmed wake restore the last known good lighting with the same RPM.
inline bool wakeCommand(const Packet& before,const Packet& off,Packet& cmd){
    if(!valid(before)||before[1]!=0x80||!validStatus(off)||off[3]!=1||
       off[1]!=0x80||off[2]!=before[2]||!Light::from(off).supported()||
       !Light::from(before).supported())return false;
    cmd=before;
    cmd[1]=0; // preserve ownership, restore the previous lighting and speed
    checksum(cmd);
    return true;
}
struct Curve {
    int trim[5]{};
    int bin=-1,stable=0,down=0,downGoal=0,avgCpu=0,avgGpu=0,lastRpm=0;
    int csum=0,gsum=0,n=0,cool=0;
    bool good=false, evaluated=false,fastDrop=false;
    int surplus=0;
    static bool canRelease(const Fans& f,int goal){
        return goal<=700&&f.ct>0&&f.ct<=65&&f.gt>0&&f.gt<=65;
    }
    int waitRemaining(const Fans& f,int goal)const{
        return surplus&&surplus<6&&canRelease(f,goal)?min(16-down,6-surplus):16-down;
    }
    void resetWindow(){
        surplus=0;fastDrop=false;
        bin=-1; stable=down=downGoal=avgCpu=avgGpu=csum=gsum=n=cool=lastRpm=0;good=evaluated=false;
    }
    int next(const Fans& f,int actual,bool timely=true){
        evaluated=fastDrop=false;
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
        if(goal>=actual){down=downGoal=surplus=0;return goal;}
        // Three consecutive valid low targets leave >=150 RPM in reserve
        // after the drop, including any measured feedback correction.
        if(timely&&actual>=900&&goal<=actual-300&&f.ct>0&&f.ct<=80&&f.gt>0&&f.gt<=75)
            surplus=min(6,surplus+Interval);
        else surplus=0;
        if(surplus>=6&&canRelease(f,goal)){
            fastDrop=true;down=downGoal=surplus=0;
            return actual-150;
        }
        if(!down)downGoal=goal;
        else downGoal=max(goal,downGoal);
        down+=Interval;
        if(down<16)return actual;
        down=surplus=0;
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
