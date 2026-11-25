// values kept in caller-saved registers across calls (saved and loaded
// around them), and a variable that is a call's argument and its result:
// p = f(p, ...) must not get its old value back after the call
#include <stdio.h>
__attribute__((noinline)) static long f(long a, long b) { return a * 3 + b; }
__attribute__((noinline)) static double g(double a, long b) { return a * 0.5 + (double)b; }
int main(void)
{
    long p = 1, q = 2, r = 3, s = 4, t = 5, u = 6, v = 7, w = 8;
    double x = 1.5, y = 2.25;
    for (int i = 0; i < 20; i++) {
        p = f(p, q);
        q = f(q, i) ^ r;
        x = g(x, p & 15) + y;
        r += s * t - u + v * w + i;
        s ^= p; t += q; u -= r; v = v * 5 + 1; w += t ^ u;
        y = g(y, i) * 0.75;
    }
    printf("%ld %ld %ld %ld %ld %ld %ld %ld %.6f %.6f\n", p, q, r, s, t, u, v, w, x, y);
    return 0;
}
