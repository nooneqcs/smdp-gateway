// verify5_v1.cpp : 解 /tmp/mirp5_v3.pcap → ApplyDelta 累加 → 与 synth5_64.bin 逐字段比对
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

struct St { Book book; double codec=0,tick=0.01,last=0,turn=0; int64_t vol=0,oi=0;
            size_t truthIdx=1; std::string ins; };
static std::map<std::string,St> st;
static std::map<int32_t,std::string> ino2ins;
static std::map<std::string,std::vector<MdRec>> truth;

static long cmpCount=0, errPrice=0, errVol=0, errOi=0, errTurn=0, errLast=0; static bool firstErr=false;

static void compare(St& s){
    if(s.ins.empty()) return;
    auto it=truth.find(s.ins); if(it==truth.end()) return;
    auto& v=it->second; if(s.truthIdx>=v.size()) return;
    const MdRec& t=v[s.truthIdx];
    bool bad=false;
    auto chkP=[&](double a,double b){ if(std::fabs(a-b)>1e-6*std::max(1.0,std::fabs(b))) {++errPrice; bad=true;} };
    auto chkV=[&](int64_t a,int64_t b){ if(a!=b){++errVol; bad=true;} };
    for(int l=0;l<5;++l){
        if(has(t.BidPrice[l],t.BidVolume[l])){ chkP(s.book.Bid[l].Price,t.BidPrice[l]); chkV(s.book.Bid[l].Volume,t.BidVolume[l]); }
        else { if(s.book.Bid[l].Volume!=0){++errVol;bad=true;} }
        if(has(t.AskPrice[l],t.AskVolume[l])){ chkP(s.book.Ask[l].Price,t.AskPrice[l]); chkV(s.book.Ask[l].Volume,t.AskVolume[l]); }
        else { if(s.book.Ask[l].Volume!=0){++errVol;bad=true;} }
    }
    if(s.vol!=(int64_t)t.Volume){++errVol;bad=true;}
    if(s.oi!=(int64_t)t.OpenInterest){++errOi;bad=true;}
    if(std::fabs(s.turn-t.Turnover)>1e-6*std::max(1.0,std::fabs(t.Turnover))){++errTurn;bad=true;}
    if(t.LastPrice<DBLMAX*0.5 && std::fabs(s.last-t.LastPrice)>1e-6*std::max(1.0,std::fabs(t.LastPrice))){++errLast;bad=true;}
    ++cmpCount; ++s.truthIdx;
    if(bad&&!firstErr){ firstErr=true;
        std::printf("[MISMATCH] %s idx=%zu truth vol=%d oi=%d turn=%.6f last=%.4f\n",
                    s.ins.c_str(),s.truthIdx-1,t.Volume,t.OpenInterest,t.Turnover,t.LastPrice);
        for(int l=0;l<5;++l) std::printf("  bid%d book(%.6f,%ld) truth(%.6f,%d)\n",l+1,s.book.Bid[l].Price,(long)s.book.Bid[l].Volume,
            has(t.BidPrice[l],t.BidVolume[l])?t.BidPrice[l]:-1.0,t.BidVolume[l]);
        for(int l=0;l<5;++l) std::printf("  ask%d book(%.6f,%ld) truth(%.6f,%d)\n",l+1,s.book.Ask[l].Price,(long)s.book.Ask[l].Volume,
            has(t.AskPrice[l],t.AskVolume[l])?t.AskPrice[l]:-1.0,t.AskVolume[l]);
        std::printf("  state vol=%ld oi=%ld turn=%.6f last=%.4f\n",(long)s.vol,(long)s.oi,s.turn,s.last);
    }
}

struct V {
    std::string curIns; int64_t curChange=0; bool pending=false; St* cs=nullptr;
    void flush(){ if(pending&&cs) compare(*cs); pending=false; }
    void OnDomain(const DomainRef& d){
        if(d.FieldID==0x0003){
            flush();
            ContractDeltaHead h{}; if(DecodeContractHead(d,h)<0) return;
            auto it=ino2ins.find((int32_t)h.InstrumentNo); if(it==ino2ins.end()) return;
            curIns=it->second; curChange=h.ChangeNo; cs=&st[curIns]; pending=true;
        } else if(d.FieldID==0x1001){
            if(!cs) return; PriceLevelDelta lv{};
            if(DecodePriceLevelDelta(d,lv)<0) cs->book.ApplyDelta(lv,cs->codec,cs->tick);
        } else if(d.FieldID==0x1002){
            if(!cs) return; TradeSummary ts{};
            if(DecodeTradeSummary(d,ts)<0){
                cs->vol+=ts.VolumeChange; cs->oi+=ts.OpenInterestChange;
                cs->turn += (double)ts.VolumeChange*cs->codec + (double)ts.TurnoverOffset*cs->tick;
                if(ts.LastPriceOffset!=0) cs->last=cs->codec+(double)ts.LastPriceOffset*cs->tick;
            }
        } else if(d.FieldID==0x0101){
            ContractInfo ci{}; if(d.FieldSize==(int)sizeof(ci)) std::memcpy(&ci,d.Body,sizeof ci);
            std::string ins(ci.InstrumentID); St& s=st[ins]; s.ins=ins; s.codec=ci.CodecPrice; s.tick=ci.PriceTick>0?ci.PriceTick:0.01;
            s.truthIdx=0; ino2ins[ci.InstrumentNo]=ins;
            curIns=ins; cs=&s; pending=false;      // 快照不立即比对，等 0x0102
        } else if(d.FieldID==0x0102){
            TradeMarketData md{}; if(d.FieldSize==(int)sizeof(md)) std::memcpy(&md,d.Body,sizeof md);
            curIns.assign(md.InstrumentNo? curIns:"");
            St& s=st[curIns]; s.ins=curIns; s.vol=md.Volume; s.oi=(int64_t)llround(md.OpenInterest);
            s.turn=md.Turnover; s.last=md.LastPrice; s.truthIdx=1; cs=&s; pending=false;
        } else if(d.FieldID==0x0103){
            PriceBookLevel lv{}; if(d.FieldSize==(int)sizeof(lv)) std::memcpy(&lv,d.Body,sizeof lv);
            if(cs) cs->book.LoadSnapshotLevel(lv);
        }
    }
};

static size_t udp_payload(const uint8_t* f,size_t len,const uint8_t** out){
    if(len<34) return 0; size_t o=12; uint16_t et; et=(uint16_t)((f[o]<<8)|f[o+1]); o+=2;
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
    for(uint32_t i=0;i<fh.c;++i){ MdRec r; if(fread(&r,1,sizeof r,fb)!=sizeof r)break;
        truth[std::string(r.InstrumentID)].push_back(r); }
    fclose(fb);
    std::printf("truth contracts=%zu recs=%u\n",truth.size(),fh.c);

    FILE* fp=fopen(pcap,"rb"); if(!fp){perror(pcap);return 1;}
    struct GH{uint32_t a,b,c,d;uint32_t snap,link;} gh{};
    if(fread(&gh,1,sizeof gh,fp)!=sizeof gh)return 1;
    long npkt=0; V v; std::vector<uint8_t> buf;
    for(;;){
        struct PH{uint32_t s,us,incl,orig;} ph{};
        if(fread(&ph,1,sizeof ph,fp)!=sizeof ph) break;
        if(ph.incl>1514){ buf.resize(ph.incl); if(fread(buf.data(),1,ph.incl,fp)!=ph.incl)break; }
        else { buf.resize(ph.incl?ph.incl:1); if(fread(buf.data(),1,ph.incl,fp)!=ph.incl)break; }
        const uint8_t* pl=nullptr; size_t pll=udp_payload(buf.data(),ph.incl,&pl); if(!pll) continue;
        MirpHeader h; if(ParseMirpHeader(pl,pll,h)!=0) continue;
        ++npkt;
        IterateDomainsT(pl+sizeof(MirpHeader),h.Length,v);
        v.flush();
    }
    fclose(fp);
    std::printf("pkts=%ld compares=%ld | err price=%ld vol=%ld oi=%ld turn=%ld last=%ld\n",
                npkt,cmpCount,errPrice,errVol,errOi,errTurn,errLast);
    return (errPrice||errVol||errOi||errTurn||errLast)?1:0;
}
