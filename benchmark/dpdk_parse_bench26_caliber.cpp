#include <cstdio>
#include <rte_prefetch.h>
#include <immintrin.h>
#include <algorithm>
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
static uint8_t g_tgt_b0=0; static uint32_t g_tgt_pfx=0; static int g_tgt_plen=0; static int g_seg=0;
static unsigned long long g_parse=0,g_strat=0;
static unsigned parr[300000],tarr[300000];static unsigned long long tcarry=0;static int pn=0,tn=0;static unsigned long long ptick_acc=0;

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


template<int MODE, class APPLY, int PLEN>
__attribute__((always_inline)) static inline int ScanApply(
    const uint8_t* body, uint32_t blen, bool* found, APPLY apply){
    *found=false; int ne=0; bool hit=false;
    int dir=0; bool hp=false; int64_t prev=0;
    const uint8_t* p=body; const uint8_t* e=body+blen;
    while(p+4<=e){
        __builtin_prefetch(p+PF,0,1);
        uint32_t _w; memcpy(&_w,p,4);
        uint16_t fid=(uint16_t)_w; int16_t fs=(int16_t)(_w>>16);
        if(fs<=0) break;
        const uint8_t* b=p+4; p=b+fs; if(p>e) break;
        if(MODE==0 && PLEN>0){
            const bool _is_hdr=(fid==0x0003);
            unsigned _got=(unsigned)b[0];
            if(PLEN==2 && fs>=2) _got |= ((unsigned)b[1])<<8;
            const unsigned _mask = (PLEN==1)?0xFFu:0xFFFFu;
            const bool _is_tgt = _is_hdr & ((_got & _mask)==((unsigned)g_tgt_pfx & _mask));
            hit = _is_tgt | (hit & !_is_hdr);
            *found = *found | _is_tgt;
            if(hit & (fid==0x1001)){
                if(b+2>e) break;
                int side=(b[1]=='0')?0:1;
                int op=(b[0]=='1')?1:((b[0]=='2')?2:3);
                const uint8_t* q=b+2;
                (void)rdv(q); int32_t off=(int32_t)rdv(q); int32_t vol=(int32_t)rdv(q);
                apply(side,op,off,vol); ++ne;
            }
            continue;
        }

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


static inline uint16_t rd16(const uint8_t*p){return (uint16_t)(p[0]|(p[1]<<8));}
static inline int16_t rds16(const uint8_t*p){return (int16_t)(uint16_t)(p[0]|(p[1]<<8));}
static inline int tgt_find_simd(const uint8_t*b,int L,uint8_t pf){
  int base=0;
  const __m256i c03=_mm256_set1_epi8(3),c00=_mm256_set1_epi8(0),c1=_mm256_set1_epi8(1),c11=_mm256_set1_epi8(11),cpf=_mm256_set1_epi8((char)pf);
  for(;base+32<=L;base+=28){
    __m256i v=_mm256_loadu_si256((const __m256i*)(b+base));
    unsigned mA=(unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v,c03));
    unsigned mB=(unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v,c00));
    __m256i inr=_mm256_and_si256(_mm256_cmpeq_epi8(_mm256_max_epu8(v,c1),v),_mm256_cmpeq_epi8(_mm256_min_epu8(v,c11),v));
    unsigned mC=(unsigned)_mm256_movemask_epi8(inr);
    unsigned mE=(unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v,cpf));
    unsigned mask=mA&(mB>>1)&(mC>>2)&(mB>>3)&(mE>>4); mask&=0x0FFFFFFFu;
    if(mask)return base+__builtin_ctz(mask);
  }
  for(int k=base;k+5<=L;k++) if(b[k]==3&&b[k+1]==0&&b[k+2]>=1&&b[k+2]<=11&&b[k+3]==0&&b[k+4]==pf)return k;
  return -1;
}
template<class APPLY>
__attribute__((always_inline)) static inline int ScanApplyTgt(const uint8_t* body,uint32_t blen,bool* found,APPLY apply){
  *found=false;int L=(int)blen;if(L<64)return -1;
  uint8_t pf=(uint8_t)(g_tgt_pfx&0xFF); int t=tgt_find_simd(body,L,pf);
  if(t<0)return 0; *found=true;
  int ne=0;const uint8_t* e=body+blen;const uint8_t* p=body+t;{int16_t fs=rds16(p+2);p=p+4+fs;}
  while(p+4<=e){
#ifdef PFBLOCK
    __builtin_prefetch(p+PF,0,1);
#endif
    uint32_t w;memcpy(&w,p,4);uint16_t fid=(uint16_t)w;int16_t fs=(int16_t)(w>>16);
    if(fs<=0)break;const uint8_t* bb=p+4;p=bb+fs;if(p>e)break;
    if(fid==0x0003)break;
    if(fid==0x1001){if(bb+2>e)break;int side=(bb[1]=='0')?0:1;int op=(bb[0]=='1')?1:((bb[0]=='2')?2:3);
      const uint8_t* q=bb+2;(void)rdv(q);int32_t off=(int32_t)rdv(q);int32_t vol=(int32_t)rdv(q);apply(side,op,off,vol);++ne;}}
  return ne;
}

#define BURST 32
static volatile uint64_t g_sink=0;
struct Tx : IOrderSender { uint64_t n=0; int Send(const uint8_t*,int) override { ++n; return 0; } };

int main(int argc,char**argv){
  {const char*e=getenv("SEG"); if(e)g_seg=atoi(e);}
    const char* te=getenv("TARGET"); if(te) g_target=(uint32_t)strtoul(te,0,10);
    const char* em=getenv("EARLY");  if(em) g_mode=atoi(em);
    { uint64_t _zz=((uint64_t)g_target<<1) ^ (uint64_t)((int64_t)g_target>>63);
      uint8_t _b=(uint8_t)(_zz & 0x7f); if(_zz>=0x80) _b|=0x80; g_tgt_b0=_b;
      if(_zz<0x80u){ g_tgt_pfx=(uint32_t)(_zz&0x7f); g_tgt_plen=1; }
      else if(_zz<0x4000u){ g_tgt_pfx=(uint32_t)((_zz&0x7f)|0x80u) | (((uint32_t)((_zz>>7)&0x7f))<<8); g_tgt_plen=2; }
      else { g_tgt_pfx=0; g_tgt_plen=0; } }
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
        unsigned long long _tb=ticks;
#ifndef NOBURSTPF
        for(uint16_t _j=0;_j<nb;_j++){const uint8_t*_bp=(const uint8_t*)rte_pktmbuf_mtod(mb[_j],void*);uint16_t _bl=mb[_j]->data_len;for(uint16_t _q=0;_q<_bl;_q+=64) rte_prefetch1(_bp+_q);}
#endif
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
                uint64_t _p0=rte_rdtsc();
                if(g_mode==5){
                    ne=ScanApply<5,decltype(_ap),0>(body,blen,&found,_ap);
                    if(!found) ne=ScanApply<0,decltype(_ap),0>(body,blen,&found,_ap);
                } else if(g_tgt_plen==1){
                    if(g_seg){int r=ScanApplyTgt<decltype(_ap)>(body,blen,&found,_ap); ne=(r<0)?ScanApply<0,decltype(_ap),1>(body,blen,&found,_ap):r;} else ne=ScanApply<0,decltype(_ap),1>(body,blen,&found,_ap);
                } else if(g_tgt_plen==2){
                    ne=ScanApply<0,decltype(_ap),2>(body,blen,&found,_ap);
                } else {
                    ne=ScanApply<0,decltype(_ap),0>(body,blen,&found,_ap);
                }
                {uint64_t _pd=rte_rdtsc()-_p0; g_parse+=_pd; ptick_acc+=_pd;}
                ev_n+=(uint64_t)ne;
                if(end){
                    ++ticks;
                    if(pn<300000)parr[pn++]=(unsigned)ptick_acc; ptick_acc=0;
                    if(!ne) return;                       // dirty-skip
                    FixedTick ft{};
                    ft.ts_ns=(uint64_t)((double)rte_rdtsc()*1e9/(double)hz);
                    ft.ino=g_target;
                    ft.seq=++fixseq;
                    ft.flags=1;
                    ComputeDerived(ob, ft.dv);
                    while(!fixring.push(ft)) {}
                    {uint64_t _s0=rte_rdtsc(); consume_fixed(); g_strat+=rte_rdtsc()-_s0;}
                }
            });
            bytes+=ml; ++npkt;
        }
        uint64_t c1=rte_rdtsc_precise(); cyc+=c1-c0;
        {unsigned long long _tk=ticks-_tb,el=c1-c0;
         if(_tk){unsigned long long tot=el+tcarry,per=tot/_tk;
                 for(unsigned long long z=0;z<_tk&&tn<300000;z++)tarr[tn++]=(unsigned)per;
                 tcarry=tot-(unsigned long long)per*_tk;}
         else tcarry+=el;}
        for(uint16_t i=0;i<nb;i++) rte_pktmbuf_free(mb[i]);
    }
    if(!npkt){ printf("no packet parsed\n"); return 1; }
    printf("parse_us=%.4f strat_us=%.4f  g_parse=%llu g_strat=%llu ticks=%llu\n",1e6*(double)g_parse/(double)hz/(double)ticks,1e6*(double)g_strat/(double)hz/(double)ticks,g_parse,g_strat,(unsigned long long)ticks);

    {int m=pn<tn?pn:tn,bad=0; double wd=0; unsigned long long sp=0,st=0;
     for(int i=0;i<m;i++){sp+=parr[i];st+=tarr[i]; if(tarr[i]<parr[i])bad++;
       double d=(double)tarr[i]-(double)parr[i]; if(d>wd)wd=d;}
     printf("PCTCHK2 ticks=%llu cyc=%llu mean_cyc=%.4fus\n",(unsigned long long)ticks,(unsigned long long)cyc,(double)cyc/(double)tn/(double)hz*1e6);
     printf("PCTCHK pn=%d tn=%d bad=%d max(t-p)=%.0fcyc mean_parr=%.4fus mean_tarr=%.4fus\n",
       pn,tn,bad,wd,(double)sp/(double)m/(double)hz*1e6,(double)st/(double)m/(double)hz*1e6);
     int top[10]; for(int k=0;k<10;k++)top[k]=-1;
     for(int i=0;i<tn;i++){for(int k=0;k<10;k++){if(top[k]<0||tarr[i]>tarr[top[k]]){
        for(int j=9;j>k;j--)top[j]=top[j-1]; top[k]=i; break;}}}
     for(int k=0;k<10;k++) if(top[k]>=0)
       printf("TOP%d tick=%.2fus parr[i]=%.2fus (i=%d)\n",k,(double)tarr[top[k]]/(double)hz*1e6,
              top[k]<pn?(double)parr[top[k]]/(double)hz*1e6:-1.0,top[k]);}
    {auto P=[&](unsigned*a,int n,double q)->double{if(!n)return 0;std::sort(a,a+n);int i=(int)(q*(double)(n-1));return (double)a[i];};
     printf("PCT parse_us p50=%.4f p99=%.4f p999=%.4f (n=%d)\n",P(parr,pn,0.5)/(double)hz*1e6,P(parr,pn,0.99)/(double)hz*1e6,P(parr,pn,0.999)/(double)hz*1e6,pn);
     printf("PCT tick_us  p50=%.4f p99=%.4f p999=%.4f (n=%d)\n",P(tarr,tn,0.5)/(double)hz*1e6,P(tarr,tn,0.99)/(double)hz*1e6,P(tarr,tn,0.999)/(double)hz*1e6,tn);}
    double cpb=(double)cyc/(double)bytes;
    double ns_pkt=(double)cyc/(double)npkt/(double)hz*1e9;
    double us_tick=(double)cyc/(double)hz/(double)ticks*1e6;
    printf("target=%u mode=%d pkts=%llu bytes=%llu cyc/B=%.4f ns/包=%.1f us/tick=%.3f ticks=%llu ev=%llu orders=%llu\n",
        g_target,g_mode,(unsigned long long)npkt,(unsigned long long)bytes,cpb,ns_pkt,us_tick,
        (unsigned long long)ticks,(unsigned long long)ev_n,(unsigned long long)orders);
    return 0;
}
