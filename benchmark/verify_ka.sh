#!/usr/bin/env bash
set -u
LIB="$HOME/dpdk-install/lib/x86_64-linux-gnu"
RX="$HOME/smdp-gateway/dpdk_mirp_v15"
LOG=/tmp/ka15.log
sudo -v || exit 1
command -v tcpdump >/dev/null || { echo "!! 没装 tcpdump (apt install tcpdump)"; exit 1; }
sudo pkill -f dpdk_mirp_v15 2>/dev/null || true; sleep 1
: > "$LOG"
sudo env LD_LIBRARY_PATH="$LIB" "$RX" -l 1 -a 0000:01:00.0 --file-prefix="ka$$" -- 1000000000 >"$LOG" 2>&1 &
for i in $(seq 1 100); do grep -q "等待 MIRP 流量" "$LOG" && break; sleep 0.2; done
grep -q "等待 MIRP 流量" "$LOG" || { echo "!! v15 未就绪"; tail -20 "$LOG"; exit 1; }
echo "[*] v15 已起，抓 0x88b5 dummy，共 75 秒（60s 保活那次要落到窗口里）..."
sudo timeout 75 tcpdump -i enp2s0 -n -q 'ether proto 0x88b5' > /tmp/ka.txt 2>/dev/null
CNT=$(grep -c . /tmp/ka.txt)
sudo pkill -INT -f dpdk_mirp_v15 2>/dev/null || true; sleep 1
echo "============ 结果 ============"
echo "抓到 0x88b5 dummy 帧数 = $CNT   (≥1 即 60s 保活生效)"
cat /tmp/ka.txt
