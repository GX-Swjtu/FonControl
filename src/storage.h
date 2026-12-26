#pragma once
#include "control.h"
#include "diagnostics.h"
#include <windows.h>
#include <shlobj.h>
#include <string>
#include <ctime>
#include <cstdio>
#include <cstdarg>
namespace fc {
inline wstring format(const wchar_t* fmt,...){
    wchar_t s[1024]{};va_list args;va_start(args,fmt);vswprintf(s,1024,fmt,args);va_end(args);return s;
}
inline wstring exePath(){
    wchar_t s[2048]{};GetModuleFileNameW(nullptr,s,2048);return s;
}
inline bool autoStart(bool write=false,bool on=false){
    const auto cmd=L"\""+exePath()+L"\" --login";
    const auto key=L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    const auto name=L"FonControlV16";
    if(!write){
        wchar_t s[2080]{};DWORD n=sizeof(s);
        return RegGetValueW(HKEY_CURRENT_USER,key,name,RRF_RT_REG_SZ,nullptr,s,&n)==0&&cmd==s;
    }
    if(on)return RegSetKeyValueW(HKEY_CURRENT_USER,key,name,REG_SZ,cmd.c_str(),DWORD((cmd.size()+1)*sizeof(wchar_t)))==0;
    return RegDeleteKeyValueW(HKEY_CURRENT_USER,key,name)==0;
}
struct Settings {
    uint32_t signature=0x46433103;
    int fixed=500, mode=Observe, logs=0, notify=1;
    // Uses previously zero padding, leaving v1.0 filter and checksum offsets intact.
    int capacity=128;
    Filter filter{};
    uint32_t check=0;
    uint32_t hash() const {
        const unsigned char* p=reinterpret_cast<const unsigned char*>(this);
        uint32_t h=2166136261u;
        for(size_t i=0;i<offsetof(Settings,check);i++)h=(h^p[i])*16777619u;
        return h;
    }
    bool validState()const{
        if(signature!=0x46433103||hash()!=check||fixed<FixedMin||fixed>FixedMax||fixed%25||
           mode<Observe||mode>Fixed||(logs!=0&&logs!=1)||(notify!=0&&notify!=1)||
           filter.trigger>=5||filter.trigger< -1||filter.seconds<0||filter.seconds>INT64_MAX-86400||
           !validPeriod(filter.serviceHours))return false;
        for(auto& c:filter.cell){
            if(c.ref<0||c.ref>150||c.score<0||c.score>6||c.total<0||c.total>=300||c.total%Interval||
               c.high<0||c.high>c.total||c.learning<0||c.learning>3||c.hits<0||c.hits>150*c.total||
               c.sum<0||c.sum>450||c.last<0)return false;
        }
        return true;
    }
};
static_assert(sizeof(Settings)==256 && offsetof(Settings,filter)==24 && offsetof(Settings,check)==248);
inline wstring dataDir(){
    wchar_t path[MAX_PATH]{};
    if(FAILED(SHGetFolderPathW(nullptr,CSIDL_LOCAL_APPDATA,nullptr,SHGFP_TYPE_CURRENT,path)))return {};
    wstring d=wstring(path)+L"\\FonControl";
    if(!CreateDirectoryW(d.c_str(),nullptr)&&GetLastError()!=ERROR_ALREADY_EXISTS)return {};
    return d;
}
inline bool save(const wstring& dir,Settings &s){
    if(dir.empty())return false;
    s.check=s.hash();
    auto tmp=dir+L"\\state.tmp";
    FILE* f=_wfopen(tmp.c_str(),L"wb");
    if(!f)return false;
    bool ok=fwrite(&s,sizeof s,1,f)==1;
    if(fclose(f)!=0||!ok)return false;
    return MoveFileExW(tmp.c_str(),(dir+L"\\state.bin").c_str(),MOVEFILE_REPLACE_EXISTING)!=FALSE;
}
inline bool load(const wstring& dir,Settings& s){
    Settings v{};
    if(dir.empty())return false;
    FILE* f=_wfopen((dir+L"\\state.bin").c_str(),L"rb");
    if(!f)return false;
    bool ok=fread(&v,sizeof v,1,f)==1 && fgetc(f)==EOF && !ferror(f) && v.validState();
    fclose(f);if(ok){
        s=v;if(!allowedCapacity(s.capacity))s.capacity=128;
        s.filter.expire(time(nullptr));
    }return ok;
}
inline bool saveQuiet(const wstring& dir,const QuietPlan& q){
    if(dir.empty()||!q.valid())return false;
    auto tmp=dir+L"\\quiet.tmp";
    FILE* f=_wfopen(tmp.c_str(),L"wb");
    if(!f)return false;
    bool ok=fwrite(&q,sizeof q,1,f)==1;
    if(fclose(f)!=0||!ok)return false;
    return MoveFileExW(tmp.c_str(),(dir+L"\\quiet.bin").c_str(),MOVEFILE_REPLACE_EXISTING)!=FALSE;
}
inline QuietPlan loadQuiet(const wstring& dir){
    if(dir.empty())return {};
    FILE* f=_wfopen((dir+L"\\quiet.bin").c_str(),L"rb");
    if(!f)return {};
    QuietPlan q{};
    bool ok=fread(&q,sizeof q,1,f)==1&&fgetc(f)==EOF&&!ferror(f)&&q.valid();
    fclose(f);return ok?q:QuietPlan{};
}
struct Journal {
    wstring dir;
    string pending;
    static constexpr unsigned Limit=4*MiB;
    Diagnostics detail;
    int capacity=128;
    bool failed=false,enabled=true;
    int n=0,samples=0,pads=0,sumC=0,sumG=0,sumP=0,sumQ=0,sumT=0,sumU=0,writes=0,missed=0;
    int padTotal=0,padMin=0,padMax=0,cmin=0,cmax=0,gmin=0,gmax=0;
    static constexpr const char* header="local_time,event,mode,samples,valid,mean_cpu_pwm_pct,mean_gpu_pwm_pct,mean_cpu_rpm,mean_gpu_rpm,mean_cpu_temp_raw,mean_gpu_temp_raw,pad_last,pad_min,pad_max,pad_mean,base_last,trim_last,writes,drift_windows,filter_hours,missed,cpu_pwm_min,cpu_pwm_max,gpu_pwm_min,gpu_pwm_max\r\n";
    void clearWindow(){
        n=samples=pads=sumC=sumG=sumP=sumQ=sumT=sumU=writes=padTotal=padMin=padMax=cmin=cmax=gmin=gmax=0;
    }
    void add(Fans f,int pad,bool wrote){
        if(!enabled)return;
        ++n;writes+=wrote;
        if(pad){
            if(!pads)padMin=padMax=pad;
            padMin=min(padMin,pad);padMax=max(padMax,pad);padTotal+=pad;++pads;
        }
        if(!f.ok)return;
        int c=percent(f.cp),g=percent(f.gp);
        if(!samples){cmin=cmax=c;gmin=gmax=g;}
        cmin=min(cmin,c);cmax=max(cmax,c);gmin=min(gmin,g);gmax=max(gmax,g);
        ++samples;sumC+=f.cpu;sumG+=f.gpu;sumP+=f.cp;sumQ+=f.gp;sumT+=f.ct;sumU+=f.gt;
    }
    void row(const char* reason,Mode mode,int pad,int base,int trim,const Filter& filter){
        if(!enabled)return;
        SYSTEMTIME t{};GetLocalTime(&t);
        char line[512];
        auto avg=[&](int sum){return samples?(sum+samples/2)/samples:-1;};
        int len=snprintf(line,sizeof line,
            "%04u-%02u-%02u %02u:%02u:%02u,%s,%s,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%lld,%d,%d,%d,%d,%d\r\n",
            unsigned(t.wYear),unsigned(t.wMonth),unsigned(t.wDay),unsigned(t.wHour),unsigned(t.wMinute),unsigned(t.wSecond),
            reason,mode==Auto?"auto":mode==Fixed?"fixed":"observe",n,samples,
            samples?percent(avg(sumP)):-1,samples?percent(avg(sumQ)):-1,avg(sumC),avg(sumG),avg(sumT),avg(sumU),
            pad,padMin,padMax,pads?padTotal/pads:0,base,trim,writes,filter.maxScore(),(long long)(filter.seconds/3600),
            missed,cmin,cmax,gmin,gmax);
        if(len>0&&len<int(sizeof line)&&pending.size()+len<=16384){pending.append(line,len);missed=0;}
        else missed=min(1000000,missed+1);
        clearWindow();
    }
    size_t buffered()const{return pending.size()+detail.buffered();}
    bool resize(int limit){
        if(!allowedCapacity(limit))return false;
        if(limit<capacity){
            if(!trimParts(dir,L"fan",header,limit/16))return false;
            for(auto file:{&detail.raw,&detail.actions,&detail.maintenance})
                if(!trimParts(dir,file->name,file->header,limit/16,file->legacy))return false;
        }
        capacity=limit;return true;
    }
    bool flush(unsigned cap=Limit){
        int parts=capacity/16;
        bool ok=appendCSV(dir,L"fan",header,pending,cap,parts);
        for(auto file:{&detail.raw,&detail.actions,&detail.maintenance})
            if(!file->flush(dir,parts))ok=false;
        failed=!ok;return ok;
    }
};
}
