#!/bin/sh
# Language coverage tests: cc/tests/lang.sh AVCC
# Each cc/tests/lang/*.c is built by gcc and by avcc (at -O0 and -O1,
# linked and in the JIT); every output must match gcc's. A test whose
# first line is "// avcc-only" has its expected output in NAME.out (for
# constructs gcc does not accept). A test with a line "// cflags: FLAGS"
# is also built with FLAGS by both, where gcc's program then runs (the
# CPU has what the flags ask for).
AVCC=$1
cd "$(dirname "$0")/lang" || exit 1
T=${TMPDIR:-/tmp}/avcc-lang.$$
mkdir -p $T
pass=0 fail=0
for f in *.c; do
    n=${f%.c}
    if head -1 $f | grep -q "avcc-only"; then
        cp $n.out $T/want
    else
        gcc -std=gnu23 -w -pthread -o $T/g $f -lm && timeout 60 $T/g > $T/want 2>&1 || { echo "$n: gcc failed"; fail=$((fail+1)); continue; }
    fi
    r=""
    for o in 0 1 2; do
        $AVCC -O$o -pthread -o $T/a $f -lm 2> $T/err && timeout 60 $T/a > $T/got 2>&1 && cmp -s $T/want $T/got || r="$r O$o"
    done
    $AVCC -run $f > $T/got 2>&1 && cmp -s $T/want $T/got || r="$r jit"
    fl=$(sed -n 's,^// cflags: ,,p' $f | head -1)
    if [ -n "$fl" ] && gcc -std=gnu23 -w $fl -pthread -o $T/g $f -lm 2>/dev/null && timeout 60 $T/g > $T/want 2>&1; then
        for o in 0 1 2; do
            $AVCC $fl -O$o -pthread -o $T/a $f -lm 2> $T/err && timeout 60 $T/a > $T/got 2>&1 && cmp -s $T/want $T/got || r="$r $fl-O$o"
        done
        $AVCC $fl -run $f > $T/got 2>&1 && cmp -s $T/want $T/got || r="$r $fl-jit"
    fi
    if [ -n "$r" ]; then echo "$n:$r"; fail=$((fail+1)); else pass=$((pass+1)); fi
done
rm -rf $T
echo "language tests: $pass passed, $fail failed"
[ $fail = 0 ]
