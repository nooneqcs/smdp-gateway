#include <cstdio>
#include <cstdint>
#include <cstring>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include <rte_prefetch.h>
#include "mirp.h"
#include "decode.h"
#include "delta.h"
using namespace smdp;
#define BURST 32
static volatile uint64_t g_sink=0;
__attribute__((noinline,cold))
static void decode_event(const DomainRef& d,uint64_t& s){
    switch(d.FieldID){
    case 0x1011: case 0x1012: case 0x1013: case 0x1014: case 0x1015: case 0x1016: case 0x1017:{
        const uint8_t* q=d.Body; uint64_t v=0; int sh=0; uint8_t b;
        do{ b=*q++; v|=(uint64_t)(b&0x7f)<<sh; sh+=7; }while(b&0x80);
        s+=(uint64_t)((v>>1)^(uint64_t)(-(int64_t)(v&1))); }break;
    case 0x1018:{ double dv; memcpy(&dv,d.Body,8); uint64_t u; memcpy(&u,&dv,8); s^=u; }break;
    default: break; }
}
struct Vis{ uint64_t s=0;
    void OnDomain(const DomainRef& d){
        switch(d.FieldID){
        case 0x0003:{ ContractDeltaHead h; if(DecodeContractHead(d,h)>=0) s+=(uint64_t)h.InstrumentNo; }break;
        case 0x1001:{ PriceLevelDelta e; if(DecodePriceLevelDelta(d,e)>=0){ s+=(uint64_t)(uint16_t)e.Volume; s^=(uint64_t)e.PriceOffset; } }break;
        case 0x1002:{ TradeSummary t; if(DecodeTradeSummary(d,t)>=0) s^=(uint64_t)t.VolumeChange; }break;
        default: decode_event(d,s); break; }
    }
};
int main(int argc,char**argv){
    int rc=rte_eal_init(argc,argv); if(rc<0) rte_exit(EXIT_FAILURE,"eal\n");
    if(rte_eth_dev_count_avail()==0) rte_exit(EXIT_FAILURE,"no ethdev port\n");
    rte_mempool* mp=rte_pktmbuf_pool_create("MB",8191,256,0,RTE_MBUF_DEFAULT_BUF_SIZE,rte_socket_id());
    if(!mp) rte_exit(EXIT_FAILURE,"mbuf pool\n");
    rte_eth_conf conf{}; conf.rxmode.mq_mode=RTE_ETH_MQ_RX_NONE;
    if(rte_eth_dev_configure(0,1,0,&conf)<0) rte_exit(EXIT_FAILURE,"configure\n");
    if(rte_eth_rx_queue_setup(0,0,1024,rte_eth_dev_socket_id(0),NULL,mp)<0) rte_exit(EXIT_FAILURE,"rxq\n");
    if(rte_eth_dev_start(0)<0) rte_exit(EXIT_FAILURE,"start\n");
    rte_eth_promiscuous_enable(0);
    const uint64_t hz=rte_get_tsc_hz();
    uint64_t cyc=0,bytes=0,npkt=0; double t0=(double)rte_rdtsc_precise()/hz,last=t0;
    while(1){
        double now=(double)rte_rdtsc_precise()/hz;
        if(npkt&&now-last>1.0) break;
        if(now-t0>30.0) break;
        rte_mbuf* mb[BURST];
        uint16_t nb=rte_eth_rx_burst(0,0,mb,BURST);
        if(!nb) continue;
        last=now;
        uint64_t c0=rte_rdtsc_precise();
        for(uint16_t i=0;i<nb;i++){
            if(i+1<nb) rte_prefetch0(rte_pktmbuf_mtod(mb[i+1],void*));
            uint8_t* d=rte_pktmbuf_mtod(mb[i],uint8_t*); uint16_t len=mb[i]->data_len;
            if(len<42) continue;
            if(d[12]!=0x08||d[13]!=0x00) continue;          // IPv4
            int ihl=(d[14]&0x0f)*4; if(ihl<20) continue;
            int udpo=14+ihl; if((int)len<udpo+8) continue;
            if(d[14+9]!=17) continue;                        // UDP
            const uint8_t* mirp=d+udpo+8; int ml=(int)len-udpo-8;
            if(ml<24) continue;
            MirpHeader h; if(ParseMirpHeader(mirp,(uint16_t)ml,h)!=0) continue;
            if((int)h.Length+24>ml) continue;
            Vis v; IterateDomainsT(mirp+24,h.Length,v); bytes+=ml; ++npkt; g_sink^=v.s;
        }
        uint64_t c1=rte_rdtsc_precise(); cyc+=c1-c0;
        for(uint16_t i=0;i<nb;i++) rte_pktmbuf_free(mb[i]);
    }
    if(!npkt){ printf("no packet parsed\n"); return 1; }
    double cpb=(double)cyc/(double)bytes, cpp=(double)cyc/(double)npkt;
    printf("parse pkts=%llu bytes=%llu cyc/B=%.4f cyc/pkg=%.2f pps=%.0f\n",
        (unsigned long long)npkt,(unsigned long long)bytes,cpb,cpp,(double)hz/cpp);
    return 0;
}

