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
static uint32_t g_target=0;
static int g_nopf=0;
static int g_pktpf=0;
static int g_fastgate=1;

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

// 只解 MIRP 头，连域循环都不进：测每包固定开销
static inline uint64_t parse_payload_head(const uint8_t* mirp,uint32_t len){
    MirpHeader h; if(ParseMirpHeader(mirp,len,h)!=0) return 0;
    uint64_t s=0; memcpy(&s,mirp+24,4); return s;
}

// 纯域头遍历：不解 0x0003、不解任何域，只测遍历下限
static inline uint64_t parse_payload_walk(const uint8_t* mirp,uint32_t len){
    MirpHeader h; if(ParseMirpHeader(mirp,len,h)!=0) return 0;
    const uint8_t* p=mirp+24; const uint8_t* end=p+h.Length; uint64_t s=0;
    while(p+4<=end){
        uint32_t w; memcpy(&w,p,4);
        const int16_t fs=(int16_t)(w>>16);
        p+=4+fs; if(p>end) break;
        s+=w;
    }
    return s;
}

// A：bench14 原样（带 prefetch）
static inline uint64_t parse_payload_scan_pf(const uint8_t* mirp,uint32_t len){
    MirpHeader h; if(ParseMirpHeader(mirp,len,h)!=0) return 0;
    const uint8_t* p=mirp+24; const uint8_t* end=p+h.Length; uint64_t s=0; bool hit=false;
    while(p+4<=end){
        uint16_t fid; int16_t fs; memcpy(&fid,p,2); memcpy(&fs,p+2,2);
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

// B：去掉 prefetch + fid/fs 一次 4B 加载
static inline uint64_t parse_payload_scan_np(const uint8_t* mirp,uint32_t len){
    MirpHeader h; if(ParseMirpHeader(mirp,len,h)!=0) return 0;
    const uint8_t* p=mirp+24; const uint8_t* end=p+h.Length; uint64_t s=0; bool hit=false;
    while(p+4<=end){
        uint32_t w; memcpy(&w,p,4);
        const uint16_t fid=(uint16_t)w; const int16_t fs=(int16_t)(w>>16);
        const uint8_t* b=p+4; p=b+fs; if(p>end) break;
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
    const char* nf=getenv("NOPF"); if(nf) g_nopf=atoi(nf);
    const char* pp=getenv("PKTPF"); if(pp) g_pktpf=atoi(pp);
    const char* fg=getenv("FASTGATE"); if(fg) g_fastgate=atoi(fg);
    int rc=rte_eal_init(argc,argv); if(rc<0) rte_exit(EXIT_FAILURE,"eal\n");
    if(rte_eth_dev_count_avail()==0) rte_exit(EXIT_FAILURE,"no ethdev port\n");
    rte_mempool* mp=rte_pktmbuf_pool_create("MB",8191,256,0,RTE_MBUF_DEFAULT_BUF_SIZE,rte_socket_id());
    if(!mp) rte_exit(EXIT_FAILURE,"mbuf pool\n");
    rte_eth_conf conf{}; conf.rxmode.mq_mode=RTE_ETH_MQ_RX_NONE;
    if(rte_eth_dev_configure(0,1,0,&conf)<0) rte_exit(EXIT_FAILURE,"configure\n");
    if(rte_eth_rx_queue_setup(0,0,1024,rte_eth_dev_socket_id(0),NULL,mp)<0) rte_exit(EXIT_FAILURE,"rxq\n");
    if(rte_eth_dev_start(0)<0) rte_exit(EXIT_FAILURE,"start\n");
    rte_delay_ms(2000);
    { rte_eth_link lk{}; (void)rte_eth_link_get_nowait(0,&lk);
      printf("LX link=%u speed=%u target=%u nopf=%d pktpf=%d\n",(unsigned)lk.link_status,(unsigned)lk.link_speed,g_target,g_nopf,g_pktpf); fflush(stdout); }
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
            uint8_t* d=rte_pktmbuf_mtod(mb[i],uint8_t*); uint16_t len=mb[i]->data_len;
            if(g_pktpf==1){ for(int o=0;o<(int)len;o+=64) __builtin_prefetch(d+o,0,0); }
            else if(g_pktpf==2 && i+1<nb){ uint8_t* nd=rte_pktmbuf_mtod(mb[i+1],uint8_t*); uint16_t nl=mb[i+1]->data_len; for(int o=0;o<(int)nl;o+=64) __builtin_prefetch(nd+o,0,0); }
            else if(i+1<nb) rte_prefetch0(rte_pktmbuf_mtod(mb[i+1],void*));
            if(len<42) continue;
            int udpo;
            if(g_fastgate){
                uint32_t w; memcpy(&w,d+12,4);
                if(w==0x00450008u && d[23]==17){ udpo=34; }   // Eth/IPv4/ihl=5/UDP 快路
                else {
                    if(d[12]!=0x08||d[13]!=0x00) continue;
                    int ihl=(d[14]&0x0f)*4; if(ihl<20) continue;
                    if(d[14+9]!=17) continue;
                    udpo=14+ihl; if((int)len<udpo+8) continue;
                }
            } else {
                if(d[12]!=0x08||d[13]!=0x00) continue;
                int ihl=(d[14]&0x0f)*4; if(ihl<20) continue;
                udpo=14+ihl; if((int)len<udpo+8) continue;
                if(d[14+9]!=17) continue;
            }
            const uint8_t* mirp=d+udpo+8; int ml=(int)len-udpo-8;
            if(ml<24) continue;
            uint64_t r;
            if(g_nopf==4) r=0;
            else if(g_nopf==3) r=parse_payload_head(mirp,(uint32_t)ml);
            else if(g_nopf==2) r=parse_payload_walk(mirp,(uint32_t)ml);
            else if(!g_target) r=parse_payload_all(mirp,(uint32_t)ml);
            else if(g_nopf) r=parse_payload_scan_np(mirp,(uint32_t)ml);
            else r=parse_payload_scan_pf(mirp,(uint32_t)ml);
            g_sink^=r; bytes+=ml; ++npkt;
        }
        uint64_t c1=rte_rdtsc_precise(); cyc+=c1-c0;
        for(uint16_t i=0;i<nb;i++) rte_pktmbuf_free(mb[i]);
    }
    if(!npkt){ printf("no packet parsed\n"); return 1; }
    double cpb=(double)cyc/(double)bytes, cpp=(double)cyc/(double)npkt;
    printf("target=%u nopf=%d fg=%d pkts=%llu bytes=%llu cyc/B=%.4f cyc/pkg=%.2f pps=%.0f\n",
        g_target,g_nopf,g_fastgate,(unsigned long long)npkt,(unsigned long long)bytes,cpb,cpp,(double)hz/cpp);
    return 0;
}
