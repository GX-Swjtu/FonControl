#pragma once
#include <windows.h>
#include <string>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <algorithm>
namespace fc {
using namespace std;
constexpr int Capacities[]={32,64,128,256,512};
inline bool allowedCapacity(int mib){
    for(int cap:Capacities)if(cap==mib)return true;
    return false;
}
constexpr unsigned MiB=1024u*1024u;
inline wstring partName(const wstring& dir,const wchar_t* family,int idx){
    return dir+L"\\"+family+(idx==0?wstring():idx==1?L".previous":L"."+to_wstring(idx))+L".csv";
}
inline string timestamp(){
    SYSTEMTIME t{};GetLocalTime(&t);
    char buf[40];
    snprintf(buf,sizeof(buf),"%04u-%02u-%02u %02u:%02u:%02u.%03u",
        unsigned(t.wYear),unsigned(t.wMonth),unsigned(t.wDay),unsigned(t.wHour),
        unsigned(t.wMinute),unsigned(t.wSecond),unsigned(t.wMilliseconds));
    return buf;
}
inline uint64_t sessionId(){
    FILETIME ft{};GetSystemTimeAsFileTime(&ft);
    return (((uint64_t)ft.dwHighDateTime<<32)+ft.dwLowDateTime)/10000-11644473600000ULL;
}
// File sizes are fixed. Capacity changes only change the number of retained volumes.
// Name .previous is also the original summary's archive in v1.0.
inline bool knownLog(const wstring& path,const char* header){
    FILE* f=_wfopen(path.c_str(),L"rb");
    if(!f)return false;
    char buf[1024]{};
    const bool ok=fgets(buf,sizeof(buf),f)&&!strcmp(buf,header);
    fclose(f);return ok;
}
inline bool trimParts(const wstring& dir,const wchar_t* family,const char* header,int keep){
    if(dir.empty())return false;
    for(int i=31;i>=keep;i--){
        wstring path=partName(dir,family,i);
        auto attr=GetFileAttributesW(path.c_str());
        if(attr==INVALID_FILE_ATTRIBUTES){
            if(GetLastError()!=ERROR_FILE_NOT_FOUND)return false;
            continue;
        }
        if((attr&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||
            !knownLog(path,header)||!DeleteFileW(path.c_str()))return false;
    }
    return true;
}
inline bool appendCSV(const wstring& dir,const wchar_t* family,const char* header,
                     string& pending,unsigned segment,int parts){
    if(pending.empty())return true;
    if(dir.empty()||pending.size()+strlen(header)>segment||parts<2||parts>32)return false;
    auto file=partName(dir,family,0);
    WIN32_FILE_ATTRIBUTE_DATA a{};
    bool exists=GetFileAttributesExW(file.c_str(),GetFileExInfoStandard,&a);
    if(!exists&&GetLastError()!=ERROR_FILE_NOT_FOUND)return false;
    if(exists&&(a.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)))return false;
    bool head=!exists || a.nFileSizeLow==0;
    if(exists&&(a.nFileSizeHigh||uint64_t(a.nFileSizeLow)+pending.size()+(head?strlen(header):2)>segment)){
        // Check headers before replacing any archive, including the oldest one.
        for(int i=0;i<parts;i++){
            auto path=partName(dir,family,i);
            auto attr=GetFileAttributesW(path.c_str());
            if(attr==INVALID_FILE_ATTRIBUTES){
                if(GetLastError()!=ERROR_FILE_NOT_FOUND)return false;
                continue;
            }
            if((attr&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))||!knownLog(path,header))return false;
        }
        for(int i=parts-1;i>0;i--){
            auto src=partName(dir,family,i-1),dst=partName(dir,family,i);
            if(!MoveFileExW(src.c_str(),dst.c_str(),MOVEFILE_REPLACE_EXISTING)
                &&GetLastError()!=ERROR_FILE_NOT_FOUND)return false;
        }
        head=true;
    }
    HANDLE out=CreateFileW(file.c_str(),FILE_APPEND_DATA|FILE_READ_ATTRIBUTES|GENERIC_READ,
            FILE_SHARE_READ,nullptr,OPEN_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(out==INVALID_HANDLE_VALUE)return false;
    // Append once per batch. A truncated last line is separated from the next
    // valid record so the offline reader can flag it and keep going.
    string tmp;
    bool ok=true;
    if(head)tmp=header;
    else{
        char hdr[1024]{};DWORD n=0;
        ok=strlen(header)<sizeof(hdr)&&ReadFile(out,hdr,DWORD(strlen(header)),&n,nullptr)&&!strcmp(hdr,header);
        LARGE_INTEGER offset{};offset.QuadPart=-1;
        char last=0;
        ok=ok&&SetFilePointerEx(out,offset,nullptr,FILE_END)&&ReadFile(out,&last,1,&n,nullptr)&&n==1;
        if(ok&&last!='\n')tmp="\r\n";
    }
    tmp+=pending;
    DWORD count=0;
    if(ok)ok=WriteFile(out,tmp.data(),DWORD(tmp.size()),&count,nullptr)&&count==tmp.size();
    CloseHandle(out);
    if(ok)pending.clear();
    return ok;
}
struct Stream {
    const wchar_t* name;
    const char* header;
    unsigned segment;
    string buffer;
    unsigned lost=0;
    Stream(const wchar_t* f,const char* h,unsigned n):name(f),header(h),segment(n){}
    void add(const string& line){
        if(buffer.size()+line.size()+20>64*1024){
            lost=min(lost+1,10000000u);return;
        }
        buffer+=line;buffer+=",";buffer+=to_string(lost);buffer+="\r\n";lost=0;
    }
    bool flush(const wstring& dir,int parts){return appendCSV(dir,name,header,buffer,segment,parts);}
};
} // namespace fc
