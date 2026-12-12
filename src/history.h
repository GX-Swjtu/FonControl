#pragma once
#include "controller.h"
#include <cstdint>
namespace fc {
// In-memory overview only. No driver polling, per-sample allocation or file I/O.
struct Reading {
    uint64_t at=0;
    int pad=-1,cpu=-1,gpu=-1;
    int value(int i)const{return i==0?pad:i==1?cpu:gpu;}
};
struct History {
    static constexpr int MaxAge=120000,Count=MaxAge/(Interval*1000)+1;
    Reading points[Count]{};
    int next=0,size=0;
    void add(uint64_t time,int pad,const Fans& fan){
        if(size&&time<=latest().at){size=next=0;}
        points[next]={time,pad>0?pad:-1,fan.cpu,fan.gpu};
        next=(next+1)%Count;
        if(size<Count)++size;
    }
    const Reading& ago(int i)const{return points[(next+Count-i-1)%Count];}
    const Reading& latest()const{return ago(0);}
    bool current(int i)const{return i>=0&&i<size&&latest().at-ago(i).at<=MaxAge;}
    static bool continuous(const Reading& first,const Reading& second){
        return second.at>=first.at&&second.at-first.at<=3500;
    }
    int nearest(int ageMs)const{
        int found=-1,delta=1501;
        for(int i=0;current(i);++i){
            int d=abs(int(latest().at-ago(i).at)-ageMs);
            if(d<delta){found=i;delta=d;}
        }
        return found;
    }
    int ceiling()const{
        int high=0;
        for(int i=0;current(i);++i)for(int j=0;j<3;j++)high=max(high,ago(i).value(j));
        return max(4000,((high+1999)/2000)*2000);
    }
};
} // namespace fc
