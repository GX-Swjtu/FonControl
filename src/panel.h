#pragma once
#include "history.h"
#include "update.h"
#include <commctrl.h>
#include <gdiplus.h>
#include <vector>

namespace fc {
constexpr int W=944,H=644,Rail=184,Left=212,Right=916,Span=Right-Left;
constexpr int ChartL=288,ChartR=883,ChartT=306,ChartB=432;
constexpr COLORREF paper=RGB(245,248,250),white=RGB(255,255,255),ink=RGB(24,42,57),
    slate=RGB(62,83,101),sub=RGB(88,109,126),line=RGB(218,227,234),hint=RGB(232,239,244),
    mint=RGB(224,244,240),accent=RGB(0,109,97),active=RGB(0,91,82),
    navy=RGB(20,46,61),dim=RGB(184,207,218),warn=RGB(149,78,10),amber=RGB(255,244,221),
    red=RGB(169,42,38),rose=RGB(255,239,236);
constexpr COLORREF lightSeries[]={RGB(77,225,186),RGB(116,192,255),RGB(196,166,255)};
constexpr COLORREF series[]={RGB(0,135,108),RGB(39,112,204),RGB(134,80,192)};
constexpr wchar_t ClassName[]=L"FonControl.V16.Window";
enum Action {Home=101,Care,Options,Follow,Pause,Minus,Plus,Lock,Once,ResetFilter,
    Remind,Hours,Startup,Logging,Folder,Exit,Hide,Show,SaveLogs,Capacity,Control,
    GeneralTab,AboutTab,Repo,Releases,CheckNow,AutoCheck};
enum Style {Nav,Plain,Primary,Secondary,Toggle,Choice,Link,Step,Tab};
struct Btn {int id,x,y,w,h;wstring text;Style style;HWND hwnd;bool enabled;};
inline bool isPage(int id){return id==Home||id==Control||id==Care||id==Options;}
// Only this plain snapshot crosses the process boundary. The UI has no device handles.
struct PanelState {
    Settings cfg{};
    History history{};
    SYSTEMTIME sampled{};
    int down=0;
    Mode mode=Observe;
    Reason reason=Normal;
    Fans fan{};
    Packet packet{};
    bool online=false,transition=false,saved=true,failed=false,canHide=false;
    bool ecoAccepted=false;
    int rpm=0,base=0,trim=0,pending=0;
    wchar_t status[128]{};
    template<class A> void capture(const A& app,bool tray){
        down=app.curve.down;
        cfg=app.cfg;mode=app.mode;reason=app.reason;fan=app.fan;packet=app.packet;
        online=app.online;transition=app.transition;saved=app.saved;
        failed=app.journal.failed;canHide=tray;
        rpm=app.rpm;base=app.base;trim=app.trim;pending=int(app.journal.buffered());
        lstrcpynW(status,app.statusText().c_str(),128);
    }
};

struct Panel {
    PanelState &a;
    HWND win=nullptr;
    HICON icon=nullptr;
    int page=Home,dpi=96,draft=500,hoverId=0,pointerX=-1;
    vector<Btn> items;
    bool login=false,stale=false;
    bool about=false;
    ReleaseCheck updates;
    wstring note;
    ULONGLONG noteUntil=0;
    explicit Panel(PanelState& state):a(state){}
    int px(int i)const{return MulDiv(i,dpi,96);}
    RECT r(int x,int y,int w,int h)const{return {px(x),px(y),px(x+w),px(y+h)};}
    struct Face {int id;HFONT font;};
    vector<Face> fonts;
    ~Panel(){releaseFonts();}
    void releaseFonts(){for(auto& f:fonts)DeleteObject(f.font);fonts.clear();}
    HFONT face(int size,bool bold,int type){
        int height=max(9,px(size));
        int id=height*16+type*2+int(bold);
        for(auto& f:fonts)if(f.id==id)return f.font;
        const wchar_t* name=type==2?L"Segoe Fluent Icons":type==1?
            (bold?L"Segoe UI Semibold":L"Segoe UI"):L"Microsoft YaHei UI";
        HFONT f=CreateFontW(-height,0,0,0,type==0&&bold?FW_BOLD:FW_NORMAL,FALSE,FALSE,FALSE,
            DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH,name);
        fonts.push_back({id,f});return f;
    }
    int label(HDC dc,int x,int y,int w,int h,const wstring& s,int size=14,COLORREF color=ink,
              bool bold=false,int align=DT_LEFT,int type=0){
        auto old=SelectObject(dc,face(size,bold,type));
        RECT q=r(x,y,w,h);
        SetBkMode(dc,TRANSPARENT);SetTextColor(dc,color);
        SIZE measured{};GetTextExtentPoint32W(dc,s.c_str(),int(s.size()),&measured);
#ifdef PANEL_TEST
        if(measured.cx>q.right-q.left+1)
            fprintf(stderr,"overflow: page %d dpi %d x=%d y=%d expected %ld px, has %ld px\n",
                page,dpi,x,y,measured.cx,q.right-q.left);
#endif
        DrawTextW(dc,s.c_str(),-1,&q,align|DT_VCENTER|DT_SINGLELINE|DT_NOPREFIX|DT_END_ELLIPSIS);
        SelectObject(dc,old);
        return MulDiv(measured.cx,96,dpi);
    }
    void glyph(HDC dc,int x,int y,int size,wchar_t symbol,COLORREF c){
        label(dc,x,y,size+4,size+4,wstring(1,symbol),size,c,false,DT_CENTER,2);
    }
    static Gdiplus::Color color(COLORREF c){return Gdiplus::Color(GetRValue(c),GetGValue(c),GetBValue(c));}
    void box(HDC dc,int x,int y,int w,int h,COLORREF fill,int radius=0,COLORREF border=CLR_INVALID){
        if(w<=0||h<=0)return;
        RECT q=r(x,y,w,h);
        if(!radius){
            auto brush=CreateSolidBrush(fill);FillRect(dc,&q,brush);DeleteObject(brush);return;
        }
        using namespace Gdiplus;
        Graphics g(dc);g.SetSmoothingMode(SmoothingModeAntiAlias);
        const REAL off=border==CLR_INVALID?0.0f:0.5f;
        REAL l=q.left-0.5f+off,t=q.top-0.5f+off,rr=q.right-0.5f-off,bb=q.bottom-0.5f-off;
        REAL d=min({REAL(px(radius*2)),rr-l,bb-t});
        if(d<=0)return;
        GraphicsPath path;
        path.AddArc(l,t,d,d,180,90);path.AddArc(rr-d,t,d,d,270,90);
        path.AddArc(rr-d,bb-d,d,d,0,90);path.AddArc(l,bb-d,d,d,90,90);path.CloseFigure();
        SolidBrush b(color(fill));g.FillPath(&b,&path);
        if(border!=CLR_INVALID){Pen p(color(border),1);g.DrawPath(&p,&path);}
    }
    void rule(HDC dc,int x,int y,int width,COLORREF c=line,bool vertical=false){
        RECT q{px(x),px(y),vertical?px(x)+1:px(x+width),vertical?px(y+width):px(y)+1};
        auto b=CreateSolidBrush(c);FillRect(dc,&q,b);DeleteObject(b);
    }
    void card(HDC dc,int y,int height){box(dc,Left,y,Span,height,white,12,line);}
    void dot(HDC dc,int x,int y,COLORREF c,int s=8){box(dc,x,y,s,s,c,s/2);}
    void badge(HDC dc,int x,int y,int w,const wstring& t,COLORREF fg=accent,COLORREF fill=mint){
        box(dc,x,y,w,26,fill,6);label(dc,x+4,y,w-8,26,t,13,fg,true,DT_CENTER);
    }
    void status(const wstring& s){note=s;noteUntil=GetTickCount64()+4500;if(win)InvalidateRect(win,nullptr,FALSE);}
    static LRESULT CALLBACK hover(HWND b,UINT m,WPARAM k,LPARAM l,UINT_PTR id,DWORD_PTR data){
        auto& panel=*reinterpret_cast<Panel*>(data);
        if(m==WM_ERASEBKGND)return 1; // paintButton covers the entire client area.
        if(m==WM_MOUSEMOVE&&panel.hoverId!=int(id)){
            panel.hoverId=int(id);
            TRACKMOUSEEVENT e{sizeof(e),TME_LEAVE,b,0};TrackMouseEvent(&e);
            InvalidateRect(b,nullptr,FALSE);
        }else if(m==WM_MOUSELEAVE){
            if(panel.hoverId==int(id))panel.hoverId=0;
            InvalidateRect(b,nullptr,FALSE);
        }else if(m==WM_SETCURSOR&&IsWindowEnabled(b)){
            SetCursor(LoadCursorW(nullptr,IDC_HAND));return TRUE;
        }else if(m==WM_NCDESTROY)RemoveWindowSubclass(b,hover,id);
        return DefSubclassProc(b,m,k,l);
    }
    void button(int id,int x,int y,int w,int h,const wstring& text,Style style=Secondary,bool enabled=true){
        HWND child=nullptr;
        if(win){
            child=CreateWindowExW(0,L"BUTTON",text.c_str(),WS_TABSTOP|WS_CHILD|WS_VISIBLE|BS_OWNERDRAW|
                (enabled?0:WS_DISABLED),px(x),px(y),px(x+w)-px(x),px(y+h)-px(y),win,
                (HMENU)(INT_PTR)id,GetModuleHandleW(nullptr),nullptr);
            SetWindowSubclass(child,hover,id,reinterpret_cast<DWORD_PTR>(this));
        }
        items.push_back({id,x,y,w,h,text,style,child,enabled});
    }
    void arrange(int focus=0){
        for(auto& b:items)if(b.hwnd)DestroyWindow(b.hwnd);
        items.clear();hoverId=0;pointerX=-1;
        button(Home,14,92,156,44,L"运行概览",Nav);
        button(Control,14,144,156,44,L"风扇控制",Nav);
        button(Care,14,196,156,44,L"滤网养护",Nav);
        button(Options,14,271,156,44,L"软件设置",Nav);
        if(page==Options){
            button(GeneralTab,356,22,124,36,L"常规与日志",Tab);
            button(AboutTab,484,22,124,36,L"原理与更新",Tab);
        }
        if(page==Control){
            button(Follow,756,110,136,40,a.mode==Auto?L"已启用":L"启用自动跟随",
                   a.mode==Auto?Link:Primary,a.mode!=Auto&&a.online&&a.fan.ok);
            button(Pause,756,207,136,40,a.mode==Observe?L"仅监测中":L"切换为仅监测",
                   a.mode==Observe?Link:Secondary,a.mode!=Observe);
            button(Minus,236,375,42,42,L"降低 25 RPM",Step,draft>FixedMin);
            button(Plus,426,375,42,42,L"提高 25 RPM",Step,draft<FixedMax);
            bool applied=a.mode==Fixed&&a.online&&draft==a.rpm;
            button(Lock,752,375,140,42,applied?L"已应用":L"应用固定档位",applied?Link:Primary,a.online&&!applied);
            button(Once,736,449,156,34,L"设定后完全退出…",Link,a.online);
        }else if(page==Care){
            button(ResetFilter,706,117,186,40,L"已清洁，重新校准…");
        }else if(page==Options&&about){
            button(Repo,743,99,149,38,L"打开 GitHub 仓库");
            button(AutoCheck,765,172,127,38,updates.automatic?L"自动检查已开启":L"自动检查已关闭",Toggle);
            button(CheckNow,591,240,134,38,updates.busy?L"检查中…":L"立即检查",Secondary,!updates.busy);
            button(Releases,737,240,155,38,updates.newer()?L"查看新版本":L"查看发布页",updates.newer()?Primary:Secondary);
        }else if(page==Options){
            button(Startup,770,96,122,38,login?L"开机启动已开启":L"开机启动已关闭",Toggle);
            button(Remind,770,164,122,38,a.cfg.notify?L"托盘通知已开启":L"托盘通知已关闭",Toggle);
            int h=a.cfg.filter.serviceHours;
            button(Hours,751,228,141,38,h?format(L"%d 小时",h):L"不按时长提醒",Choice);
            button(Logging,770,352,122,38,a.cfg.logs?L"日志已开启":L"日志已关闭",Toggle);
            button(Capacity,751,418,141,38,format(L"%d MiB",a.cfg.capacity),Choice,a.cfg.logs);
            button(Folder,236,481,144,37,L"打开日志目录");
            button(SaveLogs,392,481,106,37,L"立即写盘",Secondary,a.cfg.logs);
        }
        button(Hide,14,490,156,41,L"收至托盘",Plain,a.canHide);
        button(Exit,14,536,156,41,L"完全退出",Plain);
        if(win){
            auto ctrl=GetDlgItem(win,focus);
            if(focus&&(!ctrl||!IsWindowEnabled(ctrl)))ctrl=GetDlgItem(win,page);
            if(focus&&ctrl)SetFocus(ctrl);
            InvalidateRect(win,nullptr,FALSE);
        }
    }
    static wchar_t navIcon(int id){
        switch(id){
        case Home:return 0xf246;case Control:return 0xe9e9;case Care:return 0xe90f;
        case Options:return 0xe713;case Hide:return 0xe896;default:return 0xe7e8;
        }
    }
    void paintButton(HDC dc,const Btn& b,UINT state){
        int w=b.w,h=b.h;
        bool over=b.id==hoverId&&b.enabled,pressed=(state&ODS_SELECTED)!=0;
        // Native child bounds round both edges independently at fractional DPI.
        // Cover the extra pixel and let the control DC clip to its actual bounds.
        box(dc,0,0,w+2,h+2,b.style==Tab?paper:white);
        if(b.style==Tab){
            bool chosen=about==(b.id==AboutTab);
            box(dc,0,0,w,h,chosen?mint:over?white:paper,7,chosen||over?CLR_INVALID:line);
            label(dc,0,0,w,h,b.text,14,chosen?accent:slate,chosen,DT_CENTER);
            if(b.id==AboutTab&&updates.newer())dot(dc,w-17,14,accent,7);
        }else if(b.style==Nav||b.style==Plain){
            bool chosen=b.id==page;
            COLORREF c=!b.enabled?sub:chosen?accent:over&&b.id==Exit?red:over?ink:slate;
            if(chosen||over)box(dc,0,0,w,h,chosen?mint:b.id==Exit?rose:hint,8);
            glyph(dc,13,(h-22)/2,18,navIcon(b.id),c);
            label(dc,48,0,102,h,b.text,b.style==Nav?15:14,c,chosen);
            if(b.id==Care&&(a.cfg.filter.flagged||a.cfg.filter.ageDue()))dot(dc,135,h/2-4,warn);
            if(b.id==Options&&updates.newer())dot(dc,135,h/2-4,accent);
        }else if(b.style==Toggle){
            bool on=b.id==Startup?login:b.id==AutoCheck?updates.automatic:b.id==Logging?a.cfg.logs:a.cfg.notify;
            label(dc,0,0,w-56,h,on?L"已开启":L"已关闭",14,on?accent:sub,false,DT_RIGHT);
            box(dc,w-44,7,44,24,on?(over?active:accent):over?slate:sub,12);
            dot(dc,w-(on?21:41),10,white,18);
        }else{
            bool main=b.style==Primary,link=b.style==Link,current=b.id==Follow||b.id==Pause||b.id==Lock;
            COLORREF c=main?white:link?accent:ink;
            if(!b.enabled)c=(current&&link)?accent:sub;
            if(!link||over){
                COLORREF bg=!b.enabled?hint:main?(pressed?navy:over?active:accent):
                    pressed?mint:over?paper:white;
                box(dc,0,0,w,h,bg,7,main||link?CLR_INVALID:over?accent:line);
            }
            if(b.style==Step)glyph(dc,(w-20)/2,(h-20)/2,16,b.id==Plus?0xe710:0xe738,c);
            else if(link&&current){
                glyph(dc,35,(h-20)/2,16,0xe73e,c);
                label(dc,60,0,w-60,h,b.text,14,c,true);
            }else if(b.style==Choice){
                label(dc,13,0,w-39,h,b.text,14,c);
                glyph(dc,w-28,(h-16)/2,12,0xe70d,sub);
            }else label(dc,2,0,w-4,h,b.text,14,c,main,DT_CENTER);
        }
        if((state&ODS_FOCUS)&&!(state&ODS_NOFOCUSRECT)){
            auto q=r(4,4,w-8,h-8);DrawFocusRect(dc,&q);
        }
    }
    bool alarm()const{return a.cfg.filter.flagged||a.cfg.filter.ageDue();}
    bool trouble()const{return stale||!a.online||(!a.fan.ok&&!a.transition)||a.reason==Unexpected;}
    wstring mode()const{
        if(stale)return L"更新中断";
        if(!a.online)return L"未连接";
        if(a.mode==Auto)return !a.fan.ok&&!a.transition?L"保护供气":L"自动跟随";
        if(a.mode==Fixed)return L"固定档位";
        return a.packet[1]==136?L"旋钮控制":L"仅监测";
    }
    wstring runtime()const{
        auto seconds=a.cfg.filter.seconds;
        return format(L"%lld 小时 %lld 分钟",(long long)(seconds/3600),(long long)(seconds/60%60));
    }
    void frame(HDC dc){
        box(dc,0,0,W,H,paper);box(dc,0,0,Rail,H,white);rule(dc,Rail-1,0,H,line,true);
        DrawIconEx(dc,px(21),px(25),icon,px(32),px(32),0,nullptr,DI_NORMAL);
        label(dc,61,22,121,36,L"FonControl",21,ink,true,DT_LEFT,1);
        rule(dc,21,255,142);rule(dc,21,474,142);rule(dc,21,596,142);
        label(dc,29,599,134,41,L"VERSION   " FC_VERSION_W,12,sub,true,DT_LEFT,1);
        const wchar_t* title=page==Home?L"运行概览":page==Control?L"风扇控制":page==Care?L"滤网养护":L"软件设置";
        label(dc,Left,20,130,40,title,25,ink,true);
        if(page==Home||page==Control)
            badge(dc,329,28,82,mode(),trouble()?warn:accent,trouble()?amber:mint);
        label(dc,687,22,108,36,L"llano V16",16,slate,true,DT_RIGHT,1);
        rule(dc,811,31,18,line,true);
        dot(dc,827,36,a.online&&!stale?accent:warn);
        label(dc,844,22,79,36,stale?L"更新中断":a.online?L"USB 已连接":L"USB 断开",13,a.online&&!stale?accent:warn);
        rule(dc,Left,599,Span);
        bool notice=GetTickCount64()<noteUntil;
        wstring footer=stale?L"后台未响应，显示的是上次读数":a.failed||!a.saved?
            L"无法写入本地数据，请检查日志目录和磁盘空间":notice?note:
            page==Options&&about?L"仅查询 GitHub 版本，不上传硬件读数或日志":
            page==Options?(a.ecoAccepted?L"后台节能优先，核心由 Windows 调度":L"后台使用 Windows 默认调度"):
            page==Control?L"程序只调整底座，不修改笔记本内扇设置":
            page==Care?L"偏离也可能来自密封松动或进风口遮挡":
            L"底座显示 USB 设定值，内扇显示实测转速";
        label(dc,Left,600,471,42,footer,13,stale||a.failed||!a.saved?red:notice?accent:sub,notice);
        auto& t=a.sampled;
        label(dc,684,600,232,42,format(L"每 2 秒更新    %02d:%02d:%02d",t.wHour,t.wMinute,t.wSecond),13,sub,false,DT_RIGHT);
    }
    void metric(HDC dc,int i){
        int x=Left+24+i*235;
        int value=i==0?(a.online?a.rpm:-1):i==1?a.fan.cpu:a.fan.gpu;
        auto color=lightSeries[i];dot(dc,x,104,color,9);
        label(dc,x+17,94,156,28,i==0?L"底座设定":i==1?L"CPU 内扇":L"GPU 内扇",15,white,true);
        if(value>0){
            int extent=label(dc,x-1,120,143,58,to_wstring(value),43,white,true,DT_LEFT,1);
            label(dc,x+extent+8,140,55,30,L"RPM",15,dim,true,DT_LEFT,1);
        }else label(dc,x,121,186,55,value==0?L"已停转":!i?L"未连接":a.transition?L"启停中":L"读数异常",25,
                   value==0?white:RGB(255,211,146),true);
        if(!i){
            wstring detail=!a.online?L"检查 USB 连接":a.mode==Observe?L"程序仅读取设定":a.mode==Fixed?L"当前档位保持不变":
                !a.fan.ok&&!a.transition?L"传感器保护生效":a.down?L"正在等待降速":
                format(L"基础 %d    补偿 +%d",a.base,a.trim);
            label(dc,x,178,192,29,detail,14,dim);
        }else if(value>=0){
            int pct=percent(i==1?a.fan.cp:a.fan.gp);
            label(dc,x,178,95,29,format(L"占空比 %d%%",pct),14,dim);
            box(dc,x+98,190,88,6,RGB(60,87,103),3);
            if(pct)box(dc,x+98,190,max(4,88*pct/100),6,color,3);
        }else label(dc,x,178,184,29,a.transition?L"等待转速稳定":L"缺少有效转速",14,dim);
    }
    int pointAt(int x)const{
        return x<0?-1:a.history.nearest(MulDiv(px(ChartR)-x,History::MaxAge,px(ChartR)-px(ChartL)));
    }
    void chart(HDC dc){
        auto& h=a.history;
        int high=h.ceiling();
        card(dc,238,238);
        label(dc,236,251,124,31,L"转速趋势",17,ink,true);
        label(dc,316,253,58,29,L"RPM",13,sub,true,DT_LEFT,1);
        for(int j=0;j<3;++j){
            int x=446+96*j;dot(dc,x,263,series[j]);
            label(dc,x+14,250,82,34,j==0?L"底座设定":j==1?L"CPU 内扇":L"GPU 内扇",13,slate);
        }
        label(dc,773,250,119,34,L"最近 2 分钟",13,sub,false,DT_RIGHT);
        for(int i=0;i<=4;++i){
            int y=ChartB-(ChartB-ChartT)*i/4,x=ChartL+(ChartR-ChartL)*i/4;
            rule(dc,ChartL,y,ChartR-ChartL,i==0?line:hint);
            label(dc,227,y-11,48,22,to_wstring(high*i/4),13,sub,false,DT_RIGHT,1);
            label(dc,x-32,439,64,25,i==4?L"现在":format(L"%d 秒前",120-i*30),12,sub,false,DT_CENTER);
        }
        if(!h.size){
            box(dc,487,349,169,38,white);
            label(dc,320,349,502,38,L"正在等待第一组采样",14,sub,false,DT_CENTER);return;
        }
        int focus=pointAt(pointerX);
        auto xcoord=[&](int i){return ChartR-MulDiv(int(h.latest().at-h.ago(i).at),ChartR-ChartL,History::MaxAge);};
        auto ycoord=[&](int v){return float(px(ChartB))-float(v)*(px(ChartB)-px(ChartT))/high;};
        if(focus>=0)rule(dc,xcoord(focus),ChartT,ChartB-ChartT,RGB(141,161,175),true);
        {
            using namespace Gdiplus;
            Graphics g(dc);g.SetSmoothingMode(SmoothingModeAntiAlias);
            for(int j=0;j<3;j++){
                Pen p(color(series[j]),REAL(px(2)));p.SetLineJoin(LineJoinRound);
                SolidBrush b(color(series[j]));SolidBrush edge(color(white));
                PointF path[History::Count];int n=0;
                auto flush=[&](){
                    if(n>1)g.DrawLines(&p,path,n);
                    if(n==1){
                        REAL r=REAL(px(2));
                        g.FillEllipse(&b,path[0].X-r,path[0].Y-r,2*r,2*r);
                    }
                    n=0;
                };
                for(int i=0;h.current(i);i++){
                    int v=h.ago(i).value(j);
                    if(v<0){flush();continue;}
                    if(i&&!History::continuous(h.ago(i),h.ago(i-1)))flush();
                    path[n++]=PointF(REAL(px(xcoord(i))),ycoord(v));
                }
                flush();
                for(int i:{0,focus}){
                    if(!h.current(i)||h.ago(i).value(j)<0)continue;
                    REAL x=REAL(px(xcoord(i))),y=ycoord(h.ago(i).value(j));
                    REAL rad=REAL(px(focus==i?5:4)),in=rad-max(1,px(1));
                    g.FillEllipse(&edge,x-rad,y-rad,2*rad,2*rad);
                    g.FillEllipse(&b,x-in,y-in,2*in,2*in);
                }
            }
        }
        if(focus>=0){
            int x=xcoord(focus);x+=x>688?-188:14;
            box(dc,x,294,174,131,navy,9);
            auto& point=h.ago(focus);
            int seconds=int((h.latest().at-point.at+500)/1000);
            label(dc,x+14,300,146,26,seconds?format(L"%d 秒前",seconds):L"当前读数",13,white,true);
            for(int i=0;i<3;++i){
                int y=328+28*i,v=point.value(i);
                label(dc,x+14,y,64,24,i==0?L"底座":i==1?L"CPU":L"GPU",13,lightSeries[i],true);
                label(dc,x+69,y,91,24,v<0?L"无读数":format(L"%d RPM",v),13,white,false,DT_RIGHT);
            }
        }
    }
    wstring explanation()const{
        if(stale)return L"后台响应中断，请稍后再试";
        if(!a.online||a.mode!=Auto||!a.fan.ok||a.transition)return a.status;
        if(a.down)return format(L"目标转速降低，若保持稳定，约 %d 秒后降速",16-a.down);
        if(!a.fan.cpu||!a.fan.gpu)return a.status;
        if(a.trim>0)return format(L"基础设定 %d RPM，按内扇转速偏差补偿 %d RPM",a.base,a.trim);
        int c=percent(a.fan.cp),g=percent(a.fan.gp);
        if(c==g)return format(L"两只内扇占空比均为 %d%%，底座跟随至 %d RPM",c,a.base);
        return format(L"%ls 内扇需求较高，按其 %d%% 占空比跟随",c>g?L"CPU":L"GPU",max(c,g));
    }
    void home(HDC dc){
        box(dc,Left,78,Span,144,navy,12);
        for(int i=0;i<3;i++){
            if(i)rule(dc,Left+235*i,101,98,RGB(61,85,100),true);
            metric(dc,i);
        }
        chart(dc);
        box(dc,Left,492,444,90,white,10,line);
        box(dc,672,492,244,90,white,10,line);
        glyph(dc,232,509,18,trouble()?0xe7ba:0xe946,trouble()?warn:accent);
        label(dc,262,502,310,35,L"调速说明",16,ink,true);
        label(dc,234,537,403,31,explanation(),14,trouble()?warn:slate);
        glyph(dc,692,509,18,0xe90f,alarm()?warn:accent);
        label(dc,722,502,160,35,alarm()?L"建议检查滤网":L"滤网养护",16,alarm()?warn:ink,true);
        label(dc,694,537,208,31,L"已运行 "+runtime(),14,slate);
    }
    wstring fixedCaption()const{
        if(!a.online)return L"请先连接底座";
        if(draft==a.rpm)return a.mode==Fixed?L"此档位已生效":L"与当前设定相同";
        if(draft==a.cfg.fixed&&a.saved)return format(L"已保存  ·  当前 %d RPM",a.rpm);
        return format(L"当前 %d RPM  ·  新值未应用",a.rpm);
    }
    void control(HDC dc){
        card(dc,78,196);
        for(int i=0;i<2;i++){
            int y=100+i*97;
            bool selected=i?a.mode==Observe:a.mode==Auto;
            box(dc,236,y+7,43,43,selected?mint:paper,9);
            glyph(dc,245,y+16,21,i?0xe9d9:0xec4a,selected?accent:slate);
            label(dc,295,y-3,180,30,i?L"仅监测":L"自动跟随",17,ink,true);
            label(dc,295,y+28,443,26,i?L"停止写入底座，继续显示实时读数。":
                  L"根据内扇需求调速，升速及时，降速有延迟。",14,slate);
        }
        rule(dc,236,176,656);
        card(dc,290,206);
        label(dc,236,304,135,35,L"固定档位",17,ink,true);
        label(dc,235,337,653,27,L"选择 325 至 1500 RPM，每次调整 25 RPM。应用后将停止自动跟随。",14,slate);
        box(dc,285,375,134,42,paper,7);
        label(dc,285,375,134,42,format(L"%d RPM",draft),19,ink,true,DT_CENTER,1);
        bool same=a.mode==Fixed&&a.rpm==draft&&a.online;
        label(dc,488,375,252,42,fixedCaption(),14,same?accent:slate);
        rule(dc,236,434,656);
        label(dc,236,448,483,36,L"退出程序后将停止跟随、日志记录和提醒。",13,sub);
        box(dc,Left,512,Span,70,trouble()?amber:mint,10);
        glyph(dc,233,536,18,0xe946,trouble()?warn:accent);
        label(dc,265,520,626,27,a.online?format(L"底座当前设定    %d RPM",a.rpm):L"底座未连接",14,trouble()?warn:active,true);
        label(dc,265,547,626,25,trouble()||a.mode!=Auto?a.status:
            L"自动基础范围 500–1100 RPM。需求降低持续 16 秒后，每次最多降 100 RPM。",13,slate);
    }
    void care(HDC dc){
        const auto& f=a.cfg.filter;
        bool due=alarm();
        box(dc,Left,78,Span,119,due?amber:white,12,due?RGB(236,205,155):line);
        label(dc,236,91,443,33,f.flagged?L"供气持续偏离，请检查滤网和密封":
            f.ageDue()?L"已到维护时间":L"未发现持续偏离",18,due?warn:ink,true);
        label(dc,236,124,465,29,L"累计运行 "+runtime()+(f.serviceHours?
              format(L"    /    提醒周期 %d 小时",f.serviceHours):L"    /    未启用时长提醒"),14,slate);
        label(dc,236,154,641,27,L"清洁滤网后再重新校准，程序会按档位学习新的补偿基准。",13,sub);
        card(dc,213,369);
        label(dc,236,227,273,35,L"各档位监测",17,ink,true);
        int ix=a.mode==Auto?binFor(a.fan):-1;
        label(dc,468,228,422,34,ix<0?L"当前工况不参与偏离判断":format(L"当前匹配双扇 %d%% 档",Duty[ix]),14,ix<0?sub:accent,false,DT_RIGHT);
        int cols[]={236,392,549,740};
        const wchar_t* hdr[]={L"内扇占空比",L"基础设定",L"补偿基准",L"连续偏离"};
        box(dc,Left+1,271,Span-2,37,paper);
        for(int i=0;i<4;i++)label(dc,cols[i],271,149,37,hdr[i],13,sub,true);
        for(int i=0;i<5;i++){
            auto &cell=f.cell[i];int y=308+i*42;
            bool marked=ix==i;
            if(marked)box(dc,Left+1,y,Span-2,42,mint);
            label(dc,cols[0],y,77,42,format(L"%d%%",Duty[i]),16,marked?active:ink,true,DT_LEFT,1);
            if(marked)label(dc,cols[0]+53,y,65,42,L"当前",13,active);
            label(dc,cols[1],y,145,42,format(L"%d RPM",Duty[i]*10+100),15,ink,false,DT_LEFT,1);
            label(dc,cols[2],y,159,42,cell.learning?format(L"学习中  %d / 3",3-cell.learning):format(L"+%d RPM",cell.ref),14,ink);
            label(dc,cols[3],y,134,42,format(L"%d / 6 组",cell.score),14,cell.score>=4?warn:slate,cell.score>=4);
            if(i<4&&ix!=i&&ix!=i+1)rule(dc,236,y+41,656,hint);
        }
        rule(dc,236,518,656);
        label(dc,236,526,653,22,L"每档累计 5 分钟有效数据为一组。组内偏离时间达到 75% 时记一次偏离。",13,sub);
        label(dc,236,549,653,23,L"同一档位连续偏离 6 组后提醒检查。提醒周期和通知可在软件设置中调整。",13,sub);
    }
    void information(HDC dc){
        card(dc,78,221);
        label(dc,236,91,470,31,L"FonControl   v" FC_VERSION_W,19,ink,true,DT_LEFT,1);
        label(dc,236,120,472,27,FC_REPO L"     /     MIT License",14,slate,false,DT_LEFT,1);
        rule(dc,236,155,656);
        label(dc,236,161,479,28,L"自动检查新版本",15,ink,true);
        label(dc,236,190,505,26,L"打开面板时每天最多自动检查一次。仅提示，安装由你决定。",13,sub);
        rule(dc,236,224,656);
        glyph(dc,236,248,18,updates.failed?0xe7ba:0xe895,updates.failed?warn:accent);
        label(dc,266,239,322,39,updates.caption(),14,updates.failed?warn:accent,true);
        label(dc,Left,307,386,40,L"底座如何调速",17,ink,true);
        card(dc,352,230);
        auto row=[&](int y,const wchar_t* title,const wchar_t* body){
            label(dc,236,y,149,31,title,15,ink,true);
            label(dc,236,y+29,656,25,body,14,slate);
        };
        row(362,L"跟随内扇需求",L"每 2 秒读取两只内扇，按较高占空比调节底座。需要加速时立即响应，降速等待 16 秒。");
        rule(dc,236,427,656,hint);
        row(436,L"稳定后微调",L"双扇匹配校准档时，比较转速与抬起时的参考值。每次补偿 25 RPM，最多增加 150 RPM。");
        rule(dc,236,501,656,hint);
        row(510,L"判断进风变化",L"持续偏离会提示检查滤网和密封。转速只能间接反映供气情况，无法确认正压或积灰量。");
    }
    void options(HDC dc){
        if(about){information(dc);return;}
        card(dc,78,208);
        auto row=[&](int y,const wchar_t* caption,const wchar_t* detail){
            label(dc,236,y+5,487,28,caption,15,ink,true);
            label(dc,236,y+32,498,26,detail,13,sub);
        };
        row(81,L"登录 Windows 时启动",L"启动后收至托盘，保留上次的控制模式。实体旋钮优先。");
        rule(dc,236,148,656);
        row(149,L"滤网托盘通知",L"维护到期或持续偏离时提醒。关闭后仍可在滤网养护中查看。");
        rule(dc,236,215,656);
        row(216,L"维护提醒周期",L"按底座连接时长累计。关闭时长提醒后仍会检查持续偏离。");
        label(dc,Left,298,286,39,L"本地日志",17,ink,true);
        card(dc,338,244);
        row(339,L"记录运行日志",L"默认关闭。仅排查问题或优化时开启，记录保存在本机。");
        rule(dc,236,405,656);
        row(406,L"日志总上限",L"按需占用磁盘，达到上限后轮换较早的记录。");
        label(dc,521,481,369,37,a.cfg.logs?format(L"待写入 %.1f KiB",a.pending/1024.0):L"日志已关闭",13,sub,false,DT_RIGHT);
        rule(dc,236,533,656);
        label(dc,236,539,655,36,a.cfg.logs?L"常规每 5 分钟批量写入。完全退出时保存最后一批记录。":
              L"日志关闭时，自动跟随、转速趋势和滤网提醒仍可正常使用。",13,sub);
    }
    void draw(HDC dc){
        frame(dc);
        if(page==Home)home(dc);
        else if(page==Control)control(dc);
        else if(page==Care)care(dc);
        else options(dc);
    }
};
} // namespace fc
