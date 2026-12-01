
## 待补测：硬件时间戳（2026-11-26 立项）
- T1 单包 TX 戳 / T2 单包 RX 戳 / T3 单口往返 RTT（同一 PHC 做差，免 PTP）
- T4 PHC 漂移（粗测 +44 ppm）/ T5 PHC vs rdtsc 对账
- 口径：T3 是"含对端 echo 开销的往返 RTT"，不对外称"端到端延迟"
- 依赖：笔记本接线 + echo 脚本；已验证 enable=0、read_time 可用

## 2026-11-26 P2 MIRP 编码基准（定案）
- 正确性：roundtrip 15 用例 ALL PASS（含 INT64_MIN/MAX、VInt 127/128/16383/16384）
- 快速版与 vector 版逐字节一致（fast_test ALL PASS）
- vector 接口：180 ns/pkt，其中 140 ns 是 push_back 容器开销（1.82 ns/字节，占 78%）
- 快速版（caller-provided buffer）：body 45.3 ns/pkt、full 45.9 ns/pkt、22.1 Mpps、77 B、7 域
- 按字节：编码 0.59 ns/B vs MIRP 解码 0.64 ns/B（35.87/56B/4域），同量级
- 24B 头成本约 0.6 ns
- 口径：L1/L2 热、-O3 -march=native、governor=performance、单线程
- 可选优化：PutVInt 由逐字节循环改 8 字节单写，预计 45→20 ns（未做）

## 2026-11-26 P2 编码优化：四种实现对比（定案）
最终采用 fast1（逐字节 while 循环 + caller buffer）：
- body 45.3 ns / 22.1 Mpps / 77 B / 7 域 / 0.59 ns/字节
- full 45.9 ns（24B 头约 0.6 ns）
对比（同数据、governor=performance、3000 MHz）：
- vector push_back 接口 180 ns（140 ns 为容器开销）
- 无分支 8 字节整写 266 ns
- 两级分支 2/3 字节精确写 198 ns
- 单分支 4 字节整写 229 ns
结论：宽存储重叠 + 不可预测长度分支是主要惩罚；最朴素的字节循环最快（4~6×）。
按字节：编码 0.59 ns/B vs MIRP 解码 0.64 ns/B（35.87/56B/4域），同量级。
正确性：15 用例 byte-identical（含 INT64_MIN/MAX、VInt 127/128/16383/16384）。

## 2026-11-26 P2 编码优化终结：6 种实现 + 机制结论
最终采用 fast1（逐字节 while 循环 + caller buffer）：
- 编码器本体（L1 热，64 tick）：33.9 ns/pkt，29.5 Mpps
- 端到端（4096 tick 真实多变）：45.3 ns/pkt，22.1 Mpps（对外口径）
- 理想下限（同一 tick）：28.5 ns
六种实现 body 耗时：push_back 180 / fast1 45.3 / fast2(8B无分支) 266 /
fast3(两级精确) 198 / fast4(单分支4B) 229 / fast5(无分支直写) 137
机制：fast1 的 p++ 与数据无关，分支预测允许投机执行，19 个 VInt 在 OoO 中重叠；
无分支版 p += 1+d1+d2 依赖数据，形成 19 级串行依赖链（19×~220cyc≈73ns，与实测吻合）。
结论：本机（Kaby Lake 4-wide）上 branch 是并行度来源，去掉分支反而慢 3–6 倍。
附加结论：结构体 176B→64B 无收益（44.7 vs 45.3），排除取数带宽假设。

## 2026-11-26 P2 编码：物理极限定位（定案）
- 标定：定长 32 位编码 12.57 ns / 122 B / 79.6 Mpps = 38 cycles / 31 stores
  => 本机 store 吞吐 = 1.2 cycles/store（Kaby Lake 单 store 端口），据此标定一切
- fast1（VInt）：L1 热 33.9 ns，约 70 次 store，理论下限 23-26 ns，达成 70-75%
- 差额分解：33.9 − 12.6 = 21.3 ns = 39 次额外 store(~13ns) + 19 次 zigzag(~8ns)
- 结论：编码瓶颈是 store 次数（1/cycle），非算力；VInt 每字节一次 store 与高速编码结构性冲突
- 三口径：VInt 真实 45.3 / VInt L1 33.9 / 定长 12.6（12.6 需放弃 MIRP 兼容，仅自有格式可用）
- 教训（DCE 三连）：1) 无消费点被删 2) asm 无 buf 操作数仍被删 3) 填充循环被 GCC 向量化
  铁律：先把 store 次数算出来，任何低于 store 下限（cycles = store 次数）的编码数字一律是假的

## ADR-001 编码器采用 VInt（MIRP），不采用定长
状态：已定
背景：编码器用途是生成 MIRP 报文供解码器/DPDK 链路验证，属测试工装；
      生产分发不走编码，而是解码后直接传内部结构体。
决策：编码器保持 VInt（fast1 实现），不改为定长。
理由：
 1) 输出格式必须与被测解码器一致，否则 round-trip 自证无意义、MIRP 兼容性丢失；
 2) 性能上无必要：45.3 ns = 22.1 Mpps，是真实行情峰值的 20 倍以上；
 3) 定长 12.6 ns / struct-on-wire 1.86 ns 的数据已记录，作为架构选型依据备查。
后续：若做下游分发层（Q2），采用 64B 内部结构（SimTickC 草案）直传，不经过编码。

## 2026-11-26 P2 真实行情回放编码（SimNow 908 条，4 合约）
数据源：SimNow CTP 行情落盘 ticks_simnow.bin（au2702/ag2702/cu2701/rb2701，120s）
校验：ts_backwards=0、zeroBidVol=0、roundtrip ALL PASS
三版演进（body，4 域：0x0003 + 0x1001×2 + 0x1002）：
- v1 绝对价位×10000：48.7 B / 33.4 ns / 30.0 Mpps
- v2 基准价偏移（CodecPrice 本意）：43.5 B / 29.3 ns / 34.1 Mpps
- v3 语义修正：Turnover 不×10000、OpenInterest 传变化量：39.9 B / 27.0 ns / 37.0 Mpps
结论：
1) 合成数据会低估 VInt 长度（造的数据 offset 仅 2B，真实价位 8 位→4B），
   基准必须用真实分布，否则口径失真；
2) 字段语义（Change vs 绝对值）直接影响报文长度与 store 次数，属协议理解而非优化技巧。
对比合成 7 域 77B：45.3 ns。真实 4 域 39.9B：27.0 ns（域数少、字节少、但每字节略贵）。

## 2026-11-26 P3 帧封装与发送路径（软件级验证完成）
- wire_frame.h：BuildUdpFrame（Ethernet14 + IPv4 + UDP，可选 VLAN tag）+ ParseUdpFrame
- wire_test：真实行情 908 条，帧往返 ALL PASS、VLAN ALL PASS、截断被拒、
  接收端（解帧→遍历域→解码）head 校验 OK；开销 42 B
- wire_tx：DPDK 发送路径，用 --vdev=net_pcap0 验证，sent=18160 failed=0，
  pcap 1.78MB；帧头 01:00:5e:00:00:01、192.168.99.1:40000 -> 239.0.0.1:1001，
  UDP 载荷 34-36 B 随 VInt 长度变化
- 下一步（需网卡）：换 -a 0000:01:00.0 真发，收端 rx_burst → 解帧 → 解码

## 2026-11-26 CTP 官方 API vs 自写解析：成本拆解
测量方法：perf stat 全进程 + rdtsc 打点回调
1) 官方 API 常驻开销：2.60G cycles/60s（0 tick 空载）≈ 43M cycles/s ≈ 单核 1.4%；
   context-switches 108k/60s ≈ 1800/s；user 0.09s vs sys 1.60s（内核网络栈为主）
   —— 收到 353 ticks 时 cycles 与空载差异在 ±1% 噪声内，per-tick 增量不可测
2) 回调内处理成本（我们自己的代码）：
   - 含 sscanf("%d:%d:%d")：avg 2941 / min 681 / max 18788 cycles
   - 改手写 ASCII 解析后：avg 157.2 / min 37 / max 549 cycles（≈52 ns）
   => sscanf 单项占 19 倍，且是 max 异常的主要来源
3) 对比自写 MIRP：解码 108 cycles/pkt、编码 27 ns/pkt（真实行情）
结论：CTP 官方 API 的每 tick 处理成本（157 cycles）与自写解析同量级，
      "官方 API 慢" 在 per-tick 不成立；成本在常驻线程唤醒与内核交互，
      低延迟优化的重点是绕开内核/减少唤醒/避免慢库函数，而非重写解析。

## 2026-11-28 锁定基线：L1 稀疏纯软件发单链（优化起点）
环境: v34/v35 自写 MyVis, veth(net_af_packet) 收, bin2wire 100pps, 单核(默认不绑), 未隔离, 每包1单, 每包1手.
口径:
  C  = rx_burst 返回 → 解码0x0003/0x1001/0x1002/0x0101/0x1011-18 + 快照/盘口 + 决策(买ask1,1手)
       + 建单(ref+订单表O(1))+状态INIT→SUBMITTED + 预风控(单笔/持仓预占/价格笼子/速率) + 编码(24B MIRP TypeID=2 + 32B WireOrder); 不含 free, 不含 tx, 不含收包, 不含回报
  B  = C + free 收包 mbuf
  B0 = 纯行情(解码+快照+free), NOTRADE
  S  = 建单+状态(每单)
  净 = 测 − 每 burst rdtsc 对开销(≈25.5ns, nb=1 全额)
结果 净 p50(ns): C 264, B 275, B0 154, S<10(计时精度内), 增量B−B0≈121
i210 单包 tx_burst(BURST=1,1000样本): 净 100.2 ns; W 组合 = 275+100.2 ≈ 375 ns
三轮(v35): B abs 318.3/291.7/300.3 净 292.8/266.2/274.7 中位274.7
p99: B0 240-447 / B 397-557, 未隔离核, 不作数
失效: v34/v36 绑核+chrt -f99 组更飘(Bnet 211-278), 弃用; loopback(i210 lpbk_mode)不支持(rx=0,opackets=0).
声明: 纯软件口径 = 硬件无关、柜台无关的纯CPU链; 不含收发包(硬件)/回报(柜台); 第9步tx属硬件侧, 不计入软件口径.

## 2026-11-28 口径修订：软件口径定为 C（去掉 free / 第8步）
canonical 纯软件发单链 = C = 264 ns 净 p50（100pps, 单核不绑不隔离, veth CPU 段, 每包1单）
  含: 1 解码(0003/1001/1002/0101/1011-18)+快照/盘口  2 决策(买ask1,1手)
      3 报单引用  4 订单表插入(O(1))  5 状态INIT→SUBMITTED
      6 预风控(单笔/持仓预占/价格笼子/速率)  7 编码(24B MIRP TypeID=2 + 32B WireOrder)
  不含: 8 free(rx mbuf 回收≈11ns, 收包侧资源管理, 随单发/批量变);
        9 tx(硬件侧, i210 单包净 100.2); 收包DMA; 回报(柜台)
理由: free 成本随批量/回收策略变化, 属接收资源管理, 不属"报文→订单"的公平软件口径
配套: B(含free)=275 降为参考; W组合(不含free)= C + X(100.2) ≈ 364ns;
      实际程序必须 free, 观测 W ≈ 375(B+tx); 增量 B−B0 ≈ 121; B0(含free)=154
范围: p50 only; p99 未隔离(600+)不作数; 机器未锁频 ±5–10%
失效: 绑核+chrt 组更飘(Bnet 211–278)已弃; i210 lpbk_mode 不支持(rx=0)

## 2026-11-28 定稿：L1 稀疏纯软件发单链 p50=260（p99 受环境限制≈400）
实现: v37（v34 L1 + g_otab 预触、timer 数组缩到 need+4096 并 memset、seg vector reserve 2*need、
      mlockall、store 预建 4096），逻辑同 L1。
环境: veth(net_af_packet), bin2wire 100pps, 单核(默认不绑), 未隔离, need=2000, 每包1单。
net = 测 − 当次 rdtsc 对开销(≈25.5)。
结果 净 p50 / p99 (ns), 三轮:
  C (rx→订单进buf, 不含free) p50 259.5 / 250.4 / 262.1 (中位 259.5) ; p99 398.8 / 432.1 / 401.5 (中位 ~402)
  B (C + free)             p50 272.8 / 263.4 / 275.5 (中位 272.8)
  S (建单+状态INIT→SUBMITTED) p50 10.7 / 19.7 / 10.7 ; p99 28–40
定稿:
  canonical 纯软件发单链 = C = 260 ns 净 p50 (与基线 264 一致, ±2%)
  含 1解码+快照/盘口 2决策 3报单引用 4订单表 5状态 6预风控 7编码
  不含 8 free(≈11ns) 9 tx(i210单包净100.2) 收包DMA 回报(柜台)
  W组合(不含free)= C + 100.2 ≈ 364ns
  增量与解析分项沿用: 解析+快照≈143, 加trade段≈121
p99=≈400: 未隔离核 OS 中断/调度抖动, 非链属性, 不作为对外指标;
  软件层已压尽(预触/缩数组/去realloc/mlockall/预建表); 再降只能 isolcpus=2 nohz_full=2 rcu_nocbs=2 (未做)
口径声明: 纯软件 = 硬件无关、柜台无关的纯CPU链; 不含收发包(硬件)/回报(柜台). 第9步 tx 属硬件侧.
失效: 绑核+chrt 组更飘(Bnet 211–278); i210 lpbk_mode 不支持(rx=0)

## 2026-11-28 ★重点★ v43 专用单遍 parser：L1 纯软件发单链 C=124（较基线 260 降 52%）
环境: 100pps, veth(net_af_packet), 单核(不绑), 未隔离, need=2000, 每包1单, 3.0GHz 锁频(turbo off)
净 = 测 − rdtsc 对开销(≈25.5). p50 only.
v43 架构改动:
  - 弃用 MarketVisitor/IterateDomainsT/DomainRef/Decode*；自写 parse_body 单遍:
      域头 = fid(uint16 LE) + size(uint16 LE) + body; VInt = zigzag + LEB128(GetVInt)
  - Hot 热行 56B/合约(codec,tick,bidOff,askOff,lastOff,cn,gaps,seen); 价格存 tick 整数偏移,
      决策时才转 double; 跳过 Book::ApplyDelta、不碰 ContractState
  - 0x0101 直接按偏移取(92 PriceTick / 100 CodecPrice / 108 InstrumentNo)
  - 报单帧模板化: 预建 98B, 每单 patch Ref/Ino/Px/Vol/Side 五字段(替 BuildUdpFrame 整帧重造)
  - keep-warm: 空闲跑手搭 32B 合法 body, 48 轮, 用独立 g_whot 不污染真实状态
  - 尾部: mlockall; g_otab/g_hot 预触; timer 数组 need+4096; seg vector reserve 2*need
结果(三轮, 净 p50/p99 ns):
  C(rx→订单进buf, 不含free): p50 111.8/123.7/139.8 (中位 123.7); p99 266/338/334 (中位~334)
  B(含free):                p50 143.1/152.4/167.8 (中位 152.4)
  S(建单+状态):              p50 12–23
优化链(中位 p50): 260(v37基) → 225(v40 模板编码 −13%) → 211(v41 +keep-warm −6%)
                                    → 197(v42 热行 −7%) → 124(v43 单遍parser −37%)  总 −52%
残余: 解析 ≈60–70; 其余 D(决策+建单+风控+alloc) + E(模板编码); p99 仍 OS-bound(未隔离)
下一步(未做): 预分配 mbuf 环形池(v44), 目标 100–110

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 isolcpus 隔离实验（结论：负收益，作废）
- 配置：grub 加 isolcpus=2 nohz_full=2 rcu_nocbs=2，重启后 cmdline 生效、/sys/.../isolated=2
- 5 轮（p99.sh，v54，--no-huge -m1024）：p50 153.3/149.5/150.8/164.9/167.3 → 中位 153.3
- p99：4887/3376/3598/5487/3197 ns → 中位 3.60 µs
- 对照默认核：p50 134、p99 3.25 µs → 隔离后 p50 更差、p99 无改善
- 核 2 上唯一 IRQ=134 nvme0q3（MSI-X managed，计数器全 0）→ 无活跃中断，非尾源；irqbalance 已停并 pkill
- [S] p99 出现 61–70 µs 离群（FIFO 99 + 独占核）→ 尾源为固件/SMM 或内核 veth 路径，非 OS 调度
- 判定：p99 3.2 µs 为该软件路径下限；isolcpus 无收益，已回滚
- 对外口径：稀疏 100pps 单包 p50 134 ns / p99 3.2 µs（默认核，未隔离）

## 2026-11-28 收包侧软件手段穷尽（p99 定稿：压不动）
- 三项全试，均对 p99 无效：
  1) 全 IRQ 搬 0-1 + irqbalance 停/disable/pkill → p99 3.27 µs 不变（核 2 仅剩 nvme0q3，计数 0）
  2) isolcpus=2 nohz_full=2 rcu_nocbs=2 + chrt -f 99 → p99 3.60 µs、p50 153，负收益已回滚
  3) sender taskset -c 3（原 core0）→ p50 中位 149.1（130.5–172.1）、p99 3.44 µs，无改善
- 机理：t_pkt 在 rte_eth_rx_burst 返回后取 → 收包耗时不计入 [C]；p99 尾巴是处理窗口内的固件 SMM/内核 IPI
- 对照：同 decode 在 hot_bench 紧循环 p99 197.5 ns、dense 回放 p99 0.42–0.51 µs → 差额全在到达/内核路径
- 定稿配置：p99.sh（sender core0）；p50 139.1 ns（后四轮 131.1–143.1，首轮 187.5 冷启动剔除）/ p99 3.27 µs

## 2026-11-28 稀疏 100pps 定稿（v62 每包基准，10 轮）
- 配置：grub 默认；p99.sh = irqbalance 停 + 全 IRQ 0-1 + app chrt -f 99 -l 2 + sender taskset -c 0；v62；--no-huge -m1024；100pps×2000×10 轮
- p50：94.8/100.8/106.1/109.8/116.1/116.8/117.5/123.1/126.5/127.8 → 中位 116.5、均值 113.9、区间 94.8–127.8
- p99：180.1/181.5/183.5/186.1/190.1/191.5/204.1/209.1/217.8/235.8 → 中位 190.8、均值 198.0
- 交叉验证：p99 190.8 ≈ hot_bench 紧循环 197.5 ns → 真实处理尾延迟，非收包/固件
- 口径：rx_burst 返回→订单进 buf（含 alloc、含 free 收包 mbuf）；单包单域；不含 tx_burst / DMA / 回报
- 说明：free(161 行) 在计时区内，此前"不含 free"未做到；本数含 free，~11ns 未剥离
- 作废：v54 d2-t_rx burst 口径的 p50 139 / p99 3.27µs 及相关 isolcpus/IRQ/sender 对比

## 2026-11-29 稀疏口径最终定稿（v66）
- 配置：i5-7400@3.0GHz 单核；64 合约（HN=64/OTABN=512，工作集 27KB）；100pps 稀疏；1 包 1 域（解出=建单）
- 入口：原始 wire 帧 → 42B(ETH/IP/UDP)偏移 → 24B MIRP 头(ParseMirpHeader) → 域 TLV 分派 + VInt(zigzag/LEB128) → 决策 → 预风控(手数/持仓/价格笼子/速率) → 发单侧状态写入 INIT→SUBMITTED + otab 插入([S] 11–12ns) → free rx mbuf → alloc → 98B 报单帧编码
- 结果（p99.sh 口径 5 轮）：p50 85.4/94.8/90.8/91.5/84.5 → 中位 90.8（84.5–94.8）；p99 151.8/170.8/176.2/151.5/156.1 → 中位 156.1（151.5–176.2）
- 不含：tx_burst、收包 DMA、veth/内核路径、回报往返、柜台
- 优化：v62 116.5→v66 90.8（−22%），p99 190.8→156.1（−18%）；10 对 A/B MEDIAN −31.3、POS 10/10
- 已否：-O3+flto(+60.8,0/10)、-O2+flto(+1.4,2/10)、free 移出(−5.7,7/10)、isolcpus/IRQ/核位、prefetch(+23)、POOL/工作集/keep-warm(噪声内)
- 密集对照：4 域/包 × 4540 包密集，254.8ns/包 = 63.7ns/单（吞吐摊薄口径，非单包延迟）

## 2026-11-29 两条主优化路径（对外讲述用）
### 路径一：行情解析（单遍 parser，v43）
- 弃用泛型 IterateDomainsT/Decode*，自写 parse_body：域头(fid 2LE + size 2LE)线性扫，VInt(zigzag/LEB128)内联，单遍直接填 hot 表
- 197 → 124 ns（−37%）；相对 v37 基线 260 累计 −52%
### 路径二：发单编码（报单帧模板化 + 常量拷贝，v40→v66）
- v40：启动预建 98B 完整帧(14+20+8+24+32)，运行时只 patch 5 字段(Ref/Ino/Px/Vol/Side)，260→225（−13%）
- v66：memcpy(out,g_tmpl,g_tflen) 的 g_tflen 为运行时变量 → 变长 memcpy 退化为函数调用；改常量 98 内联；llround(px*10000) → (int64)(x+0.5) 去 libm；116.5→90.8（−22%），p99 190.8→156.1
- 热路径零变长拷贝、零浮点库调用
### 备注
- 中间段（决策/预风控/建单+状态）仅 ~12ns，不是优化大头
- 已否：-O3/flto、free 移出、isolcpus、prefetch（详见负结果条目）

## 2026-11-29 里程碑：i210 启用 per-packet RX 硬件时间戳（DPDK e1000 PMD 补丁）
- 背景：i210 硬件支持 1588；但 e1000 PMD 的 igb_timesync_enable 只设 E1000_TSYNCRXCTL_ENABLED（仅 PTP 包打戳），普通数据包不打 → read_rx_timestamp 返回 -EINVAL(-22)
- 补丁：drivers/net/intel/e1000/igb_ethdev.c, igb_timesync_enable:
  tsync_ctl |= E1000_TSYNCRXCTL_ENABLED;  →  tsync_ctl |= E1000_TSYNCRXCTL_ENABLED | E1000_TSYNCRXCTL_TYPE_ALL;
- 构建：meson/ninja 静态重编(default_library=static) + ninja install 到 prefix /home/xjg/dpdk-install
  坑：pkg-config libdir 指向该 prefix，必须 install，否则静态链的是旧未打补丁库，会误判补丁无效
- 验证：read_rx_timestamp 返回 0；20 包时间戳逐包递增，间隔 5.0996ms（= 发送间隔 5ms + 抖动）
- 限制：read_tx_timestamp 仍 -22；i210 TX 打戳需 advanced TX 描述符 TS 位，legacy 描述符无 → TX 硬件戳未做
- 解锁：可测收包侧“线上到达(SFD) → rx_burst 返回”的硬件延迟（phc_now − rx_ts）；wire-to-wire 仍缺 TX 硬件戳
- 复现：igb_ethdev.c 上述一行 + 静态重编 + install 到 prefix

## i210 硬件时间戳可用性定案（2026-11-29）
环境：i210 / DPDK 25.11.3（igb PMD）/ 1G 链路。

### RX 硬件时间戳：可用（同钟差值口径）
- 读取：rte_eth_timesync_read_rx_timestamp（igb 读全局 RXSTMP）；需 timesync_enable + TSYNCRXCTL TYPE_ALL（已有补丁）。
- 实测 200pps 稀疏：(SYSTIM − RXSTMP) ≈ 18.6–19.6µs，随负载变（满载 min≈5.9µs）。这是"硬件戳 vs now"的绝对偏差，非代码错（rawdiff==diff_ns）。Intel 记录的 1G RX 延迟仅 448ns，与此 19µs 无关。
- 口径：同钟差值可用（间隔/抖动/环回往返/Rx→Tx 本地延迟）；绝对 wire→app 不对外报（19µs 随负载漂、未标定）。绝对需环回标定 + phc2sys。

### TX 硬件时间戳：可用（DPDK igb，已实测打通）
- rte_eth_timesync_read_tx_timestamp 在链路 up、包真正发出后返回有效戳：1G 实测 TSYNCTXCTL=0x11(VALID=1|ENABLED)、TXSTMP=20640ns、opkts=1。
- 之前反复 TXSTMP=0 的根因：dev_start 后链路还没协商好(~1-2s)就发包 → opkts=0（没发出）→ 无戳；不是打戳 bug。
- 关键：发 TX 前必须等 link up（轮询 rte_eth_link_get_nowait 直到 link_status=1）再发。
- enable：TSYNCTXCTL |= ENABLED（已去掉原先多余的 (3<<12)=MAX_ALLOWED_DLY，非主因）。
- Linux 参考 TX 延迟修正：1G 加 178ns（IGB_I210_TX_LATENCY_1000，DPDK 未减）。

### 结论
i210 的 RX、TX 硬件时间戳都可用，可做同钟硬件差值（Rx-Rx 区间/抖动、Tx-Rx 环回或本地"行情进→发单出"延迟）。绝对时间需 phc2sys + 标定，不对外。
（把上面这段粘进来）

## 处理段优化定稿（2026-11-29，100pps 口径）
- 口径：100pps（真实行情 2.5pps 加速至 100pps、4 合约聚合），单核、p50、已扣 rdtsc。
- 压缩链（net_pcap 软件路径）：46.0(in-band 打点) → 35.4(去打点) → 31.2(Order 单拷/32B store/模板对齐) → 30.2(now 出窗) → 28.0(-O3 native) → 25.9(touched 固定数组) → 25.3(VInt 快路径 + -flto)；-45%。
- 三档：net_pcap 路径 25.3(-O3native,p99≈63) / 28.3(-O2 可移植,p99≈78)；真卡 i210 路径 ~174.5。
- 结论：同一 100pps 口径，net_pcap 路径与真卡路径差 ~150ns，来自 DMA/每包内存访问；真卡 174.5 与指令级优化无关，降生产数只能改数据布局。
- 教训：in-band rdtsc 打点虚高窗口（46 含 ~11ns 计时）；pctp 取未排序数组 ≠ 中位。

- 定版（v81）：net_pcap 路径 -O3 25.9 / -O2 28.6（p99≈63/82）；touched 上限 64、无截断风险；真卡 i210 100pps ~174.5。

## 处理段优化与口径定稿（2026-11-29）
- 口径分层：纯软件处理段 = rx_burst 返回 → 订单入发送队列；不含 rx_burst/DMA、tx_burst、柜台。指标 [Cnet] 逐包净（已扣 rdtsc 对 ~26ns）；[B] 每包摊销（nb>1 时摊 burst 开销）。旧 90.8 = [B] 且含 in-band [S] 计时器 s0/s1。
- 数据（统一 -O2，5 次中位）：
  - net_pcap hot：解析 8.9ns/20字段(v81)，整段 [Cnet] 28.6ns(p99~82)；-O3 25.9 仅本机上限，不对外。
  - 真卡 100pps：v66(旧+计时器)175.4、v76(旧-去计时器)175.5、v81(新代码)143.8(p99~260)。
- 真卡分解：去计时器(v66→v76)=175.4→175.5=0（rdtsc 被 OoO 掩盖）；纯代码(v76→v81)=175.5→143.8=-31.7ns(-18%)。
- hot 分解：46.0(含计时器)→35.4(去计时器 -10.6)→28.6(代码, -O2；-O3 再 -2.7 但真卡相反)。
- 反常识1：-O3 在真卡更慢（v66-O2 180.8 vs v66-O3 203.5；v81-O2 143.8 vs v81-O3 168.4）→ 内存 bound 下代码膨胀负优化；生产/真卡/所有对外统一 -O2。
- 反常识2：同一代码优化在 hot(-6.8,-19%) 与真卡(-31.7,-18%) 比例几乎相同 → 双路径同比，是真优化，不是数字游戏。
- 反常识3：稀疏+全局 perf 计数无效——100pps 下 99.999% 是 warm_idle 空转（18.9s 跑 136G 指令/51G cycles），每包工作仅 ~130µs(0.0007%)，优化省下的 ~36µs 被淹没；延迟必须窗口内逐包 rdtsc，不能用 perf 总数。
- 方法坑：① in-band rdtsc 打点虚高被测窗口（旧 46 含 ~11ns，真实 ~35）；② pctp 取未排序数组≠中位，打印前必须 std::sort；③ 内插多戳在 -O3 下被重排，分项失真，跨编译级别比较无效；④ 稀疏跨 session 漂移，多次取中位。
- 数据源：ticks_simnow.bin 为真实 SimNow 行情（exchangeTsUs=CTP UpdateTime+UpdateMillisec，500ms 粒度；录制约 2.5pps/4 合约，加速至 100pps=64 合约聚合外推）；mirp_multi.pcap 时间戳为 encode 后抓包批处理伪时间戳，不可用于节奏。
- v66→v81 优化明细：去掉 s0/s1 in-band 戳；Order 单次拷贝 + spec_refs 从 g_otab 建帧；build 66B 常量头 + 一次 32B WireOrder 整块 store；g_tmpl alignas(64)；now 提出 burst；touched vector→固定数组[64]（无截断）；VInt 单字节快路径；-flto。
- 对外口径：解析 8.9ns/20字段（达 store 下限 91%，前 10% 量级，可复现）；薄链 28.6ns(-O2, net_pcap, 100pps，同档)；真卡 100pps 143.8ns(-18% vs 旧)。生产端到端受网卡/柜台共模影响，不列入个人能力口径。
- 待办：真卡 v81-O2 多跑取稳中位；大样本(≥10万) p99/max；数据布局 v83（Hot 补 64B 对齐 + 解出 ino 立刻 prefetch g_hot）冲真卡。

- 勘误（2026-11-29）：上方 98975e7/86a7063 中的「真卡 174.5」「46→25.3」作废。真卡正确值 = 143.8ns（-18% vs 旧 175.4）；46 是含 in-band [S] 计时器的旧口径、真实处理段约 35；且 -O3 在真卡为负优化（更慢），生产一律 -O2。以本文件末尾「处理段优化与口径定稿（2026-11-29）」为准。

## 含全解码处理段定稿（2026-11-30，统一 -O2）
- 数据集：mirp_out.pcap，n=256、4.00域/包、39.1B、182KB footprint（L2热）；纯CPU、payload预加载。
- 口径：-O2 -march=native；不含收包(DMA)/free/alloc池/发送；起点=遍历入口(含全解码)，终点=订单入队。
- 数：帧解析7.35 / 域遍历(noop)6.36 / 遍历+解码44.60 / 纯解码38.25 ns/包(9.56 ns/域、0.98 ns/B) / 整段[CHAIN]47.4 ns/包(含book+风控+建单+编码)。
- -O3 对照：纯解码31.9更优但整段48.2更差→O3只利单点计算、不利整段；统一-O2，31.9退役不再对外。
- 边界：与网关轻解析28.0(含free/alloc+轻parse)为不同harness不可直接比；book为简化1档，真5档更贵。

## 五档链路闭环（2026-11-30）
- 数据：SimNow 10:43 录制，上期所 18 品种 × 4 月 = 69 个有数据合约；67,026 条 / 607.5 s / 110.33 pps；活跃(>0.5/s) 61
- SimNow 仅 1 档；2~5 档为合成（SYNTH5，固定种子 12345，保留真实 bid1/ask1）
- 编码：0x32 快照 ×69 + 0x01 增量 ×6,449；白名单=上期所；TopicID 1001-1004；单报文 ≤1208B；同合约串不跨包
- 验证：ApplyDelta(快照,增量) == 下一帧，66,887 次比对，err price/vol/oi/turn/last 全 0
- 口径：110.33 pps 为合约更新率；组包后报文率 6518/607.5 ≈ 10.7 报文/s
- 作废：64 合约 6 所混装版（含 CFFEX T2612 等，会引入 tick 误差）

## 解析微基准稳定性（2026-11-30，各 20 次）
- L1（15.3 KB / 17 包）：min 1.981 / p50 1.988 / max 2.008，spread 1.4%，first 1.989 → last 1.982
- 流式（49.5 MB / 65,180 包）：min 2.321 / p50 2.322 / max 2.348，spread 1.2%，first 2.328 → last 2.322
- 结论：大小工作集均稳定、无热漂移；L1→流式 +16.8% 为内存层次税，非抖动（20 次稳定复现）
- 对外口径：生产（小合约集、工作集 L1）**1.99 cyc/字节**；全市场回放（压力上限）**2.32 cyc/字节**

## 主题1000 五档全量链路闭环 (2026-11-30)
- 输入 /tmp/sim7000.bin: 6527合约 59068条
- 编码 bin2wire5_v6(TopicID=1000,5档): snap=6527 delta=2989 pkts=9516 inst=6527 skip=0 drop=0
- verify5_v2: truth 6527合约/59068条, compares=52464, err price/vol/oi/turn/last 全0
- 修复: commit()漏分配 s.ino 导致全快照(delta=0); 改首帧 s.ino=++g_ino (早于build_snap_str)

## 2026-11-30 收尾: 0x1018核查 + verify5_v2清打印
- 0x1018: market.cpp/market2.cpp/market2_pf.cpp 均为 if(fid==0x1018){Double}else{VInt} 正确分支; Decode/EncodeCurrDelta 均裸8字节memcpy, delta_test通过. 判定无bug, 关闭.
- 端序注记: IterateDomainsT 域头 memcpy 读fid/fsz, double亦memcpy, 全栈host小端自洽; 仅对自编自解成立, 对齐官方wire字节序是协议层另一议题(五档verify测不出).
- verify5_v2: [D]/[V]/[SNAP]/[DBG]/[UNK] 加if(0)屏蔽, 输出仅truth/pkts两行; 重编需-msse4.1并链book/decode/delta/mirp/vint.cpp; 重跑compares=52464 err全0不变.

## 2026-11-30 档位语义第1步: OrderBook 有序簿+单测
- 协议(2026版P26-27) 0x1001: EventType '1'增/'2'改/'3'删, PriceLevel第几档; 变动事件序列为事务须按序处理, 处理完前超深度信息不能丢
- 旧Book固定5槽按下标覆盖, 跨档插入删除丢档(真bug); verify5自洽因encode同为下标diff+synth固定5档
- 新增 src/orderbook.h/.cpp: 可超N档有序簿, '1'加/'2'改/'3'删按价格定位, Publish取前5
- tests/orderbook_move_test.cpp 全PASS; 旧Book未动, 第2步再改encode

## 2026-11-30 档位语义第2步: encode价格簿diff + verify切OrderBook
- bin2wire5_v6 build_delta_str 改价格簿diff: 旧簿(s.bp/bv)vs新帧(r), 旧价缺->'3'删, 新价缺->'1'增, 同价量变->'2'改, PriceLevel用帧内rank
- verify5_v2 切OrderBook(新语义), 0x0103->LoadSnapshot(OBLevel,lv.Direction)
- 重跑: snap=6527 delta=3286 pkts=9813 compares=52464, err 全0
- 结论: 真实协议档位语义(增删移动)下端到端闭环全0, 不再是下标覆盖自洽
- 注: opt_tick.inc 6741条map初始化编译极慢(-O0 55s/-O2>92s), 离线工具用-O0; 后续可改数组+二分

## MIRP 解析性能实测(2026-11-30, harness_dec 纯解析)
- 语料 /tmp/hist_shfe.pcap: 历史2025-03-03、232合约、MIRP编码; pkts=159121, bytes=151298749(151MB), ~951B/包、~100域/包
- 口径: ParseMirpHeader + TLV域遍历 + 域体decode(ContractHead/ContractInfo/PriceLevelDelta/TradeSummary/PriceBookLevel), 不含簿组装
- 结果(单核 -O2 -msse4.1, 50轮中位, rdtsc_ovh=29cyc): cyc/B=4.34, cyc/包=4128, ns/包=1375.9, pkt/s=72.7万
- 拆解: 头+TLV遍历 0.76 cyc/B(=723cyc/包); 域体decode加~3.6 → 4.34
- 标注: 解析内核(软件层)非端到端; 完整A含OrderBook簿更新另测(此前34.8=OrderBook簿vector只增+全排序bug假值,需修截断)
- 工具: ~/smdp-gateway/benchmark/harness_dec.cpp/.binary

## MIRP 完整A(解析+簿)优化 2026-11-30: 9.08 cyc/B
- 语料 hist_shfe.pcap(151MB/159k包); 口径=头+TLV+域体decode+OrderBook更新(生产5档有序簿,有序插入不sort)
- 结果(单核 -O2 -msse4.1,50轮中位): cyc/B=9.08, cyc/包=8636, ns/包=2878.7, pkt/s=34.7万, ~86cyc/域
- 拆解: 解析内核4.34 + 簿更新4.74
- 演进: OrderBook sort版17.87 → 有序5档簿9.08; unordered_map版31(簿查hash/cache miss假值)
## 2026-12-01｜MIRP 解析（真实 i210 / DPDK rx_burst）定案

### 结论
真 i210 rx_burst 全解析：**3.033 cyc/B、2888 cyc/包、1.039M pps/核**（i5-7400@3.0、无 DDIO、锁频、单核）。
每域 ≈ 28.9 cyc。相对最初逐域回调版 4.905 → **−38%**。

### 环境 / 测量纪律（必须遵守，否则数字全飘）
- CPU i5-7400，`cpupower frequency-set -g performance`，4 核稳定 3000MHz（max=3000，无睿频，与 TSC 3.0 对齐）；
- 接收：`-l 2`（core2）；**发送必须 `taskset -c 0`**，否则抢占 core2 → cyc/B 虚高（曾见 8.05）；
- 单播：`--dmac=98:b7:85:26:8b:4c`、`--dev=enp2s0`（Realtek r8168 发），i210(0000:01:00.0) 绑 vfio + IOMMU type1 + 大页 1024×2MB；
- `cyc/B` 用 rdtsc 只夹内层解析循环（不含收包/轮询/free），是"纯解析"口径；
- 进程级 perf 在 DPDK 低包率下被 rx_burst 空轮询淹没（63e9 cycles vs 解析 0.46e9），**不可用**；per-domain 统计要跑 pcap harness。

### 数据管道
`csv2mdrec.py`（时段映射 `h = hh if hh>=20 else hh+24`）→ `downsample500.py`（每合约每 500ms 取最后一笔）→ `bin2wire5_v7`（关 0x32 快照、`s.topic=1000`、`--dmac` 单播）→ `~/shfedata/20250303_inc.pcap`。
产物：**159384 包 / 151,746,892 B，仅 TypeID=0x01 增量、无快照、TopicID=1000**。
域分布：0x1001=72.9%；fs=5 44.7% / fs=6 53.8% / fs=7 1.4%；fs=5 run avg 2.25、fs=6 run avg 2.61（均碎）。

### 优化链（真 i210、锁频绑核）
| 版本 | 改动 | cyc/B |
|---|---|---|
| visitor + Decode* | 初始 | 4.905 |
| bench3（手写 TLV + 0x1001 三字节快路） | 去掉回调/函数调用 | 3.211 |
| bench7（+ rdv 2 字节快路） | fs=6 占 54% | ~3.15 |
| **bench13（+ `__builtin_prefetch(p+128)`）** | 理论 128B≈L/cyc_per_B | **3.033** |

pcap 连续池对照：fast 3.26 → fast4 3.07；net_pcap 热 mbuf 4.33（偏热，不作生产）。

### 失败项（均更慢，已弃）
fast4 一次性大改(3.82)、去边界检查(3.35)、合并校验累加(3.29)、对齐参数(3.60)、PGO(3.45)、`__builtin_expect`(3.39)、跨包交错 fast2/3(4.9/4.86)、SIMD（fs=5/6 run 都短，覆盖不足）。
`-O3 -march=native` 也更差。

### 瓶颈判断
干净 pcap-harness perf：56.8 instr/域、8.7 branch/域、**0.54 branch-miss/域**、IPC 1.73。
误预测 ≈ 0.54×17 ≈ 9 cyc/域 ≈ 30%；其余 ~70% 为 load/指令/VInt。
变长 TLV 每域一次 fid 分派 → 每合约块结束必然误预测，属结构性；纯解析已到实操下限。

### 产物文件
`benchmark/harness_fast.cpp`(pcap 3.26)、`dpdk_parse_bench13.cpp`(最终 3.03)、`bench7/bench12/...`(实验)、`simd_feas.py`、`fsrun.py`。

