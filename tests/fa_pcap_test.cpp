// 离线回放：同一个进程内先后喂 plain 与 dup/reorder 语料，
// 校验装配器输出集合完全一致（无丢包、无跨轮干扰）
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include "feed_assembler.h"
using namespace smdp;

static std::vector<uint8_t> load(const char* p){
    FILE* f=fopen(p,"rb"); if(!f){ perror(p); return {}; }
    fseek(f,0,SEEK_END); long n=ftell(f); fseek(f,0,SEEK_SET);
    std::vector<uint8_t> v((size_t)n); if(fread(v.data(),1,(size_t)n,f)!=(size_t)n) v.clear(); fclose(f); return v;
}
struct Res{ uint64_t sink=0, emitted=0, bytes=0, ticks=0, nonmono=0; int64_t last=-1; };

static void run(const std::vector<uint8_t>& d, Res& r){
    FeedAssembler fa; fa.set_topic(1000);
    size_t off=24;
    while(off+16<=d.size()){
        uint32_t incl; memcpy(&incl,d.data()+off+8,4); off+=16;
        if(off+incl>d.size()) break;
        const uint8_t* p=d.data()+off; off+=incl;
        if(incl<42 || p[12]!=0x08 || p[13]!=0x00) continue;
        int ihl=(p[14]&0x0f)*4; if(ihl<20) continue;
        int u=14+ihl; if((int)incl<u+8) continue;
        if(p[14+9]!=17) continue;
        uint32_t ulen=(uint32_t)((p[u+4]<<8)|p[u+5]);
        uint32_t ml=ulen-8; if(ml<24||ml>1232) continue;
        fa.push(p+u+8, ml, [&](const uint8_t* pkt,uint32_t len,bool end,int64_t no){
            uint64_t h=1469598103934665603ull;
            for(uint32_t i=0;i<len;i++){ h ^= pkt[i]; h *= 1099511628211ull; }
            r.sink ^= h; r.emitted++; r.bytes+=len;
            if(no<=r.last) r.nonmono++;
            r.last=no;
            if(end) r.ticks++;
        });
    }
    printf("emitted=%llu bytes=%llu ticks=%llu nonmono=%llu sink=%llu\n",
        (unsigned long long)r.emitted,(unsigned long long)r.bytes,
        (unsigned long long)r.ticks,(unsigned long long)r.nonmono,(unsigned long long)r.sink);
}
int main(int argc,char**argv){
    if(argc<3){ fprintf(stderr,"usage: %s plain.pcap dupreorder.pcap\n",argv[0]); return 1; }
    auto a=load(argv[1]); auto b=load(argv[2]);
    if(a.empty()||b.empty()) return 1;
    Res r1,r2;
    printf("[plain]\n"); run(a,r1);
    printf("[dup+reorder]\n"); run(b,r2);
    bool ok = (r1.sink==r2.sink) && (r1.emitted==r2.emitted) && r1.nonmono==0 && r2.nonmono==0;
    printf("%s\n", ok?"PASS":"FAIL");
    return ok?0:1;
}
