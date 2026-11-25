#!/bin/sh
# Run AFL++ in parallel: one main and N-1 secondary instances.
# Usage: fuzz/run.sh [instances] [seconds]   (output in $OUT, default fuzz/out)
cd "$(dirname "$0")"
N=${1:-4}
T=${2:-0}
OUT=${OUT:-out}
export AFL_SKIP_CPUFREQ=1 AFL_I_DONT_CARE_ABOUT_MISSING_CRASHES=1 AFL_NO_UI=1
export ASAN_OPTIONS="abort_on_error=1:halt_on_error=1:symbolize=0:detect_leaks=0"
export UBSAN_OPTIONS="halt_on_error=1:abort_on_error=1"
V=""; [ "$T" != 0 ] && V="-V $T"
IN=seeds; [ -d $OUT/main/queue ] && IN=-   # resume
mkdir -p $OUT
afl-fuzz -M main -i $IN -o $OUT -m none -t 2000 $V -- ./apifuzz > $OUT/main.log 2>&1 &
i=1
while [ $i -lt $N ]; do
    afl-fuzz -S s$i -i $IN -o $OUT -m none -t 2000 $V -- ./apifuzz > $OUT/s$i.log 2>&1 &
    i=$((i+1))
done
wait
