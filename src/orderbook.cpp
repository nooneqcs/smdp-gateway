#include "orderbook.h"
#include <cmath>
namespace smdp {

void OrderBook::Clear(){
    bn_=0; an_=0;
    for(int i=0;i<kDepth;++i){ Bid[i]=OBLevel{0,0}; Ask[i]=OBLevel{0,0}; }
}

void OrderBook::LoadSnapshot(const OBLevel& lv,char dir){
    const bool isBid=(dir=='0');
    QL* s=isBid?bid_:ask_; int& n=isBid?bn_:an_;
    const int64_t off=llround((lv.Price-codec_)/tick_);
    int i=0;
    if(isBid){ while(i<n && s[i].off>off) ++i; }
    else     { while(i<n && s[i].off<off) ++i; }
    if(i<n && s[i].off==off){ s[i].vol=lv.Volume; return; }
    if(n>=kCap) return;
    for(int k=n;k>i;--k) s[k]=s[k-1];
    s[i]=QL{off,lv.Volume}; ++n;
}
}
