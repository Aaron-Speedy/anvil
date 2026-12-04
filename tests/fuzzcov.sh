#!/bin/sh
# Coverage for fuzzers (av_coverage; avcc -fsanitize=fuzzer and
# -fsanitize-coverage=): tests/fuzzcov.sh AVCC [seconds]
# - The language tests, built with every coverage kind and a stand-in
#   runtime (tests/covrt.c, which checks what the hooks are given), print
#   what gcc's builds print, at -O0, -O1 and -O2.
# - A target with nested magic bytes and then a 32-bit compare (only
#   trace-cmp shows the way to that) crashes from an empty start within
#   the time limit (default 120 s) under libFuzzer (avcc -fsanitize=fuzzer)
#   and under AFL++ (trace-pc-guard,trace-cmp with afl-compiler-rt.o, run
#   by afl-fuzz with CmpLog); the same target without coverage does not
#   crash in BLIND seconds (default 20: libFuzzer runs it blind, afl-fuzz
#   with -n). libFuzzer's interceptors see a memcmp.
# A fuzzer that is not installed is skipped, loudly.
AVCC=$(realpath "$1")
LIM=${2:-120}
BLIND=${BLIND:-20}
A=$(cd "$(dirname "$0")/.." && pwd)
T=${TMPDIR:-/tmp}/anvil-fuzzcov.$$
mkdir -p $T && cd $T || exit 1
pass=0 fail=0
ok() { echo "$1: ok"; pass=$((pass+1)); }
bad() { echo "$1: FAIL"; fail=$((fail+1)); }
skip() { echo "*** $1: SKIPPED ($2) ***"; }
now() { date +%s; }
ALL=trace-pc-guard,inline-8bit-counters,pc-table,trace-cmp,trace-div,trace-gep,indirect-calls

# every kind, through the language tests (-run stays plain: no JIT coverage)
cc -O1 -c -o covrt.o $A/tests/covrt.c || exit 1
cat > avcc-cov <<X
#!/bin/sh
for a; do [ "\$a" = -run ] && exec $AVCC "\$@"; done
exec $AVCC -fsanitize-coverage=$ALL "\$@" $T/covrt.o
X
chmod +x avcc-cov
$A/cc/tests/lang.sh $T/avcc-cov > lang.out 2>&1; r=$(tail -1 lang.out)
case "$r" in *" 0 failed") ok "language tests, every coverage kind (${r#language tests: })";;
    *) bad "language tests, every coverage kind ($r)"; grep -v '^language' lang.out | grep ':  *\(O\|jit\|-\)' | head;; esac

cat > magic.c <<'X'
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int LLVMFuzzerTestOneInput(const uint8_t *d, size_t n)
{
#ifdef MEMCMP
    if (n >= 10 && !memcmp(d, "ANVILFUZZ!", 10)) abort();
#else
    if (n >= 8 && d[0] == 'F')
        if (d[1] == 'U')
            if (d[2] == 'Z')
                if (d[3] == 'Z') {
                    uint32_t x;
                    memcpy(&x, d + 4, 4);
                    if (x == 0xdeadbeefu) abort();
                }
#endif
    return 0;
}
#ifdef STANDALONE   // for afl-fuzz: the input file in argv[1]
int main(int argc, char **argv)
{
    static uint8_t buf[1 << 16];
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : stdin;
    if (!f) return 1;
    return LLVMFuzzerTestOneInput(buf, fread(buf, 1, sizeof buf, f));
}
#endif
X

# libFuzzer
if ! $AVCC -O2 -fsanitize=fuzzer -o lf magic.c 2> lf.err; then
    if grep -q 'not found' lf.err; then skip "libFuzzer" "$(cat lf.err)"; else bad "libFuzzer: build"; head -5 lf.err; fi
else
    mkdir lfc && t=$(now)
    timeout $((LIM + 30)) ./lf -seed=1 -max_total_time=$LIM lfc > lf.log 2>&1
    t=$(($(now) - t))
    grep -q 'deadly signal' lf.log && grep -q 'FUZZ' lf.log &&
        ok "libFuzzer finds the crash in ${t}s (about $(grep -o '^#[0-9]*' lf.log | tail -1 | tr -d '#') runs, $(grep -o 'Loaded 1 modules *([0-9]*' lf.log | sed 's/.*(//') counters)" ||
        { bad "libFuzzer finds the crash"; grep -m5 'INFO\|WARN\|ERROR' lf.log; }
    # the same, linked with libFuzzer, with no coverage
    $AVCC -O2 -fsanitize=fuzzer -fno-sanitize-coverage=$ALL -o lf0 magic.c && mkdir lf0c &&
        timeout $((BLIND + 30)) ./lf0 -seed=1 -max_total_time=$BLIND lf0c > lf0.log 2>&1
    grep -q 'Done [0-9]* runs' lf0.log && ! grep -q 'deadly signal' lf0.log &&
        ok "libFuzzer without coverage: no crash in ${BLIND}s ($(grep -o 'Done [0-9]* runs' lf0.log | grep -o '[0-9]*') runs)" ||
        { bad "libFuzzer without coverage"; tail -3 lf0.log; }
    $AVCC -O2 -DMEMCMP -fsanitize=fuzzer -o lfm magic.c && mkdir lfmc &&
        timeout 60 ./lfm -seed=1 -max_total_time=30 lfmc > lfm.log 2>&1
    grep -q 'ANVILFUZZ!' lfm.log && ok "libFuzzer's interceptors: a memcmp" || { bad "libFuzzer's interceptors"; tail -3 lfm.log; }
fi

# AFL++: its runtime takes the guards, and CmpLog the comparisons
RT=${AFL_RT:-$(dirname "$(command -v afl-fuzz 2>/dev/null || echo /usr/bin/x)")/../lib/afl/afl-compiler-rt.o}
if ! command -v afl-fuzz > /dev/null; then skip "AFL++" "no afl-fuzz"
elif [ ! -f "$RT" ]; then skip "AFL++" "no $RT (set AFL_RT)"
else
    export AFL_SKIP_CPUFREQ=1 AFL_I_DONT_CARE_ABOUT_MISSING_CRASHES=1 AFL_NO_UI=1 AFL_BENCH_UNTIL_CRASH=1 AFL_NO_AFFINITY=1
    mkdir in && echo > in/seed
    $AVCC -O2 -DSTANDALONE -fsanitize-coverage=trace-pc-guard,trace-cmp -o afl magic.c "$RT" || bad "AFL++: build"
    t=$(now)
    timeout $((LIM + 30)) afl-fuzz -s 1 -V $LIM -i in -o out -c ./afl -- ./afl @@ > afl.log 2>&1
    t=$(($(now) - t))
    q=$(sed -n 's/^corpus_count *: //p' out/default/fuzzer_stats 2>/dev/null)
    if ls out/default/crashes/id:* > /dev/null 2>&1; then
        ok "AFL++ finds the crash in ${t}s (queue ${q:-?}, $(sed -n 's/^bitmap_cvg *: //p' out/default/fuzzer_stats) of the map)"
    else
        bad "AFL++ finds the crash (queue ${q:-?})"; grep -m5 'PROGRAM ABORT\|No instrumentation\|WARNING' afl.log
    fi
    $AVCC -O2 -DSTANDALONE -o afl0 magic.c &&
        timeout $((BLIND + 30)) afl-fuzz -n -s 1 -V $BLIND -i in -o out0 -- ./afl0 @@ > afl0.log 2>&1
    # (-n has no fork server: a run is a fork and exec; with the runtime
    # linked in and no guards, afl-fuzz says "No instrumentation detected")
    n=$(tail -1 out0/plot_data 2>/dev/null | awk -F', *' '{print $12}')
    [ -n "$n" ] && ! ls out0/crashes/id:* > /dev/null 2>&1 &&
        ok "AFL++ without coverage (-n): no crash in ${BLIND}s ($n runs)" ||
        { bad "AFL++ without coverage"; grep -m3 'PROGRAM ABORT' afl0.log; }
fi
cd / && rm -rf $T
echo "fuzz coverage: $pass passed, $fail failed"
[ $fail = 0 ]
