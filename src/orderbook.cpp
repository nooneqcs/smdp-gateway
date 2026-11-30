#include "orderbook.h"
#include <cmath>
namespace smdp {
void OrderBook::Clear(){ bid_.clear(); ask_.clear(); for(int i=0;i<kDepth;++i){ Bid[i]=OBLevel{0,0}; Ask[i]=OBLevel{0,0}; } }
static void ins(std::vector<OBLevel>& s,const OBLevel& lv,bool desc){
    auto it=s.begin(); for(;it!=s.end();++it){ if(desc?(lv.Price>it->Price):(lv.Price<it->Price)) break; }
    s.insert(it,lv); if((int)s.size()>OrderBook::kDepth) s.resize(OrderBook::kDepth);
}
void OrderBook::LoadSnapshot(const OBLevel& lv,char dir){
    auto& s=(dir=='0')?bid_:ask_; bool desc=(dir=='0');
    for(auto&e:s) if(std::fabs(e.Price-lv.Price)<1e-9){ e.Volume=lv.Volume; return; }
    ins(s,lv,desc);
}
void OrderBook::ApplyDelta(const PriceLevelDelta& ev,double codec,double tick){
    bool isBid=(ev.MDEntryType=='0'); auto& s=isBid?bid_:ask_; double px=codec+(double)ev.PriceOffset*tick;
    if(ev.EventType=='3'){ for(size_t k=0;k<s.size();++k) if(std::fabs(s[k].Price-px)<1e-9){ s.erase(s.begin()+k); break; } }
    else { bool f=false; for(auto&e:s) if(std::fabs(e.Price-px)<1e-9){ e.Volume=ev.Volume; f=true; break; } if(!f) ins(s,OBLevel{px,ev.Volume},isBid); }
}
void OrderBook::Publish(){ for(int i=0;i<kDepth;++i){ Bid[i]=(i<(int)bid_.size())?bid_[i]:OBLevel{0,0}; Ask[i]=(i<(int)ask_.size())?ask_[i]:OBLevel{0,0}; } }
}
