// _Complex float, double and long double: arithmetic, conversions,
// __real__/__imag__, conjugation, comparisons, calls, statics, libm
#include <complex.h>
#include <stdio.h>
static double complex g = 1.5 + 2.5 * I;
static float complex gf = 3.0f - 1.0if;
static long double complex gl = -2.0L + 4.0iL;
__attribute__((noinline)) static double complex mul(double complex a, double complex b) { return a * b; }
__attribute__((noinline)) static float complex fdiv(float complex a, float complex b) { return a / b; }
__attribute__((noinline)) static long double complex lmul(long double complex a, long double complex b) { return a * b; }
__attribute__((noinline)) static long double complex ldiv2(long double complex a, long double b) { return a / b; }
static void show(char const *n, double complex z) { printf("%s %.6g %.6g\n", n, creal(z), cimag(z)); }
int main(void)
{
    double complex a = 1.0 + 2.0 * I, b = 3.0 - 1.0 * I, c;
    show("mul", mul(a, b));
    show("div", a / b);
    show("add", a + 2);
    show("sub", 5 - b);
    show("neg", -a);
    show("conj", conj(a));
    show("tilde", ~a);
    c = a;
    c *= b;
    c += 1;
    c /= 2;
    show("ops", c);
    __real__ c = 7;
    __imag__ c += 1;
    show("parts", c);
    printf("eq %d %d %d\n", a == a, a != b, a == 1.0 + 2.0 * I);
    printf("bool %d %d\n", !!a, !(0.0 * I));
    show("fdiv", fdiv(gf, 2.0f + 1.0if));
    long double complex l = lmul(gl, 1.0L - 1.0iL);
    printf("ld %.10Lg %.10Lg\n", creall(l), cimagl(l));
    l = ldiv2(gl, 4.0L);
    printf("ld2 %.10Lg %.10Lg\n", creall(l), cimagl(l));
    show("g", g);
    show("cexp", cexp(I * 3.14159265358979));
    printf("cabs %.6g %.6g\n", cabs(b), cabsf(gf));
    double r = (double)a;
    int iv = (int)(b * 2.0);
    printf("conv %g %d %.6g\n", r, iv, creal((float complex)gl));
    double complex arr[3] = {1, 2.0 * I, a};
    show("arr", arr[0] + arr[1] + arr[2]);
    return 0;
}
