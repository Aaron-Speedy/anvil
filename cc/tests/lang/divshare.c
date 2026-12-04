// Division and remainder rewrites: x % 2^k tested only for zero is a mask;
// x / 2^k where a branch showed x a multiple of 2^k is a shift; x % c next
// to x / c shares the quotient; signed powers of two by shifts and masks.
// Core3's collatz, checked decrement and fib kernels (bench/anvil-opt.c).
#include <stdio.h>
#include <stdint.h>
#include <limits.h>

int64_t collatz(int64_t n) { int64_t s = 0; while (n != 1) { n = n % 2 == 0 ? n / 2 : 3 * n + 1; s++; } return s; }
int64_t dec(int64_t n) { int64_t r; if (__builtin_sub_overflow(n, 1, &r)) return -999; return r; }
int64_t fib(int64_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

#define Z(T, name, c) \
    static int name##_z(T x) { return x % (c) == 0; } \
    static int name##_nz(T x) { if (x % (c)) return 3; return 4; } \
    static T name##_ex(T x) { if (x % (c) == 0) return x / (c); return -1; } \
    static T name##_ex2(T x) { if ((x & ((c) - 1)) == 0) return x / (c); return x / (c) + 100; } \
    static T name##_wrong(T x) { if (x % (c)) return x / (c); return 7; } \
    static T name##_half(T x) { if (x % 2 == 0) return x / (c); return 9; } \
    static T name##_qr(T x) { T q = x / (c), r = x % (c); return q * 1000 + r; } \
    static T name##_rq(T x) { T r = x % (c), q = x / (c); return q * 1000 + r; } \
    static T name##_dom(T x, int f) { T q = x / (c); if (f) return x % (c); return q; } \
    static T name##_nodom(T x, int f) { if (f) return x / (c); return x % (c); } \
    static T name##_ret(T x) { if (x % (c) == 0) return x; return x % (c); }
#define ZS(T, p) Z(T, p##2, 2) Z(T, p##4, 4) Z(T, p##m8, -8) Z(T, p##3, 3) Z(T, p##m7, -7) Z(T, p##1k, 1024) Z(T, p##big, (T)1 << (sizeof(T) * 8 - 2)) Z(T, p##10, 10)
#define ZU(T, p) Z(T, p##2, 2) Z(T, p##4, 4) Z(T, p##3, 3) Z(T, p##10, 10) Z(T, p##big, (T)1 << (sizeof(T) * 8 - 1)) Z(T, p##7, 7)
ZS(int32_t, i) ZS(int64_t, l) ZU(uint32_t, u) ZU(uint64_t, ul)

#define R(T, name) do { h = h * 31 + (uint64_t)name##_z(x); h = h * 31 + (uint64_t)name##_nz(x); \
    h = h * 31 + (uint64_t)name##_ex(x); h = h * 31 + (uint64_t)name##_ex2(x); h = h * 31 + (uint64_t)name##_wrong(x); \
    h = h * 31 + (uint64_t)name##_half(x); h = h * 31 + (uint64_t)name##_qr(x); h = h * 31 + (uint64_t)name##_rq(x); \
    h = h * 31 + (uint64_t)name##_dom(x, 0) + 3 * (uint64_t)name##_dom(x, 1); \
    h = h * 31 + (uint64_t)name##_nodom(x, 0) + 5 * (uint64_t)name##_nodom(x, 1); h = h * 31 + (uint64_t)name##_ret(x); } while (0)
#define RS(T, p) do { R(T, p##2); R(T, p##4); R(T, p##m8); R(T, p##3); R(T, p##m7); R(T, p##1k); R(T, p##big); R(T, p##10); } while (0)
#define RU(T, p) do { R(T, p##2); R(T, p##4); R(T, p##3); R(T, p##10); R(T, p##big); R(T, p##7); } while (0)

int main(void)
{
    static const int64_t xs[] = {0, 1, -1, 2, -2, 3, -3, 4, -4, 7, -7, 8, -8, 9, 15, -15, 16, -16, 17, 1023, -1024, 1025,
        INT_MAX, INT_MIN, INT_MAX - 1, INT_MIN + 1, INT_MIN / 2, UINT_MAX, (int64_t)1 << 32, -((int64_t)1 << 32),
        LLONG_MAX, LLONG_MIN, LLONG_MAX - 1, LLONG_MIN + 1, LLONG_MIN / 2, LLONG_MIN / 4 + 3, 0x123456789abcdefLL};
    for (unsigned j = 0; j < sizeof xs / sizeof *xs; j++) {
        uint64_t h = 0;
        { int32_t x = (int32_t)xs[j]; RS(int32_t, i); }
        { int64_t x = xs[j]; RS(int64_t, l); }
        { uint32_t x = (uint32_t)xs[j]; RU(uint32_t, u); }
        { uint64_t x = (uint64_t)xs[j]; RU(uint64_t, ul); }
        printf("%2u %016llx\n", j, (unsigned long long)h);
    }
    int64_t s = 0;
    for (int64_t n = 1; n < 3000; n++) s += collatz(n);
    printf("collatz %lld dec %lld %lld %lld fib %lld\n", (long long)s, (long long)dec(5), (long long)dec(LLONG_MIN),
           (long long)dec(LLONG_MAX), (long long)fib(25));
    return 0;
}
