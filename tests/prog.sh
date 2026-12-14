#!/bin/sh
# Random program differential tests: tests/prog.sh [first] [count]
# Each seed's functions are built by anvil and by gcc (-O0 and -O2); all
# must agree, linked by cc, by anvil, and run in the JIT.
cd "$(dirname "$0")/.." || exit 1
first=${1:-1}
count=${2:-200}
T=${TMPDIR:-/tmp}/anvil-prog.$$
mkdir -p $T
. tests/lib.sh
cc -std=c99 -O1 -w $PROGCFLAGS -o $T/progen tests/progen.c $(anvil_o -O1 $PROGCFLAGS) || exit 1   # PROGCFLAGS: sanitizers, say
fail=0
i=$first
while [ $i -lt $((first + count)) ]; do
    r=""
    $T/progen $i c $T/c.c || r="$r gen-c"
    $T/progen $i o $T/a.o || r="$r gen-o"
    if [ -z "$r" ]; then
        cc -std=c99 -w -O0 -c -o $T/c.o $T/c.c && cc -std=c99 -w -O2 -c -o $T/c2.o $T/c.c || r="$r cc"
        cc -o $T/x $T/c.o $T/a.o && timeout 10 $T/x > $T/out1 || r="$r run-O0"
        cc -o $T/x2 $T/c2.o $T/a.o && timeout 10 $T/x2 > $T/out2 && cmp -s $T/out1 $T/out2 || r="$r run-O2"
        $T/progen $i x $T/y $T/c.o && timeout 10 $T/y > $T/out3 && cmp -s $T/out1 $T/out3 || r="$r link"
        timeout 10 $T/progen $i j $T/c.o > $T/out4 && cmp -s $T/out1 $T/out4 || r="$r jit"
    fi
    if [ -n "$r" ]; then fail=$((fail+1)); echo "seed $i:$r"; fi
    i=$((i+1))
done
rm -rf $T
echo "program tests: $count seeds, $fail failed"
[ $fail = 0 ]
