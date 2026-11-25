#!/bin/sh
# Compare the encoder with GNU as: fuzz/asm.sh [seeds] [count]
cd "$(dirname "$0")/.." || exit 1
seeds=${1:-20}
count=${2:-2000}
T=${TMPDIR:-/tmp}/anvil-asm.$$
mkdir -p $T
cc -std=c99 -O1 -w -o $T/asmfuzz fuzz/asmfuzz.c || exit 1
fail=0
for s in $(seq 1 $seeds); do
    $T/asmfuzz $s $count $T/a.s $T/mine.bin || { echo "seed $s: asmfuzz failed"; fail=1; continue; }
    as --64 -o $T/a.o $T/a.s && objcopy -O binary --only-section=.text $T/a.o $T/gas.bin || { fail=1; continue; }
    if ! cmp -s $T/mine.bin $T/gas.bin; then
        off=$(cmp $T/mine.bin $T/gas.bin | awk '{print $5}' | tr -d ,)
        echo "seed $s: differs at byte $((off - 1))"
        awk -v off=$((off - 1)) '/^# / { if ($2 + 0 <= off) hit = prev } !/^#/ { prev = $0 } END { print hit }' $T/a.s
        fail=1
    fi
done
rm -rf $T
[ $fail = 0 ] && echo "assembler: $seeds x $count instructions match GNU as"
[ $fail = 0 ]
