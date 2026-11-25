// _BitInt wider than 128 bits: arithmetic, shifts, comparisons, division
#include <stdio.h>
typedef unsigned _BitInt(256) u256;
typedef _BitInt(200) s200;
static void show(u256 x)
{
    for (int i = 3; i >= 0; i--) printf("%016llx", (unsigned long long)(x >> (64 * i)));
    printf("\n");
}
__attribute__((noinline)) static u256 fact(int n) { u256 r = 1; for (int i = 2; i <= n; i++) r *= (u256)i; return r; }
int main(void)
{
    u256 f = fact(50);
    show(f);
    show(f / 1000000007u);
    show(f % 1000000007u);
    show(f >> 100);
    show((f << 37) ^ f);
    u256 one = 1;
    show(one << 255);
    show(-one);
    s200 a = -12345, b = 67;
    s200 q = a / b, r = a % b;
    printf("%lld %lld %d %d\n", (long long)q, (long long)r, a < b, (a * b) == -827115);
    s200 big = (s200)1 << 150;
    printf("%d %d\n", big > (s200)a, -big < a);
    return 0;
}
