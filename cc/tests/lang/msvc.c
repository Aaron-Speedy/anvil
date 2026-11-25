// avcc-only
// MSVC dialect: __int64, __declspec(align/noinline/thread), __forceinline,
// __try/__finally (with __leave and return), __try/__except
#include <stdio.h>
typedef unsigned __int64 u64;
__declspec(thread) static int tls = 5;
__declspec(align(32)) static char buf[3];
__declspec(noinline) static __forceinline int twice(int x) { return 2 * x; }
static int log_[8], nlog;
static int seh(int x)
{
    __try {
        log_[nlog++] = 1;
        if (x > 5) return x;
        if (x < 0) __leave;
        log_[nlog++] = 2;
    } __finally {
        log_[nlog++] = 9;
    }
    __try { x++; } __except (1) { x = -1; }
    return x;
}
int main(void)
{
    u64 big = 0xffffffffffffffffui64;
    printf("%llu %d %d %d\n", (unsigned long long)big, tls, twice(21), (int)((unsigned long)buf % 32));
    int a = seh(2), b = seh(7), c = seh(-1);
    printf("%d %d %d:", a, b, c);
    for (int i = 0; i < nlog; i++) printf(" %d", log_[i]);
    printf("\n");
    return 0;
}
