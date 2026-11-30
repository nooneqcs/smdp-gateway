// bench_corpus_v1.cpp : 顺序扫语料解码，报 ns/包、cyc/包、cyc/字节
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

struct V {
    int64_t s=0; int8_t type=0;
    void OnDomain(const DomainRef& d){
        switch((uint16_t)d.FieldID){
        case 0x0003:{ if(type!=0x01) break; ContractDeltaHead h{}; if(DecodeContractHead(d,h)>=0) s+=h.InstrumentNo+h.ChangeNo; } break;
        case 0x1001:{ if(type!=0x01) break; PriceLevelDelta lv{}; if(DecodePriceLevelDelta(d,lv)>=0) s+=lv.PriceOffset+lv.Volume; } break;
        case 0x1002:{ if(type!=0x01) break; TradeSummary ts{}; if(DecodeTradeSummary(d,ts)>=0) s+=ts.VolumeChange+ts.TurnoverOffset; } break;
        case 0x0101:{ ContractInfo ci; if(d.FieldSize>=(int)sizeof(ci)){ std::memcpy(&ci,d.Body,sizeof ci); s+=(int64_t)ci.PriceTick; } } break;
        case 0x0102:{ TradeMarketData md; if(d.FieldSize>=(int)sizeof(md)){ std::memcpy(&md,d.Body,sizeof md); s+=md.Volume; } } break;
        case 0x0103:{ PriceBookLevel lv{}; if(DecodePriceBookLevel(d,lv)) s+=(int64_t)lv.Volume; } break;
        }
    }
};

int main(int argc,char** argv){
    const char* fn=argc>1?argv[1]:"corpus_big.bin";
    long R=argc>2?atol(argv[2]):1;
    FILE* f=fopen(fn,"rb"); if(!f){perror(fn);return 1;}
    fseek(f,0,SEEK_END); long sz=ftell(f); fseek(f,0,SEEK_SET);
    std::vector<uint8_t> buf(sz);
    if(fread(buf.data(),1,sz,f)!=(size_t)sz){return 1;} fclose(f);
    std::vector<std::pair<size_t,uint32_t>> idx; size_t o=0;
    while(o+4<=buf.size()){ uint32_t L; std::memcpy(&L,buf.data()+o,4); o+=4; if(o+L>buf.size())break; idx.push_back({o,L}); o+=L; }
    printf("file=%s bytes=%ld pkts=%zu R=%ld\n",fn,sz,idx.size(),R);

    V v; long long tp=0,tb=0;
    double t0=now_ns(); uint64_t c0=rdtsc();
    for(long r=0;r<R;++r)
        for(auto& p: idx){
            MirpHeader h;
            if(ParseMirpHeader(buf.data()+p.first,p.second,h)!=0) continue;
            v.type=h.TypeID; IterateDomainsT(buf.data()+p.first+sizeof(MirpHeader),h.Length,v);
            ++tp; tb+=p.second;
        }
    uint64_t c1=rdtsc(); double t1=now_ns();
    g_sink+=v.s;
    double ns=t1-t0; uint64_t cyc=c1-c0;
    printf("sink=%lld\n",(long long)g_sink);
    printf("pkts=%lld bytes=%lld %.2f ns/pkt %.3f cyc/pkt %.3f cyc/byte %.1f Mpps\n",
        tp,tb, ns/tp, (double)cyc/tp, (double)cyc/tb, tp/ns*1000.0);
    return 0;
}
