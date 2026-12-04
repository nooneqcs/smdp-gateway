#pragma once
#include <atomic>
#include <cstdint>
#include "fixed_tick.h"

template<size_t N>
struct FixedRing {
    static_assert((N & (N-1)) == 0, "N must be power of 2");
    FixedTick buf[N];
    alignas(64) std::atomic<uint32_t> head{0};
    alignas(64) std::atomic<uint32_t> tail{0};

    bool push(const FixedTick& t){
        uint32_t h = head.load(std::memory_order_relaxed);
        uint32_t tl = tail.load(std::memory_order_acquire);
        if (((h + 1) & (N-1)) == tl) return false;
        buf[h] = t;
        head.store((h + 1) & (N-1), std::memory_order_release);
        return true;
    }
    bool pop(FixedTick& t){
        uint32_t tl = tail.load(std::memory_order_relaxed);
        if (tl == head.load(std::memory_order_acquire)) return false;
        t = buf[tl];
        tail.store((tl + 1) & (N-1), std::memory_order_release);
        return true;
    }
};
