#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include <rte_prefetch.h>
#include "mirp.h"
#include "decode.h"
#include "delta.h"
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
static uint32_t g_target=0;   // 0 = 不过滤（全解析，对齐 bench13）

// 原始全解析路径，逐字保留 bench13，用于复现 3.033 基线
static inline uint64_t parse_payload_all(const uint8_t* mirp,uint32_t len){
    MirpHeader h; if(ParseMirpHeader(mirp,len,h)!=0) return 0;
    const uint8_t* p=mirp+24; const uint8_t* end=p+h.Length; uint64_t s=0;
    while(p+4<=end){
        uint16_t fid; int16_t fs; memcpy(&fid,p,2); memcpy(&fs,p+2,2);
        __builtin_prefetch(p+128,0,0); const uint8_t* b=p+4; p=b+fs; if(p>end) break;
        if(fid==0x1001){ uint8_t x=b[2],y=b[3],z=b[4];
            if(((x|y|z)&0x80)==0){ s+=(uint64_t)zz(x); s^=(uint64_t)zz(y); s+=(uint64_t)zz(z); }
            else { const uint8_t* q=b+2; s+=(uint64_t)rdv(q); s^=(uint64_t)rdv(q); s+=(uint64_t)rdv(q); }
        }else if(fid==0x0003){ const uint8_t* q=b; s+=(uint64_t)rdv(q); s^=(uint64_t)rdv(q);
        }else if(fid==0x1002){ const uint8_t* q=b; s+=(uint64_t)rdv(q); s^=(uint64_t)rdv(q); s+=(uint64_t)rdv(q); s^=(uint64_t)rdv(q);
        }else if(fid==0x1018){ uint64_t u; memcpy(&u,b,8); s^=u;
        }else { const uint8_t* q=b; s+=(uint64_t)rdv(q); }
    }
    return s;
}

// 扫描路径：0x0003 只解 InstrumentNo 判 hit，非目标合约的域只读 4B 头即跳
static inline uint64_t parse_payload_scan(const uint8_t* mirp,uint32_t len){
    MirpHeader h; if(ParseMirpHeader(mirp,len,h)!=0) return 0;
    const uint8_t* p=mirp+24; const uint8_t* end=p+h.Length; uint64_t s=0; bool hit=false;
    while(p+4<=end){
        uint16_t fid; int16_t fs; memcpy(&fid,p,2); memcpy(&fs,p+2,2);
        __builtin_prefetch(p+128,0,0); const uint8_t* b=p+4; p=b+fs; if(p>end) break;
        if(fid==0x0003){ const uint8_t* q=b; int64_t ino=rdv(q);
            hit=(ino==(int64_t)g_target); continue; }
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
    const char* te=getenv("TARGET"); if(te) g_target=(uint32_t)strtoul(te,0,10);
    int rc=rte_eal_init(argc,argv); if(rc<0) rte_exit(EXIT_FAILURE,"eal\n");
    if(rte_eth_dev_count_avail()==0) rte_exit(EXIT_FAILURE,"no ethdev port\n");
    rte_mempool* mp=rte_pktmbuf_pool_create("MB",8191,256,0,RTE_MBUF_DEFAULT_BUF_SIZE,rte_socket_id());
    if(!mp) rte_exit(EXIT_FAILURE,"mbuf pool\n");
    rte_eth_conf conf{}; conf.rxmode.mq_mode=RTE_ETH_MQ_RX_NONE;
    if(rte_eth_dev_configure(0,1,0,&conf)<0) rte_exit(EXIT_FAILURE,"configure\n");
    if(rte_eth_rx_queue_setup(0,0,1024,rte_eth_dev_socket_id(0),NULL,mp)<0) rte_exit(EXIT_FAILURE,"rxq\n");
    if(rte_eth_dev_start(0)<0) rte_exit(EXIT_FAILURE,"start\n");
    { rte_eth_link lk{}; (void)rte_eth_link_get(0,&lk); printf("LX link=%u speed=%u\n",(unsigned)lk.link_status,(unsigned)lk.link_speed); fflush(stdout); }
    rte_eth_promiscuous_enable(0);
    const uint64_t hz=rte_get_tsc_hz();
    uint64_t cyc=0,bytes=0,npkt=0; double t0=(double)rte_rdtsc_precise()/hz,last=t0;
    while(1){
        double now=(double)rte_rdtsc_precise()/hz;
        if(npkt>2000&&now-last>1.0) break;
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
            if(d[12]!=0x08||d[13]!=0x00) continue;
            int ihl=(d[14]&0x0f)*4; if(ihl<20) continue;
            int udpo=14+ihl; if((int)len<udpo+8) continue;
            if(d[14+9]!=17) continue;
            const uint8_t* mirp=d+udpo+8; int ml=(int)len-udpo-8;
            if(ml<24) continue;
            g_sink^= (g_target? parse_payload_scan(mirp,(uint32_t)ml) : parse_payload_all(mirp,(uint32_t)ml));
            bytes+=ml; ++npkt;
        }
        uint64_t c1=rte_rdtsc_precise(); cyc+=c1-c0;
        for(uint16_t i=0;i<nb;i++) rte_pktmbuf_free(mb[i]);
    }
    if(!npkt){ printf("no packet parsed\n"); return 1; }
    double cpb=(double)cyc/(double)bytes, cpp=(double)cyc/(double)npkt;
    printf("target=%u parse pkts=%llu bytes=%llu cyc/B=%.4f cyc/pkg=%.2f pps=%.0f\n",
        g_target,(unsigned long long)npkt,(unsigned long long)bytes,cpb,cpp,(double)hz/cpp);
    return 0;
}
