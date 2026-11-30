#include "orderbook.h"
#include <cstdio>

using namespace smdp;

static int g_fail = 0;
#define CK(c) do{ if(!(c)){ std::printf("FAIL %s\n", #c); ++g_fail; } }while(0)

static PriceLevelDelta mk(char et, char mde, long lvl, long off, long vol){
    PriceLevelDelta d{}; d.EventType=et; d.MDEntryType=mde;
    d.PriceLevel=lvl; d.PriceOffset=off; d.Volume=vol; return d;
}

int main(){
    OrderBook b;
    // codec=0, tick=1 → price = off
    // 初始 bid: 100/1 99/2 98/3 97/4 96/5
    b.LoadSnapshot({100,1},'0'); b.LoadSnapshot({99,2},'0'); b.LoadSnapshot({98,3},'0');
    b.LoadSnapshot({97,4},'0');  b.LoadSnapshot({96,5},'0');
    CK(b.Bid[0].Price==100 && b.Bid[1].Price==99 && b.Bid[4].Price==96);

    // 1) 删除中间档 99 → 后面整体前移: 100 98 97 96
    b.ApplyDelta(mk('3','0',2,99,0), 0.0, 1.0);
    CK(b.Bid[0].Price==100 && b.Bid[0].Volume==1);
    CK(b.Bid[1].Price==98 && b.Bid[1].Volume==3);
    CK(b.Bid[2].Price==97 && b.Bid[3].Price==96 && b.Bid[4].Volume==0);

    // 2) 增加新最优档 101/4 → 成为买一, 原买一下移
    b.ApplyDelta(mk('1','0',1,101,4), 0.0, 1.0);
    CK(b.Bid[0].Price==101 && b.Bid[0].Volume==4);
    CK(b.Bid[1].Price==100 && b.Bid[2].Price==98);

    // 3) 修改买一(101)量→7
    b.ApplyDelta(mk('2','0',1,101,7), 0.0, 1.0);
    CK(b.Bid[0].Price==101 && b.Bid[0].Volume==7);

    // 4) ask 升序 + 增/删
    b.LoadSnapshot({101,1},'1'); b.LoadSnapshot({102,2},'1'); b.LoadSnapshot({103,3},'1');
    CK(b.Ask[0].Price==101 && b.Ask[2].Price==103);
    b.ApplyDelta(mk('1','1',1,100,9), 0.0, 1.0);
    CK(b.Ask[0].Price==100 && b.Ask[0].Volume==9 && b.Ask[1].Price==101);
    b.ApplyDelta(mk('3','1',1,100,0), 0.0, 1.0);
    CK(b.Ask[0].Price==101 && b.Ask[1].Price==102);

    // 5) 超深度保留: 6 档, 删第一档后第6档(195)补进前5
    OrderBook c;
    for(int i=0;i<6;++i) c.LoadSnapshot({200.0-i,(int64_t)(i+1)},'0');
    CK(c.Bid[0].Price==200 && c.Bid[4].Price==196);
    c.ApplyDelta(mk('3','0',1,200,0), 0.0, 1.0);
    CK(c.Bid[4].Price==195);

    if(g_fail){ std::printf("FAILED: %d\n", g_fail); return 1; }
    std::printf("ALL PASS\n");
    return 0;
}
