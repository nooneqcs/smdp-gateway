# MIRP 行情软件最终口径（A 净）

日期：2026-12-04
状态：定稿。对外只使用本文件的两个数；其余口径/路径/harness 全部作废。

## 定稿数值

| 口径 | µs/tick | 每包 |
|---|---|---|
| 解析（1–6，含 FeedAssembler） | **1.38** | ~575 ns |
| 全链路（1–14） | **1.45** | ~603 ns |

差值 0.07 µs/tick = 0x1001 解码 + 建簿 + 派生 + FixedTick + 策略 + 风控 + 报单编码。

## 精确定义

- 起点：rte_eth_rx_burst() 返回之后（A 口径），不含收包、DMA、线上、内核。
- 净值：已扣除 per-burst rdtsc 打点 0.061 µs/tick。
- 含：L2/L3/L4 检查、MIRP 头、FeedAssembler、域头遍历、target 匹配/首字节拒绝、0x1001 解码、建簿、派生、FixedTick ring、策略、风控、报单编码。
- 不含：rte_pktmbuf_free、真实发包（Tx::Send 空桩）、柜台、网络。
- 条件：i5-7400 单核 3.0GHz、无 DDIO；plain24.pcap（159,384 包、全部 TypeID=0x01、2.4 包/tick、约 945 B/包）；TARGET=41、EARLY=0；PF=256；融合 6+7 + 零拷贝 FixedTick；8000 pps；多轮均值。

## 复现

- 解析：benchmark/dpdk_parse_bench25_stop6.cpp，-DPF=256，STOP=6。
- 全链路：benchmark/dpdk_parse_bench25_pfconst.cpp，-DPF=256，STOP=14。
- 运行：bash benchmark/run_b_caliber.sh <bin> <prefix> ~/shfedata/plain24.pcap 8000
- 预期：解析 A 报告 ~1.44 → A 净 1.38；全链路 A 报告 ~1.51 → A 净 1.45。

## 作废清单（不再引用）

1.37 / 1.44 / 1.47 / 1.51 / 1.54 / 1.70 / 1.72 / 1.83；bench15 harness；B 口径；PARSEONLY / STOP 中间口径。

## 已证伪的优化（2026-12-04，ABBA 交错 4 轮）

| 手段 | 结果 (µs/tick) | 结论 |
|---|---|---|
| NTA 预取 locality 0（r114） | 1.534 vs 1.512（+1.5%） | 弃：非时态提前淘汰，二次访问回 L2/L3 |
| 跨包多行预取 XPKT=3（r116） | 1.4885 vs 1.4638（+1.69%） | 弃：pkt/burst 恒 1.00，机制零执行，差异为布局税 |
| -O3 -march=native（r117） | 1.5735 vs 1.4987（剔离群） | 弃：过度展开/调度，约 −5% |
| -O2 + PGO（r118） | 1.5713 vs 1.5110（+3.99%） | 弃：布局重排，约 −4% |
| 整包 15 行预取 / 双 line / unroll 2（早期） | 无收益或 +3.3% | 弃：L1 污染、过度展开 |

**结论**：热循环对代码布局极敏感，`-O2 + PF=256 + p+256(locality 1)` 为局部最优；任何编译层扰动 −2~5%。预取线、编译线关闭。

**方法学**：≤2% 的效应须同时满足「机制计数证明代码执行」+「ABBA 交错组间不重叠」，否则判为布局噪声（工具：`run_ab_interleaved.sh`、`ab_sum.py`）。

**基线复现**：r118 基线 1.5110 − 0.061 = **1.4500 µs/tick**，与对外口径一致。

## 变更

- 2026-12-04：覆盖旧口径，定稿 A 净：解析 1.38 / 全链路 1.45。
- 2026-12-04：记录 r114–r118 证伪（NTA / XPKT / -O3 -march / PGO）与 ABBA 方法学；预取线与编译线关闭。
