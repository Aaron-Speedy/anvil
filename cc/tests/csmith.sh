#!/bin/sh
# csmith differential tests: cc/tests/csmith.sh AVCC CSMITHDIR [first] [count]
# CSMITHDIR has bin/csmith and include/. Each program is built by gcc -O0
# and by avcc; their checksums must agree. Programs gcc cannot run in 5
# seconds are skipped.
AVCC=$1; CS=$2; first=${3:-1}; count=${4:-100}
T=${TMPDIR:-/tmp}/avcc-csmith.$$
mkdir -p $T
pass=0 fail=0 skip=0
i=$first
while [ $i -lt $((first + count)) ]; do
    $CS/bin/csmith --seed $i -o $T/p.c > /dev/null 2>&1
    if ! gcc -w -O0 -I$CS/include -o $T/g $T/p.c 2>/dev/null || ! timeout 5 $T/g > $T/g.out 2>/dev/null; then
        skip=$((skip+1)); i=$((i+1)); continue
    fi
    if timeout 60 $AVCC -w -I$CS/include -o $T/a $T/p.c 2>$T/err && timeout 20 $T/a > $T/a.out 2>/dev/null \
       && cmp -s $T/g.out $T/a.out; then
        pass=$((pass+1))
    else
        fail=$((fail+1))
        echo "seed $i: $(head -c 200 $T/err)"
        cp $T/p.c ${TMPDIR:-/tmp}/csmith-fail-$i.c
    fi
    i=$((i+1))
done
rm -rf $T
echo "csmith: $pass passed, $fail failed, $skip skipped (gcc timeout)"
