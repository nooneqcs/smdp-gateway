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

## 变更

- 2026-12-04：覆盖旧口径，定稿 A 净：解析 1.38 / 全链路 1.45。
