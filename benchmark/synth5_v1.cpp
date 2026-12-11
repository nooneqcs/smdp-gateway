// synth5_v1.cpp : check 档位分布 / make 把 1 档扩成 5 档（标 SYNTH5）
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cstddef>
#include <cmath>
#include <string>
#include <map>

#pragma pack(push,1)
struct FileHdr { char magic[8]; uint32_t ver, recSize, recCount; };
struct MdRec {
    char InstrumentID[16]; char UpdateTime[9]; char _p0[3];
    int32_t TradingDay, ActionDay, UpdateMillisec; int64_t LocalUs;
    double LastPrice, PreSettlementPrice, PreClosePrice, OpenPrice, HighestPrice, LowestPrice;
    double UpperLimitPrice, LowerLimitPrice, Turnover; int32_t Volume, OpenInterest;
    double PreDelta, CurrDelta;
    double BidPrice[5]; int32_t BidVolume[5];
    double AskPrice[5]; int32_t AskVolume[5];
};
#pragma pack(pop)
static_assert(sizeof(MdRec)==264,"rec");
static const double DBLMAX=1.7976931348623157e308;
static const std::map<std::string,double> g_optTick = {
#include "opt_tick.inc"
};

static uint64_t S=12345;
static double rnd(){ S=S*6364136223846793005ull+1442695040888963407ull; return ((S>>33)&0xFFFFFF)/16777216.0; }
static std::string prod(const char* id){ std::string s; for(;*id&&!(*id>='0'&&*id<='9');++id) s+=*id; return s; }
static double tick_of(const std::string& p){
    static const std::map<std::string,double> m={
      {"au",0.02},{"ag",1},{"cu",10},{"al",5},{"zn",5},{"pb",5},{"ni",10},{"sn",10},
      {"rb",1},{"hc",1},{"ss",5},{"bu",1},{"ru",5},{"sp",2},{"ao",1},{"fu",1},{"br",1},{"wr",1},
      {"sc",0.1},{"lu",1},{"nr",5},{"bc",10},{"ec",0.1},
      {"i",0.5},{"m",1},{"y",1},{"p",2},{"j",0.5},{"jm",0.5},{"v",1},{"pp",1},{"eg",1},{"eb",1},
      {"MA",1},{"TA",2},{"SR",1},{"CF",5},{"FG",1},{"SA",1},{"RM",1},{"OI",1},{"AP",1},{"CJ",5},{"UR",1},{"SF",5},{"SM",2},{"ZC",0.2},
      {"IF",0.2},{"IH",0.2},{"IC",0.2},{"IM",0.2},{"T",0.005},{"TF",0.005},{"TS",0.002},{"TL",0.01},
      {"si",5},{"lc",20},{"ps",5}};
    auto it=m.find(p); return it==m.end()?0.01:it->second;
}
static double snap(double v,double t){ double q=std::nearbyint(v/t); return std::round(q*t*1e6)/1e6; }
static int level_count(const double* pr,const int32_t* vo){
    int k=0; for(int j=0;j<5;++j){ if(pr[j]<DBLMAX*0.5&&vo[j]>0)++k; else break; } return k; }

int main(int argc,char** argv){
    if(argc<3){ std::printf("usage: %s check <in>\n       %s make <in> <out>\n",argv[0],argv[0]); return 1; }
    std::string mode=argv[1];
    FILE* fi=std::fopen(argv[2],"rb"); if(!fi){ std::printf("open in failed\n"); return 1; }
    FileHdr h{}; if(std::fread(&h,1,sizeof h,fi)!=sizeof h) return 1;
    const uint32_t n=h.recCount; const size_t R=sizeof(MdRec);
    if(mode=="check"){
        std::map<int,uint32_t> hist; int best=0;
        MdRec b;
        for(uint32_t i=0;i<n;++i){ if(std::fread(&b,1,R,fi)!=R) break;
            int m=std::min(level_count(b.BidPrice,b.BidVolume),level_count(b.AskPrice,b.AskVolume));
            hist[m]++; if(m>best)best=m; }
        std::printf("n=%u magic=%.6s minlevels:",n,h.magic);
        for(auto&kv:hist) std::printf(" %d:%u",kv.first,kv.second);
        std::printf("  max=%d\n",best);
        return 0;
    }
    if(argc<4){ std::printf("make needs out\n"); return 1; }
    FILE* fo=std::fopen(argv[3],"wb+"); if(!fo){ std::printf("open out failed\n"); return 1; }
    FileHdr oh=h; std::memset(oh.magic,0,8); std::memcpy(oh.magic,"SYNTH5",6); oh.ver=2;
    std::fwrite(&oh,1,sizeof oh,fo);
    std::fseek(fi,sizeof(FileHdr),SEEK_SET);
    static const double dec[4]={0.80,0.60,0.45,0.30};
    uint32_t got5=0; MdRec r;
    for(uint32_t i=0;i<n;++i){
        if(std::fread(&r,1,R,fi)!=R) break;
        double t = g_optTick.count(std::string(r.InstrumentID))? g_optTick.at(std::string(r.InstrumentID)) : tick_of(prod(r.InstrumentID));
        if(level_count(r.BidPrice,r.BidVolume)>=1){
            double p0=r.BidPrice[0]; int v0=r.BidVolume[0];
            for(int k=1;k<5;++k){ r.BidPrice[k]=snap(p0-k*t,t);
                int v=(int)std::floor(v0*dec[k-1]+rnd()*2.0); r.BidVolume[k]=v<1?1:v; } }
        if(level_count(r.AskPrice,r.AskVolume)>=1){
            double p0=r.AskPrice[0]; int v0=r.AskVolume[0];
            for(int k=1;k<5;++k){ r.AskPrice[k]=snap(p0+k*t,t);
                int v=(int)std::floor(v0*dec[k-1]+rnd()*2.0); r.AskVolume[k]=v<1?1:v; } }
        if(std::min(level_count(r.BidPrice,r.BidVolume),level_count(r.AskPrice,r.AskVolume))>=5)++got5;
        std::fwrite(&r,1,R,fo);
    }
    std::fseek(fo,offsetof(FileHdr,recCount),SEEK_SET); std::fwrite(&n,4,1,fo);
    std::fclose(fo); std::fclose(fi);
    std::printf("done n=%u full5=%u -> %s\n",n,got5,argv[3]);
    return 0;
}
