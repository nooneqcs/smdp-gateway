// bench_fast_v1.cpp : 单遍 + 固定偏移 + 去间接（不调 ParseMirpHeader/IterateDomains）
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <ctime>
#include "decode.h"
#include "delta.h"
#include "mirp.h"
#include "book.h"
using namespace smdp;

static inline uint64_t rdtsc(){ unsigned lo,hi; __asm__ __volatile__("rdtsc":"=a"(lo),"=d"(hi)); return ((uint64_t)hi<<32)|lo; }
static double now_ns(){ timespec ts; clock_gettime(CLOCK_MONOTONIC,&ts); return ts.tv_sec*1e9+ts.tv_nsec; }
static volatile int64_t g_sink=0;

int main(int argc,char** argv){
    const char* fn=argc>1?argv[1]:"corpus_big.bin";
    long R=argc>2?atol(argv[2]):1;
    FILE* f=fopen(fn,"rb"); if(!f){perror(fn);return 1;}
    fseek(f,0,SEEK_END); long sz=ftell(f); fseek(f,0,SEEK_SET);
    std::vector<uint8_t> buf(sz);
    if(fread(buf.data(),1,sz,f)!=(size_t)sz) return 1; fclose(f);
    std::vector<std::pair<size_t,uint32_t>> idx; size_t o=0;
    while(o+4<=buf.size()){ uint32_t L; std::memcpy(&L,buf.data()+o,4); o+=4; if(o+L>buf.size())break; idx.push_back({o,L}); o+=L; }
    printf("file=%s bytes=%ld pkts=%zu R=%ld\n",fn,sz,idx.size(),R);

    int64_t s=0; long long tp=0,tb=0; long long nd=0;
    double t0=now_ns(); uint64_t c0=rdtsc();
    for(long r=0;r<R;++r){
        for(auto& pk: idx){
            const uint8_t* pl=buf.data()+pk.first; uint8_t ty; std::memcpy(&ty,pl+1,1); const bool dlt=(ty==0x01);
            uint16_t bodyLen; std::memcpy(&bodyLen,pl+2,2);      // 直接读 Length，跳过 ParseMirpHeader
            const uint8_t* p=pl+sizeof(MirpHeader); const uint8_t* end=p+bodyLen;
            while(p+4<=end){
                uint16_t fid; uint16_t fsz;
                std::memcpy(&fid,p,2); std::memcpy(&fsz,p+2,2); p+=4;
                ++nd; DomainRef d{(int16_t)fid,(int16_t)fsz,p}; p+=fsz;
                if(dlt&&fid==0x1001){                       // 最热，先判
                    PriceLevelDelta lv{}; if(DecodePriceLevelDelta(d,lv)>=0) s+=lv.PriceOffset+lv.Volume;
                } else if(dlt&&fid==0x0003){
                    ContractDeltaHead h{}; if(DecodeContractHead(d,h)>=0) s+=h.InstrumentNo+h.ChangeNo;
                } else if(dlt&&fid==0x1002){
                    TradeSummary ts{}; if(DecodeTradeSummary(d,ts)>=0) s+=ts.VolumeChange+ts.TurnoverOffset;
                } else if(fid==0x0102){
                    TradeMarketData md; if(fsz>=(int)sizeof(md)){ std::memcpy(&md,p,sizeof md); s+=md.Volume; }
                } else if(fid==0x0103){
                    PriceBookLevel lv{}; if(DecodePriceBookLevel(d,lv)) s+=(int64_t)lv.Volume;
                } else if(fid==0x0101){
                    ContractInfo ci; if(fsz>=(int)sizeof(ci)){ std::memcpy(&ci,p,sizeof ci); s+=(int64_t)ci.PriceTick; }
                }
            }
            ++tp; tb+=pk.second;
        }
    }
    uint64_t c1=rdtsc(); double t1=now_ns();
    g_sink+=s;
    double ns=t1-t0; uint64_t cyc=c1-c0;
    printf("sink=%lld\n",(long long)g_sink);
    printf("domains=%lld pkts=%lld bytes=%lld %.2f ns/pkt %.3f cyc/pkt %.3f cyc/byte %.1f Mpps\n",
        nd,tp,tb, ns/tp, (double)cyc/tp, (double)cyc/tb, tp/ns*1000.0);
    return 0;
}
