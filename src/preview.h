// Offscreen panel tests, no hardware or persisted app state.
#include <gdiplus.h>
int preview(){
    using namespace fc;
    FILE* diagnostics=freopen("build/layout-check.txt","w",stderr);
    if(!diagnostics)return 3;
    ULONG_PTR token{};Gdiplus::GdiplusStartupInput input;
    if(Gdiplus::GdiplusStartup(&token,&input,nullptr)!=Gdiplus::Ok)return 1;
    app.mode=Auto;app.online=true;app.pad.canWrite=true;app.fan={3346,2940,102,102,45,20,true};
    app.packet={0,128,8,0,1,2,2,128,0};checksum(app.packet);app.resumePower=true;
    app.rpm=500;app.base=500;app.curve.good=true;
    app.cfg.filter.seconds=42000;app.cfg.filter.cell[0].score=2;
    view.capture(app,true);
    view.sampled.wHour=21;view.sampled.wMinute=49;view.sampled.wSecond=53;
    for(int j=0;j<61;++j){
        int bump=j>=8&&j<=30?min(1780,min((j-7)*341,(31-j)*146)):0;
        int lift=j>=29&&j<=46?min(895,min((j-28)*190,(47-j)*125)):0;
        auto r=app.fan;
        r.cpu+=bump+(j==60?0:(j*443%71-36));
        r.gpu+=lift+(j==60?0:(j*153%57-28));
        int pad=j<8?500:j<=11?500+(j-7)*75:j<21?800:j<29?700:j<37?600:j<45?650:j<53?550:500;
        view.history.add(2000*(j+1),pad,r);
    }
    auto save=[&](int page,int dpi,const wchar_t* title,int hover=-1){
        ui.page=page;ui.dpi=dpi;ui.arrange();ui.pointerX=hover;
        HDC dc=GetDC(nullptr);HDC mem=CreateCompatibleDC(dc);
        HBITMAP bmp=CreateCompatibleBitmap(dc,ui.px(W),ui.px(H));
        auto orig=SelectObject(mem,bmp);ui.draw(mem);
        for(auto& b:ui.items){
            int x=ui.px(b.x),y=ui.px(b.y),w=ui.px(b.x+b.w)-x,h=ui.px(b.y+b.h)-y;
            HDC back=CreateCompatibleDC(dc);auto surf=CreateCompatibleBitmap(dc,w,h);
            auto old=SelectObject(back,surf);
            ui.paintButton(back,b,0);BitBlt(mem,x,y,w,h,back,0,0,SRCCOPY);
            SelectObject(back,old);DeleteObject(surf);DeleteDC(back);
        }
        SelectObject(mem,orig);
        CLSID png={0x557cf406,0x1a04,0x11d3,{0x9a,0x73,0x00,0x00,0xf8,0x1e,0xf3,0x2e}};
        {Gdiplus::Bitmap copy(bmp,nullptr);
        if(copy.Save(format(L"build\\%ls-%d.png",title,dpi).c_str(),&png,nullptr)!=Gdiplus::Ok)exit(2);}
        DeleteObject(bmp);DeleteDC(mem);ReleaseDC(nullptr,dc);
    };
    for(int dpi:{96,120,144,192,82}){
        view.plan.choose(QuietTrial,time(nullptr));view.minimum=325;
        save(Control,dpi,L"trial");
        view.plan.choose(QuietFast,time(nullptr));view.minimum=300;
        save(Control,dpi,L"quiet");
        view.plan={};view.minimum=0;
        save(Home,dpi,L"overview");save(Control,dpi,L"control");save(Care,dpi,L"care");save(Options,dpi,L"options");
        ui.readLight();save(Device,dpi,L"lighting");
        ui.lamp.effect=3;save(Device,dpi,L"lighting-edit");
        ui.about=true;ui.updates.latest=parseTag(L"v" FC_VERSION_W);
        save(Options,dpi,L"about");ui.about=false;
    }
    ui.about=true;ui.updates.latest++;save(Options,96,L"upgrade");
    ui.updates.latest=0;ui.updates.failed=true;save(Options,96,L"update-failed");
    ui.about=false;ui.updates={};
    save(Home,96,L"hover",407);
    ui.draft=525;save(Control,96,L"draft");
    view.cfg.fixed=525;save(Control,96,L"saved");
    ui.draft=500;app.mode=Fixed;view.capture(app,true);save(Control,96,L"fixed");
    app.mode=Auto;app.curve.down=6;view.capture(app,true);save(Home,96,L"delayed");
    app.curve.down=0;
    view.fan.gp=view.fan.gpu=0;app.fan=view.fan;view.capture(app,true);save(Home,96,L"sleep");
    app.fan=Fans{};app.rpm=1100;view.capture(app,true);
    view.history.add(124000,1100,app.fan);save(Home,96,L"fallback");
    app.mode=Observe;app.online=false;app.fan=Fans{};view.capture(app,true);
    view.history={};save(Home,96,L"offline");save(Control,96,L"disconnected");
    app.reason=AwaitPower;app.resumePower=true;view.capture(app,true);save(Control,96,L"power-wait");
    app.reason=PoweredOff;app.packet[3]=1;checksum(app.packet);view.capture(app,true);save(Home,96,L"power-off");
    ui.readLight();save(Device,96,L"device-off");save(Control,96,L"control-off");
    app.reason=WakeFailed;view.capture(app,true);save(Control,96,L"power-failed");
    view.cfg.filter.flagged=true;view.cfg.filter.cell[1].score=6;save(Care,96,L"alarm");
    view.cfg.filter.serviceHours=0;view.cfg.logs=0;save(Options,96,L"off");
    Gdiplus::GdiplusShutdown(token);return 0;
}
