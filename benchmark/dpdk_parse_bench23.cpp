#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include "mirp.h"
#include "decode.h"
#include "delta.h"
#include "feed_assembler.h"
#include "orderbook.h"
#include "derived.h"
#include "strategy.h"
#include "trade.h"
using namespace smdp;

static inline int64_t zz(uint64_t v){ return (int64_t)((v>>1) ^ (uint64_t)(-(int64_t)(v&1))); }
static inline int64_t rdv(const uint8_t*& q){
    uint8_t b=*q;
    if(b<0x80){ ++q; return zz(b); }
    uint8_t c=q[1];
    if(c<0x80){ q+=2; uint64_t v=(uint64_t)(b&0x7f)|((uint64_t)c<<7); return zz(v); }
    uint64_t v=b&0x7f; int sh=7; ++q;
    do{ b=*q++; v|=(uint64_t)(b&0x7f)<<sh; sh+=7; }while(b&0x80);
    return zz(v);
}
static uint32_t g_target=0;
struct BookEvent { int32_t off; int32_t vol; int8_t side; int8_t op; int16_t pad; }; // 12B
#define BURST 32

int main(int argc,char**argv){
    const char* te=getenv("TARGET"); if(te) g_target=(uint32_t)strtoul(te,0,10);
    int rc=rte_eal_init(argc,argv); if(rc<0) rte_exit(EXIT_FAILURE,"eal\n");
    if(rte_eth_dev_count_avail()==0) rte_exit(EXIT_FAILURE,"no ethdev port\n");
    struct rte_mempool* mp=rte_pktmbuf_pool_create("MB",8191,256,0,RTE_MBUF_DEFAULT_BUF_SIZE,rte_socket_id());
    if(!mp) rte_exit(EXIT_FAILURE,"mbuf pool\n");
    struct rte_eth_conf conf{}; conf.rxmode.mq_mode=RTE_ETH_MQ_RX_NONE;
    if(rte_eth_dev_configure(0,1,0,&conf)<0) rte_exit(EXIT_FAILURE,"configure\n");
    if(rte_eth_rx_queue_setup(0,0,1024,rte_eth_dev_socket_id(0),NULL,mp)<0) rte_exit(EXIT_FAILURE,"rxq\n");
    if(rte_eth_dev_start(0)<0) rte_exit(EXIT_FAILURE,"start\n");
    rte_delay_ms(2000);
    { struct rte_eth_link lk{}; int _lr=rte_eth_link_get_nowait(0,&lk); (void)_lr;
      printf("LX link=%u speed=%u target=%u\n",(unsigned)lk.link_status,(unsigned)lk.link_speed,g_target); fflush(stdout); }
    rte_eth_promiscuous_enable(0);
    const uint64_t hz=rte_get_tsc_hz();

    FeedAssembler fa; fa.set_topic(1000);
    StrategyCfg scfg; StrategyState sst; RiskLimits rlim; RiskState rstate;
    Oms oms; struct Tx : IOrderSender { uint64_t n=0,b=0; int Send(const uint8_t*,int l)override{++n;b+=l;return 0;} } tx;
    uint8_t obuf[64]; uint64_t orders=0, tail_cyc=0;
    OrderBook ob; ob.SetCodec(0.0,1.0);
    uint64_t cyc=0,bytes=0,npkt=0;
    uint64_t t_apply=0,t_pub=0,ev_n=0,tick_n=0,tick_ev=0,ticks_with=0,book_sink=0;
    double t0=(double)rte_rdtsc_precise()/hz,last=t0;
    while(1){
        double now=(double)rte_rdtsc_precise()/hz;
        if(npkt>2000&&now-last>1.0) break;
        if(now-t0>30.0) break;
        struct rte_mbuf* mb[BURST];
        uint16_t nb=rte_eth_rx_burst(0,0,mb,BURST);
        if(!nb) continue;
        last=now;
        uint64_t c0=rte_rdtsc_precise();
        for(uint16_t i=0;i<nb;i++){
            if(i+1<nb) rte_prefetch0(rte_pktmbuf_mtod(mb[i+1],void*));
            uint8_t* d=rte_pktmbuf_mtod(mb[i],uint8_t*); uint16_t len=mb[i]->data_len;
            if(len<42) continue;
            if(d[12]!=0x08||d[13]!=0x00) continue;
            int ihl=(d[14]&0x0f)*4; if(ihl<20) continue;
            int u=14+ihl; if((int)len<u+8) continue;
            if(d[14+9]!=17) continue;
            int ml=(int)len-u-8; if(ml<24) continue;
            MirpHeader mh; if(ParseMirpHeader(d+u+8,(uint32_t)ml,mh)!=0) continue;
            bool cur=false;
            fa.push_parsed(mh,d+u+8,(uint32_t)ml,[&](const uint8_t* pkt,uint32_t alen,bool end,int64_t){
                const uint8_t* p=pkt+sizeof(MirpHeader); const uint8_t* e=p+alen-sizeof(MirpHeader);
                BookEvent evs[24]; int ne=0;
                cur=false;
                while(p+4<=e){
                    uint16_t fid; int16_t fs; memcpy(&fid,p,2); memcpy(&fs,p+2,2);
                    if(fs<=0) break;
                    const uint8_t* b=p+4; p=b+fs; if(p>e) break;
                    if(fid==0x0003){ const uint8_t* q=b; int64_t ino=rdv(q); cur=(ino==(int64_t)g_target); }
                    else if(cur && fid==0x1001){
                        PriceLevelDelta ev; DomainRef dr{(int16_t)fid,fs,b};
                        if(DecodePriceLevelDelta(dr,ev)>=0 && ne<24){
                            BookEvent be{(int32_t)ev.PriceOffset,(int32_t)ev.Volume,
                                         (int8_t)(ev.MDEntryType=='0'?0:1),
                                         (int8_t)(ev.EventType=='1'?1:(ev.EventType=='2'?2:3)),0};
                            evs[ne++]=be;
                        }
                    }
                }
                if(ne){
                    uint64_t a=rte_rdtsc_precise();
                    for(int k=0;k<ne;++k) ob.ApplyEvent(evs[k].side,evs[k].op,evs[k].off,evs[k].vol);
                    t_apply+=rte_rdtsc_precise()-a;
                    ev_n+=ne; tick_ev+=ne; ne=0;
                }
                if(end){
                    uint64_t a=rte_rdtsc_precise();
                    Derived dv; ComputeDerived(ob,dv);
                    OrderIntent ints[2];
                    int nn=OnTick(dv,scfg,sst,ints);
                    for(int k=0;k<nn;++k){
                        ints[k].ino=(int32_t)g_target;
                        if(RiskCheck(ints[k],dv.mid2>>1,rlim,rstate,(uint32_t)rte_rdtsc(),3000000000u)==RISK_OK){
                            int len=EncodeOrder(ints[k],obuf);
                            oms.New(ints[k]);
                            tx.Send(obuf,len);
                            ++orders;
                        }
                    }
                    book_sink^=(uint64_t)dv.imb+(uint64_t)dv.spread;
                    tail_cyc+=rte_rdtsc_precise()-a;
                    ++tick_n; if(tick_ev){ ++ticks_with; tick_ev=0; }
                }
            });
            bytes+=ml; ++npkt;
        }
        uint64_t c1=rte_rdtsc_precise(); cyc+=c1-c0;
        for(uint16_t i=0;i<nb;i++) rte_pktmbuf_free(mb[i]);
    }
    if(!npkt){ printf("no packet parsed\n"); return 1; }
    printf("target=%u pkts=%llu bytes=%llu cyc/B=%.4f ticks=%llu ticks_with_ev=%llu events=%llu\n",
        g_target,(unsigned long long)npkt,(unsigned long long)bytes,
        (double)cyc/(double)bytes,(unsigned long long)tick_n,
        (unsigned long long)ticks_with,(unsigned long long)ev_n);
    printf("cyc/event=%.1f cyc/tick_apply=%.1f cyc/tick_pub=%.1f ns/tick_apply=%.1f\n",
        ev_n?(double)t_apply/ev_n:0.0,
        tick_n?(double)t_apply/tick_n:0.0,
        tick_n?(double)t_pub/tick_n:0.0,
        tick_n?(double)t_apply/tick_n/hz*1e9:0.0);
    ob.Publish();                 // 仅用于最终可读输出
    int bad=0;
    for(int i=1;i<OrderBook::kDepth;i++){
        if(ob.Bid[i].Volume && ob.Bid[i-1].Volume && ob.Bid[i].Price>=ob.Bid[i-1].Price) bad++;
        if(ob.Ask[i].Volume && ob.Ask[i-1].Volume && ob.Ask[i].Price<=ob.Ask[i-1].Price) bad++;
    }
    printf("book_sink=%llu ticks=%llu orders=%llu tx=%llu cyc/tick_tail=%.1f ns/tick_tail=%.1f\n",
        (unsigned long long)book_sink,(unsigned long long)tick_n,(unsigned long long)orders,
        (unsigned long long)tx.n,(double)tail_cyc/(double)tick_n,(double)tail_cyc/(double)tick_n/3.0);
    printf("top5 bid:"); for(int i=0;i<OrderBook::kDepth;i++) printf(" %.0f/%lld",ob.Bid[i].Price,(long long)ob.Bid[i].Volume);
    printf("\ntop5 ask:"); for(int i=0;i<OrderBook::kDepth;i++) printf(" %.0f/%lld",ob.Ask[i].Price,(long long)ob.Ask[i].Volume);
    printf("\norder_check=%s\n", bad?"BAD":"OK");
    return 0;
}
