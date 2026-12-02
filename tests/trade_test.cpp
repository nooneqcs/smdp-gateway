#include <cstdio>
#include "trade.h"
using namespace smdp;
static int fails=0;
#define CK(c) do{ if(!(c)){ std::printf("FAIL %s\n",#c); ++fails; } }while(0)
int main(){
    RiskLimits L; RiskState S;
    OrderIntent o{}; o.ino=41; o.px_tick=100; o.vol=1; o.side=SIDE_BUY;
    CK(RiskCheck(o,100,L,S,0,1000)==RISK_OK);
    o.vol=999;  CK(RiskCheck(o,100,L,S,1,1000)==RISK_VOL);  o.vol=1;
    o.px_tick=100+L.price_band_ticks+1; CK(RiskCheck(o,100,L,S,2,1000)==RISK_BAND); o.px_tick=100;
    { RiskLimits L2; L2.max_pos=1; RiskState S2; OrderIntent b{}; b.vol=2; b.px_tick=100;
      CK(RiskCheck(b,100,L2,S2,0,1000)==RISK_POS); }
    { RiskLimits L3; L3.max_orders_sec=2; RiskState S3;
      CK(RiskCheck(o,100,L3,S3,0,1000)==RISK_OK);
      CK(RiskCheck(o,100,L3,S3,1,1000)==RISK_OK);
      CK(RiskCheck(o,100,L3,S3,2,1000)==RISK_RATE);
      CK(RiskCheck(o,100,L3,S3,2000,1000)==RISK_OK); }
    { Oms m; OrderIntent a{}; a.ino=41; a.px_tick=100; a.vol=1;
      int64_t r1=m.New(a), r2=m.New(a);
      CK(r1==1 && r2==2 && m.Size()==2);
      OrderReport rp{}; rp.ref=r1; rp.filled=1; rp.status=OS_FILLED;
      m.OnReport(rp);
      CK(m.Find(r1) && m.Find(r1)->status==OS_FILLED && m.Find(r1)->filled==1);
      CK(m.Find(999)==nullptr); }
    { uint8_t buf[32]; CK(EncodeOrder(o,buf)==20 && buf[0]=='O'); }
    std::printf(fails?"FAILED %d\n":"ALL PASS\n",fails);
    return fails?1:0;
}
