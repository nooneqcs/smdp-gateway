# MIRP 行情软件 B 口径定稿

日期：2026-12-04
状态：定稿。此后对外只用本口径；1.70 与 1.72 同档（±1.5%），不再讨论复现差异。

## 口径（B）
- 起点：rte_eth_rx_burst() 调用入口（nb>0 那次），PMD 开始处理该包。
- 终点：域头遍历 / BookEvent / 报单编码，按档位。
- 含：PMD 描述符轮询、mbuf 组装、Eth/IP/UDP/MIRP 头解析、域头遍历、FeedAssembler、0x1001 解码、建簿、派生、策略、风控、报单编码。
- 不含：DMA/PHY/线上、空闲轮询、mbuf free、真实发包（Tx::Send 空桩）、柜台、网络。
- 打点：per-burst rdtsc；净值 = 报告值 - 0.061 µs/tick（76.7 cyc x 2.4 / 3GHz）。
- A→B 收包折算：+0.093 µs/tick（38.7 ns/包 x 2.4；bench15 NOPF4）。

## 定稿数值（B 净）
| 范围 | µs/tick | 含打点 |
|---|---|---|
| 1-5 收包→域头遍历（无 target） | 1.21 | 1.27 |
| 域头扫描+target（简历“解析”） | 1.37 | - |
| 1-7 到 BookEvent（+字段解码） | 1.59 | 1.65 |
| 1-14 全链路（简历“全链路”） | 1.70（1.70-1.72 同档） | 1.76 |

- 1.37 = bench15 域头扫描（含 target 匹配，不含 0x1001 解码）。
- 1.70 = bench25 单合约全链路（B 净），prefetch p+128、EARLY=0、target=41。
- 2026-12-04 复测（3 轮均值）：1-5 1.21 / 1-7 1.59 / 1-14 1.70。

## 条件
- i5-7400（4C4T，3.0GHz，L3 6MB），无 DDIO；i210 vfio-pci；发送 enp2s0。
- plain24.pcap：159,384 包 / 160,991,188 B；全部 TypeID=0x01；2.4 包/tick；约 945 B/包。
- TARGET=41、EARLY=0、prefetch p+128、8000pps、单核绑核、3.0GHz；多轮均值。

## 复现
- 编译：benchmark/dpdk_parse_bench25_pff.cpp / _pf.cpp / _stop.cpp（-O2 -std=c++17）。
- 运行：bash benchmark/run_b_caliber.sh <二进制> <prefix> <pcap> <rate> [ENV...]

## 边界
- 单合约 target=41；包内合约顺序为模拟构造（真实行情源不可得）。
- 全链路终点为报单编码；Tx::Send 空桩，不含实际发包。
- 不含柜台与网络；不是 wire-to-wire。
- 跨机建议同时给 cyc/B 或注明 3.0GHz。

## 变更
- 2026-12-04：定稿 B 口径；锁定解析 1.37 / 全链路 1.70（简历 1.72 同档）；复测 1-5/1-7/1-14 = 1.21/1.59/1.70。
