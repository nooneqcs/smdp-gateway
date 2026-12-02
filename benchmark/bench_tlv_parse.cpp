#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <x86intrin.h>
using namespace std;
static inline uint64_t NOW(){ _mm_lfence(); return __rdtsc(); }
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
struct Pkt{ const uint8_t* p; uint32_t n; };
static vector<uint8_t> g_buf;
static vector<Pkt> g_pkts;
static volatile uint64_t g_sink=0;

static void load(const char* f){
    FILE* fp=fopen(f,"rb"); if(!fp){perror("open");exit(1);}
    fseek(fp,0,SEEK_END); long sz=ftell(fp); fseek(fp,0,SEEK_SET);
    g_buf.resize((size_t)sz);
    if(fread(g_buf.data(),1,(size_t)sz,fp)!=(size_t)sz){ printf("read fail\n"); exit(1); }
    fclose(fp);
    size_t off=24;
    while(off+16<=(size_t)sz){
        uint32_t incl; memcpy(&incl,&g_buf[off+8],4); off+=16;
        if(off+incl>(size_t)sz) break;
        const uint8_t* p=&g_buf[off]; off+=incl;
        if(incl<42||p[12]!=0x08||p[13]!=0x00) continue;
        int ihl=(p[14]&0x0f)*4; uint32_t u=14+ihl;
        if(incl<u+8||p[14+9]!=17) continue;
        uint32_t ml=(uint32_t)((p[u+4]<<8)|p[u+5])-8;
        if(ml<24) continue;
        g_pkts.push_back({p+u+8,ml});
    }
}

// 0=只走域头  1=+解所有 VInt  2=+合约过滤  3=+其他事件域(全量)
template<int MODE>
static uint64_t run(uint32_t target){
    uint64_t s=0;
    for(const auto& pk:g_pkts){
        const uint8_t* p=pk.p+24; const uint8_t* e=pk.p+pk.n;
        bool hit=false;
        while(p+4<=e){
            uint16_t fid; int16_t fs; memcpy(&fid,p,2); memcpy(&fs,p+2,2);
            if(fs<=0) break;
            const uint8_t* b=p+4; p=b+fs; if(p>e) break;
            if(MODE==0){ s+=(uint64_t)(fid+fs); continue; }
            if(fid==0x0003){
                const uint8_t* q=b; int64_t ino=rdv(q);
                if(MODE==1){ s+=(uint64_t)ino; }
                else { hit=(ino==(int64_t)target); }
                continue;
            }
            if(MODE==1){
                if(fid==0x1001){ const uint8_t* q=b; (void)rdv(q); s+=(uint64_t)rdv(q)+(uint64_t)rdv(q); }
                continue;
            }
            if(!hit) continue;
            if(fid==0x1001){ const uint8_t* q=b; (void)rdv(q); s+=(uint64_t)rdv(q)+(uint64_t)rdv(q); }
            else if(MODE==3 && fid==0x1002){ const uint8_t* q=b; s+=(uint64_t)rdv(q)+(uint64_t)rdv(q)+(uint64_t)rdv(q)+(uint64_t)rdv(q); }
        }
    }
    return s;
}

int main(int argc,char**argv){
    if(argc<2){ printf("usage: %s pcap [target]\n",argv[0]); return 1; }
    load(argv[1]);
    uint32_t target = argc>2 ? (uint32_t)strtoul(argv[2],0,10) : 41;
    uint64_t bytes=0; for(const auto&pk:g_pkts) bytes+=pk.n;
    printf("pkts=%zu bytes=%llu avg=%.0fB\n",g_pkts.size(),(unsigned long long)bytes,(double)bytes/(double)g_pkts.size());
    const int N=7;
    auto bench=[&](const char* name,uint64_t(*fn)(uint32_t)){
        uint64_t best=~0ull;
        for(int r=0;r<N;r++){ uint64_t t0=NOW(); uint64_t s=fn(target); uint64_t t1=NOW(); g_sink^=s; if(t1-t0<best) best=t1-t0; }
        printf("%-8s cyc/B=%.3f  ns/B=%.3f  ns/包=%.1f\n",name,
            (double)best/(double)bytes,(double)best/(double)bytes/3.0,(double)best/(double)g_pkts.size()/3.0);
    };
    bench("walk",run<0>);
    bench("decode",run<1>);
    bench("filter",run<2>);
    bench("full",run<3>);
    return 0;
}
