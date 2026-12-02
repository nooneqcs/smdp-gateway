#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <atomic>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include <rte_lcore.h>
#include "mirp.h"
#include "decode.h"
#include "delta.h"
#include "feed_assembler.h"
#include "orderbook.h"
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
static constexpr uint32_t QCAP = 1u<<16;
struct EvQ {
    BookEvent buf[QCAP];
    alignas(64) std::atomic<uint32_t> head{0};
    alignas(64) std::atomic<uint32_t> tail{0};
    inline bool push(const BookEvent& e){
        uint32_t h=head.load(std::memory_order_relaxed);
        if(h-tail.load(std::memory_order_acquire)>=QCAP) return false;
        buf[h&(QCAP-1)]=e; head.store(h+1,std::memory_order_release); return true;
    }
    inline bool pop(BookEvent& e){
        uint32_t t=tail.load(std::memory_order_relaxed);
        if(t==head.load(std::memory_order_acquire)) return false;
        e=buf[t&(QCAP-1)]; tail.store(t+1,std::memory_order_release); return true;
    }
    inline uint32_t size() const { return head.load(std::memory_order_acquire)-tail.load(std::memory_order_acquire); }
};
static EvQ g_q;
static volatile int g_stop=0;
static volatile uint64_t g_latsum=0,g_latmax=0,g_ticks=0,g_evn=0,g_appc=0,g_stalls=0;

static int book_lcore(void*){
    OrderBook ob; ob.SetCodec(0.0,1.0);
    BookEvent e; uint64_t lat=0,lmax=0,ticks=0,evn=0,app=0;
    for(;;){
        if(!g_q.pop(e)){
            if(g_stop && g_q.size()==0) break;
            rte_pause(); continue;
        }
        if(e.side==2){                              // tick 结束标记，off 存 tsc 低 32 位
            uint32_t now=(uint32_t)rte_rdtsc();
            uint32_t d=now-(uint32_t)e.off;
            lat+=d; if(d>lmax) lmax=d; ++ticks;
            ob.Publish();                           // 或按需读档位
            continue;
        }
        uint64_t a=rte_rdtsc();
        ob.ApplyEvent(e.side,e.op,e.off,e.vol);
        app+=rte_rdtsc()-a; ++evn;
    }
    g_latsum=lat; g_latmax=lmax; g_ticks=ticks; g_evn=evn; g_appc=app;
    return 0;
}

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
    unsigned wl=RTE_MAX_LCORE; unsigned lc;
    RTE_LCORE_FOREACH_WORKER(lc){ wl=lc; break; }
    if(wl==RTE_MAX_LCORE) rte_exit(EXIT_FAILURE,"need 2 lcores: -l 2,3\n");
    rte_eal_remote_launch(book_lcore,NULL,wl);

    const uint64_t hz=rte_get_tsc_hz();
    FeedAssembler fa; fa.set_topic(1000);
    uint64_t cyc=0,bytes=0,npkt=0,pushes=0;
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
            fa.push_parsed(mh,d+u+8,(uint32_t)ml,[&](const uint8_t* pkt,uint32_t alen,bool end,int64_t){
                const uint8_t* p=pkt+sizeof(MirpHeader); const uint8_t* e=p+alen-sizeof(MirpHeader);
                bool cur=false;
                while(p+4<=e){
                    uint16_t fid; int16_t fs; memcpy(&fid,p,2); memcpy(&fs,p+2,2);
                    if(fs<=0) break;
                    const uint8_t* b=p+4; p=b+fs; if(p>e) break;
                    if(fid==0x0003){ const uint8_t* q=b; int64_t ino=rdv(q); cur=(ino==(int64_t)g_target); }
                    else if(cur && fid==0x1001){
                        PriceLevelDelta ev; DomainRef dr{(int16_t)fid,fs,b};
                        if(DecodePriceLevelDelta(dr,ev)>=0){
                            BookEvent be{(int32_t)ev.PriceOffset,(int32_t)ev.Volume,
                                         (int8_t)(ev.MDEntryType=='0'?0:1),
                                         (int8_t)(ev.EventType=='1'?1:(ev.EventType=='2'?2:3)),0};
                            while(!g_q.push(be)){ rte_pause(); ++g_stalls; }
                            ++pushes;
                        }
                    }
                }
                if(end){
                    BookEvent mk{0,0,2,0,0};
                    mk.off=(int32_t)(uint32_t)rte_rdtsc();
                    while(!g_q.push(mk)){ rte_pause(); ++g_stalls; }
                    ++pushes;
                }
            });
            bytes+=ml; ++npkt;
        }
        uint64_t c1=rte_rdtsc_precise(); cyc+=c1-c0;
        for(uint16_t i=0;i<nb;i++) rte_pktmbuf_free(mb[i]);
    }
    g_stop=1;
    rte_eal_wait_lcore(wl);
    if(!npkt){ printf("no packet parsed\n"); return 1; }
    printf("target=%u pkts=%llu bytes=%llu cyc/B=%.4f enq=%llu ticks=%llu ev=%llu stalls=%llu\n",
        g_target,(unsigned long long)npkt,(unsigned long long)bytes,
        (double)cyc/(double)bytes,(unsigned long long)pushes,
        (unsigned long long)g_ticks,(unsigned long long)g_evn,(unsigned long long)g_stalls);
    printf("lat_mean=%.1fns lat_max=%.1fns cyc/ev_apply=%.1f\n",
        g_ticks?(double)g_latsum/g_ticks/hz*1e9:0.0,
        (double)g_latmax/hz*1e9,
        g_evn?(double)g_appc/g_evn:0.0);
    return 0;
}
