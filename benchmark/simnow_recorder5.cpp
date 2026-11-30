// simnow_recorder5.cpp : 录 5 档 + 全字段，定长 264B/条
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <csignal>
#include <ctime>
#include <thread>
#include <chrono>
#include "ThostFtdcMdApi.h"

#pragma pack(push,1)
struct FileHdr { char magic[8]; uint32_t ver; uint32_t recSize; uint32_t recCount; };   // 20B
struct MdRec {
    char    InstrumentID[16];
    char    UpdateTime[9]; char _p0[3];
    int32_t TradingDay, ActionDay, UpdateMillisec;
    int64_t LocalUs;                                  // CLOCK_REALTIME us
    double  LastPrice, PreSettlementPrice, PreClosePrice, OpenPrice, HighestPrice, LowestPrice;
    double  UpperLimitPrice, LowerLimitPrice;
    double  Turnover;
    int32_t Volume, OpenInterest;
    double  PreDelta, CurrDelta;                      // 虚实度（期权非 0）
    double  BidPrice[5]; int32_t BidVolume[5];
    double  AskPrice[5]; int32_t AskVolume[5];
};
#pragma pack(pop)
static_assert(sizeof(FileHdr)==20, "hdr");
static_assert(sizeof(MdRec)==264, "rec");

static const char* g_front; static const char* g_broker; static const char* g_user; static const char* g_pass;
static FILE* g_fp=nullptr; static uint32_t g_cnt=0; static volatile sig_atomic_t g_stop=0;
static void on_sig(int){ g_stop=1; }

static const char* kIns[] = {
    "au2702","au2704","au2706","ag2702","ag2706",
    "cu2701","cu2702","cu2703","rb2701","rb2705"
};

class Spi : public CThostFtdcMdSpi {
public:
    explicit Spi(CThostFtdcMdApi* a):api_(a){}
    void OnFrontConnected() override {
        std::printf("[front] connected\n");
        CThostFtdcReqUserLoginField r; std::memset(&r,0,sizeof(r));
        std::strncpy(r.BrokerID,g_broker,sizeof(r.BrokerID)-1);
        std::strncpy(r.UserID,g_user,sizeof(r.UserID)-1);
        std::strncpy(r.Password,g_pass,sizeof(r.Password)-1);
        api_->ReqUserLogin(&r,++rid_);
    }
    void OnFrontDisconnected(int n) override { std::printf("[front] disc %d\n",n); }
    void OnRspUserLogin(CThostFtdcRspUserLoginField* rsp, CThostFtdcRspInfoField* info, int, bool) override {
        if (info && info->ErrorID){ std::printf("[login] ERR %d %s\n",info->ErrorID,info->ErrorMsg); return; }
        std::printf("[login] ok %s\n", rsp?rsp->TradingDay:"?");
        const int n = sizeof(kIns)/sizeof(kIns[0]);
        static char* ids[sizeof(kIns)/sizeof(kIns[0])];
        for (int i=0;i<n;++i) ids[i]=const_cast<char*>(kIns[i]);
        std::printf("[sub] rc=%d n=%d\n", api_->SubscribeMarketData(ids,n), n);
    }
    void OnRspSubMarketData(CThostFtdcSpecificInstrumentField* f, CThostFtdcRspInfoField* info, int, bool) override {
        if (info && info->ErrorID) std::printf("[sub] FAIL %s %d %s\n", f?f->InstrumentID:"?",info->ErrorID,info->ErrorMsg);
        else std::printf("[sub] ok %s\n", f?f->InstrumentID:"?");
    }
    void OnRtnDepthMarketData(CThostFtdcDepthMarketDataField* d) override {
        if (!d || !g_fp) return;
        MdRec r; std::memset(&r,0,sizeof(r));
        std::strncpy(r.InstrumentID,d->InstrumentID,sizeof(r.InstrumentID)-1);
        std::memcpy(r.UpdateTime,d->UpdateTime,9);
        r.TradingDay=std::atoi(d->TradingDay); r.ActionDay=std::atoi(d->ActionDay);
        r.UpdateMillisec=d->UpdateMillisec;
        timespec ts; clock_gettime(CLOCK_REALTIME,&ts);
        r.LocalUs=(int64_t)ts.tv_sec*1000000+ts.tv_nsec/1000;
        r.LastPrice=d->LastPrice; r.PreSettlementPrice=d->PreSettlementPrice;
        r.PreClosePrice=d->PreClosePrice; r.OpenPrice=d->OpenPrice;
        r.HighestPrice=d->HighestPrice; r.LowestPrice=d->LowestPrice;
        r.UpperLimitPrice=d->UpperLimitPrice; r.LowerLimitPrice=d->LowerLimitPrice;
        r.Turnover=d->Turnover; r.Volume=d->Volume; r.OpenInterest=d->OpenInterest;
        r.PreDelta=d->PreDelta; r.CurrDelta=d->CurrDelta;
        const double* bp[5]={&d->BidPrice1,&d->BidPrice2,&d->BidPrice3,&d->BidPrice4,&d->BidPrice5};
        const int*    bv[5]={&d->BidVolume1,&d->BidVolume2,&d->BidVolume3,&d->BidVolume4,&d->BidVolume5};
        const double* ap[5]={&d->AskPrice1,&d->AskPrice2,&d->AskPrice3,&d->AskPrice4,&d->AskPrice5};
        const int*    av[5]={&d->AskVolume1,&d->AskVolume2,&d->AskVolume3,&d->AskVolume4,&d->AskVolume5};
        for (int i=0;i<5;++i){ r.BidPrice[i]=*bp[i]; r.BidVolume[i]=*bv[i]; r.AskPrice[i]=*ap[i]; r.AskVolume[i]=*av[i]; }
        std::fwrite(&r,1,sizeof(r),g_fp); ++g_cnt;
        if ((g_cnt & 0xFF)==0) std::fflush(g_fp);
    }
private:
    CThostFtdcMdApi* api_; int rid_=0;
};

int main(int argc,char** argv){
    if (argc<6){ std::printf("usage: %s <front> <broker> <user> <pass> <out.bin>\n",argv[0]); return 1; }
    g_front=argv[1]; g_broker=argv[2]; g_user=argv[3]; g_pass=argv[4];
    g_fp=std::fopen(argv[5],"wb+");
    if(!g_fp){ std::printf("open %s failed\n",argv[5]); return 1; }
    FileHdr h; std::memset(&h,0,sizeof(h)); std::memcpy(h.magic,"SIMNOW5",7);
    h.ver=1; h.recSize=sizeof(MdRec); std::fwrite(&h,1,sizeof(h),g_fp);
    signal(SIGINT,on_sig); signal(SIGTERM,on_sig);
    CThostFtdcMdApi* api=CThostFtdcMdApi::CreateFtdcMdApi("/tmp/md_flow/",false,false);
    if(!api){ std::printf("CreateFtdcMdApi failed\n"); return 1; }
    Spi spi(api); api->RegisterSpi(&spi);
    api->RegisterFront(const_cast<char*>(g_front)); api->Init();
    while(!g_stop){ std::this_thread::sleep_for(std::chrono::milliseconds(200)); }
    std::fflush(g_fp); std::fseek(g_fp,offsetof(FileHdr,recCount),SEEK_SET);
    std::fwrite(&g_cnt,4,1,g_fp); std::fclose(g_fp);
    std::printf("[done] %u records -> %s\n", g_cnt, argv[5]);
    return 0;
}
