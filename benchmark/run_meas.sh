#!/usr/bin/env bash
set -u
LIB="$HOME/dpdk-install/lib/x86_64-linux-gnu"
RX="$HOME/smdp-gateway/dpdk_mirp_v25"
TX="$HOME/smdp-gateway/benchmark/bin2wire"
BIN="$HOME/smdp-gateway/benchmark/ticks_simnow.bin"
N=$(( $(stat -c%s "$BIN") / 96 ))
RATES="${*:-1000 100 0}"
sudo -v || exit 1
for R in $RATES; do
  sudo pkill -f dpdk_mirp_v25 2>/dev/null || true; sleep 1
  LOG=/tmp/meas_$R.log; : > "$LOG"; PF="m$$_$R"
  sudo env LD_LIBRARY_PATH="$LIB" "$RX" -l 1 -a 0000:01:00.0 --file-prefix="$PF" -- $N >"$LOG" 2>&1 &
  for i in $(seq 1 100); do grep -q "等待 MIRP 流量" "$LOG" && break; sleep 0.2; done
  grep -q "等待 MIRP 流量" "$LOG" || { echo "$R: RX未就绪"; continue; }
  sleep 6
  sudo "$TX" "$BIN" --dev=enp2s0 --rate="$R" >/dev/null 2>&1
  for i in $(seq 1 700); do grep -q "=== 结果" "$LOG" && break; sleep 0.2; done
  echo "===== rate=$R (N=$N) ====="
  grep -E "解出 .*入队|口径B|t6|p50|p99|分段" "$LOG" | tail -n 10
  sudo pkill -INT -f dpdk_mirp_v25 2>/dev/null || true; sleep 1
done
