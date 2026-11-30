// bench_fast_v2.cpp : 单遍 + 固定偏移 + 单字节 VInt 快路径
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

// zigzag + LEB128；单字节走快路径
static inline bool SV(const uint8_t*& p, const uint8_t* end, int64_t& v){
    if(p>=end) return false;
    uint8_t b=*p;
    if(b<0x80){ ++p; int64_t z=(int64_t)b; v=(z>>1) ^ -(z&1); return true; }
    uint64_t zz=(uint64_t)(b&0x7f); unsigned sh=7; ++p;
    for(;;){ if(p>=end) return false; uint8_t c=*p++; zz|=(uint64_t)(c&0x7f)<<sh; if(!(c&0x80)) break; sh+=7; }
    v=(int64_t)((zz>>1) ^ (uint64_t)(-(int64_t)(zz&1)));
    return true;
}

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

    int64_t s=0; long long tp=0,tb=0,nd=0,sb1=0,sbM=0;
    double t0=now_ns(); uint64_t c0=rdtsc();
    for(long r=0;r<R;++r){
        for(auto& pk: idx){
            const uint8_t* pl=buf.data()+pk.first;
            uint8_t ty; std::memcpy(&ty,pl+1,1); const bool dlt=(ty==0x01);
            uint16_t bodyLen; std::memcpy(&bodyLen,pl+2,2);
            const uint8_t* p=pl+sizeof(MirpHeader); const uint8_t* end=p+bodyLen;
            while(p+4<=end){
                uint16_t fid,fsz; std::memcpy(&fid,p,2); std::memcpy(&fsz,p+2,2); p+=4;
                const uint8_t* q=p; p+=fsz; ++nd;
                if(dlt && fid==0x1001){
                    if(q+2>p) continue;
                    ++q; ++q;                        // EventType, MDEntryType
                    int64_t lvl,off,vol;
                    if(!SV(q,p,lvl)) continue;
                    if(!SV(q,p,off)) continue;
                    if(!SV(q,p,vol)) continue;
                    s+=off+vol;
                } else if(dlt && fid==0x0003){
                    int64_t ino,cn;
                    if(!SV(q,p,ino)) continue;
                    if(!SV(q,p,cn)) continue;
                    s+=ino+cn;
                } else if(dlt && fid==0x1002){
                    int64_t a,b,c,d;
                    if(!SV(q,p,a)) continue;
                    if(!SV(q,p,b)) continue;
                    if(!SV(q,p,c)) continue;
                    if(!SV(q,p,d)) continue;
                    s+=b+c;
                } else if(fid==0x0102){
                    TradeMarketData md; if(fsz>=(int)sizeof(md)){ std::memcpy(&md,q,sizeof md); s+=md.Volume; }
                } else if(fid==0x0103){
                    PriceBookLevel lv{}; if(DecodePriceBookLevel(DomainRef{(int16_t)fid,(int16_t)fsz,q},lv)) s+=(int64_t)lv.Volume;
                } else if(fid==0x0101){
                    ContractInfo ci; if(fsz>=(int)sizeof(ci)){ std::memcpy(&ci,q,sizeof ci); s+=(int64_t)ci.PriceTick; }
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
