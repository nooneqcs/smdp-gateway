#pragma once
#include "orderbook.h"
namespace smdp {

struct Derived {
    int32_t b1=0, a1=0;      // 买一/卖一（tick 单位）
    int32_t bv1=0, av1=0;
    int32_t spread=0;        // a1-b1
    int32_t mid2=0;          // b1+a1（2 倍中间价，整数）
    int32_t micro=0;         // 微价（tick）
    int32_t imb=0;           // 盘口不平衡，(bv-av)/(bv+av)*1000
};

inline void ComputeDerived(const OrderBook& ob,Derived& d){
    int bd=ob.DepthBid(), ad=ob.DepthAsk();
    if(bd<=0 || ad<=0){ d.spread=0; d.mid2=0; d.micro=0; d.imb=0; return; }
    QL b=ob.TopBid(0), a=ob.TopAsk(0);
    d.b1=b.off; d.a1=a.off; d.bv1=(int32_t)b.vol; d.av1=(int32_t)a.vol;
    d.spread=a.off-b.off;
    d.mid2=b.off+a.off;
    int64_t tot=b.vol+a.vol;
    if(tot>0){
        d.imb=(int32_t)((b.vol-a.vol)*1000/tot);
        d.micro=(int32_t)((b.off*a.vol + a.off*b.vol)/tot);
    }
}
}
