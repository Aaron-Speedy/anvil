// Self-recursive tail calls as loops: return f(args), and return x op
// f(args) with an accumulator for + * & | ^ (fib's second call). Arguments
// that swap parameters, x a parameter, several sites, mixed operations
// (one kept as a call), wrapping, void and float functions, and functions
// whose frame is in use (left alone).
#include <stdio.h>
#include <stdint.h>
#include <string.h>

int64_t fib(int64_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
static int32_t fib32(int32_t n) { return n < 2 ? n : fib32(n - 1) + fib32(n - 2); }
uint64_t gcd(uint64_t a, uint64_t b) { return b ? gcd(b, a % b) : a; }
int64_t sum(int64_t n) { if (n <= 0) return 0; return n + sum(n - 1); }
int32_t wrapsum(int32_t n, int32_t k) { if (!n) return k; return (int32_t)((uint32_t)n * 0x9e3779b1u) + wrapsum(n - 1, k ^ n); }
uint64_t fact(uint64_t n) { return n <= 1 ? 1 : fact(n - 1) * n; }
uint32_t andr(uint32_t n) { if (n < 3) return 0xffffffffu; return (n * 0x01010101u | 0x10u) & andr(n - 1); }
int64_t orr(int64_t n) { return n == 0 ? 0 : orr(n - 1) | ((int64_t)1 << (n % 64)); }
int16_t xorr(int16_t n) { if (n <= 0) return 7; return (int16_t)(n * 31) ^ xorr((int16_t)(n - 2)); }
int64_t two(int64_t n, int64_t m)   // two sites, one plain, one accumulating
{
    if (n <= 0) return m;
    if (n & 1) return two(n - 1, m + 3);
    return n * 5 + two(n - 1, m - 1);
}
int64_t mixed(int64_t n)   // * and + sites: one kept as a call
{
    if (n <= 1) return 1;
    if (n % 3 == 0) return 2 + mixed(n - 1);
    return 3 * mixed(n - 1);
}
int64_t chain(int64_t n, int64_t k) { if (n <= 0) return k; return n + (k * 3 + chain(n - 1, k + 1)); }   // two adds
uint32_t chainm(uint32_t n) { if (n == 0) return 1; return (n | 1) * (3 * chainm(n - 1)); }
int64_t notail(int64_t n) { if (n <= 0) return 1; return 2 * notail(n - 1) - 1; }   // - is not accumulated
int64_t ackish(int64_t m, int64_t n) { if (m == 0) return n + 1; if (n == 0) return ackish(m - 1, 1); return ackish(m - 1, ackish(m, n - 1)); }
static int count;
void walk(int n) { if (n <= 0) return; count += n; walk(n - 1); }
double halve(double x, int k) { if (k == 0) return x; return halve(x * 0.5 + 1.0, k - 1); }
int64_t frame(int64_t n, int64_t *p)   // a local's address goes to the call
{
    int64_t a[4];
    if (n <= 0) return p ? p[0] + p[3] : 0;
    memset(a, 0, sizeof a);
    a[0] = n;
    a[3] = p ? p[0] : 7;
    return n + frame(n - 1, a);
}
int64_t loopy(int64_t n, int64_t acc)   // the recursion inside a loop
{
    for (int i = 0; i < 3; i++) {
        if (n > 0 && i == 1) return loopy(n - 1, acc + i);
        acc += n;
    }
    return acc;
}

int main(void)
{
    int64_t s = 0;
    for (int i = 0; i < 25; i++) s = s * 3 + fib(i) + fib32(i);
    printf("fib %lld %lld\n", (long long)fib(30), (long long)s);
    printf("gcd %llu %llu\n", (unsigned long long)gcd(1071, 462), (unsigned long long)gcd(0, 9));
    printf("sum %lld %lld\n", (long long)sum(100000), (long long)sum(-5));
    printf("wrap %d %d\n", wrapsum(1000, 5), wrapsum(0, 9));
    printf("fact %llu %llu\n", (unsigned long long)fact(20), (unsigned long long)fact(70));
    printf("and %u or %llx xor %d %d\n", andr(40), (unsigned long long)orr(200), xorr(41), xorr(40));
    printf("two %lld %lld\n", (long long)two(1001, 2), (long long)two(0, 4));
    printf("chain %lld %lld %u\n", (long long)chain(1000, 2), (long long)chain(0, 5), chainm(50));
    printf("mixed %lld notail %lld ack %lld\n", (long long)mixed(40), (long long)notail(30), (long long)ackish(2, 3));
    walk(1000);
    union { double d; unsigned long long u; } h = {halve(1000.0, 60)};   // no %g in tests/a64rt.c
    printf("walk %d halve %llx\n", count, h.u);
    printf("frame %lld loopy %lld %lld\n", (long long)frame(5, 0), (long long)loopy(10, 1), (long long)loopy(0, 4));
    return 0;
}
