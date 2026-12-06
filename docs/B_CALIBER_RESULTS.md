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

## PFX 去分支（2026-12-05，r132）

把热循环的 `if(fid==0x0003)` 分支去掉：
- 目标块头用 1 字节 varint 前缀判定（41 → 0x52，唯一、精确）；
- `hit = is_tgt | (hit & !is_hdr)` 掩码更新，不产生分支；
- 只保留 `hit && fid==0x1001` 的稀有分支（约 2.4 次/包）。

| 组 | 全链路 (µs/tick) | 均值 |
|---|---|---|
| 基线 | 1.515 / 1.517 / 1.475 / 1.515 | 1.5055 |
| PFX | 1.342 / 1.337 / 1.335 / 1.347 | 1.3402 |

ABBA 4 轮，组间不重叠，**−10.98%**，ev/orders 一致。
A 净折算：**解析 ≈1.21、全链路 ≈1.28 µs/tick**（对外新口径；1.38/1.45 保留为基线）。
前提：target 的 varint 为单字节（<64）；≥64 回退原路径。**不依赖包内顺序/分布。**

逐包等价校验（`benchmark/dpdk_parse_bench25_eq.cpp`）：

    EQ mism=0 pkts=144742 found_ref=60754 found_pfx=60754 ne_ref=353107 ne_pfx=353107

## PFX2：通用 1/2 字节前缀（2026-12-05，r133）

在 PFX 基础上把前缀长度做成模板参数：
- target varint 为 1 字节（<64，如 41→0x52）：只比 1 字节，**不读第二字节**；
- 2 字节（≥64）：比 2 字节，仍精确；>2 字节回退原路径；
- `hit` 仍是掩码更新，唯一保留的分支是 `hit && fid==0x1001`。

| 组 | 全链路 (µs/tick) | 均值 |
|---|---|---|
| 基线 | 1.581 / 1.507 / 1.524 / 1.516 | 1.5320 |
| PFX2 | 1.288 / 1.284 / 1.288 / 1.272 | 1.2830 |

ABBA 4 轮，组间不重叠，**−16.25%**（剔除离群 −15.4%），ev/orders 一致。
A 净折算：**解析 ≈1.15、全链路 ≈1.22 µs/tick**（对外口径；1.38/1.45 保留为基线）。

逐包等价（`benchmark/dpdk_parse_bench25_eq2.cpp`）：

    TARGET=41  : mism=0 pkts=143864 found 60487/60487 ne 350906/350906
    TARGET=100 : mism=0 pkts=143712 found 4224/4224   ne 7692/7692

## 变更

- 2026-12-04：覆盖旧口径，定稿 A 净：解析 1.38 / 全链路 1.45。
- 2026-12-04：记录 r114–r118 证伪（NTA / XPKT / -O3 -march / PGO）与 ABBA 方法学；预取线与编译线关闭。
- 2026-12-05：PFX 去分支，全链路 1.5055→1.3402（−10.98%），逐包等价 mism=0；更正「0x0003 分支结构性无解」的旧结论。
- 2026-12-05：PFX2（1/2 字节前缀）全链路 1.5320→1.2830（−16.25%），41/100 逐包等价 mism=0；A 净 解析≈1.15/全链路≈1.22。

## per-tick 软件处理段延迟定案（2026-12-06）

### 口径
- 窗口：`c0`（rte_eth_rx_burst 返回后）→ `c1`（consume_fixed 后、mbuf_free 前）。
- 含：包校验 + 预取 + MIRP 头 + 纯解析 + 建簿 + ComputeDerived + fixring.push + 策略。
- 不含：网卡 DMA、rx_burst/轮询、mbuf_free、真实报单发送（tx.Send 仍是 stub）。
- `us/tick = cyc/hz/ticks`（直接除；不再用 938B/包 常数折算）。

### 环境与到达模式（实测）
- i5-7400 + i210 千兆，performance governor，3.00GHz，无 DDIO。
- **每包 1.001 次 rx_burst**（NB1=1382, NB2=2 / 1384 包）：1KB 包在 1G 线上占 8.2µs，
  空轮询 45.4ns/次（22.02 次/µs），物理上不可能攒批。
- 语料 plain24.pcap 全量 159,384 包；target=41 包级出现率 40.4%，tick 出单率 27.7%。

### 主数（8k 均匀、全语料、performance，多轮 0.83±0.01）
| 项 | µs/tick |
|---|---|
| **合计** | **0.83** |

分解（A/B 实测，同一二进制族，求和自洽）：
| 环节 | µs/tick | 测量方法 |
|---|---|---|
| burst 整包预取 | 0.09 | v_pct2 − v_c0b（c0 位置差） |
| 包校验（以太网/IP/UDP/长度） | 0.02 | -DNOCHK |
| MIRP 头（24B 拷贝） | 0.05 | inline memcpy 迁移量 |
| 循环 + mbuf 冷读 | 0.19 | -DNOCB 作差（= 2.4 × 80ns） |
| 纯解析（SIMD 早停，不含建簿） | 0.32 | parse 0.413 − 建簿 0.089 |
| 建簿 ApplyEvent | 0.089 | -DNOAPPLY（46 cyc/事件，5.8 事件/tick） |
| ComputeDerived | 0.02 | -DNOCOMPUTE |
| fixring.push | 0.05 | -DNOPUSH（上限，含可能被 DCE 的项） |
| 策略 consume_fixed | 0.014 | g_strat |

### 正确性
`segchk2 plain24.pcap`：158,529 包逐包事件内容哈希 mismatch = 0。

### 作废记录（勿引用）
- **1.6 µs/tick**：来自 skip 30000 的低活跃段（出单率 9.5%）。该段大多数包不含 target，
  必须扫完整包才能确认"没有"，解析被拖到 1.18。不代表语料平均，作废。
- 20k(0.76) 与 8k(0.83) 的差：发流密度导致，非生产口径。
- "burst 预取进 L2" 是方案名，不是实测结论；无 DDIO，每包首次访问仍是 DRAM 冷读。

### 复现
- `benchmark/pcap_replay.cpp`：支持 `rate` / `tickgap_us` / `maxticks` / `skipticks`。
- 主测量源码：`benchmark/dpdk_parse_bench26_caliber.cpp`（含 PCT 分位、tcarry 修正、
  g_parse/g_strat 打点）。A/B 开关见各变体：NOAPPLY / NOCOMPUTE / NOPUSH / NOCHK / NOBURSTPF / FB / PFN。
- 授权数据 `~/shfedata` 不入仓。

## 全链路补整包预取 + 分位（2026-12-06）

- bench25 原本**没有整包预取**（仅 `prefetch0` 下一包首行，nb=1 时不生效）。
  补上每包 15 条 `rte_prefetch1` 后：**0.977 → 0.728 µs/tick（−25.5%）**，
  4 轮 `pkts=159384 / ev=379152 / orders=17507` 完全一致。
- **全链路**（收包后→编码→OMS→发送调用，发送为桩）：
  **mean 0.73 / p50 0.72 / p99 1.31 / p999 1.55 µs/tick**（n=66,410）
- **纯解析**（AVX2 定位目标块）：mean 0.32 / p50 0.31 / p99 0.69 µs/tick
- 优化路径：逐域 1.29 → SIMD 0.99 → 去环直调 0.97 → **整包预取 0.73（累计 −43%）**
