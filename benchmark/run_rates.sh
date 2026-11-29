#!/usr/bin/env bash
set -u
LIB="$HOME/dpdk-install/lib/x86_64-linux-gnu"
RX="$HOME/smdp-gateway/dpdk_mirp_v13_eee"
TX="$HOME/smdp-gateway/benchmark/bin2wire"
BIN="$HOME/smdp-gateway/benchmark/ticks_simnow.bin"
LOG=/tmp/rr.log
N=$(( $(stat -c%s "$BIN") / 96 ))
RATES="${*:-1000 100 10 0}"
sudo -v || exit 1
txdrop(){ ip -s link show enp2s0 | awk '/TX:/{getline; print $4}'; }

printf "%-6s %-6s %-6s %-6s %-6s %-10s %-8s\n" RATE 收 解出 丢失 TXdrop miss/err
for R in $RATES; do
  sudo pkill -f dpdk_mirp_v13_eee 2>/dev/null || true; sleep 1
  : > "$LOG"; PF="rr$$_$R"
  sudo env LD_LIBRARY_PATH="$LIB" "$RX" -l 1 -a 0000:01:00.0 --file-prefix="$PF" -- 1000000000 >"$LOG" 2>&1 &
  for i in $(seq 1 100); do grep -q "等待 MIRP 流量" "$LOG" && break; sleep 0.2; done
  if ! grep -q "等待 MIRP 流量" "$LOG"; then echo "$R: RX未就绪"; continue; fi
  sleep 6
  d0=$(txdrop)
  sudo "$TX" "$BIN" --dev=enp2s0 --rate="$R" >/dev/null 2>&1
  sleep 3
  d1=$(txdrop)
  line=$(grep "\[mon\]" "$LOG" | tail -1)
  recv=$(echo "$line" | sed -n 's/.*收=\([0-9]*\).*/\1/p')
  dec=$(echo "$line"  | sed -n 's/.*解出=\([0-9]*\).*/\1/p')
  miss=$(echo "$line" | sed -n 's/.*miss=\([0-9]*\).*/\1/p')
  err=$(echo "$line"  | sed -n 's/.*err=\([0-9]*\).*/\1/p')
  printf "%-6s %-6s %-6s %-6s %-6s %-10s %-8s\n" "$R" "${recv:-?}" "${dec:-?}" "$((N-${dec:-N}))" "$((d1-d0))" "$miss/$err"
  sudo pkill -INT -f dpdk_mirp_v13_eee 2>/dev/null || true; sleep 1
done
