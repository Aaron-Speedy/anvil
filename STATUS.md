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

## Next

- A6: GDB JIT interface (debug info for JIT code).
- avcc: -march/-m flags to av_cpu.
- B: SIMD codegen and x86 intrinsics; DWARF location lists; inline asm
  x87/SSE operands, MSVC __asm.
- D: speed. Seen so far: redundant reload/spill between consecutive
  calls in cold paths; eq(cmp, 0) in value context; imul by constant
  from memory.
