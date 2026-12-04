#!/bin/bash
# run_ab_interleaved.sh — 交错 A/B，抵消会话漂移
# 用法: sudo ./run_ab_interleaved.sh <binA> <binB> <轮数(偶数≥4)> <prefix> [pcap] [pps] [KEY=VAL...]
# 调度: 第1轮 A B，第2轮 B A …（ABBA 对称）；每轮前清大页；结束自动汇总
set -u
if [ "$(id -u)" -ne 0 ]; then echo "错误: 必须 root（VFIO/IOVA PA）"; exit 1; fi
[ $# -ge 4 ] || { sed -n '2,5p' "$0"; exit 1; }
A=$1; B=$2; ROUNDS=$3; PFX=$4; shift 4
U=${SUDO_USER:-$(id -un)}
HOMEDIR=$(getent passwd "$U" | cut -d: -f6)
REPO=${REPO:-$HOMEDIR/smdp-gateway}
RUN=$REPO/benchmark/run_b_caliber.sh
PCAP=${1:-$HOMEDIR/shfedata/plain24.pcap}; [ $# -gt 0 ] && shift
PPS=${1:-8000};                            [ $# -gt 0 ] && shift
EXTRA=("$@")
export LD_LIBRARY_PATH=${LD_LIBRARY_PATH:-$HOMEDIR/dpdk-install/lib/x86_64-linux-gnu}

[ -f "$RUN" ] || { echo "找不到 $RUN"; exit 1; }
[ $((ROUNDS % 2)) -eq 0 ] || echo "提示: 轮数为奇数，漂移抵消不完整（建议偶数，如 4）"

LOGDIR=/tmp/ab_$PFX; rm -rf "$LOGDIR"; mkdir -p "$LOGDIR"
LOG=$LOGDIR/run.log; : > "$LOG"

wait_huge() {
  local f=0 i
  for i in $(seq 1 60); do
    f=$(awk '/HugePages_Free/{print $2}' /proc/meminfo)
    [ "${f:-0}" -ge 1024 ] && return 0
    sleep 0.1
  done
  echo "WARN: HugePages_Free=${f:-?} < 1024" | tee -a "$LOG"
}

n=0
run_one() {  # $1=tag(A|B) $2=bin $3=num
  local tag=$1 rp="${PFX}_$(echo "$1" | tr 'AB' 'ab')$3"
  rm -f /dev/hugepages/*map_* 2>/dev/null || true
  wait_huge
  echo "=== [$tag] run#$3 $(basename "$2") prefix=$rp ===" | tee -a "$LOG"
  env LD_LIBRARY_PATH="$LD_LIBRARY_PATH" bash "$RUN" "$2" "$rp" "$PCAP" "$PPS" \
      ${EXTRA[@]+"${EXTRA[@]}"} >>"$LOG" 2>&1
  local rc=$?
  if [ -f "/tmp/rx25_$rp.out" ]; then
    cp "/tmp/rx25_$rp.out" "$LOGDIR/"
    grep -h 'us/tick=' "/tmp/rx25_$rp.out" | sed "s/^/[$tag] /" | tee -a "$LOG"
  else
    echo "WARN: 未生成 /tmp/rx25_$rp.out (rc=$rc)" | tee -a "$LOG"
  fi
  sleep 2
}

for ((r=1; r<=ROUNDS; r++)); do
  if (( r % 2 == 1 )); then SEQ="A B"; else SEQ="B A"; fi
  for t in $SEQ; do
    n=$((n+1))
    if [ "$t" = A ]; then run_one A "$A" "$n"; else run_one B "$B" "$n"; fi
  done
done

echo "" | tee -a "$LOG"
echo "===== summary  prefix=$PFX  rounds=$ROUNDS =====" | tee -a "$LOG"
python3 - "$LOGDIR" "$PFX" <<'PYEOF' 2>&1 | tee -a "$LOG"
import glob,re,sys,statistics
d,pfx=sys.argv[1],sys.argv[2]
def col(tag):
    v=[];pb=[]
    for f in sorted(glob.glob(f"{d}/*{pfx}_{tag}*.out")):
        t=open(f,errors="ignore").read()
        v +=[float(m.group(1)) for m in re.finditer(r"us/tick=([0-9.]+)",t)]
        pb+=[float(m.group(1)) for m in re.finditer(r"pkt/burst=([0-9.]+)",t)]
    return v,pb
a,apb=col("a"); b,bpb=col("b")
def fmt(name,v):
    if not v: return f"{name}: (no data)"
    sd=statistics.stdev(v) if len(v)>1 else 0.0
    return f"{name}: n={len(v)} mean={statistics.mean(v):.4f} min={min(v):.4f} max={max(v):.4f} sd={sd:.4f}"
print(fmt("A",a)); print(fmt("B",b))
if a and b:
    ma,mb=statistics.mean(a),statistics.mean(b); dlt=(mb-ma)/ma*100
    who="A faster" if dlt>0 else ("B faster" if dlt<0 else "equal")
    print(f"delta(B-A) = {dlt:+.2f}%   ({who})")
    if abs(dlt)<1.0: print("verdict: |delta|<1% → 无效应，勿据此采纳")
if apb and bpb:
    print(f"pkt/burst: A={statistics.mean(apb):.2f} B={statistics.mean(bpb):.2f}  (恒 1.00 时跨包类实验无效)")
PYEOF
