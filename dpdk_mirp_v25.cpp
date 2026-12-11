// dpdk_mirp_v13.cpp —— 单核版：收包核内联交易，t6 = rx_burst 返回 → 订单
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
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
#include "benchmark/wire_frame.h"
#include "trade.h"
#include "trade_hook4.h"

#define POOL_N 16384
#define RING   1024
#define BURST  32
#define QN     65536
#define MAXLAT 4000000

using namespace smdp;

struct WireOrder { uint64_t Ref; int64_t Ino; int64_t Px; int32_t Vol; uint8_t Side; uint8_t TIF; uint16_t Pad; };
static_assert(sizeof(WireOrder)==32,"WireOrder 32B");
struct Order { uint64_t ref=0; int64_t ino=0; double px=0; int64_t vol=0; uint8_t side=0; };
alignas(64) static uint8_t g_wtmpl[256]; static uint16_t g_wtlen=0;
static uint8_t g_wbody[sizeof(smdp::MirpHeader)+512];
static uint8_t g_wsrc[6]={0}, g_wdst[6]={0xff,0xff,0xff,0xff,0xff,0xff};
static const uint8_t g_SIP[4]={10,0,0,12}, g_DIP[4]={239,0,0,1};
static uint64_t g_wref=0;
static inline uint16_t build_order_frame_fast(uint8_t*out,const Order&o){
    std::memcpy(out,g_wtmpl,66);
    WireOrder wo; wo.Ref=o.ref; wo.Ino=o.ino; wo.Px=(int64_t)(o.px*10000.0+0.5); wo.Vol=(int32_t)o.vol; wo.Side=o.side; wo.TIF='0'; wo.Pad=0;
    std::memcpy(out+66,&wo,sizeof wo); return g_wtlen;
}
static inline uint16_t build_order_frame(uint8_t*out,uint8_t*body,const uint8_t dmac[6],const uint8_t smac[6],const uint8_t sip[4],const uint8_t dip[4],uint32_t pktno,const Order&o){
    WireOrder wo; wo.Ref=o.ref; wo.Ino=o.ino; wo.Px=(int64_t)(o.px*10000.0+0.5); wo.Vol=(int32_t)o.vol; wo.Side=o.side; wo.TIF='0'; wo.Pad=0;
    std::memcpy(body+sizeof(smdp::MirpHeader),&wo,sizeof wo);
    smdp::MirpHeader mh{}; mh.Flag=0x01; mh.TypeID=0x02; mh.Length=(uint16_t)sizeof wo; mh.PacketNo=pktno; mh.TopicID=1001;
    std::memcpy(body,&mh,sizeof mh);
    return (uint16_t)wire::BuildUdpFrame(out,body,sizeof(smdp::MirpHeader)+sizeof wo,dmac,smac,sip,dip,40000,1001,0);
}
static struct rte_mempool *g_mp;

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
static int64_t g_target=41;
static uint32_t g_e2e[MAXLAT]; static size_t g_ne2e=0;
static uint32_t g_sw[MAXLAT]; static size_t g_nsw=0;
__attribute__((destructor)) static void sw_dump(){ if(g_nsw){ std::sort(g_sw,g_sw+g_nsw); uint64_t sm=0; for(size_t z=0;z<g_nsw;z++) sm+=g_sw[z]; printf("SW(rx_burst->tx) n=%zu mean=%.0f p50=%.0f p99=%.0f ns\n", g_nsw,(double)sm/g_nsw,(double)g_sw[g_nsw*50/100],(double)g_sw[g_nsw*99/100]); } }
__attribute__((destructor)) static void e2e_dump(){
    if(!g_ne2e){ printf("E2E(HW) n=0\n"); return; }
    std::sort(g_e2e,g_e2e+g_ne2e);
    uint64_t sm=0; for(size_t z=0;z<g_ne2e;z++) sm+=g_e2e[z];
    printf("E2E(HW) n=%zu mean=%.0f p50=%.0f p90=%.0f p99=%.0f max=%.0f ns\n",
        g_ne2e,(double)sm/g_ne2e,(double)g_e2e[g_ne2e*50/100],
        (double)g_e2e[g_ne2e*90/100],(double)g_e2e[g_ne2e*99/100],(double)g_e2e[g_ne2e-1]);
}
static std::atomic<bool> g_stop{false}, g_record{true};
static uint64_t g_consumed=0, g_dropped=0;

static int consumer_main(void*){        // SYNTH 专用：只计数
    Tick t;
    while(!g_stop.load(std::memory_order_relaxed)){
        while(g_q.pop(t)) g_consumed++;
    }
    while(g_q.pop(t)) g_consumed++;
    if(g_ne2e){
        std::sort(g_e2e,g_e2e+g_ne2e);
        uint64_t sum=0; for(size_t z=0;z<g_ne2e;z++) sum+=g_e2e[z];
        printf("E2E(HW) n=%zu mean=%.0f p50=%.0f p90=%.0f p99=%.0f max=%.0f ns\n",
            g_ne2e,(double)sum/g_ne2e,
            (double)g_e2e[g_ne2e*50/100],(double)g_e2e[g_ne2e*90/100],
            (double)g_e2e[g_ne2e*99/100],(double)g_e2e[g_ne2e-1]);
    }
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
    { struct rte_ether_addr _ea; rte_eth_macaddr_get(0,&_ea); std::memcpy(g_wsrc,_ea.addr_bytes,6); }
    g_wtlen=build_order_frame(g_wtmpl,g_wbody,g_wdst,g_wsrc,g_SIP,g_DIP,0,Order{});
    printf("[wireorder] g_wtlen=%u (expect 98)\n",(unsigned)g_wtlen);
    { const char* te=getenv("TARGET"); if(te) g_target=strtoll(te,0,10); }
    { int tr=rte_eth_timesync_enable(0); printf("[ts] timesync_enable=%d target=%lld\n",tr,(long long)g_target); }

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
        if(nb==0){ if((double)rte_rdtsc_precise()/hz>t_end) break; continue; }

        uint64_t t_rx=rte_rdtsc_precise();
        const bool big=(nb>=8);
        for(uint16_t i=0;i<nb;i++){
            if(i+1<nb) rte_prefetch0(rte_pktmbuf_mtod(mb[i+1],void*));
            uint8_t*d=rte_pktmbuf_mtod(mb[i],uint8_t*); uint16_t len=mb[i]->data_len;
            { static int _np=0; if(_np++<10) printf("TSIP ts=%u pkt_len=%u\n", mb[i]->hash.rss, len); }
            if(len>kHdr){
                const uint8_t* mirp=d+kHdr; uint16_t mlen=len-kHdr;
                MirpHeader h;
                if(ValidMirp(mirp,mlen,h)){
                    if(topic<0){ topic=h.TopicID; printf("[first] topic=%d Length=%u\n",(int)h.TopicID,(unsigned)h.Length); }
                    IterateDomainsT(mirp+24,h.Length,mv);
                    ++pkts;
                    for(int64_t ino : mv.Touched()){
                        auto& st=store.Get(ino);
                        Tick t;
                        t.ino=ino;
                        t.bid=st.book.Bid[0].Price;
                        t.ask=st.book.Ask[0].Price;
                        t.t_prod=t_rx;            // 起点：rx_burst 返回
                        trade_on_tick(t);
                        if(g_target<0 || ino==g_target){
                            uint32_t rx_lo = mb[i]->hash.rss;
                            { static int _en=0; if(_en++<5) printf("[e2e in] ino=%lld rx_lo=%u\n",(long long)ino,(unsigned)rx_lo); }      /* Tp 低32位 ns */
                            struct rte_mbuf *om = rte_pktmbuf_alloc(g_mp);
                            if(om){
                                uint8_t *p3=rte_pktmbuf_mtod(om,uint8_t*);
                                Order _o; _o.ref=++g_wref; _o.ino=(int64_t)g_target;
                                _o.px=(t.ask>0? t.ask : (t.bid>0? t.bid : 100.0)); _o.vol=1; _o.side=0;
                                int _ol=build_order_frame_fast(p3,_o);
                                om->data_len=_ol; om->pkt_len=_ol;
                                om->ol_flags |= RTE_MBUF_F_TX_IEEE1588_TMST;
                                { int _tr=rte_eth_tx_burst(0,0,&om,1); if(_tr==0) rte_pktmbuf_free(om); { uint64_t _tt=rte_rdtsc(); if(g_nsw<MAXLAT) g_sw[g_nsw++]=(uint32_t)((double)(_tt-t_rx)*k); } { static int _tc=0; if(_tc++<5) printf("[tx] ret=%d\n",_tr);} }
                                struct timespec tt={0}; int sp=0;
                                while(rte_eth_timesync_read_tx_timestamp(0,&tt)!=0 && ++sp<200000){}
                                uint64_t tx_ns=(uint64_t)tt.tv_sec*1000000000ull+(uint64_t)tt.tv_nsec;
                                if(tx_ns && g_ne2e<MAXLAT)
                                    g_e2e[g_ne2e++]=(uint32_t)((uint32_t)tx_ns-(uint32_t)rx_lo); { static int _rc=0; if(_rc++<5) printf("[e2e rec] tx_ns=%llu rx_lo=%u\n",(unsigned long long)tx_ns,(unsigned)rx_lo); }
                            }
                        }         // 同核内联，不入队
                        ++total_enq;
                    }
                    mv.ClearTouched();
                }
            }
            if(!big) rte_pktmbuf_free(mb[i]);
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
    }
    return 0;
}
