// Float and double constants as operands (from .rodata: a load or a
// memory operand) and negation by a sign mask: compares, arithmetic,
// conversions, -0.0, infinities, NaN, subnormals, both widths.
#include <stdio.h>
#include <stdint.h>

// the bits, a NaN as one (its sign is the CPU's)
static unsigned long long D(double d) { union { double d; unsigned long long u; } x; x.d = d; return d != d ? 1 : x.u; }
static unsigned F(float f) { union { float f; unsigned u; } x; x.f = f; return f != f ? 1 : x.u; }

__attribute__((noinline)) double dops(double x)
{
    double r = 0;
    if (x < 1000.0) r += 1.5;
    if (x > -2.25) r *= 3.0;
    if (x == 0.1) r -= 7.0;
    r += x * 0.3 - x / 7.0 + (x - 1e300) * 1e-300;
    return -r + -x;
}
__attribute__((noinline)) float fops(float x)
{
    float r = 0;
    if (x < 1000.0f) r += 1.5f;
    if (x >= -2.25f) r *= 3.0f;
    if (x != 0.1f) r -= 7.0f;
    r += x * 0.3f - x / 7.0f;
    return -r + -x;
}
__attribute__((noinline)) double conv(float f, double d) { return (double)(f * 2.5f) + (float)(d * 0.125) + (double)-f; }
__attribute__((noinline)) double special(double x)
{
    double s = x * -0.0 + 4.9e-324 * x;
    if (x < __builtin_inf()) s += 1;
    if (x > -__builtin_inf()) s += 2;
    if (x != __builtin_nan("")) s += 4;   // always
    return s - 1.7976931348623157e308 / 1e308;
}
__attribute__((noinline)) double loop(int n)
{
    double s = 0;
    for (int i = 0; i < n; i++) s = s * 0.5 + (i < 3 ? -1.25 : 2.75) + (s > 100.0 ? -s : 0.0);
    return s;
}

int main(void)
{
    double xs[] = {0, -0.0, 0.1, 1, -1, 999.5, 1000, -2.25, -3, 1e300, -1e-310, __builtin_inf(), -__builtin_inf(), __builtin_nan("")};
    unsigned long long h = 0;
    for (unsigned i = 0; i < sizeof xs / sizeof *xs; i++) {
        h = h * 31 + D(dops(xs[i]));
        h = h * 31 + F(fops((float)xs[i]));
        h = h * 31 + D(conv((float)xs[i], xs[i]));
        h = h * 31 + D(special(xs[i]));
        printf("%u %llx %x %llx\n", i, D(dops(xs[i])), F(fops((float)xs[i])), D(special(xs[i])));
    }
    printf("%llx %llx\n", h, D(loop(20)));
    return 0;
}
