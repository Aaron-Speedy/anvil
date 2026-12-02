// __builtin_setjmp/__builtin_longjmp (GCC's five-word buffer), and the
// math.h comparison and classification builtins
#include <stdio.h>
#include <math.h>

static void *jb[5];
static volatile int sink;

// many values live across calls: they sit in callee-saved registers
__attribute__((noinline)) static long churn(long a, long b, long c, long d, long e, int n)
{
    long s = 0;
    for (int i = 0; i < n; i++) {
        s += a * i + b;
        a ^= s; b += c; c -= d; d += e; e ^= a;
        sink = (int)s;
    }
    if (n > 7) __builtin_longjmp(jb, 1);   // from deep inside
    return s + a + b + c + d + e;
}

__attribute__((noinline)) static long nest(int depth, int n)
{
    long x = depth * 3, y = depth * 5, z = depth * 7;
    long r = depth ? nest(depth - 1, n) : churn(x, y, z, x + y, y + z, n);
    return r + x * y + z;   // keeps x, y, z live across the call
}

__attribute__((noinline)) static long protect(int n, int *jumped)
{
    int count = n * 2;
    double half = n / 2.0;
    if (__builtin_setjmp(jb)) {
        *jumped = 1;
        return count + (long)(half * 4) + 1000;
    }
    count++;   // modified after the setjmp: memory holds it, as with gcc
    return nest(4, n);
}

__attribute__((noinline)) static void jumpto(void **b) { __builtin_longjmp(b, 1); }

static int loop(int k)   // (GCC: never a longjmp in the function of its setjmp)
{
    void *mine[5];
    int s = 0;
    for (int i = 0; i < k; i++) {
        if (__builtin_setjmp(mine) == 0) {
            s += i;
            if (i & 1) jumpto(mine);
        } else {
            s += 100;
        }
    }
    return s;
}

int main(void)
{
    // the caller's callee-saved registers survive the longjmp
    long p = 11, q = 22, r = 33, t = 44, u = 55;
    for (int n = 5; n <= 9; n += 4) {
        int jumped = 0;
        long v = protect(n, &jumped);
        printf("protect(%d) = %ld jumped %d\n", n, v, jumped);
        p += v & 7; q ^= p; r += q; t -= r; u += t;
    }
    printf("caller %ld %ld %ld %ld %ld\n", p, q, r, t, u);
    printf("loop %d\n", loop(6));

    volatile double one = 1, two = 2, nan = NAN, tiny = 1e-310;
    volatile float f = 3;
    volatile long double ld = -2.5L;
    printf("cmp %d %d %d %d %d %d\n", isgreater(two, one), isgreaterequal(one, one), isless(f, two),
           islessequal(two, one), islessgreater(one, two), isunordered(one, nan));
    printf("nan %d %d %d %d\n", isgreater(nan, one), isless(one, nan), islessgreater(nan, nan), isunordered(nan, nan));
    printf("normal %d %d %d %d %d\n", isnormal(one), isnormal(tiny), isnormal(nan), isnormal(0.0), isnormal(ld));
    printf("signbitl %d %d inf %d\n", !!signbit(ld), !!signbit(-ld), isinf(__builtin_infl()));
    printf("clrsb %d %d %d %d\n", __builtin_clrsb(0), __builtin_clrsb(-1), __builtin_clrsb(1), __builtin_clrsbll(-256LL));
    char buf[8], *volatile vp = buf;   // a size neither compiler can know
    printf("object_size %ld %ld\n", (long)__builtin_object_size(vp, 0), (long)__builtin_object_size(vp, 2));
    return 0;
}
