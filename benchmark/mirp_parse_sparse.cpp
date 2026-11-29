#include <cstdio>
#include <cstdint>
#include <cstring>
#include <vector>
#include <algorithm>
#include <ctime>
#include <chrono>
#include <thread>
#include <x86intrin.h>
#include "mrp_encode_real2.h"
#include "mirp.h"
#include "decode.h"
#include "delta.h"
using namespace smdp;

static volatile uint64_t g_sink = 0;
static void parse_one(const uint8_t* body, size_t bl){
    size_t off = 0;
    while(off + 4 <= bl){
        int16_t fid, fsz; std::memcpy(&fid, body+off, 2); std::memcpy(&fsz, body+off+2, 2); off += 4;
        const uint8_t* d = body + off;
        if(fid == 0x0003){ ContractDeltaHead h; DecodeContractHead(DomainRef{fid,fsz,d}, h); g_sink ^= (uint64_t)h.InstrumentNo ^ (uint64_t)h.ChangeNo; }
        else if(fid == 0x1001){ PriceLevelDelta e; DecodePriceLevelDelta(DomainRef{fid,fsz,d}, e); g_sink ^= (uint64_t)e.PriceOffset ^ (uint64_t)e.Volume ^ (uint64_t)e.PriceLevel; }
        else if(fid == 0x1002){ TradeSummary s; DecodeTradeSummary(DomainRef{fid,fsz,d}, s); g_sink ^= (uint64_t)s.LastPriceOffset ^ (uint64_t)s.VolumeChange ^ (uint64_t)s.TurnoverOffset ^ (uint64_t)s.OpenInterestChange; }
        else if(fid == 0x0101){ ContractInfo ci; DecodeContractInfo(DomainRef{fid,fsz,d}, ci); g_sink ^= (uint64_t)ci.InstrumentNo; }
        else if(fid >= 0x1011 && fid <= 0x1018){ if(fid==0x1018){ double cd; DecodeCurrDelta(DomainRef{fid,fsz,d}, cd); } else { int64_t o; DecodeSingleVIntOff(DomainRef{fid,fsz,d}, o); g_sink ^= (uint64_t)o; } }
        off += fsz;
    }
}

int main(int argc, char** argv){
    const char* path = argc>1 ? argv[1] : "/home/xjg/smdp-gateway/benchmark/ticks_simnow.bin";
    std::vector<realdata::RecTick> raw;
    if(!realdata::Load(path, raw)){ printf("load fail\n"); return 1; }
    std::vector<realdata::RealRec> recs; realdata::Build(raw, recs);
    std::vector<std::vector<uint8_t>> bodies; std::vector<uint16_t> lens;
    uint8_t buf[1024];
    for(auto& r : recs){ size_t n = realdata::EncodeReal(buf, r); if(!n) continue; bodies.emplace_back(buf, buf+n); lens.push_back((uint16_t)n); }
    int M = (int)bodies.size();

    auto w0 = std::chrono::steady_clock::now(); uint64_t c0 = __rdtsc();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    uint64_t c1 = __rdtsc(); auto w1 = std::chrono::steady_clock::now();
    double hz = (double)(c1-c0)/std::chrono::duration<double>(w1-w0).count(), k = 1e9/hz;

    const int PASSES = 3;
    std::vector<uint64_t> cyc; cyc.reserve((size_t)M*PASSES);
    timespec ts{0, 1000000};   /* 1ms */
    for(int p=0; p<PASSES; p++){
        for(int i=0;i<M;i++){
            const uint8_t* body = bodies[i].data(); size_t bl = lens[i];
            uint64_t t0 = __rdtsc();
            parse_one(body, bl);
            uint64_t t1 = __rdtsc();
            cyc.push_back(t1 - t0);
        }
    }
    std::sort(cyc.begin(), cyc.end());
    auto P = [&](double q){ size_t idx=(size_t)(cyc.size()*q/100.0); if(idx>=cyc.size()) idx=cyc.size()-1; return (double)cyc[idx]*k; };
    double sum=0; for(auto c:cyc) sum += (double)c*k;
    printf("sparse raw-parse: p50=%.1f mean=%.1f p99=%.1f ns/tick | n=%zu sink=%llu\n",
           P(50), sum/cyc.size(), P(99), cyc.size(), (unsigned long long)g_sink);
    return 0;
}
