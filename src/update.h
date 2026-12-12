#pragma once
#include "version.h"
#include <windows.h>
#include <winhttp.h>
#include <cstdint>
#include <ctime>
#include <string>

namespace fc {
constexpr wchar_t RepoLink[]=L"https://github.com/" FC_REPO;
constexpr wchar_t LatestLink[]=L"https://github.com/" FC_REPO L"/releases/latest";
constexpr wchar_t LatestPath[]=L"/" FC_REPO L"/releases/latest";
constexpr UINT CheckedRelease=WM_APP+57;
// Only accept canonical, non-preview vMAJOR.MINOR.PATCH tags. Network text is
// never passed to a shell or displayed directly. Reserve zero for "no result".
inline unsigned parseTag(const wchar_t* text){
    if(!text||*text++!=L'v')return 0;
    unsigned combined=0;
    for(int i=0;i<3;++i){
        if(i&&*text++!=L'.')return 0;
        const auto start=text;
        unsigned v=0;
        while(*text>=L'0'&&*text<=L'9'){
            if(text-start>=3)return 0;
            v=v*10+(*text++-L'0');
        }
        if(text==start||(text-start>1&&*start==L'0'))return 0;
        combined=combined*1000+v;
    }
    return *text?0:combined;
}
inline unsigned readRelease(const wchar_t* location){
    constexpr wchar_t tag[]=L"https://github.com/" FC_REPO L"/releases/tag/";
    constexpr size_t n=sizeof(tag)/sizeof(wchar_t)-1;
    return location&&!_wcsnicmp(location,tag,n)?parseTag(location+n):0;
}
inline std::wstring versionText(unsigned n){
    return std::to_wstring(n/1000000)+L"."+std::to_wstring(n/1000%1000)+L"."+std::to_wstring(n%1000);
}
struct ReleaseCheck {
    static constexpr wchar_t key[]=L"Software\\FonControl";
    bool automatic=true,busy=false,failed=false;
    unsigned latest=0;
    int64_t last=0;
    bool newer()const{return latest>parseTag(L"v" FC_VERSION_W);}
    bool due(int64_t now)const{
        return automatic&&!busy&&(!last||now<last||now-last>=86400);
    }
    bool setAutomatic(bool v){
        DWORD enabled=v;
        if(RegSetKeyValueW(HKEY_CURRENT_USER,key,L"AutoCheck",REG_DWORD,&enabled,sizeof(enabled)))return false;
        automatic=v;return true;
    }
    void load(){
        DWORD v=1,sz=sizeof(v);
        if(!RegGetValueW(HKEY_CURRENT_USER,key,L"AutoCheck",RRF_RT_REG_DWORD,nullptr,&v,&sz))automatic=v!=0;
        uint64_t cache[2]{};sz=sizeof(cache);
        if(!RegGetValueW(HKEY_CURRENT_USER,key,L"ReleaseCache",RRF_RT_REG_BINARY,nullptr,cache,&sz)
            &&sz==sizeof(cache)&&cache[0]<=INT64_MAX&&cache[1]<1000000000){
            last=cache[0];latest=unsigned(cache[1]);failed=latest==0;
        }
    }
    void cacheResult()const{
        uint64_t cache[2]={uint64_t(last),latest};
        RegSetKeyValueW(HKEY_CURRENT_USER,key,L"ReleaseCache",REG_BINARY,cache,sizeof(cache));
    }
    void begin(){
        busy=true;last=time(nullptr);
        // A quick close during the request must not trigger a new check at every reopen.
        cacheResult();
    }
    void done(unsigned value){
        busy=false;failed=!value;latest=value;last=time(nullptr);
        cacheResult();
    }
    std::wstring caption()const{
        if(busy)return L"正在查询 GitHub…";
        if(failed)return L"未能获取正式版，请稍后重试";
        if(!latest)return L"尚未检查更新";
        if(newer())return L"发现新版本 v"+versionText(latest);
        return latest==parseTag(L"v" FC_VERSION_W)?L"已是最新正式版":L"当前版本高于已发布版本";
    }
};
// Resolve WinHTTP only in the temporary panel. No TLS override, cookies,
// credentials, redirect following, response body, download or executable update.
inline unsigned queryRelease(){
    HMODULE lib=LoadLibraryExW(L"winhttp.dll",nullptr,LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(!lib)return 0;
    struct Unload {HMODULE lib;~Unload(){FreeLibrary(lib);}} unload{lib};
#define FC_HTTP(fn) auto fn##Call=reinterpret_cast<decltype(&fn)>(GetProcAddress(lib,#fn)); if(!fn##Call)return 0
    FC_HTTP(WinHttpOpen);FC_HTTP(WinHttpSetTimeouts);FC_HTTP(WinHttpConnect);
    FC_HTTP(WinHttpOpenRequest);FC_HTTP(WinHttpSetOption);FC_HTTP(WinHttpSendRequest);
    FC_HTTP(WinHttpReceiveResponse);FC_HTTP(WinHttpQueryHeaders);FC_HTTP(WinHttpCloseHandle);
#undef FC_HTTP
    struct Internet {
        HINTERNET h;
        decltype(WinHttpCloseHandleCall) close;
        ~Internet(){if(h)close(h);}
    };
    Internet session{WinHttpOpenCall(L"FonControl",WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                   nullptr,nullptr,0),WinHttpCloseHandleCall};
    if(!session.h||!WinHttpSetTimeoutsCall(session.h,3000,4000,4000,5000))return 0;
    Internet host{WinHttpConnectCall(session.h,L"github.com",INTERNET_DEFAULT_HTTPS_PORT,0),WinHttpCloseHandleCall};
    if(!host.h)return 0;
    Internet req{WinHttpOpenRequestCall(host.h,L"HEAD",LatestPath,nullptr,nullptr,nullptr,
                          WINHTTP_FLAG_SECURE|WINHTTP_FLAG_REFRESH),WinHttpCloseHandleCall};
    DWORD disabled=WINHTTP_DISABLE_COOKIES|WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_AUTHENTICATION;
    if(!req.h||!WinHttpSetOptionCall(req.h,WINHTTP_OPTION_DISABLE_FEATURE,&disabled,sizeof(disabled))||
       !WinHttpSendRequestCall(req.h,nullptr,0,nullptr,0,0,0)||!WinHttpReceiveResponseCall(req.h,nullptr))return 0;
    DWORD code=0,sz=sizeof(code);
    if(!WinHttpQueryHeadersCall(req.h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,nullptr,&code,&sz,nullptr)
       ||(code!=302&&code!=301&&code!=307&&code!=308))return 0;
    wchar_t dest[256]{};sz=sizeof(dest)-sizeof(wchar_t);
    return WinHttpQueryHeadersCall(req.h,WINHTTP_QUERY_LOCATION,nullptr,dest,&sz,nullptr)?readRelease(dest):0;
}
inline DWORD WINAPI fetchRelease(void* arg){
    const auto value=queryRelease();
    PostMessageW(static_cast<HWND>(arg),CheckedRelease,value,0);
    return 0;
}
} // namespace fc
