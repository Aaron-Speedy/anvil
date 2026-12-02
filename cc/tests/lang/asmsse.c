// cflags: -mavx2
// inline assembly with SSE and x87 register operands: "x" for vectors
// and floats (ymm with AVX), "t" and "u" for long double, as in AES-NI
// and math code
#include <immintrin.h>
#include <stdio.h>
#include <string.h>
typedef int v4si __attribute__((vector_size(16)));
static __m128i aesround(__m128i s, __m128i k)
{
    __asm__("aesenc %1, %0" : "+x"(s) : "x"(k));
    return s;
}
static double sqrt_asm(double x)
{
    double r;
    __asm__("sqrtsd %1, %0" : "=x"(r) : "x"(x));
    return r;
}
static float addmul(float a, float b, float c)
{
    __asm__("mulss %2, %0\n\taddss %3, %0" : "=&x"(a) : "0"(a), "x"(b), "x"(c));
    return a;
}
static long double l2(long double x)
{
    long double r;
    __asm__("fyl2x" : "=t"(r) : "0"(x), "u"(1.0L) : "st(1)");
    return r;
}
static long double sq(long double x)
{
    __asm__("fsqrt" : "+t"(x));
    return x;
}
static long long fist(long double x)
{
    long long r;
    __asm__("fistpll %0" : "=m"(r) : "t"(x) : "st");
    return r;
}
static v4si swap(v4si v)
{
    v4si r;
    __asm__("pshufd $0x1b, %1, %0" : "=x"(r) : "x"(v));
    return r;
}
static unsigned long long clmul(unsigned long long a, unsigned long long b)
{
    __m128i x = _mm_cvtsi64_si128((long long)a), y = _mm_cvtsi64_si128((long long)b);
    __asm__("pclmulqdq $0, %1, %0" : "+x"(x) : "x"(y));
    unsigned long long lo;
    __asm__("movq %1, %0" : "=r"(lo) : "x"(x));
    return lo;
}
#ifdef __AVX2__
static __m256i add8(__m256i a, __m256i b)
{
    __m256i r;
    __asm__("vpaddd %2, %1, %0" : "=x"(r) : "x"(a), "x"(b));
    return r;
}
#endif
int main(void)
{
    __builtin_cpu_init();
    __m128i s = _mm_set_epi32(1, 2, 3, 4), k = _mm_set_epi32(0x01020304, 5, 6, 7);
    unsigned char out[16];
    if (__builtin_cpu_supports("aes")) {
        _mm_storeu_si128((__m128i *)out, aesround(s, k));
        for (int i = 0; i < 16; i++) printf("%02x", out[i]);
        printf(" %llx\n", clmul(0x87, 0x1234567));
    }
    printf("%.17g %g\n", sqrt_asm(2.0), (double)addmul(1.5f, 2.0f, 0.25f));
    printf("%.10Lg %.10Lg %lld\n", l2(8.0L), sq(2.0L), fist(1234.5L));
    v4si v = swap((v4si){1, 2, 3, 4});
    printf("%d %d %d %d\n", v[0], v[1], v[2], v[3]);
#ifdef __AVX2__
    __m256i y = add8(_mm256_set1_epi32(3), _mm256_setr_epi32(1, 2, 3, 4, 5, 6, 7, 8));
    int yi[8];
    memcpy(yi, &y, 32);
    printf("%d %d\n", yi[0], yi[7]);
#endif
    return 0;
}
