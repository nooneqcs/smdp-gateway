#include "market2.h"

namespace smdp {

void MarketVisitor::OnDomain(const DomainRef& d) {
    const int16_t fid = d.FieldID;

    if (fid == 0x0003) {
        ContractDeltaHead h;
        if (DecodeContractHead(d, h) >= 0) {
            cur_ino_ = h.InstrumentNo;
            cur_ = &store_.Get(cur_ino_);
            touched_.push_back(cur_ino_);
            if (cur_->last_change_no != 0 && h.ChangeNo != cur_->last_change_no + 1) ++cur_->gaps;
            cur_->last_change_no = h.ChangeNo;
        }
        return;
    }
    if (fid == 0x1001) {
        PriceLevelDelta ev;
        if (cur_ && DecodePriceLevelDelta(d, ev) >= 0) {
            if (ev.PriceLevel <= 1) {
                double p = (ev.EventType == '3') ? 0.0
                         : cur_->codecPrice + (double)ev.PriceOffset * cur_->priceTick;
                int64_t v = (ev.EventType == '3') ? 0 : ev.Volume;
                if (ev.MDEntryType == '0') { cur_->bid = p; cur_->bidVol = v; }
                else                       { cur_->ask = p; cur_->askVol = v; }
            } else {
                cur_->book.ApplyDelta(ev, cur_->codecPrice, cur_->priceTick);
            }
        }
        return;
    }
    if (fid == 0x1002) {
        TradeSummary ts;
        if (cur_ && DecodeTradeSummary(d, ts) >= 0) {
            cur_->last         = cur_->codecPrice + (double)ts.LastPriceOffset * cur_->priceTick;
            cur_->volume      += (int64_t)ts.VolumeChange;
            cur_->openInterest+= (double)ts.OpenInterestChange;
            cur_->turnover    += ((double)ts.VolumeChange * cur_->codecPrice
                                 + (double)ts.TurnoverOffset * cur_->priceTick) * cur_->volMultiple;
        }
        return;
    }
    if (fid >= 0x1011 && fid <= 0x1018) {
        if (fid == 0x1018) {
            double cd;
            if (cur_ && DecodeCurrDelta(d, cd)) cur_->trade.CurrDelta = cd;
            return;
        }
        int64_t off;
        if (cur_ && DecodeSingleVIntOff(d, off)) {
            double price = cur_->codecPrice + (double)off * cur_->priceTick;
            switch (fid) {
            case 0x1011: cur_->trade.HighestPrice    = price; break;
            case 0x1012: cur_->trade.LowestPrice     = price; break;
            case 0x1013: cur_->trade.OpenPrice       = price; break;
            case 0x1014: cur_->trade.ClosePrice      = price; break;
            case 0x1015: cur_->trade.UpperLimitPrice = price; break;
            case 0x1016: cur_->trade.LowerLimitPrice = price; break;
            case 0x1017: cur_->trade.SettlementPrice = price; break;
            }
        }
        return;
    }
    if (fid == 0x0101) {
        ContractInfo ci;
        if (DecodeContractInfo(d, ci) >= 0) {
            cur_ino_ = ci.InstrumentNo;
            cur_ = &store_.Get(cur_ino_);
            cur_->info = ci;
            cur_->codecPrice = ci.CodecPrice;
            cur_->priceTick  = ci.PriceTick;
            cur_->volMultiple= ci.VolumeMultiple;
        }
        return;
    }
    if (fid == 0x0102) { TradeMarketData t; if (DecodeTradeMarketData(d, t) >= 0) store_.Get(t.InstrumentNo).trade = t; return; }
    if (fid == 0x0103) { PriceBookLevel lv; if (DecodePriceBookLevel(d, lv))      store_.Get(lv.InstrumentNo).book.LoadSnapshotLevel(lv); return; }
}

} // namespace smdp
