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
static inline uint64_t parse_body(const uint8_t* body,uint32_t blen){
    const uint8_t* p=body; const uint8_t* end=p+blen; uint64_t s=0; bool hit=false;
    while(p+4<=end){
        uint16_t fid; int16_t fs; memcpy(&fid,p,2); memcpy(&fs,p+2,2); if(fs<=0) break;
        __builtin_prefetch(p+128,0,0); const uint8_t* b=p+4; p=b+fs; if(p>end) break;
        if(fid==0x0003){ const uint8_t* q=b; int64_t ino=rdv(q); hit=(ino==(int64_t)g_target); continue; }
        if(!hit) continue;
        if(fid==0x1001){ uint8_t x=b[2],y=b[3],z=b[4];
            if(((x|y|z)&0x80)==0){ s+=(uint64_t)zz(x); s^=(uint64_t)zz(y); s+=(uint64_t)zz(z); }
            else { const uint8_t* q=b+2; s+=(uint64_t)rdv(q); s^=(uint64_t)rdv(q); s+=(uint64_t)rdv(q); }
        }else if(fid==0x1002){ const uint8_t* q=b; s+=(uint64_t)rdv(q); s^=(uint64_t)rdv(q); s+=(uint64_t)rdv(q); s^=(uint64_t)rdv(q);
        }else if(fid==0x1018){ uint64_t u; memcpy(&u,b,8); s^=u;
        }else { const uint8_t* q=b; s+=(uint64_t)rdv(q); }
    }
    return s;
}
#define BURST 32
static volatile uint64_t g_sink=0;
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
    uint64_t cyc=0,bytes=0,npkt=0,ticks=0,tkbytes=0,tkmb=0;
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
            MirpHeader mh;
            if(ParseMirpHeader(d+u+8,(uint32_t)ml,mh)!=0) continue;
            uint64_t r=0;
            fa.push_parsed(mh,d+u+8,(uint32_t)ml,[&](const uint8_t* pkt,uint32_t alen,bool end,int64_t){
                r ^= parse_body(pkt+sizeof(MirpHeader), alen-(uint32_t)sizeof(MirpHeader));
                tkbytes += alen;
                if(end){ ++ticks; if(tkbytes>tkmb) tkmb=tkbytes; tkbytes=0; }
            });
            g_sink ^= r; bytes+=ml; ++npkt;
        }
        uint64_t c1=rte_rdtsc_precise(); cyc+=c1-c0;
        for(uint16_t i=0;i<nb;i++) rte_pktmbuf_free(mb[i]);
    }
    if(!npkt){ printf("no packet parsed\n"); return 1; }
    const FeedStats& st=fa.stats();
    printf("target=%u pkts=%llu bytes=%llu cyc/B=%.4f cyc/pkg=%.2f pps=%.0f ticks=%llu tickmaxB=%llu dup=%llu lost=%llu gap=%llu hb=%llu ctr=%llu sink=%llu\n",
        g_target,(unsigned long long)npkt,(unsigned long long)bytes,
        (double)cyc/(double)bytes,(double)cyc/(double)npkt,(double)hz/((double)cyc/(double)npkt),
        (unsigned long long)ticks,(unsigned long long)tkmb,
        (unsigned long long)st.dup,(unsigned long long)st.lost,(unsigned long long)st.gap_events,
        (unsigned long long)st.heartbeat,(unsigned long long)st.center_changes,
        (unsigned long long)g_sink);
    return 0;
}
