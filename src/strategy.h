#pragma once
#include "derived.h"
#include "trade.h"
namespace smdp {

struct StrategyCfg { int32_t edge_ticks=1; int32_t max_pos=5; int32_t imb_th=300; };
struct StrategyState { int32_t pos=0; int64_t last_tick=0; };

// 占位做市规则：盘口不平衡偏一侧时，在更优价挂 1 手；接近持仓上限只减仓
inline int OnTick(const Derived& d,const StrategyCfg& c,StrategyState& s,OrderIntent out[2]){
    if(d.spread<=0) return 0;
    int n=0;
    if(d.imb>c.imb_th && s.pos<c.max_pos){
        out[n].px_tick=d.b1; out[n].vol=1; out[n].side=SIDE_BUY;
        out[n].type=ORD_LIMIT; out[n].tif=TIF_DAY; ++n;
    } else if(d.imb<-c.imb_th && s.pos>-c.max_pos){
        out[n].px_tick=d.a1; out[n].vol=1; out[n].side=SIDE_SELL;
        out[n].type=ORD_LIMIT; out[n].tif=TIF_DAY; ++n;
    }
    s.last_tick=d.mid2;
    return n;
}
}
