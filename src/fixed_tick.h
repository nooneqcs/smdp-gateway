#pragma once
#include <cstdint>
#include <cstring>
#include <type_traits>
#include "derived.h"

struct alignas(64) FixedTick {
    uint64_t ts_ns;     // 切片时间（TSC 换算成 ns）
    int64_t  ino;       // 合约号
    uint32_t seq;       // 切片序号
    uint32_t flags;     // bit0=valid, bit1=dirty
    smdp::Derived dv;        // 固定长度派生量（原样拷贝）
};

static_assert(std::is_trivially_copyable<smdp::Derived>::value, "Derived must be POD");
