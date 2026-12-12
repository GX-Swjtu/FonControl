#include "src/controller.h"
#include "src/bridge.h"
#include "src/efficiency.h"
#include <cassert>
#include <cstdio>
using namespace fc;
struct MockPad {
    Packet p{0,136,4,0,129,1,3,20,218};
    bool canWrite=true,ok=true,fail=false;
    int writes=0;
    bool read(Packet& r){r=p;return ok;}
    bool change(Packet old,int val,Packet& r){
        ++writes;
        if(fail||old!=p||!encode(old,val,p))return false;
        p[1]=128;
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
static void testDefaults(const wstring& dir){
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
    testRelease();testOverview();testWorker();testFanStops();
    puts("PASS dGPU sleep, disable, single or both stopped, bad reports, recovery and wake");
    wchar_t path[MAX_PATH]{};GetTempPathW(MAX_PATH,path);
    auto dir=wstring(path)+L"FonControl-test-"+to_wstring(GetCurrentProcessId());
    assert(CreateDirectoryW(dir.c_str(),nullptr));
    testDefaults(dir);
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
    Fans low{3346,2940,102,102,45,20,true};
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
