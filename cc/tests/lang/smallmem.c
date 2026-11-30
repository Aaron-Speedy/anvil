// memcpy, memmove and memset of constant small sizes become loads and
// stores; every size from 0 to 64, overlapping moves, arrays, results,
// and locals promoted to registers after inlining (&x passed to a helper);
// bytes of 0x80 and up stored into a promoted integer (Redis's intrev64)
#include <stdio.h>
#include <string.h>
#include <stdint.h>
static void memrev64(void *p)
{
    unsigned char *x = p, t;
    t = x[0]; x[0] = x[7]; x[7] = t;
    t = x[1]; x[1] = x[6]; x[6] = t;
    t = x[2]; x[2] = x[5]; x[5] = t;
    t = x[3]; x[3] = x[4]; x[4] = t;
}
static void memrev16(void *p) { unsigned char *x = p, t = x[0]; x[0] = x[1]; x[1] = t; }
__attribute__((noinline)) static uint64_t intrev64(uint64_t v) { memrev64(&v); return v; }
__attribute__((noinline)) static uint32_t rev16of32(uint32_t v) { memrev16((char *)&v + 1); return v; }

static unsigned char buf[160];
static void fill(void) { for (int i = 0; i < 160; i++) buf[i] = (unsigned char)(i * 7 + 3); }
static unsigned sum(void) { unsigned s = 0; for (int i = 0; i < 160; i++) s = s * 31 + buf[i]; return s; }

#define SIZES(X) X(0) X(1) X(2) X(3) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) \
    X(14) X(15) X(16) X(17) X(23) X(24) X(31) X(32) X(33) X(40) X(47) X(48) X(63) X(64) X(65)
#define CPY(n) fill(); r = memcpy(buf + 80, buf + 3, n); printf("cpy %d %u %d\n", n, sum(), (int)(r - (void *)buf));
#define MOVF(n) fill(); memmove(buf + 5, buf + 2, n); printf("movf %d %u\n", n, sum());
#define MOVB(n) fill(); __builtin_memmove(buf + 2, buf + 5, n); printf("movb %d %u\n", n, sum());
#define SET(n) fill(); r = memset(buf + 1, c, n); printf("set %d %u %d\n", n, sum(), (int)(r - (void *)buf));
#define BSET(n) fill(); __builtin_memset(buf + 7, 0, n); printf("bset %d %u\n", n, sum());

static inline uint32_t rd32(const void *p) { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
static inline void wr64(void *p, uint64_t v) { memcpy(p, &v, 8); }
static inline unsigned next(const unsigned char **pp) { unsigned v = **pp; (*pp)++; return v; }
static float bits2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

int main(int argc, char **argv)
{
    printf("%016llx %08x\n", (unsigned long long)intrev64(0x81828384858687f8ull), rev16of32(0x8192a3b4u));
    (void)argv;
    void *r;
    int c = 0x1ff + argc;   // only the low byte counts
    SIZES(CPY) SIZES(MOVF) SIZES(MOVB) SIZES(SET) SIZES(BSET)
    char a[16] = "abcdefghijklmno", b[16];
    memcpy(b, a, sizeof a);
    printf("%s\n", b);
    fill();
    int k = 0, j = 0;
    memcpy(buf + (k++), buf + 40 + (j++), 12);   // each operand once
    printf("%d %d %u\n", k, j, sum());
    fill();
    printf("%08x\n", rd32(buf + 9));
    wr64(buf + 3, 0x1122334455667788ull);
    printf("%u\n", sum());
    const unsigned char *p = buf;
    unsigned t = 0;
    for (int i = 0; i < 50; i++) t += next(&p) * (unsigned)i;
    printf("%u %d\n", t, (int)(p - buf));
    printf("%g\n", (double)bits2f(0x40490fdbu));
    unsigned hi[5];   // a byte with its high bit set: every byte of every word
    memset(hi, 0xF0, sizeof hi);
    unsigned char hb[13];
    memset(hb, c + 0xfe, sizeof hb);
    printf("%x %x %x %x\n", hi[0], hi[4], hb[0], hb[12]);
    return 0;
}
