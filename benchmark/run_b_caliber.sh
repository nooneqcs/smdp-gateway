#!/bin/bash
set -e
BIN=${1:?bench_bin}; PREFIX=${2:?prefix}; PCAP=${3:?pcap}; RATE=${4:-8000}; shift 4
export LD_LIBRARY_PATH=${LD_LIBRARY_PATH:-/home/xjg/dpdk-install/lib/x86_64-linux-gnu}

env TARGET=41 EARLY=0 "$@" taskset -c 2 "$BIN" -l 2 -m 1024 \
    --file-prefix="$PREFIX" --iova-mode=pa > /tmp/rx25_${PREFIX}.out 2>&1 &
pid=$!
sleep 4
taskset -c 0 "$(dirname "$0")/pcap_replay" "$PCAP" enp2s0 "$RATE"
wait $pid
grep 'target=' /tmp/rx25_${PREFIX}.out | tail -1
