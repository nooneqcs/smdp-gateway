#include "orderbook.h"
#include <cstdio>
using namespace smdp;
static int g_fail=0;
#define CK(c) do{ if(!(c)){ std::printf("FAIL %s\n",#c); ++g_fail; } }while(0)
static PriceLevelDelta mk(char et,char mde,long lvl,long off,long vol){
    PriceLevelDelta d{}; d.EventType=et; d.MDEntryType=mde;
    d.PriceLevel=lvl; d.PriceOffset=off; d.Volume=vol; return d;
}
int main(){
    OrderBook b; b.SetCodec(0.0,1.0);
    b.LoadSnapshot({100,1},'0'); b.LoadSnapshot({99,2},'0'); b.LoadSnapshot({98,3},'0');
    b.LoadSnapshot({97,4},'0');  b.LoadSnapshot({96,5},'0'); b.Publish();
    CK(b.Bid[0].Price==100 && b.Bid[1].Price==99 && b.Bid[4].Price==96);

    b.ApplyDelta(mk('3','0',2,99,0),0.0,1.0); b.Publish();      // 删中间档 99
    CK(b.Bid[0].Price==100 && b.Bid[0].Volume==1);
    CK(b.Bid[1].Price==98 && b.Bid[1].Volume==3);
    CK(b.Bid[2].Price==97 && b.Bid[3].Price==96 && b.Bid[4].Volume==0);

    b.ApplyDelta(mk('1','0',1,101,4),0.0,1.0); b.Publish();     // 新增买一 101
    CK(b.Bid[0].Price==101 && b.Bid[0].Volume==4);
    CK(b.Bid[1].Price==100 && b.Bid[2].Price==98);

    b.ApplyDelta(mk('2','0',1,101,7),0.0,1.0); b.Publish();     // 改买一量
    CK(b.Bid[0].Price==101 && b.Bid[0].Volume==7);

    b.LoadSnapshot({101,1},'1'); b.LoadSnapshot({102,2},'1'); b.LoadSnapshot({103,3},'1'); b.Publish();
    CK(b.Ask[0].Price==101 && b.Ask[2].Price==103);
    b.ApplyDelta(mk('1','1',1,100,9),0.0,1.0); b.Publish();
    CK(b.Ask[0].Price==100 && b.Ask[0].Volume==9 && b.Ask[1].Price==101);
    b.ApplyDelta(mk('3','1',1,100,0),0.0,1.0); b.Publish();
    CK(b.Ask[0].Price==101 && b.Ask[1].Price==102);

    OrderBook c; c.SetCodec(0.0,1.0);
    for(int i=0;i<6;++i) c.LoadSnapshot({200.0-i,(int64_t)(i+1)},'0');
    c.Publish();
    CK(c.Bid[0].Price==200 && c.Bid[4].Price==196);              // 前5档
    c.ApplyDelta(mk('3','0',1,200,0),0.0,1.0); c.Publish();
    CK(c.Bid[4].Price==195);                                     // 第6档补进

    std::printf(g_fail?"FAILED: %d\n":"ALL PASS\n", g_fail);
    return g_fail?1:0;
}
