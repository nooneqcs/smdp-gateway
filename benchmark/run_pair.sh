#!/usr/bin/env bash
set -u
RATE="${1:-1000}"; REPEAT="${2:-1}"
LIB="$HOME/dpdk-install/lib/x86_64-linux-gnu"
RX="$HOME/smdp-gateway/dpdk_mirp_v13_eee"
TX="$HOME/smdp-gateway/benchmark/bin2wire"
BIN="$HOME/smdp-gateway/benchmark/ticks_simnow.bin"
LOG=/tmp/e2e_rx.log; PF="rx$$"

sudo -v || { echo "need sudo"; exit 1; }
echo "[*] 停旧接收进程"
sudo pkill -f dpdk_mirp_v13_eee 2>/dev/null || true
sleep 1; : > "$LOG"

echo "[*] 起接收端 v13 (prefix=$PF)"
sudo env LD_LIBRARY_PATH="$LIB" "$RX" -l 1 -a 0000:01:00.0 --file-prefix="$PF" -- 1000000000 >"$LOG" 2>&1 &

for i in $(seq 1 100); do grep -q "等待 MIRP 流量" "$LOG" && break; sleep 0.2; done
if ! grep -q "等待 MIRP 流量" "$LOG"; then
  echo "!! 接收端未就绪"; tail -n 20 "$LOG"; sudo pkill -f dpdk_mirp_v13_eee; exit 1
fi

echo "[*] 发送 rate=$RATE pps repeat=$REPEAT"
sudo "$TX" "$BIN" --dev=enp2s0 --rate="$RATE" --repeat="$REPEAT"

sleep 3
sudo pkill -INT -f dpdk_mirp_v13_eee 2>/dev/null || true
sleep 1
echo "============ 接收端结果 ============"
grep -E "\[mon\]|解出|入队|口径B|topic" "$LOG" | tail -n 25
echo "==================================="
echo "[*] enp2s0 TX："
ip -s link show enp2s0 | sed -n '/TX:/,+1p'
