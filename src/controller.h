#pragma once
#include "devices.h"
#include "storage.h"
namespace fc {
enum Reason {Normal, ManualChange, Offline, Unexpected, Suspended, Waiting,
             AwaitPower, PoweredOff, WakeFailed};
template<class Hardware=Pad,class Source=Sensors>
struct App {
    Hardware pad; Source sensors;
    Curve curve;
    Quiet quiet;
    Settings cfg;
    Journal journal;
    Mode mode=Observe;
    Reason reason=Normal;
    Packet packet{};
    Fans fan{};
    bool online=false, saved=true,writing=false;
    bool resumePower=false,resumed=false;
    Mode pendingMode=Observe;
    int transition=0;
    int rpm=0,base=0,trim=0;
    int ticks=0,errors=0;
    bool ready=false;
    int64_t lastTick=0,lastSavedSeconds=-1;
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
        if(saved)lastSavedSeconds=cfg.filter.seconds;
        journal.flush();
    }
    void releaseQuiet(){
        // Never leave an unattended trial setting on a deliberate exit.
        if(mode==Auto&&online&&rpm>0&&rpm<500&&scan())
            apply(500,false,"quiet_release");
        quiet.reset();
    }
    bool setQuiet(int choice,time_t wall=time(nullptr)){
        QuietPlan plan;
        if(!plan.choose(choice,wall)||!saveQuiet(journal.dir,plan))return false;
        releaseQuiet();
        quiet.plan=plan;quiet.schedule(wall);
        marker(choice==QuietTrial?"trial_start":choice==QuietOff?"quiet_off":
               choice==QuietSteady?"quiet_a":"quiet_b");
        persist();return saved;
    }
    void pause(Reason why){
        if(why!=AwaitPower)pendingMode=Observe;
        if(why==Normal||why==Suspended)releaseQuiet();
        quiet.reset();
        transition=0;
        if(mode!=Observe||reason!=why||cfg.mode!=Observe){
            journal.detail.interrupt(why==ManualChange?"knob":why==Offline||why==AwaitPower?"offline":why==Unexpected?"conflict":why==Suspended?"sleep":"pause");
            if(journal.n) record("switch");
            mode=Observe;cfg.mode=Observe;reason=why;
            if(why==AwaitPower)curve.resetWindow();
            else curve=Curve{};
            trim=0;
            record(why==AwaitPower?"power_wait":why==PoweredOff?"power_off":why==WakeFailed?"wake_failed":
                   why==ManualChange?"manual":why==Offline?"offline":why==Unexpected?"conflict":why==Suspended?"sleep":"pause");
            persist();
        }
    }
    void setResumePower(bool enabled){
        resumePower=enabled;
        if(!enabled&&reason==AwaitPower)pause(Normal);
        marker(enabled?"power_recovery_on":"power_recovery_off");persist();
    }
    void disconnected(){
        bool arm=resumePower&&online&&mode!=Observe&&valid(packet)&&packet[1]==0x80;
        if(arm)pendingMode=mode;
        online=false;rpm=0;
        if(mode!=Observe)pause(arm?AwaitPower:Offline);
        else if(reason!=AwaitPower)reason=Offline;
    }
    bool standby()const{
        return !online&&(reason==PoweredOff||reason==WakeFailed)&&validStatus(packet)&&packet[3]==1;
    }
    bool resume(const Packet& next,Mode restore){
        const bool off=next[3]==1;
        Packet before=packet;
        // Login can precede the first USB enumeration. Only restore software
        // mode on a recognized device, with its own current lighting.
        if(!valid(before)){before=next;before[3]=0;checksum(before);}
        if(next[1]!=0x80||!pad.canWrite||(!off&&!sameControl(next,before))){
            online=!off;packet=next;rpm=online?setting(next):0;
            pause(off?PoweredOff:next[1]==0x88?ManualChange:Unexpected);return false;
        }
        if(off&&!pad.wake(before,next)){
            online=false;rpm=0;packet=next;pause(WakeFailed);return false;
        }
        packet=off?before:next;online=true;rpm=setting(packet);
        mode=restore;cfg.mode=restore;reason=Normal;errors=0;
        pendingMode=Observe;resumed=true;transition=0;
        if(journal.enabled)journal.detail.interrupt("power_resume");
        quiet.reset();curve.resetWindow();trim=0;
        if(off){writing=true;marker("power_on");}
        else marker("usb_return");
        return true;
    }
    bool scan(bool polling=false){
        Packet next{};
        if(!pad.readStatus(next)){
            if(polling&&pad.missing){disconnected();return false;}
            online=false;rpm=0;
            if(mode!=Observe||reason==AwaitPower)pause(Offline);
            else reason=Offline;
            return false;
        }
        if(polling&&resumePower&&reason==AwaitPower&&pendingMode!=Observe)
            return resume(next,pendingMode);
        if(polling&&resumePower&&next[3]&&mode!=Observe&&online)
            return resume(next,mode);
        if(next[3]){
            online=false;rpm=0;packet=next;
            if(mode!=Observe||reason==AwaitPower)pause(PoweredOff);
            else if(reason!=WakeFailed)reason=PoweredOff;
            return false;
        }
        // Keep the front dial and any changes made by another application authoritative.
        bool moved=online&&mode!=Observe&&!sameControl(next,packet);
        packet=next;rpm=setting(next);online=true;
        if(moved){pause(next[1]==0x88?ManualChange:Unexpected);return false;}
        return true;
    }
    bool manualPower(bool on,const char* source=nullptr){
        if(reason==AwaitPower||!pad.canWrite||(on?!standby():!online))return false;
        Packet desired=packet;desired[3]=on?0:1;checksum(desired);
        // Disarm first, even if the device accepts OFF but loses its reply.
        if(!on){
            pause(PoweredOff);
            if(!saved){reason=Unexpected;return false;}
        }
        if(!pad.accessory(packet,desired)){
            pause(Unexpected);scan();return false;
        }
        online=on;packet=desired;rpm=on?setting(packet):0;
        reason=on?Normal:PoweredOff;
        marker(source?source:on?"manual_power_on":"manual_power_off");persist();
        return true;
    }
    bool setLight(int packed){
        if(!online||!pad.canWrite||packed<0||packed>65535)return false;
        Packet desired=packet;
        if(!Light::unpack(packed).apply(desired))return false;
        if(desired==packet)return true;
        if(!pad.accessory(packet,desired))return false;
        packet=desired;marker("light_change");return true;
    }
    bool apply(int target,bool explicitRequest,const char* why){
        if(mode==Observe||!online)return false;
        if(target==300&&(mode!=Auto||!quiet.active||quiet.rpm!=300||!Quiet::stopped(fan)))return false;
        if(!explicitRequest&&packet[1]==0x88){pause(ManualChange);return false;}
        if(rpm==target && packet[1]==0x80)return true;
        Packet ack{};
        const auto started=GetTickCount64();
        bool accepted=pad.change(packet,target,ack);
        const int latency=int(GetTickCount64()-started);
        if(journal.enabled)
            journal.detail.change(ticks,mode,why,fan,rpm,base,trim,target,valid(ack)?setting(ack):-1,
                                  latency,curve,accepted,started);
        if(!accepted){
            if(!explicitRequest&&pad.missing&&resumePower&&mode!=Observe){
                disconnected();return false;
            }
            // A touch-off can race either the pre-write read or the ACK.
            // Leave recovery to the next poll, never resend a speed command.
            if(!explicitRequest&&resumePower&&mode!=Observe){
                Packet check{};
                if(pad.readStatus(check)&&check[3]&&check[1]==0x80){
                    // The speed may already have taken effect before touch-off.
                    // Adopt only our exact target, confirmed by two OFF frames.
                    if(ack==check&&setting(check)==target&&packet[1]==0x80){
                        packet[2]=check[2];checksum(packet);
                    }
                    disconnected();return false;
                }
            }
            // A unit that ignores level 0 or returns level 1 must not be
            // repeatedly driven to 0. Preserve all other ownership checks.
            if(target==300&&rpm==500&&(ack==packet||confirmed(packet,ack,325))){
                quiet.rejected=true;quiet.reset("rejected");
                packet=ack;rpm=setting(ack);
                if(rpm<500)apply(500,false,"level_zero_rejected");
                return false;
            }
            pause(Unexpected);scan();return false;
        }
        writing=true;packet=ack;rpm=setting(packet);
        return true;
    }
    bool select(Mode choice,bool explicitRequest=true,int fixedRequest=0){
        if(fixedRequest&&(choice!=Fixed||fixedRequest<FixedMin||fixedRequest>FixedMax||fixedRequest%25))return false;
        transition=0;
        if(choice==Observe){pause(Normal);return true;}
        // A stale tray command must not cancel a pending recovery.
        if(reason==AwaitPower)return false;
        quiet.reset();
        bool running=scan();
        if(!pad.canWrite||(!running&&!standby())){
            pause(online?Unexpected:Offline);return false;
        }
        if(!explicitRequest&&packet[1]==0x88){pause(ManualChange);return false;}
        if(!running&&!explicitRequest&&!resumePower)return false;
        journal.detail.interrupt("mode_switch");
        if(journal.n)record("switch");
        curve=Curve{};trim=0;errors=0;writing=false;
        fan=sensors.sample();
        base=baseFor(fan);
        if(!fan.ok&&choice==Auto&&(explicitRequest||!resumePower)){pause(Waiting);return false;}
        if(!running&&!manualPower(true,explicitRequest?"mode_power_on":"login_power_on"))return false;
        pendingMode=Observe;
        mode=choice;
        reason=Normal;
        const int target=choice==Auto?(fan.ok?base:max(base,rpm)):fixedRequest?fixedRequest:cfg.fixed;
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
        quiet.plan=loadQuiet(dir);quiet.schedule(time(nullptr));
        journal.capacity=cfg.capacity;
        marker("start");
        int previous=cfg.mode;
        scan();fan=sensors.sample();base=baseFor(fan);ready=true;
        lastTick=GetTickCount64();
        if(request==Auto||request==Fixed)select(Mode(request));
        else if(login&&previous!=Observe&&(online||(resumePower&&standby()))&&packet[1]==0x80)
            select(Mode(previous),false);
        else if(login&&previous!=Observe&&resumePower&&!online&&pad.missing){
            pendingMode=Mode(previous);pause(AwaitPower);
        }
        else {
            cfg.mode=Observe;
            if(!online&&reason!=PoweredOff)reason=Offline;
            else if(online&&packet[1]==0x88)reason=ManualChange;
        }
        record("start");persist();
    }
    void tick(int64_t now=GetTickCount64(),time_t wall=time(nullptr)){
        if(!ready)return;
        if(quiet.schedule(wall))marker(quiet.rpm==300?"trial_b":quiet.rpm?"trial_a":"trial_end");
        const int64_t dt=now-lastTick;
        if(dt>3500)curve.resetWindow();
        lastTick=now; ++ticks;
        writing=false;
        Mode previousMode=mode;
        resumed=false;
        const bool ok=scan(true);
        const bool restored=resumed&&ok;
        const Fans prior=fan;
        fan=sensors.sample();
        transition=ok&&mode==Auto&&!restored?fanTransition(prior,fan,dt,transition):0;
        base=transition?pwmBase(fan):baseFor(fan);
        int old=rpm,requested=0;
        const char* decision=!online?"offline":previousMode!=mode?"takeover":mode==Fixed?"fixed":"observe";
        Filter::Evidence evidence{};
        if(journal.enabled)journal.detail.observe(fan,old,now);
        if(online&&(reason==Offline||reason==PoweredOff||reason==WakeFailed))reason=Waiting;
        if(!online&&mode==Observe){
            if(reason==AwaitPower)decision="power_wait";
            else if(reason==PoweredOff)decision="power_off";
            else if(reason==WakeFailed)decision="wake_failed";
            else reason=Offline;
        }
        auto& air=cfg.filter;
        bool wasDue=air.ageDue();
        if(online)air.seconds+=Interval;
        if(!wasDue&&air.ageDue())marker("hours_due");
        if(restored&&mode==Fixed){
            requested=cfg.fixed;decision="power_resume";
            if(apply(requested,false,decision)){record("power_resume");persist();}
            else decision="write_failed";
        }
        if(ok && mode==Auto){
            if(!fan.ok && !transition){
                if(errors++==0) record("sensor_lost");
            }else if(errors){errors=0;record("sensor_back");}
            const int index=binFor(fan);
            const int priorTrim=index>=0?curve.trim[index]:0;
            // The incomplete frame resets all measurement windows. Honor rising
            // PWM immediately and never decrease the pad during the transition.
            int goal=restored?(fan.ok?base+priorTrim:max(base,rpm)):curve.next(fan,rpm,dt>=1000&&dt<=2500);
            if(transition)goal=max(base,rpm);
            // Filter age and drift are advisory. Neither changes fan demand.
            goal=quiet.next(fan,rpm,goal,dt,now,wall);
            requested=goal;
            trim=restored?priorTrim:curve.bin>=0?curve.trim[curve.bin]:0;
            decision=restored?"power_resume":transition==PassivePulse?"tach_pulse":transition==FinalCheck?"fan_settling":
                transition?"fan_transition":!fan.ok?"sensor_fallback":curve.fastDrop?"peak_down":
                quiet.active?(goal==rpm?"quiet_hold":goal>rpm?"quiet_raise":"quiet_enter"):rpm<500?"quiet_exit":trim>priorTrim?"feedback_up":
                trim<priorTrim?"feedback_release":goal>rpm?(base<=rpm?"restore_trim":"demand_up"):
                goal<rpm?(base<rpm&&trim==0?"delayed_down":"trimmed_down"):
                curve.down?"delay":curve.evaluated?"evaluate":"hold";
            const bool applied=apply(goal,false,decision);
            if(!applied)decision="write_failed";
            if(restored&&applied){record("power_resume");persist();}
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
        if(journal.enabled)journal.detail.sample(ticks,dt,mode,decision,fan,online?packet[1]:0,old,base,trim,requested,rpm,curve,evidence,now,quiet);
        journal.add(fan,rpm,writing);
        if(journal.n>=60/Interval)record("minute");
        if(ticks==60/Interval||ticks%(300/Interval)==0){
            // Settings changes are saved immediately. While off or disconnected
            // no new filter samples accrue, but enabled logs still need flushing.
            if(!saved||air.seconds!=lastSavedSeconds){air.expire(time(nullptr));persist();}
            else if(journal.buffered()||journal.failed)journal.flush();
        }
    }
    void clean(){
        releaseQuiet();
        journal.detail.interrupt("clean");
        marker("clean_before");
        cfg.filter.clean();curve=Curve{};trim=0;
        marker("clean");
        record("clean");persist();
    }
    void stop(){
        if(!ready)return;
        releaseQuiet();
        journal.detail.interrupt("exit");
        record("exit");persist();ready=false;
    }
    wstring statusText() const {
        if(reason==AwaitPower)return pendingMode==Fixed?L"重连后将核对状态并恢复固定档位":L"重连后将核对状态并恢复自动跟随";
        if(reason==PoweredOff)return L"底座已关闭，可选择调速模式或在电源与灯光页开机";
        if(reason==WakeFailed)return L"开机未确认，请检查供电并手动开启底座";
        if(!online)return L"底座未连接或未开启，等待有效的 V16 回读";
        if(mode==Auto){
            if(transition==PassivePulse)return L"GPU 内扇未请求转动，保持供气并复核测速";
            if(transition==FinalCheck)return L"低温启停，保持供气并等待最后一次测速确认";
            if(transition==Coasting)return fan.cpu<0?L"CPU 内扇占空比已归零，等待测速稳定":L"GPU 内扇占空比已归零，等待测速稳定";
            if(transition)return L"内扇正在启停，按当前需求供气并等待测速";
            if(!fan.ok)return L"内扇读数异常，暂时按全速需求供气";
            if(curve.fastDrop)return L"内扇需求已连续回落，底座提前降低 150 RPM";
            if(quiet.active)return format(L"静音 %ls 组 · %ls，底座设定 %d RPM",
                quiet.rpm==325?L"A":L"B",!fan.cpu?L"双扇停转":!fan.gpu?L"仅 CPU 内扇运行":L"双扇低速",rpm);
            if(quiet.rpm&&quiet.since>=0)return format(L"低需求持续 %d 秒，满 %d 秒后进入静音档",quiet.seconds,
                !fan.cpu?120:!fan.gpu&&Quiet::night(time(nullptr))?60:16);
            if(quiet.rpm==300&&quiet.rejected&&!fan.cpu&&!fan.gpu)return L"未确认 300 RPM 回读，已保留常规供气";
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
