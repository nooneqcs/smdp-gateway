#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <algorithm>
#include <map>
#include <x86intrin.h>
#include <ctime>
#include "mirp.h"
#include "decode.h"
#include "delta.h"
#include "book.h"
#include "vint.h"

using namespace smdp;

struct Counter{
    std::map<uint32_t,uint64_t> c;
    void OnDomain(const DomainRef& d){
        if(d.FieldID==0x0003){ ContractDeltaHead h; if(DecodeContractHead(d,h)>=0) c[h.InstrumentNo]++; }
    }
};

struct OneVis{
    uint32_t target; bool cur=false; uint64_t s=0; uint64_t tdom=0;
    explicit OneVis(uint32_t t):target(t){}

    inline void OnField(int16_t fid, const uint8_t* p, int16_t fsz){
        switch(fid){
        case 0x0101:{ DomainRef d{fid,fsz,p}; ContractInfo ci;  if(DecodeContractInfo(d,ci)>=0) s^=(uint64_t)ci.InstrumentNo; }break;
        case 0x0103:{ DomainRef d{fid,fsz,p}; PriceBookLevel lv; if(DecodePriceBookLevel(d,lv)){ s+=(uint64_t)lv.Price; tdom++; } }break;
        case 0x1001:{ DomainRef d{fid,fsz,p}; PriceLevelDelta e; if(DecodePriceLevelDelta(d,e)>=0){ s+=(uint64_t)(uint16_t)e.Volume; s^=(uint64_t)e.PriceOffset; tdom++; } }break;
        case 0x1002:{ DomainRef d{fid,fsz,p}; TradeSummary t;      if(DecodeTradeSummary(d,t)>=0) s^=(uint64_t)t.VolumeChange; }break;
        default:break;
        }
    }

    void OnDomain(const DomainRef& d){
        switch(d.FieldID){
        case 0x0003:{ ContractDeltaHead h; if(DecodeContractHead(d,h)>=0) cur=(h.InstrumentNo==target); }break;
        case 0x0101:{ if(!cur)break; ContractInfo ci; if(DecodeContractInfo(d,ci)>=0) s^=(uint64_t)ci.InstrumentNo; }break;
        case 0x0103:{ if(!cur)break; PriceBookLevel lv; if(DecodePriceBookLevel(d,lv)){ s+=(uint64_t)lv.Price; tdom++; } }break;
        case 0x1001:{ if(!cur)break; PriceLevelDelta e; if(DecodePriceLevelDelta(d,e)>=0){ s+=(uint64_t)(uint16_t)e.Volume; s^=(uint64_t)e.PriceOffset; tdom++; } }break;
        case 0x1002:{ if(!cur)break; TradeSummary t; if(DecodeTradeSummary(d,t)>=0) s^=(uint64_t)t.VolumeChange; }break;
        default:break;
        }
    }
};

static inline size_t ScanTarget(const uint8_t* b, size_t n, OneVis& v){
    size_t off=0; bool hit=false;
    while(off+4<=n){
        int16_t fid,fsz;
        std::memcpy(&fid,b+off,2);
        std::memcpy(&fsz,b+off+2,2);
        off+=4;
        if(fsz<0 || off+(size_t)fsz>n) return off;
        if(fid==0x0003){
            const uint8_t* p=b+off; const uint8_t* e=p+fsz;
            int64_t ino=0;
            if(!DecodeSVInt(p,e,ino)) return off;
            hit=(ino==(int64_t)v.target);
        }else if(hit){
            v.OnField(fid,b+off,fsz);
        }
        off+=(size_t)fsz;
    }
    return off;
}

int main(int argc,char**argv){
    if(argc<2){ fprintf(stderr,"usage: %s pcap [targetInstrumentNo]\n",argv[0]); return 1; }
    FILE* f=fopen(argv[1],"rb"); if(!f){perror("open");return 1;}
    fseek(f,0,SEEK_END); long sz=ftell(f); fseek(f,0,SEEK_SET);
    std::vector<uint8_t> d(sz); if(fread(d.data(),1,sz,f)!=(size_t)sz)return 1; fclose(f);
    size_t off=24; std::vector<uint8_t> pool; std::vector<std::pair<uint32_t,uint32_t>> idx; uint64_t nbytes=0;
    while(off+16+42<=d.size()){
        uint32_t incl; memcpy(&incl,d.data()+off+8,4); off+=16;
        if(off+incl>d.size())break; const uint8_t* p=d.data()+off; off+=incl;
        if((p[12]<<8|p[13])!=0x0800)continue;
        const uint8_t* ip=p+14; int ihl=(ip[0]&0xf)*4; if(ip[9]!=17)continue;
        const uint8_t* udp=ip+ihl; int ulen=(udp[4]<<8|udp[5]); int plen=ulen-8; if(plen<24)continue;
        const uint8_t* pay=udp+8; if(pay+plen>p+incl)continue;
        uint32_t o=pool.size(); pool.insert(pool.end(),pay,pay+plen); idx.push_back({o,(uint32_t)plen}); nbytes+=plen;
    }

    std::map<uint32_t,uint64_t> cnt;
    for(auto&e:idx){ const uint8_t* q=pool.data()+e.first; MirpHeader h; if(ParseMirpHeader(q,e.second,h)!=0)continue;
        Counter c; IterateDomainsT(q+sizeof(MirpHeader),h.Length,c);
        for(auto&kv:c.c) cnt[kv.first]+=kv.second; }

    uint32_t target=0; uint64_t tcnt=0;
    if(argc>=3){ target=(uint32_t)strtoul(argv[2],0,10); auto it=cnt.find(target); tcnt=(it==cnt.end()?0:it->second); }
    else { for(auto&kv:cnt) if(kv.second>tcnt){ tcnt=kv.second; target=kv.first; } }

    std::vector<std::pair<uint64_t,uint32_t>> tv;
    for(auto&kv:cnt) tv.push_back({kv.second,kv.first});
    std::sort(tv.rbegin(),tv.rend());
    fprintf(stderr,"pkts=%zu bytes=%llu instruments=%zu target=%u targetDomains=%llu\ntop10:",
        idx.size(),(unsigned long long)nbytes,cnt.size(),target,(unsigned long long)tcnt);
    for(size_t i=0;i<tv.size()&&i<10;i++) fprintf(stderr," %u=%llu",tv[i].second,(unsigned long long)tv[i].first);
    fprintf(stderr,"\n");

    uint64_t npkt=idx.size(); int N=50;
    std::vector<uint64_t> cyc(N); std::vector<double> nsp(N); volatile uint64_t sink=0;
    uint64_t tdom_last=0;
    for(int r=0;r<N;++r){
        timespec t0,t1; clock_gettime(CLOCK_MONOTONIC,&t0);
        _mm_lfence(); uint64_t c0=__rdtsc(); uint64_t ls=0; uint64_t td=0;
        for(auto&e:idx){ const uint8_t* q=pool.data()+e.first; MirpHeader h; if(ParseMirpHeader(q,e.second,h)!=0)continue;
            OneVis v(target);
#ifdef OLD_PATH
            IterateDomainsT(q+sizeof(MirpHeader),h.Length,v);
#else
            ScanTarget(q+sizeof(MirpHeader),h.Length,v);
#endif
            ls^=v.s; td+=v.tdom; }
        uint64_t c1=__rdtsc(); _mm_lfence(); clock_gettime(CLOCK_MONOTONIC,&t1);
        sink+=ls; tdom_last=td; cyc[r]=c1-c0; nsp[r]=(t1.tv_sec-t0.tv_sec)*1e9+(t1.tv_nsec-t0.tv_nsec);
    }
    std::sort(cyc.begin(),cyc.end()); std::sort(nsp.begin(),nsp.end());
    uint64_t cm=cyc[N/2]; double nsm=nsp[N/2];
    fprintf(stderr,"sink=%llu tdom=%llu\n",(unsigned long long)sink,(unsigned long long)tdom_last);
    printf("target=%u K=1 cyc/B=%.4f cyc/pkg=%.2f ns/pkg=%.2f pkt/s=%.0f\n",
        target,(double)cm/(double)nbytes,(double)cm/(double)npkt,nsm/(double)npkt,(double)npkt/(nsm/1e9));
    return 0;
}
