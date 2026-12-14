#!/bin/sh
# JavaScript (AV_JS): tests/js.sh [AVCC]
# Programs built by avcc -target js (at -O0, -O1 and -O2) run under node
# with js/wasi.js (tests/js/run.mjs), their output compared with clang
# --target=wasm32-wasip1's under node's WASI (or NAME.out for avcc-only
# tests): the language tests tests/wasm.sh runs. Then: the API
# (tests/wasmapi.c as JavaScript, tests/js/api.mjs); abigen's
# calling-convention tests ($NABIGEN, default 20) and progen's random
# programs ($NPROGEN, default 20) against clang's C halves; -S's module of
# one file, called from JavaScript; avcc -g's source map, in node's stack
# trace of a trap; the error for what the target lacks (clang's SIMD);
# with chromium, a program in a headless page, with and without the JIT
# (--jitless: no WebAssembly at all). Needs node, clang and a wasi-libc
# sysroot (AVCC_WASI_SYSROOT) with compiler-rt's builtins for wasm32;
# skips when one is missing.
cd "$(dirname "$0")/.." || exit 1
R=$PWD
AVCC=${1:-$PWD/avcc}
S=${AVCC_WASI_SYSROOT:-/usr/share/wasi-sysroot}
for t in node clang; do
    command -v $t > /dev/null || { echo "js tests: skipped (no $t)"; exit 0; }
done
[ -f "$S/lib/wasm32-wasip1/libc.a" ] || { echo "js tests: skipped (no wasi-libc at $S)"; exit 0; }
RT=$S/lib/wasm32-wasip1/libclang_rt.builtins.a   # as avcc looks: the sysroot's, else clang's
if [ ! -f $RT ]; then
    export AVCC_WASMRT=${AVCC_WASMRT:-$(clang --print-resource-dir)}
    RT=$AVCC_WASMRT/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a
fi
[ -f $RT ] || { echo "js tests: skipped (no libclang_rt.builtins.a for wasm32)"; exit 0; }
export AVCC_WASI_SYSROOT=$S
T=${TMPDIR:-/tmp}/anvil-js.$$
mkdir -p $T
. tests/lib.sh
trap 'rm -rf $T' EXIT
cat > $T/runw.mjs <<'JS'
// node runw.mjs prog.wasm args...: clang's program under node's WASI
import { readFileSync } from 'node:fs';
import { WASI } from 'node:wasi';
const wasi = new WASI({ version: 'preview1', args: process.argv.slice(2), env: {}, preopens: { '.': '.' }, returnOnExit: true });
const inst = await WebAssembly.instantiate(await WebAssembly.compile(readFileSync(process.argv[2])), wasi.getImportObject());
process.exit(wasi.start(inst));
JS
CL="clang --target=wasm32-wasip1 --sysroot=$S -nodefaultlibs -w -std=gnu2x"
runw() { (cd $T && timeout 60 node --no-warnings $T/runw.mjs "$@"); }
run() { (cd $T && timeout 120 node $R/tests/js/run.mjs "$@"); }   # files in $T
pass=0 fail=0
note() { echo "$1"; fail=$((fail+1)); }
# the API: tests/wasmapi.c's library and program as JavaScript
if cc -std=c99 -w -I. -o $T/api tests/wasmapi.c $(anvil_o -O0) -lm && (cd $T && ANVIL_TARGET=js ./api) > $T/err 2>&1; then
    (cd $T && node $R/tests/js/api.mjs && for o in 0 2; do node $R/tests/js/run.mjs prog$o.js; echo "exit $?"; done) > $T/got 2>&1
    cat > $T/want <<'OUT'
2432902008176640000n 10 20 20 30 0 -1 409114n -56 -100 4.75 20 42 43 201 404 fffffffd 26 2111 7 20 capped
__indirect_function_table _start main memory speak
2432902008176640000n 10 20 20 30 0 -1 409114n -56 -100 4.75 20 42 43 201 404 fffffffd 26 2111 7 20 capped
__indirect_function_table _start main memory speak
hello from anvil
exit 41
hello from anvil
exit 41
OUT
    cmp -s $T/want $T/got && pass=$((pass+1)) || { note "API: differs"; diff $T/want $T/got | head; }
else note "API: $(head -c 200 $T/err)"; fi
# -S: one file's module, its functions called from JavaScript (i64 as
# BigInt), what it leaves undefined imported from env
cat > $T/tiny.c <<'C'
#include <stdint.h>
int64_t fib(int n) { int64_t a = 0, b = 1; while (n-- > 0) { int64_t t = a + b; a = b; b = t; } return a; }
double hyp(double x, double y) { return __builtin_sqrt(x * x + y * y); }
float half(float x) { return x / 3; }
C
cat > $T/tiny.mjs <<'JS'
const { instantiate } = await import(process.cwd() + '/tiny.js');
const e = instantiate({ env: { sqrt: Math.sqrt } });
console.log(e.fib(90), e.hyp(3, 4), e.half(1) === Math.fround(1 / 3), Object.keys(e).join(' '));
JS
r=""
for o in 0 2; do
    (cd $T && $AVCC -target js -O$o -S tiny.c && node tiny.mjs) > $T/got 2>&1 &&
        echo '2880067194370816120n 5 true memory __indirect_function_table _initialize fib hyp half' | cmp -s - $T/got || r="$r O$o"
done
[ -z "$r" ] && pass=$((pass+1)) || { note "-S module:$r"; head -5 $T/got; }
# the source map: a trap's stack trace in node names the C lines
cat > $T/trap.c <<'C'
#include <stdio.h>

static int depth(int n)
{
    if (n == 0)
        __builtin_trap();
    return depth(n - 1) + 1;
}

int main(void)
{
    printf("start\n");
    return depth(3);
}
C
r=""
for o in 0 2; do
    (cd $T && $AVCC -target js -g -O$o -o trap.js trap.c && node --enable-source-maps $R/tests/js/run.mjs trap.js) > $T/got 2>&1
    w="depth.*trap.c:6: main.*trap.c:13:"
    [ $o = 2 ] && w="main.*trap.c:6:"   # depth inlined
    for x in $w; do grep -q "$x" $T/got || r="$r O$o"; done
    grep -q '^start$' $T/got && grep -q 'RuntimeError: unreachable' $T/got && grep -q '"sources":\["trap.c"\]' $T/trap.js.map &&
        tail -c 40 $T/trap.js | grep -q 'sourceMappingURL=trap.js.map' || r="$r O$o"
done
[ -z "$r" ] && pass=$((pass+1)) || note "source map:$r"
# what the target lacks: clang's SIMD, named by function
cat > $T/simd.c <<'C'
void addv(int *restrict a, int const *restrict b) { for (int i = 0; i < 64; i++) a[i] += b[i]; }
C
cat > $T/usesimd.c <<'C'
void addv(int *restrict a, int const *restrict b);
int a[64], b[64];
int main(void) { addv(a, b); return a[0]; }
C
$CL -msimd128 -O2 -c -o $T/simd.o $T/simd.c && ! $AVCC -target js -o $T/u.js $T/usesimd.c $T/simd.o > $T/err 2>&1 &&
    grep -q 'av_link: js: addv: the JavaScript target does not support SIMD' $T/err && pass=$((pass+1)) || { note "errors: $(head -c 200 $T/err)"; }
# language tests: those tests/wasm.sh runs
for f in cc/tests/lang/*.c; do
    n=$(basename $f .c)
    case $n in asm*|avx|sse|x87union|msasm|msvc|vector|threadasm|tls|unwind|atomics|frameaddr|builtin_setjmp|hasbuiltin|complex|blocks|nested|bitint_big|smallmem|mathops|switch|overflow|vaargpack|sockets) continue;; esac
    [ $n = int128 ] && { grep -v ld $f > $T/int128.c; f=$T/int128.c; }   # less its long double
    if head -1 $f | grep -q avcc-only; then cp cc/tests/lang/$n.out $T/want
    elif [ $n = initrange ] || [ $n = setjmp ]; then gcc -w -o $T/g $f && $T/g > $T/want   # GNU ranges; clang needs -mllvm -wasm-enable-sjlj
    elif [ $n = multidef ]; then continue   # clang refuses it (as in tests/wasm.sh)
    else $CL -o $T/c.wasm $f -lc -lm $RT 2> /dev/null && runw c.wasm > $T/want 2>&1 || { note "$n: clang failed"; continue; }; fi
    r=""
    for o in 0 1 2; do
        $AVCC -target js -O$o -o $T/a.js $f -lm > $T/err 2>&1 && run a.js > $T/got 2>&1 &&
            cmp -s $T/want $T/got || { r="$r O$o"; head -3 $T/err; }
    done
    if [ -n "$r" ]; then note "$n:$r"; else pass=$((pass+1)); fi
done
lang=$((pass - 4))   # less the API, -S, the source map and the error
# abigen: random signatures, C (clang) and anvil calling each other both
# ways at -O0 and -O2, every pairing printing the same ($NABIGEN seeds)
cc -std=c99 -O1 -w -o $T/abigen tests/abigen.c $(anvil_o -O1) || note "abigen: build failed"
i=1
while [ -x $T/abigen ] && [ $i -le ${NABIGEN:-20} ]; do
    r=""
    ANVIL_TARGET=js $T/abigen $i c $T/b.c && $CL -O1 -c -o $T/b.o $T/b.c || r=" gen"
    for o in 0 2; do
        [ -n "$r" ] && break
        ANVIL_TARGET=js ANVIL_OPT=$o $T/abigen $i o $T/a.o > $T/err 2>&1 &&
            $AVCC -target js -o $T/z.js $T/b.o $T/a.o >> $T/err 2>&1 && run z.js > $T/out 2>&1 || { r="$r run-O$o"; break; }
        : > $T/p1; : > $T/p2; : > $T/p3; : > $T/p4
        awk -v d=$T 'BEGIN {n = 1} /^--$/ {n++; next} {print > (d "/p" n)}' $T/out
        for k in 2 3 4; do cmp -s $T/p1 $T/p$k || r="$r pair$k-O$o"; done
    done
    if [ -n "$r" ]; then note "abigen seed $i:$r"; else pass=$((pass+1)); fi
    i=$((i+1))
done
# progen: random programs, the anvil half at -O0..2 against clang's C
# half in one program that checks itself ($NPROGEN seeds)
cc -std=c99 -O1 -w -o $T/progen tests/progen.c $(anvil_o -O1) || note "progen: build failed"
i=1
while [ -x $T/progen ] && [ $i -le ${NPROGEN:-20} ]; do
    r=""
    ANVIL_TARGET=js $T/progen $i c $T/c.c && $CL -O0 -c -o $T/c0.o $T/c.c || r=" gen"
    for o in 0 1 2; do
        [ -n "$r" ] && break
        ANVIL_TARGET=js ANVIL_OPT=$o $T/progen $i o $T/a.o > $T/err 2>&1 &&
            $AVCC -target js -o $T/z.js $T/c0.o $T/a.o >> $T/err 2>&1 &&
            run z.js > $T/out 2>&1 && tail -n 1 $T/out | grep -q same || r="$r O$o"
    done
    if [ -n "$r" ]; then note "progen seed $i:$r"; else pass=$((pass+1)); fi
    i=$((i+1))
done
# a browser: headless chromium loads a page that runs a program (qsort,
# setjmp, 64-bit arithmetic, printf), with the JIT and with --jitless,
# where WebAssembly does not exist
browser=""
if command -v ${CHROMIUM:-chromium} > /dev/null; then
    cat > $T/web.c <<'C'
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
static jmp_buf jb;
static int cmp(void const *a, void const *b) { return *(int const *)a - *(int const *)b; }
static void deep(int n) { if (n == 0) longjmp(jb, 7); deep(n - 1); }
int main(void)
{
    int v[5] = {5, 3, 9, 1, 7};
    qsort(v, 5, sizeof *v, cmp);
    uint64_t h = 0xcbf29ce484222325ull;
    for (int i = 0; i < 1000; i++) h = (h ^ (uint64_t)i) * 0x100000001b3ull;
    int r = setjmp(jb);
    if (!r) deep(10);
    printf("%d %d %d %d %d %016llx %d %.3f\n", v[0], v[1], v[2], v[3], v[4], (unsigned long long)h, r, 2.0 / 3);
    return 0;
}
C
    cat > $T/index.html <<'HTML'
<!doctype html>
<pre id="out"></pre>
<script type="module">
import { instantiate } from './web.js';
import { WASI } from './wasi.js';
let text = '', code;
const wasi = new WASI({ args: ['web'], stdout: b => { text += new TextDecoder().decode(b); } });
try { code = wasi.start(instantiate(wasi.imports)); } catch (e) { text += 'threw ' + e; }
document.getElementById('out').textContent = `wasm:${typeof WebAssembly} exit:${code} ${text}`;
</script>
HTML
    cp js/wasi.js $T/
    if $AVCC -target js -O2 -o $T/web.js $T/web.c > $T/err 2>&1 && timeout 200 node tests/js/browser.mjs $T > $T/got 2>&1 &&
        printf '%s\n' 'jit | wasm:object exit:0 1 3 5 7 9 988cc5afd8cb65dd 7 0.667' \
                      'jitless | wasm:undefined exit:0 1 3 5 7 9 988cc5afd8cb65dd 7 0.667' | cmp -s - $T/got; then
        pass=$((pass+1)); browser=", chromium"
    else note "browser: $(head -c 300 $T/got $T/err)"; fi
fi
echo "js tests: $pass passed ($lang language$browser), $fail failed"
[ $fail = 0 ]
