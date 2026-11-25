// regression (musl's fmt_fp at -O1): dead code removal must keep what
// every assignment of a variable reads (long double variables, among
// others, stay out of SSA and are assigned in several places)
#include <stdio.h>
__attribute__((noinline)) static long double f(long double x, int n)
{
    long double t = x * 3;
    long double y = t;
    if (n) y = x + 1;
    return y;
}
int main(void)
{
    printf("%.1Lf %.1Lf\n", f(2, 0), f(2, 1));
    return 0;
}
