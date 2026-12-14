# JavaScript: C without WebAssembly

anvil's JavaScript target (`AV_JS`, avcc `-target js`) turns a program
into one ES module of plain JavaScript. It runs wherever JavaScript runs,
including where WebAssembly does not:

- **WebAssembly is off.** iOS Lockdown Mode disables WebAssembly in
  Safari and every iOS browser; so do hardened browser profiles, V8's
  `--jitless` and some enterprise policies. A Content-Security-Policy
  without `'wasm-unsafe-eval'` blocks compiling WebAssembly, and many
  sites cannot change their CSP.
- **Readable output.** The module is JavaScript you can read, step
  through in any debugger and profile with any profiler, and with `-g` a
  version 3 source map points stack traces and breakpoints at the C lines.
- **Direct interop.** Functions are JavaScript functions; there is no
  module compile, no instantiation promise and no boundary to cross.
- **Small modules.** A function or two is a few kilobytes of text and
  needs no loader.
- **Any engine.** Browsers, workers, node, deno, bun, and embedded
  engines without WebAssembly (QuickJS).

It is slower than WebAssembly, and the files are bigger: see section 5.
Where WebAssembly is available and allowed, use `-target wasm32-wasi`.

Contents:

1. The API
2. An example
3. avcc
4. How it works, and why
5. Speed and size against wasm32
6. Limits
7. Tests

## 1. The API

```c
av_target(m, AV_JS);      // compile as wasm32: its ABI, layout, objects
av_str js = av_link(&a, m, &opt);     // the whole program: an ES module
av_str o  = av_object(&a, m);         // a wasm32 object, for av_link

// av_linkopts, as for wasm32 and two more:
//   objs, nobjs     wasm32 objects and archives (wasi-libc, compiler-rt,
//                   clang's -c output) linked in before translation
//   shared          a library (no _start; call _initialize first)
//   wasmstack       the stack in bytes (0: 1 MiB)
//   wasmmaxpages    64 KiB pages memory may grow to (at most 32768)
//   jsmap           out: a version 3 source map (av_srcfile, av_loc)
//   jsmapurl        the map's URL, in a //# sourceMappingURL comment
```

The module exports one function and two classes:

```js
export function instantiate(imports = {});  // what an Instance's exports
export class RuntimeError extends Error {}  // are: functions, memory,
export class Exception {}                   // __indirect_function_table
```

`instantiate` returns what a WebAssembly instance's `exports` would be,
so host code is the same for both: an `i32` crosses as a number (`| 0`),
`f32` through `Math.fround`, `i64` as a BigInt; `memory.buffer` is the
ArrayBuffer (a new one after `memory.grow`); `__indirect_function_table`
has `length` and `get(i)`. Imports are `imports[module][field]`
functions, `env` for what the program leaves undefined; a missing one is
a TypeError from `instantiate`. Traps throw `RuntimeError` (an access out
of bounds a `RangeError`). `js/wasi.js` is WASI preview 1 in JavaScript,
for programs linked with wasi-libc:

```js
new WASI({ args, env, stdin, stdout, stderr, fs, preopens });
wasi.imports;               // instantiate's argument
wasi.start(exports);        // runs _start: the exit status
wasi.initialize(exports);   // a library: _initialize
```

## 2. An example

A C library compiled to a module, called from a page, with one import:

```c
// geo.c
#include <stdint.h>
double sqrt(double);                      // from JavaScript: env.sqrt
int64_t fib(int n)
{
    int64_t a = 0, b = 1;
    while (n-- > 0) { int64_t t = a + b; a = b; b = t; }
    return a;
}
double hyp(double x, double y) { return sqrt(x * x + y * y); }
```

    ./avcc -target js -O2 -S geo.c        # geo.js, 3.8 KB

```html
<script type="module">
import { instantiate } from './geo.js';
const geo = instantiate({ env: { sqrt: Math.sqrt } });
console.log(geo.fib(90), geo.hyp(3, 4));  // 2880067194370816120n 5
</script>
```

A whole program, with wasi-libc, under node or in a page:

    ./avcc -target js -O2 -g -o prog.js prog.c     # prog.js, prog.js.map

```js
import { instantiate } from './prog.js';
import { WASI } from './wasi.js';
const wasi = new WASI({ args: ['prog'] });    // stdout: console.log
const status = wasi.start(instantiate(wasi.imports));
```

From the API, the same library as `geo.c` with `av_target(m, AV_JS)` and
`av_linkopts opt = {.shared = 1}`; `av_link`'s result is `geo.js`'s text.

## 3. avcc

    ./avcc -target js -O2 -o prog.js prog.c a.o libx.a -lm
    ./avcc -target js -O2 -S file.c          # file.js: one file, shared
    ./avcc -target js -g -o prog.js prog.c   # and prog.js.map

`-target js` (or `javascript`) compiles as `-target wasm32-wasi` does:
wasi-libc's headers (`--sysroot`, `AVCC_WASI_SYSROOT`), clang's wasm32
macros and `__ANVIL_JS__`. `-c` makes wasm32 objects, so clang's
`--target=wasm32-wasip1` objects and archives link in too. A link uses
anvil's linker with wasi-libc, its libsetjmp and compiler-rt's builtins
(the sysroot's, or clang's under `AVCC_WASMRT`); `-fuse-ld` is an error.
`-S` links the one file alone as a library, with no libc: what it leaves
undefined is imported from `env`. `-run` is not supported.

## 4. How it works, and why

anvil compiles for wasm32, links as for wasm32, and translates the
linked WebAssembly module to JavaScript, the route Emscripten's wasm2js
takes. Everything wasm32 has is reused unchanged: the C ABI (so clang's
objects and wasi-libc link), the structured control flow, setjmp and
longjmp through exceptions, the function table, dead code removal. A
second back end from anvil's IR would have duplicated all of it.

The measurements below are node 26 (V8) on x86-64, best of several runs,
with the JIT and with `--jitless` (V8's interpreter, the engine iOS
Lockdown leaves).

**i64 is two int32 numbers, not a BigInt.** An `i64` local is a pair
`l3, h3`; a function's i64 result returns its low half and leaves the
high half in `H`. Add, subtract, bitwise operations, compares, constant
shifts and multiplies are inline; division, variable shifts and
conversions are helpers (division uses BigInt only past 2^53):

    ms                           BigInt    pairs   BigInt   pairs
                                  (JIT)    (JIT)  (jitless) (jitless)
    xorshift64* (2e7)              2806     1124     3622     3683
    FNV-1a 64 (1e8 bytes)           680      514     1569     2569
    f64 bits, high word (2e7)      2288      172     1737     1043

The last row is libm's pattern (the high word of a double's bits), in
every `sin`, `exp` and `printf("%f")`. BigInt allocates per operation.
With the JIT the pairs win every row; jitless, BigInt wins the multiply
of FNV, and the pairs the rest. The pairs' multiply, inlined since,
runs the xorshift row in 260 ms.

**Memory is one DataView.** Loads and stores are
`dv.getInt32(a, true)`: any alignment (anvil's wasm32 code and C allow
unaligned access), little-endian on any host, and an access out of
bounds throws, as WebAssembly traps. Typed arrays would need aligned
addresses or a fallback:

    ms                       typed arrays   DataView
    i32 load/store (JIT)           163          134
    i32 load/store (jitless)      3074         1936

Memory grows by copying into a new ArrayBuffer, to at most 2 GiB, so an
address is always a positive int32.

**f32** is a number rounded by `Math.fround` after each operation, which
is exactly IEEE single precision. f32 and f64 constants are printed in
the shortest form that reads back to the same bits.

**Control flow** maps one to one. A `block` or `if` is a labelled block
(`br` is `break L3`), a `loop` is `L4: for (;;)` (`br` is `continue
L4`), `br_table` is a `switch`. anvil makes irreducible control flow
into a loop over a `br_table` before wasm32 sees it, so here it is a loop
over a `switch`. Labels nothing breaks to are left out.

**Expressions are folded.** WebAssembly's stack values become
JavaScript expressions in the instruction that uses them, so the output
reads `l20 = g0 - 32 | 0;`, not one temporary per instruction. A value
is assigned to a temporary first when a statement before its use could
change what it reads (a local, a global, memory) or when it has a side
effect.

**Tail calls** (`return_call`) are a call and a return: JavaScript
engines other than Safari's have no proper tail calls, so deep mutual
tail recursion can overflow JavaScript's stack where WebAssembly's would
not.

**Calls** are direct JavaScript calls. Function pointers index the
array `T`; `call_indirect` checks the callee's signature as WebAssembly
does (a mismatch traps). Varargs are wasm32's: a buffer in memory.
**setjmp and longjmp** are wasi-libc's libsetjmp on WebAssembly's
exception handling, which becomes `throw new Exception(tag, args)` and
`try { } catch (e) { }` checking `e.tag`. **Atomics**: wasm32 without
threads has none to translate: anvil lowers atomic operations to plain
loads and stores there.

**Imports and exports** follow the WebAssembly JavaScript API exactly,
so a host written for the wasm32 module runs the JavaScript one: the
tests run one host script against both.

**Errors.** What the target cannot translate is an error naming the
function and, with line information, its file and line:

    anvil: av_link: js: addv: the JavaScript target does not support
    SIMD (vector) instructions

anvil's own wasm32 code never hits these; they come from objects built
elsewhere (clang's `-msimd128` here).

## 5. Speed and size against wasm32

`tests/js/bench.c` at `-O2`, the same program as `prog.js` and as
`prog.wasm`, node 26 with the JIT (best of 3, ms; a loaded machine):

    kernel           wasm32    js     js/wasm32
    sieve              17.8    31.0     1.7
    crc32              93.9   103.1     1.1
    xorshift64         51.9   264.7     5.1
    fnv64              34.3   110.3     3.2
    checked64         393.2   478.6     1.2
    nbody             439.4   662.5     1.5
    qsort+printf      227.4   561.3     2.5

32-bit integer and double code runs within 1.1x to 1.7x of WebAssembly;
64-bit integer code 3x to 5x slower (two halves, and a multiply in
16-bit pieces); code through libc's memcpy, qsort and printf about 2.5x.

With `--jitless`, where WebAssembly does not exist at all, the same
program runs 20x to 100x slower than with the JIT (`bench 50`: a fiftieth
of the work, times multiplied by 50). That is an interpreter's cost, and
there the alternative is nothing:

    kernel       js (jitless)   js/js with JIT
    sieve               682         22
    crc32              4014         39
    xorshift64        11504         43
    fnv64              7226         66
    checked64         24424         51
    nbody             70454        106
    qsort+printf      14501         26

Sizes in bytes, raw, gzip -9 and brotli -q 11:

    program                  js     gzip  brotli    wasm   gzip  brotli
    puts("hello")         30963     5830    5041    5050   2339    2187
    printf("%d")         171693    21043   17138   18730   8218    7351
    bench.c              303148    37231   29704   34492  15455   13441
    geo.c (-S)             3839     1533    1366     870    553     481

Raw JavaScript is 6x to 9x WebAssembly's size, over half of it
indentation; compressed, as a server sends it, 2.2x to 2.8x. printf
brings in wasi-libc's whole formatting code in either form.

## 6. Limits

- Everything wasm32's limits say (section Limits in README.md): no
  `long double` beyond `double`, no threads, no inline assembly, no
  vector values; setjmp and longjmp through exceptions.
- Memory up to 2 GiB (WebAssembly's wasm32 allows 4 GiB).
- No tail calls (above), so deep tail recursion may overflow the
  JavaScript stack, whose size the engine sets.
- Imported modules: SIMD, threads (atomics and shared memory), reference
  types beyond calls, more than one memory or table, multiple results
  and block parameters are errors.
- `js/wasi.js` does not read directories, has no sockets, and sleeps
  (`poll_oneoff` on a clock) with `Atomics.wait`, which a browser's main
  thread forbids: run such programs in a worker.
- Without `-g` (av_srcfile, av_loc) there is no source map.

## 7. Tests

`tests/js.sh`, one entry of `tests/run.sh`: avcc's language tests at
`-O0`, `-O1` and `-O2` under node, compared with clang's wasm32 build
of the same test under node's WASI; abigen's calling-convention tests
and progen's random programs against clang's C halves; the API's library
and program (`tests/wasmapi.c`) run by the same host code as their
WebAssembly; `-S` modules called from JavaScript; a source map read by
node's stack traces; the SIMD error; and, with chromium, a program in a
headless page with the JIT and with `--jitless`, where `typeof
WebAssembly` is `"undefined"` and the program still prints the same.
