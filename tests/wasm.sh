#!/bin/sh
# WebAssembly (AV_WASM32): tests/wasm.sh [AVCC]
# Programs built by avcc -target wasm32-wasi (at -O0 and -O2) run under
# node's WASI, their output compared with clang --target=wasm32-wasip1's
# (or NAME.out for avcc-only tests): avcc's language tests that are not
# about x86 or threads; with CTS (a c-testsuite checkout) its tests; with
# CSMITH (bin/csmith, include/) $NCSMITH random programs (default 20)
# against clang's; abigen's calling-convention tests ($NABIGEN, default 40)
# and progen's random programs ($NPROGEN, default 20) against clang's C
# halves. avcc links with av_link (AVCC_WASMLD=wasm-ld: with wasm-ld);
# each language test is linked by wasm-ld once more (W), and abigen at
# -O2, progen at -O1 and anvil as wasm link through tests/wasmld.c, a
# wasm-ld on av_link. Every module must pass
# WebAssembly.validate (run.mjs checks). Needs node, wasm-ld, clang and a
# wasi-libc sysroot (AVCC_WASI_SYSROOT) and compiler-rt's wasm32 builtins
# (in the sysroot's lib/wasm32-wasip1 or clang's own); skips when one is missing.
cd "$(dirname "$0")/.." || exit 1
AVCC=${1:-$PWD/avcc}
S=${AVCC_WASI_SYSROOT:-/usr/share/wasi-sysroot}
for t in node wasm-ld clang; do
    command -v $t > /dev/null || { echo "wasm tests: skipped (no $t)"; exit 0; }
done
[ -f "$S/lib/wasm32-wasip1/libc.a" ] || { echo "wasm tests: skipped (no wasi-libc at $S)"; exit 0; }
export AVCC_WASI_SYSROOT=$S
T=${TMPDIR:-/tmp}/anvil-wasm.$$
mkdir -p $T
. tests/lib.sh
cat > $T/run.mjs <<'JS'
// node run.mjs prog.wasm args...: a WASI program, its exit status ours
import { readFileSync } from 'node:fs';
import { WASI } from 'node:wasi';
const bytes = readFileSync(process.argv[2]);
if (!WebAssembly.validate(bytes)) { console.log('invalid module'); process.exit(125); }
const wasi = new WASI({ version: 'preview1', args: process.argv.slice(2), env: {}, preopens: { '.': '.' }, returnOnExit: true });
const inst = await WebAssembly.instantiate(await WebAssembly.compile(bytes), wasi.getImportObject());
process.exit(wasi.start(inst));
JS
RT=$S/lib/wasm32-wasip1/libclang_rt.builtins.a
[ -f "$RT" ] || RT=$(clang --target=wasm32-wasip1 -print-libgcc-file-name)   # clang's own (wasi-compiler-rt)
[ -f "$RT" ] || { echo "wasm tests: skipped (no compiler-rt builtins for wasm32: $RT)"; exit 0; }
CL="clang --target=wasm32-wasip1 --sysroot=$S -nodefaultlibs -w -std=gnu2x"
run() { (cd $T && timeout 60 node --no-warnings $T/run.mjs "$@"); }   # files in $T
pass=0 fail=0
note() { echo "$1"; fail=$((fail+1)); }
# the API (tests/wasmapi.c): a library's exports called, a WASI program,
# an object wasm-ld links, av_wasmexport's names in each
cat > $T/api.mjs <<'JS'
import { readFileSync } from 'node:fs';
const names = b => WebAssembly.Module.exports(new WebAssembly.Module(b)).map(e => e.name).sort().join(' ');
for (const o of [0, 2]) {
    const { instance } = await WebAssembly.instantiate(readFileSync(`lib${o}.wasm`), {});
    const e = instance.exports;
    e._initialize();
    console.log(e.fact(20n), [1, 2, 3, 100, 7, -5].map(e.classify).join(' '), e.sumarr(10), e.narrow(100), e.narrow(-200),
        e.fmix(1.5, 2.5), e.indirect(3), e.bump(), e.bump(), e.irr(3), e.irr(8), e.ucast8(-3).toString(16), e.chained(5), e.heap(), e.initd(),
        e.__indirect_function_table.get(e.fnaddr())(3), (() => { try { e.memory.grow(100); return 'grew'; } catch { return 'capped'; } })());
    console.log(names(readFileSync(`prog${o}.wasm`)), '|', names(readFileSync(`link${o}.wasm`)));
}
JS
if cc -std=c99 -w -I. -o $T/api tests/wasmapi.c $(anvil_o -O0) -lm && (cd $T && ./api) > $T/err 2>&1; then
    for o in 0 2; do wasm-ld --no-entry --allow-undefined -o $T/link$o.wasm $T/obj$o.o 2>> $T/err; done
    (cd $T && node --no-warnings api.mjs && for o in 0 2; do node --no-warnings run.mjs prog$o.wasm; echo "exit $?"; done) > $T/got 2>&1
    cat > $T/want <<'OUT'
2432902008176640000n 10 20 20 30 0 -1 409114n -56 -100 4.75 20 42 43 201 404 fffffffd 26 2111 7 20 capped
__indirect_function_table _start main memory speak | main memory speak
2432902008176640000n 10 20 20 30 0 -1 409114n -56 -100 4.75 20 42 43 201 404 fffffffd 26 2111 7 20 capped
__indirect_function_table _start main memory speak | main memory speak
hello from anvil
exit 41
hello from anvil
exit 41
OUT
    cmp -s $T/want $T/got && pass=$((pass+1)) || { note "API: differs"; diff $T/want $T/got | head; head -3 $T/err; }
else note "API: $(head -c 200 $T/err)"; fi
# av_link with objects (tests/wasmld.c, a wasm-ld for avcc built on it): a
# library of API-built functions, clang's object and avcc's (at -O0 and
# -O2), with data and function addresses across them, constructors by
# priority, weak definitions, a static, unused code left out (with what
# it alone needs); a library on wasi-libc needing no imports; programs
# whose main is an object's; the errors for symbols defined twice and
# left undefined
cc -std=c99 -O1 -w -I. -o $T/wasmld tests/wasmld.c $(anvil_o -O1) || note "wasmld: build failed"
cat > $T/la.c <<'C'
extern int counter;
int bump(void);
static int tbl[3] = {1, 2, 3};
int *pc = &counter;
int (*fp)(void) = bump;
char big[100000];
__attribute__((constructor)) static void init(void) { counter += 100; big[99999] = 7; }
__attribute__((weak)) int wk(void) { return 1; }
__attribute__((weak)) int wk2(void) { return 3; }
int csum(void) { return tbl[0] + tbl[1] + tbl[2] + *pc + fp() + big[99999]; }
int add(int a, int b) { return a + b; }
int deadref(void) { extern int nothere(void); extern int nodata; return nothere() + nodata; }   /* unused: left out */
C
cat > $T/lc.c <<'C'
#include <stdlib.h>
#include <string.h>
static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
static char buf[64];
char *fmt(int x)   /* no stdio: its locks wait with poll_oneoff, with wasm-ld too */
{
    int v[4] = {x, 3, 1, 2};
    qsort(v, 4, sizeof *v, cmp);
    char *p = malloc(64);
    strcpy(p, "ok");
    for (int i = 0; i < 4; i++) { size_t n = strlen(p); p[n] = ' '; p[n + 1] = (char)('0' + v[i]); p[n + 2] = 0; }
    memcpy(buf, p, strlen(p) + 1);
    free(p);
    return buf;
}
C
cat > $T/lc.mjs <<'JS'
// a library on wasi-libc instantiated with no imports at all
import { readFileSync } from 'node:fs';
const { exports: e } = await WebAssembly.instantiate(new WebAssembly.Module(readFileSync(process.argv[2])), {});
e._initialize();
const m = new Uint8Array(e.memory.buffer), p = e.fmt(9);
console.log(new TextDecoder().decode(m.subarray(p, m.indexOf(0, p))));
JS
cat > $T/lb.c <<'C'
int counter = 5;
int bump(void) { return ++counter; }
int wk(void) { return 2; }
int csum(void), wk2(void);
static int hidden(int x) { return x * 3; }
int both(void) { return csum() * 10 + wk() + wk2() + hidden(1); }
char const *const names[] = {"zero", "one"};
int namelen(int i) { int n = 0; while (names[i][n]) n++; return n; }
__attribute__((constructor(101))) static void first(void) { counter = 1000; }
C
cat > $T/lm.c <<'C'
int main(int argc, char **argv) { return argc + 40 + (argv[1] != 0); }
C
cat > $T/lib.mjs <<'JS'
import { readFileSync } from 'node:fs';
const m = new WebAssembly.Module(readFileSync(process.argv[2]));
console.log(WebAssembly.Module.exports(m).map(e => e.name).sort().join(' '), '|', WebAssembly.Module.imports(m).length);
const { exports: e } = new WebAssembly.Instance(m, {});
e._initialize();
console.log(e.twice(21), e.both(), e.namelen(0), e.namelen(1), e.viaptr(1000), e.__indirect_function_table.get(e.fnaddr())());
JS
r=""
$CL -O2 -c -o $T/la.o $T/la.c && $CL -O2 -c -o $T/lm1.o $T/lm.c || r=" clang"
for o in 0 2; do
    [ -n "$r" ] && break
    $AVCC -target wasm32-wasi -ffreestanding -nostdlib -c -O$o -o $T/lb.o $T/lb.c && $AVCC -target wasm32-wasi -c -O$o -o $T/lm2.o $T/lm.c &&
        $T/wasmld -api --no-entry --export-dynamic -o $T/l.wasm $T/la.o $T/lb.o && (cd $T && node --no-warnings lib.mjs l.wasm) > $T/got 2>&1 &&
        printf '%s\n' '__indirect_function_table _initialize both bump fnaddr memory namelen twice viaptr wk | 0' '42 22148 4 3 2102 1103' | cmp -s - $T/got || { r="$r lib-O$o"; continue; }
    for k in 1 2; do $T/wasmld -o $T/m.wasm $T/lm$k.o && run $T/m.wasm x; [ $? = 43 ] || r="$r main$k-O$o"; done
done
$AVCC -target wasm32-wasi -c -O2 -o $T/lc.o $T/lc.c && $T/wasmld --no-entry --export-dynamic -o $T/c.wasm $T/lc.o -L$S/lib/wasm32-wasip1 -lc $RT &&
    (cd $T && node --no-warnings lc.mjs c.wasm) 2>&1 | grep -q '^ok 1 2 3 9$' || r="$r libc-no-imports"
$T/wasmld -api --no-gc-sections --no-entry --export-dynamic -o $T/m.wasm $T/la.o $T/lb.o 2>&1 | grep -q 'undefined symbol nodata' || r="$r keepall"
[ -n "$r" ] || { $T/wasmld -o $T/m.wasm $T/lm1.o $T/lm2.o 2>&1 | grep -q 'main_argc_argv is defined in' &&
    $T/wasmld -api --no-entry --export-dynamic -o $T/m.wasm $T/la.o 2>&1 | grep -q "undefined symbol bump"; } || r="$r errors"
if [ -n "$r" ]; then note "av_link objects:$r"; else pass=$((pass+1)); fi
# avcc's wasm32 builtins (Core3): __builtin_floor and the like are
# instructions (a floor of one's own made of it does not call itself),
# __builtin_wasm_memory_size and _grow are memory.size and memory.grow,
# not imports; a struct from an undeclared function's int is an error
cat > $T/bi.c <<'C'
#include <stdio.h>
double floor(double x) { return __builtin_floor(x); }
float ceilf(float x) { return __builtin_ceilf(x); }
double trunc(double x) { return __builtin_trunc(x); }
double rint(double x) { return __builtin_rint(x); }
int main(void)
{
    unsigned long n = __builtin_wasm_memory_size(0);
    unsigned long g = __builtin_wasm_memory_grow(0, 1);
    printf("%g %g %g %g %d %d\n", floor(-1.5), ceilf(1.25f), trunc(-2.75), rint(2.5), g == n, __builtin_wasm_memory_size(0) == n + 1);
    return 0;
}
C
printf 'typedef struct { char *beg, *end; void *ctx, *chain; } arena;\ntypedef struct { int x; arena ca; } state;\nstatic state *S;\nvoid init(void) { S->ca = mk(4096); }\n' > $T/rec.c
r=""
for o in 0 2; do
    $AVCC -target wasm32-wasi -O$o -o $T/bi.wasm $T/bi.c > $T/err 2>&1 && run $T/bi.wasm > $T/got 2>&1 &&
        echo '-2 2 -2 2 1 1' | cmp -s - $T/got || r="$r O$o"
done
node -e "process.exit(WebAssembly.Module.imports(new WebAssembly.Module(require('fs').readFileSync('$T/bi.wasm'))).some(i => i.module == 'env') ? 1 : 0)" || r="$r env-import"
$AVCC -target wasm32-wasi -c -o $T/rec.o $T/rec.c > $T/err 2>&1; grep -q 'error: incompatible types' $T/err && ! grep -q '^anvil:' $T/err || r="$r struct-from-int"
if [ -n "$r" ]; then note "avcc builtins:$r"; else pass=$((pass+1)); fi
# language tests, less those about x86, threads, long double (multidef too) and 64-bit
# long (switch, overflow), and glibc's (vaargpack, sockets)
for f in cc/tests/lang/*.c; do
    n=$(basename $f .c)
    case $n in asm*|avx|sse|x87union|msasm|msvc|vector|threadasm|tls|unwind|atomics|frameaddr|builtin_setjmp|hasbuiltin|complex|blocks|nested|bitint_big|smallmem|mathops|switch|overflow|vaargpack|sockets|multidef) continue;; esac
    [ $n = int128 ] && { grep -v ld $f > $T/int128.c; f=$T/int128.c; }   # less its long double
    if head -1 $f | grep -q avcc-only; then cp cc/tests/lang/$n.out $T/want
    elif [ $n = initrange ] || [ $n = setjmp ]; then gcc -w -o $T/g $f && $T/g > $T/want   # GNU ranges; clang needs -mllvm -wasm-enable-sjlj
    else $CL -o $T/c.wasm $f -lc -lm $RT 2> /dev/null && run $T/c.wasm > $T/want 2>&1 || { note "$n: clang failed"; continue; }; fi
    r=""
    for v in 0 2 W; do   # W: -O2 linked by wasm-ld, not av_link
        o=$v ld=
        [ $v = W ] && o=2 ld=-fuse-ld=wasm-ld
        $AVCC -target wasm32-wasi -O$o $ld -o $T/a.wasm $f -lm > $T/err 2>&1 && run $T/a.wasm > $T/got 2>&1 &&
            cmp -s $T/want $T/got || { r="$r O$v"; head -3 $T/err; }
    done
    if [ -n "$r" ]; then note "$n:$r"; else pass=$((pass+1)); fi
done
lang=$((pass - 3))   # less the API, av_link's and the builtins
# c-testsuite at -O2: clang's output (its expected output assumes LP64),
# or the expected output where clang fails
if [ -n "$CTS" ]; then
    for c in $CTS/tests/single-exec/*.c; do
        n=$(basename $c .c)
        $CL -std=gnu17 -o $T/c.wasm $c -lc -lm $RT 2> /dev/null && run $T/c.wasm > $T/want 2>&1 || cp $c.expected $T/want
        if timeout 60 $AVCC -target wasm32-wasi -std=gnu17 -O2 -o $T/x.wasm $c -lm > $T/err 2>&1 && run $T/x.wasm > $T/out 2>&1 &&
            cmp -s $T/out $T/want; then pass=$((pass+1)); else note "c-testsuite $n: $(head -c 120 $T/err | tr '\n' ' ')"; fi
    done
fi
cts=$((pass - lang - 3))
# csmith: the checksums clang's program prints (skipped when it takes over 10 s)
if [ -n "$CSMITH" ]; then
    i=1 skip=0
    while [ $i -le ${NCSMITH:-20} ]; do
        $CSMITH/bin/csmith --seed $i -o $T/p.c > /dev/null 2>&1
        if ! $CL -O1 -I$CSMITH/include -o $T/c.wasm $T/p.c -lc $RT 2> /dev/null || ! timeout 10 node --no-warnings $T/run.mjs $T/c.wasm > $T/want 2>&1; then
            skip=$((skip+1)); i=$((i+1)); continue
        fi
        for o in 0 2; do
            timeout 120 $AVCC -target wasm32-wasi -w -O$o -I$CSMITH/include -o $T/a.wasm $T/p.c > $T/err 2>&1 && run $T/a.wasm > $T/got 2>&1 &&
                cmp -s $T/want $T/got && pass=$((pass+1)) || { note "csmith seed $i -O$o: $(head -c 120 $T/err | tr '\n' ' ')"; cp $T/p.c ${TMPDIR:-/tmp}/wasm-csmith-$i.c; }
        done
        i=$((i+1))
    done
fi
# anvil itself as WebAssembly (tests/wasmself.c, the core built by avcc
# at -O0 and -O2): the objects it makes for x86-64 and wasm32 run as the
# natively built one's do
if cc -std=c99 -O1 -w -o $T/self tests/wasmself.c && (cd $T && ./self x86 n.o) && cc -o $T/n $T/n.o && $T/n > $T/want; then
    for o in 0 2; do
        r=""
        $AVCC -target wasm32-wasi -O$o -o $T/self.wasm tests/wasmself.c > $T/err 2>&1 || { note "anvil as wasm -O$o: $(head -c 200 $T/err)"; continue; }
        run $T/self.wasm x86 x.o && cc -o $T/x $T/x.o && $T/x > $T/got && cmp -s $T/want $T/got || r="$r x86-64"
        run $T/self.wasm wasm w.o && wasm-ld -o $T/w.wasm $S/lib/wasm32-wasip1/crt1-command.o $T/w.o -L$S/lib/wasm32-wasip1 -lc $RT &&
            run $T/w.wasm > $T/got && cmp -s $T/want $T/got || r="$r wasm32"
        [ $o = 2 ] && { $T/wasmld -o $T/w.wasm $S/lib/wasm32-wasip1/crt1-command.o $T/w.o -L$S/lib/wasm32-wasip1 -lc $RT &&
            run $T/w.wasm > $T/got && cmp -s $T/want $T/got || r="$r av_link"; }
        if [ -n "$r" ]; then note "anvil as wasm -O$o:$r"; else pass=$((pass+1)); fi
    done
else note "anvil as wasm: the native build failed"; fi
# abigen: random signatures, C (clang) and anvil calling each other both
# ways at -O0 and -O2, every pairing printing the same ($NABIGEN seeds)
cc -std=c99 -O1 -w -o $T/abigen tests/abigen.c $(anvil_o -O1) || note "abigen: build failed"
i=1
while [ -x $T/abigen ] && [ $i -le ${NABIGEN:-40} ]; do
    r=""
    ANVIL_TARGET=wasm32 $T/abigen $i c $T/b.c && $CL -O1 -c -o $T/b.o $T/b.c || r=" gen"
    for o in 0 2; do
        [ -n "$r" ] && break
        ANVIL_TARGET=wasm32 ANVIL_OPT=$o $T/abigen $i o $T/a.o > $T/err 2>&1 &&
            $([ $o = 2 ] && echo $T/wasmld || echo wasm-ld) -o $T/z.wasm $S/lib/wasm32-wasip1/crt1-command.o $T/b.o $T/a.o -L$S/lib/wasm32-wasip1 -lc $RT >> $T/err 2>&1 &&
            run $T/z.wasm > $T/out 2>&1 || { r="$r run-O$o"; break; }
        : > $T/p1; : > $T/p2; : > $T/p3; : > $T/p4
        awk -v d=$T 'BEGIN {n = 1} /^--$/ {n++; next} {print > (d "/p" n)}' $T/out
        for k in 2 3 4; do cmp -s $T/p1 $T/p$k || r="$r abi$k-O$o"; done
    done
    if [ -n "$r" ]; then note "abigen seed $i:$r"; else pass=$((pass+1)); fi
    i=$((i+1))
done
# progen: random programs, the anvil half at -O0..2 against clang's C
# half in one program that checks itself (clang -O0: at -O2 clang gives
# other results for some seeds on x86-64 too, gcc -O2 does not)
cc -std=c99 -O1 -w -o $T/progen tests/progen.c $(anvil_o -O1) || note "progen: build failed"
i=1
while [ -x $T/progen ] && [ $i -le ${NPROGEN:-20} ]; do
    r=""
    ANVIL_TARGET=wasm32 $T/progen $i c $T/c.c && $CL -O0 -c -o $T/c0.o $T/c.c || r=" gen"
    for o in 0 1 2; do
        [ -n "$r" ] && break
        ANVIL_TARGET=wasm32 ANVIL_OPT=$o $T/progen $i o $T/a.o > $T/err 2>&1 &&
            $([ $o = 1 ] && echo $T/wasmld || echo wasm-ld) -o $T/z.wasm $S/lib/wasm32-wasip1/crt1-command.o $T/c0.o $T/a.o -L$S/lib/wasm32-wasip1 -lc $RT >> $T/err 2>&1 &&
            run $T/z.wasm > $T/out 2>&1 && tail -n 1 $T/out | grep -q same || r="$r O$o"
    done
    if [ -n "$r" ]; then note "progen seed $i:$r"; else pass=$((pass+1)); fi
    i=$((i+1))
done
rm -rf $T
echo "wasm tests: $pass passed ($lang language, $cts c-testsuite), $fail failed"
[ $fail = 0 ]
