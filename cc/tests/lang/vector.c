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
// every operation on each lane type, 16 and 32 bytes, vector and scalar operands
typedef signed char v16qi __attribute__((vector_size(16)));
typedef unsigned short v8hu __attribute__((vector_size(16)));
typedef unsigned v4su __attribute__((vector_size(16)));
typedef long long v2di __attribute__((vector_size(16)));
typedef unsigned long long v4du __attribute__((vector_size(32)));
typedef int v8si __attribute__((vector_size(32)));
typedef short v16hi __attribute__((vector_size(32)));
typedef float v8sf __attribute__((vector_size(32)));
typedef double v4df __attribute__((vector_size(32)));
typedef unsigned char v32qu __attribute__((vector_size(32)));
#define OPS(T, N, x, y, s, fmt) do { \
    T r[] = {x + y, x - y, x * y, x / (y | 1), x % (y | 1), x & y, x | y, x ^ y, x << (y & 7), x >> (y & 7), \
             x << s, x >> s, -x, ~x, (T)(x == y), (T)(x != y), (T)(x < y), (T)(x <= y), (T)(x > y), (T)(x >= y), x + (__typeof__(x[0]))s, (__typeof__(x[0]))s - x, x * 3}; \
    unsigned long long h = 0; \
    for (int k = 0; k < (int)(sizeof r / sizeof r[0]); k++) \
        for (int i = 0; i < N; i++) h = h * 1000003 + (unsigned long long)(long long)r[k][i]; \
    printf(#T " %llx " fmt "\n", h, x[N - 1] * 2 + y[0]); } while (0)
#define FOPS(T, N, x, y, s) do { \
    T r[] = {x + y, x - y, x * y, x / y, -x, x + s, s * x, s / x}; \
    double h = 0; \
    for (int k = 0; k < (int)(sizeof r / sizeof r[0]); k++) for (int i = 0; i < N; i++) h = h * 1.5 + r[k][i]; \
    __typeof__(x == y) c[] = {x == y, x < y, x <= y, x > y, x >= y, x != y}; \
    long long m = 0; \
    for (int k = 0; k < 6; k++) for (int i = 0; i < N; i++) m = m * 3 + c[k][i]; \
    printf(#T " %.17g %lld\n", h, m); } while (0)
__attribute__((noinline)) static v8si add8(v8si a, v8si b) { return a + b * 2; }
__attribute__((noinline)) static v4df mul4(v4df a, double k) { return a * k; }
__attribute__((noinline)) static float dot(float *p, float *q, int n)
{
    v8sf acc = {0};
    for (int i = 0; i + 8 <= n; i += 8) {
        v8sf a, b;
        __builtin_memcpy(&a, p + i, 32);
        __builtin_memcpy(&b, q + i, 32);
        acc += a * b;
    }
    float s = 0;
    for (int i = 0; i < 8; i++) s += acc[i];
    return s;
}
int lanes(void)
{
    volatile int sh = 3;
    v16qi a = {1, -2, 3, -128, 127, 9, -9, 50, 60, -70, 80, 90, 100, 110, -120, 7}, b = {5, 6, -7, 8, 9, -10, 11, 12, 13, 14, 15, 16, 17, 18, 19, -20};
    OPS(v16qi, 16, a, b, sh, "%d");
    v8hu c = {1, 2, 60000, 40000, 5, 65535, 7, 8}, d = {9, 10, 11, 40000, 13, 1, 15, 16};
    OPS(v8hu, 8, c, d, sh, "%d");
    v4su e = {1, 0xffffffffu, 3000000000u, 4}, g = {5, 6, 7, 3000000000u};
    OPS(v4su, 4, e, g, sh, "%u");
    v2di l = {-5000000000LL, 77}, m = {3, -9};
    OPS(v2di, 2, l, m, sh, "%lld");
    v4du u = {1, ~0ull, 1ull << 63, 12345}, w = {7, 8, 9, 10};
    OPS(v4du, 4, u, w, sh, "%llu");
    v8si x = {1, -2, 3, -4, 5, -6, 7, 0x7fffffff}, y = {9, 8, 7, 6, -5, 4, 3, 2};
    OPS(v8si, 8, x, y, sh, "%d");
    v16hi p = {1, 2, 3, -4, 5, 6, 7, -32768, 9, 10, 11, 12, 13, 14, 15, 16}, q = {16, 15, -14, 13, 12, 11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};
    OPS(v16hi, 16, p, q, sh, "%d");
    v32qu bq = {1, 2, 255, 128, 5}, cq = {9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 200};
    OPS(v32qu, 32, bq, cq, sh, "%d");
    v4sf f1 = {1.5f, -2.0f, 0.0f, 1e30f}, f2 = {0.5f, 0.0f, -0.0f, 3.0f};
    FOPS(v4sf, 4, f1, f2, 2.5f);
    v8sf f3 = {1, 2, 3, 4, 5, 6, 7, 8}, f4 = {8, 7, 6, 5, 4, 3, 2, 1};
    FOPS(v8sf, 8, f3, f4, -1.25f);
    v4df d1 = {1e300, -3, 0.1, 7}, d2 = {1e10, 3, 0.2, -7};
    FOPS(v4df, 4, d1, d2, 4.0);
    v8si s8 = add8(x, y);
    v4df m4 = mul4(d1, 0.5);
    printf("%d %d %g %g\n", s8[0], s8[7], m4[0], m4[3]);
    float fa[24], fb[24];
    for (int i = 0; i < 24; i++) { fa[i] = (float)i; fb[i] = (float)(24 - i); }
    printf("dot %g\n", dot(fa, fb, 24));
    // shuffles: constant masks, __builtin_shufflevector, conversions between sizes
    v8si sv = __builtin_shuffle(x, y, (v8si){0, 8, 1, 9, 15, 14, 7, 7});
    v4si nv = __builtin_shufflevector(x, y, 1, 3, 9, 15);
    v8si wv = __builtin_shufflevector((v4si){1, 2, 3, 4}, (v4si){5, 6, 7, 8}, 7, 6, 5, 4, 3, 2, 1, 0);
    v4df cv = __builtin_convertvector((v4si){1, -2, 3, -4}, v4df);
    v4si ci = __builtin_convertvector(d2, v4si);
    v8sf cf = __builtin_convertvector(x, v8sf);
    v4su cu = __builtin_convertvector((v4sf){1.5f, 3e9f, 7.9f, 0.0f}, v4su);
    v4si ix = {3, 2, 1, 0};
    v4si vs = __builtin_shuffle((v4si){10, 20, 30, 40}, ix);   // a mask that is not constant
    printf("%d %d %d %d %d %d %g %d %g %u %d\n", sv[1], sv[4], nv[2], nv[3], wv[0], wv[7], cv[3], ci[1], cf[7], cu[1], vs[0]);
    v16qi sb = a;
    sb[5] = 99;
    sb += 1;
    v8sf zz = {0};
    zz[7] = 2.5f;
    printf("%d %d %g\n", sb[5], sb[15], zz[7] * 2);
    return 0;
}
// one constructor: the order of two is unspecified (mingw's gcc runs them last first)
__attribute__((constructor)) static void init(void) { shuffles(); lanes(); }
