#include "src/controller.h"
#include "src/bridge.h"
#include "src/efficiency.h"
#include <cassert>
#include <cstdio>
using namespace fc;
struct MockPad {
    Packet p{0,136,4,0,129,1,3,20,218};
    bool canWrite=true,ok=true,fail=false,clamp300=false;
    int writes=0,wakes=0,edits=0;
    bool missing=false,offDuringAck=false;
    bool readStatus(Packet& r){r=p;return ok&&!missing&&validStatus(p);}
    bool accessory(const Packet& old,Packet& target){
        Packet cmd{};
        if(!canWrite||p!=old||!ok||missing||!accessoryCommand(old,target,cmd))return false;
        ++edits;
        if(fail)return false;
        p=target;return true;
    }
    bool wake(Packet& before,const Packet& off){
        Packet cmd{};
        if(!canWrite||!ok||missing||p!=off||!wakeCommand(before,off,cmd))return false;
        ++wakes;if(fail)return false;
        p=before;return true;
    }
    bool read(Packet& r){r=p;return ok;}
    bool change(Packet old,int val,Packet& r){
        ++writes;
        if(fail||!sameControl(old,p)||!encode(p,clamp300&&val==300?325:val,p))return false;
        p[1]=128;
        if(offDuringAck){offDuringAck=false;p[3]=1;p[4]=128;}
        p[8]=255;
        for(int j=0;j<8;j++)p[8]-=p[j];
        r=p;return confirmed(old,r,val);
    }
};
struct MockSource {
    Fans f{3350,2940,102,102,45,20,true};
    Fans sample(){return f;}
};
using Fake=App<MockPad,MockSource>;
static void testOverview(){
    History h;
    assert(!h.size&&!h.current(0)&&h.nearest(0)==-1);
    Fans live{3346,2940,102,102,45,20,true};
    for(int j=0;j<80;++j)h.add(1000+j*2000,500,live);
    assert(h.size==61&&h.latest().at==159000&&h.ago(60).at==39000);
    assert(h.current(60)&&!h.current(61)&&!h.current(-1));
    assert(h.nearest(0)==0&&h.nearest(120000)==60&&h.nearest(6100)==3);
    assert(h.ceiling()==4000&&History::continuous(h.ago(1),h.latest()));
    Fans one{6528,0,255,0,70,0,true};
    h.add(175000,0,one);
    assert(h.latest().gpu==0&&h.latest().pad==-1&&h.ceiling()==8000);
    assert(!History::continuous(h.ago(1),h.latest())&&h.nearest(8000)==-1);
    assert(!h.current(60)&&h.current(53));
    h.add(10,500,Fans{});
    assert(h.size==1&&h.latest().pad==500&&h.latest().cpu==-1&&h.latest().gpu==-1);
    assert(isPage(Home)&&isPage(Control)&&isPage(Care)&&isPage(Options)&&!isPage(Follow));
    Fake mock;mock.mode=Auto;mock.online=true;mock.fan=live;mock.rpm=mock.base=500;
    PanelState snapshot;Panel panel(snapshot);snapshot.history=h;snapshot.capture(mock,true);
    assert(snapshot.history.size==1&&panel.explanation().find(L"40%")!=wstring::npos);
    mock.curve.down=12;snapshot.capture(mock,true);
    assert(panel.explanation().find(L"4 秒")!=wstring::npos);
    mock.fan=Fans{};snapshot.capture(mock,true);
    assert(panel.explanation()==mock.statusText());
    panel.page=Control;panel.arrange();
    auto enabled=[&](int id){for(auto &b:panel.items)if(b.id==id)return b.enabled;return false;};
    assert(enabled(Lock)&&!enabled(Follow)&&enabled(Pause));
    assert(panel.fixedCaption()==L"与当前设定相同");
    snapshot.cfg.fixed=panel.draft=525;
    assert(panel.fixedCaption()==L"已保存  ·  当前 500 RPM");
    panel.draft=550;assert(panel.fixedCaption().find(L"新值未应用")!=wstring::npos);
    panel.draft=500;
    snapshot.mode=Fixed;panel.arrange();assert(!enabled(Lock));
    assert(panel.fixedCaption()==L"此档位已生效");
    panel.draft=525;panel.arrange();assert(enabled(Lock)&&snapshot.rpm==500&&mock.pad.writes==0);
    snapshot.online=false;panel.arrange();assert(!enabled(Lock)&&!enabled(Once));
    panel.page=Home;panel.arrange();for(auto& b:panel.items)assert(isPage(b.id)||b.id==Exit||b.id==Hide);
    puts("PASS history, time gaps, stopped vs missing, read-only overview, manual draft and offline controls");
}
static void testWorker(){
    GROUP_AFFINITY before{},after{};
    HANDLE thread=GetCurrentThread();
    assert(GetThreadGroupAffinity(thread,&before));
    bool accepted=requestEcoQoS();
    assert(GetThreadGroupAffinity(thread,&after));
    assert(before.Mask==after.Mask && before.Group==after.Group);
    if(accepted){
        THREAD_POWER_THROTTLING_STATE s{};
        s.Version=THREAD_POWER_THROTTLING_CURRENT_VERSION;
        if(GetThreadInformation(thread,ThreadPowerThrottling,&s,sizeof(s))){
            assert((s.ControlMask & s.StateMask & THREAD_POWER_THROTTLING_EXECUTION_SPEED)!=0);
        }
    }
    assert(validFixed(325)&&validFixed(1500)&&!validFixed(0)&&!validFixed(501)&&!validFixed(1525));
    Fake f;f.online=true;f.mode=Auto;f.fan=MockSource{}.f;
    f.cfg.capacity=512;f.rpm=600;f.cfg.filter.seconds=123;f.journal.pending="abc";
    PanelState copy;copy.capture(f,true);f.cfg.capacity=64;
    assert(copy.mode==Auto && copy.pending==3 && copy.cfg.capacity==512 && copy.canHide);
    assert(copy.cfg.filter.seconds==123 && copy.rpm==600 && copy.fan.gp==102 && copy.status[0]);
    printf("PASS worker: EcoQoS=%s, affinity unchanged, panel snapshot, input limits\n",
           accepted?"accepted":"default");
}
static Fans report(int c,int g,int cp,int gp,int temp=40,int status=12){
    unsigned char data[22]{};
    data[2]=c>>8;data[3]=c&255;data[4]=g>>8;data[5]=g&255;
    data[16]=cp;data[19]=gp;data[18]=temp;data[21]=20;
    return decodeFans(status,data);
}
static void testFanStops(){
    // Reproduce two raw frames from this laptop, before and after dGPU disable.
    auto asleep=report(688,0,102,0,39),off=report(954,0,71,0);
    for(const auto& f:{asleep,off}){
        assert(f.ok && f.cpu>0 && f.gpu==0 && !f.gp);
        assert(baseFor(f)==500 && binFor(f)==-1);
    }
    assert(asleep.cpu==3134 && off.cpu==2260);
    auto gpuOnly=report(0,455,0,179);
    auto cpuOnly=report(365,0,217,0);
    auto stopped=report(0,0,0,0);
    assert(gpuOnly.ok && !gpuOnly.cpu && baseFor(gpuOnly)==800);
    assert(cpuOnly.ok && !cpuOnly.gpu && baseFor(cpuOnly)==950);
    assert(stopped.ok && baseFor(stopped)==500 && binFor(stopped)==-1);
    assert(!decodeFans(12,nullptr).ok);
    for(auto bad:{report(0,0,0,0,0),report(0,0,0,0,255),report(688,0,102,0,39,-1),
                  report(688,0,102,102),report(688,735,102,0),report(0,735,102,102),
                  report(688,735,0,102),report(199,0,71,0),report(0,6001,0,102),
                  report(65535,65535,0,0)}){
        assert(!bad.ok && baseFor(bad)==1100 && binFor(bad)==-1);
        Curve c;assert(c.next(bad,500)==1100 && c.next(bad,1225)==1225);
    }
    assert(report(688,0,102,102).cpu==asleep.cpu && report(688,0,102,102).gpu<0);
    Fake a;
    a.ready=true;a.mode=Auto;a.cfg.mode=Auto;
    a.pad.p[1]=128;a.pad.p[2]=32;
    a.pad.p[8]=255;for(int j=0;j<8;j++)a.pad.p[8]-=a.pad.p[j];
    a.sensors.f=asleep;a.curve.trim[0]=125;
    for(int i=0;i<7;i++)a.tick();
    assert(a.rpm==1100 && a.curve.down==14);
    a.tick();assert(a.rpm==1000);
    a.sensors.f=off;
    for(int i=0;i<65;i++)a.tick();
    assert(a.rpm==500 && !a.trim && !a.curve.good && a.mode==Auto);
    assert(a.statusText().find(L"GPU 内扇已停转")!=wstring::npos);
    for(const auto& cell:a.cfg.filter.cell)assert(!cell.total && !cell.score);
    a.sensors.f=gpuOnly;a.tick();assert(a.rpm==800);
    a.sensors.f=cpuOnly;a.tick();assert(a.rpm==950);
    a.sensors.f=stopped;for(int i=0;i<40;i++)a.tick();
    assert(a.rpm==500 && !a.errors);
    // Replay the observed mixed-mode switch. GPU drive rises one tick
    // before a usable tach reading. An already-running fan gets no grace.
    assert(a.curve.trim[0]==125); // single-channel operation preserved the old correction
    a.curve.trim[0]=0; // no correction was present in the recorded event
    a.sensors.f=report(700,0,101,0);a.tick();
    a.sensors.f=report(670,0,102,58);a.tick();
    assert(a.transition && a.rpm==500 && !a.errors && !a.curve.good);
    assert(a.journal.detail.raw.buffer.find(",fan_transition,0,102,58,")!=string::npos);
    assert(!fanTransition(asleep,a.sensors.f,4000));
    assert(!fanTransition(asleep,Fans{},2000));
    assert(!fanTransition(asleep,report(0,0,102,58),2000));
    a.sensors.f=report(676,951,102,102);a.tick();
    assert(!a.transition && !a.errors && a.rpm==500);
    a.sensors.f=report(676,960,102,0);a.tick();
    assert(a.transition && a.rpm==500);
    a.sensors.f=off;a.tick();
    a.sensors.f=report(688,0,102,179);a.tick();
    assert(a.transition && !a.errors && a.rpm==800);
    a.sensors.f=report(688,0,102,102);a.tick();
    assert(!a.transition && a.rpm==1100 && a.errors==1);
    assert(!fanTransition(MockSource{}.f,a.sensors.f,2000));
    assert(fanTransition(gpuOnly,report(0,455,102,179),2000));
    a.sensors.f=off;for(int i=0;i<48;i++)a.tick();
    assert(a.rpm==500 && !a.errors);
    a.sensors.f=report(329,344,255,255);a.tick();
    assert(a.rpm==1100 && a.curve.bin==4);
}
static void testStopGrace(){
    const Fans running=report(660,750,102,102),stopping=report(660,1240,102,0);
    const Fans off=report(660,0,102,0),starting=report(660,0,102,58);
    assert(stopping.gpuPeriod==1240&&stopping.cpuPeriod==660&&stopping.gpu==-1&&!stopping.ok);
    Fake a;
    a.ready=true;a.mode=Auto;a.cfg.mode=Auto;
    Packet ack{};
    assert(a.pad.change(a.pad.p,500,ack));
    const int initialWrites=a.pad.writes;
    auto tick=[&](Fans f){a.sensors.f=f;a.tick();};
    tick(running);tick(stopping);
    assert(a.transition==1&&a.rpm==500&&!a.errors);
    tick(stopping);
    assert(a.transition==2&&a.rpm==500&&!a.errors&&!a.curve.good&&!a.curve.down);
    assert(a.statusText().find(L"GPU")!=wstring::npos);
    assert(a.journal.detail.raw.buffer.find(",660,1240,0,0,off,0,0,0\r\n")!=string::npos);
    tick(off);
    assert(!a.transition&&a.fan.ok&&!a.errors&&a.fan.gpu==0);
    tick(starting);assert(a.transition==1);
    tick(stopping);assert(a.transition==2&&a.rpm==500);
    tick(off);assert(!a.transition&&!a.errors&&a.pad.writes==initialWrites);
    // An isolated GPU pulse uses a separate, bounded path without a PWM edge.
    assert(fanTransition(off,stopping,2000)==PassivePulse);
    assert(!fanTransition(stopping,stopping,2000,0));
    assert(!fanTransition(stopping,stopping,3501,1));
    assert(!fanTransition(stopping,stopping,2000,2));
    assert(fanTransition(stopping,starting,2000,1)==3);
    assert(!fanTransition(starting,starting,2000,1));
    assert(!fanTransition(stopping,report(660,1240,102,0,255),2000,1));
    assert(!fanTransition(stopping,report(660,1240,0,0),2000,1));
    assert(!fanTransition(stopping,report(660,0,0,0),2000,1));
    assert(!fanTransition(stopping,Fans{},2000,1));
    Fans cpuStop=report(930,0,0,0);
    assert(fanTransition(off,cpuStop,2000)==1);
    assert(fanTransition(cpuStop,cpuStop,2000,1)==2);
    assert(!fanTransition(cpuStop,cpuStop,2000,2));
    tick(running);tick(stopping);
    tick(report(400,1620,204,0));
    assert(a.transition==2&&a.rpm==900&&!a.errors);
    tick(stopping);
    assert(!a.transition&&a.errors==1&&a.rpm==1100);
    tick(stopping);assert(!a.transition&&a.errors==2&&a.rpm==1100);
    tick(off);assert(!a.errors&&a.rpm==1100);
    tick(running);tick(stopping);tick(stopping);
    assert(a.transition==2&&a.rpm==1100&&!a.curve.down);
    tick(Fans{});assert(!a.transition&&a.errors==1&&a.rpm==1100);
    tick(running);tick(stopping);
    a.lastTick=GetTickCount64()-4000;tick(stopping);
    assert(!a.transition&&a.errors==1);
    tick(running);tick(stopping);a.pause(Suspended);
    assert(!a.transition&&a.mode==Observe);
    puts("PASS bounded spin-down, aborted start, same-channel check, demand rise, timeout and fallback");
}
static void testColdTail(){
    Fake a;
    a.ready=true;a.mode=Auto;a.cfg.mode=Auto;a.lastTick=1000;
    Packet ack{};assert(a.pad.change(a.pad.p,500,ack));
    auto tick=[&](Fans f){a.sensors.f=f;a.tick(a.lastTick+2000);};
    // 2026-12-21 05:57:45. Short start, two slowing pulses, zero.
    const auto still=report(0,0,0,0,36),edge=report(0,0,56,0,40);
    const auto coast=report(2434,0,0,0,35),tail=report(9158,0,0,0,36);
    tick(still);tick(edge);tick(coast);tick(tail);
    assert(a.transition==3&&a.rpm==500&&!a.errors&&!a.fan.ok&&!a.curve.good);
    assert(a.journal.detail.raw.buffer.find(",fan_settling,0,")!=string::npos);
    tick(still);assert(!a.transition&&a.rpm==500&&a.pad.writes==1);
    // 03:44:19. Restart on the same side before tachometer stabilization.
    auto run=report(674,0,102,0,36),stop=report(4778,0,0,0,36);
    tick(run);tick(stop);tick(report(0,0,62,0,40));
    assert(a.transition==3&&a.rpm==500&&!a.errors);
    tick(report(1240,0,81,0,36));assert(!a.transition&&a.rpm==500);
    assert(!fanTransition(coast,tail,2501,2));
    assert(!fanTransition(coast,report(65535,0,0,0,35),2000,2));
    assert(fanTransition(coast,report(29,0,0,0,35),2000,2)==FinalCheck);
    assert(!fanTransition(coast,report(9158,0,0,0,43),2000,2));
    assert(!fanTransition(coast,report(9158,410,0,204,36),2000,2));
    assert(!fanTransition(coast,report(0,9158,0,0,36),2000,2));
    assert(!fanTransition(coast,report(0,0,102,0,36),2000,2));
    assert(!fanTransition(still,tail,2000));
    assert(!fanTransition(coast,Fans{},2000,2));
    tick(still);tick(edge);tick(coast);tick(tail);tick(tail);
    assert(!a.transition&&a.errors==1&&a.rpm==1100);
    assert(!fanTransition(tail,edge,2000,3));
    tick(still);tick(edge);tick(coast);tick(tail);tick(report(320,340,255,255,74));
    assert(a.rpm>=1100&&!a.transition&&!a.errors);
    puts("PASS cold stop tail and restart, bounded wait, demand priority, invalid and hot fallback");
}
static void testPassivePulse(){
    const auto single=report(671,0,102,0,45),pulse=report(671,1425,102,0,38);
    const auto coast=report(677,6382,102,0,38);
    Fake a; a.ready=true;a.mode=Auto;a.cfg.mode=Auto;a.lastTick=1000;
    Packet ack{};assert(a.pad.change(a.pad.p,500,ack));
    auto tick=[&](Fans f){a.sensors.f=f;a.tick(a.lastTick+2000);};
    tick(single);tick(pulse);
    assert(a.transition==PassivePulse&&a.rpm==500&&!a.fan.ok&&!a.errors);
    assert(a.journal.detail.raw.buffer.find(",tach_pulse,0,")!=string::npos);
    tick(coast);assert(a.transition==FinalCheck&&a.rpm==500);
    tick(single);assert(!a.transition&&a.rpm==500&&a.pad.writes==1);
    tick(pulse);tick(pulse);assert(!a.transition&&a.rpm==1100&&a.errors==1);
    assert(!fanTransition(pulse,coast,2000,FinalCheck));
    assert(!fanTransition(single,coast,2000));
    assert(!fanTransition(single,report(671,1425,102,0,43),2000));
    assert(!fanTransition(single,report(571,1425,119,0,38),2000));
    assert(!fanTransition(single,report(671,29,102,0,38),2000));
    assert(!fanTransition(single,pulse,2501));
    assert(!fanTransition(pulse,report(677,65535,102,0,38),2000,PassivePulse));
    assert(!fanTransition(pulse,report(677,0,102,52,38),2000,PassivePulse));
    const auto stop=report(1517,0,0,0,36),slow=report(13431,0,52,0,40);
    assert(fanTransition(stop,slow,2000,PwmEdge)==FinalCheck);
    assert(!fanTransition(stop,report(13431,0,102,0,40),2000,PwmEdge));
    assert(!fanTransition(stop,report(29,0,0,0,37),2000,Coasting));
    auto shortPulse=report(29,0,0,0,35);
    assert(fanTransition(stop,shortPulse,2000,PwmEdge)==Coasting);
    assert(!fanTransition(shortPulse,shortPulse,2000,Coasting));
    assert(!fanTransition(stop,report(29,755,0,102,35),2000,Coasting));
    puts("PASS isolated unpowered GPU pulse, short CPU tail, slow restart and bounded fault path");
}
static void testPeakRelease(){
    const auto low=report(674,750,102,102,49),high=report(386,367,202,255,66);
    Fake a;a.ready=true;a.mode=Auto;a.cfg.mode=Auto;a.lastTick=1000;
    Packet ack{};assert(a.pad.change(a.pad.p,500,ack));
    auto tick=[&](Fans f,int dt=2000){a.sensors.f=f;a.tick(a.lastTick+dt);};
    tick(high);assert(a.rpm==1100);
    tick(low);tick(low);assert(a.rpm==1100&&a.curve.waitRemaining(low,500)==2);
    tick(low);assert(a.rpm==950&&a.curve.fastDrop&&!a.curve.down);
    assert(a.journal.detail.raw.buffer.find(",peak_down,1,")!=string::npos);
    tick(high);assert(a.rpm==1100&&!a.curve.fastDrop);
    tick(low);tick(low);tick(Fans{});assert(a.rpm==1100&&a.errors&&!a.curve.surplus);
    tick(low);tick(low);tick(low,4000);assert(a.rpm==1100&&!a.curve.surplus);
    tick(low);tick(low);tick(report(674,750,102,102,81));assert(a.rpm==1100&&!a.curve.surplus);
    tick(high);
    auto hot=low;hot.gt=76;
    tick(low);tick(low);tick(hot);assert(a.rpm==1100&&!a.curve.surplus);
    tick(high);tick(low);tick(low);tick(report(390,420,204,204,55));
    assert(a.rpm==1100&&!a.curve.surplus);
    tick(high);tick(low);tick(low);tick(report(674,750,102,102,70));
    assert(a.rpm==1100&&!a.curve.fastDrop);
    tick(report(500,750,166,102,60));assert(a.rpm==1100&&!a.curve.fastDrop);
    tick(low);assert(a.rpm==950&&a.curve.fastDrop);
    tick(low);tick(low);tick(low);assert(a.rpm==800);
    for(int i=0;i<7;++i)tick(low);
    assert(a.rpm==800);tick(low);assert(a.rpm==700);
    Curve c;c.trim[0]=125;
    for(int i=0;i<3;++i)assert(c.next(low,900)==900&&!c.fastDrop);
    puts("PASS high plateau release, rebound, trim, heat, gaps, demand and sensor priority");
}
static void testQuiet(const wstring& dir){
    tm local{};local.tm_year=126;local.tm_mon=11;local.tm_mday=27;local.tm_isdst=-1;
    const time_t midnight=mktime(&local);
    assert(!Quiet::night(midnight-1)&&Quiet::night(midnight)&&Quiet::night(midnight+7*3600-1)&&!Quiet::night(midnight+7*3600));
    for(int arm:{QuietSteady,QuietFast}){
        Quiet q;assert(q.plan.choose(arm,midnight));q.schedule(midnight);
        int pad=500;
        int64_t clock=0;
        auto advance=[&](int n,int period=655,int temp=39,time_t day=0){
            while(n--){
                clock+=2000;
                pad=q.next(report(period,0,102,0,temp),pad,500,2000,clock,midnight+day);
            }
            return pad;
        };
        const int target=arm==QuietFast?400:475;
        assert(advance(30)==500&&!q.nightCool);
        assert(advance(1)==target&&q.nightCool);
        assert(advance(250)==target&&q.nightCool);
        assert(advance(1,655,43)==target&&q.nightCool&&q.warmFrame);
        assert(advance(1)==target&&!q.warmFrame);
        assert(advance(2,655,43)==475&&!q.nightCool);
        assert(advance(30)==475&&!q.nightCool);
        assert(advance(1)==target&&q.nightCool);
        assert(advance(30,635)==475&&!q.nightCool);
        assert(advance(35)==target&&q.nightCool);
        assert(advance(1,655,47)==475&&!q.nightCool);
        assert(advance(31)==target&&q.nightCool);
        assert(advance(1,620)==500&&!q.active&&!q.nightCool);
        assert(advance(31)==target&&q.nightCool);
        assert(advance(1,655,39,7*3600)==475&&!q.nightCool);
        assert(advance(1,655,51)==500);
    }
    const time_t start=1798280000,change=start+QuietPlan::Arm,end=change+QuietPlan::Arm;
    QuietPlan p;
    assert(!p.choose(99,start)&&!p.choose(QuietTrial,0));
    assert(p.choose(QuietTrial,start)&&saveQuiet(dir,p));
    assert(loadQuiet(dir).target(change)==300&&p.target(start-1)==0&&p.target(end)==0);
    assert(p.target(start)==325&&p.target(change-1)==325&&p.target(end-1)==300);
    ++p.end;assert(!p.valid()&&!saveQuiet(dir,p));
    Fake a;
    const auto stopped=report(0,0,0,0,35),low=report(900,1040,71,71,43);
    const auto single=report(655,0,102,0,43),dual=report(655,750,102,102);
    a.ready=true;a.mode=Auto;a.cfg.mode=Auto;a.lastTick=2000;
    a.journal.dir=dir;a.journal.enabled=false;a.quiet.plan=loadQuiet(dir);
    Packet ack{};assert(a.pad.change(a.pad.p,500,ack));
    time_t wall=start;
    auto run=[&](Fans f,int n=1){
        a.sensors.f=f;
        while(n--){a.tick(a.lastTick+2000,wall);wall+=2;}
        return a.rpm;
    };
    assert(!validFixed(300)&&!a.select(Fixed,true,300));
    assert(run(stopped,60)==500&&run(stopped)==325);
    assert(run(report(0,0,0,0,37))==500);
    assert(run(stopped,61)==325&&run(single)==500&&run(single,32)==475);
    assert(run(dual)==500&&run(dual,10)==500);
    assert(run(low,8)==500&&run(low)==400);
    assert(run(report(875,1000,82,82),10)==450);
    assert(run(report(830,970,92,92),10)==475);
    assert(run(report(900,980,71,82),12)==500);
    assert(run(low,9)==400);
    auto& filter=a.cfg.filter;
    int unchanged=a.pad.writes;
    filter.seconds=filter.serviceHours*3600-Interval;
    assert(!filter.alerts()&&run(low)==400&&filter.alerts()==1);
    filter.flagged=true;
    assert(run(low,160)==400&&filter.alerts()==3&&a.pad.writes==unchanged);
    filter.flagged=false;assert(run(low,9)==400);
    a.lastTick+=2000;a.sensors.f=low;a.tick(a.lastTick+4000,wall);
    assert(a.rpm==500&&!a.quiet.active);
    wall=change;
    assert(run(low,9)==375);
    assert(run(stopped,62)==300&&a.packet[2]==0&&a.packet[3]==0);
    int writes=a.pad.writes;
    assert(run(stopped,55)==300&&a.pad.writes==writes);
    assert(run(report(0,0,102,0,37))==500&&a.transition==1);
    assert(run(report(400,440,179,179,70))==800);
    assert(run(stopped,90)==300&&run(Fans{})==1100);
    assert(run(stopped,120)==300);
    wall=end;assert(run(stopped)==500&&a.quiet.rpm==0);
    assert(a.setQuiet(QuietFast,wall));
    a.pad.clamp300=true;
    assert(run(stopped,65)==500&&a.quiet.rejected&&a.mode==Auto);
    writes=a.pad.writes;
    assert(run(stopped,70)==500&&a.pad.writes==writes);
    assert(run(low,9)==375);
    a.pause(Suspended);
    assert(a.mode==Observe&&a.rpm==500);
    assert(a.select(Auto)&&run(low,9)==375);
    a.pad.p=MockPad{}.p;writes=a.pad.writes;
    assert(run(low)==400&&a.reason==ManualChange&&a.pad.writes==writes);
    assert(a.select(Auto)&&run(low,9)==375);
    assert(a.setQuiet(QuietOff,wall)&&a.rpm==500&&run(low,15)==500);
    assert(a.setQuiet(QuietSteady,wall)&&run(low,9)==400);
    a.stop();assert(a.rpm==500);
    assert(DeleteFileW((dir+L"\\quiet.bin").c_str()));
    assert(DeleteFileW((dir+L"\\state.bin").c_str()));
    puts("PASS quiet A/B, deadlines, exact duties, wake, gap, clamp, dial, exit and fallback");
}
static void testSampleUpgrade(const wstring& dir){
    Diagnostics d;
    const auto current=partName(dir,L"samples",0),archive=partName(dir,L"samples",1);
    string old="old-data\r\n";
    assert(appendCSV(dir,L"samples",d.legacySamples,old,1024,4));
    d.raw.add("new-data");
    assert(d.raw.flush(dir,4)&&knownLog(current,d.raw.header)&&knownLog(archive,d.legacySamples));
    auto contents=[](const wstring& path){
        FILE* f=_wfopen(path.c_str(),L"rb");assert(f);
        char buf[1024];size_t n=fread(buf,1,sizeof(buf),f);fclose(f);return string(buf,n);
    };
    assert(contents(archive)==string(d.legacySamples)+"old-data\r\n");
    assert(contents(current)==string(d.raw.header)+"new-data,0\r\n");
    string batch="rotate\r\n";
    assert(appendCSV(dir,L"samples",d.raw.header,batch,unsigned(strlen(d.raw.header)+14),4,d.raw.legacy));
    assert(knownLog(partName(dir,L"samples",2),d.legacySamples));
    assert(trimParts(dir,L"samples",d.raw.header,2,d.raw.legacy));
    assert(DeleteFileW(current.c_str())&&DeleteFileW(archive.c_str()));
    string other="unrelated\r\n";assert(appendCSV(dir,L"samples","unknown\r\n",other,1024,4));
    d.raw.add("new-data");assert(!d.raw.flush(dir,4)&&contents(current)=="unknown\r\nunrelated\r\n");
    assert(DeleteFileW(current.c_str()));
    puts("PASS legacy sample preservation, mixed archive rotation and unknown header rejection");
}
static void testRelease(){
    assert(parseTag(L"v1.10.1")>parseTag(L"v1.9.99"));
    assert(versionText(parseTag(L"v" FC_VERSION_W))==FC_VERSION_W);
    for(auto bad:{L"",L"1.5.0",L"v1.02.0",L"v1",L"v2.0.0-beta",L"v1.2.",L"v10.2.3000",L"v1.5.0?x"})
        assert(!parseTag(bad));
    assert(!readRelease(L"https://github.com/other/repo/releases/tag/v2.0.0"));
    assert(!readRelease(L"http://github.com/" FC_REPO L"/releases/tag/v2.0.0"));
    assert(readRelease(L"https://github.com/" FC_REPO L"/releases/tag/v2.0.0")==2000000);
    ReleaseCheck u;u.last=1000;
    assert(!u.due(87399)&&u.due(87400)&&u.due(1));u.busy=true;assert(!u.due(99999));
    u.automatic=false;u.busy=false;assert(!u.due(99999));
    u.latest=parseTag(L"v" FC_VERSION_W);assert(!u.newer());++u.latest;assert(u.newer());
    puts("PASS stable tag parsing, trusted release links, version ordering and panel-only cadence");
}
static void testDeviceControls(const wstring& dir){
    Packet dial=MockPad{}.p,cmd{},desired{};
    int supported=0;
    for(int bits=0;bits<65536;bits++){
        Light light=Light::unpack(bits);
        desired=dial;
        if(((bits>>2)&7)>4){
            assert(!light.supported()&&light.pack()==-1&&!light.apply(desired));continue;
        }
        ++supported;
        assert(light.supported()&&light.pack()==bits&&light.apply(desired));
        assert(valid(desired)&&Light::from(desired).pack()==bits);
        assert(accessoryCommand(dial,desired,cmd)&&cmd[1]==0&&cmd[2]==dial[2]&&!cmd[3]);
        assert(equal(cmd.begin()+4,cmd.begin()+8,desired.begin()+4));
        Packet copy=cmd;checksum(copy);assert(copy==cmd);
    }
    assert(supported==40960);
    for(int j=0;j<9;++j){
        desired=dial;desired[j]^=j==1?8:1;
        if(j!=8)checksum(desired);
        if(j==0||j==1||j==2||j==8)assert(!accessoryCommand(dial,desired,cmd));
    }
    desired=dial;desired[3]=1;desired[7]++;checksum(desired);
    assert(!accessoryCommand(dial,desired,cmd));
    Fake a;a.start(dir,Observe);a.setResumePower(true);
    assert(!a.setLight(-1)&&!a.setLight(65536)&&!a.setLight(28)&&!a.pad.edits);
    Light lamp{1,4,2,128,false};
    assert(a.setLight(lamp.pack())&&a.pad.edits==1&&a.packet[1]==136&&a.rpm==400);
    assert(a.select(Auto)&&a.rpm==500&&a.packet[1]==128);
    lamp.off=true;assert(a.setLight(lamp.pack()));
    a.tick();assert(a.mode==Auto&&a.rpm==500&&a.pad.edits==2);
    assert(a.setLight(lamp.pack())&&a.pad.edits==2);
    assert(a.manualPower(false)&&a.standby()&&a.mode==Observe);
    assert(!a.setLight(lamp.pack())&&!a.manualPower(false));
    for(int i=0;i<5;i++)a.tick();
    assert(!a.pad.wakes&&a.standby()&&a.pad.edits==3);
    assert(a.manualPower(true)&&a.mode==Observe&&a.online&&a.rpm==500);
    assert(!a.manualPower(true)&&a.manualPower(false)&&a.select(Fixed,true,675));
    assert(a.rpm==675&&a.mode==Fixed&&a.packet[4]==129&&a.packet[7]==128);
    a.pad.p[3]=1;checksum(a.pad.p);a.tick();
    assert(a.pad.wakes==1&&a.rpm==675&&a.mode==Fixed);
    a.pad.missing=true;a.tick();assert(a.reason==AwaitPower&&a.pendingMode==Fixed);
    a.pad.missing=false;a.pad.p[3]=1;a.pad.p[4]&=127;checksum(a.pad.p);a.tick();
    assert(a.pad.wakes==2&&a.mode==Fixed&&a.rpm==675&&a.packet[4]==129);
    a.setResumePower(false);a.pad.p[3]=1;checksum(a.pad.p);a.tick();
    assert(a.standby()&&a.mode==Observe&&a.pad.wakes==2);
    PanelState view;view.capture(a,true);Panel panel(view);panel.page=Control;panel.arrange();
    for(const auto& b:panel.items)if(b.id==Follow||b.id==Lock)assert(b.enabled);
    panel.page=Device;panel.readLight();panel.arrange();
    for(const auto& b:panel.items){
        if(b.id==PowerOn)assert(b.enabled);
        if(b.id==LightSwitch||b.id==Brightness||b.id==LightApply)assert(!b.enabled);
    }
    assert(a.select(Auto)&&a.mode==Auto&&a.online);
    a.pad.canWrite=false;view.capture(a,true);
    assert(!view.controllable()&&!view.canFollow()&&!panel.lightReady());
    panel.arrange();
    for(const auto& b:panel.items)if(b.id==PowerOff||b.id==LightSwitch)assert(!b.enabled);
    a.pad.canWrite=true;
    // A dial movement between refresh and click wins, without changing lights.
    int count=a.pad.edits;
    a.pad.p=dial;
    assert(!a.setLight(0)&&a.pad.edits==count);a.tick();
    assert(a.mode==Observe&&a.reason==ManualChange);
    assert(a.manualPower(false));a.stop();
    Fake restart;restart.pad.p=a.pad.p;restart.resumePower=true;restart.start(dir,Observe,true);
    assert(!restart.online&&restart.standby()&&restart.mode==Observe&&!restart.pad.edits);
    restart.pad.fail=true;
    assert(!restart.manualPower(true)&&!restart.online);
    restart.pad.fail=false;assert(restart.select(Fixed,true,625));restart.stop();
    Fake late;late.pad.missing=true;late.resumePower=true;late.start(dir,Observe,true);
    assert(late.reason==AwaitPower&&late.pendingMode==Fixed);
    late.pad.p=restart.pad.p;late.pad.p[3]=1;checksum(late.pad.p);
    late.pad.missing=false;late.tick();
    assert(late.mode==Fixed&&late.rpm==625&&late.pad.wakes==1);late.stop();
    assert(DeleteFileW((dir+L"\\state.bin").c_str()));
    puts("PASS manual power, Auto/Fixed wake, delayed login, dial, OFF persistence and 65536 light payloads");
}
static void testPower(const wstring& dir){
    // Local V16 reports on 2026-12-26, before AC loss and after re-enumeration.
    const Packet before{0,128,18,0,130,2,3,20,210},off{0,128,18,1,2,2,3,20,81};
    Packet cmd{};
    assert(validStatus(off)&&!valid(off)&&!encode(off,750,cmd)&&wakeCommand(before,off,cmd));
    assert((cmd==Packet{0,0,18,0,130,2,3,20,82}));
    assert(!wakeCommand(before,before,cmd));
    Packet led=before;led[4]=128;checksum(led);
    assert(confirmed(before,led,750)&&sameControl(before,led));
    assert(accessoryAck(off,before,led)&&!accessoryAck(before,led,before));
    for(int j:{1,2,3,4,5,6,8}){
        Packet invalid=led;
        if(j>=4)invalid[j]=255;
        else invalid[j]^=j==1?8:1;
        if(j!=8)checksum(invalid);
        assert(!sameControl(before,invalid)&&!confirmed(before,invalid,750)&&!accessoryAck(off,before,invalid));
    }
    for(int i=0;i<9;++i){
        Packet changed=off;changed[i]^=i==1?8:1;
        if(i!=8)checksum(changed);
        assert(wakeCommand(before,changed,cmd)==(i>=4&&i<=7));
    }
    for(int i=4;i<=6;++i){
        Packet invalid=off;invalid[i]=255;checksum(invalid);
        assert(!wakeCommand(before,invalid,cmd));
    }
    auto prepare=[&](Fake& a){
        a.journal.dir=dir;a.journal.enabled=false;a.ready=true;
        a.cfg.mode=Auto;a.mode=Auto;a.resumePower=true;
        a.pad.p=before;assert(a.scan()&&a.rpm==750);
    };
    auto unplug=[](Fake& a){
        a.pad.missing=true;a.tick();
        assert(!a.online&&a.mode==Observe&&a.cfg.mode==Observe&&a.reason==AwaitPower);
        for(int i=0;i<5;++i)a.tick();
        assert(a.reason==AwaitPower&&!a.pad.wakes&&!a.pad.writes);
        assert(!a.select(Fixed,true,500)&&a.reason==AwaitPower);
        a.pad.missing=false;
    };
    for(auto m:{Auto,Fixed}){
        Fake a;prepare(a);a.cfg.mode=a.mode=m;a.cfg.fixed=750;
        a.curve.trim[0]=75;a.curve.n=4;
        unplug(a);a.pad.p[4]=128;checksum(a.pad.p);
        a.tick();
        assert(a.mode==m&&a.online&&!a.pad.wakes&&a.packet[4]==128&&a.packet==a.pad.p);
        assert(a.rpm==(m==Auto?575:750)&&a.curve.n==0);
        a.pad.p[3]=1;checksum(a.pad.p);a.tick();
        assert(a.mode==m&&a.pad.wakes==1&&a.rpm==(m==Auto?575:750));
    }
    {
        Fake a;prepare(a);a.pad.offDuringAck=true;a.sensors.f.gp=255;
        a.tick();assert(a.pad.p[3]&&setting(a.pad.p)==1100&&!a.pad.wakes);
        a.tick();assert(a.mode==Auto&&a.online&&a.pad.wakes==1&&a.rpm==1100);
        assert(a.pad.writes==1&&a.packet[4]==130);
        assert(a.manualPower(false)&&a.standby());
        a.pad.missing=true;a.tick();
        assert(!a.standby()&&a.reason==Offline&&a.mode==Observe);
    }
    {
        Fake a;prepare(a);a.pad.p=led;
        assert(a.apply(775,false,"test")&&a.packet[4]==128);
        a.journal.dir.clear();
        assert(!a.manualPower(false)&&a.online&&!a.saved&&!a.pad.edits);
    }
    {
        Fake a;prepare(a);a.persist();
        Fake login;login.resumePower=true;login.pad.p=before;login.sensors.f.ok=false;
        login.start(dir,Observe,true);
        assert(login.mode==Auto&&login.rpm==1100);
        login.sensors.f=MockSource{}.f;
        for(int j=0;j<3;++j)login.tick(login.lastTick+2000);
        assert(login.rpm==950);
        for(int j=0;j<27;++j)login.tick(login.lastTick+2000);
        assert(login.mode==Auto&&login.rpm==500);
        assert(login.manualPower(false));
        login.journal.dir.clear();
        for(int j=0;j<160;++j)login.tick();
        assert(login.saved&&!login.journal.failed&&!login.journal.buffered());
    }
    {
        // Actual touch-off on this V16 at 19:15:15. The previous guard
        // interpreted an effect reset as a takeover and failed to start.
        Fake a;prepare(a);
        a.pad.p={0,128,28,0,130,2,3,20,200};a.packet=a.pad.p;a.rpm=1000;
        a.pad.p={0,128,28,1,128,2,3,20,201};a.sensors.f.gp=255;
        a.tick();
        assert(a.online&&a.mode==Auto&&a.pad.wakes==1&&a.rpm==1100&&a.packet[4]==130);
        assert(a.pad.p[3]==0&&a.pad.p[4]==130&&a.pad.p[7]==20);
    }
    for(int i=0;i<3;++i){
        Fake a;prepare(a);unplug(a);a.pad.p=off;
        if(i==1)a.sensors.f.gp=255;
        if(i==2)a.sensors.f.ok=false;
        a.tick();
        assert(a.mode==Auto&&a.cfg.mode==Auto&&a.online&&a.pad.wakes==1);
        assert(a.rpm==(i?1100:500)&&a.pad.p[4]==130&&a.pad.writes==1);
        Settings saved{};assert(load(dir,saved)&&saved.mode==Auto);
        for(int j=0;j<8;++j)a.tick();
        assert(a.pad.wakes==1&&a.pad.writes==1);
        // Active modes maintain airflow after a touch-off, until explicitly paused.
        a.pad.p[3]=1;checksum(a.pad.p);a.tick();
        assert(a.online&&a.mode==Auto&&a.pad.wakes==2);
        assert(a.manualPower(false));
        assert(!a.online&&a.reason==PoweredOff&&a.mode==Observe);
        a.pad.missing=true;a.tick();a.pad.missing=false;a.tick();
        assert(a.pad.wakes==2&&!a.online&&a.mode==Observe);
    }
    for(int i=0;i<13;++i){
        Fake a;prepare(a);
        if(i==0)a.resumePower=false;
        if(i==1){a.cfg.mode=a.mode=Fixed;a.resumePower=false;}
        if(i==2)a.cfg.mode=a.mode=Observe;
        if(i<3)a.disconnected();
        else if(i==3){a.pad.ok=false;a.tick();a.pad.ok=true;}
        else unplug(a);
        a.pad.p=off;
        switch(i){
        case 4:a.pad.p[1]=136;checksum(a.pad.p);break;
        case 5:a.pad.p[2]++;checksum(a.pad.p);break;
        case 6:a.pad.p[8]++;break;
        case 7:a.pad.canWrite=false;break;
        case 8:a.pause(Suspended);break;
        case 9:a.setResumePower(false);a.setResumePower(true);break;
        case 10:assert(a.select(Observe));break;
        case 11:a.pad.p=before;a.pad.p[2]++;checksum(a.pad.p);break;
        case 12:a.pad.fail=true;break;
        }
        a.tick();
        if(i==12)assert(a.reason==WakeFailed);
        a.pad.canWrite=true;a.pad.fail=false;a.pad.p=off;
        for(int j=0;j<30;++j)a.tick();
        assert(a.mode==Observe&&!a.pad.writes&&a.pad.wakes==(i==12?1:0));
    }
    Fake usb;prepare(usb);usb.disconnected();usb.tick();
    assert(usb.mode==Auto&&!usb.pad.wakes&&usb.rpm==500);
    usb.stop();
    Fake login;login.resumePower=true;login.pad.p=off;
    login.start(dir,Observe,true);login.tick();
    assert(login.mode==Auto&&login.online&&login.pad.edits==1);
    assert(DeleteFileW((dir+L"\\state.bin").c_str()));
    puts("PASS AC loss, one-shot wake, LED restore, demand, manual off, dial, conflict, bad reply, sleep, cancel and login");
}
static void testDefaults(const wstring& dir){
    assert(csv(UINT64_MAX,INT64_MIN,true,false,0,"ok")=="18446744073709551615,-9223372036854775808,1,0,0,ok");
    Fake a;a.start(dir,Observe);
    assert(!a.cfg.logs&&!a.journal.enabled&&!a.pad.writes);
    int old=a.cfg.fixed;
    a.pad.fail=true;assert(!a.select(Fixed,true,675));
    assert(a.cfg.fixed==old&&a.mode==Observe);
    a.pad.fail=false;assert(a.select(Fixed,true,400)&&a.pad.p[1]==128&&a.cfg.fixed==400);
    assert(!a.select(Fixed,true,401)&&a.cfg.fixed==400);
    assert(a.select(Auto));
    for(int j=0;j<155;++j)a.tick();
    assert(a.cfg.filter.seconds==310&&a.cfg.filter.cell[0].total>0);
    a.curve.down=14;a.lastTick=GetTickCount64()-4000;a.tick();
    assert(a.curve.stable==2);
    a.stop();assert(!a.journal.buffered());
    for(auto file:{L"fan",L"samples",L"events",L"filter"})
        assert(GetFileAttributesW(partName(dir,file,0).c_str())==INVALID_FILE_ATTRIBUTES);
    Settings s{};assert(load(dir,s)&&s.fixed==400&&!s.logs);
    s.filter.cell[0].total=301;s.check=s.hash();assert(!s.validState());
    Filter f;assert(!f.alerts());f.seconds=720000;assert(f.alerts()==1);
    f.flagged=true;assert(f.alerts()==3);f.serviceHours=0;assert(f.alerts()==2);
    assert(DeleteFileW((dir+L"\\state.bin").c_str()));
    puts("PASS fresh install without CSV, filter progress, confirmed fixed preset, state bounds and reminders");
}
int main(int argc,char** args){
    if(argc>1&&strcmp(args[1],"--release-check")==0){
        auto v=queryRelease();printf("GitHub release: %ls\n",versionText(v).c_str());return v?0:1;
    }
    if(argc>1&&strcmp(args[1],"--live")==0){
        Sensors s;Pad pad; Packet p{};
        auto f=s.sample();bool ok=pad.read(p);
        printf("Live read CPU %d/%d GPU %d/%d pad %d mode %d writable %d\n",
            f.cpu,f.cp,f.gpu,f.gp,ok?setting(p):0,p[1],int(pad.canWrite));
        return f.ok&&ok?0:1;
    }
    testRelease();testOverview();testWorker();testFanStops();testStopGrace();testColdTail();
    testPassivePulse();testPeakRelease();
    puts("PASS dGPU sleep, disable, single or both stopped, bad reports, recovery and wake");
    wchar_t path[MAX_PATH]{};GetTempPathW(MAX_PATH,path);
    auto dir=wstring(path)+L"FonControl-test-"+to_wstring(GetCurrentProcessId());
    assert(CreateDirectoryW(dir.c_str(),nullptr));
    testPower(dir);testDeviceControls(dir);testDefaults(dir);testSampleUpgrade(dir);testQuiet(dir);
    {
        Settings legacy{};
        legacy.capacity=0;legacy.fixed=625;legacy.mode=Auto;legacy.filter.seconds=3700;
        legacy.filter.cell[2].score=3;
        assert(save(dir,legacy));
        Settings loaded;
        assert(load(dir,loaded)&&loaded.capacity==128&&loaded.fixed==625&&loaded.mode==Auto&&loaded.filter.seconds==3700);
        loaded.capacity=256;
        assert(save(dir,loaded)&&load(dir,legacy)&&legacy.capacity==256);
        assert(DeleteFileW((dir+L"\\state.bin").c_str()));
    }
    {
        Diagnostics d;
        Fans match{3410,2960,102,102,47,20,true},after{3370,2940,102,102,47,20,true};
        uint64_t t=GetTickCount64();
        d.prev[0]={match,500,t-2000};d.prev[1]={match,500,t-4000};
        d.change(9,Auto,"feedback_up",match,500,500,25,525,525,64,Curve{},true,t);
        for(int i=1;i<=6;i++)d.observe(after,525,t+i*2000);
        assert(d.actions.buffer.find(",settled,12000,3370,2940,3,0")!=string::npos);
        d.change(10,Auto,"demand_up",match,500,525,0,525,525,61,Curve{},true,t);
        after.cp++;d.observe(after,525,t+2000);
        assert(d.actions.buffer.find(",pwm_changed,")!=string::npos);
        d.change(11,Auto,"demand_up",match,500,525,0,525,-1,62,Curve{},false,t);
        assert(d.actions.buffer.find(",write_failed,")!=string::npos);
        d.change(12,Auto,"demand_up",match,500,525,0,525,525,64,Curve{},true,t);
        d.observe(match,525,t+12000);
        assert(d.actions.buffer.find(",gap,")!=string::npos);
    }
    for(int i=0;i<5;i++){
        int raw=(Duty[i]*255+50)/100;
        Fans f{3000,3000,raw,raw,45,20,true};
        assert(binFor(f)==i&&baseFor(f)==Duty[i]*10+100);
    }
    Fans diff{4500,3000,204,102,50,20,true};
    assert(binFor(diff)==-1&&baseFor(diff)==900);
    MockPad dev; Packet out{};
    assert(valid(dev.p)&&encode(dev.p,500,out)&&out[1]==1&&out[2]==8);
    assert(!encode(dev.p,503,out)&&!encode(dev.p,0,out));
    auto bad=dev.p;++bad[5];assert(!encode(bad,500,out));
    assert(dev.change(dev.p,600,out));
    assert(encode(out,400,bad)&&bad[1]==0);
    Fake a;
    a.start(dir,Observe);
    assert(!a.pad.writes&&a.mode==Observe);
    a.logSwitch();assert(a.journal.enabled);
    assert(a.select(Auto)&&a.rpm==500&&a.mode==Auto);
    for(int i=0;i<70;i++)a.tick();
    assert(a.pad.writes==1);
    a.sensors.f=diff;a.tick();assert(a.rpm==900);
    a.sensors.f=MockSource{}.f;
    for(int i=0;i<7;i++)a.tick();
    assert(a.rpm==900);a.tick();assert(a.rpm==800);
    for(int i=0;i<60;i++)a.tick();
    assert(a.rpm==500);
    a.sensors.f.ok=false;a.tick();assert(a.rpm==1100);
    a.sensors.f.ok=true;
    int n=a.pad.writes;a.pad.p=MockPad{}.p;a.tick();assert(a.mode==Observe&&a.rpm==400);
    for(int i=0;i<10;i++)a.tick();
    assert(a.pad.writes==n);
    a.cfg.fixed=675;assert(a.select(Fixed)&&a.rpm==675);
    a.pad.ok=false;a.tick();assert(a.mode==Observe);
    a.pad.ok=true;a.tick();assert(a.mode==Observe);
    a.pad.fail=true;assert(!a.select(Auto)&&a.mode==Observe);a.pad.fail=false;
    a.sensors.f={3430,3008,102,102,42,20,true};assert(a.select(Auto));
    for(int i=0;i<100;i++)a.tick();
    assert(a.rpm==650);
    for(int i=0;i<1000;i++)a.tick();
    assert(a.cfg.filter.flagged);
    assert(a.journal.capacity==128 && !a.journal.failed);
    a.clean();assert(!a.cfg.filter.flagged);
    a.sensors.f=MockSource{}.f;for(int i=0;i<650;i++)a.tick();
    assert(a.cfg.filter.cell[0].learning==0&&a.cfg.filter.cell[0].ref==0);
    a.stop();Settings b;assert(load(dir,b)&&b.mode==Auto&&b.logs==1);
    Fake restart;restart.start(dir,Observe,true);assert(restart.mode==Observe&&restart.pad.writes==0);
    restart.stop();
    Fake fixed;fixed.start(dir,Observe,true);
    fixed.cfg.fixed=525;assert(fixed.select(Fixed));fixed.stop();
    Fake resumed;resumed.pad.p=fixed.pad.p;
    resumed.start(dir,Observe,true);assert(resumed.mode==Fixed&&resumed.rpm==525&&resumed.pad.writes==0);
    resumed.pause(Suspended);resumed.stop();
    Fake paused;paused.pad.p=fixed.pad.p;
    paused.start(dir,Observe,true);assert(paused.mode==Observe&&!paused.pad.writes);
    paused.journal.enabled=false;
    for(int j=0;j<60;j++)paused.tick();
    assert(paused.journal.pending.empty()&&paused.journal.n==0);
    assert(paused.journal.detail.buffered()==0);
    assert(paused.setCapacity(512)&&!paused.setCapacity(1024));
    assert(paused.setCapacity(32)&&paused.cfg.capacity==32);
    paused.stop();
    Filter filter{};
    for(int j=0;j<149;j++)filter.observe(500,0,125,10,20);
    assert(!filter.maxScore());filter.observe(500,0,125,10,20);assert(filter.maxScore()==1);
    filter.expire(500+86401);assert(!filter.maxScore());
    for(int j=0;j<8000;j++)filter.observe(j,0,0,35,22);
    assert(!filter.flagged);
    // After 50 normal samples the first mixed group has only 100/150 high samples.
    for(int j=0;j<900;j++)filter.observe(8000+j,0,0,40,25);
    assert(!filter.flagged&&filter.maxScore()==5);
    for(int j=0;j<100;j++)filter.observe(8900+j,0,0,40,25);
    assert(filter.flagged);
    filter.clean();
    for(int j=0;j<1500;j++)filter.observe(9000+j,0,50,5,7);
    assert(filter.cell[0].ref==50&&!filter.flagged);
    for(int j=0;j<900;j++)filter.observe(11000+j,0,150,5,7);
    assert(filter.flagged);
    filter.clean();filter.seconds=199*3600;assert(!filter.ageDue());
    filter.seconds+=3600;assert(filter.ageDue());filter.serviceHours=0;assert(!filter.ageDue());
    Journal jl;jl.dir=dir;
    for(int i=0;i<230;i++){
        jl.add(diff,500,true);jl.row("test",Auto,500,500,0,b.filter);
        assert(jl.flush(2048));
    }
    assert(GetFileAttributesW(partName(dir,L"fan",7).c_str())!=INVALID_FILE_ATTRIBUTES);
    assert(GetFileAttributesW(partName(dir,L"fan",8).c_str())==INVALID_FILE_ATTRIBUTES);
    assert(jl.resize(32));
    assert(GetFileAttributesW(partName(dir,L"fan",2).c_str())==INVALID_FILE_ATTRIBUTES);
    for(auto file:{L"\\fan.csv",L"\\fan.previous.csv"}){
        WIN32_FILE_ATTRIBUTE_DATA w{};
        assert(GetFileAttributesExW((dir+file).c_str(),GetFileExInfoStandard,&w)&&w.nFileSizeLow<=2048);
        DeleteFileW((dir+file).c_str());
    }
    // Failure to log must not cause unbounded memory growth.
    Journal noDisk;
    for(int i=0;i<5000;i++){
        noDisk.add(diff,900,false);
        noDisk.row("minute",Auto,900,900,0,b.filter);
    }
    assert(!noDisk.flush() && noDisk.pending.size()<=16384 && noDisk.missed>0);
    for(auto stream:{&noDisk.detail.raw,&noDisk.detail.actions,&noDisk.detail.maintenance}){
        for(int i=0;i<5000;++i)stream->add("test overflow logging");
        assert(stream->lost && stream->buffer.size()<=65536);
    }
    assert(noDisk.buffered()<=208*1024);
    for(int cap:Capacities){
        Journal cfg;cfg.dir=dir;
        assert(cfg.resize(cap));
        assert((Journal::Limit+cfg.detail.raw.segment+cfg.detail.actions.segment+
                cfg.detail.maintenance.segment)*(cap/16)==cap*MiB);
    }
    // Simulate six weeks without introducing any fabricated samples into the real log.
    Journal sim;sim.dir=dir;
    Fans low{3346,2940,102,102,45,20,true,644,733};
    size_t firstDay=0;
    for(int minute=1;minute<=42*1440;minute++){
        for(int j=0;j<30;j++)sim.add(low,500,false);
        sim.row("minute",Auto,500,500,0,b.filter);
        if(minute%120==0)assert(sim.flush());
        if(minute==1440){
            WIN32_FILE_ATTRIBUTE_DATA attr{};
            assert(GetFileAttributesExW((dir+L"\\fan.csv").c_str(),GetFileExInfoStandard,&attr));
            firstDay=attr.nFileSizeLow;
        }
    }
    size_t total=0;
    for(auto file:{L"\\fan.csv",L"\\fan.previous.csv"}){
        WIN32_FILE_ATTRIBUTE_DATA info{};
        assert(GetFileAttributesExW((dir+file).c_str(),GetFileExInfoStandard,&info)&&info.nFileSizeLow<=Journal::Limit);
        total+=info.nFileSizeLow;
        DeleteFileW((dir+file).c_str());
    }
    assert(total<=2*Journal::Limit && total>=Journal::Limit && firstDay<180*1024);
    printf("Simulated minute summaries only, bytes after 1 day: %zu, 42 days: %zu\n",firstDay,total);
    for(auto file:{L"events",L"samples",L"filter"}){
        auto path=partName(dir,file,0);
        assert(DeleteFileW(path.c_str()));
    }
    // Measure a full day of raw samples with the production writer and cadence.
    Curve dayCurve;Filter::Evidence evidence;
    for(int j=1;j<=43200;j++){
        dayCurve.next(low,500);
        evidence.counted=dayCurve.stable>=30;
        sim.detail.sample(j,2000,Auto,dayCurve.evaluated?"evaluate":"hold",low,128,
                          500,500,0,500,500,dayCurve,evidence,uint64_t(j)*2000);
        if(j%150==0)assert(sim.flush());
    }
    assert(!sim.detail.raw.lost && !sim.buffered());
    auto rawPath=partName(dir,L"samples",0);
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    assert(GetFileAttributesExW(rawPath.c_str(),GetFileExInfoStandard,&attr));
    assert(attr.nFileSizeLow<8*MiB && attr.nFileSizeLow>4*MiB);
    printf("Simulated raw samples only, bytes after 1 day: %lu\n",attr.nFileSizeLow);
    assert(DeleteFileW(rawPath.c_str()));
    DeleteFileW((dir+L"\\state.bin").c_str());assert(RemoveDirectoryW(dir.c_str()));
    puts("PASS curve, asymmetric demand, packet, readback, debounce, fallback, manual priority, reconnect, correction, filter, state, log rotation");
}
