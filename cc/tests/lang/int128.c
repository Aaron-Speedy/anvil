// __int128: arithmetic, shifts, comparisons, conversions, calls, memory
#include <stdio.h>
#include <string.h>
typedef __int128 i128;
typedef unsigned __int128 u128;
static void put(u128 x)
{
    char b[48], *p = b + 47;
    *p = 0;
    do *--p = (char)('0' + (int)(x % 10)); while ((x /= 10));
    fputs(p, stdout);
}
static void sput(i128 x) { if (x < 0) { putchar('-'); put(-(u128)x); } else put((u128)x); }
__attribute__((noinline)) i128 mul(i128 a, i128 b) { return a * b; }
__attribute__((noinline)) u128 many(int a, int b, int c, int d, int e, u128 x, int f, u128 y) { return x + y + a + b + c + d + e + f; }
struct s { char c; i128 v; };
int main(void)
{
    i128 a = 1;
    for (int i = 0; i < 100; i++) a *= 3;
    sput(a); putchar('\n');
    sput(-a / 7); putchar(' '); sput(-a % 7); putchar(' '); put((u128)a / 1000000007u); putchar('\n');
    u128 m = ~(u128)0;
    put(m); putchar(' '); put(m >> 1); putchar(' '); put(m >> 64); putchar(' '); put(m << 127); putchar('\n');
    for (int s = 0; s < 128; s += 13) { sput((i128)-12345 << s); putchar(' '); sput(a >> s); putchar(' '); put((u128)a >> s); putchar('\n'); }
    printf("%d %d %d %d\n", a > 0, -a < a, (u128)-a > (u128)a, (i128)-1 < (i128)0);
    printf("%d %d\n", (u128)-1 > 0, (i128)1 << 64 > (i128)0xffffffffffffffffull);
    sput(mul(a, -3)); putchar(' '); put(many(1, 2, 3, 4, 5, (u128)1 << 100, 6, 7)); putchar('\n');
    double d = (double)a;
    printf("%.17g %.17g %.17g\n", d, (double)(u128)m, (double)(i128)-a);
    i128 back = (i128)1e30;
    sput(back); putchar(' '); put((u128)3.5e38); putchar('\n');
    long double ld = (long double)a;
    printf("%.20Lg ", ld); sput((i128)ld); putchar('\n');
    struct s st = {1, a};
    i128 arr[3] = {1, -2, (i128)1 << 70};
    memcpy(&st.v, &arr[2], sizeof st.v);
    sput(st.v + arr[1]); printf(" %zu %zu\n", sizeof(i128), _Alignof(struct s));
    unsigned long long lo = (unsigned long long)a, hi = (unsigned long long)(a >> 64);
    printf("%llx %llx %d\n", lo, hi, (int)(a & 0xff));
    i128 c = a; c += 5; c -= 3; c *= 2; c /= 2; c <<= 3; c >>= 2; c |= 1; c ^= 7; c &= ~(i128)15;
    sput(c); putchar(' '); sput(c++); sput(++c); sput(-c--); putchar('\n');
    if (c) puts("nonzero");
    return 0;
}
