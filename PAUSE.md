# Paused: optimizer batch on branch opt-push

Paused at the user's request, 2026-11-25, during the end-of-batch checks.
Nothing is merged; master is tagged `known-good`. A bundle of every ref is
at ~/AI/anvil-backup-20261125-1429.bundle. Work trees, downloads and test
suites are in work/ (gitignored).

## What the batch added

All general, nothing keyed to one benchmark:

- Scalar replacement of stack slots, including unions and type punning.
- Small constant-size memcpy, memmove and memset become loads and stores.
- Exact live ranges inside blocks.
- Operand register hints.
- Spill weight per length, and loop depth counted per loop header.
- Loop rotation and jump-to-jump chasing.
- Jump threading on known values: constants, switch cases, equality
  branches.
- Load CSE and store forwarding in GVN; GVN canonicalizes constants and
  numbers widening copies.
- Load hoisting from loops that do not write the memory.
- Alias classes: av_loadc/av_storec. avcc applies C effective types at
  -O2, and -fno-strict-aliasing turns them off.
- Promotion of loop memory locations to registers.
- Inlining of static functions called once.
- lea for three-address add and sub.
- Loads folded into ALU operations and compares.
- Casts extend straight from the source.
- Frame pointer omission at -O2 without -g. RBP becomes allocatable, and
  CFA rows are emitted at stack adjustments.
- Caller-saved registers and xmm across calls, saved and loaded around
  them when cheaper than spilling.
- No al setup for calls to fixed-arity functions defined in the module.
- Inline ret in frameless leaves.

## Fixes found by the end-of-batch checks (all committed)

- A value that a call defines was saved and loaded around that call.
  This broke progen seeds 144 and 246; covered by lang/callsave.c.
- Scalar replacement now truncates a store's wider value. This broke
  csmith seeds 11, 61 and 298 with "av_bitcast i32/i16".
- Unsigned widening of i8/i16, and signed widening of u8/u16, now extends
  from the source's width, in code generation and in folding. This was an
  old bug, exposed by memset(p, 0xF0, n); it crashed zstd -19. Covered by
  lang/smallmem.c.

## Check state when paused

- Language tests: 33/33.
- Random programs (tests/prog.sh, 300 seeds): -O2 had 2 failures, both
  fixed; -O1 had 0.
- ABI tests: 0 failures at -O2 and -O1.
- csmith at -O2, seeds 1-300: 262 passed, 35 skipped, 3 failed. All 3 are
  fixed and pass now.
- csmith at -O1: stopped at seed 250 with no failure printed (the script
  prints failures as they happen). -O0 not run yet.
- Own tests and output against gcc -O2 pass for coremark, zlib, lua,
  speedtest1, lz4, bzip2, quickjs, lmdb and cjson. zstd passes 4/4 after
  the cast fix.
- pcre2: RunGrepTest's script-callout ordering failed in some runs and
  passed in the last two with the same build. It looks like a race between
  the parent's fflush and the child's echo, not a miscompile, but this is
  not confirmed.
- xz: 14/19 own tests, output differs from gcc. Not investigated yet;
  likely a real miscompile.

## Benchmarks: instructions, millions, avcc -O2 (known-good -> now)

Measured before the three fixes above.

| benchmark | known-good | now | gcc -O2 |
|---|---|---|---|
| CoreMark | 11767 | 8447 | 6564 |
| zlib | 5191 | 3694 | 2520 |
| Lua | 2427 | 2282 | 1652 |
| speedtest1 | 5303 | 4684 | 3369 |
| zstd | 1361 | 1090 | 688 |
| lz4 | 1360 | 881 | 462 |
| bzip2 | 2053 | 1656 | 1285 |

Held out, never used for tuning:

| program | known-good | now | gcc -O2 |
|---|---|---|---|
| QuickJS | 450354 | 348163 | 382950 |
| PCRE2 | 851 | 772 | 558 |
| xz | 4384 | 2512 | 1660 |
| LMDB | 30 | 28 | 25 |
| cJSON | 79 | 74 | 67 |

zstd's remaining gap is mostly gcc using zstd's SSE2 paths, which need x86
intrinsics avcc does not compile.

## Left before merging to master

1. Find and fix the xz miscompile: tests 14/19.
2. Settle pcre2 RunGrepTest (race, or miscompile?).
3. Finish csmith at -O1 and -O0, and rerun progen at -O2.
4. Run the full test suite (tests/run.sh with QBE, c-testsuite, tcc and
   csmith from work/suites) at each level.
5. Rerun the corpus for Lua, SQLite and zlib.
6. Run the seven benchmarks again against gcc -O2, then merge.
