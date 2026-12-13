// kgen: random GPU kernels for a differential test (tests/gpu.sh).
//   kgen SEED COUNT > rk.c
// Each kernel mixes 32- and 64-bit integer arithmetic (signed and not),
// shifts, division, comparisons, branches, loops and exact float
// arithmetic (small integers), and writes 4 words per item: the same on
// every device, by C's rules (no undefined behaviour). tests/gpu/main.c
// runs them on Vulkan and the CPU and records them for the browsers.
#include <stdio.h>
#include <stdlib.h>

static unsigned long long rng;
static unsigned rnd(unsigned n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (unsigned)((rng >> 11) % n);
}
static int inloop;

static void eu(int d);
static void es(int d);
static void ew(int d);
static void ef(void);
static void ec(int d);

static void eu(int d)   // unsigned
{
    static char const *leaf[] = {"a", "b", "u0", "u1", "(unsigned)i", "(unsigned)s0"};
    static char const *bin[] = {"+", "-", "*", "&", "|", "^"};
    if (d <= 0 || rnd(4) == 0) {
        if (inloop && rnd(4) == 0) printf("(unsigned)k");
        else if (rnd(5) == 0) printf("%uu", rnd(3) ? rnd(100) : (unsigned)rng);
        else printf("%s", leaf[rnd(6)]);
        return;
    }
    switch (rnd(14)) {
    case 0: case 1: case 2: printf("("); eu(d - 1); printf(" %s ", bin[rnd(6)]); eu(d - 1); printf(")"); break;
    case 3: printf("("); eu(d - 1); printf(rnd(2) ? " << (" : " >> ("); eu(d - 1); printf(" & 31))"); break;
    case 4: printf("("); eu(d - 1); printf(rnd(2) ? " / (" : " %% ("); eu(d - 1); printf(" | 1))"); break;
    case 5: printf("("); ec(d - 1); printf(" ? "); eu(d - 1); printf(" : "); eu(d - 1); printf(")"); break;
    case 6: printf("(unsigned)"); ew(d - 1); break;
    case 7: printf("(unsigned)("); ew(d - 1); printf(" >> %u)", 1 + rnd(63)); break;
    case 8: printf("(unsigned)(int)"); ef(); break;
    case 9: printf("(unsigned)("); es(d - 1); printf(" >> ("); eu(d - 1); printf(" & 31))"); break;
    case 10: printf("(unsigned)("); es(d - 1); printf(" / ((int)("); eu(d - 1); printf(" & 255) | 1))"); break;
    case 11: printf("(unsigned)%s(", rnd(2) ? "__builtin_popcount" : rnd(2) ? "__builtin_clz" : "__builtin_ctz");
             eu(d - 1); printf(" | 1)"); break;
    case 12: printf("(unsigned)"); ec(d - 1); break;
    default: printf("(~"); eu(d - 1); printf(")"); break;
    }
}

static void es(int d)   // int
{
    if (d <= 0 || rnd(3) == 0) { printf(rnd(2) ? "s0" : "(int)a"); return; }
    printf("(int)"); eu(d - 1);
}

static void ew(int d)   // unsigned long long
{
    static char const *bin[] = {"+", "-", "*", "&", "|", "^"};
    if (d <= 0 || rnd(4) == 0) {
        switch (rnd(4)) {
        case 0: printf("w0"); break;
        case 1: printf("(unsigned long long)"); eu(0); break;
        case 2: printf("(unsigned long long)(long long)"); es(0); break;
        default: printf("%lluull", (unsigned long long)rng * 2654435761u); break;
        }
        return;
    }
    switch (rnd(9)) {
    case 0: case 1: case 2: printf("("); ew(d - 1); printf(" %s ", bin[rnd(6)]); ew(d - 1); printf(")"); break;
    case 3: printf("("); ew(d - 1); printf(rnd(2) ? " << (" : " >> ("); eu(d - 1); printf(" & 63))"); break;
    case 4: printf("(unsigned long long)((long long)"); ew(d - 1); printf(" >> ("); eu(d - 1); printf(" & 63))"); break;
    case 5: printf("("); ec(d - 1); printf(" ? "); ew(d - 1); printf(" : "); ew(d - 1); printf(")"); break;
    case 6: if (rnd(4) == 0) { printf("("); ew(d - 1); printf(" / ("); ew(d - 1); printf(" | 1))"); break; }
            /* fall through */
    case 7: printf("(unsigned long long)"); eu(d - 1); break;
    default: printf("(unsigned long long)(long long)"); es(d - 1); break;
    }
}

static void fleaf(void) { printf("(float)((int)("); eu(1); printf(" & 2047) - 1024)"); }
static void ef(void)   // a float holding an integer below 2^23: exact everywhere
{
    switch (rnd(4)) {
    case 0: fleaf(); break;
    case 1: printf("("); fleaf(); printf(" * "); fleaf(); printf(")"); break;
    case 2: printf("("); fleaf(); printf(" * "); fleaf(); printf(rnd(2) ? " + " : " - "); fleaf(); printf(" * "); fleaf(); printf(")"); break;
    default: printf("("); fleaf(); printf(rnd(2) ? " + " : " - "); fleaf(); printf(")"); break;
    }
}

static void ec(int d)   // a condition
{
    switch (rnd(8)) {
    case 0: printf("("); eu(d); printf(rnd(2) ? " < " : " == "); eu(d); printf(")"); break;
    case 1: printf("("); es(d); printf(" < "); es(d); printf(")"); break;
    case 2: printf("("); ew(d); printf(" < "); ew(d); printf(")"); break;
    case 3: printf("((long long)"); ew(d); printf(" < (long long)"); ew(d); printf(")"); break;
    case 4: printf("("); ef(); printf(" < "); ef(); printf(")"); break;
    case 5: if (d > 0) { printf("("); ec(d - 1); printf(rnd(2) ? " && " : " || "); ec(d - 1); printf(")"); break; }
            /* fall through */
    case 6: if (d > 0) { printf("!"); ec(d - 1); break; }
            /* fall through */
    default: printf("("); eu(d); printf(" > "); eu(d); printf(")"); break;
    }
}

static void stmt(int depth, int ind)
{
    printf("%*s", ind, "");
    switch (rnd(depth > 1 ? 5 : 7)) {
    case 0: printf("u%d = ", rnd(2)); eu(3); printf(";\n"); break;
    case 1: printf("s0 = "); es(3); printf(";\n"); break;
    case 2: printf("w0 = "); ew(3); printf(";\n"); break;
    case 3: printf("f0 = "); ef(); printf(";\n"); break;
    case 4: printf("u1 ^= "); eu(2); printf(";\n"); break;
    case 5:
        printf("if ("); ec(2); printf(") {\n");
        stmt(depth + 1, ind + 4); stmt(depth + 1, ind + 4);
        printf("%*s} else {\n", ind, ""); stmt(depth + 1, ind + 4);
        printf("%*s}\n", ind, "");
        break;
    default:
        if (inloop) { printf(";\n"); break; }
        printf("for (int k = 0; k < (int)(a & 7); k++) {\n");
        inloop = 1;
        stmt(depth + 1, ind + 4); stmt(depth + 1, ind + 4);
        inloop = 0;
        printf("%*s}\n", ind, "");
        break;
    }
}

int main(int argc, char **argv)
{
    if (argc < 3) { fprintf(stderr, "usage: kgen SEED COUNT > rk.c\n"); return 2; }
    rng = strtoull(argv[1], 0, 10) * 0x9e3779b97f4a7c15ull + 1;
    int count = atoi(argv[2]);
    printf("// random kernels: kgen %s %d\n#include \"gpu.h\"\n", argv[1], count);
    printf("typedef struct { unsigned *in, *out; int n; } rk_args;\n");
    for (int k = 0; k < count; k++) {
        printf("\n__kernel__ void rk%d(rk_args *p, int i)\n{\n", k);
        printf("    unsigned a = p->in[i], b = p->in[(i + 1) %% p->n], u0 = a ^ 0x5bd1e995u, u1 = b;\n");
        printf("    int s0 = (int)(a ^ b);\n    unsigned long long w0 = (unsigned long long)a << 32 | b;\n");
        printf("    float f0 = 0;\n");
        for (int n = 3 + (int)rnd(6); n > 0; n--) stmt(0, 4);
        printf("    p->out[i * 4] = u0 ^ u1;\n    p->out[i * 4 + 1] = (unsigned)s0;\n");
        printf("    p->out[i * 4 + 2] = (unsigned)w0 ^ (unsigned)(w0 >> 32);\n    p->out[i * 4 + 3] = (unsigned)(int)f0;\n}\n");
    }
    printf("\n");
    for (int k = 0; k < count; k++) printf("GPU_EXTERN(rk%d);\n", k);
    printf("gpu_fn const *const rk_fns[] = {");
    for (int k = 0; k < count; k++) printf("%sGPU_FN(rk%d)", k ? ", " : "", k);
    printf("};\nint const rk_count = %d;\n", count);
    return 0;
}
