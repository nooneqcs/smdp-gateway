#!/usr/bin/env bash
set -u
LIB="$HOME/dpdk-install/lib/x86_64-linux-gnu"
RX="$HOME/smdp-gateway/dpdk_mirp_v15"
TX="$HOME/smdp-gateway/benchmark/bin2wire"
BIN="$HOME/smdp-gateway/benchmark/ticks_simnow.bin"
LOG=/tmp/uni.log
N=$(( $(stat -c%s "$BIN") / 96 ))
RATE="${1:-1000}"
sudo -v || exit 1
sudo pkill -f dpdk_mirp_v15 2>/dev/null || true; sleep 1
: > "$LOG"; PF="uni$$"
sudo env LD_LIBRARY_PATH="$LIB" "$RX" -l 1 -a 0000:01:00.0 --file-prefix="$PF" -- 1000000000 >"$LOG" 2>&1 &
for i in $(seq 1 100); do grep -q "等待 MIRP 流量" "$LOG" && break; sleep 0.2; done
if ! grep -q "等待 MIRP 流量" "$LOG"; then echo "RX未就绪"; tail -20 "$LOG"; exit 1; fi
MAC=$(grep -o 'i210 MAC = [0-9a-f:]*' "$LOG" | tail -1 | awk '{print $4}')
echo "[*] i210 MAC = $MAC (dummy 已发，交换机应已学习)"
sleep 6
echo "[*] 单播发送 rate=$RATE -> dmac=$MAC"
sudo "$TX" "$BIN" --dev=enp2s0 --dmac="$MAC" --rate="$RATE"
sleep 3
sudo pkill -INT -f dpdk_mirp_v15 2>/dev/null || true; sleep 1
echo "============ 结果 (期望 解出=$N) ============"
grep -E "\[mac\]|\[mon\]|解出|入队" "$LOG" | tail -n 20
