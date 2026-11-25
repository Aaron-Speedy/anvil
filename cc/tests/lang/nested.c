// GNU C nested functions: direct calls, the static chain through several
// levels, recursion, and taking the address (trampolines)
#include <stdio.h>
static int apply(int (*f)(int), int x) { return f(x); }
static int outer(int x)
{
    int add(int y) { return x + y; }
    return add(1) + apply(add, 10);
}
static long sum3(long n)
{
    long total = 0;
    void step(long k)
    {
        long sq(long v) { return v * v + n; }   // two levels up
        total += sq(k);
        if (k > 0) step(k - 1);
    }
    step(n);
    return total;
}
static int counter(void)
{
    int c = 0;
    int inc(int by) { c += by; return c; }
    int (*fp)(int) = inc;
    for (int i = 0; i < 5; i++) fp(i);
    int r = apply(inc, 100);
    return c + r;
}
struct big { int a[5]; };
static int byval(struct big b, double d)
{
    int get(int i) { return b.a[i] + (int)d; }
    return get(0) + get(4);
}
int main(void)
{
    struct big b = {{1, 2, 3, 4, 5}};
    printf("%d %ld %d %d\n", outer(10), sum3(4), counter(), byval(b, 2.5));
    return 0;
}
