#!/bin/sh
# The disassembler and av_listing: tests/dis.sh AVCC [seeds] [fuzz cases]
# Objects anvil makes (avcc on the language tests at -O0, -O2, -O2 with
# x86-64-v3 and -g; tests/progen's random programs) and gcc's: each
# listing must assemble back (as) to the same object, and every
# instruction's text must be objdump's. All must agree for anvil's objects;
# for gcc's the rate is reported.
AVCC=$1
seeds=${2:-20}
fuzz=${3:-300}
cd "$(dirname "$0")/.." || exit 1
T=${TMPDIR:-/tmp}/anvil-dis.$$
mkdir -p $T
cc -std=c99 -O1 -g -w -o $T/dis tests/dis.c && cc -std=c99 -O1 -w -o $T/progen tests/progen.c || exit 1
fail=0 objs=0 gobjs=0 gfail=0
# check OBJ: round trip; instruction text against objdump (mismatches
# counted into $T/bad, instructions into $T/all)
check() {
    r=0
    $T/dis list $1 $T/x.s && as --nocompress-debug-sections -o $T/x.o $T/x.s 2> $T/as.err && [ ! -s $T/as.err ] && $T/dis same $1 $T/x.o 2> $T/same.err ||
        { echo "$2: round trip"; head -5 $T/as.err $T/same.err; r=1; }
    $T/dis insns $1 $T/x.bin $T/x.txt > /dev/null || { echo "$2: insns"; return 1; }
    [ -s $T/x.bin ] || return 0
    objdump -D -b binary -m i386:x86-64 --no-show-raw-insn $T/x.bin |
        awk -v mine=$T/x.txt -v tag="$2" -v out=$T/bad.$3 '
        function norm(s) { sub(/#.*/, "", s); gsub(/<[^>]*>/, "", s); gsub(/[ \t]+/, " ", s); sub(/^ /, "", s); sub(/ $/, "", s); return s }
        BEGIN { while ((getline l < mine) > 0) { a = substr(l, 1, index(l, ":") - 1); want[a] = norm(substr(l, index(l, ":") + 1)); n++ } }
        /^ *[0-9a-f]+:\t/ { a = $1; sub(/:$/, "", a); if (a in want) { got[a] = norm(substr($0, index($0, "\t") + 1)) } }
        END { bad = 0; for (a in want) if (got[a] != want[a]) { bad++; if (bad <= 3) print tag ": " a ": mine \"" want[a] "\" objdump \"" got[a] "\"" > "/dev/stderr" }
              print n, bad >> out }'
    return $r
}
for f in cc/tests/lang/*.c; do
    n=$(basename $f .c)
    for o in "-O0" "-O2" "-O2 -march=x86-64-v3" "-O1 -g"; do
        $AVCC $o -c -o $T/a.o $f 2> /dev/null || continue
        objs=$((objs+1))
        check $T/a.o "$n $o" anvil || fail=1
    done
    if gcc -std=gnu23 -w -O2 -c -o $T/g.o $f 2> /dev/null; then
        gobjs=$((gobjs+1))
        check $T/g.o "gcc $n" gcc > $T/gcc.log 2>&1 || gfail=$((gfail+1))
    fi
done
for s in $(seq 1 $seeds); do
    $T/progen $s o $T/a.o || continue
    objs=$((objs+1))
    check $T/a.o "progen $s" anvil || fail=1
done
# -O2 keeps jumps off 32-byte boundaries (Intel's JCC erratum): none in
# Core3's kernels, where some are without it (AVCC_OPTBITS 1048576)
for f in tests/bench/anvil-opt.c tests/bench/ck2.c; do
    $AVCC -O2 -c -o $T/j.o $f && $T/dis jumps $T/j.o > $T/j.txt || { echo "$f: jumps on 32-byte boundaries"; cat $T/j.txt; fail=1; }
done
AVCC_OPTBITS=1048576 $AVCC -O2 -c -o $T/j.o tests/bench/ck2.c && $T/dis jumps $T/j.o > /dev/null && { echo "dis jumps: finds nothing"; fail=1; }
# corrupted objects and random bytes, under sanitizers when they are there
cc -std=c99 -O1 -g -w -fsanitize=address,undefined -fno-sanitize-recover=all -o $T/disz tests/dis.c 2> /dev/null || cp $T/dis $T/disz
ASAN_OPTIONS=detect_leaks=0 $T/disz fuzz 1 $fuzz $T/a.o > /dev/null || { echo "fuzz: failed"; fail=1; }
r=$(awk '{ n += $1; b += $2 } END { print n - b, "of", n }' $T/bad.anvil)
g=$(awk '{ n += $1; b += $2 } END { printf "%d of %d (%.2f%%)", n - b, n, 100 * (n - b) / n }' $T/bad.gcc 2> /dev/null)
grep -qv ' 0$' $T/bad.anvil && fail=1
rm -rf $T
echo "disassembler: $objs objects round trip, objdump agrees on $r instructions; gcc's: $((gobjs-gfail)) of $gobjs round trip, $g"
[ $fail = 0 ]
