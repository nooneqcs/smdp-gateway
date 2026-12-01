# MIRP 解析优化结果（2026-12-01）

## 环境
- CPU: Intel Core i5-7400 4C4T 3.0GHz，L3 6MB，无 DDIO
- 网卡: Intel I210 (0000:01:00.0, vfio-pci) 收；Realtek RTL8111 (enp2s0) 发
- 语料: /tmp/hist_shfe_fixed.pcap，159,588 包 / 151,839,755 B / 232 合约
- 发送: pcap_replay enp2s0 rate=20000；接收: DPDK rx_burst 32

## 1. pcap 回放（harness_scan.cpp，离线读取）
| 路径 | cyc/B | cyc/包 | ns/包 | pps |
|---|---|---|---|---|
| 全解析 IterateDomainsT | 2.7537 | 2619.97 | 873.33 | 1,145,039 |
| 扫描 ScanTarget | 1.6482 | 1568.38 | 522.80 | 1,912,774 |
降 40.1%（target=41，等价性 sink=18446744073709458416 / tdom=379152 两版一致）

## 2. i210 + DPDK 生产路径（dpdk_parse_bench14/15）
| 配置 | cyc/B | cyc/包 | ns/包 | pps |
|---|---|---|---|---|
| 全解析 target=0 | 3.5828 | 3358.44 | 1119.5 | 893,271 |
| 扫描 target=41 | 1.8278 | 1715.43 | 571.8 | 1,748,830 |
| 扫描 − prefetch | 2.0489 | 1930.44 | 643.5 | 1,554,050 |
| 纯域头遍历 NOPF=2 | 1.7075 | 1599.06 | 533.0 | 1,876,103 |
| 只解 MIRP 头 NOPF=3 | 0.1919 | 179.77 | 59.9 | 16,688,383 |
| 只走 burst NOPF=4 | 0.1236 | 116.05 | 38.7 | 25,850,026 |

## 3. 单包预算（571.8 ns）
- burst/mbuf/UDP 判定: 38.7 ns
- ParseMirpHeader: 21.2 ns
- 域头串行遍历: 473 ns（约 90 域 → 15.8 cycle/域，受 fs 串行依赖 + DRAM 冷读限制，MLP=1）
- 过滤（解 0x0003 ino + hit）: 38.7 ns

## 4. per-tick（每记录线上 42.7 B，232 合约）
| 分位 | chg/slice | 字节 | 扫描 µs/tick | 纯遍历下限 µs/tick |
|---|---|---|---|---|
| p50 | 57 | 2,434 | 1.48 | 1.39 |
| mean | 53.4 | 2,280 | 1.39 | 1.30 |
| p90 | 89 | 3,800 | 2.32 | 2.16 |
| max | 202 | 8,625 | 5.26 | 4.91 |

## 5. 已证伪的优化
- 整包预取(PKTPF): −1.4% / +0.3%，无收益
- 去 prefetch: +12%，必须保留
- FASTGATE 合并 ETH/IP/UDP 校验: 0.09%，无收益
原因：瓶颈是 DRAM 冷读 + fs 串行依赖（MLP=1），非指令数。

## 6. 后续方向
- 多核分包（1.5–2.5×，per-tick 减半）
- Xeon + 服务器网卡 + DDIO（域遍历约 −30%）
- 协议层：固定长域头或包内索引（需改协议）

## 7. 单合约早停（2026-12-01）
包内 0x0003 块的顺序：全语料 88.8% 严格按 ino 升序，乱序集中在 ino 186–227 尾部（222/224 被插到 205/207 之间），对 target=41 无影响。

| 模式 | cyc/B | cyc/包 | ns/包 | 相对基线 |
|---|---|---|---|---|
| EARLY=0 全走 | 1.8511 | 1731.50 | 577 | — |
| EARLY=1 早停+未命中重走 | 1.4836 | 1385.66 | 462 | −20% |
| EARLY=2 纯早停 | 0.7028 | 659.81 | 220 | −62% |

- 正确性证据：EARLY=3 逐包对比 early vs 全走，131,533 包 **mism=0**。
- 生产采用 **EARLY=1**：构造上可证明正确（未命中即重走全量，与顺序无关），per-tick 1.40 → 1.12 µs。
- EARLY=2 仅在真实流量上的 violation 计数器连续为 0 后启用，并保留重走兜底。
- 规范依据（接口规范 v1.22 6.2.2）：语法 `((合约增量行情头域)(分价表变动域)<=2N(其他事件域)<=1)>0/\<=M`，只约束“最多 M 个合约块”，**不约束块之间顺序**；规范只保证 ①PacketNo 递增 ②分价表变动事件严格按序 ③同一合约域串必在同一报文内。
- 编解码示例 v1.12 的增量推送报文每包仅 1 个合约域串；唯一多合约出现在 4.2.1 增量查询应答（ino 0→1），不足以作为顺序依据。

## 8. 与官方文档的逐项核对
| 项 | 官方示例字节 | 实现 | 一致 |
|---|---|---|---|
| MIRP 报文头 | 24B，Length 不含头 | ParseMirpHeader | ✓ |
| 域头 | FieldID Int16 + FieldSize Int16 | mirp.h | ✓ |
| 0x0003 | InstrumentNo VInt + ChangeNo VInt | DecodeSVInt×2 | ✓ |
| 0x1001 | 6B：EventType/MDEntryType + 3×VInt | DecodePriceLevelDelta | ✓ |
| 0x1002 | 4×VInt | bench13 4×rdv | ✓ |
| 0x1011–0x1017 | 单 VInt | decode_event | ✓ |
| 0x1018 | 8B double（虚实度） | memcpy double | ✓ |
| VInt | Varint + ZigZag | zz() | ✓ |

上线前待补：
- 真实部署每主题有 A/B 两路组播（大厦通道/张江通道，主备切换），接入需按 `PacketNo` 去重。
- 主题参数：1000=5 档/端口 21000，1001=1 档/端口 21001，0.5s 采样、延时 0s、单边。
- 编解码示例基于规范 v1.10，规范已至 v1.22（新增 TAS/套利 ProductClass），解析 ProductClass 时以 v1.22 为准。

## 9. 官方示例反向对拍（2026-12-01）
用 `benchmark/verify_official_example.cpp` 把《编解码示例》v1.12 第 3.1.1 节“报单”示例的 40 字节 MIRP 报文直接喂给解析器：

- Length=16、TopicID=1001 与示例一致；
- 0x0003 → InstrumentNo=0、ChangeNo=1，与示例一致；
- 0x1001 → EventType='1'(增加)、MDEntryType='0'(买)、PriceLevel=1、PriceOffset=0、Volume=1，与示例一致；
- 结果 PASS。

结论：格式锚双向闭环——构造的字节与官方示例同构，官方示例字节也能被本解析器逐字段正确解码。
