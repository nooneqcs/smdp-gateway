// bin2wire5_v3.cpp : 264B 录制 → 真实形态: 主题级快照(0x32, 可拆包) + 按切片组包的增量(0x01, ≤1208B)
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <cmath>
#include <string>
#include <vector>
#include <map>
#include <algorithm>
#include <sys/socket.h>
#include <linux/if_packet.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <arpa/inet.h>
#include <unistd.h>
#include "wire_frame.h"
#include "encode_fast.h"
#include "mirp.h"
using namespace smdp;

#pragma pack(push,1)
struct FileHdr { char magic[8]; uint32_t ver,recSize,recCount; };
struct MdRec {
    char InstrumentID[16]; char UpdateTime[9]; char _p0[3];
    int32_t TradingDay,ActionDay,UpdateMillisec; int64_t LocalUs;
    double LastPrice,PreSettlementPrice,PreClosePrice,OpenPrice,HighestPrice,LowestPrice;
    double UpperLimitPrice,LowerLimitPrice,Turnover; int32_t Volume,OpenInterest;
    double PreDelta,CurrDelta;
    double BidPrice[5]; int32_t BidVolume[5];
    double AskPrice[5]; int32_t AskVolume[5];
};
struct Info0101 { char InstrumentID[31],UnderlyingInstrID[31],ProductClass;
    double StrikePrice; char OptionsType; int32_t VolumeMultiple; double UnderlyingMultiple;
    int32_t IsTrading; char CurrencyID[4]; double PriceTick,CodecPrice; int32_t InstrumentNo; };
struct Snap0102 { int32_t InstrumentNo; double LastPrice; int32_t Volume; double Turnover,OpenInterest;
    double HighestPrice,LowestPrice,OpenPrice,ClosePrice,SettlementPrice;
    double UpperLimitPrice,LowerLimitPrice,PreSettlementPrice,PreClosePrice,PreOpenInterest;
    double PreDelta,CurrDelta; char ActionDay[9],UpdateTime[9]; int32_t UpdateMilliSec,ChangeNo; };
struct Lvl0103 { int32_t InstrumentNo; char Direction; double Price; int32_t Volume; };
#pragma pack(pop)
static_assert(sizeof(MdRec)==264,"a"); static_assert(sizeof(Info0101)==112,"b");
static_assert(sizeof(Snap0102)==154,"c"); static_assert(sizeof(Lvl0103)==17,"d");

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
struct CState { int64_t ino=0,changeNo=0; double codec=0,tick=0.01; bool needSnap=true;
    double bp[5]={},ap[5]={}; int32_t bv[5]={},av[5]={}; double lastTurn=0; int64_t lastVol=0,lastOI=0; };

static uint8_t* emit_lvl(uint8_t* p,char ev,char md,int lvl,double price,double codec,double tick,int32_t vol){
    uint8_t* sz; p=fastenc::BeginDomain(p,0x1001,&sz); *p++=ev; *p++=md;
    p=fastenc::PutVInt(p,lvl); p=fastenc::PutVInt(p,(int64_t)llround((price-codec)/tick));
    p=fastenc::PutVInt(p,vol); return fastenc::EndDomain(p,sz);
}
static uint32_t secs_of_day(const char* hhmmss){
    int h=0,m=0,s=0; sscanf(hhmmss,"%d:%d:%d",&h,&m,&s); return (uint32_t)(h*3600+m*60+s); }
static uint16_t days_1980(int ymd){
    struct tm t{}; t.tm_year=ymd/10000-1900; t.tm_mon=(ymd/100%100)-1; t.tm_mday=ymd%100;
    time_t x=timegm(&t); return (uint16_t)((x-315532800)/86400); }

// 快照报文的前导四域
static uint8_t* put_snap_prefix(uint8_t* p,int32_t snapNo,int32_t pktno,uint16_t ms,uint32_t secs,uint16_t phase,uint16_t topic){
    uint8_t* sz;
    p=fastenc::BeginDomain(p,0x1001,&sz); memcpy(p,&topic,2); p+=2; memcpy(p,&snapNo,4); p+=4; p=fastenc::EndDomain(p,sz);
    p=fastenc::BeginDomain(p,0x1003,&sz); int32_t dep=5; memcpy(p,&dep,4); p+=4; *p++='0'; memset(p,0,32); p+=32; p=fastenc::EndDomain(p,sz);
    p=fastenc::BeginDomain(p,0x1002,&sz);
    char d[9]={0}; snprintf(d,9,"%08d",0); memcpy(p,d,9); p+=9; memcpy(p,d,9); p+=9;
    int32_t m=(int32_t)ms; memcpy(p,&m,4); p+=4; p=fastenc::EndDomain(p,sz);
    (void)secs;(void)phase;
    p=fastenc::BeginDomain(p,0x1004,&sz); memcpy(p,&pktno,4); p+=4; p=fastenc::EndDomain(p,sz);
    return p;
}
// 快照报文的前导域（带日期/时间）
static uint8_t* put_snap_prefix2(uint8_t* p,int32_t snapNo,int32_t pktno,int ymd,const char* hhmmss,uint16_t ms){
    uint8_t* sz; int16_t topic=1001;
    p=fastenc::BeginDomain(p,0x1001,&sz); memcpy(p,&topic,2); p+=2; memcpy(p,&snapNo,4); p+=4; p=fastenc::EndDomain(p,sz);
    p=fastenc::BeginDomain(p,0x1003,&sz); int32_t dep=5; memcpy(p,&dep,4); p+=4; *p++='0'; memset(p,0,32); p+=32; p=fastenc::EndDomain(p,sz);
    p=fastenc::BeginDomain(p,0x1002,&sz);
    char d[9]={0},t[9]={0}; snprintf(d,9,"%08d",ymd); snprintf(t,9,"%.8s",hhmmss);
    memcpy(p,d,9); p+=9; memcpy(p,t,9); p+=9; int32_t m=(int32_t)ms; memcpy(p,&m,4); p+=4;
    p=fastenc::EndDomain(p,sz);
    p=fastenc::BeginDomain(p,0x1004,&sz); memcpy(p,&pktno,4); p+=4; p=fastenc::EndDomain(p,sz);
    return p;
}
// 一个合约的快照串: 0x0101 + 0x0102 + N×0x0103
static size_t build_snap_str(uint8_t* out,const MdRec& r,CState& s){
    uint8_t* p=out; uint8_t* sz;
    Info0101 ci{}; strncpy(ci.InstrumentID,r.InstrumentID,30); ci.InstrumentNo=(int32_t)s.ino;
    ci.PriceTick=s.tick; ci.CodecPrice=s.codec; ci.VolumeMultiple=1; ci.IsTrading=1;
    p=fastenc::BeginDomain(p,0x0101,&sz); memcpy(p,&ci,112); p+=112; p=fastenc::EndDomain(p,sz);
    Snap0102 q{}; q.InstrumentNo=(int32_t)s.ino;
    q.LastPrice=(r.LastPrice<DBLMAX*0.5)?r.LastPrice:0.0;
    q.Volume=r.Volume; q.Turnover=r.Turnover; q.OpenInterest=r.OpenInterest;
    q.HighestPrice=r.HighestPrice; q.LowestPrice=r.LowestPrice; q.OpenPrice=r.OpenPrice;
    q.UpperLimitPrice=r.UpperLimitPrice; q.LowerLimitPrice=r.LowerLimitPrice;
    q.PreSettlementPrice=r.PreSettlementPrice; q.PreClosePrice=r.PreClosePrice;
    q.PreDelta=r.PreDelta; q.CurrDelta=r.CurrDelta;
    snprintf(q.ActionDay,9,"%08d",r.ActionDay); memcpy(q.UpdateTime,r.UpdateTime,9);
    q.UpdateMilliSec=r.UpdateMillisec; q.ChangeNo=(int32_t)++s.changeNo;
    p=fastenc::BeginDomain(p,0x0102,&sz); memcpy(p,&q,154); p+=154; p=fastenc::EndDomain(p,sz);
    for(int l=0;l<5;++l){ if(!has(r.BidPrice[l],r.BidVolume[l]))continue;
        Lvl0103 e{(int32_t)s.ino,'0',r.BidPrice[l],r.BidVolume[l]};
        p=fastenc::BeginDomain(p,0x0103,&sz); memcpy(p,&e,17); p+=17; p=fastenc::EndDomain(p,sz);}
    for(int l=0;l<5;++l){ if(!has(r.AskPrice[l],r.AskVolume[l]))continue;
        Lvl0103 e{(int32_t)s.ino,'1',r.AskPrice[l],r.AskVolume[l]};
        p=fastenc::BeginDomain(p,0x0103,&sz); memcpy(p,&e,17); p+=17; p=fastenc::EndDomain(p,sz);}
    return (size_t)(p-out);
}
// 增量串: 无变化返回 0
static size_t build_delta_str(uint8_t* out,const MdRec& r,CState& s){
    char evb[5], eva[5]; int chg=0;
    for(int l=0;l<5;++l){
        bool nc=has(r.BidPrice[l],r.BidVolume[l]), oc=has(s.bp[l],s.bv[l]);
        if(nc&&!oc){evb[l]='1';++chg;} else if(!nc&&oc){evb[l]='3';++chg;}
        else if(nc&&oc&&(r.BidPrice[l]!=s.bp[l]||r.BidVolume[l]!=s.bv[l])){evb[l]='2';++chg;}
        else evb[l]=0;
        bool na=has(r.AskPrice[l],r.AskVolume[l]), oa=has(s.ap[l],s.av[l]);
        if(na&&!oa){eva[l]='1';++chg;} else if(!na&&oa){eva[l]='3';++chg;}
        else if(na&&oa&&(r.AskPrice[l]!=s.ap[l]||r.AskVolume[l]!=s.av[l])){eva[l]='2';++chg;}
        else eva[l]=0;
    }
    int64_t vc=(int64_t)r.Volume-s.lastVol, oi=(int64_t)r.OpenInterest-s.lastOI;
    double td=r.Turnover-s.lastTurn;
    int64_t lo=(r.LastPrice<DBLMAX*0.5)?(int64_t)llround((r.LastPrice-s.codec)/s.tick):0;
    bool lastChg = (r.LastPrice<DBLMAX*0.5) && (lo!=0);
    bool sum = vc||oi||td!=0.0||lastChg;
    if(!chg && !sum) return 0;

    uint8_t* p=out; uint8_t* sz;
    p=fastenc::BeginDomain(p,0x0003,&sz);
    p=fastenc::PutVInt(p,s.ino); p=fastenc::PutVInt(p,++s.changeNo); p=fastenc::EndDomain(p,sz);
    for(int l=0;l<5;++l){
        if(!evb[l]) continue;
        int32_t vol = (evb[l]=='3')?0:r.BidVolume[l];
        double  px  = (evb[l]=='3')?s.bp[l]:r.BidPrice[l];
        p=emit_lvl(p,evb[l],'0',l+1,px,s.codec,s.tick,vol);
    }
    for(int l=0;l<5;++l){
        if(!eva[l]) continue;
        int32_t vol = (eva[l]=='3')?0:r.AskVolume[l];
        double  px  = (eva[l]=='3')?s.ap[l]:r.AskPrice[l];
        p=emit_lvl(p,eva[l],'1',l+1,px,s.codec,s.tick,vol);
    }
    if(sum){
        int64_t to=(int64_t)llround((td-(double)vc*s.codec)/s.tick);
        p=fastenc::BeginDomain(p,0x1002,&sz);
        p=fastenc::PutVInt(p,lo); p=fastenc::PutVInt(p,vc); p=fastenc::PutVInt(p,to); p=fastenc::PutVInt(p,oi);
        p=fastenc::EndDomain(p,sz);
    }
    return (size_t)(p-out);
}
static void commit(CState& s,const MdRec& r){
    for(int l=0;l<5;++l){ s.bp[l]=r.BidPrice[l]; s.bv[l]=r.BidVolume[l]; s.ap[l]=r.AskPrice[l]; s.av[l]=r.AskVolume[l]; }
    s.lastVol=r.Volume; s.lastOI=r.OpenInterest; s.lastTurn=r.Turnover; s.needSnap=false;
}

#define MAXBODY 1208
int main(int argc,char** argv){
    const char* bin=argc>1?argv[1]:"synth5_64.bin";
    const char* dev="enp2s0"; const char* pcapOut=nullptr; double rate=0; long limit=0;
    uint8_t dmac[6]={0xff,0xff,0xff,0xff,0xff,0xff}, dip[4]={239,0,0,1};
    for(int i=2;i<argc;i++){
        if(!strncmp(argv[i],"--dev=",6))dev=argv[i]+6;
        else if(!strncmp(argv[i],"--pcap=",7))pcapOut=argv[i]+7;
        else if(!strncmp(argv[i],"--rate=",7))rate=atof(argv[i]+7);
        else if(!strncmp(argv[i],"--limit=",8))limit=atol(argv[i]+8);
    }
    FILE* fi=fopen(bin,"rb"); if(!fi){perror(bin);return 1;}
    FileHdr fh{}; if(fread(&fh,1,sizeof fh,fi)!=sizeof fh)return 1;
    printf("load=%s n=%u rec=%u\n",bin,fh.recCount,fh.recSize);
    if(fh.recSize!=sizeof(MdRec))return 1;
    long N = limit? std::min<long>(limit,fh.recCount) : fh.recCount;
    std::vector<MdRec> recs(N);
    if(fread(recs.data(),sizeof(MdRec),N,fi)!= (size_t)N){printf("short read\n");return 1;}

    FILE* pf=nullptr; int fd=-1; sockaddr_ll sll{}; uint8_t smac[6]={0};
    if(pcapOut){ pf=fopen(pcapOut,"wb");
        struct H{uint32_t m;uint16_t a,b;int32_t tz;uint32_t s,snap,l;} h{};
        h.m=0xa1b2c3d4;h.a=2;h.b=4;h.snap=65535;h.l=1; fwrite(&h,sizeof h,1,pf);
    } else {
        char pa[128]; snprintf(pa,sizeof pa,"/sys/class/net/%s/address",dev);
        FILE* f=fopen(pa,"r"); if(!f)return 1;
        unsigned a,b,c,d,e,g; if(fscanf(f,"%x:%x:%x:%x:%x:%x",&a,&b,&c,&d,&e,&g)!=6)return 1; fclose(f);
        smac[0]=a;smac[1]=b;smac[2]=c;smac[3]=d;smac[4]=e;smac[5]=g;
        fd=socket(AF_PACKET,SOCK_RAW,htons(ETH_P_ALL)); if(fd<0)return 1;
        sll.sll_family=AF_PACKET; sll.sll_ifindex=(int)if_nametoindex(dev); sll.sll_halen=6; memcpy(sll.sll_addr,dmac,6);
    }
    static const uint8_t SIP[4]={10,0,0,12};
    uint8_t body[sizeof(MirpHeader)+MAXBODY+64], frame[1600];
    uint64_t interval=rate>0?(uint64_t)(1e9/rate):0; timespec nxt{}; clock_gettime(CLOCK_MONOTONIC,&nxt);
    int32_t pktno=0, snapNo=0; long npkt=0,nSnapPkt=0,nDeltaPkt=0,ndrop=0;
    uint64_t sumContracts=0;

    std::map<std::string,CState> st; int64_t gino=0;

    auto send_pkt=[&](size_t dlen,int8_t type,bool more)->bool{
        MirpHeader mh{}; mh.Flag=(uint8_t)(0x01 | (more?0x10:0x00)); mh.TypeID=type;
        mh.Length=(uint16_t)dlen; mh.PacketNo=++pktno; mh.TopicID=1001;
        memcpy(body,&mh,sizeof mh);
        size_t blen=sizeof(MirpHeader)+dlen;
        size_t flen=wire::BuildUdpFrame(frame,body,blen,dmac,smac,SIP,dip,40000,1001,0);
        if(!flen){++ndrop;return false;}
        if(pf){ struct P{uint32_t s,us,i,o;} ph{}; timespec ts{}; clock_gettime(CLOCK_REALTIME,&ts);
            ph.s=(uint32_t)ts.tv_sec; ph.us=(uint32_t)(ts.tv_nsec/1000); ph.i=ph.o=(uint32_t)flen;
            fwrite(&ph,sizeof ph,1,pf); fwrite(frame,1,flen,pf); }
        else if(sendto(fd,frame,flen,0,(sockaddr*)&sll,sizeof sll)<0){++ndrop;return false;}
        ++npkt;
        if(interval){ nxt.tv_nsec+=(long)interval; while(nxt.tv_nsec>=1000000000){nxt.tv_nsec-=1000000000;++nxt.tv_sec;}
            clock_nanosleep(CLOCK_MONOTONIC,TIMER_ABSTIME,&nxt,nullptr); }
        return true;
    };

    // 按 LocalUs 500ms 切片
    int64_t t0=recs.empty()?0:recs[0].LocalUs;
    size_t i=0;
    while(i<recs.size()){
        int64_t slice=(recs[i].LocalUs-t0)/500000;
        std::map<int64_t,size_t> bucket;      // ino -> recs idx（同切片同合约取最后一次）
        size_t j=i;
        while(j<recs.size() && (recs[j].LocalUs-t0)/500000==slice){
            const MdRec& r=recs[j]; std::string k(r.InstrumentID);
            auto& s=st[k];
            if(!s.ino){ s.ino=++gino; s.tick=tick_of(k.substr(0,2));
                s.codec=has(r.BidPrice[0],r.BidVolume[0])?r.BidPrice[0]:r.LastPrice; }
            bucket[s.ino]=j; ++j;
        }
        ++snapNo;
        const MdRec& hd=recs[i];

        // 1) 待发快照的合约 → 一条消息，可拆多包
        std::vector<std::pair<int64_t,size_t>> snaps;
        for(auto& kv:bucket){ auto it=st.begin(); (void)it; }
        // 用 ino 反查：遍历 bucket 对应记录
        std::vector<std::pair<int64_t,size_t>> items(bucket.begin(),bucket.end());
        std::sort(items.begin(),items.end());
        size_t cur=0; bool opened=false;
        for(auto& it:items){
            size_t idx=it.second; const MdRec& r=recs[idx]; CState& s=st[r.InstrumentID];
            if(!s.needSnap) continue;
            uint8_t tmp[640]; size_t sl=build_snap_str(tmp,r,s);
            if(cur==0){ uint8_t* p=body+sizeof(MirpHeader); p=put_snap_prefix2(p,snapNo,pktno+1,r.TradingDay,r.UpdateTime,(uint16_t)r.UpdateMillisec);
                cur=(size_t)(p-(body+sizeof(MirpHeader))); opened=true; }
            if(cur+sl>MAXBODY){ send_pkt(cur,0x32,true); ++nSnapPkt; sumContracts++;
                uint8_t* p=body+sizeof(MirpHeader); p=put_snap_prefix2(p,snapNo,pktno+1,r.TradingDay,r.UpdateTime,(uint16_t)r.UpdateMillisec);
                cur=(size_t)(p-(body+sizeof(MirpHeader))); }
            memcpy(body+sizeof(MirpHeader)+cur,tmp,sl); cur+=sl; ++sumContracts;
            commit(s,r);
        }
        if(opened){ send_pkt(cur,0x32,false); ++nSnapPkt; }

        // 2) 增量
        uint8_t* p=body+sizeof(MirpHeader); size_t dcur=0; bool delOpen=false; long nc=0;
        for(auto& it:items){
            size_t idx=it.second; const MdRec& r=recs[idx]; CState& s=st[r.InstrumentID];
            if(s.needSnap) continue;                       // 已在本切片发过快照
            uint8_t tmp[256]; size_t dl=build_delta_str(tmp,r,s);
            if(!dl) continue;
            if(dcur+dl>MAXBODY){ send_pkt(dcur,0x01,true); ++nDeltaPkt; p=body+sizeof(MirpHeader); dcur=0; }
            memcpy((uint8_t*)body+sizeof(MirpHeader)+dcur,tmp,dl); dcur+=dl; delOpen=true; ++nc;
            commit(s,r);
        }
        if(delOpen){ send_pkt(dcur,0x01,false); ++nDeltaPkt; }
        i=j;
    }
    printf("pkts=%ld snap_pkts=%ld delta_pkts=%ld inst=%zu drop=%ld avg_contracts/snap_pkt=%.2f\n",
           npkt,nSnapPkt,nDeltaPkt,st.size(),ndrop,nSnapPkt?(double)sumContracts/nSnapPkt:0.0);
    if(pf)fclose(pf); if(fd>=0)close(fd); return ndrop?1:0;
}
