// __builtin_{add,sub,mul}_overflow and the _p forms over mixed types
#include <stdio.h>
#include <limits.h>

static long long const v[] = {0, 1, -1, 2, 7, 127, -128, 255, 32767, -32768, 65535,
    INT_MAX, INT_MIN, UINT_MAX, 0x100000000LL, LLONG_MAX, LLONG_MIN, -2, 46341, 3037000500LL};
#define N (int)(sizeof v / sizeof v[0])

#define TRY(TA, TB, TR) do { \
    unsigned long h = 0; \
    for (int i = 0; i < N; i++) for (int j = 0; j < N; j++) { \
        TA a = (TA)v[i]; TB b = (TB)v[j]; TR r1 = 0, r2 = 0, r3 = 0; \
        int o1 = __builtin_add_overflow(a, b, &r1); \
        int o2 = __builtin_sub_overflow(a, b, &r2); \
        int o3 = __builtin_mul_overflow(a, b, &r3); \
        int p = __builtin_mul_overflow_p(a, b, (TR)0) + 2*__builtin_add_overflow_p(a, b, (TR)0); \
        h = h * 31 + (unsigned long)(o1 + 2*o2 + 4*o3 + 8*p); \
        h = h * 31 + (unsigned long)r1; h = h * 31 + (unsigned long)r2; h = h * 31 + (unsigned long)r3; \
        if (o3) { if (__builtin_mul_overflow(a, b, &r3)) h += 1; } /* as a branch */ \
    } \
    printf("%-34s %lx\n", #TA ", " #TB " -> " #TR, h); } while (0)

int main(void)
{
    TRY(int, int, int);
    TRY(unsigned, unsigned, unsigned);
    TRY(long, long, long);
    TRY(unsigned long, unsigned long, unsigned long);
    TRY(short, int, long);
    TRY(unsigned char, unsigned short, int);
    TRY(int, unsigned, int);
    TRY(long, int, unsigned);
    TRY(unsigned, unsigned, long);
    TRY(long long, long long, unsigned long long);
    TRY(signed char, signed char, signed char);
    TRY(int, int, short);
    TRY(unsigned long, long, long);
    return 0;
}
