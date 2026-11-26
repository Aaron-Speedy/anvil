// division and remainder by constants (multiplication by a magic number,
// shifts for powers of two) and pointer differences (exact divisions)
#include <stdio.h>
#include <stdint.h>
#define D(n, d) \
    static int32_t s32d##n(int32_t x) { return x / (d); } static int32_t s32r##n(int32_t x) { return x % (d); } \
    static uint32_t u32d##n(uint32_t x) { return x / (uint32_t)(d); } static uint32_t u32r##n(uint32_t x) { return x % (uint32_t)(d); } \
    static int64_t s64d##n(int64_t x) { return x / (d##LL); } static int64_t s64r##n(int64_t x) { return x % (d##LL); } \
    static uint64_t u64d##n(uint64_t x) { return x / (uint64_t)(d##LL); } static uint64_t u64r##n(uint64_t x) { return x % (uint64_t)(d##LL); }
D(a, 3) D(b, 7) D(c, 10) D(d, -7) D(e, 16) D(f, -16) D(g, 641) D(h, 1000000007) D(i, 2147483647) D(j, -3)
#define H(n) h = h * 31 + (uint32_t)s32d##n((int32_t)x) + 7 * (uint32_t)s32r##n((int32_t)x) + u32d##n((uint32_t)x) * 3 \
    + u32r##n((uint32_t)x) + (uint64_t)s64d##n(x) * 5 + (uint64_t)s64r##n(x) + u64d##n((uint64_t)x) + u64r##n((uint64_t)x) * 11;
struct s12 { int a, b, c; };
struct s16 { long a, b; };
struct s7 { char c[7]; };
int main(void)
{
    static const int64_t xs[] = {0, 1, 2, 9, 10, 15, 16, 17, 99, 100, 255, 1000, 12345, 65536, 0x7ffffffe,
                                 0x80000001u, 0xffffffffu, 0x123456789abcdefLL, 0x7fffffffffffffffLL};
    uint64_t h = 0;
    for (unsigned j = 0; j < sizeof xs / sizeof *xs; j++) {
        for (int s = -1; s <= 1; s += 2) {
            int64_t x = xs[j] * s;
            H(a) H(b) H(c) H(d) H(e) H(f) H(g) H(h) H(i) H(j)
        }
    }
    static struct s12 a12[40];
    static struct s16 a16[40];
    static struct s7 a7[40];
    volatile int k = 37, l = 3;
    printf("%llx %ld %ld %ld %ld\n", (unsigned long long)h, (long)(&a12[k] - &a12[l]), (long)(&a16[l] - &a16[k]),
           (long)(&a7[k] - &a7[l]), (long)(&a7[l] - &a7[k]));
    return 0;
}
