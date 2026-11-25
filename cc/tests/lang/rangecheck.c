// range checks folded to one unsigned compare: signed, unsigned, 64-bit,
// small types, strict bounds, empty and full ranges
#include <stdio.h>
#include <stdint.h>
__attribute__((noinline)) int dig(int c) { return ((c >= '0') & (c <= '9')) ? 1 : 0; }
__attribute__((noinline)) int r2(int c) { return (c > -5) & (c < 7); }
__attribute__((noinline)) int r3(unsigned c) { return (c >= 10u) & (c <= 4000000000u); }
__attribute__((noinline)) int r4(long c) { return (c >= -9000000000L) & (c <= 5); }
__attribute__((noinline)) int r5(int c) { return (c >= 2147483647) & (c <= 2147483647); }
__attribute__((noinline)) int r7(unsigned char c) { return (c >= 200) & (c <= 250); }
__attribute__((noinline)) int r6(int c) { return (c <= 9) & (c >= 0); }
int main(void)
{
    long h = 0;
    int vals[] = {-2147483647-1, -9, -5, -4, -1, 0, 1, 6, 7, 9, 10, 47, 48, 57, 58, 2147483646, 2147483647};
    for (int i = 0; i < 17; i++) {
        int v = vals[i];
        h = h * 7 + dig(v) + 2*r2(v) + 4*r3((unsigned)v) + 8*r4(v) + 16*r4((long)v * 1000000000L) + 32*r5(v) + 64*r6(v) + 128*r7((unsigned char)v);
    }
    printf("%ld\n", h);
    return 0;
}
