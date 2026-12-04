// __builtin_{add,sub,mul}_overflow with a constant operand, the forms the
// optimizer rewrites (x - c as x + -c, x * 2^k as x << k) yet the overflow
// check still reads the flags of one instruction; as values and branches
#include <stdio.h>
#include <stdint.h>
#include <limits.h>

#define K(T, name, op, c) \
    static T name##_v(T x, int *o) { T r; *o = __builtin_##op##_overflow(x, (T)(c), &r); return r; } \
    static T name##_b(T x) { T r; if (__builtin_##op##_overflow(x, (T)(c), &r)) return (T)12345; return r; } \
    static T name##_l(T x) { T r; if (__builtin_##op##_overflow((T)(c), x, &r)) return (T)777; return r; }
#define ALL(T, p) \
    K(T, p##s1, sub, 1) K(T, p##sm5, sub, -5) K(T, p##smin, sub, (T)1 << (sizeof(T) * 8 - 1)) K(T, p##s0, sub, 0) \
    K(T, p##a1, add, 1) K(T, p##am3, add, -3) K(T, p##amax, add, ~((T)1 << (sizeof(T) * 8 - 1))) \
    K(T, p##m2, mul, 2) K(T, p##m8, mul, 8) K(T, p##m3, mul, 3) K(T, p##mm4, mul, -4) K(T, p##mtop, mul, (T)1 << (sizeof(T) * 8 - 2)) \
    K(T, p##m1, mul, 1) K(T, p##m0, mul, 0)
ALL(int32_t, i) ALL(int64_t, l) ALL(uint32_t, u) ALL(uint64_t, ul)

#define RUN(T, name) do { int o; T r = name##_v(x, &o); \
    h = h * 31 + (uint64_t)r; h = h * 31 + (uint64_t)o; h = h * 31 + (uint64_t)name##_b(x); h = h * 31 + (uint64_t)name##_l(x); } while (0)
#define RUNALL(T, p) do { RUN(T, p##s1); RUN(T, p##sm5); RUN(T, p##smin); RUN(T, p##s0); RUN(T, p##a1); RUN(T, p##am3); \
    RUN(T, p##amax); RUN(T, p##m2); RUN(T, p##m8); RUN(T, p##m3); RUN(T, p##mm4); RUN(T, p##mtop); RUN(T, p##m1); RUN(T, p##m0); } while (0)

int main(void)
{
    static const int64_t xs[] = {0, 1, -1, 2, -2, 3, 5, -5, 7, 100, INT_MAX, INT_MIN, INT_MAX - 1, INT_MIN + 1,
        INT_MAX / 2, INT_MIN / 2, INT_MAX / 2 + 1, INT_MIN / 4 - 1, UINT_MAX, (int64_t)UINT_MAX + 1,
        LLONG_MAX, LLONG_MIN, LLONG_MAX - 1, LLONG_MIN + 1, LLONG_MAX / 2, LLONG_MIN / 2, LLONG_MAX / 2 + 1,
        LLONG_MIN / 4 - 1, LLONG_MAX / 8 + 1, LLONG_MIN / 8, 0x1234567890LL};
    for (unsigned j = 0; j < sizeof xs / sizeof *xs; j++) {
        uint64_t h = 0;
        { int32_t x = (int32_t)xs[j]; RUNALL(int32_t, i); }
        { int64_t x = xs[j]; RUNALL(int64_t, l); }
        { uint32_t x = (uint32_t)xs[j]; RUNALL(uint32_t, u); }
        { uint64_t x = (uint64_t)xs[j]; RUNALL(uint64_t, ul); }
        printf("%2u %016llx\n", j, (unsigned long long)h);
    }
    return 0;
}
