#!/bin/sh
# All tests: tests/run.sh [full]
# A few minutes by default. "full" runs more random seeds and
# builds the test tools with sanitizers. Optional suites run when their
# inputs are found:
#   QBE=dir       a built QBE source tree (its test suite, QBE as oracle)
#   CTS=dir       a c-testsuite checkout (for avcc)
#   TCC=dir       a tcc source tree (its tests2, for avcc)
#   CSMITH=dir    a csmith install (bin/csmith, include/), for avcc
#   CPARSE_H=file the cparse.h to build avcc with (default ../cparse/cparse.h)
#   AVCC_WASI_SYSROOT=dir  wasi-libc (with node, clang, wasm-ld): wasm32
#   JOBS=n        how many checks run at once (default: half the CPUs)
# The checks run in parallel, each with a TMPDIR of its own; their lines
# are printed in order, each ending with its time ([12.3 s]: since the
# check's start or its line before). avcc and anvil's implementation (for
# each set of flags: tests/lib.sh) are compiled once and shared.
cd "$(dirname "$0")/.." || exit 1
full=0; [ "$1" = full ] && full=1
T=${TMPDIR:-/tmp}/anvil-run.$$
CP=${CPARSE_H:-../cparse/cparse.h}
case "$CP" in /*) ;; *) CP=$PWD/$CP;; esac
CPD="-DAVCC_CPARSE=\"$CP\""
mkdir -p $T/done
export ANVIL_OBJS=$T
. tests/lib.sh
JOBS=${JOBS:-$(($(nproc) / 2))}; [ "$JOBS" -ge 1 ] || JOBS=1
note() { t1=$(date +%s.%N); printf '%-34s %s [%s s]\n' "$1" "$2" "$(awk "BEGIN { printf \"%.1f\", $t1 - $t0 }")"; t0=$t1
         case "$2" in ok*|skipped*) ;; *) : > $T/failed;; esac; }
last() { tail -1 "$1"; }

# job FUNCTION [ARGS]: run it in the background, at most $JOBS at once, in
# a directory of its own ($D, also its TMPDIR); the output of the jobs is
# shown in the order they started. Each job is a process group of its own
# (set -m), stopped whole by an interrupt; stdin is /dev/null.
set -m
n=0 shown=0 pids=
trap 'for p in $pids; do kill -TERM -$p 2> /dev/null; done; rm -rf $T; exit 130' INT TERM
show() { while [ -f $T/done/$((shown + 1)) ]; do shown=$((shown + 1)); cat $T/$shown.out; done; }
job() {
    while [ "$(ls $T/done | wc -l)" -le $((n - JOBS)) ]; do show; sleep 1; done
    n=$((n + 1))
    mkdir $T/$n
    (D=$T/$n; export TMPDIR=$D; t0=$(date +%s.%N); "$@" < /dev/null > $T/$n.out 2>&1; : > $T/done/$n) &
    pids="$pids $!"
    show
}
# built NAME: wait for a build job (it ends by making $T/built.NAME)
built() { while [ ! -f $T/built.$1 ]; do sleep 1; done; }

# the builds others share, first: avcc (from gcc's pedantic object, whose
# warnings are checked below; plain cc without gcc), avcc under ASan and
# UBSan, and anvil's implementation for the test programs
W="-std=c99 -pedantic -Wall -Wextra -Wconversion -Werror"
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
build_avcc() {
    if command -v gcc > /dev/null; then gcc ${W%-Werror} -O2 -c "$CPD" -o $D/avcc.o cc/avcc.c > $T/avcc-gcc.err 2>&1
    else cc -std=c99 -O2 -w -c "$CPD" -o $D/avcc.o cc/avcc.c; fi && cc -o $T/avcc $D/avcc.o -lm
    : > $T/built.avcc
}
build_avccs() { cc -std=c99 -O1 -g $SAN -w "$CPD" -o $T/avccs cc/avcc.c -lm 2>/dev/null; : > $T/built.avccs; }
build_o() { anvil_o "$@" > /dev/null 2>&1; }
if [ -f "$CP" ]; then job build_avcc; job build_avccs; fi
job build_o -O1
job build_o -O0
job build_o -O1 -g $SAN

# the library (core and hosted) and avcc, pedantic C99, with both compilers
# (avcc.c's own lines: cparse.h's warnings are cparse's)
pedantic() {
    cc=$1
    command -v $cc > /dev/null || { note "$cc build" "skipped"; return; }
    if $cc $W -O2 -c -x c -DANVIL_IMPLEMENTATION -DANVIL_HOSTED -o $D/a.o anvil.h 2>$D/err &&
       $cc $W -O0 -c -x c -DANVIL_IMPLEMENTATION -o $D/a.o anvil.h 2>>$D/err; then note "$cc -std=c99 -pedantic -W...: anvil.h" ok
    else note "$cc -std=c99 -pedantic -W...: anvil.h" "warnings"; head -5 $D/err; fi
    if [ -f "$CP" ]; then
        if [ $cc = gcc ]; then built avcc; cp $T/avcc-gcc.err $D/err   # (avcc's build)
        else $cc ${W%-Werror} -O2 -c "$CPD" -o $D/avcc.o cc/avcc.c > $D/err 2>&1; fi
        if grep -q '^cc/avcc.c:[0-9:]* warning' $D/err; then note "$cc -std=c99 -pedantic -W...: avcc.c" "warnings"; grep -A2 '^cc/avcc.c:[0-9:]* warning' $D/err | head -9
        else note "$cc -std=c99 -pedantic -W...: avcc.c" ok; fi
    fi
}
job pedantic gcc
job pedantic clang
# the core without a C library: GCC's builtin setjmp (ANVIL_BUILTIN_JMP),
# freestanding; the compiler's memcpy, memmove, memset are all it needs
freestanding() {
    if gcc -std=c99 -O2 -ffreestanding -fno-stack-protector -w -c -x c -DANVIL_IMPLEMENTATION -DANVIL_BUILTIN_JMP -o $D/free.o anvil.h 2>$D/err; then
        u=$(nm -u $D/free.o | awk '{print $2}' | grep -v '^memcpy$\|^memmove$\|^memset$\|^memcmp$' | tr '\n' ' ')
        [ -z "$u" ] && note "core without a C library (ANVIL_BUILTIN_JMP)" ok || note "core without a C library" "needs: $u"
    else note "core without a C library" "FAIL (build)"; head -5 $D/err; fi
}
job freestanding
export ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1

# examples (each as written: the implementation included)
R=$PWD
ex_fact() { cc -std=c99 -o $D/fact examples/fact.c && [ "$($D/fact)" = "10! = 3628800" ] && note "example: JIT" ok || note "example: JIT" FAIL; }
ex_hello() { (cd $D && cc -std=c99 -o hello $R/examples/hello.c && ./hello && [ "$(./a.out you)" = "hello, you" ]) && note "example: executable" ok || note "example: executable" FAIL; }
ex_point() { (cd $D && cc -std=c99 -o point $R/examples/point.c && ./point && printf '#include <stdio.h>\nstruct p { double x, y; };\nstruct p scale(struct p, double);\nint main(void) { struct p q = scale((struct p){1, 2}, 3); printf("%%g %%g\\n", q.x, q.y); }\n' > m.c && cc -o m m.c point.o && [ "$(./m)" = "3 6" ]) && note "example: object" ok || note "example: object" FAIL; }
ex_calc() {
    cc -std=c99 -o $D/calc examples/calc.c -lm && [ "$($D/calc '(x + 1) * (y - 2) / 4' 3 10)" = 8 ] && [ "$($D/calc 'sqrt(x*x + y*y)' 3 4)" = 5 ] &&
        ! $D/calc '2 +' 1 1 2>/dev/null && note "example: expression JIT" ok || note "example: expression JIT" FAIL
}
ex_bf() {
    cc -std=c99 -o $D/bf examples/bf.c && [ "$($D/bf '++++++++[>++++++++<-]>+.+.+.')" = ABC ] && [ "$(echo x | $D/bf ',+.')" = y ] &&
        ! $D/bf '[[' 2>/dev/null && note "example: brainfuck JIT" ok || note "example: brainfuck JIT" FAIL
}
ex_mini() {
    (cd $D && cc -std=c99 -o mini $R/examples/mini.c && ./mini $R/examples/fib.mini && [ "$(./a.out | tr '\n' ' ')" = "0 1 1 2 3 5 8 13 21 34 " ]) &&
        note "example: a language, executables" ok || note "example: a language, executables" FAIL
}
for e in fact hello point calc bf mini; do job ex_$e; done

S=100; P=100; A=5; F=300
[ $full = 1 ] && { S=1000; P=1000; A=40; F=5000; }
N=40; [ $full = 1 ] && N=300
avcc_or_none() { [ -f "$CP" ] && built avcc && [ -x $T/avcc ] && echo $T/avcc; }   # a64.sh and win.sh build none without
abi() { tests/abi.sh 1 $S > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed") note "ABI vs gcc ($S seeds)" ok;; *) note "ABI vs gcc" "$r";; esac; }
prog() { tests/prog.sh 1 $P > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed") note "random programs vs gcc ($P)" ok;; *) note "random programs" "$r";; esac; }
asm() { fuzz/asm.sh $A 2000 > $D/out 2>&1 && note "assembler vs GNU as ($A x 2000)" ok || note "assembler vs GNU as" "$(last $D/out)"; }
a64() { tests/a64.sh 1 $N $(avcc_or_none) > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed") note "aarch64: programs, ABI vs clang ($N)" ok;; *skipped*) note "aarch64" skipped;; *) note "aarch64" "$r"; head -10 $D/out;; esac; }
win() { tests/win.sh 1 $N $(avcc_or_none) > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed") note "windows: programs, ABI vs mingw ($N)" ok;; *skipped*) note "windows" skipped;; *) note "windows" "$r"; head -10 $D/out;; esac; }
gdbtests() { tests/gdb.sh > $D/out 2>&1; r=$(last $D/out); case "$r" in *ok) note "gdb" ok;; *skipped*) note "gdb" skipped;; *) note "gdb" FAIL; head -20 $D/out;; esac; }
job abi; job prog; job asm; job a64; job win; job gdbtests

# API features in the JIT, from parallel threads, under TSan when it is there
api_tsan() {
    if cc -std=c99 -O1 -g -rdynamic -fsanitize=thread -w -o $D/api tests/api.c $(anvil_o -O1 -g -fsanitize=thread 2>/dev/null) -lm 2>/dev/null ||
       cc -std=c99 -O1 -g -rdynamic -w -o $D/api tests/api.c $(anvil_o -O1 -g) -lm; then
        r=$($D/api 2>&1); [ "$(echo "$r" | tail -1)" = "api ok" ] && note "API checks, threads (TSan)" ok || { note "API checks" FAIL; echo "$r" | head -20; }
    else
        note "API checks" "FAIL (build)"
    fi
}
# and under ASan and UBSan, with allocation failure at every point
api_asan() {
    if cc -std=c99 -O1 -g -rdynamic $SAN -w -o $D/apis tests/api.c $(anvil_o -O1 -g $SAN 2>/dev/null) -lm 2>/dev/null; then
        r=$($D/apis oom 2>&1); [ "$(echo "$r" | tail -1)" = "api ok" ] && note "API checks, out of memory (ASan)" ok || { note "API checks (ASan)" FAIL; echo "$r" | head -20; }
        if [ $full = 1 ] && cc -std=c99 -O1 -g -rdynamic $SAN -DANVIL_BUILTIN_JMP -w -o $D/apib tests/api.c $(anvil_o -O1 -g $SAN -DANVIL_BUILTIN_JMP 2>/dev/null) -lm 2>/dev/null; then
            r=$($D/apib oom 2>&1); [ "$(echo "$r" | tail -1)" = "api ok" ] && note "API checks, out of memory, builtin setjmp" ok || { note "API checks (builtin setjmp)" FAIL; echo "$r" | head -20; }
        fi
    else
        note "API checks (ASan)" "skipped (no sanitizers)"
    fi
}
job api_tsan; job api_asan

# fuzz regressions and random API use, under sanitizers
apifuzz() {
    if cc -std=c99 -g -O1 -DANVIL_DEBUG -fsanitize=address,undefined -fno-sanitize-recover=all -w -o $D/apifuzz fuzz/apifuzz.c 2>/dev/null; then
        ok=1
        for f in fuzz/seeds/* fuzz/crashes-fixed/*; do ASAN_OPTIONS=detect_leaks=0 $D/apifuzz $f > /dev/null 2>&1 || { ok=0; echo "  crashes: $f"; }; done
        ASAN_OPTIONS=detect_leaks=0 $D/apifuzz -r 1 $F > /dev/null 2>&1 || ok=0
        [ $ok = 1 ] && note "API fuzz regressions + $F random" ok || note "API fuzz" FAIL
    else
        note "API fuzz" "skipped (no sanitizers)"
    fi
}
# a short coverage-guided run (the long one: fuzz/run.sh)
FT=20; [ $full = 1 ] && FT=300
lfuzz() {
    if clang -std=gnu99 -g -O1 -DANVIL_DEBUG $SAN -fsanitize=fuzzer -DAPIFUZZ_LIBFUZZER -w -o $D/lfuzz fuzz/apifuzz.c 2>/dev/null; then
        mkdir -p $D/fcorp
        (cd $D && ./lfuzz -max_total_time=$FT -timeout=10 -rss_limit_mb=3000 fcorp $R/fuzz/seeds > lfuzz.log 2>&1) &&
            note "API fuzz, libFuzzer (${FT}s)" ok || { note "API fuzz, libFuzzer" FAIL; grep -m3 'ERROR\|SUMMARY' $D/lfuzz.log; ls $D/crash-* 2>/dev/null; }
    else
        note "API fuzz, libFuzzer" "skipped (no clang -fsanitize=fuzzer)"
    fi
}
job apifuzz; job lfuzz

# QBE's test suite, QBE as the oracle
qbe() {
    if [ -n "$QBE" ] && [ -x "$QBE/qbe" ]; then
        tests/qbe.sh $QBE > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed"*) note "QBE suite" "ok: ${r#qbe tests: }";; *) note "QBE suite" "$r";; esac
    else
        note "QBE suite" "skipped (set QBE=dir)"
    fi
}
job qbe

# the C compiler demo
if [ -f "$CP" ]; then
    A=$T/avcc
    avcc_built() { built avcc; [ -x $A ] && note "avcc build" ok || note "avcc build" FAIL; }
    job avcc_built
    # avcc and the random programs' generator under ASan and UBSan
    # avcc frees nothing at exit by design: no leak check, every other error fatal
    # (and for the checks after it)
    export ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
    avcc_asan() {
        built avccs
        if [ -x $T/avccs ]; then
            cc/tests/lang.sh $T/avccs > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed") note "avcc (ASan): language tests" "ok: ${r#language tests: }";; *) note "avcc (ASan): language tests" "$r"; grep -v '^language' $D/out | head;; esac
        else
            note "avcc (ASan)" "skipped (no sanitizers)"
        fi
    }
    prog_asan() {
        built avccs
        [ -x $T/avccs ] || return
        PROGCFLAGS="-g $SAN" tests/prog.sh 1 $((P / 5)) > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed") note "random programs (ASan, $((P / 5)))" ok;; *) note "random programs (ASan)" "$r";; esac
    }
    job avcc_asan; job prog_asan
    # the rest need avcc (built avcc waits for it)
    cgdb() { built avcc; cc/tests/gdb.sh $A > $D/out 2>&1; note "avcc: gdb" "$(last $D/out | sed 's/avcc gdb tests: //')"; }
    linker() { built avcc; tests/link.sh $A > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed") note "linker (avcc, gcc objects)" ok;; *) note "linker" "$r"; head -20 $D/out;; esac; }
    lang() { built avcc; cc/tests/lang.sh $A > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed") note "avcc: language tests" "ok: ${r#language tests: }";; *) note "avcc: language tests" "$r"; grep -v '^language' $D/out | head;; esac; }
    ctgt() { built avcc; tests/c.sh $A $([ $full = 1 ] || echo quick) > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed"*) note "C target (C and C++ compilers)" "ok: ${r#*: }";; *) note "C target" "$r"; grep -v '^C target' $D/out | head;; esac; }
    llvm() {
        built avcc; tests/llvm.sh $A $([ $full = 1 ] || echo quick) > $D/out 2>&1; r=$(last $D/out); case "$r" in
        *" 0 failed"*) note "LLVM target (opt, clang, lli, gdb)" "ok: ${r#*: }";; "LLVM target: skipped"*) note "LLVM target" "skipped: ${r#*skipped }";; *) note "LLVM target" "$r"; grep -v '^LLVM target' $D/out | head;; esac
    }
    driver() { built avcc; cc/tests/driver.sh $A > $D/out 2>&1; r=$(last $D/out); case "$r" in *" 0 failed") note "avcc: driver, file-scope asm" "ok: ${r#avcc driver tests: }";; *) note "avcc: driver" "$r"; head -10 $D/out;; esac; }
    dis() {
        built avcc
        if tests/dis.sh $A $((P / 5)) $F > $D/out 2>&1; then note "disassembler vs as, objdump" "ok: $(last $D/out | sed 's/disassembler: //')"
        else note "disassembler" FAIL; head -20 $D/out; fi
    }
    job cgdb; job linker; job lang; job ctgt; job llvm; job driver; job dis
    cts() {
        built avcc; cc/tests/ctestsuite.sh $A $CTS > $D/out 2>&1; r=$(last $D/out)
        case "$r" in *" 0 failed"*) note "avcc: c-testsuite" "ok: $r";; *) note "avcc: c-testsuite" "$r";; esac
    }
    tcctests() {   # tcc's own matters fail (see cc/CORPUS.md): at least TCCPASS pass
        built avcc; cc/tests/tcctests.sh $A $TCC > $D/out 2>&1; r=$(last $D/out); n=${r#*: }; n=${n%% *}
        [ "${n:-0}" -ge ${TCCPASS:-107} ] && note "avcc: tcc tests2" "ok: $r" || note "avcc: tcc tests2" "$r"
    }
    csmiths() {
        built avcc; n=30; [ $full = 1 ] && n=300
        cc/tests/csmith.sh $A $CSMITH 1 $n > $D/out 2>&1; r=$(last $D/out)
        case "$r" in *" 0 failed"*) note "avcc: csmith" "ok: $r";; *) note "avcc: csmith" "$r";; esac
    }
    [ -n "$CTS" ] && job cts
    [ -n "$TCC" ] && job tcctests
    [ -n "$CSMITH" ] && job csmiths
    # parts: a server part and a wasm32 client part of one program (node, chromium)
    parts() {
        built avcc; tests/parts.sh $A > $D/out 2>&1; r=$(last $D/out)
        case "$r" in *skipped*) note "parts (node)" "skipped: ${r#*skipped }";; *" 0 failed") note "parts: server, wasm32 client" "ok: ${r#parts tests: }";;
            *) note "parts" "$r"; head -20 $D/out;; esac
    }
    # WebAssembly: the API, avcc -target wasm32-wasi (and CTS, CSMITH) under node
    wasm() {
        built avcc; NCSMITH=$((full ? 100 : 20)) tests/wasm.sh $A > $D/out 2>&1; r=$(last $D/out)
        case "$r" in *skipped*) note "wasm32 (node)" "skipped: ${r#*skipped }";; *" 0 failed") note "wasm32 (node)" "ok: ${r#wasm tests: }";;
            *) note "wasm32 (node)" "$r"; head -10 $D/out;; esac
    }
    # the JVM: the API, avcc -target jvm, debug information (java -Xverify:all)
    jvm() {
        built avcc; tests/jvm.sh $A > $D/out 2>&1; r=$(last $D/out)
        case "$r" in *skipped*) note "jvm (java)" "skipped: ${r#*skipped }";; *" 0 failed") note "jvm (java)" "ok: ${r#jvm tests: }";;
            *) note "jvm (java)" "$r"; head -10 $D/out;; esac
    }
    # GPU: kernels and draws on Vulkan and the CPU, spirv-val, the GLSL
    # references, WebGPU and WebGL2 in headless Chromium (tests/gpu.sh)
    gpu() {
        built avcc; tests/gpu.sh $A $((full ? 8 : 2)) > $D/out 2>&1
        r=$(grep -h "gpu tests:" $D/out | sed 's/.*gpu tests: //' | tr '\n' ' ')
        v=$(grep -h "spirv-val:" $D/out | tail -1 | sed 's/.*spirv-val: //')
        w=$(grep -h "^web tests:" $D/out | sed 's/web tests: //')
        case "$(last $D/out)" in "gpu: all ok") note "gpu (Vulkan, CPU, browsers)" "ok: ${r}; spirv-val: $v; web: $w";;
            *) note "gpu (Vulkan, CPU, browsers)" "FAIL"; grep -h "FAIL" $D/out | head -10;; esac
    }
    # JavaScript: avcc -target js under node and headless chromium (tests/js.sh)
    js() {
        built avcc; NABIGEN=$((full ? 100 : 20)) NPROGEN=$((full ? 60 : 20)) tests/js.sh $A > $D/out 2>&1; r=$(last $D/out)
        case "$r" in *skipped*) note "JavaScript (node)" "skipped: ${r#*skipped }";; *" 0 failed") note "JavaScript (node)" "ok: ${r#js tests: }";;
            *) note "JavaScript" "$r"; head -10 $D/out;; esac
    }
    job parts; job wasm; job jvm; job gpu; job js
else
    nocp() { note "avcc" "skipped (no $CP)"; }
    job nocp
fi
while [ $shown -lt $n ]; do show; sleep 1; done
wait
[ -f $T/failed ] && fail=1 || fail=0
rm -rf $T
[ $fail = 0 ] && echo "all ok"
exit $fail
