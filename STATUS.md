# Status: branch gaps (filling anvil's gaps)

Branch `gaps` from `opt-push` (9a51423), in the worktree work/gaps.
master is still `known-good`. Helpers work on branches `gaps-link`
(linker: copy relocations, as-needed, __dso_handle, -shared, static glibc)
and `gaps-corpus` (failing corpus projects), merged into `gaps` when done.
Tests run through work/gtmp/runall.sh (a snapshot of the tree, so edits
during a run do not spoil it).

## Journal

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

New goal (from Aaron): avcc 100x faster than gcc at each level, wall
clock, executables no slower. See the 100x section as it starts.

## Next

- Merge the helpers' branches as they finish; one clean corpus run;
  CORPUS.md tables.
- Register allocation with live-range splitting (large always_inline
  functions spill heavily: lz4 HC, luaV_execute) after the SIMD merge.
- Windows x64 target (wine is installed), WebAssembly (node is).
