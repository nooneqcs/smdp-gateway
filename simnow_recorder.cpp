// simnow_recorder.cpp —— SimNow 行情接入；可选实时 MIRP 发送到 veth
#include <cstdint>
#include <x86intrin.h>
#include "ThostFtdcMdApi.h"
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <unistd.h>
#include <string>
#include <vector>
#include <cmath>
#include <map>
#include <sys/socket.h>
#include <linux/if_packet.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <arpa/inet.h>
#include "wire_frame.h"
#include "mrp_encode_real2.h"
#include "mirp.h"

static FILE* g_fp = nullptr;
static long  g_count = 0;
static bool  g_nowrite = false;
static FILE* g_ts_fp = nullptr;
static uint64_t g_cyc_sum = 0, g_cyc_min = ~0ull, g_cyc_max = 0;
static int   g_reqId = 0;

struct RecTick {
    char    instrument[16];
    int64_t exchangeTsUs;      // 当日 HH:MM:SS.mmm -> us
    double  last, bid1, ask1, preSettle;
    int64_t bid1Vol, ask1Vol;
    int64_t volume;
    double  turnover, openInterest;
};

// ---------------- live TX ----------------
static int           g_txfd = -1;
static sockaddr_ll   g_sll{};
static uint8_t       g_smac[6] = {0};
static uint8_t       g_dmac[6] = {0xff,0xff,0xff,0xff,0xff,0xff};
static const uint8_t g_sip[4] = {10,0,0,12};
static const uint8_t g_dip[4] = {239,0,0,1};
static int32_t       g_pktno = 0;
static uint8_t       g_body[sizeof(smdp::MirpHeader) + 512];
static uint8_t       g_frame[1024];

struct InstState { int64_t ino=0, cn=0; double base=0; int64_t pv=0, poi=0; double pt=0; bool seen=false; };
static std::map<std::string, InstState> g_st;
static int64_t g_nextino = 0;

static bool tx_init(const char* dev) {
    g_txfd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
    if (g_txfd < 0) { perror("AF_PACKET(root?)"); return false; }
    unsigned idx = if_nametoindex(dev);
    if (!idx) { perror("if_nametoindex"); return false; }
    char p[128]; snprintf(p, sizeof p, "/sys/class/net/%s/address", dev);
    FILE* f = fopen(p, "r");
    if (f) { unsigned a,b,c,d,e,g;
        if (fscanf(f,"%x:%x:%x:%x:%x:%x",&a,&b,&c,&d,&e,&g)==6) {
            g_smac[0]=a;g_smac[1]=b;g_smac[2]=c;g_smac[3]=d;g_smac[4]=e;g_smac[5]=g; }
        fclose(f);
    }
    g_sll.sll_family=AF_PACKET; g_sll.sll_ifindex=(int)idx;
    g_sll.sll_halen=6; memcpy(g_sll.sll_addr, g_dmac, 6);
    return true;
}

static inline void tx_send_tick(const RecTick& t) {
    InstState& s = g_st[std::string(t.instrument)];
    if (!s.seen) {
        s.seen = true; s.ino = ++g_nextino; s.cn = 0;
        s.base = t.bid1; s.pv = t.volume; s.pt = t.turnover;
        s.poi = (int64_t)llround(t.openInterest);
    }
    const double tick = 0.01;
    realdata::RealRec r{};
    r.ino=s.ino; r.changeNo=++s.cn;
    r.codecPrice=s.base; r.priceTick=tick; r.volMultiple=1;
    r.first = (r.changeNo == 1) ? 1 : 0;              // 首帧带 0x0101
    r.bidOff  = (int64_t)llround((t.bid1 - s.base)/tick);
    r.askOff  = (int64_t)llround((t.ask1 - s.base)/tick);
    r.lastOff = (int64_t)llround((t.last - s.base)/tick);
    r.bidVol=t.bid1Vol; r.askVol=t.ask1Vol;
    r.volChg=t.volume - s.pv; s.pv=t.volume;
    r.turnOff=(int64_t)llround(t.turnover - s.pt); s.pt=t.turnover;
    r.oiChg=(int64_t)llround(t.openInterest) - s.poi; s.poi=(int64_t)llround(t.openInterest);

    size_t dlen = realdata::EncodeReal(g_body + sizeof(smdp::MirpHeader), r);
    if (!dlen) return;
    smdp::MirpHeader mh{};
    mh.Flag=0x01; mh.TypeID=0x01; mh.Length=(uint16_t)dlen;
    mh.PacketNo=(uint32_t)(++g_pktno); mh.TopicID=1001;
    std::memcpy(g_body, &mh, sizeof mh);

    size_t flen = wire::BuildUdpFrame(g_frame, g_body, sizeof(smdp::MirpHeader)+dlen,
                                      g_dmac, g_smac, g_sip, g_dip, 40000, 1001, 0);
    if (sendto(g_txfd, g_frame, flen, 0, (struct sockaddr*)&g_sll, sizeof g_sll) < 0)
        perror("sendto");
}
// -------------- live TX end --------------

class MdSpi : public CThostFtdcMdSpi {
public:
    explicit MdSpi(CThostFtdcMdApi* api) : m_api(api) {}

    void OnFrontConnected() override {
        printf("[inf] front connected\n"); fflush(stdout);
        CThostFtdcReqUserLoginField req{};
        strcpy(req.BrokerID, "9999");
        strcpy(req.UserID, m_user.c_str());
        strcpy(req.Password, m_pass.c_str());
        m_api->ReqUserLogin(&req, ++g_reqId);
    }
    void OnFrontDisconnected(int reason) override {
        printf("[err] front disconnected, reason=%d\n", reason); fflush(stdout);
    }
    void OnRspUserLogin(CThostFtdcRspUserLoginField* p,
                        CThostFtdcRspInfoField* info, int, bool) override {
        if (info && info->ErrorID != 0) {
            printf("[err] login: %d %s\n", info->ErrorID, info->ErrorMsg); fflush(stdout);
            return;
        }
        printf("[inf] login ok, TradingDay=%s\n", p ? p->TradingDay : "?"); fflush(stdout);
        if (getenv("NOSUB")) { printf("[inf] NOSUB: skip subscribe\n"); fflush(stdout); return; }
        std::vector<char*> arr;
        for (auto& s : m_subs) arr.push_back(const_cast<char*>(s.c_str()));
        if (arr.empty()) { printf("[err] no instruments\n"); return; }
        int r = m_api->SubscribeMarketData(arr.data(), (int)arr.size());
        printf("[inf] subscribe %zu, ret=%d\n", arr.size(), r); fflush(stdout);
    }
    void OnRspSubMarketData(CThostFtdcSpecificInstrumentField* f,
                            CThostFtdcRspInfoField* info, int, bool) override {
        if (info && info->ErrorID != 0)
            printf("[err] sub %s: %d %s\n", f ? f->InstrumentID : "?", info->ErrorID, info->ErrorMsg);
        else
            printf("[inf] sub ok: %s\n", f ? f->InstrumentID : "?");
        fflush(stdout);
    }
    void OnRtnDepthMarketData(CThostFtdcDepthMarketDataField* d) override {
        if (!d) return;
        uint64_t __t0 = __rdtsc();
        { struct timespec __rt; clock_gettime(CLOCK_REALTIME, &__rt);
          int64_t __ns = (int64_t)__rt.tv_sec * 1000000000LL + __rt.tv_nsec;
          int64_t __seq = g_count + 1;
          if (g_ts_fp) { fwrite(&__seq, 8, 1, g_ts_fp); fwrite(&__ns, 8, 1, g_ts_fp); } }
        RecTick t{};
        strncpy(t.instrument, d->InstrumentID, 15);
        int hh = 0, mm = 0, ss = 0;
        const char* ts = d->UpdateTime;
        hh = (ts[0]-48)*10 + (ts[1]-48);
        mm = (ts[3]-48)*10 + (ts[4]-48);
        ss = (ts[6]-48)*10 + (ts[7]-48);
        t.exchangeTsUs = ((int64_t)hh * 3600 + mm * 60 + ss) * 1000000LL
                       + (int64_t)d->UpdateMillisec * 1000;
        t.last = d->LastPrice;
        t.bid1 = d->BidPrice1;
        t.ask1 = d->AskPrice1;
        t.bid1Vol = d->BidVolume1;
        t.ask1Vol = d->AskVolume1;
        t.preSettle = d->PreSettlementPrice;
        t.volume = d->Volume;
        t.turnover = d->Turnover;
        t.openInterest = d->OpenInterest;

        if (g_txfd >= 0 && t.bid1 > 0.0 && t.bid1 < 1e300 && t.ask1 > 0.0 && t.ask1 < 1e300)
            tx_send_tick(t);

        if (!g_nowrite) fwrite(&t, sizeof t, 1, g_fp);
        { uint64_t __d = __rdtsc() - __t0; g_cyc_sum += __d; if (__d < g_cyc_min) g_cyc_min = __d; if (__d > g_cyc_max) g_cyc_max = __d; }
        if (++g_count % 200 == 0) { fflush(g_fp); printf("[inf] %ld ticks\n", g_count); fflush(stdout); }
    }

    static std::string m_user, m_pass;
    std::vector<std::string> m_subs;

private:
    CThostFtdcMdApi* m_api;
};
std::string MdSpi::m_user, MdSpi::m_pass;

int main(int argc, char** argv)
{
    if (argc < 3) {
        printf("usage: %s <user> <pass> [front] [seconds] [inst...]\n", argv[0]);
        printf("  default front   = tcp://182.254.243.31:30012\n");
        printf("  default seconds = 60\n");
        return 1;
    }
    MdSpi::m_user = argv[1];
    MdSpi::m_pass = argv[2];
    const char* front = argc > 3 ? argv[3] : "tcp://182.254.243.31:30012";
    int seconds = argc > 4 ? atoi(argv[4]) : 60;

    g_nowrite = (getenv("NOWRITE") != nullptr);
    g_ts_fp = fopen("tick_ts.bin", "wb");
    g_fp = fopen("ticks_simnow.bin", "wb");
    if (!g_fp) { perror("fopen"); return 1; }

    if (!getenv("NOSEND")) {
        const char* txdev = getenv("TXDEV") ? getenv("TXDEV") : "veth0";
        if (!tx_init(txdev)) return 1;
        printf("[inf] TX -> %s\n", txdev); fflush(stdout);
    }

    CThostFtdcMdApi* api = CThostFtdcMdApi::CreateFtdcMdApi("./flow/");
    MdSpi spi(api);

    if (argc > 5) {
        for (int i = 5; i < argc; ++i) spi.m_subs.push_back(argv[i]);
    } else {
        spi.m_subs = { "au2602", "ag2602", "cu2601", "rb2605", "ni2601" };
    }

    api->RegisterSpi(&spi);
    api->RegisterFront(const_cast<char*>(front));
    api->Init();

    time_t end = time(nullptr) + seconds;
    while (time(nullptr) < end) sleep(1);

    if (g_count) printf("[cyc] handler avg=%.1f min=%llu max=%llu\n", (double)g_cyc_sum / g_count, (unsigned long long)g_cyc_min, (unsigned long long)g_cyc_max);
    printf("[inf] total %ld ticks -> ticks_simnow.bin\n", g_count);
    fclose(g_fp);
    fclose(g_ts_fp);
    api->Release();
    return 0;
}
