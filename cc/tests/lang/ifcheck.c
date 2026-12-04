// If-conversion of an arm with overflow checks (Core3's collatz step):
// the checks still fault exactly when their arm is taken and overflows,
// never for the arm not taken (2^62 is even: 3 * 2^62 + 1 is not done).
// (Core3 ends a fault block in unreachable, as __builtin_unreachable does)
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
__attribute__((noreturn, noinline)) static void fault(int site)
{
    printf("fault %d\n", site);
    exit(0);
}
#define FAULT(k) { fault(k); __builtin_unreachable(); }
__attribute__((noinline)) static int64_t step(int64_t n)
{
    if (n % 2 == 0) n = n / 2;
    else {
        int64_t t;
        if (__builtin_mul_overflow(3, n, &t)) FAULT(1)
        if (__builtin_add_overflow(t, 1, &n)) FAULT(2)
    }
    return n;
}
__attribute__((noinline)) static int64_t steps(int64_t n)
{
    int64_t s = 0;
    while (n != 1) {
        if (n % 2 == 0) n = n / 2;
        else {
            int64_t t;
            if (__builtin_mul_overflow(n, 3, &t)) FAULT(3)
            if (__builtin_add_overflow(t, 1, &n)) FAULT(4)
        }
        if (__builtin_add_overflow(s, 1, &s)) FAULT(5)
    }
    return s;
}
// the check on the false side, 32-bit; its block goes straight to the join
__attribute__((noinline)) static int32_t back32(int32_t n, int32_t k)
{
    int32_t r;
    if (n & 1) r = n >> 1;
    else if (__builtin_sub_overflow(n, k, &r)) FAULT(6)
    return r;
}
int main(void)
{
    int64_t in[] = {1, 2, 3, 27, (int64_t)1 << 62, INT64_MAX / 3, INT64_MAX / 3 + 2, INT64_MIN, -7};
    for (int i = 0; i < 9; i++) printf("step(%lld) = %lld\n", (long long)in[i], (long long)step(in[i]));
    int64_t total = 0;
    for (int64_t n = 1; n < 30000; n++) total += steps(n);
    printf("steps: %lld\n", (long long)total);
    // odd n: the subtraction (which would overflow) is not done
    int32_t n32[] = {INT32_MIN + 1, INT32_MAX, -3, 0, 6, INT32_MIN};
    for (int i = 0; i < 6; i++) printf("%d ", back32(n32[i], i == 5 ? -5 : 5));
    printf("\n");
    printf("%lld\n", (long long)step(INT64_MAX));   // odd: 3 * n overflows
    return 1;
}
