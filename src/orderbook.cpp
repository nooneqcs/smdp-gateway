#include "orderbook.h"
#include <algorithm>
#include <cmath>

namespace smdp {

void OrderBook::Clear() {
    bid_.clear(); ask_.clear();
    for (int i = 0; i < kDepth; ++i) { Bid[i] = OBLevel{0.0, 0}; Ask[i] = OBLevel{0.0, 0}; }
}

static void sort_side(std::vector<OBLevel>& v, bool desc) {
    std::sort(v.begin(), v.end(), [desc](const OBLevel& a, const OBLevel& b) {
        return desc ? a.Price > b.Price : a.Price < b.Price;
    });
}

void OrderBook::LoadSnapshot(const OBLevel& lv, char direction) {
    auto& side = (direction == '0') ? bid_ : ask_;
    for (auto& e : side) if (std::fabs(e.Price - lv.Price) < 1e-9) { e.Volume = lv.Volume; Publish(); return; }
    side.push_back(lv);
    Publish();
}

void OrderBook::ApplyDelta(const PriceLevelDelta& ev, double codecPrice, double priceTick) {
    const bool isBid = (ev.MDEntryType == '0');
    auto& side = isBid ? bid_ : ask_;
    const double px = codecPrice + static_cast<double>(ev.PriceOffset) * priceTick;

    if (ev.EventType == '3') {                 // 删除：按价格定位移除
        for (size_t k = 0; k < side.size(); ++k)
            if (std::fabs(side[k].Price - px) < 1e-9) { side.erase(side.begin() + k); break; }
    } else {                                   // '1' 增加 / '2' 修改：写入该价格档
        bool found = false;
        for (auto& e : side)
            if (std::fabs(e.Price - px) < 1e-9) { e.Volume = ev.Volume; found = true; break; }
        if (!found) side.push_back(OBLevel{px, ev.Volume});
    }
    Publish();
}

void OrderBook::Publish() {
    sort_side(bid_, true);
    sort_side(ask_, false);
    for (int i = 0; i < kDepth; ++i) {
        Bid[i] = (i < static_cast<int>(bid_.size())) ? bid_[i] : OBLevel{0.0, 0};
        Ask[i] = (i < static_cast<int>(ask_.size())) ? ask_[i] : OBLevel{0.0, 0};
    }
}

} // namespace smdp
