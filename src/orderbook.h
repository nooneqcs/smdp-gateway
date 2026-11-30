#pragma once
#include "decode.h"
#include <cstdint>
#include <vector>

namespace smdp {

struct OBLevel { double Price = 0.0; int64_t Volume = 0; };

// 按协议语义维护的分价簿：bid 降序 / ask 升序，可临时超过 kDepth
// （协议要求：处理完所有变动事件前，超出深度的信息不能丢），Publish 取前 kDepth。
class OrderBook {
public:
    static constexpr int kDepth = 5;
    OBLevel Bid[kDepth];
    OBLevel Ask[kDepth];

    void Clear();
    void LoadSnapshot(const OBLevel& lv, char direction);                             // 0x0103
    void ApplyDelta(const PriceLevelDelta& ev, double codecPrice, double priceTick);  // 0x1001
    void Publish();

private:
    std::vector<OBLevel> bid_, ask_;
};

} // namespace smdp
