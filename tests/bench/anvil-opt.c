// Optimizer repros from Core3's benchmarks (anvil 4ce3d78, avcc -O2).
#include <stdint.h>
// 1. n % 2 == 0 is a full signed remainder (sar/shr/add/sar/imul $2/sub)
//    and n / 2 recomputes it; gcc: test $1 and one sar. collatz: 2x gcc.
int64_t collatz(int64_t n) { int64_t s = 0; while (n != 1) { n = n % 2 == 0 ? n / 2 : 3 * n + 1; s++; } return s; }
// 2. checked subtract: the value and the flags are computed apart
//    (lea -1; mov; cmp $1; jo): one sub; jo would do.
int64_t dec(int64_t n) { int64_t r; if (__builtin_sub_overflow(n, 1, &r)) __builtin_trap(); return r; }
// 3. fib: 3.4x gcc -O2 (spills of n around the calls; no tail of the
//    second call folded).
int64_t fib(int64_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
