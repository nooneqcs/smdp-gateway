#include <cstdio>
#include <cstring>
#include <cstdint>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_ether.h>
#include <rte_mbuf.h>
#include <rte_mempool.h>
#include <rte_cycles.h>
#include "mirp.h"
#include "wire_frame.h"
using namespace smdp;
static struct rte_mempool* g_mp;
int main(int argc,char**argv){
    setvbuf(stdout,NULL,_IONBF,0);
    if(rte_eal_init(argc,argv)<0) return -1;
    g_mp=rte_pktmbuf_pool_create("p",8192,256,0,RTE_MBUF_DEFAULT_BUF_SIZE,rte_socket_id());
    struct rte_eth_conf cfg; memset(&cfg,0,sizeof cfg); cfg.lpbk_mode=1;
    int r=rte_eth_dev_configure(0,1,1,&cfg); printf("configure=%d lpbk_set=1\n",r); if(r<0)return -1;
    struct rte_eth_dev_info di{}; rte_eth_dev_info_get(0,&di);
    printf("dev=%s dev_capa=0x%llx lpbk_capa=%d\n", di.driver_name,
           (unsigned long long)di.dev_capa, !!(di.dev_capa & RTE_ETH_DEV_CAPA_RXQ_SHARE));
    if(rte_eth_rx_queue_setup(0,0,1024,rte_eth_dev_socket_id(0),NULL,g_mp)<0)return -1;
    if(rte_eth_tx_queue_setup(0,0,1024,rte_eth_dev_socket_id(0),NULL)<0)return -1;
    if(rte_eth_dev_start(0)<0)return -1;
    rte_eth_promiscuous_enable(0); rte_eth_dev_set_link_up(0); rte_delay_ms(1500);
    struct rte_eth_link lk{}; if(rte_eth_link_get_nowait(0,&lk)<0){} printf("link status=%u speed=%u\n",lk.link_status,lk.link_speed);
    uint8_t smac[6]={0}, dmac[6]={0xff,0xff,0xff,0xff,0xff,0xff};
    struct rte_ether_addr ea; rte_eth_macaddr_get(0,&ea); memcpy(smac,ea.addr_bytes,6);
    static const uint8_t SIP[4]={10,0,0,12},DIP[4]={239,0,0,1};
    uint8_t body[sizeof(smdp::MirpHeader)+128]; memset(body,0,sizeof body);
    smdp::MirpHeader mh{}; mh.Flag=1; mh.TypeID=1; mh.Length=84; mh.PacketNo=1; mh.TopicID=1001; memcpy(body,&mh,sizeof mh);
    uint8_t frame[256];
    uint16_t fl=(uint16_t)wire::BuildUdpFrame(frame,body,sizeof(smdp::MirpHeader)+84,dmac,smac,SIP,DIP,40000,1001,0);
    struct rte_eth_stats s0{},s1{};
    rte_eth_stats_get(0,&s0);
    struct rte_mbuf* mb[32];
    for(int i=0;i<32;i++){ struct rte_mbuf*m=rte_pktmbuf_alloc(g_mp); uint8_t*p=rte_pktmbuf_mtod(m,uint8_t*);
        memcpy(p,frame,fl); m->data_len=fl; m->pkt_len=fl; mb[i]=m; }
    uint16_t tx=rte_eth_tx_burst(0,0,mb,32);
    printf("tx accepted=%u\n",tx);
    uint32_t got=0; int firstlen=-1;
    for(int it=0; it<200; ++it){
        struct rte_mbuf* rb[32]; uint16_t n=rte_eth_rx_burst(0,0,rb,32);
        for(uint16_t i=0;i<n;i++){ if(firstlen<0) firstlen=rb[i]->data_len; rte_pktmbuf_free(rb[i]); }
        got+=n; if(got>0) break; rte_delay_ms(1);
    }
    rte_eth_stats_get(0,&s1);
    printf("rx got=%u first_len=%d | stats ipackets=%llu opackets=%llu imissed=%llu\n",
           got, firstlen, (unsigned long long)s1.ipackets, (unsigned long long)s1.opackets, (unsigned long long)s1.imissed);
    return 0;
}
