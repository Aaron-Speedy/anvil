// switches: jump tables, binary search, 64-bit and extreme case values
#include <stdio.h>
static int f(int x)
{
    switch (x) {
    case 1: return 10; case 2: return 20; case 3: return 30; case 5: return 50;
    case 6: return 60; case 7: return 70; case 100: return 1000; case -5: return -50;
    case 200: return 2; case 300: return 3; case 400: return 4; case 500: return 5;
    case 2147483647: return 7; case -2147483647-1: return 8;
    }
    return -1;
}
static long g(long x)
{
    switch (x) {
    case 0x100000000: return 1; case 0x100000001: return 2; case 0x100000002: return 3;
    case 0x100000003: return 4; case -1: return 5; case 0: return 6; case 1: return 7; case 2: return 8; case 3: return 9;
    }
    return 0;
}
static int h(unsigned char c)
{
    switch (c) { case 'a': case 'e': case 'i': case 'o': case 'u': return 1; case 255: return 2; }
    return 0;
}
int main(void)
{
    long s = 0;
    for (int i = -10; i < 600; i++) s = s * 31 + f(i);
    s = s * 31 + f(2147483647) + 3 * f(-2147483647-1);
    for (long i = -3; i < 6; i++) s = s * 31 + g(i) + g(i + 0x100000000);
    for (int i = 0; i < 256; i++) s = s * 31 + h((unsigned char)i);
    printf("%ld\n", s);
    return 0;
}
