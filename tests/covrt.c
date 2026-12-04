// A stand-in SanitizerCoverage runtime for tests/fuzzcov.sh: every hook
// anvil's instrumentation calls, checking what it is given. A program
// built with all of avcc's -fsanitize-coverage= kinds and this must print
// what it prints without them; a broken invariant goes to stderr, and the
// exit status is 99.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static uint8_t *cnt0, *cnt1;
static uintptr_t const *pc0, *pc1;
static uint32_t *grd0, *grd1;
static unsigned long ncalls;

static void bad(char const *what)
{
    fprintf(stderr, "covrt: %s\n", what);
    _exit(99);
}

void __sanitizer_cov_8bit_counters_init(uint8_t *a, uint8_t *b)
{
    if (a >= b) bad("8bit counters: empty");
    if (cnt0 && cnt0 != a) bad("8bit counters: two ranges");
    cnt0 = a, cnt1 = b;
}

void __sanitizer_cov_pcs_init(uintptr_t const *a, uintptr_t const *b)
{
    if (a >= b || (b - a) % 2) bad("pcs: bad range");
    pc0 = a, pc1 = b;
}

void __sanitizer_cov_trace_pc_guard_init(uint32_t *a, uint32_t *b)
{
    if (a >= b) bad("guards: empty");
    if (*a) return;   // seen (each module's constructor passes them all)
    uint32_t n = 0;
    for (uint32_t *g = a; g < b; g++) *g = ++n;
    grd0 = a, grd1 = b;
}

void __sanitizer_cov_trace_pc_guard(uint32_t *g)
{
    if (g < grd0 || g >= grd1 || *g != (uint32_t)(g - grd0) + 1) bad("guard: not one of the range's");
    ncalls++;
}

#define CMP(n, t) \
    void __sanitizer_cov_trace_cmp##n(t a, t b) { (void)a; (void)b; ncalls++; } \
    void __sanitizer_cov_trace_const_cmp##n(t a, t b) { (void)a; (void)b; ncalls++; }
CMP(1, uint8_t) CMP(2, uint16_t) CMP(4, uint32_t) CMP(8, uint64_t)

void __sanitizer_cov_trace_switch(uint64_t v, uint64_t *c)
{
    (void)v;
    if (c[1] != 8 && c[1] != 16 && c[1] != 32 && c[1] != 64) bad("switch: width");
    for (uint64_t i = 3; i < c[0] + 2; i++) if (c[i - 1] >= c[i]) bad("switch: cases not ascending");
    for (uint64_t i = 2; c[1] < 64 && i < c[0] + 2; i++) if (c[i] >> c[1]) bad("switch: case wider than the value");
    ncalls++;
}

void __sanitizer_cov_trace_div4(uint32_t d) { (void)d; ncalls++; }
void __sanitizer_cov_trace_div8(uint64_t d) { (void)d; ncalls++; }
void __sanitizer_cov_trace_gep(uintptr_t i) { (void)i; ncalls++; }
void __sanitizer_cov_trace_pc_indir(uintptr_t c) { if (!c) bad("indirect call of 0"); ncalls++; }

// at exit: the tables agree, and something ran
__attribute__((destructor)) static void check(void)
{
    if (!cnt0 && !grd0) bad("no constructor ran");
    if (cnt0 && pc0 && pc1 - pc0 != 2 * (cnt1 - cnt0)) bad("pcs and counters differ in number");
    unsigned long hit = 0;
    for (uint8_t *c = cnt0; c && c < cnt1; c++) hit += *c != 0;
    if (cnt0 && !hit) bad("no counter counted");
    for (uintptr_t const *p = pc0; p && p < pc1; p += 2) if (!p[0] || p[1] > 1) bad("pcs: a bad entry");
    if (getenv("COVRT_STATS")) fprintf(stderr, "covrt: %ld counters, %lu hit, %lu hook calls\n",
                                       (long)(cnt1 - cnt0), hit, ncalls);
}
