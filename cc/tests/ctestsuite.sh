#!/bin/sh
# Run the c-testsuite single-exec tests: cc/tests/ctestsuite.sh AVCC DIR [mode]
# (pre-C23 code: -std=gnu17, as its () declarations need)
# DIR is a checkout of github.com/c-testsuite/c-testsuite; mode is exe
# (default, linked by anvil) or run (JIT). Prints failures and a count.
AVCC=$1; D=$2/tests/single-exec; MODE=${3:-exe}
T=${TMPDIR:-/tmp}/avcc-cts.$$
mkdir -p $T
pass=0 fail=0
for c in $D/*.c; do
    n=$(basename $c .c)
    exp=$c.expected
    if [ "$MODE" = run ]; then
        timeout 10 $AVCC -std=gnu17 -lm -run $c > $T/out 2>$T/err
        rc=$?
    else
        if timeout 30 $AVCC -std=gnu17 -o $T/x $c -lm 2>$T/err; then
            timeout 10 $T/x > $T/out 2>>$T/err; rc=$?
        else rc=200; fi
    fi
    if [ $rc = 0 ] && cmp -s $T/out $exp; then pass=$((pass+1))
    else fail=$((fail+1)); echo "FAIL $n (rc $rc) $(head -c 150 $T/err | tr '\n' ' ')"; fi
done
rm -rf $T
echo "c-testsuite ($MODE): $pass passed, $fail failed"
