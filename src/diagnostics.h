#pragma once
#include "control.h"
#include "quiet.h"
#include "version.h"
#include "logfiles.h"
#include <charconv>
namespace fc {
inline const char* modeText(Mode m){return m==Auto?"auto":m==Fixed?"fixed":"observe";}
template<typename... V> inline string csv(const V&... values){
    string s;s.reserve(196);
    auto join=[&](const auto& item){
        if(!s.empty())s.push_back(',');
        if constexpr(is_integral_v<decay_t<decltype(item)>>){
            char digits[32]; // All CSV numbers are at most 64 bits, including the session ID.
            const auto end=to_chars(digits,digits+sizeof digits,+item).ptr;
            s.append(digits,end);
        }else s+=item;
    };
    (join(values),...);
    return s;
}
// Only uses data already collected by the controller. Never polls the hardware.
struct Diagnostics {
    const uint64_t session=sessionId();
    static constexpr const char* legacySamples="local_time,session,tick,dt_ms,mode,action,valid,cpu_raw,gpu_raw,cpu_rpm,gpu_rpm,cpu_temp_raw,gpu_temp_raw,hid_mode,pad_before,base,trim,requested,pad_after,bin_pct,stable_s,down_s,avg_cpu,avg_gpu,evaluated,filter_counted,extra_high,rpm_high,missed\r\n";
    static constexpr const char* samples151="local_time,session,tick,dt_ms,mode,action,valid,cpu_raw,gpu_raw,cpu_rpm,gpu_rpm,cpu_temp_raw,gpu_temp_raw,hid_mode,pad_before,base,trim,requested,pad_after,bin_pct,stable_s,down_s,avg_cpu,avg_gpu,evaluated,filter_counted,extra_high,rpm_high,cpu_period,gpu_period,missed\r\n";
    Stream raw{L"samples","local_time,session,tick,dt_ms,mode,action,valid,cpu_raw,gpu_raw,cpu_rpm,gpu_rpm,cpu_temp_raw,gpu_temp_raw,hid_mode,pad_before,base,trim,requested,pad_after,bin_pct,stable_s,down_s,avg_cpu,avg_gpu,evaluated,filter_counted,extra_high,rpm_high,cpu_period,gpu_period,quiet_rpm,trial_id,quiet_state,quiet_s,night_cool,missed\r\n",8*MiB,{samples151,legacySamples}};
    Stream actions{L"events","local_time,session,tick,mode,reason,old_pad,base,trim,requested,readback,write_ms,cpu_raw,gpu_raw,cpu_pre,gpu_pre,pre_n,avg_cpu,avg_gpu,open_cpu,open_gpu,outcome,after_ms,cpu_post,gpu_post,post_n,missed\r\n",3*MiB};
    Stream maintenance{L"filter","local_time,session,tick,event,bin_pct,run_s,period_h,qualified_s,high_s,mean_trim,ref_before,ref_after,score_before,score_after,learning_before,learning_after,alarm,limit_mib,version,missed\r\n",MiB};
    struct Point {Fans f;int rpm=0;uint64_t at=0;} prev[2]{};
    struct Change {
        string fields;
        int cp=0,gp=0,pad=0,c=0,g=0,n=0;
        uint64_t start=0,last=0;
    } active;
    size_t buffered()const{return raw.buffer.size()+actions.buffer.size()+maintenance.buffer.size();}
    void finish(const char* outcome,uint64_t now=GetTickCount64()){
        if(active.fields.empty())return;
        const auto& h=active;
        actions.add(h.fields+","+csv(outcome,now-h.start,h.n?(h.c+h.n/2)/h.n:-1,h.n?(h.g+h.n/2)/h.n:-1,h.n));
        active=Change{};
    }
    void interrupt(const char* why){
        finish(why);
        prev[0]=prev[1]=Point{};
    }
    // Match pre/post samples only when PWM, setpoint and measurement continuity agree.
    void observe(const Fans& f,int rpm,uint64_t now){
        if(prev[0].at&&now-prev[0].at>3500)interrupt("gap");
        auto& h=active;
        if(!h.fields.empty()){
            if(!f.ok||!rpm)finish("unavailable",now);
            else if(rpm!=h.pad)finish("pad_changed",now);
            else if(f.cp!=h.cp||f.gp!=h.gp)finish("pwm_changed",now);
            else if(now-h.last>3500)finish("gap",now);
            else{
                h.last=now;
                auto ms=now-h.start;
                if(ms>=7400){h.c+=f.cpu;h.g+=f.gpu;++h.n;}
                if(ms>=11400)finish(h.n>=3?"settled":"short",now);
            }
        }
    }
    void change(int seq,Mode mode,const char* reason,const Fans& f,int old,int base,int trim,
                int request,int ack,int latency,const Curve& curve,bool success,uint64_t started){
        finish("next_change",started);
        int c=f.cpu,g=f.gpu,n=f.ok?1:0;
        for(auto& p:prev){
            if(!p.f.ok||!f.ok||old!=p.rpm||p.f.cp!=f.cp||p.f.gp!=f.gp||started-p.at>5400)break;
            c+=p.f.cpu;g+=p.f.gpu;++n;
        }
        auto& h=active;
        h.start=h.last=started;h.cp=f.cp;h.gp=f.gp;h.pad=ack;
        int i=binFor(f);
        h.fields=csv(timestamp(),session,seq,modeText(mode),reason,old,base,trim,request,ack,latency,f.cp,f.gp,
                     n?(c+n/2)/n:-1,n?(g+n/2)/n:-1,n,curve.good?curve.avgCpu:-1,curve.good?curve.avgGpu:-1,
                     i>=0?OpenCpu[i]:-1,i>=0?OpenGpu[i]:-1);
        prev[0]=prev[1]=Point{};
        if(!success)finish("write_failed");
        else if(!f.ok)finish(!strcmp(reason,"fan_transition")?"fan_transition":"sensor_invalid");
    }
    void sample(int seq,int64_t dt,Mode mode,const char* reason,Fans f,int hid,int old,int base,int trim,
                int requested,int rpm,const Curve& curve,const Filter::Evidence& ev,uint64_t at,const Quiet& q={}){
        int ix=binFor(f);
        raw.add(csv(timestamp(),session,seq,dt,modeText(mode),reason,f.ok,f.cp,f.gp,f.cpu,f.gpu,
                    f.ct,f.gt,hid,old,base,trim,requested,rpm,ix>=0?Duty[ix]:-1,
                    curve.stable,curve.down,curve.good?curve.avgCpu:-1,curve.good?curve.avgGpu:-1,
                    curve.evaluated,ev.counted,ev.extra,ev.drift,f.cpuPeriod,f.gpuPeriod,
                    q.rpm,q.rpm?q.plan.started:0,q.event,q.seconds,q.nightCool));
        prev[1]=prev[0];prev[0]={f,old,at};
    }
    void filterEvent(int seq,const char* event,const Filter& f,int budget,int ix=-1,
                     const Filter::Cell* before=nullptr,const Filter::Evidence* ev=nullptr){
        const Filter::Cell empty{};
        const auto& b=before?*before:empty;
        const auto& a=ix>=0?f.cell[ix]:empty;
        maintenance.add(csv(timestamp(),session,seq,event,ix>=0?Duty[ix]:-1,f.seconds,f.serviceHours,
                ev?ev->seconds:a.total,ev?ev->high:a.high,ev&&ev->seconds?ev->sum/ev->seconds:-1,
                before?b.ref:-1,ix>=0?a.ref:-1,b.score,a.score,b.learning,a.learning,f.flagged,budget,FC_VERSION));
    }
};
} // namespace fc
