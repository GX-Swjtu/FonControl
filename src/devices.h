#pragma once
#include "control.h"
#include <windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <string>
#include <vector>
namespace fc {
inline int fanRpm(int period,int duty){
    // On this EC, both sleep and dGPU-off report a zero drive AND zero period.
    if(!period && !duty)return 0;
    if(!duty || period<200 || period>6000)return -1;
    return (2156250+period/2)/period;
}
inline Fans decodeFans(int status,const unsigned char* data){
    if(status!=12 || !data)return {};
    int cp=data[16],gp=data[19];
    int cpuPeriod=(data[2]<<8)+data[3],gpuPeriod=(data[4]<<8)+data[5];
    int cpu=fanRpm(cpuPeriod,cp);
    int gpu=fanRpm(gpuPeriod,gp);
    // Avoid interpreting an empty response as two stopped fans. With both
    // channels at zero we also require a plausible CPU sensor in this report.
    if(!cpu && !gpu && (!data[18] || data[18]>125))return {};
    return {cpu,gpu,cp,gp,data[18],data[21],cpu>=0 && gpu>=0,cpuPeriod,gpuPeriod};
}
struct Sensors {
    HMODULE dll=nullptr;
    using ReadFn=int (WINAPI *)(int, unsigned char*);
    ReadFn readBuffer=nullptr;
    bool open(){
        if(readBuffer)return true;
        wchar_t model[96]{}, sys[MAX_PATH]{};
        DWORD n=sizeof(model);
        if(RegGetValueW(HKEY_LOCAL_MACHINE,L"HARDWARE\\DESCRIPTION\\System\\BIOS",
            L"SystemProductName",RRF_RT_REG_SZ,nullptr,model,&n)!=ERROR_SUCCESS||
            _wcsicmp(model,L"CNP6S")||!GetSystemDirectoryW(sys,MAX_PATH))return false;
        // Limit the ABI to the package tested on this machine. A driver update needs verification.
        wstring path=wstring(sys)+L"\\DriverStore\\FileRepository\\acpibridge1.inf_amd64_cedafa39846f03cf\\InsydeDCHU.dll";
        if(!dll)dll=LoadLibraryExW(path.c_str(),nullptr,LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR|LOAD_LIBRARY_SEARCH_SYSTEM32);
        if(!dll)return false;
        readBuffer=reinterpret_cast<ReadFn>(GetProcAddress(dll,"GetDCHU_Data_Buffer"));
        return readBuffer!=nullptr;
    }
    Fans sample(){
        // The driver writes through byte 256 inclusive.
        alignas(16) unsigned char data[4096]{};
        if(!open())return {};
        // A field left untouched by a short response must not look like zero RPM.
        data[2]=data[3]=data[4]=data[5]=data[18]=0xff;
        const int status=readBuffer(12,data);
        return decodeFans(status,data);
    }
    ~Sensors(){if(dll)FreeLibrary(dll);}
};
struct Pad {
    HANDLE h=INVALID_HANDLE_VALUE;
    bool canWrite=false,missing=false;
    wstring devicePath;
    void close(){
        if(h!=INVALID_HANDLE_VALUE)CloseHandle(h);
        h=INVALID_HANDLE_VALUE;canWrite=false;devicePath.clear();
    }
    ~Pad(){close();}
    bool findDevice(vector<wchar_t>& paths,const wchar_t*& path){
        missing=false;path=nullptr;
        GUID guid{};HidD_GetHidGuid(&guid);
        ULONG count=0;
        if(CM_Get_Device_Interface_List_SizeW(&count,&guid,nullptr,CM_GET_DEVICE_INTERFACE_LIST_PRESENT)
            ||count<2||count>1024*1024)return false;
        paths.assign(count+2,0);
        if(CM_Get_Device_Interface_ListW(&guid,nullptr,paths.data(),count,CM_GET_DEVICE_INTERFACE_LIST_PRESENT))return false;
        constexpr wchar_t id[]=L"vid_374a&pid_b101";
        for(auto p=paths.data();*p;p+=wcslen(p)+1){
            auto q=p;
            while(*q&&!((*q==L'v'||*q==L'V')&&!_wcsnicmp(q,id,ARRAYSIZE(id)-1)))++q;
            if(!*q)continue;
            if(path)return false;
            path=p;
        }
        if(!path){missing=true;return false;}
        return true;
    }
    bool open(){
        if(h!=INVALID_HANDLE_VALUE)return true;
        vector<wchar_t> paths;
        const wchar_t* path=nullptr;
        if(!findDevice(paths,path))return false;
        auto connect=[&](DWORD access){
            return CreateFileW(path,access,FILE_SHARE_READ|FILE_SHARE_WRITE,nullptr,OPEN_EXISTING,0,nullptr);};
        h=connect(GENERIC_READ|GENERIC_WRITE);
        canWrite=h!=INVALID_HANDLE_VALUE;
        if(!canWrite)h=connect(0);
        HIDD_ATTRIBUTES a{};a.Size=sizeof(a);
        if(h==INVALID_HANDLE_VALUE||!HidD_GetAttributes(h,&a)||a.VendorID!=0x374a||
            a.ProductID!=0xb101||a.VersionNumber!=0x1601){
            close();return false;
        }
        PHIDP_PREPARSED_DATA data=nullptr;HIDP_CAPS caps{};
        if(!HidD_GetPreparsedData(h,&data)){close();return false;}
        auto status=HidP_GetCaps(data,&caps);HidD_FreePreparsedData(data);
        if(status!=HIDP_STATUS_SUCCESS||caps.UsagePage!=0xff00||caps.Usage!=1||
           caps.InputReportByteLength!=65||caps.OutputReportByteLength!=65||
           caps.FeatureReportByteLength!=9){close();return false;}
        devicePath=path;
        return true;
    }
    bool checkRemoval(){
        // Only a successful enumeration without a matching device sets missing.
        close();
        vector<wchar_t> paths;
        const wchar_t* path=nullptr;
        findDevice(paths,path);return false;
    }
    bool readStatus(Packet& p){
        p={};
        if(!open())return false;
        if(!HidD_GetFeature(h,p.data(),DWORD(p.size())))return checkRemoval();
        if(validStatus(p))return true;
        close();return false;
    }
    bool read(Packet& p){return readStatus(p)&&valid(p);}
    bool sendChecked(const Packet& previous,Packet& expected,Packet cmd){
        Packet check{};
        if(!canWrite||!readStatus(check)||check!=previous)return false;
        if(!HidD_SetFeature(h,cmd.data(),DWORD(cmd.size())))return false;
        // One command. Retry only the read while the original packet remains.
        for(int i=0;i<8;++i){
            Sleep(75);
            if(!readStatus(check))return false;
            if(accessoryAck(previous,expected,check)){expected=check;return true;}
            if(check!=previous)return false;
        }
        return false;
    }
    bool accessory(const Packet& current,Packet& desired){
        Packet cmd{};
        return accessoryCommand(current,desired,cmd)&&sendChecked(current,desired,cmd);
    }
    bool wake(Packet& before,const Packet& off){
        Packet cmd{};
        if(!canWrite||!wakeCommand(before,off,cmd))return false;
        Sleep(150);
        return sendChecked(off,before,cmd);
    }
    bool change(const Packet& previous,int rpm,Packet& out){
        Packet p{},cmd{};
        if(!canWrite||!read(p)||!sameControl(p,previous)||!encode(p,rpm,cmd))return false;
        if(!HidD_SetFeature(h,cmd.data(),DWORD(cmd.size())))return checkRemoval();
        // No blind retries. A dial turn or another controller must win.
        for(int i=0;i<4;++i){
            Sleep(60);
            if(!read(out))return false;
            if(confirmed(p,out,rpm))return true;
            if(!sameControl(p,out))return false;
        }
        return false;
    }
};
}
