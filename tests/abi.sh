#!/bin/sh
# Random calling-convention tests: tests/abi.sh [first] [count]
# Each seed must print the same thing for C->C, C->anvil, anvil->C and
# anvil->anvil, linked by cc, by anvil, and run in the JIT.
cd "$(dirname "$0")/.." || exit 1
first=${1:-1}
count=${2:-200}
T=${TMPDIR:-/tmp}/anvil-abi.$$
mkdir -p $T
. tests/lib.sh
cc -std=c99 -O1 -w -o $T/abigen tests/abigen.c $(anvil_o -O1) || exit 1
fail=0
i=$first
while [ $i -lt $((first + count)) ]; do
    r=""
    $T/abigen $i c $T/c.c && cc -std=c99 -w -c -o $T/c.o $T/c.c || r="$r gen-c"
    $T/abigen $i o $T/a.o || r="$r gen-o"
    if [ -z "$r" ]; then
        cc -o $T/x $T/c.o $T/a.o && $T/x > $T/out1 || r="$r run-cc"
        : > $T/part1; : > $T/part2; : > $T/part3; : > $T/part4
        awk -v d=$T 'BEGIN {n = 1} /^--$/ {n++; next} {print > (d "/part" n)}' $T/out1
        for k in 2 3 4; do cmp -s $T/part1 $T/part$k || r="$r mismatch$k"; done
        $T/abigen $i x $T/y $T/c.o && $T/y > $T/out2 && cmp -s $T/out1 $T/out2 || r="$r link"
        $T/abigen $i j $T/c.o > $T/out3 && cmp -s $T/out1 $T/out3 || r="$r jit"
        rm -f $T/part*
    fi
    if [ -n "$r" ]; then fail=$((fail+1)); echo "seed $i:$r"; cp $T/c.c $T/../abi-fail-$i.c 2>/dev/null; fi
    i=$((i+1))
done
rm -rf $T
echo "abi tests: $count seeds, $fail failed"
[ $fail = 0 ]
