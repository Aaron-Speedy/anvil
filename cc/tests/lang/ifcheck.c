// If-conversion of an arm with overflow checks (Core3's collatz step):
// the checks still fault exactly when their arm is taken and overflows,
// never for the arm not taken (2^62 is even: 3 * 2^62 + 1 is not done).
// (Core3 ends a fault block in unreachable, as __builtin_unreachable does)
#include <stdio.h>
#include <stdint.h>
#include <setjmp.h>
static jmp_buf back;
static int faults;
__attribute__((noreturn, noinline)) static void fault(int site)
{
    faults += site;
    longjmp(back, 1);
}
__attribute__((noinline)) static int64_t step(int64_t n)
{
    if (n % 2 == 0) n = n / 2;
    else {
        int64_t t;
        if (__builtin_mul_overflow(3, n, &t)) { fault(1); __builtin_unreachable(); }
        if (__builtin_add_overflow(t, 1, &n)) { fault(10); __builtin_unreachable(); }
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
            if (__builtin_mul_overflow(n, 3, &t)) { fault(100); __builtin_unreachable(); }
            if (__builtin_add_overflow(t, 1, &n)) { fault(1000); __builtin_unreachable(); }
        }
        if (__builtin_add_overflow(s, 1, &s)) { fault(10000); __builtin_unreachable(); }
    }
    return s;
}
// the other arm checked, and 32-bit: the guards are on the false side
__attribute__((noinline)) static int32_t back32(int32_t n, int32_t k)
{
    int32_t r;
    if (n & 1) r = n >> 1;
    else if (__builtin_sub_overflow(n, k, &r)) { fault(100000); __builtin_unreachable(); }
    return r;
}
int main(void)
{
    int64_t in[] = {1, 2, 3, 27, (int64_t)1 << 62, INT64_MAX / 3, INT64_MAX / 3 + 2, INT64_MAX, INT64_MIN, -7};
    for (int i = 0; i < 10; i++) {
        if (!setjmp(back)) printf("step(%lld) = %lld\n", (long long)in[i], (long long)step(in[i]));
        else printf("step(%lld): fault\n", (long long)in[i]);
    }
    int64_t total = 0;
    for (int64_t n = 1; n < 30000; n++) total += steps(n);
    printf("steps: %lld\n", (long long)total);
    if (!setjmp(back)) printf("steps: %lld\n", (long long)steps(INT64_MAX / 3 + 2));
    else printf("steps: fault\n");
    int32_t k32[] = {0, 1, -5, INT32_MIN, INT32_MAX};
    for (int i = 0; i < 5; i++) {
        for (int32_t n = -3; n < 3; n++) {
            if (!setjmp(back)) printf("%d ", back32(n == -3 ? INT32_MIN : n, k32[i]));
            else printf("fault ");
        }
    }
    printf("\nfaults %d\n", faults);
    return 0;
}
