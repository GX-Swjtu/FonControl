#include "bridge.h"
#include "efficiency.h"
#include <shellapi.h>
#include <dbt.h>
#include <cstdlib>
namespace fc {
static App<> app;
static History history;
static SYSTEMTIME sampled{};
static PanelState view;
static Panel ui(view);
constexpr int TrayMenu=3;
constexpr UINT TrayMessage=WM_APP+16;
static HWND core=nullptr;
static HDEVNOTIFY hidEvents=nullptr;
constexpr wchar_t PowerSetting[]=L"ResumeAfterPowerLoss";
static HICON icon=nullptr;
static Child child;
static bool ecoAccepted=false;
static UINT taskbar=0;
static bool tray=false;
static unsigned notified=0;
static std::array<int,5> prevTip{};
static void openPanel(int page=0){
    if(!child.open(core,page))
        MessageBoxW(nullptr,L"面板启动失败。请检查程序文件。后台仍在运行。",L"FonControl",MB_OK|MB_ICONERROR);
}
static NOTIFYICONDATAW iconData(){
    NOTIFYICONDATAW n{};n.cbSize=sizeof(n);n.hWnd=core;n.uID=1;return n;
}
static bool notify(const wchar_t* body,const wchar_t* title=L"FonControl · 检查进风口"){
    if(!tray)return false;
    auto n=iconData();n.uFlags=NIF_INFO;n.dwInfoFlags=NIIF_INFO|NIIF_NOSOUND;
    lstrcpynW(n.szInfoTitle,title,64);
    lstrcpynW(n.szInfo,body,256);
    return Shell_NotifyIconW(NIM_MODIFY,&n)!=FALSE;
}
static void updateTray(){
    // Most samples change the tachometer only. Skip string construction in that case.
    const std::array<int,5> state{int(app.mode),app.online?app.rpm:-int(app.reason),
        app.fan.ok?percent(app.fan.cp):app.transition?-2:-1,
        app.fan.ok?percent(app.fan.gp):-1,int(app.cfg.filter.alerts()!=0)};
    if(!tray||state!=prevTip){
        wstring m=app.mode==Auto?L"自动":app.mode==Fixed?L"固定":L"仅监测";
        wstring tip=L"FonControl  ·  "+m+L"\n"+(app.online?format(L"底座 %d RPM",app.rpm):
            app.reason==AwaitPower?L"等待来电恢复":app.reason==PoweredOff?L"底座已关机":
            app.reason==WakeFailed?L"开机未确认，请检查底座":L"底座不可用");
        if(app.fan.ok)tip+=format(L"\nCPU %d%%   GPU %d%%",state[2],state[3]);
        else tip+=app.transition?L"\n内扇正在启停":L"\n内扇读数异常";
        if(state[4])tip+=L"\n请检查滤网";
        auto n=iconData();n.uFlags=NIF_MESSAGE|NIF_ICON|NIF_TIP;
        n.hIcon=icon;n.uCallbackMessage=TrayMessage;
        lstrcpynW(n.szTip,tip.c_str(),128);
        bool was=tray;tray=Shell_NotifyIconW(was?NIM_MODIFY:NIM_ADD,&n)!=FALSE;
        if(tray)prevTip=state;
        else if(was)openPanel();
    }
    unsigned alerts=app.cfg.notify?app.cfg.filter.alerts():0;
    notified&=alerts;
    if(tray&&(alerts&~notified)){
        auto text=alerts==3?L"维护到期且供气持续偏离，请检查滤网、进风口及密封。":
                  alerts==2?L"同档位供气持续偏离，请检查滤网、进风口及密封。":L"已达到运行时长提醒周期，请检查滤网。";
        if(notify(text))notified=alerts;
    }
}
static Response dispatch(int id,int value){
    switch(id){
    case ReadView:return Done;
    case Exit:return Exiting;
    case PowerOn:case PowerOff:return app.manualPower(id==PowerOn)?Done:Failed;
    case LightApply:return app.setLight(value)?Done:Failed;
    case Follow:case Pause:case Lock:case Once:
        if((id==Lock||id==Once)&&!validFixed(value))return Failed;
        if(!app.select(id==Follow?Auto:id==Pause?Observe:Fixed,true,(id==Lock||id==Once)?value:0))return Failed;
        return id==Once?Exiting:Done;
    case ResetFilter:app.clean();notified=0;break;
    case ResumePower:{
        DWORD enabled=!app.resumePower;
        if(RegSetKeyValueW(HKEY_CURRENT_USER,ReleaseCheck::key,PowerSetting,REG_DWORD,&enabled,sizeof(enabled)))
            return Failed;
        app.setResumePower(enabled!=0);updateTray();return Done;}
    case Remind:app.cfg.notify=!app.cfg.notify;app.marker(app.cfg.notify?"alerts_on":"alerts_off");app.persist();break;
    case Hours:{
        if(!validPeriod(value))return Failed;
        app.cfg.filter.serviceHours=value;
        app.marker("period");app.persist();break;}
    case Logging:app.logSwitch();break;
    case QuietMenu:if(!app.setQuiet(value))return Failed;break;
    case Capacity:
        if(!allowedCapacity(value)||!app.setCapacity(value))return Failed;
        break;
    case SaveLogs:case Folder:
        if(id==SaveLogs && app.cfg.logs)app.record("flush");
        app.persist();break;
    default:return Failed;
    }
    return app.saved&&!app.journal.failed?Done:Failed;
}
static LRESULT CALLBACK coreProc(HWND w,UINT m,WPARAM k,LPARAM l){
    if(!core)return DefWindowProcW(w,m,k,l);
    if(taskbar&&m==taskbar){tray=false;updateTray();return 0;}
    switch(m){
    case SyncPanel:{
        if(!child.accept((HWND)k))return NoReply;
        LONG request=InterlockedExchange(&child.shared->command,0);
        int id=LOWORD(request),value=HIWORD(request);
        if(!id)return NoReply;
        if(id==Detach){child.release();return Done;}
        Response result=dispatch(id,value);
        if(id!=ReadView)updateTray();
        child.shared->state.capture(app,tray);
        child.shared->state.history=history;
        child.shared->state.sampled=sampled;
        child.shared->state.ecoAccepted=ecoAccepted;
        MemoryBarrier();
        if(result==Exiting)PostMessageW(w,WM_CLOSE,0,0);
        return MAKELRESULT(result,child.target);}
    case WM_COMMAND:
        if(LOWORD(k)==Show)openPanel();
        return 0;
    case TrayMessage:
        if(l==WM_LBUTTONUP)openPanel();
        if(l==NIN_BALLOONUSERCLICK)openPanel(app.reason==WakeFailed?Device:Care);
        if(l==WM_RBUTTONUP)openPanel(TrayMenu);
        return 0;
    case WM_TIMER:{
        if(k!=1)break;
        const bool failedEarlier=app.reason==WakeFailed;
        app.tick();
        GetLocalTime(&sampled);
        history.add(app.lastTick,app.rpm,app.fan);
        updateTray();
        if(!failedEarlier&&app.reason==WakeFailed)
            notify(L"请检查风扇是否转动，必要时手动开启底座并恢复调速。",L"FonControl · 底座开机未确认");
        if(child.live())child.post(Changed);
        return 0;}
    case WM_DEVICECHANGE:
        // A brief AC cycle can take place between our two-second polls.
        if(k==DBT_DEVICEREMOVECOMPLETE&&l&&app.resumePower&&app.mode!=Observe){
            auto info=reinterpret_cast<const DEV_BROADCAST_DEVICEINTERFACE_W*>(l);
            if(info->dbcc_devicetype==DBT_DEVTYP_DEVICEINTERFACE&&!app.pad.devicePath.empty()&&
               info->dbcc_size>=offsetof(DEV_BROADCAST_DEVICEINTERFACE_W,dbcc_name)+
                                (app.pad.devicePath.size()+1)*sizeof(wchar_t)&&
               !_wcsnicmp(info->dbcc_name,app.pad.devicePath.c_str(),app.pad.devicePath.size()+1)){
                app.pad.close();app.disconnected();updateTray();child.post(Changed);
            }
        }
        return TRUE;
    case WM_POWERBROADCAST:
        if(k==PBT_APMSUSPEND||k==PBT_APMRESUMEAUTOMATIC){
            app.pause(Suspended);app.pad.close();app.online=false;
            updateTray();child.post(Changed);
        }return TRUE;
    case WM_QUERYENDSESSION:return TRUE;
    case WM_ENDSESSION:if(k)app.stop();return 0;
    case WM_DESTROY:{
        if(hidEvents)UnregisterDeviceNotification(hidEvents);
        KillTimer(w,1);app.stop();child.post(ShutdownPanel);
        auto ni=iconData();Shell_NotifyIconW(NIM_DELETE,&ni);tray=false;
        PostQuitMessage(0);return 0;}
    }
    return DefWindowProcW(w,m,k,l);
}
// Panel process. The core never waits for this window to paint, read its
// settings, open Explorer, or return from a modal confirmation.
static Channel* linkView=nullptr;
static bool dialog=false,closing=false;
static int firstPage=Home;
static int request(int id,int value=0){
    if(!linkView||owner(linkView->core)!=linkView->pid)return NoReply;
    InterlockedExchange(&linkView->command,MAKELONG(id,value));
    DWORD_PTR result=0;
    if(!SendMessageTimeoutW(linkView->core,SyncPanel,(WPARAM)ui.win,0,
                            SMTO_BLOCK|SMTO_ABORTIFHUNG,5000,&result)){
        InterlockedExchange(&linkView->command,0);
        return NoReply;
    }
    if(result&&id!=Detach){
        MemoryBarrier();
        view=linkView->state;firstPage=HIWORD(result);
    }
    return LOWORD(result);
}
static void checkUpdates(bool manual){
    if(ui.updates.busy||(!manual&&!ui.updates.due(time(nullptr))))return;
    ui.updates.begin();
    HANDLE worker=CreateThread(nullptr,0,fetchRelease,ui.win,0,nullptr);
    if(worker)CloseHandle(worker);
    else ui.updates.done(0);
    if(ui.page==Options&&ui.about)ui.arrange();
}
static void show(){
    ShowWindow(ui.win,SW_RESTORE);SetForegroundWindow(ui.win);
    checkUpdates(false);
    InvalidateRect(ui.win,nullptr,FALSE);
}
static void resize(UINT dpi,const RECT* pos=nullptr){
    MONITORINFO mi{sizeof(MONITORINFO),{},{},0};
    GetMonitorInfoW(MonitorFromWindow(ui.win,MONITOR_DEFAULTTONEAREST),&mi);
    const auto area=mi.rcWork;
    int aw=area.right-area.left,ah=area.bottom-area.top;
    ui.releaseFonts();
    ui.dpi=max(64,min({int(dpi),(aw-40)*96/W,(ah-78)*96/H}));
    RECT q=ui.r(0,0,W,H);
    AdjustWindowRectExForDpi(&q,DWORD(GetWindowLongPtrW(ui.win,GWL_STYLE)),FALSE,0,dpi);
    int w=q.right-q.left,h=q.bottom-q.top;
    int x=pos?pos->left:area.left+(aw-w)/2,y=pos?pos->top:area.top+(ah-h)/2;
    SetWindowPos(ui.win,nullptr,x,y,w,h,SWP_NOZORDER|SWP_NOACTIVATE);
    ui.arrange();
}
static int menu(){
    HMENU m=CreatePopupMenu();
    AppendMenuW(m,MF_STRING,Show,L"打开控制面板");
    AppendMenuW(m,MF_STRING,Device,L"电源与灯光");
    if(view.controllable())
        AppendMenuW(m,MF_STRING,view.online?PowerOff:PowerOn,view.online?L"关闭底座…":L"开启底座");
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    AppendMenuW(m,MF_STRING|(view.mode==Auto?MF_CHECKED:0)|(view.canFollow()?0:MF_GRAYED),Follow,L"自动跟随");
    auto label=format(L"固定为 %d RPM",ui.draft);
    AppendMenuW(m,MF_STRING|(view.mode==Fixed?MF_CHECKED:0)|(view.controllable()?0:MF_GRAYED),Lock,label.c_str());
    AppendMenuW(m,MF_STRING|(view.mode==Observe&&view.reason!=AwaitPower?MF_CHECKED:0),Pause,
                view.reason==AwaitPower?L"取消本次恢复":L"仅监测");
    AppendMenuW(m,MF_STRING,Care,L"滤网养护");
    AppendMenuW(m,MF_STRING,Folder,L"打开日志目录");
    AppendMenuW(m,MF_SEPARATOR,0,nullptr);
    AppendMenuW(m,MF_STRING,Exit,L"完全退出");
    POINT p{};GetCursorPos(&p);SetForegroundWindow(ui.win);
    int cmd=TrackPopupMenu(m,TPM_RIGHTBUTTON|TPM_RETURNCMD,p.x,p.y,0,ui.win,nullptr);
    DestroyMenu(m);PostMessageW(ui.win,WM_NULL,0,0);
    return cmd;
}
static bool question(const wchar_t* text){
    dialog=true;int result=MessageBoxW(ui.win,text,L"FonControl",MB_YESNO|MB_DEFBUTTON2|MB_ICONQUESTION);
    dialog=false;return result==IDYES;
}
static void closePanel(){
    if(!closing){
        closing=true;
        if(owner(linkView->core)==linkView->pid)request(Detach);
        DestroyWindow(ui.win);
    }
}
static void refresh(bool rebuild=false,int focus=0){
    Mode old=view.mode;
    Reason was=view.reason;
    int priorLight=Light::from(view.packet).pack();
    bool priorOff=view.standby;
    bool oldReady=view.canFollow(),oldWritable=view.writable,oldOnline=view.online,oldAlarm=ui.alarm();
    if(!request(ReadView)){
        ui.stale=true;ui.status(L"后台暂时没有响应");return;
    }
    ui.stale=false;
    if(ui.page==Device&&(priorLight!=Light::from(view.packet).pack()||oldOnline!=view.online)){
        ui.readLight();rebuild=true;
    }
    if(rebuild||old!=view.mode||was!=view.reason||priorOff!=view.standby||oldAlarm!=ui.alarm()||oldOnline!=view.online||
       oldWritable!=view.writable||(ui.page==Control&&oldReady!=view.canFollow()))ui.arrange(focus);
    else if(!IsIconic(ui.win))InvalidateRect(ui.win,nullptr,FALSE);
}
static void act(int id){
    if(dialog||closing)return;
    int value=0;bool send=true;
    if(id>=EffectFirst&&id<=SpeedLast){
        if(ui.page!=Device||!ui.lightReady())return;
        if(id<=EffectLast)ui.lamp.effect=id-EffectFirst;
        else if(id>=ColorFirst&&id<=ColorLast&&ui.lamp.effect<=1)ui.lamp.color=id-ColorFirst;
        else if(id>=SpeedFirst&&ui.lamp.effect!=0)ui.lamp.speed=SpeedLast-id;
        else return;
        ui.arrange(id);return;
    }
    switch(id){
    case GeneralTab:case AboutTab:
        ui.about=id==AboutTab;ui.noteUntil=0;ui.arrange(id);return;
    case AutoCheck:
        if(!ui.updates.setAutomatic(!ui.updates.automatic))ui.status(L"没有保存检查更新的偏好");
        else if(ui.updates.automatic)checkUpdates(false);
        ui.arrange(id);return;
    case Repo:case Releases:
        if((INT_PTR)ShellExecuteW(ui.win,L"open",id==Repo?RepoLink:LatestLink,nullptr,nullptr,SW_SHOW)<=32)
            ui.status(L"请检查系统默认浏览器");
        return;
    case CheckNow:checkUpdates(true);return;
    case Home:case Care:case Options:case Control:case Device:
        if(id==Device&&ui.page!=Device)ui.readLight();
        ui.page=id;ui.noteUntil=0;ui.login=autoStart();if(!IsWindowVisible(ui.win))show();
        refresh(true,id);return;
    case PowerOff:
        if(!view.online||!question(L"关闭底座并停止调速？\n\n风扇、灯光和显示屏都会关闭。密封进风口下请先停止高负载任务。\n\n程序会切换为仅监测，直到你重新开机或选择调速模式。"))return;
        break;
    case PowerOn:if(!view.standby)return;break;
    case LightReset:ui.readLight();ui.arrange(id);return;
    case LightSwitch:{
        if(!ui.lightReady())return;
        auto lamp=Light::from(view.packet);lamp.off=!lamp.off;
        value=lamp.pack();break;}
    case LightApply:
        if(!ui.changedLight())return;
        value=ui.lamp.pack();break;
    case Show:show();refresh();return;
    case Hide:
        if(view.canHide)closePanel();
        else ui.status(L"系统托盘不可用，可选择完全退出");
        return;
    case Once:
        if(!question(format(L"将底座设为 %d RPM 后退出？\n退出后不再自动跟随，也不会记录日志。",ui.draft).c_str()))return;
        [[fallthrough]];
    case Lock:value=ui.draft;break;
    case Exit:
        if(!question(L"完全退出 FonControl？\n\n自动静音低档将尝试恢复到 500 RPM，其他档位保持当前设定。\n调速、日志和提醒将停止。若需继续运行，请选择“收至托盘”。"))return;
        break;
    case Follow:case Pause:case Remind:case Logging:case SaveLogs:case Folder:case ResumePower:break;
    case Minus:case Plus:
        ui.draft=clamp(ui.draft+(id==Plus?25:-25),FixedMin,FixedMax);
        if(!view.online||ui.draft==view.rpm||ui.draft==view.cfg.fixed)ui.noteUntil=0;
        else ui.status(L"点击“应用固定档位”后才会改变底座设定");
        ui.arrange(id);return;
    case ResetFilter:
        if(!question(L"确认已清洁滤网？\n将重置计时和提醒，各档位分别用清洁后的稳定数据重新学习。已有日志保留。"))return;
        break;
    case Startup:
        if(!autoStart(true,!ui.login))ui.status(L"无法更改登录启动设置");
        ui.login=autoStart();send=false;break;
    case QuietMenu:{
        HMENU plans=CreatePopupMenu();
        const wchar_t* names[]={L"关闭静音，常规自动下限 500 RPM",L"A 组   双停 325 · 双扇 28% 时 400 RPM",
            L"B 组   双停 300 · 双扇 28% 时 375 · 夜间单扇最低 400 RPM",L"六天对照   A、B 各 72 小时，结束后关闭静音"};
        for(int i=QuietOff;i<=QuietTrial;++i)
            AppendMenuW(plans,MF_STRING|(i==view.plan.choice?MF_CHECKED:0),i+1,names[i]);
        RECT pos{};GetWindowRect(GetDlgItem(ui.win,QuietMenu),&pos);
        int choice=TrackPopupMenu(plans,TPM_RETURNCMD|TPM_RIGHTALIGN|TPM_BOTTOMALIGN,pos.right,pos.top,0,ui.win,nullptr);
        DestroyMenu(plans);
        if(!choice)return;
        value=choice-1;
        if(value==view.plan.choice&&(value!=QuietTrial||view.minimum))return;
        if(value==QuietTrial&&!view.cfg.logs&&!question(L"当前未开启日志，对照结果将无法分析。仍要开始吗？"))return;
        break;}
    case Hours:{
        HMENU periods=CreatePopupMenu();
        for(int h:{100,200,400,0}){
            auto name=h?format(L"%d 小时",h):L"不按时长提醒";
            AppendMenuW(periods,MF_STRING|(h==view.cfg.filter.serviceHours?MF_CHECKED:0),h+1,name.c_str());
        }
        RECT pos{};GetWindowRect(GetDlgItem(ui.win,Hours),&pos);
        int choice=TrackPopupMenu(periods,TPM_RETURNCMD|TPM_RIGHTALIGN,pos.right,pos.bottom,0,ui.win,nullptr);
        DestroyMenu(periods);
        if(!choice||choice-1==view.cfg.filter.serviceHours)return;
        value=choice-1;break;}
    case Capacity:{
        HMENU sizes=CreatePopupMenu();
        for(int cap:Capacities){
            auto text=format(L"%d MiB%ls",cap,cap==128?L"   (默认)":L"");
            AppendMenuW(sizes,MF_STRING|(cap==view.cfg.capacity?MF_CHECKED:0),cap,text.c_str());
        }
        RECT bounds{};GetWindowRect(GetDlgItem(ui.win,Capacity),&bounds);
        int choice=TrackPopupMenu(sizes,TPM_RETURNCMD|TPM_RIGHTALIGN,bounds.right,bounds.bottom,0,ui.win,nullptr);
        DestroyMenu(sizes);
        if(!allowedCapacity(choice)||choice==view.cfg.capacity)return;
        if(choice<view.cfg.capacity&&!question(L"缩小容量会移除超出新上限的旧日志，只保留较新的分卷。确定要缩小吗？"))return;
        value=choice;break;}
    default:return;
    }
    int result=send?request(id==LightSwitch?LightApply:id,value):Done;
    if(result==Exiting){closing=true;DestroyWindow(ui.win);return;}
    if(result==NoReply){ui.status(L"后台未及时响应，请核对实际状态");show();return;}
    if(result==Failed){
        ui.status(id==ResumePower?L"未能保存自动开机设置":
                  id==PowerOff&&!view.saved?L"未能保存仅监测设置，未发送关机指令":
                  id==PowerOff||id==PowerOn?L"未确认电源状态，请检查实际风扇和供电":
                  id==LightApply||id==LightSwitch?L"未确认灯光设置，请核对底座当前状态":
                  id==Follow||id==Lock||id==Once?L"未能接管，请检查底座、驱动或其他风扇软件":
                                               L"更新失败，请检查日志目录及文件占用");show();
    }else if(id==LightSwitch){
        ui.lamp.off=Light::from(view.packet).off;
        ui.status(ui.lamp.off?L"灯光已关闭":L"灯光已开启");
    }else if(id==PowerOff||id==PowerOn||id==LightApply){
        ui.readLight();ui.status(id==PowerOff?L"底座已关闭，自动调速已停用":id==PowerOn?L"底座已开启，当前仅监测":L"灯光参数已应用并核对");
    }else if(id==ResetFilter)ui.status(L"已重置，自动跟随时将分档学习");
    else if(id==Capacity)ui.status(format(L"日志总上限已改为 %d MiB",value));
    else if(id==SaveLogs)ui.status(view.cfg.logs?L"已写入最新日志":L"日志已关闭");
    else if(id==Folder){
        auto path=dataDir();
        if(path.empty()||(INT_PTR)ShellExecuteW(ui.win,L"open",path.c_str(),nullptr,nullptr,SW_SHOW)<=32){
            ui.status(L"无法打开日志目录");show();
        }
    }
    ui.arrange(GetFocus()&&IsChild(ui.win,GetFocus())?id:0);
}
static void restore(int page){
    if(closing||dialog)return;
    if(page==TrayMenu){
        int id=menu();
        if(id)act(id);
        if(!closing&&!IsWindowVisible(ui.win))closePanel();
    }else if(isPage(page)){
        act(page);show();
    }else act(Show);
}
static LRESULT CALLBACK panelProc(HWND w,UINT m,WPARAM k,LPARAM l){
    if(!ui.win)return DefWindowProcW(w,m,k,l);
    switch(m){
    case WM_DPICHANGED:resize(HIWORD(k),reinterpret_cast<RECT*>(l));return 0;
    case WM_COMMAND:if(HIWORD(k)==BN_CLICKED)act(LOWORD(k));return 0;
    case CheckedRelease:
        if(!closing&&ui.updates.busy){
            ui.updates.done(k<1000000000?unsigned(k):0);
            if(ui.page==Options&&ui.about)ui.arrange();
            else InvalidateRect(GetDlgItem(w,Options),nullptr,FALSE);
        }
        return 0;
    case Changed:if(!closing&&!dialog)refresh();return 0;
    case RestorePanel:restore(int(k));return 0;
    case ShutdownPanel:closing=true;DestroyWindow(w);return 0;
    case WM_MOUSEMOVE:case WM_MOUSELEAVE:{
        int x=short(LOWORD(l)),y=short(HIWORD(l));
        auto plot=ui.r(ChartL,ChartT,ChartR-ChartL+1,ChartB-ChartT+1);
        bool inside=m==WM_MOUSEMOVE&&ui.page==Home&&PtInRect(&plot,POINT{x,y});
        if(inside&&ui.pointerX<0){
            TRACKMOUSEEVENT e{sizeof(e),TME_LEAVE,w,0};TrackMouseEvent(&e);
        }
        int pos=inside?x:-1;
        if(pos!=ui.pointerX){
            bool changed=ui.pointAt(pos)!=ui.pointAt(ui.pointerX);
            ui.pointerX=pos;
            if(changed){auto region=ui.r(Left,238,Span,238);InvalidateRect(w,&region,FALSE);}
        }
        return 0;}
    case WM_TIMER:
        if(k==2&&owner(linkView->core)!=linkView->pid){closing=true;DestroyWindow(w);}
        return 0;
    case WM_DRAWITEM:{
        auto d=reinterpret_cast<DRAWITEMSTRUCT*>(l);
        for(auto& b:ui.items)if(b.id==(int)d->CtlID){ui.paintButton(d->hDC,b,d->itemState);return TRUE;}
        break;}
    case WM_ERASEBKGND:return 1;
    case WM_PAINT:{
        PAINTSTRUCT ps{};auto dc=BeginPaint(w,&ps);
        auto mem=CreateCompatibleDC(dc);
        auto& r=ps.rcPaint;
        int wpx=r.right-r.left,hpx=r.bottom-r.top;
        auto bmp=CreateCompatibleBitmap(dc,ui.px(W),ui.px(H));auto old=SelectObject(mem,bmp);
        if(ui.page==Home&&r.left>=ui.px(Left)&&r.right<=ui.px(Right)&&
           r.top>=ui.px(238)&&r.bottom<=ui.px(476)){
            ui.box(mem,Left,238,Span,238,paper);
            ui.chart(mem);
        }else ui.draw(mem);
        BitBlt(dc,r.left,r.top,wpx,hpx,mem,r.left,r.top,SRCCOPY);
        SelectObject(mem,old);DeleteObject(bmp);DeleteDC(mem);EndPaint(w,&ps);return 0;}
    case WM_CLOSE:act(view.canHide?Hide:Exit);return 0;
    case WM_DESTROY:KillTimer(w,2);PostQuitMessage(0);return 0;
    }
    return DefWindowProcW(w,m,k,l);
}
static int runPanel(HINSTANCE instance,HANDLE mapping){
    linkView=(Channel*)MapViewOfFile(mapping,FILE_MAP_WRITE,0,0,sizeof(Channel));
    if(!linkView||linkView->magic!=Magic||!linkView->pid||owner(linkView->core)!=linkView->pid)return 2;
    CloseHandle(mapping);
    ULONG_PTR graphicsToken=0;
    Gdiplus::GdiplusStartupInput graphicsOptions;
    if(Gdiplus::GdiplusStartup(&graphicsToken,&graphicsOptions,nullptr)!=Gdiplus::Ok)return 5;
    WNDCLASSW wc{};wc.lpfnWndProc=panelProc;wc.hInstance=instance;wc.hIcon=icon;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);wc.lpszClassName=PanelClass;
    if(!RegisterClassW(&wc))return 2;
    // Present the new page and its owner-drawn child buttons in one frame.
    HWND w=CreateWindowExW(WS_EX_COMPOSITED,PanelClass,L"FonControl   ·   V16 底座控制",WS_OVERLAPPED|WS_CAPTION|WS_SYSMENU|WS_MINIMIZEBOX|WS_CLIPCHILDREN,
        CW_USEDEFAULT,CW_USEDEFAULT,700,650,nullptr,nullptr,instance,nullptr);
    if(!w)return 3;
    ui.win=w;ui.icon=icon;
    if(request(ReadView)!=Done)return 4;
    ui.draft=view.cfg.fixed;ui.login=autoStart();ui.updates.load();
    resize(GetDpiForWindow(w));
    SetTimer(w,2,5000,nullptr);restore(firstPage);
    MSG msg{};
    while(GetMessageW(&msg,nullptr,0,0)>0){
        if(msg.message==WM_KEYDOWN&&msg.wParam==VK_ESCAPE){act(Hide);continue;}
        if(!IsDialogMessageW(w,&msg)){TranslateMessage(&msg);DispatchMessageW(&msg);}
    }
    UnmapViewOfFile(linkView);Gdiplus::GdiplusShutdown(graphicsToken);return 0;
}
} // namespace fc
#ifdef PANEL_TEST
#include "preview.h"
#endif
int WINAPI wWinMain(HINSTANCE instance,HINSTANCE,LPWSTR arg,int){
    using namespace fc;
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32);
    icon=(HICON)LoadImageW(instance,MAKEINTRESOURCEW(101),IMAGE_ICON,64,64,LR_DEFAULTCOLOR);
#ifdef PANEL_TEST
    ui.icon=icon;return preview();
#endif
    if(!wcsncmp(arg,L"--panel ",8)){
        wchar_t* end=nullptr;
        UINT_PTR h=wcstoull(arg+8,&end,10);
        if(!h||*end)return 2;
        return runPanel(instance,(HANDLE)h);
    }
    auto mutex=CreateMutexW(nullptr,TRUE,L"Local\\FonControl.CNP6S.V16");
    if(!mutex||GetLastError()==ERROR_ALREADY_EXISTS){
        HWND existing=FindWindowW(ClassName,nullptr);
        if(existing){
            DWORD pid=owner(existing);
            if(pid)AllowSetForegroundWindow(pid);
            PostMessageW(existing,WM_COMMAND,Show,0);
        }
        if(mutex)CloseHandle(mutex);
        return 0;
    }
    bool login=!wcscmp(arg,L"--login"),silent=!wcscmp(arg,L"--auto-tray");
    WNDCLASSW wc{};wc.lpfnWndProc=coreProc;wc.hInstance=instance;wc.lpszClassName=ClassName;
    if(!RegisterClassW(&wc))return 2;
    taskbar=RegisterWindowMessageW(L"TaskbarCreated");
    // An unshown top-level window receives power, session and Explorer broadcasts.
    core=CreateWindowW(ClassName,L"FonControl Core",WS_POPUP,0,0,0,0,nullptr,nullptr,instance,nullptr);
    if(!core)return 3;
    ecoAccepted=requestEcoQoS();
    DWORD enabled=0,cb=sizeof(enabled);
    app.resumePower=!RegGetValueW(HKEY_CURRENT_USER,ReleaseCheck::key,PowerSetting,RRF_RT_REG_DWORD,
                                  nullptr,&enabled,&cb)&&enabled==1;
    DEV_BROADCAST_DEVICEINTERFACE_W filter{};
    filter.dbcc_size=sizeof(filter);filter.dbcc_devicetype=DBT_DEVTYP_DEVICEINTERFACE;
    HidD_GetHidGuid(&filter.dbcc_classguid);
    hidEvents=RegisterDeviceNotificationW(core,&filter,DEVICE_NOTIFY_WINDOW_HANDLE);
    app.start(dataDir(),silent?Auto:Observe,true);
    GetLocalTime(&sampled);
    updateTray();
    if(!SetTimer(core,1,1000*Interval,nullptr)){DestroyWindow(core);return 4;}
    if(!tray||(!login&&!silent)||(silent&&app.mode!=Auto))openPanel();
    MSG msg{};
    while(GetMessageW(&msg,nullptr,0,0)>0){TranslateMessage(&msg);DispatchMessageW(&msg);}
    DestroyIcon(icon);ReleaseMutex(mutex);CloseHandle(mutex);
    return 0;
}
