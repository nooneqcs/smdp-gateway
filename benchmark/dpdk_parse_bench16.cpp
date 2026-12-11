#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include <rte_ring.h>
#include <rte_lcore.h>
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
static struct rte_ring* g_ring=NULL;
static volatile int g_stop=0;
static volatile uint64_t g_bytes=0,g_npkt=0,g_latsum=0,g_latmax=0,g_tfirst=0,g_tlast=0,g_sink=0;
static uint64_t g_hz=0;

static inline uint64_t parse_scan(const uint8_t* mirp,uint32_t ml){
    MirpHeader h; if(ParseMirpHeader(mirp,ml,h)!=0) return 0;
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

static int worker(void*){
    void* objs[32]; uint64_t lat=0,lm=0,by=0,np=0,sink=0;
    for(;;){
        unsigned n=rte_ring_mc_dequeue_burst(g_ring,objs,32,NULL);
        if(!n){ if(g_stop&&rte_ring_empty(g_ring)) break; rte_pause(); continue; }
        for(unsigned i=0;i<n;i++){
            struct rte_mbuf* m=(struct rte_mbuf*)objs[i];
            uint32_t d=(uint32_t)rte_rdtsc()-m->hash.rss; lat+=d; if(d>lm) lm=d;
            uint8_t* b=rte_pktmbuf_mtod(m,uint8_t*); uint16_t len=m->data_len;
            if(len>=42 && b[12]==0x08 && b[13]==0x00){
                int ihl=(b[14]&0x0f)*4;
                if(ihl>=20 && b[14+9]==17){ int u=14+ihl;
                    if((int)len>=u+8){ int ml=(int)len-u-8;
                        if(ml>=24){ sink^=parse_scan(b+u+8,(uint32_t)ml); by+=ml; np++; } } } }
            rte_pktmbuf_free(m);
        }
    }
    __atomic_fetch_add(&g_bytes,by,__ATOMIC_RELAXED);
    __atomic_fetch_add(&g_npkt,np,__ATOMIC_RELAXED);
    __atomic_fetch_add(&g_latsum,lat,__ATOMIC_RELAXED);
    __atomic_fetch_add(&g_sink,sink,__ATOMIC_RELAXED);
    uint64_t cur=__atomic_load_n(&g_latmax,__ATOMIC_RELAXED);
    while(lm>cur && !__atomic_compare_exchange_n(&g_latmax,&cur,lm,0,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){}
    return 0;
}

static int rx_lcore(void*){
    int got=0; uint64_t idle=0;
    for(;;){
        struct rte_mbuf* mb[32];
        uint16_t nb=rte_eth_rx_burst(0,0,mb,32);
        if(!nb){ if(got){ if(!idle) idle=rte_rdtsc(); else if(rte_rdtsc()-idle>g_hz) break; } continue; }
        idle=0; got=1;
        uint64_t t=rte_rdtsc();
        for(uint16_t i=0;i<nb;i++) mb[i]->hash.rss=(uint32_t)rte_rdtsc();
        if(!g_tfirst) g_tfirst=t;
        uint16_t en=rte_ring_sp_enqueue_burst(g_ring,(void**)mb,nb,NULL);
        if(en){ g_tlast=rte_rdtsc(); }
        for(uint16_t i=en;i<nb;i++) rte_pktmbuf_free(mb[i]);
    }
    g_stop=1;
    return 0;
}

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
    g_hz=rte_get_tsc_hz();
    g_ring=rte_ring_create("wq",8192,rte_socket_id(),RING_F_SP_ENQ);
    if(!g_ring) rte_exit(EXIT_FAILURE,"ring\n");
    unsigned nw=0, lc;
    RTE_LCORE_FOREACH_WORKER(lc){ if(nw>=2) break; rte_eal_remote_launch(worker,NULL,lc); nw++; }
    if(!nw) rte_exit(EXIT_FAILURE,"no worker lcore (need -l a-b with >=2 lcores)\n");
    rx_lcore(NULL);
    rte_eal_mp_wait_lcore();
    uint64_t np=g_npkt, by=g_bytes;
    if(!np){ printf("no packet parsed\n"); return 1; }
    double wall=(double)(g_tlast-g_tfirst)/g_hz;
    double latmean=(double)g_latsum/(double)np/g_hz*1e9;
    double latmax=(double)g_latmax/g_hz*1e9;
    printf("workers=%u target=%u pkts=%llu bytes=%llu pps=%.0f lat_mean=%.1fns lat_max=%.1fns\n",
        nw,g_target,(unsigned long long)np,(unsigned long long)by,(double)np/wall,latmean,latmax);
    return 0;
}
