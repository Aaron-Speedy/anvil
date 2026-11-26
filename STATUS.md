# Status: optimizer push on branch opt-push

Work in progress, not yet merged: master is tagged `known-good`. Backups
are the bundles ~/AI/anvil-backup-*.bundle. Work trees, downloads and test
suites are in work/ (gitignored).

## Where it is (2026-11-25, evening)

The optimizer work is done. Final validation is running: the full test
suite at each level, csmith, and the whole corpus. The branch is merged
into master only once these pass.

## Fixes made since the pause

- xz: jump threading copied blocks holding inline asm, whose operand
  records are shared between copies. lzma_decode broke.
- Threaded copies of calls now get their own argument slices.
- Casts are back to anvil's contract: a small type extends to 32 bits by
  its own signedness, and ucast decides 32 to 64. The memset lowering
  extends its byte as u8. The earlier "fix" had broken the random tests.
- pcre2: RunGrepTest passes 8/8 with the avcc build. The earlier failure
  does not reproduce.

## Added since the pause

- Division and remainder by constants use multiplication by a magic
  number, and shifts for powers of two.
- avcc compiles pointer differences as exact divisions.
- RDX is allocatable.

Tried and dropped, because they gave no gain: live-range splitting
around loops (as an IR pass, and driven by the allocator), and strength
reduction.

## Left

- Run the validation and merge.
- Update CORPUS.md tables with bench.sh.
