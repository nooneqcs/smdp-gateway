#pragma once
#include <cstdint>
#include <cstring>
#include <cmath>
#include <cstdlib>

namespace tc {

enum OrdStatus { ORD_INIT, ORD_SUBMITTED, ORD_ACCEPTED, ORD_PART, ORD_FILLED, ORD_CANCELED, ORD_REJECTED };
struct Order { uint64_t ref=0; char sysId[32]{}; OrdStatus st=ORD_INIT; int64_t volTotal=0, volTraded=0; double price=0; };

enum RiskResult { OK, REJ_LOTS, REJ_POS, REJ_CAGE, REJ_SELFTRADE, REJ_RATE };
struct RiskCfg   { int64_t maxLotsPerOrder=100, maxPosition=1000000; double cagePct=0.10; int maxPerSec=1000000; };
struct RiskState { int64_t pos=0; uint64_t winStart=0; int winCount=0; };

static inline RiskResult check(const RiskCfg& c, RiskState& s, bool buy, double price, int64_t vol,
                               double last, double myBid1, double myAsk1, uint64_t now){
    if(vol<=0 || vol>c.maxLotsPerOrder) return REJ_LOTS;
    if(std::llabs(s.pos + (buy?vol:-vol)) > c.maxPosition) return REJ_POS;
    if(last>0 && std::fabs(price-last)/last > c.cagePct) return REJ_CAGE;
    if(buy  && myAsk1>0 && price>=myAsk1) return REJ_SELFTRADE;
    if(!buy && myBid1>0 && price<=myBid1) return REJ_SELFTRADE;
    if(now - s.winStart >= 1000000000ULL){ s.winStart=now; s.winCount=0; }
    if(s.winCount >= c.maxPerSec) return REJ_RATE;
    return OK;
}
static inline void commit(RiskState& s, bool buy, int64_t vol, uint64_t now){
    s.pos += (buy? vol : -vol);
    if(now - s.winStart >= 1000000000ULL){ s.winStart=now; s.winCount=0; }
    ++s.winCount;
}

#pragma pack(push,1)
struct OrdWire { uint64_t ref; int64_t ino; char dir; int64_t priceTicks; int64_t vol; };
#pragma pack(pop)
static inline void encode(const Order& o, int64_t ino, char dir, int64_t priceTicks, uint8_t* out){
    OrdWire w; w.ref=o.ref; w.ino=ino; w.dir=dir; w.priceTicks=priceTicks; w.vol=o.volTotal;
    std::memcpy(out, &w, sizeof w);
}

} // namespace tc
