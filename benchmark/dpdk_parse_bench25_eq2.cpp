#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>
#include <rte_cycles.h>
#include "mirp.h"
#ifndef PF
#define PF 256
#endif
#include "vint.h"
#include "fixed_ring.h"
#include "decode.h"
#include "delta.h"
#include "feed_assembler.h"
#include "orderbook.h"
#include "derived.h"
#include "strategy.h"
#include "trade.h"
static unsigned long long g_mism=0,g_rf=0,g_pf=0,g_rn=0,g_pn=0;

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
struct BookEvent { int32_t off; int32_t vol; int8_t side; int8_t op; int16_t pad; };
static uint32_t g_target=0; static int g_mode=0;
static uint8_t g_tgt_b0=0;

template<int MODE>
__attribute__((always_inline)) static inline int ScanOnce(const uint8_t* body,uint32_t blen,bool* found,BookEvent* evs,int cap){
    *found=false; int ne=0; bool hit=false;
    int dir=0; bool hp=false; int64_t prev=0;
    const uint8_t* p=body; const uint8_t* e=body+blen;
    while(p+4<=e){
        __builtin_prefetch(p+PF, 0, 1);
        uint32_t _w; memcpy(&_w,p,4);
        uint16_t fid=(uint16_t)_w; int16_t fs=(int16_t)(_w>>16);
        if(fs<=0) break;
        const uint8_t* b=p+4; p=b+fs; if(p>e) break;
        if(fid==0x0003){
            const uint8_t* q=b;
            if(MODE==0 && *q != g_tgt_b0){ hit=false; continue; }
            int64_t ino=rdv(q);
            if(MODE==5){
                if(!hp){ prev=ino; hp=true; }
                else if(dir==0){ dir=(ino>prev)?1:-1; prev=ino; }
            }
            if(ino==(int64_t)g_target){ hit=true; *found=true; }
            else{
                hit=false;
                if(MODE==5){
                    if(dir==1 && ino>(int64_t)g_target) break;
                    if(dir==-1 && ino<(int64_t)g_target) break;
                }
            }
            continue;
        }
        if(!hit) continue;
        if(fid==0x1001 && ne<cap){
            if(b+2>e) break;
            BookEvent be; be.side=(b[1]=='0')?0:1; be.op=(b[0]=='1')?1:((b[0]=='2')?2:3);
            const uint8_t* q=b+2;
            (void)rdv(q); be.off=(int32_t)rdv(q); be.vol=(int32_t)rdv(q);
            evs[ne++]=be;
        }
    }
    return ne;
}



static int scan_ref(const uint8_t* body,uint32_t blen,bool* found){
  *found=false; int ne=0; bool hit=false;
  const uint8_t* p=body; const uint8_t* e=body+blen;
  while(p+4<=e){ uint32_t w; memcpy(&w,p,4); uint16_t fid=(uint16_t)w; int16_t fs=(int16_t)(w>>16);
    if(fs<=0) break; const uint8_t* b=p+4; p=b+fs; if(p>e) break;
    if(fid==0x0003){ const uint8_t* q=b; if(*q!=g_tgt_b0){hit=false;continue;} int64_t ino=rdv(q);
      if(ino==(int64_t)g_target){hit=true;*found=true;} else hit=false; continue; }
    if(!hit) continue;
    if(fid==0x1001){ if(b+2>e) break; const uint8_t* q=b+2; (void)rdv(q);(void)rdv(q);(void)rdv(q); ++ne; }
  }
  return ne;
}
static int scan_pfx2(const uint8_t* body,uint32_t blen,bool* found){
  static int pl=-1; static unsigned pf=0,ms=0;
  if(pl<0){ uint64_t zz=((uint64_t)g_target<<1)^(uint64_t)((int64_t)g_target>>63);
    if(zz<0x80u){pf=(unsigned)(zz&0x7f);ms=0xFF;pl=1;}
    else if(zz<0x4000u){pf=(unsigned)((zz&0x7f)|0x80)|(((unsigned)((zz>>7)&0x7f))<<8);ms=0xFFFF;pl=2;}
    else pl=0; }
  if(pl==0) return scan_ref(body,blen,found);
  *found=false; int ne=0; bool hit=false;
  const uint8_t* p=body; const uint8_t* e=body+blen;
  while(p+4<=e){ uint32_t w; memcpy(&w,p,4); uint16_t fid=(uint16_t)w; int16_t fs=(int16_t)(w>>16);
    if(fs<=0) break; const uint8_t* b=p+4; p=b+fs; if(p>e) break;
    const bool ih=(fid==0x0003); unsigned g=(unsigned)b[0]; if(pl==2&&fs>=2) g|=((unsigned)b[1])<<8;
    const bool it=ih&((g&ms)==(pf&ms));
    hit=it|(hit&!ih); *found=*found|it;
    if(hit&(fid==0x1001)){ if(b+2>e) break; const uint8_t* q=b+2; (void)rdv(q);(void)rdv(q);(void)rdv(q); ++ne; }
  }
  return ne;
}
template<int MODE, class APPLY>
__attribute__((always_inline)) static inline int ScanApply(
    const uint8_t* body, uint32_t blen, bool* found, APPLY&& apply){
    *found=false; int ne=0; bool hit=false;
    int dir=0; bool hp=false; int64_t prev=0;
    const uint8_t* p=body; const uint8_t* e=body+blen;
    while(p+4<=e){
        __builtin_prefetch(p+PF,0,1);
        uint32_t _w; memcpy(&_w,p,4);
        uint16_t fid=(uint16_t)_w; int16_t fs=(int16_t)(_w>>16);
        if(fs<=0) break;
        const uint8_t* b=p+4; p=b+fs; if(p>e) break;
        if(fid==0x0003){
            const uint8_t* q=b;
            if(MODE==0 && *q != g_tgt_b0){ hit=false; continue; }
            int64_t ino=rdv(q);
            if(MODE==5){
                if(!hp){ prev=ino; hp=true; }
                else if(dir==0){ dir=(ino>prev)?1:-1; prev=ino; }
            }
            if(ino==(int64_t)g_target){ hit=true; *found=true; }
            else{
                hit=false;
                if(MODE==5){
                    if(dir==1 && ino>(int64_t)g_target) break;
                    if(dir==-1 && ino<(int64_t)g_target) break;
                }
            }
            continue;
        }
        if(!hit) continue;
        if(fid==0x1001){
            if(b+2>e) break;
            int side=(b[1]=='0')?0:1;
            int op=(b[0]=='1')?1:((b[0]=='2')?2:3);
            const uint8_t* q=b+2;
            (void)rdv(q); int32_t off=(int32_t)rdv(q); int32_t vol=(int32_t)rdv(q);
            apply(side,op,off,vol); ++ne;
        }
    }
    return ne;
}

#define BURST 32
static volatile uint64_t g_sink=0;
struct Tx : IOrderSender { uint64_t n=0; int Send(const uint8_t*,int) override { ++n; return 0; } };

int main(int argc,char**argv){
    const char* te=getenv("TARGET"); if(te) g_target=(uint32_t)strtoul(te,0,10);
    const char* em=getenv("EARLY");  if(em) g_mode=atoi(em);
    { uint64_t _zz=((uint64_t)g_target<<1) ^ (uint64_t)((int64_t)g_target>>63);
      uint8_t _b=(uint8_t)(_zz & 0x7f); if(_zz>=0x80) _b|=0x80; g_tgt_b0=_b; }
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
      printf("LX link=%u speed=%u target=%u mode=%d\n",(unsigned)lk.link_status,(unsigned)lk.link_speed,g_target,g_mode); fflush(stdout); }
    rte_eth_promiscuous_enable(0);
    const uint64_t hz=rte_get_tsc_hz();

    FeedAssembler fa; fa.set_topic(1000);
    OrderBook ob; ob.SetCodec(0.0,1.0);
    StrategyCfg scfg; StrategyState sst; RiskLimits rlim; RiskState rstate; Oms oms; Tx tx;
    uint8_t obuf[64];
    FixedRing<2048> fixring; uint64_t fixseq=0;
    uint64_t cyc=0,bytes=0,npkt=0,ticks=0,ev_n=0,orders=0;
    auto consume_fixed = [&](){
        FixedTick ft;
        while(fixring.pop(ft)){
            if(!(ft.flags & 1)) continue;
            Derived& dv = ft.dv;
            OrderIntent ints[2];
            int nn = OnTick(dv, scfg, sst, ints);
            for(int k=0;k<nn;++k){
                ints[k].ino = (int32_t)ft.ino;
                if(RiskCheck(ints[k], dv.mid2>>1, rlim, rstate,
                             (uint32_t)rte_rdtsc(), 3000000000u) == RISK_OK){
                    int ln = EncodeOrder(ints[k], obuf);
                    oms.New(ints[k]);
                    tx.Send(obuf, ln);
                    ++orders;
                }
            }
            g_sink ^= (uint64_t)dv.imb;
        }
    };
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
                const uint8_t* body=pkt+sizeof(MirpHeader); uint32_t blen=alen-(uint32_t)sizeof(MirpHeader);
                BookEvent evs[24]; bool found=false; int ne;
                auto _ap=[&](int side,int op,int off,int vol){ ob.ApplyEvent(side,op,off,vol); };
                if(g_mode==5){
                    ne=ScanApply<5>(body,blen,&found,_ap);
                    if(!found) ne=ScanApply<0>(body,blen,&found,_ap);
                } else {
                    ne=ScanApply<0>(body,blen,&found,_ap);
                }
                { bool _f1=false,_f2=false; int _n1=scan_ref(body,blen,&_f1); int _n2=scan_pfx2(body,blen,&_f2); if(_f1!=_f2||_n1!=_n2){++g_mism; if(g_mism<=8) printf("MISM blen=%u found %d/%d ne %d/%d\n",(unsigned)blen,(int)_f1,(int)_f2,_n1,_n2);} g_rf+=_f1; g_pf+=_f2; g_rn+=(unsigned long long)_n1; g_pn+=(unsigned long long)_n2; }
                ev_n+=(uint64_t)ne;
                if(end){
                    ++ticks;
                    if(!ne) return;                       // dirty-skip
                    FixedTick ft{};
                    ft.ts_ns=(uint64_t)((double)rte_rdtsc()*1e9/(double)hz);
                    ft.ino=g_target;
                    ft.seq=++fixseq;
                    ft.flags=1;
                    ComputeDerived(ob, ft.dv);
                    while(!fixring.push(ft)) {}
                    consume_fixed();
                }
            });
            bytes+=ml; ++npkt;
        }
        uint64_t c1=rte_rdtsc_precise(); cyc+=c1-c0;
        for(uint16_t i=0;i<nb;i++) rte_pktmbuf_free(mb[i]);
    }
    if(!npkt){ printf("no packet parsed\n"); return 1; }
    printf("EQ mism=%llu pkts=%llu found_ref=%llu found_pfx=%llu ne_ref=%llu ne_pfx=%llu\n",g_mism,(unsigned long long)npkt,g_rf,g_pf,g_rn,g_pn);
    double cpb=(double)cyc/(double)bytes;
    double ns_pkt=cpb*938.0/3.0;                   // 以 938B/包折算
    printf("target=%u mode=%d pkts=%llu bytes=%llu cyc/B=%.4f ns/包=%.1f us/tick=%.3f ticks=%llu ev=%llu orders=%llu\n",
        g_target,g_mode,(unsigned long long)npkt,(unsigned long long)bytes,cpb,ns_pkt,ns_pkt*2.4/1000.0,
        (unsigned long long)ticks,(unsigned long long)ev_n,(unsigned long long)orders);
    return 0;
}
