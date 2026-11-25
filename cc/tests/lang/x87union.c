// a union of long double and two longs returns in rax:rdx (INTEGER wins
// over X87 when merging eightbytes)
#include <stdio.h>
typedef union { long double d; long a[2]; } u;
typedef union { long double d; __int128 i; } v;
__attribute__((noinline)) u mk(long x, long y) { u r; r.a[0] = x; r.a[1] = y; return r; }
__attribute__((noinline)) v mk2(__int128 x) { v r; r.i = x; return r; }
__attribute__((noinline)) long sum(u x, int k, v y) { return x.a[0] + x.a[1] + k + (long)y.i + (long)(y.i >> 64); }
int main(void)
{
    u a = mk(3, 4);
    v b = mk2(((__int128)5 << 64) | 6);
    printf("%ld %ld %ld\n", a.a[0], a.a[1], sum(a, 7, b));
    return 0;
}
