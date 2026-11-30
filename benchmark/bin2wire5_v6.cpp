// bin2wire5_v5.cpp : 上期所白名单 + 品种→TopicID + 按主题组包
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
static const std::map<std::string,double> g_optTick = {
#include "opt_tick.inc"
};
static inline bool has(double p,int32_t v){return p<DBLMAX*0.5&&v>0;}
static std::string prod(const char* id){ std::string s; for(;*id&&!(*id>='0'&&*id<='9');++id) s+=*id; return s; }
static double tick_of(const std::string& p){
    static const std::map<std::string,double> m={{"au",0.02},{"ag",1},{"cu",10},{"al",5},{"zn",5},{"pb",5},{"ni",10},{"sn",10},
      {"rb",1},{"hc",1},{"ss",5},{"bu",1},{"ru",5},{"sp",2},{"ao",1},{"br",1},{"fu",1},{"wr",1}};
    auto it=m.find(p); return it==m.end()?0.01:it->second;
}
static const std::map<std::string,int16_t> g_topic={
    {"au",1001},{"ag",1001},
    {"cu",1002},{"al",1002},{"zn",1002},{"pb",1002},{"ni",1002},{"sn",1002},
    {"rb",1003},{"hc",1003},{"ss",1003},
    {"bu",1004},{"ru",1004},{"sp",1004},{"ao",1004},{"br",1004},{"fu",1004},{"wr",1004}};

static int64_t g_ino=0;
struct CState { int64_t ino=0,changeNo=0; double codec=0,tick=0.01; int16_t topic=0; bool needSnap=true;
    double bp[5]={},ap[5]={}; int32_t bv[5]={},av[5]={}; double lastTurn=0,lastPx=0; bool hasPx=false; int64_t lastVol=0,lastOI=0; };

static int32_t g_snapNo=0; static uint16_t g_ms=0; static uint32_t g_secs=0; static uint16_t g_phase=0;

static uint8_t* emit_lvl(uint8_t* p,char ev,char md,int lvl,double price,double codec,double tick,int32_t vol){
    uint8_t* sz; p=fastenc::BeginDomain(p,0x1001,&sz); *p++=ev; *p++=md;
    p=fastenc::PutVInt(p,lvl); p=fastenc::PutVInt(p,(int64_t)llround((price-codec)/tick));
    p=fastenc::PutVInt(p,vol); return fastenc::EndDomain(p,sz);
}
static uint16_t days_1980(int ymd){
    struct tm t{}; t.tm_year=ymd/10000-1900; t.tm_mon=(ymd/100%100)-1; t.tm_mday=ymd%100;
    time_t x=timegm(&t); return (uint16_t)((x-315532800)/86400);
}
static uint8_t* put_snap_prefix(uint8_t* p,int32_t snapNo,int32_t pktno,int ymd,const char* hhmmss,uint16_t ms,int16_t topic){
    uint8_t* sz;
    p=fastenc::BeginDomain(p,0x1001,&sz); memcpy(p,&topic,2); p+=2; memcpy(p,&snapNo,4); p+=4; p=fastenc::EndDomain(p,sz);
    p=fastenc::BeginDomain(p,0x1003,&sz); int32_t dep=5; memcpy(p,&dep,4); p+=4; *p++='0'; memset(p,0,32); p+=32; p=fastenc::EndDomain(p,sz);
    p=fastenc::BeginDomain(p,0x1002,&sz);
    char d[9]={0},t[9]={0}; snprintf(d,9,"%08d",ymd); snprintf(t,9,"%.8s",hhmmss);
    memcpy(p,d,9); p+=9; memcpy(p,t,9); p+=9; int32_t m=(int32_t)ms; memcpy(p,&m,4); p+=4;
    p=fastenc::EndDomain(p,sz);
    p=fastenc::BeginDomain(p,0x1004,&sz); memcpy(p,&pktno,4); p+=4; p=fastenc::EndDomain(p,sz);
    return p;
}
static size_t build_snap_str(uint8_t* out,const MdRec& r,CState& s){
    uint8_t* p=out; uint8_t* sz;
    Info0101 ci{}; strncpy(ci.InstrumentID,r.InstrumentID,30); ci.InstrumentNo=(int32_t)s.ino; ci.ProductClass=(std::string(r.InstrumentID).find_first_of("CP")!=std::string::npos)?'2':'1';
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
static size_t build_delta_str(uint8_t* out,const MdRec& r,CState& s){
    struct Ev { char ev; int lvl; double px; int32_t vol; };
    Ev evb[16], eva[16]; int nb=0, na=0;
    auto diffSide=[&](const double* op,const int32_t* ov,const double* np,const int32_t* nv,Ev* evs,int& ne){
        for(int i=0;i<5;++i){                                  // 删除: 旧价不在新簿
            if(!has(op[i],ov[i])) continue;
            bool found=false;
            for(int j=0;j<5;++j) if(has(np[j],nv[j]) && np[j]==op[i]){found=true;break;}
            if(!found){ evs[ne].ev='3'; evs[ne].lvl=i+1; evs[ne].px=op[i]; evs[ne].vol=0; ++ne; }
        }
        for(int j=0;j<5;++j){                                  // 增加/修改: 新价
            if(!has(np[j],nv[j])) continue;
            bool found=false; int32_t ovv=0;
            for(int i=0;i<5;++i) if(has(op[i],ov[i]) && op[i]==np[j]){found=true;ovv=ov[i];break;}
            if(!found){ evs[ne].ev='1'; evs[ne].lvl=j+1; evs[ne].px=np[j]; evs[ne].vol=nv[j]; ++ne; }
            else if(ovv!=nv[j]){ evs[ne].ev='2'; evs[ne].lvl=j+1; evs[ne].px=np[j]; evs[ne].vol=nv[j]; ++ne; }
        }
    };
    diffSide(s.bp,s.bv,r.BidPrice,r.BidVolume,evb,nb);
    diffSide(s.ap,s.av,r.AskPrice,r.AskVolume,eva,na);

    int chg=nb+na;
    int64_t vc=(int64_t)r.Volume-s.lastVol, oi=(int64_t)r.OpenInterest-s.lastOI;
    double td=r.Turnover-s.lastTurn;
    int64_t lo=(r.LastPrice<DBLMAX*0.5)?(int64_t)llround((r.LastPrice-s.codec)/s.tick):0;
    bool lastChg=(r.LastPrice<DBLMAX*0.5)&&(!s.hasPx||r.LastPrice!=s.lastPx);
    bool sum=vc||oi||td!=0.0||lastChg;
    if(!chg&&!sum) return 0;
    uint8_t* p=out; uint8_t* sz;
    p=fastenc::BeginDomain(p,0x0003,&sz);
    p=fastenc::PutVInt(p,s.ino); p=fastenc::PutVInt(p,++s.changeNo); p=fastenc::EndDomain(p,sz);
    for(int i=0;i<nb;++i) p=emit_lvl(p,evb[i].ev,'0',evb[i].lvl,evb[i].px,s.codec,s.tick,evb[i].vol);
    for(int i=0;i<na;++i) p=emit_lvl(p,eva[i].ev,'1',eva[i].lvl,eva[i].px,s.codec,s.tick,eva[i].vol);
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
    s.lastVol=r.Volume; s.lastOI=r.OpenInterest; s.lastTurn=r.Turnover;
    if(r.LastPrice<DBLMAX*0.5){s.lastPx=r.LastPrice;s.hasPx=true;} s.needSnap=false;
}

#define MAXBODY 1208
int main(int argc,char** argv){
    const char* bin=argc>1?argv[1]:"synth5_shfe.bin";
    const char* dev="enp2s0"; const char* pcapOut=nullptr; double rate=0; long limit=0;
    uint8_t dmac[6]={0xff,0xff,0xff,0xff,0xff,0xff}, dip[4]={239,0,0,1};
    for(int i=2;i<argc;i++){
        if(!strncmp(argv[i],"--dev=",6))dev=argv[i]+6;
        else if(!strncmp(argv[i],"--pcap=",7))pcapOut=argv[i]+7;
        else if(!strncmp(argv[i],"--rate=",7))rate=atof(argv[i]+7);
        else if(!strncmp(argv[i],"--limit=",8))limit=atol(argv[i]+8);
    }
    FILE* fi=fopen(bin,"rb"); if(!fi){perror(bin);return 1;}
    FileHdr fh{}; if(fread(&fh,1,sizeof fh,fi)!=sizeof fh){printf("bad hdr\n");return 1;}
    printf("load=%s n=%u rec=%u\n",bin,fh.recCount,fh.recSize);
    if(fh.recSize!=sizeof(MdRec)){printf("recSize mismatch\n");return 1;}
    long N=limit?std::min<long>(limit,fh.recCount):fh.recCount;
    std::vector<MdRec> recs(N);
    if(fread(recs.data(),sizeof(MdRec),N,fi)!=(size_t)N){printf("short read\n");return 1;}
    fclose(fi);
    std::map<std::string,double> tickMap,lastPx;
    for(auto& r: recs){
        std::string kk(r.InstrumentID);
        if(r.BidPrice[0]<DBLMAX*0.5 && r.BidPrice[0]>0){
            auto it=lastPx.find(kk);
            if(it!=lastPx.end()){
                double dd=std::fabs(r.BidPrice[0]-it->second);
                if(dd>1e-6){ auto j=tickMap.find(kk); if(j==tickMap.end()||dd<j->second) tickMap[kk]=std::round(dd*1e6)/1e6; }
            }
            lastPx[kk]=r.BidPrice[0];
        }
    }


    std::map<std::string,double> lastA;
    for(auto& r: recs){
        std::string kk(r.InstrumentID);
        if(r.AskPrice[0]<DBLMAX*0.5 && r.AskPrice[0]>0){
            auto it=lastA.find(kk);
            if(it!=lastA.end()){
                double dd=std::fabs(r.AskPrice[0]-it->second);
                if(dd>1e-6){ auto j=tickMap.find(kk); if(j==tickMap.end()||dd<j->second) tickMap[kk]=std::round(dd*1e6)/1e6; }
            }
            lastA[kk]=r.AskPrice[0];
        }
    }
    FILE* pf=nullptr; int fd=-1; sockaddr_ll sll{}; uint8_t smac[6]={0};
    if(pcapOut){ pf=fopen(pcapOut,"wb");
        struct H{uint32_t m;uint16_t a,b;int32_t tz;uint32_t s,snap,l;} h{};
        h.m=0xa1b2c3d4;h.a=2;h.b=4;h.snap=65535;h.l=1; fwrite(&h,sizeof h,1,pf);
    } else {
        char pa[128]; snprintf(pa,sizeof pa,"/sys/class/net/%s/address",dev);
        FILE* f=fopen(pa,"r"); if(!f){perror(pa);return 1;}
        unsigned a,b,c,d,e,g; if(fscanf(f,"%x:%x:%x:%x:%x:%x",&a,&b,&c,&d,&e,&g)!=6)return 1; fclose(f);
        smac[0]=a;smac[1]=b;smac[2]=c;smac[3]=d;smac[4]=e;smac[5]=g;
        fd=socket(AF_PACKET,SOCK_RAW,htons(ETH_P_ALL)); if(fd<0){perror("root?");return 1;}
        sll.sll_family=AF_PACKET; sll.sll_ifindex=(int)if_nametoindex(dev); sll.sll_halen=6; memcpy(sll.sll_addr,dmac,6);
    }
    static const uint8_t SIP[4]={10,0,0,12};
    uint8_t body[sizeof(MirpHeader)+MAXBODY+64], frame[1600];
    uint64_t interval=rate>0?(uint64_t)(1e9/rate):0; timespec nxt{}; clock_gettime(CLOCK_MONOTONIC,&nxt);
    int32_t pktno=0; long npkt=0,nSnapPkt=0,nDeltaPkt=0,ndrop=0,skipped=0; uint64_t sumContracts=0;
    std::map<std::string,CState> st; int64_t gino=0;
    std::map<int16_t,std::vector<uint8_t>> dbuf;

    auto send_pkt=[&](size_t dlen,int8_t type,int16_t topic,bool more)->bool{
        MirpHeader mh{}; mh.Flag=(uint8_t)(0x01|(more?0x10:0x00)); mh.TypeID=type;
        mh.Length=(uint16_t)dlen; mh.PacketNo=++pktno; mh.TopicID=topic;
        mh.SnapNo=g_snapNo; mh.SnapMillisec=g_ms; mh.SnapTime=g_secs; mh.CommPhaseNo=g_phase;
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
    auto seal_topic=[&](int16_t t){
        auto it=dbuf.find(t); if(it==dbuf.end()||it->second.empty()) return;
        memcpy(body+sizeof(MirpHeader),it->second.data(),it->second.size());
        if(send_pkt(it->second.size(),0x01,t,false)) ++nDeltaPkt;
        it->second.clear();
    };
    auto seal_all=[&](){ for(auto& kv:dbuf) if(!kv.second.empty()) seal_topic(kv.first); };

    int64_t t0=recs.empty()?0:recs[0].LocalUs;
    int64_t curSlice=-1;
    for(size_t i=0;i<recs.size();++i){
        const MdRec& r=recs[i];
        std::string p=prod(r.InstrumentID);
        g_ms=(uint16_t)r.UpdateMillisec; g_phase=days_1980(r.TradingDay);
        { int h=0,m=0,s=0; sscanf(r.UpdateTime,"%d:%d:%d",&h,&m,&s); g_secs=(uint32_t)(h*3600+m*60+s); }
        int64_t sl=(r.LocalUs-t0)/500000;
        if(sl!=curSlice){ seal_all(); curSlice=sl; g_snapNo=++pktno; }

        std::string k(r.InstrumentID); auto& s=st[k];
        if(!s.ino){
            s.ino=++g_ino;
            s.tick = g_optTick.count(k)? g_optTick.at(k) : tick_of(p);
            s.codec=has(r.BidPrice[0],r.BidVolume[0])?r.BidPrice[0]:r.LastPrice;
            uint8_t stmp[640]; size_t slen=build_snap_str(stmp,r,s);
            uint8_t* sp=body+sizeof(MirpHeader);
            sp=put_snap_prefix(sp,g_snapNo,pktno+1,r.TradingDay,r.UpdateTime,(uint16_t)r.UpdateMillisec,s.topic);
            size_t scur=(size_t)(sp-(body+sizeof(MirpHeader)));
            memcpy(body+sizeof(MirpHeader)+scur,stmp,slen); scur+=slen;
            if(send_pkt(scur,0x32,s.topic,false)){++nSnapPkt;++sumContracts;}
            commit(s,r); continue;
        }
        uint8_t tmp[256]; size_t dl=build_delta_str(tmp,r,s);
        if(!dl) continue;
        auto& buf=dbuf[s.topic];
        if(buf.size()+dl>MAXBODY) seal_topic(s.topic);
        buf.insert(buf.end(),tmp,tmp+dl);
        commit(s,r);
    }
    seal_all();
    printf("pkts=%ld snap=%ld delta=%ld inst=%zu skip=%ld drop=%ld\n",npkt,nSnapPkt,nDeltaPkt,st.size(),skipped,ndrop);
    if(pf)fclose(pf); if(fd>=0)close(fd);
    return ndrop?1:0;
}
