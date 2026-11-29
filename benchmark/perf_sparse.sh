#!/usr/bin/env bash
set -u
LIB="$HOME/dpdk-install/lib/x86_64-linux-gnu"
RX="$HOME/smdp-gateway/dpdk_mirp_v17"
TX="$HOME/smdp-gateway/benchmark/bin2wire"
BIN="$HOME/smdp-gateway/benchmark/ticks_simnow.bin"
sudo -v || exit 1
command -v perf >/dev/null || { echo "!! no perf (apt install linux-tools-common linux-tools-generic)"; exit 1; }
sudo pkill -f dpdk_mirp_v17 2>/dev/null || true; sleep 1
: > /tmp/p.log
sudo env LD_LIBRARY_PATH="$LIB" "$RX" -l 1 -a 0000:01:00.0 --file-prefix="pf$$" -- 1000000000 >/tmp/p.log 2>&1 &
for i in $(seq 1 100); do grep -q "等待 MIRP 流量" /tmp/p.log && break; sleep 0.2; done
grep -q "等待 MIRP 流量" /tmp/p.log || { echo "RX未就绪"; tail -5 /tmp/p.log; exit 1; }
sleep 6
sudo "$TX" "$BIN" --dev=enp2s0 --rate=1000 --repeat=1000 >/dev/null 2>&1 &
sleep 2
PID=$(pgrep -f dpdk_mirp_v17 | head -1)
echo "[*] PID=$PID, perf stat 5s (about 5000 tick)..."
sudo perf stat -p "$PID" -e cycles,instructions,branch-instructions,branch-misses,cache-references,cache-misses,L1-icache-load-misses,LLC-load-misses -- sleep 5 2>/tmp/perf.txt
sudo pkill -INT -f dpdk_mirp_v17 2>/dev/null || true
sudo pkill -INT -f bin2wire 2>/dev/null || true
echo "============ perf ============"
cat /tmp/perf.txt
