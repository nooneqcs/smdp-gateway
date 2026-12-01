// 校验《编解码示例》v1.12 3.1.1 报单示例的 MIRP 字节能否被我们的解析器正确解码
#include <cstdio>
#include <cstdint>
#include "mirp.h"
#include "decode.h"
using namespace smdp;

// 示例 3.1.1 报文（40 字节，Length=16）
static const uint8_t EX[40] = {
    0x01,0x01,0x10,0x00, 0x02,0x00,0x00,0x00, 0xE9,0x03, 0x00,0x00,
    0x02,0x00,0x00,0x00, 0x77,0x8B,0x0D,0x4F, 0xB4,0x2D, 0x00, 0x00,
    0x03,0x00,0x02,0x00, 0x00,0x02,                       // 0x0003 size=2
    0x01,0x10,0x06,0x00, 0x31,0x30,0x02,0x00,0x02,0x00    // 0x1001 size=6
};

struct Vis {
    bool ok = true;
    void OnDomain(const DomainRef& d){
        if(d.FieldID==0x0003){
            ContractDeltaHead h{};
            int r = DecodeContractHead(d,h);
            printf("0x0003 size=%d ino=%u change=%lld\n",
                   (int)d.FieldSize,(unsigned)h.InstrumentNo,(long long)h.ChangeNo);
            if(!(r>0 && h.InstrumentNo==0 && (long long)h.ChangeNo==1)) ok=false;
        } else if(d.FieldID==0x1001){
            PriceLevelDelta e{};
            int r = DecodePriceLevelDelta(d,e);
            printf("0x1001 size=%d event=%c side=%c level=%lld offset=%lld vol=%lld\n",
                   (int)d.FieldSize,(char)e.EventType,(char)e.MDEntryType,
                   (long long)e.PriceLevel,(long long)e.PriceOffset,(long long)e.Volume);
            if(!(r>0 && e.EventType=='1' && e.MDEntryType=='0'
                 && e.PriceLevel==1 && e.PriceOffset==0 && e.Volume==1)) ok=false;
        } else {
            printf("unexpected domain 0x%04X size=%d\n",(unsigned)d.FieldID,(int)d.FieldSize);
            ok=false;
        }
    }
};

int main(){
    MirpHeader h{};
    int r = ParseMirpHeader(EX,sizeof(EX),h);
    if(r!=0){ printf("HEADER FAIL r=%d\n",r); return 1; }
    printf("header Length=%u TopicID=%u\n",(unsigned)h.Length,(unsigned)h.TopicID);
    if(h.Length!=16){ printf("Length mismatch (expect 16)\n"); return 1; }
    Vis v; IterateDomainsT(EX+sizeof(MirpHeader), h.Length, v);
    printf("%s\n", v.ok ? "PASS" : "FAIL");
    return v.ok ? 0 : 2;
}
