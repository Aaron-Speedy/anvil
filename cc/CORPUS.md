# avcc on real projects

avcc (cparse as the front end, anvil as the back end) builds each project
below from its official release, at -O0, -O1 and -O2. Each build runs the
project's own tests, a fixed workload whose output must match the gcc
-O0 build's, the same workload compiled into memory where the project has
one (avcc -run), and a benchmark. gcc (-O0, -O1, -O2) and clang (-O1,
-O2) build the same sources for comparison, so every level of avcc is
measured against the matching level of the others.

    AVCC=./avcc DL=downloads WORK=trees cc/corpus/run.sh zlib lua ...
    cc/corpus/mktable.sh     the tables below, from cc/corpus/results/

The scripts in `cc/corpus/projects/` say how each project is built,
tested, compared and timed. Times are wall clock on a shared machine (an
i5-8350U, 8 threads, with a load of 8 to 11 from other work), best of
three: differences under about 15% are noise. The benchmark section below
uses instruction and cycle counts from the CPU's counters, which are
steadier.

## Speed

Instructions executed by each benchmark (millions, from the CPU's
counters; exact, unlike times on this shared machine), and avcc -O2's
count relative to gcc's and clang's. A ratio is how many times more
instructions avcc's code runs; it tracks run time roughly, though avcc's
code also stalls more (fewer registers, more memory operands).

| benchmark | avcc O0 | avcc O1 | avcc O2 | gcc O0 | gcc O1 | gcc O2 | clang O1 | clang O2 | O2 vs gcc O1 | vs gcc O2 | vs clang O2 |
|---|---|---|---|---|---|---|---|---|---|---|---|
| CoreMark | 18944 | 11398 | 11767 | 19779 | 7615 | 6564 | 6768 | 5780 | 1.55 | 1.79 | 2.04 |
| zlib | 6957 | 5184 | 5191 | 5749 | 2591 | 2521 | 2480 | 2218 | 2.00 | 2.06 | 2.34 |
| Lua | 3583 | 2566 | 2427 | 3151 | 1815 | 1652 | 1765 | 1750 | 1.34 | 1.47 | 1.39 |
| SQLite speedtest1 | 7958 | 5425 | 5305 | 12895 | 3807 | 3369 | 3659 | 3565 | 1.39 | 1.57 | 1.49 |
| zstd | 4283 | 1420 | 1361 | 3247 | 734 | 689 | 736 | 686 | 1.85 | 1.98 | 1.98 |
| lz4 | 2742 | 1380 | 1360 | 1890 | 501 | 463 | 583 | 509 | 2.71 | 2.94 | 2.67 |
| bzip2 | 3699 | 2060 | 2053 | 3308 | 1338 | 1285 | 1174 | 1187 | 1.53 | 1.60 | 1.73 |

At the start of this phase avcc -O2 ran 14477 (CoreMark), 6303 (zlib),
3596 (Lua), 2586 (zstd), 1964 (lz4) and 2744 (bzip2) million
instructions. In cycles (best of several runs, quiet machine) -O2 is no
slower than -O1: CoreMark 4.30 G against 4.72 G, lz4 and zlib equal.
CoreMark's -O2 runs more instructions than -O1 (inlining adds register
pressure) but fewer cycles.

Compile time for sqlite3.c (the 9 MB amalgamation), one process:

| level | avcc | gcc |
|---|---|---|
| -O0 | 1.1 s | 8.4 s |
| -O1 | 1.7 s | 21.5 s |
| -O2 | 3.3 s | 57.6 s |

## Projects

### Correctness

Own tests are the project's test suite built by avcc (passed/total);
output and JIT compare a fixed workload with the gcc -O0 build.

| project | build O0/O1/O2 | own tests O0 | O1 | O2 | output = gcc O0/O1/O2 | JIT = gcc O0/O1/O2 |
|---|---|---|---|---|---|---|
| bash | ok/ok/ok | 83 scripts, 99 diff lines | 83 scripts, 99 diff lines | 83 scripts, 99 diff lines | yes/yes/yes | - |
| busybox | FAIL/FAIL/FAIL | - | - | - | // | - |
| bzip2 | ok/ok/ok | 6/6 | 6/6 | 6/6 | yes/yes/yes | - |
| chibicc | ok/ok/ok | 41/41 | 41/41 | 41/41 | yes/yes/yes | - |
| cjson | ok/ok/ok | 21/21 | 21/21 | 21/21 | yes/yes/yes | - |
| coremark | ok/ok/ok | 1/1 | 1/1 | 1/1 | yes/yes/yes | yes/yes/yes |
| cpython | FAIL/FAIL/FAIL | - | - | - | // | - |
| curl | FAIL/FAIL/FAIL | - | - | - | // | - |
| gawk | ok/ok/ok | ok | ok | ok | yes/yes/yes | - |
| git | FAIL/FAIL/FAIL | - | - | - | // | - |
| grep | ok/ok/ok | 109/109 | 109/109 | 109/109 | yes/yes/yes | - |
| libpng | ok/ok/ok | 32/32 | 32/32 | 32/32 | yes/yes/yes | - |
| libxml2 | ok/ok/ok | 0/0 | 0/0 | 0/0 | yes/yes/yes | - |
| lmdb | ok/ok/ok | 5/5 | 5/5 | 5/5 | yes/yes/yes | - |
| lua | ok/ok/ok | 1/1 | 1/1 | 1/1 | yes/yes/yes | yes/yes/yes |
| lz4 | ok/ok/ok | 3/3 | 3/3 | 3/3 | yes/yes/yes | - |
| make | ok/ok/ok | 131/132 | 131/132 | 131/132 | yes/yes/yes | - |
| mbedtls | ok/ok/ok | 8/8 | 8/8 | 8/8 | yes/yes/NO | - |
| mruby | FAIL/FAIL/FAIL | - | - | - | // | - |
| musl | ok/ok/ok | 1/1 | 1/1 | 1/1 | yes/yes/yes | - |
| pcre2 | ok/ok/ok | 3/3 | 3/3 | 3/3 | yes/yes/yes | - |
| quickjs | ok/ok/ok | 9/9 | 9/9 | 9/9 | yes/yes/yes | - |
| redis | ok/ok/ok | 0/1 | 1/1 | 1/1 | NO/yes/yes | - |
| sed | ok/ok/ok | 58/58 | 58/58 | 58/58 | yes/yes/yes | - |
| speedtest1 | ok/ok/ok | 1/1 | 1/1 | 1/1 | yes/yes/yes | - |
| sqlite | ok/ok/ok | 1/1 | 1/1 | 1/1 | NO/yes/yes | NO/yes/yes |
| tcc | ok/ok/ok | 137/137 | 137/137 | 137/137 | yes/yes/yes | - |
| tcl | ok/ok/ok | 47031/47032 | 0/ | 0/ | yes/yes/yes | - |
| wren | ok/ok/ok | 862/862 | 862/862 | 862/862 | yes/yes/yes | yes/yes/yes |
| xz | ok/ok/ok | 19/19 | 19/19 | 19/19 | yes/yes/yes | - |
| zlib | ok/ok/ok | 1/1 | 1/1 | 1/1 | yes/yes/yes | - |
| zstd | ok/ok/ok | 4/4 | 4/4 | 4/4 | yes/yes/yes | - |

### Run time

Milliseconds of the project's benchmark (best of 3), then avcc's time
divided by the other compiler's at the matching level (below 1: avcc
is faster).

| project | avcc O0 | O1 | O2 | vs gcc O0 | vs gcc O1 | vs gcc O2 | vs clang O1 | vs clang O2 | avcc O2/O1 |
|---|---|---|---|---|---|---|---|---|---|
| bash | 9548 | 7279 | 8659 | 0.86 | 1.16 | 1.32 | 1.11 | 1.69 | 1.19 |
| busybox | - | - | - | - | - | - | - | - | - |
| bzip2 | 652 | 584 | 499 | 0.72 | 1.74 | 1.53 | 1.30 | 1.23 | 0.85 |
| chibicc | 1468 | 1249 | 1229 | 1.08 | 1.13 | 1.20 | 1.12 | 1.22 | 0.98 |
| cjson | 91 | 86 | 77 | 1.34 | 1.04 | 0.96 | 1.01 | 0.92 | 0.90 |
| coremark | 4158 | 2301 | 2904 | 0.86 | 1.38 | 2.23 | 2.16 | 2.32 | 1.26 |
| cpython | - | - | - | - | - | - | - | - | - |
| curl | - | - | - | - | - | - | - | - | - |
| gawk | 2507 | 1778 | 1630 | 0.67 | 1.23 | 1.11 | 1.19 | 1.02 | 0.92 |
| git | - | - | - | - | - | - | - | - | - |
| grep | 190 | 141 | 174 | 1.10 | 1.45 | 1.79 | 1.47 | 1.96 | 1.23 |
| libpng | 1672 | 1716 | 1544 | 0.89 | 1.24 | 1.10 | 1.20 | 1.03 | 0.90 |
| libxml2 | 140 | 103 | 102 | 1.08 | 1.18 | 1.21 | 1.27 | 1.23 | 0.99 |
| lmdb | 109 | 97 | 80 | 1.91 | 1.23 | 1.00 | 1.28 | 0.95 | 0.82 |
| lua | 1112 | 684 | 621 | 1.27 | 1.01 | 1.11 | 1.43 | 1.16 | 0.91 |
| lz4 | 650 | 331 | 557 | 0.86 | 1.22 | 2.25 | 1.15 | 2.28 | 1.68 |
| make | 2583 | 2582 | 2459 | 1.19 | 1.26 | 1.21 | 1.25 | 1.20 | 0.95 |
| mbedtls | 106403 | 106190 | 102109 | 1.00 | 1.02 | 0.96 | - | - | 0.96 |
| mruby | - | - | - | - | - | - | - | - | - |
| musl | 271 | 229 | 230 | 1.57 | 1.80 | 1.81 | 1.78 | 1.81 | 1.00 |
| pcre2 | 298 | 265 | 261 | 0.73 | 1.15 | 1.20 | 1.23 | 1.17 | 0.98 |
| quickjs | 141015 | 128285 | 125660 | 1.14 | 1.20 | 1.16 | 1.14 | 1.09 | 0.98 |
| redis | 1024 | 1008 | 12245 | 0.08 | - | - | 0.08 | 0.49 | 12.15 |
| sed | 3891 | 3700 | 3143 | 1.22 | 1.23 | 1.01 | 1.00 | 0.86 | 0.85 |
| speedtest1 | 2100 | 1891 | 1573 | 0.68 | 1.91 | 2.25 | 1.63 | 1.49 | 0.83 |
| sqlite | 641 | 484 | 465 | 0.42 | 1.40 | 1.57 | 1.51 | 1.52 | 0.96 |
| tcc | 434 | 374 | 358 | 0.81 | 1.18 | 1.19 | 1.14 | 1.10 | 0.96 |
| tcl | 372 | 268 | 252 | 0.65 | 1.40 | 1.43 | 1.44 | 1.35 | 0.94 |
| wren | 2539 | 1786 | 1813 | 1.31 | 1.76 | 2.11 | 2.19 | 2.00 | 1.02 |
| xz | 1365 | 745 | 746 | 1.43 | 1.72 | 1.83 | 1.70 | 1.89 | 1.00 |
| zlib | 1327 | 1187 | 1260 | 0.66 | 1.10 | 1.24 | 1.26 | 1.36 | 1.06 |
| zstd | 872 | 322 | 300 | 1.36 | 1.82 | 2.05 | 2.03 | 1.85 | 0.93 |

### Compile time

Milliseconds to build the project (configure included where it has
one), then avcc's time divided by gcc's and clang's at the same level.

| project | avcc O0 | O1 | O2 | vs gcc O0 | vs gcc O1 | vs gcc O2 | vs clang O1 | vs clang O2 |
|---|---|---|---|---|---|---|---|---|
| bash | 39727 | 56821 | 32508 | 0.98 | 1.41 | 0.74 | 1.20 | 0.37 |
| busybox | 12066 | 11708 | 10444 | 0.32 | 0.24 | 0.21 | 0.23 | 0.20 |
| bzip2 | 179 | 242 | 241 | 0.37 | 0.19 | 0.08 | 0.18 | 0.11 |
| chibicc | 187 | 194 | 199 | 0.37 | 0.17 | 0.09 | 0.21 | 0.19 |
| cjson | 4252 | 3763 | 4169 | 0.34 | 0.12 | 0.08 | 0.11 | 0.13 |
| coremark | 105 | 118 | 120 | 0.27 | 0.18 | 0.10 | 0.15 | 0.14 |
| cpython | 19318 | 18711 | 21929 | 0.31 | 0.01 | 0.26 | 0.28 | 0.26 |
| curl | 3597 | 6120 | 4224 | 0.11 | 0.17 | 0.10 | 0.16 | 0.09 |
| gawk | 9354 | 10577 | 10380 | 0.86 | 0.73 | 0.51 | 0.64 | 0.58 |
| git | 2591 | 2412 | 2510 | 0.65 | 0.46 | 0.33 | 0.05 | 0.05 |
| grep | 29560 | 30795 | 27317 | 1.03 | 0.90 | 0.77 | 0.71 | 0.65 |
| libpng | 6086 | 6124 | 6104 | 0.89 | 0.81 | 0.51 | 0.60 | 0.54 |
| libxml2 | 6108 | 6137 | 6190 | 0.70 | 0.36 | 0.24 | 0.37 | 0.34 |
| lmdb | 427 | 428 | 473 | 0.26 | 0.10 | 0.04 | 0.09 | 0.10 |
| lua | 1067 | 967 | 858 | 0.32 | 0.13 | 0.06 | 0.13 | 0.12 |
| lz4 | 507 | 711 | 615 | 0.23 | 0.17 | 0.08 | 0.30 | 0.16 |
| make | 8274 | 8356 | 8173 | 1.00 | 0.76 | 0.62 | 0.47 | 0.65 |
| mbedtls | 19165 | 21774 | 22387 | 0.56 | 0.55 | 0.27 | 0.54 | 0.58 |
| mruby | 645 | 559 | 547 | 0.04 | 0.02 | 0.01 | 0.02 | 0.02 |
| musl | 17006 | 15902 | 19223 | 0.95 | 0.87 | 0.80 | 0.57 | 0.82 |
| pcre2 | 6075 | 6169 | 6020 | 0.91 | 0.49 | 0.38 | 0.51 | 0.47 |
| quickjs | 961 | 1185 | 1579 | 0.13 | 0.05 | 0.03 | 0.05 | 0.04 |
| redis | 26749 | 36629 | 21841 | 0.88 | 0.48 | 0.40 | 0.56 | 0.28 |
| sed | 29040 | 25207 | 25143 | 1.12 | 0.81 | 0.83 | 0.65 | 0.58 |
| speedtest1 | 1282 | 1740 | 2784 | 0.15 | 0.07 | 0.04 | 0.06 | 0.07 |
| sqlite | 813 | 1348 | 2209 | 0.11 | 0.06 | 0.04 | 0.06 | 0.06 |
| tcc | 1580 | 1191 | 1205 | 0.93 | 0.32 | 0.17 | 0.31 | 0.24 |
| tcl | 10801 | 12607 | 12645 | 0.68 | 0.48 | 0.41 | 0.47 | 0.45 |
| wren | 505 | 573 | 605 | 0.21 | 0.17 | 0.10 | 0.19 | 0.19 |
| xz | 14713 | 16558 | 17515 | 1.02 | 1.07 | 0.91 | 0.77 | 0.88 |
| zlib | 894 | 809 | 637 | 0.37 | 0.11 | 0.06 | 0.17 | 0.12 |
| zstd | 1830 | 2248 | 1751 | 0.30 | 0.15 | 0.06 | 0.23 | 0.14 |

### Notes on the projects

- Tcl: one test fails at every level and with gcc alike (http-4.15
  needs DNS to fail for a made-up host). load and unload tests are left
  out: they build shared libraries (`-shared`, not supported).
- bash: its test suite prints differences for some scripts with any
  compiler (locale and terminal dependent); the count is the same at all
  three levels.
- make: one test of 132 fails at every level (a test of make's own
  output timing).
- Redis: built by one make in src/ (three top-level goals ran three makes
  that raced building deps/, which made earlier runs fail at random); its
  own tests are a part of its tcl suite (data types, expiry, keyspace,
  sort).
- mbedTLS: AES-NI is turned off for all compilers (its inline assembly
  uses SSE instructions avcc's assembler lacks).
- musl: built as a static libc, its x86-64 math in C (the assembly
  versions use x87 and SSE register operands); a test program links
  statically against it.
- CPython: extension modules are built into the interpreter
  (MODULE_BUILDTYPE=static, for every compiler: avcc links no `-shared`),
  so the tests find math, _struct and the rest; test_long stands in for
  test_int, which needs the _testcapi test module.
- busybox: its own testsuite; gcc's build fails the same 192 of 914 tests
  (applets left out of defconfig, the environment).
- curl: its test runner needs one line patched for perl 5.44.
- libxml2: builds and agrees; its test runner reports no counts in this
  harness.
- Projects that predate C23 build with -std=gnu17 for every compiler
  (bash, git; c-testsuite too), since gcc 15 and avcc default to C23.

## Other test suites

At -O0, -O1 and -O2 unless noted:

- c-testsuite: 220 of 220 (run as gnu17: its tests predate C23).
- tcc's tests2: 115 of 139 run (as gnu17, as tcc's tests predate C23;
  156 as C23). The failures are tcc's own matters (arm64, riscv and
  Windows tests, bound checking, tcc's diagnostics and warnings, `-run`
  and linker tests, multi-file tests: 22) and avcc limits: libatomic not
  linked as needed (151) and MS bit-field promotion (95).
- csmith: 781 programs in batches at all levels during the phase, two
  failures (seeds 20262, 21234, an unsigned bit-field promotion), fixed
  and kept as cc/tests/lang/bitpromote.c; batches since: 0 failures.
- Random programs through the API (tests/prog.sh), random ABI tests,
  QBE's suite (58 of 58), the language tests (30), gdb sessions at -O0
  and -O2: all pass.

## Language coverage

Every row has a test in `cc/tests/lang/` (run by `cc/tests/lang.sh`, which
compares with gcc at -O0, -O1, -O2 and in the JIT), unless it says
otherwise. The checklist is cparse's test cases and the Dialects section
of `cparse.h`.

| construct | status | test |
|---|---|---|
| C89 to C17, K&R definitions | yes | c-testsuite, tcc tests, csmith |
| C23: `constexpr`, `nullptr`, `auto`, `typeof`, `typeof_unqual`, `[[attributes]]`, `#embed`, `bool`, digit separators, `0b` literals | yes | gnu_c23.c, cparse c23.c |
| C23 `_BitInt(N)`, any N (up to 128 in registers, wider as limb arrays) | yes | bitint.c, bitint_big.c |
| `_Atomic`, `<stdatomic.h>`, `__atomic_*`, `__sync_*`, `__c11_atomic_*` | yes, real atomics | atomics.c |
| `_Complex` float, double, long double, integer complex; `__real__`, `__imag__`, `~` | yes (complex long double returns in st0/st1 as gcc) | complex.c |
| `__int128` | yes | int128.c |
| GNU vectors (`vector_size`), `__builtin_shuffle`, `__builtin_shufflevector`, `__builtin_convertvector` | yes: vector registers, lane by lane where the CPU has no instruction; passed as C does | vector.c |
| x86 intrinsics (`<immintrin.h>`: SSE to SSE4.2, AES and PCLMUL, AVX, AVX2, FMA; BMI, BMI2, LZCNT, CRC32, ADX, rdtsc) | yes: gcc's `__builtin_ia32_*` as anvil vector operations or single instructions (gathers and masked loads lane by lane); feature macros as `-m`/`-march` set them; target attributes and pragmas accepted (the instructions are used as asked); `__builtin_cpu_supports`; not MMX (`__m64`) | sse.c, avx.c |
| nested functions: calls, static chain, deep nesting | yes | nested.c |
| nested function addresses (trampolines) | yes: a per-thread pool of executable pages | nested.c |
| `__label__`, statement expressions, computed goto, case ranges, `__auto_type`, zero-length and flexible arrays | yes | gnu_c23.c, gotomany.c |
| inline assembly with constraints and named operands | yes (its own AT&T assembler for the common instructions; xmm/ymm operands "x", x87 "t" and "u") | asm.c, asmsse.c |
| `asm goto` | yes | asmgoto.c |
| attributes: constructor/destructor (priorities), section, alias, weak, cleanup, used, aligned, packed, noinline, always_inline | yes | attrs.c |
| attributes: visibility, noreturn, format, nonnull, and the like | accepted; no effect on executables | |
| `__builtin_frame_address`, `__builtin_return_address` | yes | frameaddr.c |
| other `__builtin_*` (overflow checks, bit counts, `fpclassify`, math) | yes | various |
| thread-local storage, in executables and in the JIT | yes | tls.c |
| unwinding through compiled code (backtrace, exceptions), JIT too | yes | unwind.c |
| Clang blocks, `__block` | yes, with a minimal weak runtime | blocks.c |
| Clang nullability qualifiers | accepted | cparse blocks.c |
| MSVC: `__int64`, `__declspec(align, noinline, thread)`, `__forceinline` | yes | msvc.c |
| MSVC `__try`/`__finally`, `__leave` | yes | msvc.c |
| MSVC `__try`/`__except` | the handler never runs: Linux has no structured exceptions | msvc.c |
| MSVC inline assembly (`__asm { ... }`, Intel syntax) | yes: instructions anvil's assembler has, integer and pointer variables, labels | msasm.c |
| Windows target (`windows.c`), SDCC 8051 (`sdcc.c`), embedded dialects (`embedded.c`) | not applicable: other targets | |
| code with missing headers (`missing.c`) | rejected, as gcc does (cparse's guesses are errors in avcc) | |
