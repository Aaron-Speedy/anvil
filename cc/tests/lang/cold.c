// Cold paths: __builtin_expect, noreturn and cold functions laid out last
#include <stdio.h>
#include <stdlib.h>
#define likely(x) __builtin_expect(!!(x), 1)
#define unlikely(x) __builtin_expect(!!(x), 0)
__attribute__((cold, noinline)) static int fail(int i) { printf("fail %d\n", i); return -i; }
static _Noreturn void die(int i) { printf("die %d\n", i); exit(0); }
static int work(int *p, int n, int lim)
{
    int s = 0;
    for (int i = 0; i < n; i++) {
        if (unlikely(p[i] < 0)) { s += fail(i); continue; }
        if (likely(p[i] < lim)) s += p[i] * 3;
        else { s -= 1; if (!!(p[i] > 2 * lim)) s ^= p[i]; }
        if (!(p[i] != 99)) die(i);
    }
    return s;
}
int main(void)
{
    int a[8] = {1, 2, -3, 40, 5, 100, -7, 8};
    printf("%d\n", work(a, 8, 10));
    int b[3] = {4, 99, 1};
    printf("%d\n", work(b, 3, 10));
    return 1;
}
