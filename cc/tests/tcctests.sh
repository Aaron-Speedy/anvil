#!/bin/sh
# Run tcc's tests2 (expected outputs included): cc/tests/tcctests.sh AVCC TCCDIR
# Skips the tests tcc itself skips on x86-64 and the ones about tcc's own
# diagnostics (60, 96), assembler (85, 98, 99) and binary float
# constants (70, a tcc extension). Pre-C23 code: -std=gnu17, as its ()
# declarations need (156, a C23 test, in C23).
AVCC=$1; D=$2/tests/tests2
T=${TMPDIR:-/tmp}/avcc-tcc.$$
mkdir -p $T
pass=0 fail=0 skip=0
for c in $D/*.c; do
    n=$(basename $c .c)
    case $n in 34_*|60_*|70_*|73_*|85_*|96_*|98_*|99_*) skip=$((skip+1)); continue;; esac
    args=""; flags=""
    case $n in
    31_args) args="arg1 arg2 arg3 arg4 arg5";;
    46_grep) args="[^* ]*[:a:d: ]+\:\*-/: \$ 46_grep.c";;
    esac
    if [ $n = 46_grep ]; then set -- '[^* ]*[:a:d: ]+\:\*-/: $' 46_grep.c; else set -- $args; fi
    std=-std=gnu17; [ $n = 156_typeof_unqual ] && std=   # C23
    (cd $D && timeout 30 $AVCC $std -w -o $T/x $n.c $flags -lm > $T/out 2>&1 && timeout 10 $T/x "$@" >> $T/out 2>&1)
    if diff -b $T/out $D/$n.expect > /dev/null; then pass=$((pass+1))
    else fail=$((fail+1)); echo "FAIL $n"; diff $T/out $D/$n.expect | head -4 | cut -c1-200; fi
done
rm -rf $T
echo "tcc tests2: $pass passed, $fail failed, $skip skipped"
