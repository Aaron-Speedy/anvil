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
tested, compared and timed. The Projects tables are the 1.0 run
(2026-12-03, avcc from gaps at 3bdc760; grep again at 0263055 after the
fix it needed): times are wall clock on a shared machine (a Ryzen 5
5500U, 12 threads, two make jobs, niced, with other work running), best
of three: differences under about 15% are noise. The Speed section is
from the optimizer phase before it and uses instruction counts from the
CPU's counters, which are steadier.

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
| bash | ok/ok/ok | 83 scripts, 120 diff lines | 83 scripts, 120 diff lines | 83 scripts, 120 diff lines | yes/yes/yes | - |
| busybox | ok/ok/ok | 722/914 | 722/914 | 722/914 | yes/yes/yes | - |
| bzip2 | ok/ok/ok | 6/6 | 6/6 | 6/6 | yes/yes/yes | - |
| chibicc | ok/ok/ok | 41/41 | 41/41 | 41/41 | yes/yes/yes | - |
| cjson | ok/ok/ok | 21/21 | 21/21 | 21/21 | yes/yes/yes | - |
| coremark | ok/ok/ok | 1/1 | 1/1 | 1/1 | yes/yes/yes | yes/yes/yes |
| cpython | ok/ok/ok | 15/15 | 15/15 | 15/15 | yes/yes/yes | - |
| curl | ok/ok/ok | 20/20 | 20/20 | 20/20 | yes/yes/yes | - |
| gawk | ok/ok/ok | ok | ok | ok | yes/yes/yes | - |
| git | ok/ok/ok | 8/8 | 8/8 | 8/8 | yes/yes/yes | - |
| grep | ok/ok/ok | 109/109 | 109/109 | 109/109 | yes/yes/yes | - |
| libpng | ok/ok/ok | 32/32 | 32/32 | 32/32 | yes/yes/yes | - |
| libxml2 | ok/ok/ok | 7/7 | 7/7 | 7/7 | yes/yes/yes | - |
| lmdb | ok/ok/ok | 5/5 | 5/5 | 5/5 | yes/yes/yes | - |
| lua | ok/ok/ok | 1/1 | 1/1 | 1/1 | yes/yes/yes | yes/yes/yes |
| lz4 | ok/ok/ok | 3/3 | 3/3 | 3/3 | yes/yes/yes | - |
| make | ok/ok/ok | 133/134 | 133/134 | 133/134 | yes/yes/yes | - |
| mbedtls | ok/ok/ok | 8/8 | 8/8 | 8/8 | yes/yes/yes | - |
| mruby | FAIL/FAIL/FAIL | - | - | - | // | - |
| musl | ok/ok/ok | 1/1 | 1/1 | 1/1 | yes/yes/yes | - |
| pcre2 | ok/ok/ok | 3/3 | 3/3 | 3/3 | yes/yes/yes | - |
| quickjs | ok/ok/ok | 9/9 | 9/9 | 9/9 | yes/yes/yes | - |
| redis | ok/ok/ok | 0/0 | 0/0 | 0/0 | yes/yes/yes | - |
| sed | ok/ok/ok | 58/58 | 58/58 | 58/58 | yes/yes/yes | - |
| speedtest1 | ok/ok/ok | 1/1 | 1/1 | 1/1 | yes/yes/yes | - |
| sqlite | ok/ok/ok | 1/1 | 1/1 | 1/1 | yes/yes/yes | yes/yes/yes |
| tcc | ok/ok/ok | 137/137 | 137/137 | 137/137 | yes/yes/yes | - |
| tcl | ok/ok/ok | 47031/47032 | 47031/47032 | 47031/47032 | yes/yes/yes | - |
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
| bash | 5937 | 4895 | 4626 | 1.04 | 1.23 | 1.29 | 1.31 | 1.25 | 0.95 |
| busybox | 2033 | 1712 | 1740 | 0.99 | 1.10 | 1.12 | 1.15 | 1.15 | 1.02 |
| bzip2 | 318 | 260 | 265 | 0.61 | 1.27 | 1.37 | 1.30 | 1.26 | 1.02 |
| chibicc | 1078 | 1018 | 993 | 1.01 | 1.06 | 1.05 | 1.02 | 1.11 | 0.98 |
| cjson | 49 | 49 | 52 | 0.82 | 0.84 | 0.91 | 0.83 | 0.88 | 1.06 |
| coremark | 1716 | 853 | 870 | 0.67 | 1.00 | 1.26 | 1.15 | 1.44 | 1.02 |
| cpython | 566 | 306 | 312 | 0.99 | 1.21 | 1.43 | 1.26 | 1.26 | 1.02 |
| curl | 42 | 41 | 41 | 1.02 | 1.05 | 0.82 | 1.05 | 1.02 | 1.00 |
| gawk | 1853 | 1737 | 1556 | 0.68 | 1.67 | 1.58 | 1.44 | 1.32 | 0.90 |
| git | 7043 | 6935 | 6861 | 1.02 | 1.00 | 1.00 | 0.98 | 0.97 | 0.99 |
| grep | 51 | 47 | 47 | 0.91 | 0.92 | 1.07 | 1.00 | 1.07 | 1.00 |
| libpng | 1094 | 1045 | 1019 | 0.90 | 1.07 | 1.08 | 1.08 | 1.07 | 0.98 |
| libxml2 | 87 | 76 | 80 | 0.94 | 1.03 | 1.14 | 1.04 | 1.18 | 1.05 |
| lmdb | 801 | 812 | 833 | 0.98 | 1.00 | 1.01 | 0.98 | 1.08 | 1.03 |
| lua | 545 | 485 | 504 | 0.88 | 1.13 | 1.18 | 1.16 | 1.28 | 1.04 |
| lz4 | 293 | 143 | 127 | 0.99 | 1.19 | 1.08 | 1.15 | 1.09 | 0.89 |
| make | 1748 | 1732 | 1564 | 0.93 | 0.96 | 0.88 | 0.98 | 0.89 | 0.90 |
| mbedtls | 101342 | 101366 | 100892 | 0.99 | 1.01 | 0.99 | 1.01 | 1.00 | 1.00 |
| mruby | - | - | - | - | - | - | - | - | - |
| musl | 136 | 156 | 120 | 0.94 | 1.34 | 1.03 | 1.43 | 1.01 | 0.77 |
| pcre2 | 153 | 142 | 166 | 0.72 | 0.87 | 1.22 | 1.16 | 1.42 | 1.17 |
| quickjs | 113032 | 114943 | 114219 | 0.97 | 0.95 | 0.96 | 1.04 | 0.98 | 0.99 |
| redis | 4754 | 4743 | 4693 | 1.00 | 1.01 | 1.01 | 1.01 | 0.99 | 0.99 |
| sed | 1175 | 1124 | 1101 | 1.01 | 1.05 | 1.04 | 1.06 | 1.05 | 0.98 |
| speedtest1 | 776 | 587 | 589 | 0.59 | 1.10 | 1.28 | 1.20 | 1.16 | 1.00 |
| sqlite | 418 | 347 | 329 | 0.54 | 1.18 | 1.42 | 1.34 | 1.20 | 0.95 |
| tcc | 270 | 236 | 230 | 0.85 | 1.11 | 1.22 | 1.18 | 1.19 | 0.97 |
| tcl | 228 | 194 | 193 | 0.62 | 1.16 | 1.28 | 1.15 | 1.20 | 0.99 |
| wren | 1458 | 996 | 857 | 1.05 | 1.20 | 1.23 | 1.48 | 1.28 | 0.86 |
| xz | 611 | 410 | 394 | 0.88 | 1.11 | 1.13 | 1.15 | 1.10 | 0.96 |
| zlib | 738 | 554 | 547 | 0.75 | 1.12 | 1.11 | 1.09 | 1.12 | 0.99 |
| zstd | 520 | 249 | 241 | 1.29 | 1.95 | 1.77 | 1.90 | 1.77 | 0.97 |

### Compile time

Milliseconds to build the project (configure included where it has
one), then avcc's time divided by gcc's and clang's at the same level.

| project | avcc O0 | O1 | O2 | vs gcc O0 | vs gcc O1 | vs gcc O2 | vs clang O1 | vs clang O2 |
|---|---|---|---|---|---|---|---|---|
| bash | 26484 | 26193 | 27003 | 0.97 | 0.80 | 0.67 | 0.61 | 0.64 |
| busybox | 32803 | 32598 | 32975 | 0.97 | 0.79 | 0.67 | 0.68 | 0.62 |
| bzip2 | 205 | 217 | 228 | 0.57 | 0.24 | 0.12 | 0.24 | 0.15 |
| chibicc | 223 | 228 | 244 | 0.48 | 0.22 | 0.14 | 0.22 | 0.21 |
| cjson | 2282 | 2521 | 2761 | 0.29 | 0.15 | 0.09 | 0.14 | 0.14 |
| coremark | 67 | 81 | 82 | 0.30 | 0.22 | 0.13 | 0.17 | 0.14 |
| cpython | 52836 | 48485 | 47113 | 0.78 | 0.57 | 0.40 | 0.51 | 0.47 |
| curl | 30606 | 30701 | 31011 | 0.96 | 0.89 | 0.81 | 0.71 | 0.66 |
| gawk | 8723 | 8708 | 8714 | 0.86 | 0.62 | 0.49 | 0.50 | 0.49 |
| git | 19954 | 20716 | 21670 | 0.70 | 0.44 | 0.31 | 0.39 | 0.38 |
| grep | 27639 | 27820 | 27271 | 1.02 | 0.99 | 0.91 | 0.76 | 0.73 |
| libpng | 5075 | 4918 | 4862 | 0.90 | 0.66 | 0.43 | 0.54 | 0.48 |
| libxml2 | 6061 | 6207 | 6065 | 0.67 | 0.42 | 0.27 | 0.40 | 0.38 |
| lmdb | 214 | 230 | 235 | 0.40 | 0.17 | 0.10 | 0.19 | 0.17 |
| lua | 551 | 672 | 703 | 0.22 | 0.14 | 0.08 | 0.13 | 0.13 |
| lz4 | 370 | 481 | 548 | 0.25 | 0.15 | 0.09 | 0.19 | 0.16 |
| make | 8757 | 8222 | 8130 | 1.07 | 0.87 | 0.75 | 0.60 | 0.60 |
| mbedtls | 7113 | 7142 | 7393 | 0.74 | 0.49 | 0.36 | 0.50 | 0.47 |
| mruby | 5 | 5 | 2 | 1.67 | 1.67 | 1.00 | 2.50 | 1.00 |
| musl | 19227 | 20014 | 19597 | 1.33 | 1.18 | 0.98 | 0.81 | 0.77 |
| pcre2 | 5664 | 5560 | 5570 | 0.96 | 0.65 | 0.43 | 0.60 | 0.56 |
| quickjs | 431 | 681 | 804 | 0.14 | 0.06 | 0.03 | 0.06 | 0.06 |
| redis | 8236 | 8748 | 9080 | 0.71 | 0.45 | 0.32 | 0.48 | 0.46 |
| sed | 24595 | 24638 | 25048 | 0.97 | 0.97 | 0.95 | 0.72 | 0.73 |
| speedtest1 | 458 | 606 | 885 | 0.12 | 0.05 | 0.03 | 0.04 | 0.05 |
| sqlite | 541 | 826 | 1104 | 0.11 | 0.06 | 0.03 | 0.05 | 0.05 |
| tcc | 868 | 869 | 903 | 0.66 | 0.32 | 0.18 | 0.29 | 0.26 |
| tcl | 11384 | 11393 | 11391 | 0.87 | 0.58 | 0.41 | 0.53 | 0.50 |
| wren | 375 | 421 | 451 | 0.28 | 0.19 | 0.13 | 0.18 | 0.17 |
| xz | 13421 | 13400 | 13366 | 1.01 | 0.89 | 0.83 | 0.75 | 0.73 |
| zlib | 439 | 525 | 542 | 0.27 | 0.18 | 0.11 | 0.17 | 0.15 |
| zstd | 1628 | 1799 | 1983 | 0.40 | 0.21 | 0.13 | 0.24 | 0.21 |

### Notes on the projects

- mruby: not built in the 1.0 run by any compiler (the test machine has
  no rake); it built and agreed at every level in the run before.
- grep: the 1.0 run found glibc's `error.h` wrappers (`__builtin_va_arg_pack`,
  inline-only) refused at every level; avcc now leaves such wrappers to
  the external function, and grep builds, passes and agrees again.

- Tcl: one test fails at every level and with gcc alike (http-4.15
  needs DNS to fail for a made-up host). load and unload tests are left
  out: they build shared libraries (`-shared`, not supported).
- bash: its test suite prints differences for some scripts with any
  compiler (locale and terminal dependent); the count is the same at all
  three levels.
- make: one test of 134 fails at every level (a test of make's own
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
