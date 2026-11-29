#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <vector>
#include <algorithm>
#include <sys/mman.h>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_mbuf.h>
#include <rte_mempool.h>
#include <rte_cycles.h>
#include <rte_prefetch.h>
#include "mirp.h"
#include "market2.h"
#include "wire_frame.h"
#define POOL_N 16384
#define RING   1024
#define BURST  32
#define TXBUF  512
#define OTABN  (1<<16)
using namespace smdp;
static unsigned long long g_calls=0,g_c1001=0,g_c1002=0,g_c0003=0,g_c0101=0;
struct MyVis : smdp::DomainVisitor {
    smdp::MarketStore& store_; int64_t cur_ino_=-1; smdp::ContractState* cur_=nullptr; std::vector<int64_t> touched_;
    explicit MyVis(smdp::MarketStore& s):store_(s){}
    const std::vector<int64_t>& Touched() const { return touched_; }
    void ClearTouched(){ touched_.clear(); }
    void OnDomain(const smdp::DomainRef& d) override {
        ++g_calls; const int16_t fid=d.FieldID;
        if(fid==0x1001){ ++g_c1001; smdp::PriceLevelDelta ev;
            if(cur_&&smdp::DecodePriceLevelDelta(d,ev)>=0) cur_->book.ApplyDelta(ev,cur_->info.CodecPrice,cur_->info.PriceTick); return; }
        if(fid==0x1002){ ++g_c1002; smdp::TradeSummary ts;
            if(cur_&&smdp::DecodeTradeSummary(d,ts)>=0){ cur_->trade.LastPrice=cur_->info.CodecPrice+(double)ts.LastPriceOffset*cur_->info.PriceTick;
                cur_->trade.Volume+=(int32_t)ts.VolumeChange; cur_->trade.OpenInterest+=(double)ts.OpenInterestChange; } return; }
        if(fid==0x0003){ ++g_c0003; smdp::ContractDeltaHead h;
            if(smdp::DecodeContractHead(d,h)>=0){ cur_ino_=h.InstrumentNo; cur_=&store_.Get(cur_ino_); touched_.push_back(cur_ino_);
                if(cur_->last_change_no!=0&&h.ChangeNo!=cur_->last_change_no+1)++cur_->gaps; cur_->last_change_no=h.ChangeNo; } return; }
        if(fid>=0x1011&&fid<=0x1018){ if(fid==0x1018){ double cd; if(cur_&&smdp::DecodeCurrDelta(d,cd))cur_->trade.CurrDelta=cd; return; }
            int64_t off; if(cur_&&smdp::DecodeSingleVIntOff(d,off)){ double price=cur_->info.CodecPrice+(double)off*cur_->info.PriceTick;
                switch(fid){case 0x1011:cur_->trade.HighestPrice=price;break;case 0x1012:cur_->trade.LowestPrice=price;break;
                case 0x1013:cur_->trade.OpenPrice=price;break;case 0x1014:cur_->trade.ClosePrice=price;break;
                case 0x1015:cur_->trade.UpperLimitPrice=price;break;case 0x1016:cur_->trade.LowerLimitPrice=price;break;
                case 0x1017:cur_->trade.SettlementPrice=price;break;} } return; }
        if(fid==0x0101){ ++g_c0101; smdp::ContractInfo ci; if(smdp::DecodeContractInfo(d,ci)>=0) store_.Get(ci.InstrumentNo).info=ci; return; }
        if(fid==0x0102){ smdp::TradeMarketData t; if(smdp::DecodeTradeMarketData(d,t)>=0) store_.Get(t.InstrumentNo).trade=t; return; }
        if(fid==0x0103){ smdp::PriceBookLevel lv; if(smdp::DecodePriceBookLevel(d,lv)) store_.Get(lv.InstrumentNo).book.LoadSnapshotLevel(lv); return; }
    }
};
enum { ORD_INIT=0, ORD_SUBMITTED };
struct Order { uint64_t ref=0; int64_t ino=0; double px=0; int64_t vol=0; uint8_t side=0; uint8_t st=ORD_INIT; };
static Order g_otab[OTABN]; static uint64_t g_ref=0;
static MarketStore g_wstore; static MyVis g_wvis(g_wstore); static uint8_t g_wbuf[64]={0x01,0x01,0x10,0x00,0x02,0x00,0x00,0x00,0xE9,0x03,0x00,0x00,0x02,0x00,0x00,0x00,0x77,0x8B,0x0D,0x4F,0xB4,0x2D,0x00,0x00,0x03,0x00,0x02,0x00,0x00,0x04,0x01,0x10,0x06,0x00,0x31,0x30,0x02,0x00,0x02,0x00}; static void warm_idle(){ for(int i=0;i<48;i++) IterateDomainsT(g_wbuf+24,16,g_wvis); g_wvis.ClearTouched(); }
static uint8_t g_tmpl[256]; static uint16_t g_tflen=0; static inline uint16_t build_order_frame_fast(uint8_t*out,const Order&o){ std::memcpy(out,g_tmpl,g_tflen); *(uint64_t*)(out+66)=o.ref; *(int64_t*)(out+74)=o.ino; *(int64_t*)(out+82)=(int64_t)llround(o.px*10000.0); *(int32_t*)(out+90)=(int32_t)o.vol; out[94]=o.side; return g_tflen; }
namespace oms {
#pragma pack(push,1)
struct WireOrder { uint64_t Ref; int64_t Ino; int64_t Px; int32_t Vol; uint8_t Side; uint8_t TIF; uint16_t Pad; };
#pragma pack(pop)
static_assert(sizeof(WireOrder)==32,"WireOrder 32B");
struct RiskCfg { int64_t maxLotsPerOrder=100; int64_t maxPosition=(int64_t)1<<40; double cagePct=0.10; int64_t maxPerSec=(int64_t)1e9; };
struct RiskState { int64_t pos=0; uint64_t winStart=0; int64_t winCount=0; };
enum RiskResult { ROK=0, REJ_LOTS, REJ_POS, REJ_CAGE, REJ_RATE };
static inline RiskResult risk_check(const RiskCfg&c,RiskState&s,bool buy,double px,int64_t vol,double last,uint64_t now){
    if(vol<=0||vol>c.maxLotsPerOrder) return REJ_LOTS;
    int64_t np=s.pos+(buy?vol:-vol); if(np>c.maxPosition||np<-c.maxPosition) return REJ_POS;
    if(last>0.0&&std::fabs(px-last)>c.cagePct*last) return REJ_CAGE;
    if(now-s.winStart>=1000000000ULL){ s.winStart=now; s.winCount=0; } if(s.winCount>=c.maxPerSec) return REJ_RATE; return ROK;
}
static inline void risk_commit(RiskState&s,bool buy,int64_t vol,uint64_t now){
    s.pos+=(buy?vol:-vol); if(now-s.winStart>=1000000000ULL){s.winStart=now;s.winCount=0;} ++s.winCount;
}
}
static struct rte_mempool *g_mp; static double g_k=1.0;
static uint64_t* g_tord=nullptr; static size_t g_ntord=0;
static uint64_t* g_tsord=nullptr; static size_t g_nsord=0;
static uint64_t g_tx_cyc=0;
struct Stats{ unsigned long long orders=0,rej=0,tx_drop=0,alloc_fail=0,r_noquote=0,r_cross=0,r_lots=0,r_pos=0,r_cage=0,r_rate=0; } g_s;
static inline bool ValidMirp(const uint8_t*m,uint32_t mlen,MirpHeader&h){
    if(mlen<28) return false; if(ParseMirpHeader(m,mlen,h)!=0) return false;
    if(h.TypeID!=0x01||(h.Flag&0x0F)!=1) return false; if(h.TopicID<1000||h.TopicID>9999) return false;
    if((uint32_t)h.Length+24!=mlen) return false; return true;
}
static double pctp(uint64_t*v,size_t n,double p,double k){ if(!n)return 0; size_t i=(size_t)((double)n*p/100.0); if(i>=n)i=n-1; return (double)v[i]*k; }
static int port_init(uint16_t port){
    struct rte_eth_conf cfg; memset(&cfg,0,sizeof cfg);
    int ret=rte_eth_dev_configure(port,1,1,&cfg); if(ret<0){printf("configure %d\n",ret);return ret;}
    ret=rte_eth_rx_queue_setup(port,0,RING,rte_eth_dev_socket_id(port),NULL,g_mp); if(ret<0){printf("rxq %d\n",ret);return ret;}
    ret=rte_eth_tx_queue_setup(port,0,RING,rte_eth_dev_socket_id(port),NULL); if(ret<0){printf("txq %d\n",ret);return ret;}
    ret=rte_eth_dev_start(port); if(ret<0){printf("start %d\n",ret);return ret;} rte_eth_promiscuous_enable(port); return 0;
}
static inline uint16_t build_order_frame(uint8_t*out,uint8_t*body,const uint8_t dmac[6],const uint8_t smac[6],
        const uint8_t sip[4],const uint8_t dip[4],uint32_t pktno,const Order&o){
    oms::WireOrder wo; wo.Ref=o.ref; wo.Ino=o.ino; wo.Px=(int64_t)llround(o.px*10000.0); wo.Vol=(int32_t)o.vol;
    wo.Side=o.side; wo.TIF='0'; wo.Pad=0;
    std::memcpy(body+sizeof(smdp::MirpHeader),&wo,sizeof wo);
    smdp::MirpHeader mh{}; mh.Flag=0x01; mh.TypeID=0x02; mh.Length=(uint16_t)sizeof wo; mh.PacketNo=pktno; mh.TopicID=1001;
    std::memcpy(body,&mh,sizeof mh);
    size_t fl=wire::BuildUdpFrame(out,body,sizeof(smdp::MirpHeader)+sizeof wo,dmac,smac,sip,dip,40000,1001,0);
    return (uint16_t)fl;
}
int main(int argc,char**argv){
    setvbuf(stdout,NULL,_IONBF,0);
    if(mlockall(MCL_CURRENT|MCL_FUTURE)!=0) printf("[warn] mlockall failed\n");
    int eal=rte_eal_init(argc,argv); if(eal<0) return -1;
    int need=2000; for(int i=eal;i<argc;i++){ if(argv[i][0]>='0'&&argv[i][0]<='9'){need=atoi(argv[i]);break;} } if(need<=0)need=2000;
    std::memset(g_otab,0,sizeof(g_otab));
    g_mp=rte_pktmbuf_pool_create("p",POOL_N,256,0,RTE_MBUF_DEFAULT_BUF_SIZE,rte_socket_id()); if(!g_mp){printf("mempool fail\n");return -1;}
    if(port_init(0)!=0) return -1; rte_eth_dev_set_link_up(0); rte_delay_ms(2000);
    MarketStore store; MyVis mv(store);
    for(int i=0;i<4096;i++) store.Get(i);
    const bool trade_on=(getenv("NOTRADE")==nullptr);
    oms::RiskCfg rcfg; oms::RiskState rst; if(getenv("RISK")){ rcfg.maxPosition=10; rcfg.maxPerSec=200; }
    size_t CAP=(size_t)need+4096;
    g_tord=(uint64_t*)malloc(sizeof(uint64_t)*CAP); g_tsord=(uint64_t*)malloc(sizeof(uint64_t)*CAP);
    std::memset(g_tord,0,sizeof(uint64_t)*CAP); std::memset(g_tsord,0,sizeof(uint64_t)*CAP);
    uint64_t hz=rte_get_tsc_hz(); g_k=1e9/(double)hz;
    uint64_t cal=0; for(int i=0;i<200000;i++){uint64_t a=rte_rdtsc_precise(),b=rte_rdtsc_precise();cal+=(b-a);}
    double ov=(double)cal/200000*g_k;
    printf("[VIS] v37 L1; rdtsc pair=%.2f ns; trade=%s\n",ov,trade_on?"ON":"OFF");
    uint8_t g_body[sizeof(smdp::MirpHeader)+512]; struct rte_mbuf* txbuf[TXBUF];
    uint8_t g_smac[6]={0}, g_dmac[6]={0xff,0xff,0xff,0xff,0xff,0xff};
    static const uint8_t SIP[4]={10,0,0,12},DIP[4]={239,0,0,1};
    { struct rte_ether_addr ea; rte_eth_macaddr_get(0,&ea); std::memcpy(g_smac,ea.addr_bytes,6); }
    g_tflen=build_order_frame(g_tmpl,g_body,g_dmac,g_smac,SIP,DIP,0,Order{}); bool peer=false; uint32_t opktno=0;
    std::vector<uint64_t> segB,segX,segW; segB.reserve((size_t)need*2+64);segX.reserve((size_t)need*2+64);segW.reserve((size_t)need*2+64);
    uint64_t pkts=0; int64_t topic=-1; const uint16_t kHdr=14+20+8;
    double t0=(double)rte_rdtsc_precise()/hz, t_end=t0+180.0; printf("等待 MIRP 流量...\n");
    for(;;){
        struct rte_mbuf*mb[BURST]; uint16_t nb=rte_eth_rx_burst(0,0,mb,BURST);
        if(nb==0){ if(trade_on) warm_idle(); if((double)rte_rdtsc_precise()/hz>t_end) break; continue; }
        uint64_t t_rx=rte_rdtsc(); int ntx=0;
        for(uint16_t i=0;i<nb;i++){
            if(i+1<nb) rte_prefetch0(rte_pktmbuf_mtod(mb[i+1],void*));
            uint8_t*d=rte_pktmbuf_mtod(mb[i],uint8_t*); uint16_t len=mb[i]->data_len;
            if(len>kHdr){ const uint8_t*mirp=d+kHdr; uint16_t mlen=len-kHdr; MirpHeader h;
                if(ValidMirp(mirp,mlen,h)){
                    if(!peer){ std::memcpy(g_smac,d,6); std::memcpy(g_dmac,d+6,6); peer=true; }
                    if(topic<0){ topic=h.TopicID; printf("[first] topic=%d Length=%u\n",(int)h.TopicID,(unsigned)h.Length); }
                    IterateDomainsT(mirp+sizeof(smdp::MirpHeader),h.Length,mv); ++pkts;
                    if(trade_on){
                        uint64_t now=(uint64_t)((double)t_rx*g_k);
                        for(int64_t ino:mv.Touched()){
                            auto&st=store.Get(ino);
                            double bid=st.book.Bid[0].Price,ask=st.book.Ask[0].Price,last=st.trade.LastPrice;
                            if(pkts<=1) printf("[dbg] ino=%lld bid=%.4f ask=%.4f last=%.4f codec=%.4f\n",(long long)ino,bid,ask,last,st.info.CodecPrice);
                            if(!(bid>0.0)){++g_s.rej;++g_s.r_noquote;continue;}
                            if(!(ask>0.0)||ask<bid){++g_s.rej;++g_s.r_cross;continue;}
                            bool buy=true; double px=ask; int64_t vol=1;
                            oms::RiskResult rr=oms::risk_check(rcfg,rst,buy,px,vol,last,now);
                            if(rr!=oms::ROK){++g_s.rej; if(rr==oms::REJ_LOTS)++g_s.r_lots;else if(rr==oms::REJ_POS)++g_s.r_pos;else if(rr==oms::REJ_CAGE)++g_s.r_cage;else ++g_s.r_rate; continue;}
                            oms::risk_commit(rst,buy,vol,now);
                            struct rte_mbuf*m=rte_pktmbuf_alloc(g_mp); if(!m){++g_s.alloc_fail;continue;}
                            uint8_t*p=rte_pktmbuf_mtod(m,uint8_t*);
                            uint64_t s0=rte_rdtsc();
                            Order o; o.ref=++g_ref; o.ino=ino; o.px=px; o.vol=vol; o.side=buy?'0':'1'; o.st=ORD_SUBMITTED;
                            g_otab[o.ref & (OTABN-1)]=o;
                            uint64_t s1=rte_rdtsc(); if(g_nsord<CAP) g_tsord[g_nsord++]=s1-s0;
                            uint16_t fl=build_order_frame_fast(p,o); ++opktno;
                            if(!fl){ rte_pktmbuf_free(m); ++g_s.alloc_fail; continue; }
                            m->data_len=fl; m->pkt_len=fl; ++g_s.orders;
                            uint64_t d2=rte_rdtsc(); if(g_ntord<CAP) g_tord[g_ntord++]=d2-t_rx;
                            if(ntx<TXBUF) txbuf[ntx++]=m; else { rte_pktmbuf_free(m); ++g_s.tx_drop; }
                        }
                    }
                    mv.ClearTouched();
                }
            }
            rte_pktmbuf_free(mb[i]);
        }
        uint64_t t_b=rte_rdtsc(); segB.push_back((t_b-t_rx)/nb);
        uint64_t tw_end=t_b;
        if(trade_on){ uint64_t x0=rte_rdtsc(); int i=0;
            while(i<ntx){ uint16_t s=rte_eth_tx_burst(0,0,&txbuf[i],(uint16_t)(ntx-i));
                if(!s){ for(int j=i;j<ntx;j++){rte_pktmbuf_free(txbuf[j]);++g_s.tx_drop;} break; } i+=s; }
            uint64_t x1=rte_rdtsc(); g_tx_cyc+=(x1-x0); segX.push_back(x1-x0); tw_end=x1; }
        segW.push_back((tw_end-t_rx)/nb);
        if(pkts>=(uint64_t)need) break;
    }
    printf("\n=== 结果 ===\n");
    printf("[VIS] calls=%llu 0003=%llu 1001=%llu 1002=%llu 0101=%llu\n",g_calls,g_c0003,g_c1001,g_c1002,g_c0101);
    printf("解出=%llu 建单=%llu 拒单=%llu tx_drop=%llu alloc_fail=%llu peer=%d\n",
        (unsigned long long)pkts,(unsigned long long)g_s.orders,(unsigned long long)g_s.rej,
        (unsigned long long)g_s.tx_drop,(unsigned long long)g_s.alloc_fail,(int)peer);
    auto pr=[&](std::vector<uint64_t>&v,const char*name){ if(v.empty())return; std::sort(v.begin(),v.end());
        printf("%s p50=%.1f p99=%.1f ns\n",name,pctp(v.data(),v.size(),50,g_k),pctp(v.data(),v.size(),99,g_k)); };
    pr(segB,trade_on?"[B ] L1 全链+free":"[B0] 纯行情+free");
    if(g_ntord){ std::sort(g_tord,g_tord+g_ntord);
        printf("[C ] rx→订单进buf/单: n=%zu p50=%.1f p99=%.1f ns\n",g_ntord,pctp(g_tord,g_ntord,50,g_k),pctp(g_tord,g_ntord,99,g_k));
        printf("[Cnet] p50=%.1f p99=%.1f ns (扣%.2f)\n",pctp(g_tord,g_ntord,50,g_k)-ov,pctp(g_tord,g_ntord,99,g_k)-ov,ov); }
    if(g_nsord){ std::sort(g_tsord,g_tsord+g_nsord);
        printf("[S ] 建单+状态机/单: n=%zu p50=%.1f p99=%.1f ns\n",g_nsord,pctp(g_tsord,g_nsord,50,g_k),pctp(g_tsord,g_nsord,99,g_k)); }
    return 0;
}
