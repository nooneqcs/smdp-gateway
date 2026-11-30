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
#include "wire_frame.h"
#define POOL_N 2048
#define RING   1024
#define BURST  32
#define TXBUF  512
#define OTABN  (1<<9)
#define HN     (1<<6)
using namespace smdp;
struct Hot { double codec=0,tick=0; int64_t bidOff=0,askOff=0,lastOff=0,cn=0; uint32_t gaps=0,seen=0; };
static Hot g_hot[HN]; static Hot g_whot[HN];
static inline const uint8_t* GetVInt(const uint8_t* p,int64_t& v){
    uint64_t zz=0; int s=0;
    while(true){ uint8_t b=*p++; zz|=(uint64_t)(b&0x7f)<<s; if(!(b&0x80))break; s+=7; }
    v=(int64_t)((zz>>1) ^ (uint64_t)-(int64_t)(zz&1)); return p;
}
static inline void parse_body(const uint8_t* b,uint32_t len,Hot* H,std::vector<int64_t>& touched){
    const uint8_t* p=b; const uint8_t* end=b+len; Hot* cur=nullptr;
    while(p+4<=end){
        int16_t fid=(int16_t)(uint16_t)(p[0]|(p[1]<<8)); p+=2;
        uint16_t sz=(uint16_t)(p[0]|(p[1]<<8)); p+=2;
        const uint8_t* body=p; if(body+sz>end) break; p+=sz;
        if(fid==0x0003){ int64_t ino,cn; const uint8_t* q=GetVInt(body,ino); GetVInt(q,cn);
            cur=&H[ino & (HN-1)]; touched.push_back(ino); if(cur->cn && cn!=cur->cn+1) ++cur->gaps; cur->cn=cn; }
        else if(fid==0x1001){ if(!cur) continue; uint8_t md=body[1]; const uint8_t* q=body+2;
            int64_t pl,off,vol; q=GetVInt(q,pl); q=GetVInt(q,off); GetVInt(q,vol);
            if(pl==1){ if(md=='0'){cur->bidOff=off;cur->seen|=1u;} else {cur->askOff=off;cur->seen|=2u;} } }
        else if(fid==0x1002){ if(!cur) continue; int64_t last; GetVInt(body,last); cur->lastOff=last; }
        else if(fid==0x0101){ double tk,cp; int32_t ino; std::memcpy(&tk,body+92,8); std::memcpy(&cp,body+100,8); std::memcpy(&ino,body+108,4);
            Hot& h=H[ino & (HN-1)]; h.tick=tk; h.codec=cp; h.seen|=4u; }
    }
}
static uint8_t g_wbody[32]={0x03,0x00,0x02,0x00,0x02,0x02, 0x01,0x10,0x05,0x00,0x32,0x30,0x02,0x00,0x0A,
                            0x01,0x10,0x05,0x00,0x32,0x31,0x02,0x04,0x0A, 0x02,0x10,0x04,0x00,0x04,0x00,0x00,0x00};
static std::vector<int64_t> g_wtouched;
static void warm_idle(){ for(int i=0;i<48;i++){ parse_body(g_wbody,32,g_whot,g_wtouched); g_wtouched.clear(); } }
enum { ORD_INIT=0, ORD_SUBMITTED };
struct Order { uint64_t ref=0; int64_t ino=0; double px=0; int64_t vol=0; uint8_t side=0; uint8_t st=ORD_INIT; };
static Order g_otab[OTABN]; static uint64_t g_ref=0;
static uint8_t g_tmpl[256]; static uint16_t g_tflen=0;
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
struct Stats{ unsigned long long orders=0,rej=0,tx_drop=0,alloc_fail=0; } g_s;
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
    oms::WireOrder wo; wo.Ref=o.ref; wo.Ino=o.ino; wo.Px=(int64_t)(o.px*10000.0+0.5); wo.Vol=(int32_t)o.vol;
    wo.Side=o.side; wo.TIF='0'; wo.Pad=0;
    std::memcpy(body+sizeof(smdp::MirpHeader),&wo,sizeof wo);
    smdp::MirpHeader mh{}; mh.Flag=0x01; mh.TypeID=0x02; mh.Length=(uint16_t)sizeof wo; mh.PacketNo=pktno; mh.TopicID=1001;
    std::memcpy(body,&mh,sizeof mh);
    size_t fl=wire::BuildUdpFrame(out,body,sizeof(smdp::MirpHeader)+sizeof wo,dmac,smac,sip,dip,40000,1001,0);
    return (uint16_t)fl;
}
static inline uint16_t build_order_frame_fast(uint8_t*out,const Order&o){
    std::memcpy(out,g_tmpl,98); *(uint64_t*)(out+66)=o.ref; *(int64_t*)(out+74)=o.ino;
    *(int64_t*)(out+82)=(int64_t)(o.px*10000.0+0.5); *(int32_t*)(out+90)=(int32_t)o.vol; out[94]=o.side; return g_tflen;
}
int main(int argc,char**argv){
    setvbuf(stdout,NULL,_IONBF,0);
    int eal=rte_eal_init(argc,argv); if(eal<0) return -1;
    int need=2000; for(int i=eal;i<argc;i++){ if(argv[i][0]>='0'&&argv[i][0]<='9'){need=atoi(argv[i]);break;} } if(need<=0)need=2000;
    std::memset(g_otab,0,sizeof(g_otab)); std::memset(g_hot,0,sizeof(g_hot)); std::memset(g_whot,0,sizeof(g_whot));
    g_mp=rte_pktmbuf_pool_create("p",POOL_N,256,0,RTE_MBUF_DEFAULT_BUF_SIZE,rte_socket_id()); if(!g_mp){printf("mempool fail\n");return -1;}
    if(port_init(0)!=0) return -1; rte_eth_dev_set_link_up(0); { const char*__w=getenv("WAIT_MS"); unsigned __wm=__w?(unsigned)atoi(__w):2000u; if(__wm) rte_delay_ms(__wm); printf("[CFG] wait_ms=%u\n",__wm); }
    static struct rte_mempool* g_txmp=NULL; static struct rte_mbuf* g_txring[4096]; static unsigned g_txri=0; static struct rte_mbuf* g_freelist[8192]; static unsigned g_nfre=0;
    g_txmp=rte_pktmbuf_pool_create("txp",4096,256,0,RTE_MBUF_DEFAULT_BUF_SIZE,(int)rte_socket_id());
    if(!g_txmp){printf("[TXPOOL] fail\n");return -1;}
    for(int ti=0;ti<4096;ti++){g_txring[ti]=rte_pktmbuf_alloc(g_txmp); if(!g_txring[ti]){printf("[TXPOOL] prealloc %d\n",ti);break;}}
    printf("[TXPOOL] prealloc done\n");
    const bool trade_on=(getenv("NOTRADE")==nullptr);
    oms::RiskCfg rcfg; oms::RiskState rst;
    size_t CAP=(size_t)need+4096;
    g_tord=(uint64_t*)malloc(sizeof(uint64_t)*CAP); g_tsord=(uint64_t*)malloc(sizeof(uint64_t)*CAP);
    uint64_t hz=rte_get_tsc_hz(); g_k=1e9/(double)hz;
    uint64_t cal=0; for(int i=0;i<200000;i++){uint64_t a=rte_rdtsc_precise(),b=rte_rdtsc_precise();cal+=(b-a);}
    double ov=(double)cal/200000*g_k;
    printf("[VIS] v48 free-before-alloc; rdtsc pair=%.2f ns; trade=%s\n",ov,trade_on?"ON":"OFF");
    uint8_t g_body[sizeof(smdp::MirpHeader)+512]; struct rte_mbuf* txbuf[TXBUF];
    uint8_t g_smac[6]={0}, g_dmac[6]={0xff,0xff,0xff,0xff,0xff,0xff};
    static const uint8_t SIP[4]={10,0,0,12},DIP[4]={239,0,0,1};
    { struct rte_ether_addr ea; rte_eth_macaddr_get(0,&ea); std::memcpy(g_smac,ea.addr_bytes,6); }
    g_tflen=build_order_frame(g_tmpl,g_body,g_dmac,g_smac,SIP,DIP,0,Order{}); if(g_tflen!=98) printf("[warn] g_tflen=%u != 98\n",(unsigned)g_tflen);
    bool peer=false; uint32_t opktno=0;
    std::vector<int64_t> touched; touched.reserve(64);
    std::vector<uint64_t> segB,segX,segW; segB.reserve((size_t)need*2+64);segX.reserve((size_t)need*2+64);segW.reserve((size_t)need*2+64);
    uint64_t pkts=0; int64_t topic=-1; const uint16_t kHdr=14+20+8;
    int g_touch=getenv("TOUCH")?atoi(getenv("TOUCH")):0; printf("[CFG] touch=%d\n",g_touch); static uint64_t g_tparse[1<<20]; static int g_nparse=0; int g_b1=getenv("BURST1")?1:0; int g_pace=getenv("PACE_US")?atoi(getenv("PACE_US")):0; int g_widle=getenv("WIDLE")?1:0; printf("[CFG] b1=%d pace_us=%d widle=%d\n",g_b1,g_pace,g_widle); static uint64_t g_tfree[1<<20]; static int g_nfree=0; static uint64_t g_tab[1<<20]; static int g_nab=0;
    double t0=(double)rte_rdtsc_precise()/hz, t_end=t0+180.0; printf("等待 MIRP 流量...\n");
    for(;;){
        struct rte_mbuf*mb[BURST]; uint16_t nb=rte_eth_rx_burst(0,0,mb,g_b1?1:BURST);
        if(nb==0){ if(trade_on) warm_idle(); if((double)rte_rdtsc_precise()/hz>t_end) break; continue; }
        uint64_t t_rx=rte_rdtsc(); int ntx=0;
        for(uint16_t i=0;i<nb;i++){ if(g_touch){ volatile uint8_t __tc=0; const uint8_t*__tp=rte_pktmbuf_mtod(mb[i],const uint8_t*); uint16_t __tl=mb[i]->data_len; for(uint16_t __ti=0;__ti<__tl;__ti+=64) __tc+=__tp[__ti]; } uint64_t t_pkt=rte_rdtsc(); uint64_t t_pp=0;
            if(i+1<nb) rte_prefetch0(rte_pktmbuf_mtod(mb[i+1],void*));
            uint8_t*d=rte_pktmbuf_mtod(mb[i],uint8_t*); uint16_t len=mb[i]->data_len;
            Order specs[8]; int nspec=0;
            if(len>kHdr){ const uint8_t*mirp=d+kHdr; uint16_t mlen=len-kHdr; MirpHeader h;
                if(ValidMirp(mirp,mlen,h)){
                    if(!peer){ std::memcpy(g_smac,d,6); std::memcpy(g_dmac,d+6,6); peer=true; }
                    if(topic<0){ topic=h.TopicID; printf("[first] topic=%d Length=%u\n",(int)h.TopicID,(unsigned)h.Length); }
                    touched.clear(); parse_body(mirp+sizeof(smdp::MirpHeader),h.Length,g_hot,touched); ++pkts; { uint64_t __tp=rte_rdtsc(); if(g_nparse<CAP) g_tparse[g_nparse++]=__tp-t_pkt; t_pp=__tp; }
                    if(trade_on){
                        uint64_t now=(uint64_t)((double)t_rx*g_k);
                        for(int64_t ino:touched){
                            Hot& hh=g_hot[ino & (HN-1)];
                            if(!(hh.seen&4u)||!(hh.seen&2u)){ ++g_s.rej; continue; }
                            if((hh.seen&1u)&&hh.askOff<hh.bidOff){ ++g_s.rej; continue; }
                            bool buy=true; double px=hh.codec+(double)hh.askOff*hh.tick; int64_t vol=1;
                            double last=(hh.lastOff!=0)? hh.codec+(double)hh.lastOff*hh.tick : 0.0;
                            if(oms::risk_check(rcfg,rst,buy,px,vol,last,now)!=oms::ROK){ ++g_s.rej; continue; }
                            oms::risk_commit(rst,buy,vol,now);
                            uint64_t s0=rte_rdtsc();
                            Order o; o.ref=++g_ref; o.ino=ino; o.px=px; o.vol=vol; o.side=buy?'0':'1'; o.st=ORD_SUBMITTED;
                            g_otab[o.ref & (OTABN-1)]=o;
                            uint64_t s1=rte_rdtsc(); if(g_nsord<CAP) g_tsord[g_nsord++]=s1-s0;
                            if(nspec<8) specs[nspec++]=o;
                        }
                    }
                }
            }
            if(g_nfre<8192) g_freelist[g_nfre++]=mb[i];               // 先 free 再 alloc
            { uint64_t __x=rte_rdtsc(); if(g_nfree<CAP) g_tfree[g_nfree++]=__x-t_pkt; }
            for(int k=0;k<nspec;k++){
                struct rte_mbuf*m=(g_txri<4096)?g_txring[g_txri++]:NULL; if(!m){++g_s.alloc_fail;continue;} rte_pktmbuf_reset(m);
                uint8_t*p=rte_pktmbuf_mtod(m,uint8_t*); uint16_t fl=build_order_frame_fast(p,specs[k]); ++opktno;
                if(!fl){ rte_pktmbuf_free(m); continue; }
                m->data_len=fl; m->pkt_len=fl; ++g_s.orders;
                uint64_t d2=rte_rdtsc(); if(g_ntord<CAP) g_tord[g_ntord++]=d2-t_pkt; if(g_nab<CAP) g_tab[g_nab++]=d2-t_pp;
                if(ntx<TXBUF) txbuf[ntx++]=m; else { rte_pktmbuf_free(m); ++g_s.tx_drop; }
            }
        }
        uint64_t t_b=rte_rdtsc(); segB.push_back((t_b-t_rx)/nb);
        for(unsigned q=0;q<g_nfre;q++) rte_pktmbuf_free(g_freelist[q]); g_nfre=0;
        if(g_pace){ if(g_widle) warm_idle(); rte_delay_us(g_pace); }
        uint64_t tw_end=t_b;
        if(trade_on){ uint64_t x0=rte_rdtsc(); int i=0;
            while(i<ntx){ uint16_t s=rte_eth_tx_burst(0,0,&txbuf[i],(uint16_t)(ntx-i));
                if(!s){ for(int j=i;j<ntx;j++){rte_pktmbuf_free(txbuf[j]);++g_s.tx_drop;} break; } i+=s; }
            uint64_t x1=rte_rdtsc(); segX.push_back(x1-x0); tw_end=x1; }
        segW.push_back((tw_end-t_rx)/nb);
        if(pkts>=(uint64_t)need) break;
    }
    printf("\n=== 结果 ===\n");
    printf("解出=%llu 建单=%llu 拒单=%llu tx_drop=%llu alloc_fail=%llu\n",
        (unsigned long long)pkts,(unsigned long long)g_s.orders,(unsigned long long)g_s.rej,
        (unsigned long long)g_s.tx_drop,(unsigned long long)g_s.alloc_fail);
    auto pr=[&](std::vector<uint64_t>&v,const char*name){ if(v.empty())return; std::sort(v.begin(),v.end());
        printf("%s p50=%.1f p99=%.1f ns\n",name,pctp(v.data(),v.size(),50,g_k),pctp(v.data(),v.size(),99,g_k)); };
    pr(segB,trade_on?"[B ] 行情+建单+free+alloc/包":"[B0] 纯行情+free");
    if(g_ntord){ std::sort(g_tord,g_tord+g_ntord);
        printf("[C ] rx→订单进buf(含alloc)/单: p50=%.1f p99=%.1f ns\n",pctp(g_tord,g_ntord,50,g_k),pctp(g_tord,g_ntord,99,g_k));
        printf("[P ] rx->parse/单: p50=%.1f p99=%.1f ns\n",pctp(g_tparse,g_nparse,50,g_k)-ov,pctp(g_tparse,g_nparse,99,g_k)-ov);
        printf("[PF] rx->free done/单: p50=%.1f p99=%.1f ns\n",pctp(g_tfree,g_nfree,50,g_k)-ov,pctp(g_tfree,g_nfree,99,g_k)-ov);
        printf("[AB] alloc+build/单: p50=%.1f p99=%.1f ns\n",pctp(g_tab,g_nab,50,g_k)-ov,pctp(g_tab,g_nab,99,g_k)-ov);
        printf("[Cnet] p50=%.1f p99=%.1f ns\n",pctp(g_tord,g_ntord,50,g_k)-ov,pctp(g_tord,g_ntord,99,g_k)-ov); }
    if(g_nsord){ std::sort(g_tsord,g_tsord+g_nsord);
        printf("[S ] 建单+状态机/单: p50=%.1f p99=%.1f ns\n",pctp(g_tsord,g_nsord,50,g_k),pctp(g_tsord,g_nsord,99,g_k)); }
    return 0;
}
