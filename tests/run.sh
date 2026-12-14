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
cd "$(dirname "$0")/.." || exit 1
full=0; [ "$1" = full ] && full=1
T=${TMPDIR:-/tmp}/anvil-run.$$
CP=${CPARSE_H:-../cparse/cparse.h}
case "$CP" in /*) ;; *) CP=$PWD/$CP;; esac
CPD="-DAVCC_CPARSE=\"$CP\""
mkdir -p $T
export TMPDIR=$T
fail=0
# each line ends with the seconds since the one before: [12.3 s]
t0=$(date +%s.%N)
note() { t1=$(date +%s.%N); printf '%-34s %s [%s s]\n' "$1" "$2" "$(awk "BEGIN { printf \"%.1f\", $t1 - $t0 }")"; t0=$t1
         case "$2" in ok*|skipped*) ;; *) fail=1;; esac; }
last() { tail -1 "$1"; }

# the library (core and hosted) and avcc, pedantic C99, with both compilers
# (avcc.c's own lines: cparse.h's warnings are cparse's)
W="-std=c99 -pedantic -Wall -Wextra -Wconversion -Werror"
for cc in gcc clang; do
    command -v $cc > /dev/null || { note "$cc build" "skipped"; continue; }
    if $cc $W -O2 -c -x c -DANVIL_IMPLEMENTATION -DANVIL_HOSTED -o $T/a.o anvil.h 2>$T/err &&
       $cc $W -O0 -c -x c -DANVIL_IMPLEMENTATION -o $T/a.o anvil.h 2>>$T/err; then note "$cc -std=c99 -pedantic -W...: anvil.h" ok
    else note "$cc -std=c99 -pedantic -W...: anvil.h" "warnings"; head -5 $T/err; fi
    if [ -f "$CP" ]; then
        $cc ${W%-Werror} -O2 -c "$CPD" -o $T/avcc.o cc/avcc.c > $T/err 2>&1
        if grep -q '^cc/avcc.c:[0-9:]* warning' $T/err; then note "$cc -std=c99 -pedantic -W...: avcc.c" "warnings"; grep -A2 '^cc/avcc.c:[0-9:]* warning' $T/err | head -9
        else note "$cc -std=c99 -pedantic -W...: avcc.c" ok; fi
    fi
done
# the core without a C library: GCC's builtin setjmp (ANVIL_BUILTIN_JMP),
# freestanding; the compiler's memcpy, memmove, memset are all it needs
if gcc -std=c99 -O2 -ffreestanding -fno-stack-protector -w -c -x c -DANVIL_IMPLEMENTATION -DANVIL_BUILTIN_JMP -o $T/free.o anvil.h 2>$T/err; then
    u=$(nm -u $T/free.o | awk '{print $2}' | grep -v '^memcpy$\|^memmove$\|^memset$\|^memcmp$' | tr '\n' ' ')
    [ -z "$u" ] && note "core without a C library (ANVIL_BUILTIN_JMP)" ok || note "core without a C library" "needs: $u"
else note "core without a C library" "FAIL (build)"; head -5 $T/err; fi
SAN="-fsanitize=address,undefined -fno-sanitize-recover=all"
export ASAN_OPTIONS=detect_leaks=0 UBSAN_OPTIONS=print_stacktrace=1

# examples
cc -std=c99 -o $T/fact examples/fact.c && [ "$($T/fact)" = "10! = 3628800" ] && note "example: JIT" ok || note "example: JIT" FAIL
(cd $T && cc -std=c99 -o hello $OLDPWD/examples/hello.c && ./hello && [ "$(./a.out you)" = "hello, you" ]) && note "example: executable" ok || note "example: executable" FAIL
(cd $T && cc -std=c99 -o point $OLDPWD/examples/point.c && ./point && printf '#include <stdio.h>\nstruct p { double x, y; };\nstruct p scale(struct p, double);\nint main(void) { struct p q = scale((struct p){1, 2}, 3); printf("%%g %%g\\n", q.x, q.y); }\n' > m.c && cc -o m m.c point.o && [ "$(./m)" = "3 6" ]) && note "example: object" ok || note "example: object" FAIL

cc -std=c99 -o $T/calc examples/calc.c -lm && [ "$($T/calc '(x + 1) * (y - 2) / 4' 3 10)" = 8 ] && [ "$($T/calc 'sqrt(x*x + y*y)' 3 4)" = 5 ] &&
    ! $T/calc '2 +' 1 1 2>/dev/null && note "example: expression JIT" ok || note "example: expression JIT" FAIL
cc -std=c99 -o $T/bf examples/bf.c && [ "$($T/bf '++++++++[>++++++++<-]>+.+.+.')" = ABC ] && [ "$(echo x | $T/bf ',+.')" = y ] &&
    ! $T/bf '[[' 2>/dev/null && note "example: brainfuck JIT" ok || note "example: brainfuck JIT" FAIL
(cd $T && cc -std=c99 -o mini $OLDPWD/examples/mini.c && ./mini $OLDPWD/examples/fib.mini && [ "$(./a.out | tr '\n' ' ')" = "0 1 1 2 3 5 8 13 21 34 " ]) &&
    note "example: a language, executables" ok || note "example: a language, executables" FAIL

S=100; P=100; A=5; F=300
[ $full = 1 ] && { S=1000; P=1000; A=40; F=5000; }
tests/abi.sh 1 $S > $T/abi 2>&1; r=$(last $T/abi); case "$r" in *" 0 failed") note "ABI vs gcc ($S seeds)" ok;; *) note "ABI vs gcc" "$r";; esac
tests/prog.sh 1 $P > $T/prog 2>&1; r=$(last $T/prog); case "$r" in *" 0 failed") note "random programs vs gcc ($P)" ok;; *) note "random programs" "$r";; esac
fuzz/asm.sh $A 2000 > $T/asm 2>&1 && note "assembler vs GNU as ($A x 2000)" ok || note "assembler vs GNU as" "$(last $T/asm)"
N=40; [ $full = 1 ] && N=300
tests/a64.sh 1 $N > $T/a64 2>&1; r=$(last $T/a64); case "$r" in *" 0 failed") note "aarch64: programs, ABI vs clang ($N)" ok;; *skipped*) note "aarch64" skipped;; *) note "aarch64" "$r"; head -10 $T/a64;; esac
tests/win.sh 1 $N > $T/win 2>&1; r=$(last $T/win); case "$r" in *" 0 failed") note "windows: programs, ABI vs mingw ($N)" ok;; *skipped*) note "windows" skipped;; *) note "windows" "$r"; head -10 $T/win;; esac
tests/gdb.sh > $T/gdb 2>&1; r=$(last $T/gdb); case "$r" in *ok) note "gdb" ok;; *skipped*) note "gdb" skipped;; *) note "gdb" FAIL; head -20 $T/gdb;; esac

# API features in the JIT, from parallel threads, under TSan when it is there
if cc -std=c99 -O1 -g -rdynamic -fsanitize=thread -w -o $T/api tests/api.c -lm 2>/dev/null ||
   cc -std=c99 -O1 -g -rdynamic -w -o $T/api tests/api.c -lm; then
    r=$($T/api 2>&1); [ "$(echo "$r" | tail -1)" = "api ok" ] && note "API checks, threads (TSan)" ok || { note "API checks" FAIL; echo "$r" | head -20; }
else
    note "API checks" "FAIL (build)"
fi
# and under ASan and UBSan, with allocation failure at every point
if cc -std=c99 -O1 -g -rdynamic $SAN -w -o $T/apis tests/api.c -lm 2>/dev/null; then
    r=$($T/apis oom 2>&1); [ "$(echo "$r" | tail -1)" = "api ok" ] && note "API checks, out of memory (ASan)" ok || { note "API checks (ASan)" FAIL; echo "$r" | head -20; }
    if [ $full = 1 ] && cc -std=c99 -O1 -g -rdynamic $SAN -DANVIL_BUILTIN_JMP -w -o $T/apib tests/api.c -lm 2>/dev/null; then
        r=$($T/apib oom 2>&1); [ "$(echo "$r" | tail -1)" = "api ok" ] && note "API checks, out of memory, builtin setjmp" ok || { note "API checks (builtin setjmp)" FAIL; echo "$r" | head -20; }
    fi
else
    note "API checks (ASan)" "skipped (no sanitizers)"
fi

# fuzz regressions and random API use, under sanitizers
if cc -std=c99 -g -O1 -DANVIL_DEBUG -fsanitize=address,undefined -fno-sanitize-recover=all -w -o $T/apifuzz fuzz/apifuzz.c 2>/dev/null; then
    ok=1
    for f in fuzz/seeds/* fuzz/crashes-fixed/*; do ASAN_OPTIONS=detect_leaks=0 $T/apifuzz $f > /dev/null 2>&1 || { ok=0; echo "  crashes: $f"; }; done
    ASAN_OPTIONS=detect_leaks=0 $T/apifuzz -r 1 $F > /dev/null 2>&1 || ok=0
    [ $ok = 1 ] && note "API fuzz regressions + $F random" ok || note "API fuzz" FAIL
else
    note "API fuzz" "skipped (no sanitizers)"
fi
# a short coverage-guided run (the long one: fuzz/run.sh)
FT=20; [ $full = 1 ] && FT=300
if clang -std=gnu99 -g -O1 -DANVIL_DEBUG $SAN -fsanitize=fuzzer -DAPIFUZZ_LIBFUZZER -w -o $T/lfuzz fuzz/apifuzz.c 2>/dev/null; then
    mkdir -p $T/fcorp
    (cd $T && ./lfuzz -max_total_time=$FT -timeout=10 -rss_limit_mb=3000 fcorp $OLDPWD/fuzz/seeds > lfuzz.log 2>&1) &&
        note "API fuzz, libFuzzer (${FT}s)" ok || { note "API fuzz, libFuzzer" FAIL; grep -m3 'ERROR\|SUMMARY' $T/lfuzz.log; ls $T/crash-* 2>/dev/null; }
else
    note "API fuzz, libFuzzer" "skipped (no clang -fsanitize=fuzzer)"
fi

# QBE's test suite, QBE as the oracle
if [ -n "$QBE" ] && [ -x "$QBE/qbe" ]; then
    tests/qbe.sh $QBE > $T/qbe 2>&1; r=$(last $T/qbe); case "$r" in *" 0 failed"*) note "QBE suite" "ok: ${r#qbe tests: }";; *) note "QBE suite" "$r";; esac
else
    note "QBE suite" "skipped (set QBE=dir)"
fi

# the C compiler demo
if [ -f "$CP" ]; then
    cc -std=c99 -O2 -w "$CPD" -o $T/avcc cc/avcc.c -lm && note "avcc build" ok || note "avcc build" FAIL
    # avcc and the random programs' generator under ASan and UBSan
    if cc -std=c99 -O1 -g $SAN -w "$CPD" -o $T/avccs cc/avcc.c -lm 2>/dev/null; then
        # avcc frees nothing at exit by design: no leak check, every other error fatal
        export ASAN_OPTIONS=detect_leaks=0:halt_on_error=1 UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1
        cc/tests/lang.sh $T/avccs > $T/langs 2>&1; r=$(last $T/langs); case "$r" in *" 0 failed") note "avcc (ASan): language tests" "ok: ${r#language tests: }";; *) note "avcc (ASan): language tests" "$r"; grep -v '^language' $T/langs | head;; esac
        PROGCFLAGS="-g $SAN" tests/prog.sh 1 $((P / 5)) > $T/progs 2>&1; r=$(last $T/progs); case "$r" in *" 0 failed") note "random programs (ASan, $((P / 5)))" ok;; *) note "random programs (ASan)" "$r";; esac
    else
        note "avcc (ASan)" "skipped (no sanitizers)"
    fi
    cc/tests/gdb.sh $T/avcc > $T/cgdb 2>&1; note "avcc: gdb" "$(last $T/cgdb | sed 's/avcc gdb tests: //')"
    tests/link.sh $T/avcc > $T/link 2>&1; r=$(last $T/link); case "$r" in *" 0 failed") note "linker (avcc, gcc objects)" ok;; *) note "linker" "$r"; head -20 $T/link;; esac
    cc/tests/lang.sh $T/avcc > $T/lang 2>&1; r=$(last $T/lang); case "$r" in *" 0 failed") note "avcc: language tests" "ok: ${r#language tests: }";; *) note "avcc: language tests" "$r"; grep -v '^language' $T/lang | head;; esac
    tests/c.sh $T/avcc $([ $full = 1 ] || echo quick) > $T/ctgt 2>&1; r=$(last $T/ctgt); case "$r" in *" 0 failed"*) note "C target (C and C++ compilers)" "ok: ${r#*: }";; *) note "C target" "$r"; grep -v '^C target' $T/ctgt | head;; esac
    tests/llvm.sh $T/avcc $([ $full = 1 ] || echo quick) > $T/llvm 2>&1; r=$(last $T/llvm); case "$r" in
        *" 0 failed"*) note "LLVM target (opt, clang, lli, gdb)" "ok: ${r#*: }";; "LLVM target: skipped"*) note "LLVM target" "skipped: ${r#*skipped }";; *) note "LLVM target" "$r"; grep -v '^LLVM target' $T/llvm | head;; esac
    cc/tests/driver.sh $T/avcc > $T/drv 2>&1; r=$(last $T/drv); case "$r" in *" 0 failed") note "avcc: driver, file-scope asm" "ok: ${r#avcc driver tests: }";; *) note "avcc: driver" "$r"; head -10 $T/drv;; esac
    if tests/dis.sh $T/avcc $((P / 5)) $F > $T/dis 2>&1; then note "disassembler vs as, objdump" "ok: $(last $T/dis | sed 's/disassembler: //')"
    else note "disassembler" FAIL; head -20 $T/dis; fi
    if [ -n "$CTS" ]; then
        cc/tests/ctestsuite.sh $T/avcc $CTS > $T/cts 2>&1; r=$(last $T/cts)
        case "$r" in *" 0 failed"*) note "avcc: c-testsuite" "ok: $r";; *) note "avcc: c-testsuite" "$r";; esac
    fi
    if [ -n "$TCC" ]; then   # tcc's own matters fail (see cc/CORPUS.md): at least TCCPASS pass
        cc/tests/tcctests.sh $T/avcc $TCC > $T/tcc 2>&1; r=$(last $T/tcc); n=${r#*: }; n=${n%% *}
        [ "${n:-0}" -ge ${TCCPASS:-107} ] && note "avcc: tcc tests2" "ok: $r" || note "avcc: tcc tests2" "$r"
    fi
    if [ -n "$CSMITH" ]; then
        n=30; [ $full = 1 ] && n=300
        cc/tests/csmith.sh $T/avcc $CSMITH 1 $n > $T/csm 2>&1; r=$(last $T/csm)
        case "$r" in *" 0 failed"*) note "avcc: csmith" "ok: $r";; *) note "avcc: csmith" "$r";; esac
    fi
    # parts: a server part and a wasm32 client part of one program (node, chromium)
    tests/parts.sh $T/avcc > $T/parts 2>&1; r=$(last $T/parts)
    case "$r" in *skipped*) note "parts (node)" "skipped: ${r#*skipped }";; *" 0 failed") note "parts: server, wasm32 client" "ok: ${r#parts tests: }";;
        *) note "parts" "$r"; head -20 $T/parts;; esac
    # WebAssembly: the API, avcc -target wasm32-wasi (and CTS, CSMITH) under node
    NCSMITH=$((full ? 100 : 20)) tests/wasm.sh $T/avcc > $T/wasm 2>&1; r=$(last $T/wasm)
    case "$r" in *skipped*) note "wasm32 (node)" "skipped: ${r#*skipped }";; *" 0 failed") note "wasm32 (node)" "ok: ${r#wasm tests: }";;
        *) note "wasm32 (node)" "$r"; head -10 $T/wasm;; esac
    # the JVM: the API, avcc -target jvm, debug information (java -Xverify:all)
    tests/jvm.sh $T/avcc > $T/jvm 2>&1; r=$(last $T/jvm)
    case "$r" in *skipped*) note "jvm (java)" "skipped: ${r#*skipped }";; *" 0 failed") note "jvm (java)" "ok: ${r#jvm tests: }";;
        *) note "jvm (java)" "$r"; head -10 $T/jvm;; esac
    # GPU: kernels and draws on Vulkan and the CPU, spirv-val, the GLSL
    # references, WebGPU and WebGL2 in headless Chromium (tests/gpu.sh)
    tests/gpu.sh $T/avcc $((full ? 8 : 2)) > $T/gpu 2>&1
    r=$(grep -h "gpu tests:" $T/gpu | sed 's/.*gpu tests: //' | tr '\n' ' ')
    v=$(grep -h "spirv-val:" $T/gpu | tail -1 | sed 's/.*spirv-val: //')
    w=$(grep -h "^web tests:" $T/gpu | sed 's/web tests: //')
    case "$(last $T/gpu)" in "gpu: all ok") note "gpu (Vulkan, CPU, browsers)" "ok: ${r}; spirv-val: $v; web: $w";;
        *) note "gpu (Vulkan, CPU, browsers)" "FAIL"; grep -h "FAIL" $T/gpu | head -10;; esac
    # JavaScript: avcc -target js under node and headless chromium (tests/js.sh)
    NABIGEN=$((full ? 100 : 20)) NPROGEN=$((full ? 60 : 20)) tests/js.sh $T/avcc > $T/js 2>&1; r=$(last $T/js)
    case "$r" in *skipped*) note "JavaScript (node)" "skipped: ${r#*skipped }";; *" 0 failed") note "JavaScript (node)" "ok: ${r#js tests: }";;
        *) note "JavaScript" "$r"; head -10 $T/js;; esac
else
    note "avcc" "skipped (no $CP)"
fi
rm -rf $T
[ $fail = 0 ] && echo "all ok"
exit $fail
