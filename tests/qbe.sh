#!/bin/sh
# Run QBE's test suite through anvil, with QBE itself as the oracle.
#   tests/qbe.sh QBEDIR [test.ssa...]
# QBEDIR is a built QBE source tree. Each test is compiled four ways and
# must print its expected output (or exit 0) every time:
#   qbe     QBE's assembly, linked by cc (the oracle)
#   obj     anvil object file, linked by cc
#   link    anvil's own linker, with the driver compiled by cc -c
#   jit     anvil's JIT, with the driver loaded from its object file
cd "$(dirname "$0")/.." || exit 1
Q=$1
[ -x "$Q/qbe" ] || { echo "usage: tests/qbe.sh QBEDIR [tests]"; exit 2; }
shift
T=${TMPDIR:-/tmp}/anvil-qbe.$$
mkdir -p $T
. tests/lib.sh
cc -std=c99 -O1 -w -o $T/qbe2av tests/qbe2av.c $(anvil_o -O1) || exit 1
tests=$*
[ -n "$tests" ] || tests=$(ls $Q/test/[!_]*.ssa)
extract() {
    awk "/^# >>> $1/ {p=1; next} /^# <<</ {p=0} p" $2 | sed -e 's/# //' -e 's/#$//'
}
run() {   # name, then the command; compares with $T/out if non-empty
    if [ -s $T/out ]; then
        timeout 10 "$@" a b c > $T/got 2>/dev/null
        cmp -s $T/got $T/out && return 0
    else
        timeout 10 "$@" a b c > /dev/null 2>&1 && return 0
    fi
    return 1
}
pass=0 fail=0 skip=0
for t in $tests; do
    n=$(basename $t .ssa)
    if grep -q '\benv\b' $t; then skip=$((skip+1)); printf '%-16s skip (env)\n' $n; continue; fi
    extract driver $t > $T/drv.c
    extract output $t > $T/out
    r=""
    # oracle
    if $Q/qbe -o $T/q.s $t && cc -g -o $T/q $( [ -s $T/drv.c ] && echo $T/drv.c ) $T/q.s -lpthread 2>/dev/null; then
        run $T/q || r="$r qbe"
    else r="$r qbe-build"; fi
    # anvil object + cc
    if $T/qbe2av -o $T/a.o $t 2>$T/err && cc -o $T/a $( [ -s $T/drv.c ] && echo $T/drv.c ) $T/a.o -lpthread 2>>$T/err; then
        run $T/a || r="$r obj"
    else r="$r obj-build"; fi
    # driver as an object for the anvil linker and JIT
    objs=""
    if [ -s $T/drv.c ]; then cc -c -fPIC -o $T/drv.o $T/drv.c 2>/dev/null; objs=$T/drv.o; fi
    if $T/qbe2av -x $T/x $t $objs 2>>$T/err; then
        run $T/x || r="$r link"
    else r="$r link-build"; fi
    if grep -q thread $t; then :; else
        run $T/qbe2av -j $t $objs -- || r="$r jit"
    fi
    if [ -z "$r" ]; then pass=$((pass+1)); printf '%-16s ok\n' $n
    else fail=$((fail+1)); printf '%-16s FAIL:%s\n' $n "$r"; sed 's/^/    /' $T/err | head -5; fi
done
rm -rf $T
echo "qbe tests: $pass passed, $fail failed, $skip skipped"
[ $fail = 0 ]
