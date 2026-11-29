// dpdk_mirp_v26.cpp —— v24(干净口径) + 本地最长可对外链路
//   解码 → 快照 → 决策 → 建单 → 风控 → 编码 → tx_burst，同核内联，自有 Order（不用 CTP）
// 程序自打印口径（日志即口径）：
//   B  = rx_burst 返回 → 解MIRP+快照+(建单+风控+编码)+mbuf free，按 nb 摊薄；不含收包、不含 tx
//   B0 = B 但 NOTRADE=1（纯行情对照组，应与 v24 同口径）
//   C  = 每单：rx_burst 返回 → 订单编码进 tx 缓冲
//   X  = 每 burst：tx_burst 提交耗时
//   W  = rx_burst 返回 → tx_burst 返回，按 nb 摊薄（tick→wire，不含收包）
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <vector>
#include <algorithm>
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
#define MAXLAT 4000000

using namespace smdp;

namespace oms {
#pragma pack(push,1)
struct WireOrder { uint64_t Ref; int64_t Ino; int64_t Px; int32_t Vol; uint8_t Side; uint8_t TIF; uint16_t Pad; };
#pragma pack(pop)
static_assert(sizeof(WireOrder)==32, "WireOrder 必须 32B");

// 注意：本链路无自有报单簿，"自成交"检查不适用（传 0 即跳过）；
// 其余规则与 order_lat.cpp 一致：单笔量 / 持仓 / 价格笼子 / 速率。
// 默认配置为"全通过"，用于测稳态满路径成本；RISK=strict 才启用窄限。
struct RiskCfg   { int64_t maxLotsPerOrder=100; int64_t maxPosition=(int64_t)1<<40; double cagePct=0.10; int64_t maxPerSec=(int64_t)1e9; };
struct RiskState { int64_t pos=0; uint64_t winStart=0; int64_t winCount=0; };
enum RiskResult  { ROK=0, REJ_LOTS, REJ_POS, REJ_CAGE, REJ_RATE };

static inline RiskResult risk_check(const RiskCfg& c, RiskState& s, bool buy, double px, int64_t vol,
                                    double last, uint64_t now_ns) {
    if (vol <= 0 || vol > c.maxLotsPerOrder) return REJ_LOTS;
    int64_t np = s.pos + (buy ? vol : -vol);
    if (np > c.maxPosition || np < -c.maxPosition) return REJ_POS;
    if (last > 0.0 && std::fabs(px - last) > c.cagePct * last) return REJ_CAGE;   // 乘法替代除法
    if (now_ns - s.winStart >= 1000000000ULL) { s.winStart = now_ns; s.winCount = 0; }
    if (s.winCount >= c.maxPerSec) return REJ_RATE;
    return ROK;
}
static inline void risk_commit(RiskState& s, bool buy, int64_t vol, uint64_t now_ns) {
    s.pos += (buy ? vol : -vol);
    if (now_ns - s.winStart >= 1000000000ULL) { s.winStart = now_ns; s.winCount = 0; }
    ++s.winCount;
}
} // namespace oms

static struct rte_mempool *g_mp;
static double   g_k = 1.0;                     // ns per tsc tick
static uint64_t* g_tord = nullptr;             // 每单 C 段
static size_t    g_ntord = 0;
static uint64_t  g_tx_cyc = 0;                 // X 段累计 cycles
struct Stats { unsigned long long orders=0, rej=0, tx_drop=0, alloc_fail=0,
                 r_noquote=0, r_cross=0, r_lots=0, r_pos=0, r_cage=0, r_rate=0; } g_s;

static inline bool ValidMirp(const uint8_t* m, uint32_t mlen, MirpHeader& h){
    if(mlen<24+4) return false;
    if(ParseMirpHeader(m,mlen,h)!=0) return false;
    if(h.TypeID!=0x01 || (h.Flag&0x0F)!=1) return false;
    if(h.TopicID<1000 || h.TopicID>9999) return false;
    if((uint32_t)h.Length+24!=mlen) return false;
    return true;
}
static double pctp(uint64_t* v,size_t n,double p,double k){
    if(!n) return 0.0;
    size_t i=(size_t)((double)n*p/100.0); if(i>=n) i=n-1;
    return (double)v[i]*k;
}
static int port_init(uint16_t port){
    struct rte_eth_conf cfg; memset(&cfg,0,sizeof(cfg));
    int ret=rte_eth_dev_configure(port,1,1,&cfg); if(ret<0){printf("configure %d\n",ret);return ret;}
    ret=rte_eth_rx_queue_setup(port,0,RING,rte_eth_dev_socket_id(port),NULL,g_mp); if(ret<0){printf("rxq %d\n",ret);return ret;}
    ret=rte_eth_tx_queue_setup(port,0,RING,rte_eth_dev_socket_id(port),NULL); if(ret<0){printf("txq %d\n",ret);return ret;}
    ret=rte_eth_dev_start(port); if(ret<0){printf("start %d\n",ret);return ret;}
    rte_eth_promiscuous_enable(port);
    return 0;
}

// 订单帧：24B MIRP头(TypeID=0x02) + 32B WireOrder；价格=1e4 定点 int64
static inline uint16_t build_order_frame(uint8_t* out, uint8_t* body,
        const uint8_t dmac[6], const uint8_t smac[6], const uint8_t sip[4], const uint8_t dip[4],
        uint32_t pktno, uint64_t ref, int64_t ino, double px, int32_t vol, uint8_t side)
{
    oms::WireOrder wo;
    wo.Ref=ref; wo.Ino=ino; wo.Px=(int64_t)llround(px*10000.0);
    wo.Vol=vol; wo.Side=side; wo.TIF='0'; wo.Pad=0;
    std::memcpy(body + sizeof(smdp::MirpHeader), &wo, sizeof wo);
    smdp::MirpHeader mh{};
    mh.Flag=0x01; mh.TypeID=0x02; mh.Length=(uint16_t)sizeof wo;
    mh.PacketNo=pktno; mh.TopicID=1001;
    std::memcpy(body, &mh, sizeof mh);
    size_t fl = wire::BuildUdpFrame(out, body, sizeof(smdp::MirpHeader)+sizeof wo,
                                    dmac, smac, sip, dip, 40000, 1001, 0);
    return (uint16_t)fl;
}

int main(int argc,char**argv){
    setvbuf(stdout,NULL,_IONBF,0);
    int eal=rte_eal_init(argc,argv);
    if(eal<0) return -1;
    int need=20000;
    for(int i=eal;i<argc;i++){ if(argv[i][0]>='0'&&argv[i][0]<='9'){need=atoi(argv[i]);break;} }
    if(need<=0) need=20000;

    g_mp=rte_pktmbuf_pool_create("p",POOL_N,256,0,RTE_MBUF_DEFAULT_BUF_SIZE,rte_socket_id());
    if(!g_mp){printf("mempool fail\n");return -1;}
    if(port_init(0)!=0) return -1;
    rte_eth_dev_set_link_up(0); rte_delay_ms(2000);

    MarketStore store; MarketVisitor mv(store);
    for(int i=0;i<1000;i++){auto&s=store.Get(i);s.info.CodecPrice=18000.0;s.info.PriceTick=5.0;}

    const bool trade_on = (getenv("NOTRADE")==nullptr);
    oms::RiskCfg rcfg; oms::RiskState rst;
    if(getenv("RISK")) { rcfg.maxPosition=10; rcfg.maxPerSec=200; }

    g_tord=(uint64_t*)malloc(sizeof(uint64_t)*MAXLAT);
    uint64_t hz=rte_get_tsc_hz(); g_k=1e9/(double)hz;
    uint64_t cal=0; const int CAL_N=200000;
    for(int i=0;i<CAL_N;i++){uint64_t a=rte_rdtsc_precise();uint64_t b=rte_rdtsc_precise();cal+=(b-a);}
    double ov=(double)cal/CAL_N*g_k;
    printf("single-core 同核 rx+decode+snapshot+trade+tx；rdtsc 对开销=%.2f ns；trade=%s\n",
           ov, trade_on?"ON":"OFF(NOTRADE)");

    uint8_t g_body[sizeof(smdp::MirpHeader)+512];
    struct rte_mbuf* txbuf[TXBUF];
    uint8_t g_smac[6]={0}, g_dmac[6]={0xff,0xff,0xff,0xff,0xff,0xff};
    static const uint8_t SIP[4]={10,0,0,12}, DIP[4]={239,0,0,1};
    { struct rte_ether_addr ea; rte_eth_macaddr_get(0,&ea); std::memcpy(g_smac,ea.addr_bytes,6); }
    bool peer=false; uint32_t opktno=0; uint64_t oref=0;

    std::vector<uint64_t> segB, segX, segW;
    segB.reserve(need/8+64); segX.reserve(need/8+64); segW.reserve(need/8+64);
    uint64_t pkts=0; int64_t topic=-1;
    const uint16_t kHdr=14+20+8;
    double t0=(double)rte_rdtsc_precise()/hz, t_end=t0+120.0;
    printf("等待 MIRP 流量...\n");

    for(;;){
        struct rte_mbuf*mb[BURST];
        uint16_t nb=rte_eth_rx_burst(0,0,mb,BURST);
        if(nb==0){ if((double)rte_rdtsc_precise()/hz>t_end) break; continue; }

        uint64_t t_rx=rte_rdtsc();
        int ntx=0;
        for(uint16_t i=0;i<nb;i++){
            if(i+1<nb) rte_prefetch0(rte_pktmbuf_mtod(mb[i+1],void*));
            uint8_t*d=rte_pktmbuf_mtod(mb[i],uint8_t*); uint16_t len=mb[i]->data_len;
            if(len>kHdr){
                const uint8_t* mirp=d+kHdr; uint16_t mlen=len-kHdr;
                MirpHeader h;
                if(ValidMirp(mirp,mlen,h)){
                    if(!peer){ std::memcpy(g_smac,d,6); std::memcpy(g_dmac,d+6,6); peer=true; }
                    if(getenv("DBG") && pkts<=1){
                        struct FC: smdp::DomainVisitor { long c3=0,c1=0,c2=0,c101=0,c102=0,c103=0,oth=0;
                            void OnDomain(const smdp::DomainRef& dd) override {
                                switch(dd.FieldID){ case 0x0003:++c3;break; case 0x1001:++c1;break;
                                    case 0x1002:++c2;break; case 0x0101:++c101;break; case 0x0102:++c102;break;
                                    case 0x0103:++c103;break; default:++oth; } } } fc;
                        IterateDomainsT(mirp+sizeof(smdp::MirpHeader), h.Length, fc);
                        printf("[dbg] domains: 0003=%ld 1001=%ld 1002=%ld 0101=%ld 0102=%ld 0103=%ld oth=%ld\n",
                               fc.c3,fc.c1,fc.c2,fc.c101,fc.c102,fc.c103,fc.oth);
                    }
                    if(topic<0){ topic=h.TopicID; printf("[first] topic=%d Length=%u\n",(int)h.TopicID,(unsigned)h.Length); }
                    IterateDomainsT(mirp+sizeof(smdp::MirpHeader), h.Length, mv);
                    ++pkts;
                    if(trade_on){
                        uint64_t now=(uint64_t)((double)t_rx*g_k);
                        for(int64_t ino : mv.Touched()){
                            auto& st=store.Get(ino);
                            double bid=st.book.Bid[0].Price, ask=st.book.Ask[0].Price, last=st.trade.LastPrice;
                            if(getenv("DBG") && g_s.rej<3)
                                printf("[dbg] ino=%lld bid=%.4f ask=%.4f last=%.4f codec=%.4f tick=%.6f\n",
                                       (long long)ino,bid,ask,last,st.info.CodecPrice,st.info.PriceTick);
                            if(!(bid>0.0)){ ++g_s.rej; ++g_s.r_noquote; continue; }
                            if(!(ask>0.0) || ask<bid){ ++g_s.rej; ++g_s.r_cross; continue; }
                            bool buy=true; double px=ask; int64_t vol=1;
                            oms::RiskResult rr=oms::risk_check(rcfg,rst,buy,px,vol,last,now);
                            if(rr!=oms::ROK){ ++g_s.rej; if(rr==oms::REJ_LOTS)++g_s.r_lots; else if(rr==oms::REJ_POS)++g_s.r_pos; else if(rr==oms::REJ_CAGE)++g_s.r_cage; else ++g_s.r_rate; continue; }
                            oms::risk_commit(rst,buy,vol,now);
                            struct rte_mbuf* m=rte_pktmbuf_alloc(g_mp);
                            if(!m){ ++g_s.alloc_fail; continue; }
                            uint8_t* p=rte_pktmbuf_mtod(m,uint8_t*);
                            uint16_t fl=build_order_frame(p,g_body,g_dmac,g_smac,SIP,DIP,++opktno,oref++,ino,px,(int32_t)vol,'0');
                            if(!fl){ rte_pktmbuf_free(m); ++g_s.alloc_fail; continue; }
                            m->data_len=fl; m->pkt_len=fl;
                            ++g_s.orders;
                            uint64_t d2=rte_rdtsc();
                            if(g_ntord<MAXLAT) g_tord[g_ntord++]=d2-t_rx;
                            if(ntx<TXBUF) txbuf[ntx++]=m;
                            else { rte_pktmbuf_free(m); ++g_s.tx_drop; }
                        }
                    }
                    mv.ClearTouched();
                }
            }
            rte_pktmbuf_free(mb[i]);
        }
        uint64_t t_b=rte_rdtsc();
        segB.push_back((t_b-t_rx)/nb);              // B：含 free，不含 tx

        uint64_t tw_end=t_b;
        if(trade_on){
            uint64_t x0=rte_rdtsc();
            int i=0;
            while(i<ntx){
                uint16_t s=rte_eth_tx_burst(0,0,&txbuf[i],(uint16_t)(ntx-i));
                if(s==0){ for(int j=i;j<ntx;j++){ rte_pktmbuf_free(txbuf[j]); ++g_s.tx_drop; } break; }
                i+=s;
            }
            uint64_t x1=rte_rdtsc();
            g_tx_cyc += (x1-x0);
            segX.push_back(x1-x0);
            tw_end=x1;
        }
        segW.push_back((tw_end-t_rx)/nb);           // W：rx→tx 返回，按 nb 摊薄

        if(pkts>=(uint64_t)need) break;
    }

    printf("\n=== 结果 ===\n");
    printf("解出=%llu 建单=%llu 拒单=%llu tx_drop=%llu alloc_fail=%llu peer_mac=%d\n",
           (unsigned long long)pkts,(unsigned long long)g_s.orders,(unsigned long long)g_s.rej,
           (unsigned long long)g_s.tx_drop,(unsigned long long)g_s.alloc_fail,(int)peer);
    printf("  拒因: noquote=%llu cross=%llu lots=%llu pos=%llu cage=%llu rate=%llu\n",
           (unsigned long long)g_s.r_noquote,(unsigned long long)g_s.r_cross,(unsigned long long)g_s.r_lots,
           (unsigned long long)g_s.r_pos,(unsigned long long)g_s.r_cage,(unsigned long long)g_s.r_rate);
    auto pr=[&](std::vector<uint64_t>&v,const char*name){
        if(v.empty())return; std::sort(v.begin(),v.end());
        printf("%s p50=%.1f p99=%.1f ns\n", name, pctp(v.data(),v.size(),50,g_k), pctp(v.data(),v.size(),99,g_k));
    };
    pr(segB, trade_on?"[B ] 行情+建单风控编码+free 不含tx/包"
                     :"[B0] 纯行情+free 不含tx/包(NOTRADE)");
    if(g_ntord){ std::sort(g_tord,g_tord+g_ntord);
        printf("[C ] rx→订单进txbuf/单: n=%zu p50=%.1f p99=%.1f ns\n",
               g_ntord, pctp(g_tord,g_ntord,50,g_k), pctp(g_tord,g_ntord,99,g_k)); }
    if(trade_on){
        pr(segX,"[X ] tx_burst/burst");
        if(g_s.orders) printf("[X ] 均摊: %.1f ns/单\n",(double)g_tx_cyc*g_k/(double)g_s.orders);
        pr(segW,"[W ] rx→tx返回 摊薄/包(tick→wire)");
    }
    return 0;
}
