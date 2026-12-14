#!/bin/sh
# Windows x64 tests: tests/win.sh [first] [count] [avcc]
# Needs x86_64-w64-mingw32-gcc (the C halves, import libraries) and wine
# (run headless, in a prefix of its own: $ANVIL_WINEPREFIX, by default
# under $TMPDIR); skipped without.
# - random programs (progen) for Windows at -O0..2, C halves by mingw gcc
#   -O0 and -O2, linked by anvil (and at -O0 by mingw's ld): the output
#   must equal the x86-64 Linux run
# - random calling-convention tests (abigen) against mingw gcc, all four
#   pairings, linked by anvil and by mingw's ld
# - tests/a64.c's cases built for Windows against the x86-64 JIT run, and
#   tests/win.c: unwinding (RtlVirtualUnwind, longjmp), callee-saved
#   registers, varargs with the C library, callbacks
# - avcc -target x86_64-windows-gnu on language tests (with ../cparse)
cd "$(dirname "$0")/.." || exit 1
first=${1:-1}
count=${2:-100}
AVCC=$3   # the avcc to test (tests/run.sh's), else built here
MG=x86_64-w64-mingw32-gcc
if ! command -v $MG > /dev/null || ! command -v wine > /dev/null; then
    echo "win tests: skipped (needs $MG and wine)"
    exit 0
fi
T=${TMPDIR:-/tmp}/anvil-win.$$
mkdir -p $T
. tests/lib.sh
export WINEPREFIX=${ANVIL_WINEPREFIX:-${TMPDIR:-/tmp}/anvil-wineprefix} WINEDEBUG=-all
export WINEDLLOVERRIDES="winedbg.exe=d;mscoree=d;mshtml=d"
unset DISPLAY WAYLAND_DISPLAY
W() { timeout 20 wine "$@" | tr -d '\r'; }
LIBS="$($MG -print-file-name=libmsvcrt.a) $($MG -print-file-name=libkernel32.a) $($MG -print-libgcc-file-name)"
cc -std=c99 -O1 -w -o $T/progen tests/progen.c $(anvil_o -O1) && cc -std=c99 -O1 -w -o $T/abigen tests/abigen.c $(anvil_o -O1) &&
cc -std=c99 -O1 -w -rdynamic -o $T/hand tests/a64.c $(anvil_o -O1) -lm && cc -std=c99 -O1 -w -o $T/wtest tests/win.c $(anvil_o -O1) || exit 1
fail=0
note() { fail=$((fail+1)); echo "$1"; }
W cmd /c exit > /dev/null 2>&1   # (a new prefix is made here, once)
i=$first
while [ $i -lt $((first + count)) ]; do
    r=""
    $T/progen $i c $T/c.c && $T/progen $i o $T/a.o && cc -w -o $T/x $T/c.c $T/a.o && $T/x > $T/ref || r="$r x86"
    export ANVIL_TARGET=win64
    $T/progen $i c $T/cw.c && $MG -w -O0 -c -o $T/c0.o $T/cw.c && $MG -w -O2 -c -o $T/c2.o $T/cw.c || r="$r gen"
    for o in 0 1 2; do
        [ -n "$r" ] && break
        c=c$((o / 2 * 2))
        ANVIL_OPT=$o $T/progen $i x $T/y.exe $T/$c.o $LIBS && W $T/y.exe > $T/out && cmp -s $T/ref $T/out || r="$r prog-O$o"
    done
    [ -z "$r" ] && { $T/progen $i o $T/a.obj && $MG -o $T/z.exe $T/c0.o $T/a.obj && W $T/z.exe > $T/out &&
                     cmp -s $T/ref $T/out || r="$r ld"; }
    [ -n "$r" ] && note "progen seed $i:$r"
    r=""
    $T/abigen $i c $T/b.c && $MG -w -O1 -c -o $T/b.o $T/b.c || r="$r gen"
    for o in 0 2; do
        [ -n "$r" ] && break
        ANVIL_OPT=$o $T/abigen $i x $T/z.exe $T/b.o $LIBS && W $T/z.exe > $T/out || { r="$r run-O$o"; break; }
        : > $T/p1; : > $T/p2; : > $T/p3; : > $T/p4
        awk -v d=$T 'BEGIN {n = 1} /^--$/ {n++; next} {print > (d "/p" n)}' $T/out
        for k in 2 3 4; do cmp -s $T/p1 $T/p$k || r="$r abi$k-O$o"; done
        if [ $o = 0 ]; then
            $T/abigen $i o $T/ba.obj && $MG -o $T/z2.exe $T/b.o $T/ba.obj && W $T/z2.exe > $T/out2 &&
                cmp -s $T/out $T/out2 || r="$r ld"
        fi
    done
    unset ANVIL_TARGET
    [ -n "$r" ] && note "abigen seed $i:$r"
    i=$((i+1))
done
printf '#include <stdio.h>\n#include <string.h>\n__thread long long rt_tls = 5;\nvoid rt_print(long long v) { printf("%%lld\\n", v); }\nvoid rt_printd(double v) { unsigned long long u; memcpy(&u, &v, 8); printf("#%%016llx\\n", u); }\n' > $T/rt.c
$MG -O1 -c -o $T/rt.o $T/rt.c && $MG -DWINC -O1 -c -o $T/wc.o tests/win.c || note "C halves"
for o in 0 1 2; do
    ANVIL_OPT=$o $T/hand x86 > $T/h86 2>&1 || note "a64.c -O$o: x86 run failed"
    ANVIL_OPT=$o $T/hand win $T/h.exe $T/rt.o $LIBS > $T/herr 2>&1 && W $T/h.exe > $T/hw 2>&1 || { note "a64.c -O$o: build or run failed"; head -5 $T/herr; }
    cmp -s $T/h86 $T/hw || { note "a64.c -O$o for Windows: differs"; diff $T/h86 $T/hw | head -10; }
    ANVIL_OPT=$o $T/wtest x $T/w.exe $T/wc.o $LIBS && W $T/w.exe > $T/wout 2>&1 && grep -q '^win ok' $T/wout || { note "win.c -O$o"; head -5 $T/wout; }
    ANVIL_OPT=$o $T/wtest o $T/w.obj && $MG -o $T/w2.exe $T/wc.o $T/w.obj && W $T/w2.exe > $T/wout 2>&1 && grep -q '^win ok' $T/wout || { note "win.c -O$o, mingw's ld"; head -5 $T/wout; }
done
# avcc -target x86_64-windows-gnu: the language tests mingw gcc builds
# (static, for its reference output), but those printing long double
# (UCRT's printf takes it as a double) or assuming an 8-byte long
CP=${CPARSE_H:-../cparse/cparse.h}   # (tests/run.sh's)
case "$CP" in /*) ;; *) CP=$PWD/$CP;; esac
if [ -n "$AVCC" ] || { [ -f "$CP" ] && cc -std=c99 -O1 -w "-DAVCC_CPARSE=\"$CP\"" -o $T/avcc cc/avcc.c -lm 2>/dev/null && AVCC=$T/avcc; }; then
    for f in cc/tests/lang/*.c; do
        n=$(basename $f .c)
        case $n in asm|atomics|switch|unwind|complex|int128|msasm|asmsse|avx|sse|vaargpack|sockets) continue;; esac   # SIMD: x86-64 Linux only; vaargpack, sockets: glibc
        if head -1 $f | grep -q avcc-only; then cp cc/tests/lang/$n.out $T/want
        else $MG -static -std=gnu2x -w -o $T/g.exe $f && W $T/g.exe > $T/want 2>&1 || { note "avcc $n: mingw gcc failed"; continue; }; fi
        for o in 0 2; do
            $AVCC -target x86_64-windows-gnu -O$o -o $T/l.exe $f > $T/lerr 2>&1 && W $T/l.exe > $T/got 2>&1 &&
                cmp -s $T/want $T/got || { note "avcc -target x86_64-windows-gnu -O$o $n: differs"; head -3 $T/lerr; }
        done
    done
fi
wineserver -k > /dev/null 2>&1
rm -rf $T
echo "win tests: $count seeds, $fail failed"
[ $fail = 0 ]
