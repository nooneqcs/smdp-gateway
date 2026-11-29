#pragma once
#include <cstdio>
#include <cstdint>

struct TradeStats { unsigned long long orders=0, fills=0, rej_noquote=0, rej_cross=0; };
static TradeStats g_trade;

template<class T>
static inline void trade_on_tick(const T& t){
    if (t.bid <= 0.0 || t.ask <= 0.0)      ++g_trade.rej_noquote;
    else if (t.ask < t.bid)                ++g_trade.rej_cross;
    else { ++g_trade.orders; ++g_trade.fills; }
}

__attribute__((destructor)) static void trade_dump(){
    fprintf(stderr, "[trade-final] orders=%llu fills=%llu noquote=%llu cross=%llu\n",
            g_trade.orders, g_trade.fills, g_trade.rej_noquote, g_trade.rej_cross);
}
