# Status: branch gaps (filling anvil's gaps)

Branch `gaps` from `opt-push` (9a51423), in the worktree work/gaps.
master is still `known-good`. Helpers work on branches `gaps-link`
(linker: copy relocations, as-needed, __dso_handle, -shared, static glibc)
and `gaps-corpus` (failing corpus projects), merged into `gaps` when done.
Tests run through work/gtmp/runall.sh (a snapshot of the tree, so edits
during a run do not spoil it).

## 1.0 checklist (from Aaron, 2026-12-02: "push towards a 1.0 release;
## among many things, support WASM")

Library agents' avcc bug reports come first; then this list. Tag v1.0.0
only when it is complete. No license until Aaron decides (Unlicense like
the other libraries is the question). The 100x speed push stays
deferred; no speed regressions (benchmarks recorded below).

Stabilize
- [x] WIP 55a830c: deep.sh passed (maint1: 600 prog seeds, 134 csmith)
      and run.sh passed on it; kept as one commit (splitting it would
      change hashes recorded in this file and the benchmarks)
- [x] merge gaps-corpus (19 commits: scalar-replacement fix 10e62ed and
      corpus harnesses) after its tests (84ddbdf)
- [ ] one clean corpus run (redis, libxml2 again first), CORPUS.md tables
- [x] merge gaps-simd (11 commits: vectors, SSE/AVX intrinsics) after
      its tests (081261e; rodata race fixed); avcc advertises SSE2 on
      x86-64 Linux (stb_image's SSE2 path)
- [ ] x86-64 Linux, AArch64 Linux, x86-64 Windows, JIT, ELF/PE linkers,
      threads: known gaps listed and closed or documented
WebAssembly (wasm32)
- [ ] module writer: types, imports, functions, memory, globals, data,
      exports, custom names; validated (node's WebAssembly.validate)
- [ ] structured control flow from any CFG (stackifier on the dominator
      tree, as LLVM/Cranelift do)
- [ ] linear-memory ABI (C's: wasm32 basic C ABI, shadow stack pointer
      global, by-value aggregates through memory)
- [ ] imports/exports in the API; WASI preview 1 entry (_start), avcc
      -target wasm32-wasi runs programs under node's WASI
- [ ] setjmp/longjmp through WASM exception handling (node has it)
- [ ] tests: progen/abigen vs clang --target=wasm32, language tests,
      corpus programs where feasible; anvil itself built as WASM
API 1.0
- [ ] review anvil.h names and consistency (the docs agent lists them)
- [x] ANVIL_VERSION_MAJOR/MINOR/PATCH, the compatibility promise (0.9.0,
      b14d00f; 1.0.0 at the tag)
- [x] no-libc core: ANVIL_BUILTIN_JMP or the host's ANVIL_JMPBUF/SETJMP/
      LONGJMP (Shokado's approach); same speed as libc setjmp (sqlite3.c)
Docs
- [ ] reference for every public function and type; README quick start;
      guide (IR, targets, JIT, linking, threads, hosted layer); CHANGELOG
Release engineering
- [ ] one runner over all targets (qemu, wine, node), sanitizers, the
      AFL++ API fuzzer plus allocation-failure injection; corpus results
      recorded; clean -Wall -Wextra -pedantic C99

Helpers (2026-12-02): gaps-wasm (the WebAssembly target), gaps-docs
(reference audit, README quick start, docs/guide.md, CHANGELOG.md),
gaps-rel (sanitizers, allocation-failure injection, fuzzing, pedantic
builds). Heavy runs go to panel-shop-1/2 (vigor is overloaded):
work/gtmp/px.sh HOST 'cmd' runs through the company-home hop (ssh -T,
quoted once, retried); suites live in ~/anvil-m there.

## Journal

### 2026-12-04 (optimizer for Core3's benchmarks, branch opt-core3)

Core3's run-speed table (core3 design/BENCH.md) puts three gaps on anvil:
collatz's n % 2 == 0 and n / 2, checked arithmetic done twice, fib.
The paused WIP d591fee was split into 988b77b (codegen: checked ops in
the optimizer's forms, signed pow2 div/rem, test/tst, lea) and d3c4a99
(algebra: rem by 2^k tested for zero is a mask, exact div after a branch
is a shift, rem shares a div's quotient, if-conversion again); then:
- 541261e, f1036ee: self tail recursion as a loop, with an accumulator
  for x op f(..) (+ * & | ^ on integers), before SSA, only when no frame
  object is in use (slots left, alloca, frame addresses, asm, setjmp).
- dfa865e: value numbering forwards a store's or load's value to a later
  load of the same root + offset past stores that cannot overlap.
- 7d4d55a: x86-64 float constants from .rodata (memory operands), neg
  by one xorps; 6199383 setcc into the result's register; 357f667
  checked x * 2 as add; f1833f7 blocks ending unreachable laid out last
  (failed checks jump forward); ab51dc0 loop heads 16-byte aligned.
- The suites found nothing wrong with the WIP itself (its run.sh and
  deep check matched d591fee's parent); tests that changed meaning:
  unwind.c (its recursion is now a loop: a volatile read keeps the
  frames), tailrec.c's depth (mingw -O0 and wasm32 clang -O0 stacks).

Core-customs, best of 7, ms (gcc -O2 in brackets). Core3's kernels.c by
avcc -O2, 64b848b -> ab51dc0: fib 11.1 -> 6.3..8.2 [3.3] (the same code
moves 6.3 to 8.2 with where the function lands), collatz 302.3 -> 136.3
[152.3], struct 14.9 -> 14.9 [14.9], strings 55.7 -> 56.9 [50.6],
listmap 46.2 -> 37..46 [32..38] (noisy run to run), floats 72.7 -> 72.8
[68.6], particles 37.8 -> 36.9 [27.5]. tests/bench repros: collatz 85.4
-> 37.6 [44.7], dec 173.8 -> 148.9 [124.2], fib(30) 4.24 -> 2.09 [1.31],
cloop 198.6 -> 149.9 [248.4], cthru 142.6 -> 82.4 [83.2].

Left: fib is still 2x gcc (gcc also inlines the recursion into itself
several levels; one level of anvil's inliner on the unoptimized body made
it slower, a TRE'd body would be needed); particles 1.3x (gcc keeps the
constants in registers, walks a pointer and adds x, y as one vector);
strings (gcc vectorizes the byte count); function placement noise.

Results at ab51dc0 (core-customs, tests/run.sh): lang 54/0, ASan lang
54/0, QBE 49 passed 1 skipped, c-testsuite 220/0, tcc tests2 115 passed 24
failed 8 skipped, csmith 28 passed 2 skipped, wasm32 350/0, disassembler
ok; driver 23/4 and aarch64/windows there fail for missing qemu, mingw
and stubs-32.h, as on 64b848b. Local (vigor): a64.sh 40/0, win.sh 40/0.
Deep check: prog.sh O2 400 seeds 0 failed, O1 200 seeds 0 failed, csmith
-O2 135 passed 0 failed 15 skipped. avcc -O2 compiling avcc.c, best of 7:
476 -> 489 ms (+2.7%).
### 2026-12-03 (avcc links wasm with av_link; Core3 fixes, branch wasm-avld)

- avcc's wasm32 path links through av_link (crt1-command.o, the objects,
  -l libs, libsetjmp, libc, clang_rt); -fuse-ld=wasm-ld or AVCC_WASMLD
  uses wasm-ld. av_linkopts.wasmkeepall turns the GC off. av_link reads
  tags, so setjmp links.
- Core3: a struct taken from an int is a diagnostic; __builtin_floor and
  friends are wasm instructions and __builtin_wasm_memory_size/grow keep
  their names (no recursion, no env imports).
- transparent_union (a10cc7d broke glibc's connect/accept): cparse
  fb58937 marks the type (CP_TF_TRANSPARENT); avcc passes an argument of
  the first member's type only for such unions. Tests: Core3's tu.c,
  ntu.c (rejected), lang/sockets.c.
- Results at d9f22ec with cparse fb58937: wasm.sh 345/0 with av_link and
  with wasm-ld (panel-shop-3); run.sh m23 (core-customs) only the usual
  aarch64/Windows tool failures; vigor win.sh 40/0, a64.sh 40/0, avcc
  driver 31/0; cparse tests/run.sh exit 0, same as main.
- The wasm.sh launcher used to start the av_link half before avcc was
  rebuilt, so early stages could run the previous binary; it now builds
  first.

### 2026-12-03 (wasm32 av_link leaves out unused code, branch wasm-gc)

av_link on wasm32 now leaves out unused code, as wasm-ld's --gc-sections
does.
- Roots: the entry, exports (EXPORTED; shared: the global functions of
  the module and objs), constructors, no-strip symbols, and retained or
  named segments.
- Everything else is kept only if a root reaches it through relocations.
  Unused functions, segments and imports are dropped, along with the
  type checks and undefined-symbol errors for code that is left out.
- Sizes:
  - hello (printf) on wasi-libc: 26167 bytes with 45 imports before,
    19622 bytes with 6 imports now (wasm-ld: 28962 bytes, 6 imports);
  - the qsort/malloc/string library in wasm.sh: 18127 to 14566 bytes, no
    imports, instantiated with {};
  - Core3's repro: 217 bytes either way (nothing in it is unused).
- wasi-libc's stdio needs poll_oneoff, because of its locks; wasm-ld
  needs it too.
- Results:
  - 7e73a36: wasm.sh 344/0 on panel-shop-3, run.sh m19 on core-customs.
  - The GC branch: wasm.sh 344/0, run.sh m20.
  - Both run.sh runs failed only the usual tests core-customs lacks the
    aarch64 and Windows tools for.

### 2026-12-03 (wasm32 av_link links objects, branch wasm-ld, for Core3)

av_link on wasm32 now links relocatable wasm objects and archives with
the module, as wasm-ld does. Before, any objs was an error.
- The module goes through av_wasmobj_ and is read back like any other
  object, so there is one linker.
- Supported: symbols, weak definitions, data, function table and globals
  merged, linker-made __wasm_call_ctors, archive members pulled in as
  needed.
- The linker defines __heap_base, __heap_end, __data_end, __global_base,
  __wasm_first_page_end, __stack_low/high and __start_/__stop_ for named
  sections, plus crt1's __memory_base/__table_base (0).
- Undefined weak functions are now null, with trap stubs, as with
  wasm-ld. Before, they were imports.
- Shared libraries always export _initialize.
- No gc-sections: unused archive members' imports stay (all of
  wasi-libc's WASI imports, for example).
- tests/wasmld.c is a wasm-ld on top of av_link. wasm.sh uses it for its
  object tests and as AVCC_WASMLD for each language test (L), for abigen
  at -O2, progen at -O1, and anvil as wasm.
- Results:
  - wasm.sh on panel-shop-3: 343 passed, 1 failed. The failure was
    setjmp's L variant, which needs tags (wasm-ld); it is now skipped.
  - run.sh m18 on core-customs: only the known cross-tool failures. Its
    wasm line ran an earlier snapshot; the fixes were then tested by the
    wasm.sh run above.

### 2026-12-02 (optimizer performance, branch gaps-perf, for Core3)

Core3 (proto/lang/NOTES.md, gaps #1 and #2) compiles straight to anvil
IR; two optimizer gaps made its struct and overflow-checked code slow.

- Scalar replacement through whole-aggregate copies (e21ebd4). A copy of
  an aggregate (av_copy and O_COPYMEM, aggregate av_load/av_store, and the
  copies inlining makes of aggregate arguments and results) to or from a
  slot whose address does not escape is done a piece at a time before
  promotion: each field (recursively, arrays by element), padding, unions,
  long doubles and long arrays in integer chunks no wider than the
  alignment; at most 16 pieces of a type up to 256 bytes; all loads before
  the stores. Then the slot has scalar accesses only and becomes SSA
  values. A group read and written as one float type but for integer
  constants stored (C's zeroing before initializers) is held as that
  float type (no bitcasts in loops). Calls not inlined still pass and
  return aggregates through memory (a parameter slot is not promoted).
- Overflow checks computed once (15f674a): an add, subtract or multiply
  of I32/I64 immediately followed by its check on the same operands
  (av_addo and friends; also an unsigned subtraction and its a < b) emits
  the operation with flags and the check emits nothing; the branch or
  setcc after reads those flags. x86-64: add/sub/imul (imul r, r/m, imm
  for constants; mul for unsigned), AArch64: adds/subs, mul with
  smulh/umulh compared, smull/umull for 32 bits (the result moved through
  a w register so its upper half is zero, as known bits assume).
- Comparison results (3c747a5): !c, c ^ 1, c != 1 and c ? 0 : 1 of a
  comparison become the opposite comparison (floats: eq/ne, ord/uno
  only); x & 0, x * 0, x | ~0 fold; commutative operations take their
  constant second (also after the last copy propagation, in av_ofold_);
  known bits fold c | k (k covering c's bits) and c > 0, c >= 1 on 0/1
  values; a branch on a constant made by the last passes becomes a jump.
  Core3's division check (b == 0) | ((b == -1) & (a == MIN)) with b = 2
  now disappears (was and $0, or $0, test, jne).

Measured on core-customs (Ryzen 5 5500U, shared, niced; pmu counters),
base 0752599 against 3c747a5:

| | base | gaps-perf | gcc -O2 |
|---|---|---|---|
| k/vec.c -O2 run (Mcyc / Mins) | 463 / 1060 | 60.3 / 180 | 60.2 / 80 |
| collatz with overflow builtins (Mcyc / Mins) | 1306 / 3649 | 1600 / 3344 | 877 / 1326 |

vec.c (Core3's 17x struct case) is now as fast as gcc -O2 (wall 130 ->
18 ms; gcc -O2 18 ms, gcc -O0 181 ms). The collatz cycles are layout
noise: across 8 paddings before main, base 1308-1552 and new 1283-2044
Mcyc; with the fault paths cold (as Core3 makes them) base 1265-1713 and
new 1218-1694, medians 1300 and 1265, instructions -8.5%. anvil does not
align loop heads; that and signed % 2, / 2 code are the rest of the gap.

Corpus run time, avcc -O2, instructions (millions; cycles noisy on the
shared machine): zlib 3302 -> 3302, lz4 692 -> 681, zstd 982 -> 946,
bzip2 1603 -> 1602, lua 2580 -> 2565, coremark 8400 -> 8400.

Tests (core-customs): tests/run.sh on e21ebd4 and on 3c747a5: every
section passes but aarch64, windows and the cross parts of the driver
tests, which need qemu, mingw and wine (not on that machine); deep check
on 3c747a5: prog.sh O2 5000+400 and O1 6000+200 0 failed, csmith -O2
3000+150: 134 passed, 0 failed. AArch64 locally (qemu, niced):
tests/a64.sh 1 6 passes; overflow, aggregate and comparison test
programs agree with x86-64 at -O0..2. sqlite3.o -O2 with 8 threads is
byte-identical to one thread.

### 2026-12-02 (maintenance for the library agents)

avcc is now the fast C compiler of the agents writing Galley, Platen and
Brayer; their bug reports come here. Installed avcc:
~/.local/bin/my_tools/avcc -> build/avcc (replace atomically: build to a
new file in build/, mv over; the previous one stays as build/avcc.prev).

Installed builds:
- 2026-12-03: d9f22ec (avcc 1.1): avcc links wasm with av_link, wasm
  GC and tags, Core3's builtin/struct fixes, transparent_union; tested
  as in the journal entry of the same day.
- 2026-12-03 10:28: 6eb59f5 (avcc 1.1): the 1.0 merges (gaps-perf,
  gaps-rel, gaps-wasm). run.sh (m10, core-customs) passed its x86-64
  Linux parts with the sanitizer and libFuzzer stages; on vigor win.sh
  40/0, a64.sh 40/0, avcc driver 27/0; on panel-shop-3 wasm.sh 280/0.
- 2026-12-02 16:16: 9200175 (avcc 1.1): Core3's fixes (atomic orders,
  -rdynamic, max_align_t in C99, av_hostlibs) and two UBSan findings;
  run.sh (m8, core-customs) passed its x86-64 Linux parts (no cross tools
  there; aarch64/Windows checked on vigor earlier).
- 2026-12-02 15:43: 0752599 (avcc 1.1): the SIMD and docs merges
  (__builtin_cpu_init/cpu_supports, Core3's cpu.c).
- 2026-12-02: df4430d (avcc 1.1), after run.sh (maint4) and deep.sh
  (maint1) passed; build/avcc.prev is the Nov 27 opt-push build (1.0).

- File-scope asm: a failure to assemble (a missing .incbin) now fails the
  compile (exit 1, no object); was exit 0 with the object written.
  AArch64 assembles it with clang (AVCC_A64CC) and merges -c objects with
  ld.lld -r; Windows with mingw-w64's gcc (AVCC_WINCC) and its ld -r
  (COFF). .s/.S sources and -r work on both cross targets too.
- __builtin_setjmp/__builtin_longjmp (GCC's five-word buffer: frame
  pointer, resume address, stack pointer) on x86-64 and Windows; not on
  AArch64 (no inline asm there; __has_builtin says 0). Functions calling
  setjmp of any kind now access memory volatile, so locals changed after
  the setjmp read back as gcc gives them.
- __has_builtin answers for avcc (cparse's new cp_config.hasbuiltin hook,
  cparse commit on main): __builtin_ia32_* (but pause), stack_save,
  shufflevector, typed overflow builtins and the like are now 0.
  cc/tests/driver.sh checks every name builtin() tests for.
- New builtins: isgreater and the other math.h comparisons, isnormal,
  iseqsig, signbitl, infl, huge_vall, clrsb, object_size (unknown sizes),
  assume, launder, extract_return_addr, choose_expr with a non-constant
  chosen operand (mingw's math.h). Bit builtins with an l suffix are 32
  bits on Windows.
- Inline assembler: jmp/call *%reg were encoded as jmp *0 (wrong code,
  silently); call 1f and lea 1f(%rip) to local labels added.
- __AVCC__ (1) and __AVCC_MINOR__ (1) predefined; --version says 1.1.
- -g: a record first reached through a typedef'd pointer it contains
  (typedef struct N *P; struct N { P next; }) failed in av_dt_field;
  the record is now made before the pointer. Debug record names are the
  tag alone (gdb printed "struct struct N"); anonymous ones have none.
- SIMD: avcc implements no intrinsics, and now advertises none on any
  target (AArch64 had __ARM_NEON from clang; x86 already had no __SSE__,
  and __has_builtin of __builtin_ia32_* is now 0). Code that uses
  intrinsics anyway (stb_image on x86-64 and AArch64 always does) gets
  one error that names the way out (STBI_NO_SIMD), not one per intrinsic.
  Intrinsics proper are the unmerged gaps-simd branch's work.
- 1.0 work: merged gaps-corpus (corpus fixes incl. the Redis -O2
  scalar-replacement miscompile 10e62ed; cparse avcc-fixes merged into
  cparse main 4cef205) and gaps-simd (vectors, SSE/AVX intrinsics: avcc
  advertises __SSE2__ on x86-64 Linux again, stb_image's SSE2 path
  compiles; Windows and AArch64 still none). The merge found a race:
  threaded code generation (0b6add4) wrote vector constants into a
  shared .rodata copy, unaligned and partly lost (lang/vector.c crashed).
  Each worker now keeps its constants and av_cgall_ moves them in
  function order: output byte-identical to one thread again.
- cparse warnings that avcc makes fatal (member access on an incomplete
  type, unknown type name, ...) print as error:, not warning:.
- Known interop caveat (unchanged): avcc compiles with -mno-sse, so
  headers that pick an alignment from __SSE__ (incbin.h: 16 with SSE, 8
  without) align data less than gcc's units expect. A gcc unit using
  data an avcc unit defined may assume 16-byte alignment it does not get
  (work/incbin-test/mix.c). incbin.h has no override (and -D__SSE__
  would send other headers to intrinsics avcc lacks): build the units
  that define and use such data with one compiler.

### 2026-11-30

- Thread safety: no mutable globals written while compiling (the bisect
  counter is per module; libgcc_s opened once; RTLD_DEFAULT). Checked by
  tests/api.c under TSan, six threads compiling and JITting at once.
- JIT: extern thread-locals of the host (static TLS) work; were silently
  wrong.
- av_symflags: replaces (documented), unknown bits are an error.
- Parameter move list overflow (6 + 8 + chain registers) fixed.
- New operations: overflow-checked add/sub/mul (jo/jc, fused with the
  branch), sqrt, fabs, floor, ceil, trunc, round, rint, copysign, fma,
  min/max (float: libm's semantics, signed zeros too), integer
  min/max as selects. av_cpu/av_hostcpu select instructions (SSE4.1,
  popcnt, lzcnt, FMA, ...); without them libm calls or bit sums.
- av_cold and layout of cold code last; avcc uses __builtin_expect and
  noreturn/cold callees. Branches on x == 0 fold (!x, !!x).
- tests/run.sh: language tests run; c-testsuite failures now fail the run
  (they printed "ok" before); tcc passes must reach TCCPASS (107).

- JIT debug info registered with gdb (JIT interface); gdb tests run the
  JIT too. avcc -march/-m flags set av_cpu.
- Speed (instructions, avcc -O2, against the start of the branch):
  zlib 3679 -> 3308, lz4 868 -> 793, zstd 1087 -> 972, bzip2 1648 ->
  1571, lua 2224 -> 2162, coremark 8452 -> 8383. Changes: short values
  never spilled, dead results skipped, load CSE across joins, jumps to
  jumps, cmp+cmov fusion, RDX for its parameter, always_inline limits,
  tail duplication of dispatch blocks (shared jump tables), aggregate
  inlining, symbol-based indexed addressing, load+extend and float load
  folding. sqlite3.c -O2 compile: 9234 -> ~9260 M instructions.
- Merged gaps-link (copy relocations, JUMP_SLOT, .hash, GOTPCRELX
  relaxation, as-needed, __dso_handle, -shared/av_pic, static glibc).
- DWARF location lists for optimized variables; MSVC __asm in avcc.
- Helpers running: gaps-corpus (corpus failures), gaps-simd (vectors,
  intrinsics, SSE/x87 asm operands), gaps-a64 (AArch64 target),
  gaps-dis (disassembler, avcc -S).

- Live-range splitting around innermost loops under register pressure
  (lz4 -12%); merged gaps-a64 (AArch64 target: objects, static
  executables, avcc -target aarch64-linux-gnu, tests/a64.sh under qemu).
- Helpers running: gaps-corpus, gaps-simd, gaps-dis, gaps-win (Windows
  x64: Win64 ABI, COFF/PE, wine with a private headless prefix).
- Lesson: never rebuild a binary a running test uses (two false csmith
  alarms came from that); work/gtmp/deep.sh validates on a snapshot.

### Compile time (sqlite3.c, user instructions / cycles, millions)

| build | -O0 | -O1 | -O2 |
|---|---|---|---|
| known-good (master) | 3099 / 2057 | 4942 / 3124 | 6974 / 4068 |
| opt-push (start of gaps) | | | 9274 |
| gaps before splitting (ffb5b29) | | | 9408 |
| gaps with loop splitting (26b571c) | | | 10667 |
| gaps + linear inlineonly (avcc) | 3074 / 1672 | 5379 / 3073 | 10471 / 5522 |

The previous owner's optimizer push added +33% at -O2; this branch's
splitting +13% (an extra liveness pass in functions with loops). avcc's
C99 inline check was quadratic (7% of -O2 samples), now linear. Splitting
only where allocation spilled cost more (+5%: sqlite spills a lot), so it
stays. Now 1.50x known-good in instructions, 1.36x in cycles.

| gaps 0b6add4 (threads, SCCP, recfg, liveness) | | | 8302 |
| gaps WIP (list liveness, worklist known-bits, memcpy) | 2794 / 2384 | | 6406 / 6292 |
| gaps 0752599 (core-customs, sqlite 3.49.1, AVCC_THREADS=1) | 2863 / 2361 | | 7328 / 6042 |
| gaps-perf 3c747a5 (same machine; cycles at lower load) | 2864 / 1613 | | 7364 / 4227 |

gaps-perf: -O2 +0.5% instructions (splitting aggregate copies, more
promotion); -O0 unchanged. The cycle columns of these two rows are not
comparable (the machine's load fell between the runs).

The -O2 compile is now below known-good in instructions (6406 vs 6974).
All -O2 outputs above are byte-identical to the previous build's
(cmp of sqlite3.o).

### 100x project (paused 2026-11-30)

Deferred (Aaron, 2026-12-01): the current compile speed is fine for now;
the 100x push is set aside to try later. Resume with the parallel front
end (parse and build IR per function on all threads) on a quiet machine.

Goal (from Aaron): avcc 100x faster than gcc at each level, wall clock,
cold, 8 threads, no disk caching and no compile servers; executables no
slower. gcc on sqlite3.c -c: -O0 7.8 s, -O1 32 s, -O2 64 s, so targets
are 78, 320 and 640 ms.

Measured (sqlite3.c -c, best of 3, 8 threads, machine at load 7-14 from
other runs, so noisy): -O0 1.2 s, -O1 1.8 s, -O2 2.9 s before the last
WIP changes; an earlier run at load 7 gave -O2 parse 526 ms, IR 431 ms,
optimize 781 ms, codegen 422 ms. That is about 6.5x, 18x and 22x gcc.
No milestone (30x or 100x) is reached at any level. 100x is not in
reach with this design: the serial front end (parse about 0.5 s, IR
building about 0.45 s) alone is above the -O0 and -O1 targets, and the
optimizer's critical path is sqlite3VdbeExec (about 300 ms optimize, 300
ms codegen on one thread).

Done: parallel optimizer and codegen (0b6add4, byte-identical output),
SCCP/recfg/liveness scalability, and in the WIP commit: liveness as
per-block lists (VdbeExec liveness 51 to 8 ms), known-bits as a worklist
(-11% instructions), hosted av_cpy_/av_zero_ through memcpy/memset (-14%).

The WIP commit is not validated by tests/run.sh or deep.sh yet (t20 and
s6 were stopped). Before building on it: run work/gtmp/runall.sh and
deep.sh on it, then reword it into one commit per change.

av_join (move one module into another, for building IR on threads) is
written but not in the tree: work/gtmp/livejoin.patch (it also holds the
list liveness hunk). It renames av_string symbols only; local .L statics
from avcc (.Lc, .Lfn) would collide and need renaming too.

## Next

- The WIP commit 55a830c is validated (run.sh maint4, deep.sh maint1);
  it stays one commit: splitting it would rewrite seven later commits
  whose hashes are recorded (the installed avcc is df4430d). Its three
  changes: liveness as per-block lists, known-bits as a worklist, hosted
  av_cpy_/av_zero_ through memcpy/memset.
- Parallel IR building in avcc: one av_module per thread joined by
  av_join in function order; needs avcc's ~54 globals per thread
  (__thread) and thread-safe cparse queries (cparse-fast helper's branch
  `fast`, paused). Deterministic diagnostics order.
- Front end: cparse-fast branch (lexer, allocation, type queries).
- Optimizer critical path: split huge functions' passes (sqlite3VdbeExec,
  yy_reduce); remaining hot spots are regalloc, ognn, ossa, ocopies.
- Helpers paused: gaps-corpus (found and fixed a scalar-replacement
  miscompile, 10e62ed; final corpus run stopped), gaps-simd, cparse
  fast. gaps-win and gaps-dis are merged. Merge corpus and simd after
  their test runs; then one clean corpus run and CORPUS.md tables.
- Merge the helpers' branches as they finish; one clean corpus run;
  CORPUS.md tables.
- Register allocation with live-range splitting (large always_inline
  functions spill heavily: lz4 HC, luaV_execute) after the SIMD merge.
- Windows x64 target (wine is installed), WebAssembly (node is).

### cparse-fast helper (paused)

Branch `fast` in work/cparse-fast: 38d830f lexer (sqlite3.c cparse
1338M to 817M instructions) and 59558d7 on-demand preprocessor (arena
478 to 356 MB) passed all tests; ea5dba1 interned names is WIP (about
780M instructions, fingerprints match, tests not run). cp_parse about
350 ms loaded. Next: snaptest.sh/avtest.sh in work/gtmp/cpf/tools on
ea5dba1; cp_hostconfig runs cc twice (30-50 ms); then thread safety
of tree queries for avcc. Untracked corpus/src symlink: do not commit.

## Branch gaps-corpus (merged into gaps 2026-12-02)

Corpus work: every project builds and agrees with gcc at -O0/-O1/-O2.
Full corpus run (merged gaps, binary before 10e62ed) is in
work/gtmp/corpus/final/ (summary: work/gtmp/corpus/sum1.txt); all
projects pass except Redis -O2 (623/633, fixed by 10e62ed, verified by
hand: 1079/1079) and libxml2 (old check, 0/0; new check 7/7 by hand).

avcc needs cparse branch avcc-fixes (worktree work/cparse-avcc-fixes:
a42b2ad, d2d24f5, 7530bec, 2b79187) for builtin types, statement scopes
and typeof_unqual; build with -DAVCC_CPARSE='"path/cparse.h"', tests with
CPARSE_H=path.

cparse avcc-fixes is merged into cparse main (4cef205), so the default
../cparse has them. Next: rerun redis and libxml2, then one clean full
run for CORPUS.md.
