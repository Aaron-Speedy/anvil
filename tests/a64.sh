#!/bin/sh
# AArch64 tests: tests/a64.sh [first] [count]
# Needs qemu-aarch64-static and clang with the aarch64 target (for the C
# halves and tests/a64rt.c, a freestanding runtime); skipped without.
# - random programs (progen) for AArch64 at -O0..2, C halves by clang -O0
#   and -O2, linked by anvil: the output must equal the x86-64 run's
# - random calling-convention tests (abigen) against clang's AAPCS64, all
#   four pairings, linked by anvil and by ld.lld when it is there
# - tests/a64.c: hand-written cases, the same module on both targets, and
#   its code through llvm-objdump (every word an instruction or marked data)
cd "$(dirname "$0")/.." || exit 1
first=${1:-1}
count=${2:-100}
Q=qemu-aarch64-static
CL="clang --target=aarch64-linux-gnu -ffreestanding -fno-builtin -fno-stack-protector -nostdlib -ffp-contract=off -w"
if ! command -v $Q > /dev/null || ! echo 'int x;' | $CL -x c -c -o /dev/null - 2>/dev/null; then
    echo "a64 tests: skipped (needs $Q and clang for aarch64)"
    exit 0
fi
T=${TMPDIR:-/tmp}/anvil-a64.$$
mkdir -p $T
cc -std=c99 -O1 -w -o $T/progen tests/progen.c && cc -std=c99 -O1 -w -o $T/abigen tests/abigen.c &&
cc -std=c99 -O1 -w -rdynamic -o $T/hand tests/a64.c -lm && $CL -O1 -c -o $T/rt.o tests/a64rt.c || exit 1
LLD=; command -v ld.lld > /dev/null && LLD=ld.lld && $CL -O1 -DA64RT_START -c -o $T/rts.o tests/a64rt.c
fail=0
note() { fail=$((fail+1)); echo "$1"; }
export ANVIL_TARGET
i=$first
while [ $i -lt $((first + count)) ]; do
    r=""
    # the reference: x86-64, gcc
    ANVIL_TARGET= $T/progen $i c $T/c.c && ANVIL_TARGET= $T/progen $i o $T/a.o &&
        cc -w -o $T/x $T/c.c $T/a.o && $T/x > $T/ref || r="$r x86"
    ANVIL_TARGET=aarch64
    $T/progen $i c $T/ca.c && $CL -O0 -c -o $T/c0.o $T/ca.c && $CL -O2 -c -o $T/c2.o $T/ca.c || r="$r gen"
    for o in 0 1 2; do
        [ -n "$r" ] && break
        c=c$((o / 2 * 2))
        ANVIL_OPT=$o $T/progen $i x $T/y $T/$c.o $T/rt.o && timeout 10 $Q $T/y > $T/out && cmp -s $T/ref $T/out || r="$r prog-O$o"
    done
    ANVIL_TARGET=
    [ -n "$r" ] && note "progen seed $i:$r"
    r=""
    ANVIL_TARGET=aarch64
    $T/abigen $i c $T/b.c && $CL -O1 -c -o $T/b.o $T/b.c || r="$r gen"
    for o in 0 2; do
        [ -n "$r" ] && break
        ANVIL_OPT=$o $T/abigen $i x $T/z $T/b.o $T/rt.o && timeout 10 $Q $T/z > $T/out || { r="$r run-O$o"; break; }
        : > $T/p1; : > $T/p2; : > $T/p3; : > $T/p4
        awk -v d=$T 'BEGIN {n = 1} /^--$/ {n++; next} {print > (d "/p" n)}' $T/out
        for k in 2 3 4; do cmp -s $T/p1 $T/p$k || r="$r abi$k-O$o"; done
        if [ -n "$LLD" ] && [ $o = 0 ]; then
            ANVIL_OPT=$o $T/abigen $i o $T/ba.o && $LLD -static -o $T/z2 $T/b.o $T/ba.o $T/rts.o &&
                timeout 10 $Q $T/z2 > $T/out2 && cmp -s $T/out $T/out2 || r="$r lld"
        fi
    done
    ANVIL_TARGET=
    [ -n "$r" ] && note "abigen seed $i:$r"
    i=$((i+1))
done
for o in 0 1 2; do
    ANVIL_OPT=$o $T/hand x86 > $T/h86 2>&1 || note "a64.c -O$o: x86 run failed"
    ANVIL_OPT=$o $T/hand a64 $T/h $T/rt.o > $T/herr 2>&1 && timeout 10 $Q $T/h > $T/ha 2>&1 || { note "a64.c -O$o: aarch64 build or run failed"; head -5 $T/herr; }
    cmp -s $T/h86 $T/ha || { note "a64.c -O$o: differs"; diff $T/h86 $T/ha | head -10; }
    # every instruction decodes (tables are marked as data)
    if command -v llvm-objdump > /dev/null; then
        ANVIL_OPT=$o $T/hand a64 $T/h.o && llvm-objdump -d $T/h.o > $T/hd &&
            ! grep -E '<unknown>|udf' $T/hd > $T/hbad || { note "a64.c -O$o: undecodable code"; head -3 $T/hbad; }
    fi
done
rm -rf $T
echo "a64 tests: $count seeds, $fail failed"
[ $fail = 0 ]
