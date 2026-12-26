#pragma once
#include "panel.h"
#include <type_traits>
namespace fc {
constexpr UINT SyncPanel=WM_APP+51,Changed=WM_APP+52,RestorePanel=WM_APP+53,ShutdownPanel=WM_APP+54;
constexpr int ReadView=1,Detach=2;
constexpr wchar_t PanelClass[]=L"FonControl.V16.Panel";
constexpr DWORD Magic=0x46433135;
enum Response {NoReply,Done,Failed,Exiting};
// An unnamed, inherited section for just one panel. Only the child submits
// commands. The core writes snapshots only in response to a synchronous request.
struct Channel {
    DWORD magic=Magic;
    HWND core=nullptr;
    DWORD pid=0;
    LONG command=0;
    PanelState state{};
};
static_assert(std::is_trivially_copyable_v<Channel> && sizeof(Channel)<4096);
inline DWORD owner(HWND w){
    DWORD id=0;
    if(w)GetWindowThreadProcessId(w,&id);
    return id;
}
struct Child {
    Channel* shared=nullptr;
    HANDLE process=nullptr;
    DWORD id=0;
    HWND window=nullptr;
    int target=Home;
    bool live(){
        if(!process)return false;
        if(WaitForSingleObject(process,0)==WAIT_TIMEOUT)return true;
        release();return false;
    }
    void release(){
        if(process)CloseHandle(process);
        if(shared)UnmapViewOfFile(shared);
        shared=nullptr;process=nullptr;window=nullptr;id=0;
    }
    void post(UINT msg,int value=0){
        if(window && owner(window)==id)PostMessageW(window,msg,value,0);
    }
    bool open(HWND core,int page){
        if(live()){
            if(page)target=page;
            AllowSetForegroundWindow(id);
            post(RestorePanel,page);
            return true;
        }
        SECURITY_ATTRIBUTES sa{sizeof(sa),nullptr,TRUE};
        HANDLE h=CreateFileMappingW(INVALID_HANDLE_VALUE,&sa,PAGE_READWRITE,0,sizeof(Channel),nullptr);
        if(!h)return false;
        shared=(Channel*)MapViewOfFile(h,FILE_MAP_WRITE,0,0,sizeof(Channel));
        if(!shared){CloseHandle(h);return false;}
        *shared=Channel{};shared->core=core;shared->pid=GetCurrentProcessId();
        target=page?page:Home;
        auto path=exePath();
        auto arg=L"\""+path+L"\" --panel "+std::to_wstring((UINT_PTR)h);
        // Only pass the one mapping, never the device or file handles.
        STARTUPINFOEXW si{};si.StartupInfo.cb=sizeof(si);
        PROCESS_INFORMATION pi{};
        SIZE_T bytes=0;
        InitializeProcThreadAttributeList(nullptr,1,0,&bytes);
        std::vector<unsigned char> attrs(bytes);
        si.lpAttributeList=(LPPROC_THREAD_ATTRIBUTE_LIST)attrs.data();
        bool init=bytes&&InitializeProcThreadAttributeList(si.lpAttributeList,1,0,&bytes);
        bool ok=init&&UpdateProcThreadAttribute(si.lpAttributeList,0,PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                     &h,sizeof(h),nullptr,nullptr)&&
            CreateProcessW(path.c_str(),arg.data(),nullptr,nullptr,TRUE,EXTENDED_STARTUPINFO_PRESENT,
                           nullptr,nullptr,&si.StartupInfo,&pi);
        if(init)DeleteProcThreadAttributeList(si.lpAttributeList);
        CloseHandle(h);
        if(!ok){release();return false;}
        process=pi.hProcess;id=pi.dwProcessId;CloseHandle(pi.hThread);
        AllowSetForegroundWindow(id);return true;
    }
    bool accept(HWND sender){
        if(!live()||!sender||owner(sender)!=id||(window&&window!=sender))return false;
        window=sender;return true;
    }
    ~Child(){release();}
};
inline bool validFixed(int rpm){return rpm>=FixedMin&&rpm<=FixedMax&&rpm%25==0;}
} // namespace fc
