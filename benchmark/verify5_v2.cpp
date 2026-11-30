// verify5_v2.cpp : 解码 pcap → ApplyDelta → 与 synth5 按"实际发出的变更序列"对齐比对
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cmath>
#include <map>
#include <vector>
#include <string>
#include "decode.h"
#include "delta.h"
#include "mirp.h"
#include "book.h"
#include "orderbook.h"
using namespace smdp;

#pragma pack(push,1)
struct MdRec {
    char InstrumentID[16]; char UpdateTime[9]; char _p0[3];
    int32_t TradingDay,ActionDay,UpdateMillisec; int64_t LocalUs;
    double LastPrice,PreSettlementPrice,PreClosePrice,OpenPrice,HighestPrice,LowestPrice;
    double UpperLimitPrice,LowerLimitPrice,Turnover; int32_t Volume,OpenInterest;
    double PreDelta,CurrDelta;
    double BidPrice[5]; int32_t BidVolume[5];
    double AskPrice[5]; int32_t AskVolume[5];
};
#pragma pack(pop)
static const double DBLMAX=1.7976931348623157e308;
static inline bool has(double p,int32_t v){return p<DBLMAX*0.5&&v>0;}
static double tick_of(const std::string& p){
    static const std::map<std::string,double> m={{"au",0.02},{"ag",1},{"cu",10},{"al",5},{"zn",5},{"pb",5},{"ni",10},{"sn",10},
      {"rb",1},{"hc",1},{"ss",5},{"bu",1},{"ru",5},{"sp",2},{"ao",1},{"sc",0.1},{"lu",1},{"nr",5},{"bc",10},{"ec",0.1},
      {"i",0.5},{"m",1},{"y",1},{"p",2},{"j",0.5},{"jm",0.5},{"v",1},{"pp",1},{"eg",1},{"eb",1},
      {"MA",1},{"TA",2},{"SR",1},{"CF",5},{"FG",1},{"SA",1},{"RM",1},{"OI",1},
      {"IF",0.2},{"IH",0.2},{"IC",0.2},{"IM",0.2},{"T",0.005},{"TF",0.005},{"TS",0.002},{"TL",0.01},{"si",5},{"lc",20},{"ps",5}};
    auto it=m.find(p); return it==m.end()?0.01:it->second;
}
struct TI { std::vector<MdRec> r; std::vector<size_t> ch; double codec=0,tick=0.01; };
static std::map<std::string,TI> T;
static bool changed(const MdRec&a,const MdRec&b,double codec,double tick){
    for(int l=0;l<5;++l){
        bool ha=has(a.BidPrice[l],a.BidVolume[l]), hb=has(b.BidPrice[l],b.BidVolume[l]);
        if(ha!=hb) return true;
        if(ha&&(a.BidPrice[l]!=b.BidPrice[l]||a.BidVolume[l]!=b.BidVolume[l])) return true;
        bool ka=has(a.AskPrice[l],a.AskVolume[l]), kb=has(b.AskPrice[l],b.AskVolume[l]);
        if(ka!=kb) return true;
        if(ka&&(a.AskPrice[l]!=b.AskPrice[l]||a.AskVolume[l]!=b.AskVolume[l])) return true;
    }
    if(a.Volume!=b.Volume||a.OpenInterest!=b.OpenInterest) return true;
    if(a.Turnover!=b.Turnover) return true;
    int64_t oa=(a.LastPrice<DBLMAX*0.5)?(int64_t)llround((a.LastPrice-codec)/tick):0;
    int64_t ob=(b.LastPrice<DBLMAX*0.5)?(int64_t)llround((b.LastPrice-codec)/tick):0;
    bool va=(a.LastPrice<DBLMAX*0.5), vb=(b.LastPrice<DBLMAX*0.5); if(va!=vb) return true; if(va&&a.LastPrice!=b.LastPrice) return true; return false;
}
struct St { OrderBook book; double codec=0,tick=0.01,last=0,turn=0; int64_t vol=0,oi=0; size_t k=1; std::string ins; };
static long dbgLo=0,dbgVc=0,dbgTo=0,dbgOi=0;
static std::map<std::string,St> st;
static std::map<int32_t,std::string> ino2ins;
static long cmpN=0,eP=0,eV=0,eO=0,eT=0,eL=0; static bool firstErr=false; static int g_unk=0;

static void compare(St& s){
    auto it=T.find(s.ins); if(it==T.end()) return; TI& t=it->second;
    if(s.k>=t.ch.size()) return;
    const MdRec& g=t.r[t.ch[s.k]];
    if(s.ins=="ru2701"&&s.k<=6) if(0)std::printf("[DBG] k=%zu st(v=%ld oi=%ld t=%.0f l=%.2f) tr(v=%d oi=%d t=%.0f l=%.2f)\n",s.k,(long)s.vol,(long)s.oi,s.turn,s.last,g.Volume,g.OpenInterest,g.Turnover,g.LastPrice);
    bool bad=false;
    auto ckv=[&](int64_t x,int64_t y){ if(x!=y){++eV;bad=true;} };
    for(int l=0;l<5;++l){
        if(has(g.BidPrice[l],g.BidVolume[l])){
            if(std::fabs(s.book.Bid[l].Price-g.BidPrice[l])>1e-6*std::max(1.0,std::fabs(g.BidPrice[l]))){++eP;bad=true;}
            ckv(s.book.Bid[l].Volume,g.BidVolume[l]);
        } else if(s.book.Bid[l].Volume!=0){++eV;bad=true;}
        if(has(g.AskPrice[l],g.AskVolume[l])){
            if(std::fabs(s.book.Ask[l].Price-g.AskPrice[l])>1e-6*std::max(1.0,std::fabs(g.AskPrice[l]))){++eP;bad=true;}
            ckv(s.book.Ask[l].Volume,g.AskVolume[l]);
        } else if(s.book.Ask[l].Volume!=0){++eV;bad=true;}
    }
    ckv(s.vol,g.Volume); ckv(s.oi,(int64_t)g.OpenInterest);
    if(std::fabs(s.turn-g.Turnover)>1e-6*std::max(1.0,std::fabs(g.Turnover))){++eT;bad=true;}
    if(g.LastPrice<DBLMAX*0.5 && std::fabs(s.last-g.LastPrice)>1e-6*std::max(1.0,std::fabs(g.LastPrice))){++eL;bad=true;}
    ++cmpN;
    if(bad&&!firstErr&&s.ins!="au2702"){ firstErr=true;
        std::printf("[MISMATCH] %s k=%zu tick=%.4f truth(vol=%d oi=%d turn=%.3f last=%.4f)\n",s.ins.c_str(),s.k,s.tick,g.Volume,g.OpenInterest,g.Turnover,g.LastPrice);
        std::printf("  state(vol=%ld oi=%ld turn=%.3f last=%.4f)\n",(long)s.vol,(long)s.oi,s.turn,s.last);
        for(int l=0;l<5;++l)
            std::printf("  b%d book(%.4f,%ld) truth(%.4f,%d)\n",l+1,s.book.Bid[l].Price,(long)s.book.Bid[l].Volume,
                has(g.BidPrice[l],g.BidVolume[l])?g.BidPrice[l]:-1.0,g.BidVolume[l]);
        for(int l=0;l<5;++l) std::printf("  a%d book(%.4f,%ld) truth(%.4f,%d)\n",l+1,s.book.Ask[l].Price,(long)s.book.Ask[l].Volume, has(g.AskPrice[l],g.AskVolume[l])?g.AskPrice[l]:-1.0,g.AskVolume[l]);
    }
    ++s.k;
}
struct V {
    std::string cur; St* cs=nullptr; bool pending=false; int8_t type=0;
    void flush(){ if(pending&&cs) compare(*cs); pending=false; }
    void OnDomain(const DomainRef& d){
        { static int dcd=0; if(dcd<34){++dcd; if(0)std::printf("[D] %04x sz=%d\n",(uint16_t)d.FieldID,d.FieldSize);} }
        switch((uint16_t)d.FieldID){
        case 0x0003:{ flush();
            ContractDeltaHead h{}; if(DecodeContractHead(d,h)<0) return;
            auto it=ino2ins.find((int32_t)h.InstrumentNo); if(it==ino2ins.end()){ if(g_unk<5){++g_unk; if(0)std::printf("[UNK] ino=%lld\n",(long long)h.InstrumentNo);} cs=nullptr; return; }
            cur=it->second; { static int kc=0; if(kc<14){++kc; if(0)std::printf("[V] %s cn=%lld\n",cur.c_str(),(long long)h.ChangeNo);} } cs=&st[cur]; pending=true; } break;
        case 0x1001:{ if(type!=0x01) return; if(!cs) return; PriceLevelDelta lv{};
            if(DecodePriceLevelDelta(d,lv)>=0) cs->book.ApplyDelta(lv,cs->codec,cs->tick); } break;
        case 0x1002:{ if(type!=0x01) return; if(!cs) return; TradeSummary ts{};
            if(DecodeTradeSummary(d,ts)>=0){ { static int vcx=0; if(vcx<14){++vcx; if(0)std::printf("[V] %s vc=%ld oi=%ld\n",cs->ins.c_str(),(long)ts.VolumeChange,(long)ts.OpenInterestChange);} }
                dbgLo=ts.LastPriceOffset; dbgVc=ts.VolumeChange; dbgTo=ts.TurnoverOffset; dbgOi=ts.OpenInterestChange;
                cs->vol+=ts.VolumeChange; cs->oi+=ts.OpenInterestChange;
                cs->turn+=(double)ts.VolumeChange*cs->codec+(double)ts.TurnoverOffset*cs->tick;
                cs->last=cs->codec+(double)ts.LastPriceOffset*cs->tick;
            } } break;
        case 0x0101:{ ContractInfo ci{}; if(d.FieldSize>=(int)sizeof(ci)) std::memcpy(&ci,d.Body,sizeof ci);
            std::string ins(ci.InstrumentID); St& s=st[ins]; s.ins=ins; s.codec=ci.CodecPrice;
            s.tick=ci.PriceTick>0?ci.PriceTick:0.01; s.k=0; ino2ins[ci.InstrumentNo]=ins; cur=ins; cs=&s; pending=false; } break;
        case 0x0102:{ TradeMarketData md{}; if(d.FieldSize>=(int)sizeof(md)) std::memcpy(&md,d.Body,sizeof md);
            St& s=st[cur]; if(cur=="ru2701") if(0)std::printf("[SNAP] vol=%d\n",md.Volume); s.vol=md.Volume; s.oi=(int64_t)llround(md.OpenInterest);
            s.turn=md.Turnover; s.last=md.LastPrice; s.k=1; cs=&s; pending=false; } break;
        case 0x0103:{ if(!cs) return; PriceBookLevel lv{};
            if(DecodePriceBookLevel(d,lv)) cs->book.LoadSnapshot(OBLevel{(double)lv.Price,(int64_t)lv.Volume}, lv.Direction); } break;
        }
    }
};
static size_t udp_payload(const uint8_t* f,size_t len,const uint8_t** out){
    if(len<34) return 0; size_t o=12; uint16_t et=(uint16_t)((f[o]<<8)|f[o+1]); o+=2;
    if(et==0x8100){ et=(uint16_t)((f[o+2]<<8)|f[o+3]); o+=4; }
    if(et!=0x0800) return 0;
    const uint8_t* ip=f+o; size_t ihl=(ip[0]&0x0f)*4; if(ip[9]!=17) return 0;
    size_t u=o+ihl; if(u+8>len) return 0; *out=f+u+8; return len-(u+8);
}
int main(int argc,char** argv){
    const char* pcap=argc>1?argv[1]:"/tmp/mirp5_v3.pcap";
    const char* bin =argc>2?argv[2]:"synth5_64.bin";
    FILE* fb=fopen(bin,"rb"); if(!fb){perror(bin);return 1;}
    struct FH{char m[8];uint32_t v,r,c;} fh{}; if(fread(&fh,1,sizeof fh,fb)!=sizeof fh)return 1;
    for(uint32_t i=0;i<fh.c;++i){ MdRec r; if(fread(&r,1,sizeof r,fb)!=sizeof r)break; T[std::string(r.InstrumentID)].r.push_back(r); }
    fclose(fb);
    for(auto& kv:T){ TI& t=kv.second; auto& v=t.r;
        t.codec=has(v[0].BidPrice[0],v[0].BidVolume[0])?v[0].BidPrice[0]:v[0].LastPrice;
        t.tick=tick_of(kv.first.substr(0,2));
        t.ch.push_back(0);
        for(size_t i=1;i<v.size();++i) if(changed(v[i-1],v[i],t.codec,t.tick)) t.ch.push_back(i); }
    std::printf("truth contracts=%zu recs=%u\n",T.size(),fh.c);

    FILE* fp=fopen(pcap,"rb"); if(!fp){perror(pcap);return 1;}
    struct GH{uint32_t a,b,c,d;uint32_t snap,link;} gh{};
    if(fread(&gh,1,sizeof gh,fp)!=sizeof gh)return 1;
    long npkt=0; V v; std::vector<uint8_t> buf;
    for(;;){
        struct PH{uint32_t s,us,incl,orig;} ph{};
        if(fread(&ph,1,sizeof ph,fp)!=sizeof ph) break;
        buf.resize(ph.incl?ph.incl:1);
        if(fread(buf.data(),1,ph.incl,fp)!=ph.incl) break;
        const uint8_t* pl=nullptr; size_t pll=udp_payload(buf.data(),ph.incl,&pl); if(!pll) continue;
        MirpHeader h; if(ParseMirpHeader(pl,pll,h)!=0) continue;
        ++npkt;
        v.type=h.TypeID; IterateDomainsT(pl+sizeof(MirpHeader),h.Length,v);
        v.flush();
    }
    fclose(fp);
    std::printf("pkts=%ld compares=%ld | err price=%ld vol=%ld oi=%ld turn=%ld last=%ld\n",
                npkt,cmpN,eP,eV,eO,eT,eL);
    return (eP||eV||eO||eT||eL)?1:0;
}
