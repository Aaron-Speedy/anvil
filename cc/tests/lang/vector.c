// GNU vector extension: lane-wise arithmetic, broadcast, comparisons,
// indexing, initializers, casts between vector types, calls
#include <stdio.h>
typedef int v4si __attribute__((vector_size(16)));
typedef float v4sf __attribute__((vector_size(16)));
typedef unsigned char v16qu __attribute__((vector_size(16)));
typedef double v2df __attribute__((vector_size(16)));
typedef short v4hi __attribute__((vector_size(8)));
static v4si gv = {1, -2, 3, -4};
__attribute__((noinline)) static v4sf madd(v4sf a, v4sf b, float k) { return a * b + k; }
__attribute__((noinline)) static v2df dsub(v2df a, v2df b) { return a - b; }
__attribute__((noinline)) static v4hi hadd(v4hi a, v4hi b) { return a + b; }
struct wrap { v4si v; };
__attribute__((noinline)) static struct wrap wdouble(struct wrap w) { w.v = w.v * 2; return w; }
int main(void)
{
    v4si a = {10, 20, 30, 40}, b = gv;
    v4si c = a + b, d = a * b - 1, e = a / 3, f = a % 7, g = a << 2, h = a >> b * 0 + 1;
    v4si m = a > 25, n = c == (v4si){11, 18, 33, 36};
    v4si x = ~a, y = -b, z = a & 15 | 1;
    for (int i = 0; i < 4; i++)
        printf("%d %d %d %d %d %d %d %d %d %d %d\n", c[i], d[i], e[i], f[i], g[i], h[i], m[i], n[i], x[i], y[i], z[i]);
    v4sf p = {1.5f, 2.5f, -1.0f, 4.0f}, q = madd(p, p, 0.5f);
    printf("%g %g %g %g\n", q[0], q[1], q[2], q[3]);
    v2df r = dsub((v2df){3.5, 1.0}, (v2df){0.5, 2.0});
    printf("%g %g\n", r[0], r[1]);
    v4hi s = hadd((v4hi){1, 2, 3, 30000}, (v4hi){4, 5, 6, 30000});
    printf("%d %d %d %d\n", s[0], s[1], s[2], s[3]);
    v16qu u = {250, 1, 2, 3};
    u += 10;
    printf("%d %d %d\n", u[0], u[1], u[15]);
    v4si bits = (v4si)p;
    printf("%x\n", bits[0]);
    a[2] = 99;
    a += 1;
    struct wrap w = {{1, 2, 3, 4}};
    w = wdouble(w);
    printf("%d %d %d %zu\n", a[2], w.v[3], (int)sizeof(v4hi), _Alignof(v4si));
    return 0;
}
// shuffles and conversions
typedef int v4si2 __attribute__((vector_size(16)));
int shuffles(void)
{
    v4si2 a = {1, 2, 3, 4}, b = {5, 6, 7, 8};
    v4si2 r = __builtin_shuffle(a, (v4si2){3, 2, 1, 0});
    v4si2 s = __builtin_shuffle(a, b, (v4si2){0, 4, 1, 7});
    v4sf f = __builtin_convertvector(a, v4sf);
    printf("%d %d %d %d %g\n", r[0], r[3], s[1], s[3], f[2] / 2);
    return 0;
}
__attribute__((constructor)) static void init(void) { shuffles(); }
