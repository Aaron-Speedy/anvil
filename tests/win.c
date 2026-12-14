// win: Windows x64 cases that need Windows itself, in two halves. Built
// by the host's cc, it makes the anvil half (functions below, for
// AV_X86_64_WIN); built by x86_64-w64-mingw32-gcc with -DWINC, the C half
// calls them and checks the results, printing "win ok" at the end:
// - unwinding: RtlVirtualUnwind walks from a C callback up through deep
//   anvil frames (large ones, with alloca, callee-saved registers of
//   both kinds in use) to main; longjmp (which unwinds, as msvcrt's
//   does) jumps across them
// - xmm6-15 and rbx, rsi, rdi, r12-15 survive anvil code that uses them
// - varargs: anvil calling snprintf with floats, a variadic anvil
//   function handing its va_list to vsnprintf; qsort calling back
//
//   win o OUT.obj             the anvil half as an object
//   win x OUT.exe C.o LIBS... linked by anvil
#ifndef WINC
// (anvil.h's implementation is linked in: anvil_o in tests/lib.sh; to build
// this file alone, add -DANVIL_IMPLEMENTATION)
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static av_module *M;
static av_fn *F;
#define I64(v) av_int(F, AV_I64, v)
#define I32(v) av_int(F, AV_I32, v)
#define D(v) av_float(F, AV_F64, v)
#define SYM(s) av_sym(F, AV_S(s))

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    av_arena a = av_newarena(1 << 22);
    M = av_new(&a);
    av_target(M, AV_X86_64_WIN);
    if (getenv("ANVIL_OPT")) av_optlevel(M, atoi(getenv("ANVIL_OPT")));

    // i64 a_deep(i64 n, i64 (*cb)(void)): n frames, each large, with an
    // alloca and values of both kinds live across the call; then cb()
    F = av_func(M, AV_S("a_deep"), AV_I64);
    av_symflags(M, AV_S("a_deep"), AV_NOINLINE);
    av_val n = av_param(F, AV_I64), cb = av_param(F, AV_PTR);
    av_val big = av_local(F, av_array(M, AV_I64, 1200));
    av_store(F, av_index(F, big, AV_I64, I64(1199)), n);
    av_val p = av_alloca(F, av_add(F, av_mul(F, n, I64(700)), I64(16)), 16);
    av_store(F, p, av_mul(F, n, I64(3)));
    av_val iv[8], fv[10];
    for (int k = 0; k < 8; k++) iv[k] = av_add(F, av_mul(F, n, I64(k + 3)), I64(k));
    for (int k = 0; k < 10; k++) fv[k] = av_mul(F, av_cast(F, AV_F64, n), D(k + 0.25));
    av_val r = av_var(F, AV_I64);
    av_if(F, av_eq(F, n, I64(0)));
        av_set(F, r, av_call(F, cb, AV_I64, 0, 0));
    av_else(F);
        av_set(F, r, av_call(F, SYM("a_deep"), AV_I64, AV_ARGS(av_sub(F, n, I64(1)), cb)));
    av_end(F);
    for (int k = 0; k < 8; k++) av_set(F, r, av_add(F, r, iv[k]));
    for (int k = 0; k < 10; k++) av_set(F, r, av_add(F, r, av_cast(F, AV_I64, fv[k])));
    av_set(F, r, av_add(F, r, av_load(F, AV_I64, p)));
    av_ret(F, av_add(F, r, av_load(F, AV_I64, av_index(F, big, AV_I64, I64(1199)))));

    // double a_xmm(double x): uses every float register it can
    F = av_func(M, AV_S("a_xmm"), AV_F64);
    av_val x = av_param(F, AV_F64);
    av_val v[16];
    for (int k = 0; k < 16; k++) v[k] = av_add(F, av_mul(F, x, D(k + 1)), D(k));
    av_val s = D(0);
    for (int k = 0; k < 16; k++) s = av_add(F, s, av_mul(F, v[k], v[15 - k]));
    av_ret(F, s);

    // i64 a_int(i64 x): every integer register it can
    F = av_func(M, AV_S("a_int"), AV_I64);
    x = av_param(F, AV_I64);
    av_val w[14];
    for (int k = 0; k < 14; k++) w[k] = av_add(F, av_mul(F, x, I64(k + 1)), I64(k));
    av_val t = I64(0);
    for (int k = 0; k < 14; k++) t = av_add(F, t, av_mul(F, w[k], w[13 - k]));
    av_ret(F, t);

    // void a_fmt(char *buf): snprintf with floats among the arguments
    F = av_func(M, AV_S("a_fmt"), AV_VOID);
    av_val buf = av_param(F, AV_PTR);
    av_call(F, SYM("snprintf"), AV_I32, AV_ARGS(buf, I64(100), av_string(F, AV_S("%d %.3f %s %lld %.2f")),
            I32(42), D(3.14159), av_string(F, AV_S("str")), I64(1LL << 40), D(2.5)));
    av_ret(F, AV_NONE);

    // int a_vfmt(char *buf, char const *fmt, ...): vsnprintf with our va_list
    F = av_func(M, AV_S("a_vfmt"), AV_I32);
    buf = av_param(F, AV_PTR);
    av_val fmt = av_param(F, AV_PTR);
    av_variadic(F);
    av_val ap = av_local(F, AV_VALIST);
    av_vastart(F, ap);
    av_val first = av_vaarg(F, AV_I32, ap);   // the first is ours
    av_val n2 = av_call(F, SYM("vsnprintf"), AV_I32, AV_ARGS(buf, I64(100), fmt, av_load(F, AV_PTR, ap)));
    av_ret(F, av_add(F, n2, av_mul(F, first, I32(1000))));

    // int a_cmp(int const *a, int const *b): for qsort
    F = av_func(M, AV_S("a_cmp"), AV_I32);
    av_val pa = av_param(F, AV_PTR), pb = av_param(F, AV_PTR);
    av_val ia = av_load(F, AV_I32, pa), ib = av_load(F, AV_I32, pb);
    av_ret(F, av_sub(F, av_gt(F, ia, ib), av_lt(F, ia, ib)));

    // void a_jmp(i64 n, void *jb): frames down to c_longjmp(jb)
    F = av_func(M, AV_S("a_jmp"), AV_VOID);
    av_symflags(M, AV_S("a_jmp"), AV_NOINLINE);
    n = av_param(F, AV_I64);
    av_val jb = av_param(F, AV_PTR);
    av_val keep = av_local(F, av_array(M, AV_I64, 600));
    av_store(F, keep, n);
    av_if(F, av_eq(F, n, I64(0)));
        av_call(F, SYM("c_longjmp"), AV_VOID, AV_ARGS(jb));
    av_end(F);
    av_call(F, SYM("a_jmp"), AV_VOID, AV_ARGS(av_sub(F, n, I64(1)), jb));
    av_store(F, SYM("c_after"), av_load(F, AV_I64, keep));   // never reached
    av_ret(F, AV_NONE);

    if (av_printerrors(M)) return 3;
    if (argv[1][0] == 'o') {
        av_str o = av_object(&a, M);
        return !o.data ? av_printerrors(M), 3 : !av_writefile(argv[2], o, 0);
    }
    av_str objs[8];
    int no = 0;
    for (int k = 3; k < argc && no < 8; k++) objs[no++] = av_readfile(&a, argv[k]);
    av_linkopts lo = {objs, no, 0, 0, {0, 0}, {0, 0}};
    av_str exe = av_link(&a, M, &lo);
    return !exe.data ? av_printerrors(M), 3 : !av_writefile(argv[2], exe, 1);
}

#else   // the C half, for Windows
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <setjmp.h>
#include <stdarg.h>

long long a_deep(long long, long long (*)(void));
double a_xmm(double);
long long a_int(long long);
void a_fmt(char *);
int a_vfmt(char *, char const *, ...);
int a_cmp(void const *, void const *);
void a_jmp(long long, void *);
long long c_after;
int main(void);

static int bad;
static void check(int ok, char const *what) { if (!ok) { printf("FAIL: %s\n", what); bad = 1; } }

// walk the stack from here: frames in a_deep, then main
static long long walk(void)
{
    CONTEXT c;
    RtlCaptureContext(&c);
    int deep = 0, inmain = 0;
    for (int k = 0; k < 64 && c.Rip; k++) {
        DWORD64 base;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(c.Rip, &base, 0);
        if (!fn) {   // a leaf: the return address is at rsp
            c.Rip = *(DWORD64 *)c.Rsp;
            c.Rsp += 8;
            continue;
        }
        if (base + fn->BeginAddress == (DWORD64)(void *)a_deep) deep++;
        if (base + fn->BeginAddress == (DWORD64)(void *)main) { inmain = 1; break; }
        void *hd;
        DWORD64 est;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, fn, &c, &hd, &est, 0);
    }
    return deep * 1000 + inmain;
}

static jmp_buf jbuf;
void c_longjmp(void *jb) { longjmp(*(jmp_buf *)jb, 7); }

static double in6[10], out6[10];
static long long ini[7], outi[7];
static double xmmcall(double x)
{
    double r;
    for (int k = 0; k < 10; k++) in6[k] = k * 1.5 + 0.25;
    __asm__ volatile(
        "movsd 0(%%rbx), %%xmm6\n\tmovsd 8(%%rbx), %%xmm7\n\tmovsd 16(%%rbx), %%xmm8\n\t"
        "movsd 24(%%rbx), %%xmm9\n\tmovsd 32(%%rbx), %%xmm10\n\tmovsd 40(%%rbx), %%xmm11\n\t"
        "movsd 48(%%rbx), %%xmm12\n\tmovsd 56(%%rbx), %%xmm13\n\tmovsd 64(%%rbx), %%xmm14\n\t"
        "movsd 72(%%rbx), %%xmm15\n\t"
        "movsd %[x], %%xmm0\n\tsub $32, %%rsp\n\tcall a_xmm\n\tadd $32, %%rsp\n\tmovsd %%xmm0, %[r]\n\t"
        "movsd %%xmm6, 0(%%rsi)\n\tmovsd %%xmm7, 8(%%rsi)\n\tmovsd %%xmm8, 16(%%rsi)\n\t"
        "movsd %%xmm9, 24(%%rsi)\n\tmovsd %%xmm10, 32(%%rsi)\n\tmovsd %%xmm11, 40(%%rsi)\n\t"
        "movsd %%xmm12, 48(%%rsi)\n\tmovsd %%xmm13, 56(%%rsi)\n\tmovsd %%xmm14, 64(%%rsi)\n\t"
        "movsd %%xmm15, 72(%%rsi)"
        : [r]"=m"(r) : "b"(in6), "S"(out6), [x]"m"(x)
        : "rax", "rcx", "rdx", "r8", "r9", "r10", "r11", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5",
          "xmm6", "xmm7", "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15", "memory");
    return r;
}

static long long intcall(long long x)
{
    long long r;
    for (int k = 0; k < 7; k++) ini[k] = 0x1111111111LL * (k + 1);
    __asm__ volatile(
        "push %%rbp\n\tpush %%rax\n\t"
        "mov 0(%%rax), %%rbx\n\tmov 8(%%rax), %%rsi\n\tmov 16(%%rax), %%rdi\n\tmov 24(%%rax), %%r12\n\t"
        "mov 32(%%rax), %%r13\n\tmov 40(%%rax), %%r14\n\tmov 48(%%rax), %%r15\n\t"
        "mov %[x], %%rcx\n\tsub $32, %%rsp\n\tcall a_int\n\tadd $32, %%rsp\n\tmov %%rax, %%rdx\n\tpop %%rax\n\t"
        "mov %%rbx, 56(%%rax)\n\tmov %%rsi, 64(%%rax)\n\tmov %%rdi, 72(%%rax)\n\tmov %%r12, 80(%%rax)\n\t"
        "mov %%r13, 88(%%rax)\n\tmov %%r14, 96(%%rax)\n\tmov %%r15, 104(%%rax)\n\tpop %%rbp\n\t"
        : "=d"(r) : "a"(ini), [x]"m"(x)
        : "rcx", "rbx", "rsi", "rdi", "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15", "memory",
          "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5");
    return r;
}

int main(void)
{
    // the expected value of a_deep(n, walk): walk's, plus each frame's sum
    long long want = 0;
    for (long long n = 0; n <= 6; n++) {
        for (int k = 0; k < 8; k++) want += n * (k + 3) + k;
        for (int k = 0; k < 10; k++) want += (long long)(n * (k + 0.25));
        want += 3 * n + n;
    }
    long long got = a_deep(6, walk);
    check(got - want == 7 * 1000 + 1, "unwinding through a_deep");
    if (got - want != 7001) printf("  walk gave %lld\n", got - want);
    volatile int jumped = 0;
    if (setjmp(jbuf) == 0) a_jmp(5, &jbuf);
    else jumped = 1;
    check(jumped && !c_after, "longjmp across anvil frames");
    double x = xmmcall(1.5), xs = 0;
    for (int k = 0; k < 16; k++) xs += (1.5 * (k + 1) + k) * (1.5 * (16 - k) + 15 - k);
    check(x == xs, "a_xmm's result");
    for (int k = 0; k < 10; k++) check(in6[k] == out6[k], "xmm6-15 kept");
    long long y = intcall(3), ys = 0;
    for (int k = 0; k < 14; k++) ys += (3LL * (k + 1) + k) * (3LL * (14 - k) + 13 - k);
    check(y == ys, "a_int's result");
    for (int k = 0; k < 7; k++) check(ini[k] == ini[7 + k], "rbx, rsi, rdi, r12-15 kept");
    char buf[100];
    a_fmt(buf);
    check(!strcmp(buf, "42 3.142 str 1099511627776 2.50"), "snprintf from anvil");
    int r = a_vfmt(buf, "%d|%.1f|%s|%c", 9, 17, 0.5, "x", 'q');
    check(!strcmp(buf, "17|0.5|x|q") && r == 9000 + 10, "vsnprintf with anvil's va_list");
    int arr[9] = {5, -3, 9, 0, 2, 2, -8, 7, 1};
    qsort(arr, 9, sizeof(int), a_cmp);
    for (int k = 1; k < 9; k++) check(arr[k - 1] <= arr[k], "qsort with an anvil comparator");
    puts(bad ? "win FAILED" : "win ok");
    return bad;
}
#endif
