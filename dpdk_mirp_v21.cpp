// dpdk_mirp_v13.cpp —— 单核版：收包核内联交易，t6 = rx_burst 返回 → 订单
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <vector>
#include <algorithm>
#include <atomic>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_mempool.h>
#include <rte_cycles.h>
#include <rte_launch.h>
#include <rte_prefetch.h>
#include <rte_version.h>
#include "mirp.h"
#include "market2.h"
#include "trade_hook4.h"

#define POOL_N 16384
#define RING   1024
#define BURST  32
#define QN     65536
#define MAXLAT 4000000

using namespace smdp;
static struct rte_mempool *g_mp;
static MarketStore  g_ka_store;
static MarketVisitor g_ka_mv(g_ka_store);
static uint8_t  g_ka_buf[2048];
static uint32_t g_ka_len = 0;
static unsigned long long g_sv=0,g_sd=0,g_st=0,g_sf=0,g_sn=0;

template<class T,size_t N>
struct SPSC {
    static_assert((N & (N-1))==0,"N 必须 2 的幂");
    alignas(64) std::atomic<size_t> head{0};
    alignas(64) std::atomic<size_t> tail{0};
    alignas(64) T buf[N];
    bool push(const T& v){
        size_t h=head.load(std::memory_order_relaxed);
        size_t t=tail.load(std::memory_order_acquire);
        if(((h-t)&(N-1))==N-1) return false;
        buf[h]=v;
        head.store((h+1)&(N-1),std::memory_order_release);
        return true;
    }
    size_t push_bulk(const T* v,size_t n){
        size_t h=head.load(std::memory_order_relaxed);
        size_t t=tail.load(std::memory_order_acquire);
        size_t space=(N-1)-((h-t)&(N-1));
        if(n>space) n=space;
        for(size_t i=0;i<n;i++) buf[(h+i)&(N-1)]=v[i];
        if(n) head.store((h+n)&(N-1),std::memory_order_release);
        return n;
    }
    bool pop(T& v){
        size_t t=tail.load(std::memory_order_relaxed);
        if(t==head.load(std::memory_order_acquire)) return false;
        v=buf[t];
        tail.store((t+1)&(N-1),std::memory_order_release);
        return true;
    }
};

struct Tick { int64_t ino; double bid, ask; uint64_t t_prod; };

static SPSC<Tick,QN> g_q;               // 仅 SYNTH 用
static uint64_t* g_lat=nullptr; static size_t g_nlat=0;
static std::atomic<bool> g_stop{false}, g_record{true};
static uint64_t g_consumed=0, g_dropped=0;

static int consumer_main(void*){        // SYNTH 专用：只计数
    Tick t;
    while(!g_stop.load(std::memory_order_relaxed)){
        while(g_q.pop(t)) g_consumed++;
    }
    while(g_q.pop(t)) g_consumed++;
    return 0;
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

static inline bool ValidMirp(const uint8_t* m,uint32_t mlen,MirpHeader& h){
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

static void fill_sample(uint8_t* buf){
    const char* hex="0101100002000000E903000002000000778B0D4FB42D000003000200000401100600313002000200";
    for(int i=0;i<40;i++){ unsigned v; sscanf(hex+2*i,"%2x",&v); buf[i]=(uint8_t)v; }
}

static void run_synth(MarketVisitor& mv,double k){
    const int M=2000000;
    static uint8_t buf[64]; fill_sample(buf);
    MirpHeader h; Tick t{}; t.ino=0; t.bid=t.ask=0; t.t_prod=0;
    g_record.store(false);
    {   size_t done=0; int spin=0;
        uint64_t a=rte_rdtsc_precise();
        for(int i=0;i<M;i++){
            if(ValidMirp(buf,40,h)) IterateDomainsT(buf+24,h.Length,mv);
            t.t_prod=rte_rdtsc_precise();
            spin=0; while(!g_q.push(t)){ if(++spin>100000000) break; }
            done++;
        }
        uint64_t b=rte_rdtsc_precise();
        printf("SYNTH 单条 push : %.1f ns/msg, %.2f Mpps\n",(double)(b-a)/done*k, done*1000.0/((b-a)*k));
    }
    g_record.store(true);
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

    /* ---- 打印 i210 MAC + 发一帧 dummy 让交换机学习，便于单播不泛洪 ---- */
    {
        struct rte_ether_addr mac;
        rte_eth_macaddr_get(0, &mac);
        printf("[mac] i210 MAC = %02x:%02x:%02x:%02x:%02x:%02x\n",
               mac.addr_bytes[0], mac.addr_bytes[1], mac.addr_bytes[2],
               mac.addr_bytes[3], mac.addr_bytes[4], mac.addr_bytes[5]);
        struct rte_mbuf *dm = rte_pktmbuf_alloc(g_mp);
        if (dm) {
            uint8_t *p = rte_pktmbuf_mtod(dm, uint8_t *);
            uint16_t n = 60;
            memset(p, 0, n);
            memset(p, 0xff, 6);
            rte_ether_addr_copy(&mac, (struct rte_ether_addr *)(p + 6));
            p[12] = 0x88; p[13] = 0xb5;
            dm->data_len = n; dm->pkt_len = n;
            if (rte_eth_tx_burst(0, 0, &dm, 1) == 0)
                rte_pktmbuf_free(dm);
        }
        fflush(stdout);
    }

    MarketStore store; MarketVisitor mv(store);
    for(int i=0;i<1000;i++){auto&s=store.Get(i);s.info.CodecPrice=18000.0;s.info.PriceTick=5.0;}
    g_lat=(uint64_t*)malloc(sizeof(uint64_t)*MAXLAT);

    uint64_t hz=rte_get_tsc_hz(); double k=1e9/(double)hz;
    uint64_t cal=0; const int CAL_N=200000;
    for(int i=0;i<CAL_N;i++){uint64_t a=rte_rdtsc_precise();uint64_t b=rte_rdtsc_precise();cal+=(b-a);}
    double ov=(double)cal/CAL_N*k;
    printf("single-core: rx+decode+trade 同核；rdtsc 对开销=%.2f ns\n",ov);

    if(getenv("SYNTH")){
        unsigned lc_main=rte_lcore_id();
        unsigned lc_cons=rte_get_next_lcore(lc_main,1,0);
        if(rte_eal_remote_launch(consumer_main,nullptr,lc_cons)!=0){printf("launch fail\n");return -1;}
        rte_delay_ms(100);
        printf("=== SYNTH 合成流水线（不经网卡）===\n");
        run_synth(mv,k);
        g_stop.store(true); rte_eal_wait_lcore(lc_cons);
        printf("消费 %llu 条\n",(unsigned long long)g_consumed);
        return 0;
    }

    std::vector<uint64_t> seg; seg.reserve(need/8+32);
    uint64_t pkts=0,total_enq=0; int64_t topic=-1;
    const uint16_t kHdr=14+20+8;
    double t0=(double)rte_rdtsc_precise()/hz, t_end=t0+120.0;
    printf("等待 MIRP 流量...\n");

    for(;;){
        struct rte_mbuf*mb[BURST];
        uint16_t nb=rte_eth_rx_burst(0,0,mb,BURST);

        /* ---- 每 60s 发一帧 dummy 保活，防交换机 MAC 表老化导致单播又泛洪 ---- */
        {
            static uint64_t t_ka = 0;
            uint64_t now = rte_rdtsc_precise();
            if (t_ka == 0) t_ka = now;
            else if (now - t_ka >= (uint64_t)hz * 60) {
                t_ka = now;
                struct rte_mbuf *km = rte_pktmbuf_alloc(g_mp);
                if (km) {
                    uint8_t *p2 = rte_pktmbuf_mtod(km, uint8_t *);
                    uint16_t n2 = 60;
                    memset(p2, 0, n2);
                    memset(p2, 0xff, 6);
                    struct rte_ether_addr m2;
                    rte_eth_macaddr_get(0, &m2);
                    rte_ether_addr_copy(&m2, (struct rte_ether_addr *)(p2 + 6));
                    p2[12] = 0x88; p2[13] = 0xb5;
                    km->data_len = n2; km->pkt_len = n2;
                    if (rte_eth_tx_burst(0, 0, &km, 1) == 0)
                        rte_pktmbuf_free(km);
                }
            }
        }

        { static unsigned long long total_rx=0; total_rx+=nb;
          static double tlast=0; double nw=(double)rte_rdtsc_precise()/hz;
          if(nw-tlast>=1.0){ struct rte_eth_stats st; rte_eth_stats_get(0,&st);
            printf("[mon] t=%.0fs 收=%llu 解出=%llu 入队=%llu 丢弃=%llu | nic rx=%llu miss=%llu err=%llu\n",
                nw-t0,(unsigned long long)total_rx,(unsigned long long)pkts,
                (unsigned long long)total_enq,(unsigned long long)g_dropped,
                (unsigned long long)st.ipackets,(unsigned long long)st.imissed,(unsigned long long)st.ierrors);
            tlast=nw; } }
        if(nb==0){ if(g_ka_len){ IterateDomainsT(g_ka_buf,g_ka_len,g_ka_mv); g_ka_mv.ClearTouched(); } if((double)rte_rdtsc_precise()/hz>t_end) break; continue; }

        uint64_t t_rx=rte_rdtsc_precise();
        const bool big=(nb>=8);
        for(uint16_t i=0;i<nb;i++){
            if(i+1<nb) rte_prefetch0(rte_pktmbuf_mtod(mb[i+1],void*));
            uint8_t*d=rte_pktmbuf_mtod(mb[i],uint8_t*); uint16_t len=mb[i]->data_len;
            if(len>kHdr){
                const uint8_t* mirp=d+kHdr; uint16_t mlen=len-kHdr;
                uint64_t _p0=rte_rdtsc();
                MirpHeader h;
                if(ValidMirp(mirp,mlen,h)){
                    uint64_t _p1=rte_rdtsc(); g_sv+=_p1-_p0;
                    if(topic<0){ topic=h.TopicID; printf("[first] topic=%d Length=%u\n",(int)h.TopicID,(unsigned)h.Length); }
                    IterateDomainsT(mirp+24,h.Length,mv);
                    if (g_ka_len==0 && (uint32_t)h.Length <= sizeof(g_ka_buf)) { std::memcpy(g_ka_buf, mirp+24, h.Length); g_ka_len = h.Length; }
                    uint64_t _p2=rte_rdtsc(); g_sd+=_p2-_p1;
                    ++pkts;
                    for(int64_t ino : mv.Touched()){
                        auto& st=store.Get(ino);
                        Tick t;
                        t.ino=ino;
                        t.bid=st.book.Bid[0].Price;
                        t.ask=st.book.Ask[0].Price;
                        t.t_prod=t_rx;            // 起点：rx_burst 返回
                        trade_on_tick(t);         // 同核内联，不入队
                        ++total_enq;
                    }
                    { uint64_t _p3=rte_rdtsc(); g_st+=_p3-_p2; ++g_sn; }
                    mv.ClearTouched();
                }
            }
            if(!big){ uint64_t _pf=rte_rdtsc(); rte_pktmbuf_free(mb[i]); g_sf+=rte_rdtsc()-_pf; }
        }
        if(big){
#if defined(RTE_VERSION) && RTE_VERSION >= RTE_VERSION_NUM(19,11,0,0)
            rte_pktmbuf_free_bulk(mb,nb);
#else
            for(uint16_t i=0;i<nb;i++) rte_pktmbuf_free(mb[i]);
#endif
        }
        uint64_t t_done=rte_rdtsc_precise();
        seg.push_back((t_done-t_rx)/nb);
        if(pkts>=(uint64_t)need) break;
    }

    printf("\n=== 结果 ===\n");
    printf("解出 %llu, 入队 %llu, 丢弃 %llu, topic=%lld\n",
           (unsigned long long)pkts,(unsigned long long)total_enq,(unsigned long long)g_dropped,(long long)topic);
    if(!seg.empty()){
        std::sort(seg.begin(),seg.end());
        printf("口径B 处理段(单核,含交易,不含收包): p50=%.1f p99=%.1f ns/包\n",
               pctp(seg.data(),seg.size(),50,k), pctp(seg.data(),seg.size(),99,k));
        if(g_sn){ double kk=1e9/(double)rte_get_tsc_hz(); printf("分段(平均ns/tick): valid=%.1f 解码+快照=%.1f 决策=%.1f free=%.1f n=%llu\n", (double)g_sv/g_sn*kk,(double)g_sd/g_sn*kk,(double)g_st/g_sn*kk,(double)g_sf/g_sn*kk,(unsigned long long)g_sn); }
    }
    return 0;
}
