#!/bin/sh
# All tests: tests/run.sh [full]
# A few minutes by default. "full" runs more random seeds and
# builds the test tools with sanitizers. Optional suites run when their
# inputs are found:
#   QBE=dir       a built QBE source tree (its test suite, QBE as oracle)
#   CTS=dir       a c-testsuite checkout (for avcc)
#   TCC=dir       a tcc source tree (its tests2, for avcc)
#   CSMITH=dir    a csmith install (bin/csmith, include/), for avcc
#   CPARSE_H=file another cparse.h to build avcc with (default ../cparse)
#   AVCC_WASI_SYSROOT=dir  wasi-libc (with node, clang, wasm-ld): wasm32
cd "$(dirname "$0")/.." || exit 1
full=0; [ "$1" = full ] && full=1
T=${TMPDIR:-/tmp}/anvil-run.$$
mkdir -p $T
export TMPDIR=$T
fail=0
note() { printf '%-34s %s\n' "$1" "$2"; case "$2" in ok*|skipped*) ;; *) fail=1;; esac; }
last() { tail -1 "$1"; }

# the library, strictly, with both compilers
W="-std=c99 -pedantic -Wall -Wextra -Wconversion -Werror"
for cc in gcc clang; do
    command -v $cc > /dev/null || { note "$cc build" "skipped"; continue; }
    if $cc $W -O2 -c -x c -DANVIL_IMPLEMENTATION -DANVIL_HOSTED -o $T/a.o anvil.h 2>$T/err &&
       $cc $W -O0 -c -x c -DANVIL_IMPLEMENTATION -o $T/a.o anvil.h 2>>$T/err; then note "$cc -Wall -Wextra -Wconversion" ok
    else note "$cc -Wall -Wextra -Wconversion" "warnings"; head -5 $T/err; fi
done

# examples
cc -std=c99 -o $T/fact examples/fact.c && [ "$($T/fact)" = "10! = 3628800" ] && note "example: JIT" ok || note "example: JIT" FAIL
(cd $T && cc -std=c99 -o hello $OLDPWD/examples/hello.c && ./hello && [ "$(./a.out you)" = "hello, you" ]) && note "example: executable" ok || note "example: executable" FAIL
(cd $T && cc -std=c99 -o point $OLDPWD/examples/point.c && ./point && printf '#include <stdio.h>\nstruct p { double x, y; };\nstruct p scale(struct p, double);\nint main(void) { struct p q = scale((struct p){1, 2}, 3); printf("%%g %%g\\n", q.x, q.y); }\n' > m.c && cc -o m m.c point.o && [ "$(./m)" = "3 6" ]) && note "example: object" ok || note "example: object" FAIL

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

# fuzz regressions and random API use, under sanitizers
if cc -std=c99 -g -O1 -DANVIL_DEBUG -fsanitize=address,undefined -fno-sanitize-recover=all -w -o $T/apifuzz fuzz/apifuzz.c 2>/dev/null; then
    ok=1
    for f in fuzz/seeds/* fuzz/crashes-fixed/*; do ASAN_OPTIONS=detect_leaks=0 $T/apifuzz $f > /dev/null 2>&1 || { ok=0; echo "  crashes: $f"; }; done
    ASAN_OPTIONS=detect_leaks=0 $T/apifuzz -r 1 $F > /dev/null 2>&1 || ok=0
    [ $ok = 1 ] && note "API fuzz regressions + $F random" ok || note "API fuzz" FAIL
else
    note "API fuzz" "skipped (no sanitizers)"
fi

# QBE's test suite, QBE as the oracle
if [ -n "$QBE" ] && [ -x "$QBE/qbe" ]; then
    tests/qbe.sh $QBE > $T/qbe 2>&1; r=$(last $T/qbe); case "$r" in *" 0 failed"*) note "QBE suite" "ok: ${r#qbe tests: }";; *) note "QBE suite" "$r";; esac
else
    note "QBE suite" "skipped (set QBE=dir)"
fi

# the C compiler demo
if [ -f ../cparse/cparse.h ]; then
    # CPARSE_H=path: build avcc against that cparse.h instead
    cc -std=c99 -O2 -w ${CPARSE_H:+"-DAVCC_CPARSE=\"$CPARSE_H\""} -o $T/avcc cc/avcc.c -lm && note "avcc build" ok || note "avcc build" FAIL
    cc/tests/gdb.sh $T/avcc > $T/cgdb 2>&1; note "avcc: gdb" "$(last $T/cgdb | sed 's/avcc gdb tests: //')"
    tests/link.sh $T/avcc > $T/link 2>&1; r=$(last $T/link); case "$r" in *" 0 failed") note "linker (avcc, gcc objects)" ok;; *) note "linker" "$r"; head -20 $T/link;; esac
    cc/tests/lang.sh $T/avcc > $T/lang 2>&1; r=$(last $T/lang); case "$r" in *" 0 failed") note "avcc: language tests" "ok: ${r#language tests: }";; *) note "avcc: language tests" "$r"; grep -v '^language' $T/lang | head;; esac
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
    # WebAssembly: the API, avcc -target wasm32-wasi (and CTS, CSMITH) under node
    NCSMITH=$((full ? 100 : 20)) tests/wasm.sh $T/avcc > $T/wasm 2>&1; r=$(last $T/wasm)
    case "$r" in *skipped*) note "wasm32 (node)" "skipped: ${r#*skipped }";; *" 0 failed") note "wasm32 (node)" "ok: ${r#wasm tests: }";;
        *) note "wasm32 (node)" "$r"; head -10 $T/wasm;; esac
else
    note "avcc" "skipped (no ../cparse/cparse.h)"
fi
rm -rf $T
[ $fail = 0 ] && echo "all ok"
exit $fail
