// C23 _BitInt up to 128 bits: wrapping at N bits, signedness, mixing,
// constants with wb suffixes
#include <stdio.h>
typedef unsigned _BitInt(12) u12;
typedef _BitInt(7) s7;
typedef unsigned _BitInt(70) u70;
typedef _BitInt(100) s100;
__attribute__((noinline)) static u12 addu12(u12 a, u12 b) { return a + b; }
__attribute__((noinline)) static s7 muls7(s7 a, s7 b) { return a * b; }
__attribute__((noinline)) static u70 shl70(u70 a, int k) { return a << k; }
int main(void)
{
    u12 a = 4000, b = 200;
    s7 c = 50, d = 3;
    printf("%u %d %d\n", (unsigned)addu12(a, b), (int)muls7(c, d), (int)(s7)(c + c));
    u70 x = 1uwb;
    x = shl70(x, 69);
    x = x + x;   // wraps to 0
    u70 y = (u70)-1;
    printf("%d %llu %llu\n", x == 0, (unsigned long long)(y >> 64), (unsigned long long)y);
    s100 z = -5wb;
    z = z * 3 - 1;
    printf("%lld %d\n", (long long)z, (int)(z < 0));
    u12 w = a;
    w += 100;
    w <<= 2;
    printf("%u %zu %zu\n", (unsigned)w, sizeof(u70), sizeof(s7));
    return 0;
}
