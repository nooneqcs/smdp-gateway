#pragma once
#include <cstdint>
#include <cstring>

namespace smdp {

// ---------- 定长订单结构（16B） ----------
enum Side : int8_t { SIDE_BUY=0, SIDE_SELL=1 };
enum OrdType : int8_t { ORD_LIMIT=0 };
enum TIF : int8_t { TIF_DAY=0, TIF_IOC=1, TIF_FOK=2 };
enum OrdStatus : int8_t { OS_NEW=0, OS_PENDING, OS_WORKING, OS_FILLED, OS_CANCELED, OS_REJECTED };

#pragma pack(push,1)
struct OrderIntent {            // 16B：合约/价格(tick)/数量/方向/类型/有效期
    int32_t ino;
    int32_t px_tick;
    int32_t vol;
    int8_t  side;
    int8_t  type;
    int8_t  tif;
    int8_t  pad;
};
struct OrderReport {            // 回报
    int64_t ref;
    int32_t px_tick;
    int32_t vol;
    int32_t filled;
    int8_t  status;
    int8_t  pad[3];
};
#pragma pack(pop)
static_assert(sizeof(OrderIntent)==16, "OrderIntent must be 16B");

// ---------- 预风控 ----------
struct RiskLimits {
    int32_t max_order_vol   = 100;
    int32_t max_pos         = 1000;
    int32_t price_band_ticks= 1000;
    int32_t max_orders_sec  = 2000;
};
struct RiskState { int32_t pos=0; uint32_t win=0; uint32_t cnt=0; };
enum RiskRc { RISK_OK=0, RISK_VOL, RISK_BAND, RISK_POS, RISK_RATE };

inline int RiskCheck(const OrderIntent& o,int32_t ref_px,const RiskLimits& L,
                     RiskState& S,uint32_t now,uint32_t hz){
    if(o.vol<=0 || o.vol>L.max_order_vol) return RISK_VOL;
    if(ref_px>0){ int32_t d=o.px_tick-ref_px; if(d<0) d=-d; if(d>L.price_band_ticks) return RISK_BAND; }
    int32_t np = S.pos + (o.side==SIDE_BUY ? o.vol : -o.vol);
    if(np>L.max_pos || np<-L.max_pos) return RISK_POS;
    if(now - S.win >= hz){ S.win=now; S.cnt=0; }
    if(++S.cnt > (uint32_t)L.max_orders_sec) return RISK_RATE;
    return RISK_OK;
}

// ---------- 本地订单簿（OMS） ----------
struct OmsEntry { int64_t ref=0; OrderIntent o{}; int32_t filled=0; int8_t status=OS_NEW; };

class Oms {
public:
    static constexpr int CAP = 1024;
    // 分配单号并登记，返回 ref；表满返回 0
    int64_t New(const OrderIntent& o){
        if(n_>=CAP) return 0;
        OmsEntry& e=e_[n_];
        e.ref=next_ref_++; e.o=o; e.filled=0; e.status=OS_PENDING;
        ++n_; return e.ref;
    }
    OmsEntry* Find(int64_t ref){
        for(int i=0;i<n_;++i) if(e_[i].ref==ref) return &e_[i];
        return nullptr;
    }
    void OnReport(const OrderReport& r){
        OmsEntry* e=Find(r.ref);
        if(!e) return;
        e->filled=r.filled; e->status=r.status;
    }
    int Size() const { return n_; }
    void Clear(){ n_=0; next_ref_=1; }
private:
    OmsEntry e_[CAP]; int n_=0; int64_t next_ref_=1;
};

// ---------- 订单编码（此处为示意：柜台 API 由具体实现替换） ----------
// 真实落地：CTP 走 ThostTraderApi::ReqOrderInsert，NGES 走自研编码。
inline int EncodeOrder(const OrderIntent& o,uint8_t* out){
    // 示意编码：4B 魔数 + 16B 结构
    out[0]='O'; out[1]='R'; out[2]='D'; out[3]=0x01;
    std::memcpy(out+4,&o,sizeof(o));
    return 4+(int)sizeof(o);
}

// ---------- 发送抽象 ----------
class IOrderSender {
public:
    virtual ~IOrderSender()=default;
    virtual int Send(const uint8_t* buf,int len)=0;   // 返回 0 成功
};

} // namespace smdp
