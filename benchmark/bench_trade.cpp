#include <cstdio>
#include <cstdint>
#include <x86intrin.h>
#define NOW() ({ _mm_lfence(); __rdtsc(); })
#include "trade.h"
using namespace smdp;

struct MockSender : IOrderSender {
    int Send(const uint8_t*,int len) override { bytes_+=len; return 0; }
    uint64_t bytes_=0;
};

int main(int argc,char**argv){
    const int N = 5000000;
    RiskLimits L;
    const int k = argc + (argv[0][0]&1);          // 运行时值，防常量折叠
    L.max_orders_sec=1000000000-k; L.max_pos=1000000000-k;
    L.max_order_vol=100000-k; L.price_band_ticks=100000-k;
    RiskState S; Oms oms; MockSender tx; uint8_t buf[64];
    const uint32_t hz=3000000000u;
    OrderIntent o{}; o.ino=41; o.px_tick=119; o.vol=1; o.side=SIDE_BUY; o.type=ORD_LIMIT; o.tif=TIF_DAY;
    uint64_t acc=0;

    uint64_t c0=NOW();
    for(int i=0;i<N;i++){ o.px_tick=119+(i&1); acc += (uint64_t)RiskCheck(o,119,L,S,(uint32_t)i,hz); }
    uint64_t c1=NOW(); uint32_t cnt1=S.cnt;

    S.win=0; S.cnt=0;
    uint64_t d0=NOW();
    for(int i=0;i<N;i++){
        o.px_tick=119+(i&1);
        if(RiskCheck(o,119,L,S,(uint32_t)i,hz)==RISK_OK){ int len=EncodeOrder(o,buf); acc+=buf[4]+(uint64_t)len; }
    }
    uint64_t d1=NOW(); uint32_t cnt2=S.cnt;

    S.win=0; S.cnt=0; oms.Clear(); tx.bytes_=0;
    uint64_t e0=NOW();
    for(int i=0;i<N;i++){
        o.px_tick=119+(i&1);
        if(RiskCheck(o,119,L,S,(uint32_t)i,hz)!=RISK_OK) continue;
        int len=EncodeOrder(o,buf);
        int64_t ref=oms.New(o);
        if(ref==0){ oms.Clear(); }
        tx.Send(buf,len);
    }
    uint64_t e1=NOW();

    printf("acc=%llu cnt1=%u cnt2=%u cnt3=%u\n",(unsigned long long)acc,cnt1,cnt2,S.cnt);
    printf("risk:        %.1f cyc/order (%.2f ns)\n",(double)(c1-c0)/N,(double)(c1-c0)/N/3.0);
    printf("risk+encode: %.1f cyc/order (%.2f ns)\n",(double)(d1-d0)/N,(double)(d1-d0)/N/3.0);
    printf("full:        %.1f cyc/order (%.2f ns)  oms=%d tx_orders=%llu\n",
        (double)(e1-e0)/N,(double)(e1-e0)/N/3.0,(int)oms.Size(),(unsigned long long)(tx.bytes_/20));
    return 0;
}
