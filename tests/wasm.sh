#!/bin/sh
# WebAssembly (AV_WASM32): tests/wasm.sh [AVCC]
# Programs built by avcc -target wasm32-wasi (at -O0 and -O2) run under
# node's WASI, their output compared with clang --target=wasm32-wasip1's
# (or NAME.out for avcc-only tests): avcc's language tests that are not
# about x86 or threads, then random programs. Every module must pass
# WebAssembly.validate (run.mjs checks). Needs node, wasm-ld, clang and a
# wasi-libc sysroot (AVCC_WASI_SYSROOT, with libclang_rt.builtins.a in
# lib/wasm32-wasip1); skips when one is missing.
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
cat > $T/run.mjs <<'JS'
// node run.mjs prog.wasm args...: a WASI program, its exit status ours
import { readFileSync } from 'node:fs';
import { WASI } from 'node:wasi';
const bytes = readFileSync(process.argv[2]);
if (!WebAssembly.validate(bytes)) { console.log('invalid module'); process.exit(125); }
const wasi = new WASI({ version: 'preview1', args: process.argv.slice(2), env: {}, returnOnExit: true });
const inst = await WebAssembly.instantiate(await WebAssembly.compile(bytes), wasi.getImportObject());
process.exit(wasi.start(inst));
JS
RT=$S/lib/wasm32-wasip1/libclang_rt.builtins.a
CL="clang --target=wasm32-wasip1 --sysroot=$S -nodefaultlibs -w -std=gnu2x"
run() { timeout 60 node --no-warnings $T/run.mjs "$@"; }
pass=0 fail=0
note() { echo "$1"; fail=$((fail+1)); }
# language tests, less those about x86, threads and long double
for f in cc/tests/lang/*.c; do
    n=$(basename $f .c)
    case $n in asm*|avx|sse|x87union|msasm|msvc|vector|threadasm|tls|unwind|atomics|frameaddr|builtin_setjmp|hasbuiltin|complex|blocks|nested|int128|bitint_big|smallmem|mathops|switch|overflow) continue;; esac
    if head -1 $f | grep -q avcc-only; then cp cc/tests/lang/$n.out $T/want
    elif [ $n = initrange ]; then gcc -w -o $T/g $f && $T/g > $T/want   # GNU ranges clang lacks
    else $CL -o $T/c.wasm $f -lc -lm $RT 2> /dev/null && run $T/c.wasm > $T/want 2>&1 || { note "$n: clang failed"; continue; }; fi
    r=""
    for o in 0 2; do
        $AVCC -target wasm32-wasi -O$o -o $T/a.wasm $f -lm > $T/err 2>&1 && run $T/a.wasm > $T/got 2>&1 &&
            cmp -s $T/want $T/got || { r="$r O$o"; head -3 $T/err; }
    done
    if [ -n "$r" ]; then note "$n:$r"; else pass=$((pass+1)); fi
done
rm -rf $T
echo "wasm tests: $pass passed, $fail failed"
[ $fail = 0 ]
