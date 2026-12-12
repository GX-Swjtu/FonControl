#pragma once
#include "devices.h"
#include "storage.h"
namespace fc {
enum Reason {Normal, ManualChange, Offline, Unexpected, Suspended, Waiting};
template<class Hardware=Pad,class Source=Sensors>
struct App {
    Hardware pad; Source sensors;
    Curve curve;
    Settings cfg;
    Journal journal;
    Mode mode=Observe;
    Reason reason=Normal;
    Packet packet{};
    Fans fan{};
    bool online=false, saved=true,writing=false,transition=false;
    int rpm=0,base=0,trim=0;
    int ticks=0,errors=0;
    bool ready=false;
    int64_t lastTick=0;
    void marker(const char* event){
        if(journal.enabled)journal.detail.filterEvent(ticks,event,cfg.filter,journal.capacity);
    }
    void logSwitch(){
        if(journal.enabled){
            journal.detail.interrupt("logging_off");
            marker("logging_off");record("logging_off");
        }
        cfg.logs=!cfg.logs;
        journal.enabled=cfg.logs;
        if(journal.enabled){marker("logging_on");record("logging_on");}
        persist();
    }
    bool setCapacity(int limit){
        if(!journal.resize(limit))return false;
        cfg.capacity=limit;marker("capacity");persist();return saved;
    }
    void record(const char* event){
        journal.row(event,mode,rpm,base,trim,cfg.filter);
    }
    void persist(){
        saved=save(journal.dir,cfg);
        journal.flush();
    }
    void pause(Reason why){
        transition=false;
        if(mode!=Observe||reason!=why||cfg.mode!=Observe){
            journal.detail.interrupt(why==ManualChange?"knob":why==Offline?"offline":why==Unexpected?"conflict":why==Suspended?"sleep":"pause");
            if(journal.n) record("switch");
            mode=Observe;cfg.mode=Observe;reason=why;
            curve=Curve{};trim=0;
            record(why==ManualChange?"manual":why==Offline?"offline":why==Unexpected?"conflict":why==Suspended?"sleep":"pause");
            persist();
        }
    }
    bool scan(){
        Packet next{};
        if(!pad.read(next)){
            online=false;rpm=0;
            if(mode!=Observe)pause(Offline);
            return false;
        }
        // Keep the front dial and any changes made by another application authoritative.
        bool moved=online && mode!=Observe && next!=packet;
        packet=next;rpm=setting(next);online=true;
        if(moved){pause(next[1]==0x88?ManualChange:Unexpected);return false;}
        return true;
    }
    bool apply(int target,bool explicitRequest,const char* why){
        if(mode==Observe||!online)return false;
        if(!explicitRequest&&packet[1]==0x88){pause(ManualChange);return false;}
        if(rpm==target && packet[1]==0x80)return true;
        Packet ack{};
        const auto started=GetTickCount64();
        bool accepted=pad.change(packet,target,ack);
        const int latency=int(GetTickCount64()-started);
        if(journal.enabled)
            journal.detail.change(ticks,mode,why,fan,rpm,base,trim,target,valid(ack)?setting(ack):-1,
                                  latency,curve,accepted,started);
        if(!accepted){pause(Unexpected);scan();return false;}
        writing=true;packet=ack;rpm=setting(packet);
        return true;
    }
    bool select(Mode choice,bool explicitRequest=true,int fixedRequest=0){
        if(fixedRequest&&(choice!=Fixed||fixedRequest<FixedMin||fixedRequest>FixedMax||fixedRequest%25))return false;
        transition=false;
        if(choice==Observe){pause(Normal);return true;}
        if(!scan()||!pad.canWrite){pause(online?Unexpected:Offline);return false;}
        if(!explicitRequest&&packet[1]==0x88){pause(ManualChange);return false;}
        journal.detail.interrupt("mode_switch");
        if(journal.n)record("switch");
        curve=Curve{};trim=0;errors=0;writing=false;
        fan=sensors.sample();
        base=baseFor(fan);
        if(!fan.ok&&choice==Auto){pause(Waiting);return false;}
        mode=choice;
        reason=Normal;
        const int target=choice==Auto?base:fixedRequest?fixedRequest:cfg.fixed;
        if(!apply(target,explicitRequest,choice==Auto?"auto_start":"fixed_set"))return false;
        if(choice==Fixed)cfg.fixed=target; // commit only after a confirmed readback
        if(writing&&journal.enabled)++journal.writes;
        cfg.mode=choice;
        record(choice==Auto?"auto_on":"fixed_on");persist();
        return true;
    }
    void start(const wstring& dir,int request,bool login=false){
        journal.dir=dir;
        load(dir,cfg);journal.enabled=cfg.logs;
        journal.capacity=cfg.capacity;
        marker("start");
        int previous=cfg.mode;
        scan();fan=sensors.sample();base=baseFor(fan);ready=true;
        lastTick=GetTickCount64();
        if(request==Auto||request==Fixed)select(Mode(request));
        else if(login&&previous!=Observe&&online&&packet[1]==0x80)select(Mode(previous),false);
        else {
            cfg.mode=Observe;
            if(!online)reason=Offline;
            else if(packet[1]==0x88)reason=ManualChange;
        }
        record("start");persist();
    }
    void tick(){
        if(!ready)return;
        const int64_t now=GetTickCount64();
        const int64_t dt=now-lastTick;
        if(dt>3500)curve.resetWindow();
        lastTick=now; ++ticks;
        writing=false;
        Mode previousMode=mode;
        const bool ok=scan();
        const Fans prior=fan;
        fan=sensors.sample();
        transition=ok && mode==Auto && fanTransition(prior,fan,dt);
        base=transition?pwmBase(fan):baseFor(fan);
        int old=rpm,requested=0;
        const char* decision=!online?"offline":previousMode!=mode?"takeover":mode==Fixed?"fixed":"observe";
        Filter::Evidence evidence{};
        if(journal.enabled)journal.detail.observe(fan,old,now);
        if(online && reason==Offline)reason=Waiting;
        if(!online && mode==Observe)reason=Offline;
        auto& air=cfg.filter;
        bool wasDue=air.ageDue();
        if(online)air.seconds+=Interval;
        if(!wasDue&&air.ageDue())marker("hours_due");
        if(ok && mode==Auto){
            if(!fan.ok && !transition){
                if(errors++==0) record("sensor_lost");
            }else if(errors){errors=0;record("sensor_back");}
            const int index=binFor(fan);
            const int priorTrim=index>=0?curve.trim[index]:0;
            // The incomplete frame resets all measurement windows. Honor rising
            // PWM immediately and never decrease the pad during the transition.
            int goal=curve.next(fan,rpm);
            if(transition)goal=max(base,rpm);
            requested=goal;
            trim=curve.bin>=0?curve.trim[curve.bin]:0;
            decision=transition?"fan_transition":!fan.ok?"sensor_fallback":trim>priorTrim?"feedback_up":
                trim<priorTrim?"feedback_release":goal>rpm?(base<=rpm?"restore_trim":"demand_up"):
                goal<rpm?(base<rpm&&trim==0?"delayed_down":"trimmed_down"):
                curve.down?"delay":curve.evaluated?"evaluate":"hold";
            const bool applied=apply(goal,false,decision);
            if(!applied)decision="write_failed";
            if(applied&&!writing&&curve.good&&curve.bin>=0&&rpm==base+trim&&curve.stable>=30){
                int i=curve.bin;
                const bool alert=air.flagged;
                auto before=air.cell[i];
                air.observe(time(nullptr),i,trim,curve.avgCpu-SeatedCpu[i],curve.avgGpu-SeatedGpu[i],&evidence);
                if(journal.enabled&&evidence.seconds==300)
                    journal.detail.filterEvent(ticks,before.learning?"learn":"window",air,journal.capacity,i,&before,&evidence);
                if(!alert && air.flagged){marker("drift_due");record("filter_drift");persist();}
            }
        }
        if(journal.enabled)journal.detail.sample(ticks,dt,mode,decision,fan,online?packet[1]:0,old,base,trim,requested,rpm,curve,evidence,now);
        journal.add(fan,rpm,writing);
        if(journal.n>=60/Interval)record("minute");
        if(ticks==60/Interval||ticks%(300/Interval)==0){air.expire(time(nullptr));persist();}
    }
    void clean(){
        journal.detail.interrupt("clean");
        marker("clean_before");
        cfg.filter.clean();curve=Curve{};trim=0;
        marker("clean");
        record("clean");persist();
    }
    void stop(){
        if(!ready)return;
        journal.detail.interrupt("exit");
        record("exit");persist();ready=false;
    }
    wstring statusText() const {
        if(!online)return L"底座未连接或未开启，等待有效的 V16 回读";
        if(mode==Auto){
            if(transition)return L"内扇正在启停，按当前需求供气并等待测速";
            if(!fan.ok)return L"内扇读数异常，暂时按全速需求供气";
            if(curve.down)return L"需求正在下降，延迟降速以避免频繁变档";
            if(!fan.cpu && !fan.gpu)return L"两只内扇均已停转，保持自动最低档 500 RPM";
            if(!fan.gpu)return L"GPU 内扇已停转，跟随 CPU 内扇，暂停积灰判断";
            if(!fan.cpu)return L"CPU 内扇已停转，跟随 GPU 内扇，暂停积灰判断";
            if(binFor(fan)<0)return L"使用较高的内扇需求，当前组合不参与积灰判断";
            if(curve.good)return L"已获得稳定样本，按内扇转速偏差微调底座";
            return L"正在跟随内扇需求，等待稳定样本";
        }
        if(mode==Fixed)return L"保持固定档位，转动旋钮可随时接管";
        if(reason==Unexpected)return L"回读不符或检测到其他控制，已停止写入";
        if(reason==Suspended)return L"从休眠恢复后已暂停，请手动开启自动跟随";
        if(!fan.ok)return L"内扇读数不完整，请检查风扇状态和 CLEVO 驱动";
        if(packet[1]==0x88)return L"由物理旋钮控制，程序只读取数据";
        if(reason==Waiting)return L"等待重新启用，请选择自动跟随或固定档位";
        return L"仅监测，底座保持当前设定";
    }
};
} // namespace fc
