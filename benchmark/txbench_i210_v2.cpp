#include <cstdio>
#include <cstring>
#include <cstdint>
#include <vector>
#include <algorithm>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_mbuf.h>
#include <rte_mempool.h>
#include <rte_cycles.h>
#include "mirp.h"
#include "wire_frame.h"
#define POOL_N 32768
#define RING   2048
#define BURST  32
using namespace smdp;
static struct rte_mempool* g_mp;
static int port_init(uint16_t p){
    struct rte_eth_conf cfg; memset(&cfg,0,sizeof cfg);
    if(getenv("LOOPBACK")) cfg.lpbk_mode=1;
    if(rte_eth_dev_configure(p,1,1,&cfg)<0) return -1;
    if(rte_eth_rx_queue_setup(p,0,RING,rte_eth_dev_socket_id(p),NULL,g_mp)<0) return -1;
    if(rte_eth_tx_queue_setup(p,0,RING,rte_eth_dev_socket_id(p),NULL)<0) return -1;
    if(rte_eth_dev_start(p)<0) return -1;
    rte_eth_promiscuous_enable(p);
    return 0;
}
static double P(std::vector<uint64_t>&v,double pc,double k){
    if(v.empty()) return 0; std::sort(v.begin(),v.end());
    size_t i=(size_t)((double)v.size()*pc/100.0); if(i>=v.size())i=v.size()-1;
    return (double)v[i]*k;
}
int main(int argc,char**argv){
    setvbuf(stdout,NULL,_IONBF,0);
    int eal=rte_eal_init(argc,argv); if(eal<0) return -1;
    long N=200000; for(int i=eal;i<argc;i++){ if(argv[i][0]>='0'&&argv[i][0]<='9'){N=atol(argv[i]);break;} }
    g_mp=rte_pktmbuf_pool_create("p",POOL_N,256,0,RTE_MBUF_DEFAULT_BUF_SIZE,rte_socket_id());
    if(!g_mp){printf("pool fail\n");return -1;}
    if(port_init(0)!=0){printf("port_init fail\n");return -1;}
    rte_eth_dev_set_link_up(0);
    struct rte_eth_link lk{};
    for(int w=0; w<20; ++w){ rte_eth_link_get_nowait(0,&lk); if(lk.link_status) break; rte_delay_ms(500); }
    printf("link: status=%u speed=%u duplex=%u  (LOOPBACK=%d)\n",
           lk.link_status, lk.link_speed, lk.link_duplex, getenv("LOOPBACK")?1:0);

    uint8_t smac[6]={0}, dmac[6]={0xff,0xff,0xff,0xff,0xff,0xff};
    { struct rte_ether_addr ea; rte_eth_macaddr_get(0,&ea); memcpy(smac,ea.addr_bytes,6); }
    static const uint8_t SIP[4]={10,0,0,12}, DIP[4]={239,0,0,1};
    uint8_t body[sizeof(smdp::MirpHeader)+128]; memset(body,0,sizeof body);
    smdp::MirpHeader mh{}; mh.Flag=0x01; mh.TypeID=0x02; mh.Length=84; mh.PacketNo=1; mh.TopicID=1001;
    memcpy(body,&mh,sizeof mh);
    uint8_t frame[256];
    uint16_t flen=(uint16_t)wire::BuildUdpFrame(frame,body,sizeof(smdp::MirpHeader)+84,dmac,smac,SIP,DIP,40000,1001,0);
    printf("frame=%u bytes\n", flen);

    uint64_t hz=rte_get_tsc_hz(); double k=1e9/(double)hz;
    uint64_t cal=0; for(int i=0;i<200000;i++){uint64_t a=rte_rdtsc_precise(),b=rte_rdtsc_precise();cal+=(b-a);}
    printf("rdtsc pair=%.2f ns\n",(double)cal/200000*k);

    std::vector<uint64_t> seg; seg.reserve(N);
    struct rte_mbuf* mb[BURST];
    uint64_t full=0, shortc=0, empty=0;
    for(long it=0; it<N; ++it){
        int n=0;
        while(n<BURST){ struct rte_mbuf*m=rte_pktmbuf_alloc(g_mp);
            if(!m) break; uint8_t*p=rte_pktmbuf_mtod(m,uint8_t*); memcpy(p,frame,flen);
            m->data_len=flen; m->pkt_len=flen; mb[n++]=m; }
        if(n==0){ ++empty; rte_delay_ms(0); continue; }
        uint64_t t0=rte_rdtsc_precise();
        uint16_t s=rte_eth_tx_burst(0,0,mb,(uint16_t)n);
        uint64_t t1=rte_rdtsc_precise();
        if(s==n && n==BURST){ seg.push_back(t1-t0); ++full; }
        else { ++shortc; int idx=s; int spin=0;
            while(idx<n && spin<200){ uint16_t q=rte_eth_tx_burst(0,0,&mb[idx],(uint16_t)(n-idx)); if(!q)break; idx+=q; ++spin; }
            for(int j=idx;j<n;j++) rte_pktmbuf_free(mb[j]); }
    }
    printf("iters=%zu full=%llu short=%llu empty=%llu\n",seg.size(),(unsigned long long)full,(unsigned long long)shortc,(unsigned long long)empty);
    printf("[X-i210] full tx_burst/%d p50=%.1f p99=%.1f ns  => 单包 %.1f / %.1f ns\n",
           BURST, P(seg,50,k), P(seg,99,k), P(seg,50,k)/BURST, P(seg,99,k)/BURST);
    return 0;
}
