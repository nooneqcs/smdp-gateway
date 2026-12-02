#pragma once
#include "decode.h"
#include <cstdint>
namespace smdp {
struct OBLevel { double Price=0.0; int64_t Volume=0; };
struct QL { int64_t off; int64_t vol; };

class OrderBook {
public:
    static constexpr int kDepth = 5;
    static constexpr int kCap   = 16;      // 可临时超 N 档，超出容量丢最远档

    OBLevel Bid[kDepth];
    OBLevel Ask[kDepth];

    void SetCodec(double c,double t){ codec_=c; if(t>0) tick_=t; }
    void Clear();
    void LoadSnapshot(const OBLevel& lv, char direction);

    inline void ApplyDelta(const PriceLevelDelta& ev,double codec,double tick){
        codec_=codec; if(tick>0) tick_=tick;
        const bool isBid = (ev.MDEntryType=='0');
        QL* s = isBid?bid_:ask_;
        int& n = isBid?bn_:an_;
        const int64_t off = ev.PriceOffset;
        int i=0;
        if(isBid){ while(i<n && s[i].off>off) ++i; }
        else     { while(i<n && s[i].off<off) ++i; }
        if(i<n && s[i].off==off){                 // 命中该档
            if(ev.EventType=='3'){ for(int k=i;k<n-1;++k) s[k]=s[k+1]; --n; }
            else s[i].vol=ev.Volume;
            return;
        }
        if(ev.EventType=='3') return;             // 删不存在的档：忽略
        if(n>=kCap){                              // 满了：丢最远一档
            if(i>=kCap-1) return;
            --n;
        }
        for(int k=n;k>i;--k) s[k]=s[k-1];
        s[i]=QL{off,ev.Volume};
        ++n;
    }

    // 整数档位访问：消费方自行用 codec_ + off*tick_ 换算价格
    inline int DepthBid() const { return bn_; }
    inline int DepthAsk() const { return an_; }
    inline QL TopBid(int i) const { return bid_[i]; }
    inline QL TopAsk(int i) const { return ask_[i]; }

    // 整数事件接口（供定长事件消费方使用）
    inline void ApplyEvent(int8_t side,int8_t op,int64_t off,int64_t vol){
        const bool isBid=(side==0);
        QL* s=isBid?bid_:ask_; int& n=isBid?bn_:an_;
        int i=0;
        if(isBid){ while(i<n && s[i].off>off) ++i; }
        else     { while(i<n && s[i].off<off) ++i; }
        if(i<n && s[i].off==off){
            if(op==3){ for(int k=i;k<n-1;++k) s[k]=s[k+1]; --n; }
            else s[i].vol=vol;
            return;
        }
        if(op==3) return;
        if(n>=kCap){ if(i>=kCap-1) return; --n; }
        for(int k=n;k>i;--k) s[k]=s[k-1];
        s[i]=QL{off,vol}; ++n;
    }

    inline void Publish(){
        const double c=codec_, t=tick_;
        for(int i=0;i<kDepth;++i){
            Bid[i] = (i<bn_)? OBLevel{c+bid_[i].off*t, bid_[i].vol} : OBLevel{0,0};
            Ask[i] = (i<an_)? OBLevel{c+ask_[i].off*t, ask_[i].vol} : OBLevel{0,0};
        }
    }

private:
    QL bid_[kCap]{}; int bn_=0;
    QL ask_[kCap]{}; int an_=0;
    double codec_=0.0, tick_=0.01;
};
}
