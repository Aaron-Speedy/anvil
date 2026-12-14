// api: checks of API features one by one, in the JIT, from several threads.
// tests/run.sh builds it with -fsanitize=thread (modules compiled in
// parallel threads must share nothing) and runs it; it prints "api ok".
// With the argument oom it also fails allocations at every point (run.sh:
// under ASan and UBSan).
//   cc -O1 -g -rdynamic -fsanitize=thread -DANVIL_IMPLEMENTATION -o api tests/api.c -lm && ./api
// (anvil.h's implementation is linked in: anvil_o in tests/lib.sh; to build
// this file alone, add -DANVIL_IMPLEMENTATION)
#define ANVIL_HOSTED
#include "../anvil.h"
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

// libgcc's frame registry locks with its own mutex, which TSan cannot see
char const *__tsan_default_suppressions(void);
char const *__tsan_default_suppressions(void) { return "called_from_lib:libgcc_s.so.1\n"; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                           printf(__VA_ARGS__); printf("\n"); } } while (0)

// the host's thread-locals, reached from JIT code (needs -rdynamic)
__thread long hosttls = 5;
__thread char hostbuf[64];

static av_jit *jit(av_arena *a, av_module *m, int level)
{
    av_optlevel(m, level);
    av_jit *j = av_jit_new(a, m, 0, 0);
    if (!j) av_printerrors(m);
    return j;
}

// A module of a few functions: a loop, calls, the host's thread-locals.
static void build(av_module *m)
{
    av_fn *f = av_func(m, AV_S("sumsq"), AV_I64);   // sum of i*i for i < n
    av_val n = av_param(f, AV_I64);
    av_val s = av_var(f, AV_I64), i = av_var(f, AV_I64);
    av_set(f, s, av_int(f, AV_I64, 0));
    av_set(f, i, av_int(f, AV_I64, 0));
    av_loop(f);
        av_breakif(f, av_ge(f, i, n));
        av_set(f, s, av_add(f, s, av_mul(f, i, i)));
        av_set(f, i, av_add(f, i, av_int(f, AV_I64, 1)));
    av_end(f);
    av_ret(f, s);

    // tlsadd(k): hosttls += k; hostbuf[k & 63] = k; return hosttls
    f = av_func(m, AV_S("tlsadd"), AV_I64);
    av_val k = av_param(f, AV_I64);
    av_val p = av_sym(f, AV_S("hosttls"));
    av_val v = av_add(f, av_load(f, AV_I64, p), k);
    av_store(f, p, v);
    av_val b = av_index(f, av_sym(f, AV_S("hostbuf")), AV_U8,
                        av_and(f, k, av_int(f, AV_I64, 63)));
    av_store(f, b, av_cast(f, AV_U8, k));
    av_ret(f, av_load(f, AV_I64, av_sym(f, AV_S("hosttls"))));
    av_symflags(m, AV_S("hosttls"), AV_TLS);
    av_symflags(m, AV_S("hostbuf"), AV_TLS);

    // many(6 integers, 8 doubles, chain): every parameter in a register
    f = av_func(m, AV_S("many"), AV_F64);
    av_val c = av_chain(f);
    av_val acc = av_var(f, AV_F64);
    av_val ip[6], fp[8];
    for (int q = 0; q < 6; q++) ip[q] = av_param(f, AV_I64);
    for (int q = 0; q < 8; q++) fp[q] = av_param(f, AV_F64);
    av_set(f, acc, av_cast(f, AV_F64, av_load(f, AV_I64, c)));
    for (int q = 0; q < 6; q++)
        av_set(f, acc, av_add(f, av_mul(f, acc, av_float(f, AV_F64, 2)), av_cast(f, AV_F64, ip[q])));
    for (int q = 0; q < 8; q++)
        av_set(f, acc, av_add(f, av_mul(f, acc, av_float(f, AV_F64, 2)), fp[q]));
    av_ret(f, acc);

    f = av_func(m, AV_S("callmany"), AV_F64);   // callmany(chain value)
    av_val cv = av_param(f, AV_I64);
    av_val cell = av_local(f, AV_I64);
    av_store(f, cell, cv);
    av_val args[14];
    for (int q = 0; q < 6; q++) args[q] = av_int(f, AV_I64, q + 1);
    for (int q = 0; q < 8; q++) args[6 + q] = av_float(f, AV_F64, q + 7);
    av_ret(f, av_callc(f, av_sym(f, AV_S("many")), cell, AV_F64, 14, args));
}

static double manywant(long c)
{
    double acc = (double)c;
    for (int q = 0; q < 14; q++) acc = acc * 2 + (q + 1);
    return acc;
}

static void *worker(void *arg)
{
    long id = (long)arg;
    for (int round = 0; round < 3; round++) {
        int level = round;
        av_arena a = av_newarena(1 << 16);
        av_module *m = av_new(&a);
        if (round == 2) av_hostthreads(m, 3);   // threads inside one module too
        build(m);
        av_jit *j = jit(&a, m, level);
        if (!j) { fails++; av_freechain(&a); continue; }
        long (*sumsq)(long) = (long (*)(long))av_jit_fn(j, AV_S("sumsq"));
        long (*tlsadd)(long) = (long (*)(long))av_jit_fn(j, AV_S("tlsadd"));
        double (*callmany)(long) = (double (*)(long))av_jit_fn(j, AV_S("callmany"));
        CHECK(sumsq(100 + id) == (99 + id) * (100 + id) * (199 + 2*id) / 6, "sumsq -O%d", level);
        long before = hosttls;
        CHECK(tlsadd(id + 1) == before + id + 1 && hosttls == before + id + 1, "host TLS -O%d", level);
        CHECK(hostbuf[(id + 1) & 63] == (char)(id + 1), "host TLS array -O%d", level);
        CHECK(callmany(id) == manywant(id), "15 register parameters -O%d", level);
        av_str o = av_object(&a, m);   // the object writer too
        CHECK(o.len > 0, "av_object -O%d", level);
        av_jit_free(j);
        av_freechain(&a);
    }
    return 0;
}

// Overflow-checked arithmetic against gcc's builtins: for each operation
// and type, a function of (a, b, &result) returning the flag, one with
// the flag fused into a branch, and the same with constant operands.
static av_val (*const ovfops[6])(av_fn *, av_val, av_val, av_val *) = {
    av_addo, av_subo, av_mulo, av_uaddo, av_usubo, av_umulo,
};
static av_type const ovftypes[] = {AV_I8, AV_U8, AV_I16, AV_U16, AV_I32, AV_I64, AV_I128};

static int want_ovf(int op, av_type t, long long a, long long b, long long *r)
{
    // operands as the type holds them (small types, I32 sign-extended)
    __int128 x = a, y = b, z;
    int o = 0;
    switch (op % 3) {
    case 0: z = x + y; break;
    case 1: z = x - y; break;
    default: z = x * y; break;
    }
    if (t == AV_I8 || t == AV_U8 || t == AV_I16 || t == AV_U16) {   // their own range
        int u = t == AV_U8 || t == AV_U16, w = t == AV_I8 || t == AV_U8 ? 8 : 16;
        __int128 lo = u ? 0 : -((__int128)1 << (w - 1)), hi = u ? ((__int128)1 << w) - 1 : -lo - 1;
        *r = (long long)z;
        return z < lo || z > hi;
    }
    if (op >= 3) {   // unsigned: the operands as unsigned values of the type
        unsigned __int128 m = t == AV_I128 ? ~(unsigned __int128)0 : t == AV_I64 ? 0xffffffffffffffffull
                            : t == AV_I32 ? 0xffffffffull : t == AV_I16 || t == AV_U16 ? 0xffff : 0xff;
        unsigned __int128 ux = (unsigned __int128)x & m, uy = (unsigned __int128)y & m, uz;
        switch (op % 3) {
        case 0: uz = ux + uy; o = uz > m || uz < ux; break;
        case 1: uz = ux - uy; o = ux < uy; break;
        default: uz = ux * uy; o = uy && uz / uy != ux; o |= uz > m; break;
        }
        z = (__int128)(uz & m);
    } else {
        __int128 lo = t == AV_I64 ? INT64_MIN : t == AV_I32 ? INT32_MIN : t == AV_I16 || t == AV_U16 ? -32768 : -128;
        __int128 hi = -(lo + 1);
        if (t == AV_I128) {   // add and sub only: by the signs
            unsigned __int128 ux = (unsigned __int128)x, uy = (unsigned __int128)y;
            unsigned __int128 uz = op == 0 ? ux + uy : ux - uy;
            o = op == 0 ? (__int128)((ux ^ uz) & (uy ^ uz)) < 0 : (__int128)((ux ^ uy) & (ux ^ uz)) < 0;
            z = (__int128)uz;
        } else {
            o = z < lo || z > hi;
        }
    }
    *r = (long long)z;   // compared after the type's own wrapping, below
    return o;
}

static long long wrap(av_type t, long long v)
{
    switch (t) {
    case AV_I8: return (signed char)v;
    case AV_U8: return (unsigned char)v;
    case AV_I16: return (short)v;
    case AV_U16: return (unsigned short)v;
    case AV_I32: return (int)v;
    default: return v;
    }
}

static void overflow(void)
{
    static long long const vals[] = {0, 1, -1, 2, 3, 100, 127, 128, -128, 255, 256, 32767, -32768,
        65535, 0x7fffffff, -0x7fffffffLL - 1, 0xffffffffLL, 0x100000000LL, 0x7fffffffffffffffLL,
        -0x7fffffffffffffffLL - 1, -2, 0x123456789LL, 3037000500LL};
    enum { NV = sizeof vals / sizeof vals[0] };
    for (int level = 0; level < 3; level++) {
        av_arena a = av_newarena(1 << 16);
        av_module *m = av_new(&a);
        av_hostthreads(m, 4);   // many functions: optimized and generated on threads
        char name[64];
        for (int op = 0; op < 6; op++) {
            for (int ti = 0; ti < 7; ti++) {
                av_type t = ovftypes[ti];
                if (t == AV_I128 && op % 3 == 2) continue;
                av_type at = t == AV_I128 ? AV_I64 : t;   // I128 from I64 arguments
                snprintf(name, sizeof name, "ovf%d_%d", op, ti);
                av_fn *f = av_func(m, (av_str){name, (ptrdiff_t)strlen(name)}, AV_I32);
                av_val x = av_param(f, at), y = av_param(f, at), rp = av_param(f, AV_PTR), flag;
                if (t == AV_I128) { x = av_cast(f, t, x); y = av_cast(f, t, y); }
                av_val r = ovfops[op](f, x, y, &flag);
                av_store(f, rp, av_cast(f, AV_I64, r));
                av_ret(f, flag);
                snprintf(name, sizeof name, "br%d_%d", op, ti);   // the flag as a branch
                f = av_func(m, (av_str){name, (ptrdiff_t)strlen(name)}, AV_I32);
                x = av_param(f, at), y = av_param(f, at);
                if (t == AV_I128) { x = av_cast(f, t, x); y = av_cast(f, t, y); }
                ovfops[op](f, x, y, &flag);
                av_if(f, flag); av_ret(f, av_int(f, AV_I32, 7)); av_end(f);
                av_ret(f, av_int(f, AV_I32, 3));
            }
        }
        // constants: every pair for I32 and I64 add and mul, folded at -O1
        for (int op = 0; op < 6; op++) {
            for (int ti = 4; ti < 6; ti++) {
                snprintf(name, sizeof name, "k%d_%d", op, ti);
                av_fn *f = av_func(m, (av_str){name, (ptrdiff_t)strlen(name)}, AV_I64);
                av_val acc = av_var(f, AV_I64);
                av_set(f, acc, av_int(f, AV_I64, 0));
                for (int i = 0; i < NV; i++) {
                    for (int j = 0; j < NV; j += 3) {
                        av_val flag;
                        ovfops[op](f, av_int(f, ovftypes[ti], vals[i]), av_int(f, ovftypes[ti], vals[j]), &flag);
                        av_set(f, acc, av_add(f, av_add(f, acc, acc), av_cast(f, AV_I64, flag)));
                    }
                }
                av_ret(f, acc);
            }
        }
        av_jit *j = jit(&a, m, level);
        if (!j) { fails++; av_freechain(&a); continue; }
        for (int op = 0; op < 6; op++) {
            for (int ti = 0; ti < 7; ti++) {
                av_type t = ovftypes[ti];
                if (t == AV_I128 && op % 3 == 2) continue;
                snprintf(name, sizeof name, "ovf%d_%d", op, ti);
                int (*fn)(long long, long long, long long *) = (int (*)(long long, long long, long long *))
                    av_jit_fn(j, (av_str){name, (ptrdiff_t)strlen(name)});
                snprintf(name, sizeof name, "br%d_%d", op, ti);
                int (*br)(long long, long long) = (int (*)(long long, long long))
                    av_jit_fn(j, (av_str){name, (ptrdiff_t)strlen(name)});
                for (int i = 0; i < NV; i++) {
                    for (int k = 0; k < NV; k++) {
                        long long x = wrap(t, vals[i]), y = wrap(t, vals[k]), got, want;
                        int o = want_ovf(op, t, x, y, &want);
                        want = wrap(t, want);
                        int go = fn(x, y, &got);
                        CHECK(go == o && got == want, "-O%d op %d type %d: %lld, %lld gave %lld %d, want %lld %d",
                              level, op, ti, x, y, got, go, want, o);
                        CHECK(br(x, y) == (o ? 7 : 3), "-O%d branch op %d type %d: %lld, %lld", level, op, ti, x, y);
                    }
                }
            }
        }
        for (int op = 0; op < 6; op++) {
            for (int ti = 4; ti < 6; ti++) {
                snprintf(name, sizeof name, "k%d_%d", op, ti);
                long (*fn)(void) = (long (*)(void))av_jit_fn(j, (av_str){name, (ptrdiff_t)strlen(name)});
                unsigned long acc = 0;   // wraps, as the generated code's does
                long long r;
                for (int i = 0; i < NV; i++)
                    for (int k = 0; k < NV; k += 3)
                        acc = acc + acc + (unsigned long)want_ovf(op, ovftypes[ti], wrap(ovftypes[ti], vals[i]), wrap(ovftypes[ti], vals[k]), &r);
                CHECK((unsigned long)fn() == acc, "-O%d constants op %d type %d", level, op, ti);
            }
        }
        av_jit_free(j);
        av_freechain(&a);
    }
}

// Float operations, min and max, popcount, ctz and clz against C's, on
// the baseline CPU (libm calls, bit sums) and on this one (instructions),
// with operands as arguments and as constants (folded).
static double const fv[] = {0.0, -0.0, 0.5, -0.5, 1.5, -1.5, 2.5, -2.5, 0.49999999999999994,
    -0.49999999999999994, 1e300, -1e-300, 4503599627370495.5, -4503599627370497.0, 1e16, 3.7, -3.7,
    1.0/0.0, -1.0/0.0, 0.0/0.0, 2.0, 0.25};
enum { NF = sizeof fv / sizeof fv[0] };
static long long const iv[] = {0, 1, -1, 7, -7, 0x7fffffff, -0x7fffffffLL - 1, 0x80000000LL,
    0x7fffffffffffffffLL, -0x7fffffffffffffffLL - 1, 0x123456789abcdefLL, 255, -256};
enum { NI = sizeof iv / sizeof iv[0] };

static int same(double x, double y) { return memcmp(&x, &y, 8) == 0 || (x != x && y != y); }
static int samef(float x, float y) { return memcmp(&x, &y, 4) == 0 || (x != x && y != y); }
static int samel(long double x, long double y) { return memcmp(&x, &y, 10) == 0 || (x != x && y != y); }

static double cfun(int op, double x, double y, double z)
{
    switch (op) {
    case 0: return sqrt(x);  case 1: return fabs(x);  case 2: return floor(x);
    case 3: return ceil(x);  case 4: return trunc(x); case 5: return round(x);
    case 6: return rint(x);  case 7: return fmin(x, y); case 8: return fmax(x, y);
    case 9: return copysign(x, y); default: return fma(x, y, z);
    }
}

static av_val afun(av_fn *f, int op, av_val x, av_val y, av_val z)
{
    static av_val (*const un[7])(av_fn *, av_val) = {av_sqrt, av_fabs, av_floor, av_ceil, av_trunc, av_round, av_rint};
    if (op < 7) return un[op](f, x);
    if (op == 7) return av_min(f, x, y);
    if (op == 8) return av_max(f, x, y);
    if (op == 9) return av_copysign(f, x, y);
    return av_fma(f, x, y, z);
}

static void floatops(void)
{
    static av_type const ft[] = {AV_F64, AV_F32, AV_F80};
    for (int cpu = 0; cpu < 2; cpu++) {
        for (int level = 0; level < 3; level++) {
            av_arena a = av_newarena(1 << 16);
            av_module *m = av_new(&a);
            av_cpu(m, cpu ? av_hostcpu() : 0);
            char name[32];
            for (int op = 0; op < 11; op++) {
                for (int ti = 0; ti < 3; ti++) {
                    snprintf(name, sizeof name, "f%d_%d", op, ti);
                    av_fn *f = av_func(m, (av_str){name, (ptrdiff_t)strlen(name)}, AV_VOID);
                    av_val p = av_param(f, AV_PTR), rp = av_param(f, AV_PTR);
                    av_type t = ft[ti];
                    int sz = ti == 0 ? 8 : ti == 1 ? 4 : 16;
                    av_val x = av_load(f, t, p), y = av_load(f, t, av_add(f, p, av_int(f, AV_I64, sz)));
                    av_val z = av_load(f, t, av_add(f, p, av_int(f, AV_I64, 2*sz)));
                    av_store(f, rp, afun(f, op, x, y, z));
                    av_ret(f, AV_NONE);
                }
            }
            // F64 constants: results stored to an array, folded at -O1
            av_fn *f = av_func(m, AV_S("fconst"), AV_VOID);
            av_val rp = av_param(f, AV_PTR);
            int nk = 0;
            for (int op = 0; op < 10; op++)
                for (int i = 0; i < NF; i++)
                    for (int k = 0; k < (op >= 7 ? NF : 1); k += 3)
                        av_store(f, av_add(f, rp, av_int(f, AV_I64, 8*nk++)),
                                 afun(f, op, av_float(f, AV_F64, fv[i]), av_float(f, AV_F64, fv[k]), AV_NONE));
            av_ret(f, AV_NONE);
            // integers: min, max, umin, umax, popcount, ctz, clz
            for (int w = 0; w < 2; w++) {
                av_type t = w ? AV_I64 : AV_I32;
                snprintf(name, sizeof name, "iops%d", w);
                f = av_func(m, (av_str){name, (ptrdiff_t)strlen(name)}, AV_VOID);
                av_val x = av_param(f, t), y = av_param(f, t), r = av_param(f, AV_PTR);
                av_val res[7] = {av_min(f, x, y), av_max(f, x, y), av_umin(f, x, y), av_umax(f, x, y),
                                 av_popcount(f, x), av_ctz(f, x), av_clz(f, x)};
                for (int q = 0; q < 7; q++) av_store(f, av_add(f, r, av_int(f, AV_I64, 8*q)), av_cast(f, AV_I64, res[q]));
                av_ret(f, AV_NONE);
            }
            av_jit *j = jit(&a, m, level);
            if (!j) { fails++; av_freechain(&a); continue; }
            for (int op = 0; op < 11; op++) {
                for (int ti = 0; ti < 3; ti++) {
                    snprintf(name, sizeof name, "f%d_%d", op, ti);
                    void (*fn)(void *, void *) = (void (*)(void *, void *))av_jit_fn(j, (av_str){name, (ptrdiff_t)strlen(name)});
                    for (int i = 0; i < NF; i++) {
                        for (int k = 0; k < (op >= 7 ? NF : 1); k++) {
                            double x = fv[i], y = fv[k], z = fv[(i + k) % NF];
                            if (op == 6 && ti == 1 && (x > 1e30 || x < -1e30)) continue;   // not a float
                            if (ti == 0) {
                                double in[3] = {x, y, z}, out;
                                fn(in, &out);
                                CHECK(same(out, cfun(op, x, y, z)), "cpu %d -O%d op %d f64 (%g, %g, %g): %g, want %g",
                                      cpu, level, op, x, y, z, out, cfun(op, x, y, z));
                            } else if (ti == 1) {
                                float in[3] = {(float)x, (float)y, (float)z}, out, want;
                                fn(in, &out);
                                switch (op) {
                                case 0: want = sqrtf(in[0]); break; case 1: want = fabsf(in[0]); break;
                                case 2: want = floorf(in[0]); break; case 3: want = ceilf(in[0]); break;
                                case 4: want = truncf(in[0]); break; case 5: want = roundf(in[0]); break;
                                case 6: want = rintf(in[0]); break; case 7: want = fminf(in[0], in[1]); break;
                                case 8: want = fmaxf(in[0], in[1]); break; case 9: want = copysignf(in[0], in[1]); break;
                                default: want = fmaf(in[0], in[1], in[2]);
                                }
                                CHECK(samef(out, want), "cpu %d -O%d op %d f32 (%g, %g): %g, want %g",
                                      cpu, level, op, (double)in[0], (double)in[1], (double)out, (double)want);
                            } else {
                                long double in[3] = {x, y, z}, out, want;
                                fn(in, &out);
                                switch (op) {
                                case 0: want = sqrtl(in[0]); break; case 1: want = fabsl(in[0]); break;
                                case 2: want = floorl(in[0]); break; case 3: want = ceill(in[0]); break;
                                case 4: want = truncl(in[0]); break; case 5: want = roundl(in[0]); break;
                                case 6: want = rintl(in[0]); break; case 7: want = fminl(in[0], in[1]); break;
                                case 8: want = fmaxl(in[0], in[1]); break; case 9: want = copysignl(in[0], in[1]); break;
                                default: want = fmal(in[0], in[1], in[2]);
                                }
                                CHECK(samel(out, want), "cpu %d -O%d op %d f80 (%g, %g)", cpu, level, op, x, y);
                            }
                        }
                    }
                }
            }
            double *got = calloc((size_t)nk, sizeof(double));
            void (*fk)(double *) = (void (*)(double *))av_jit_fn(j, AV_S("fconst"));
            fk(got);
            nk = 0;
            for (int op = 0; op < 10; op++)
                for (int i = 0; i < NF; i++)
                    for (int k = 0; k < (op >= 7 ? NF : 1); k += 3, nk++) {
                        double want = cfun(op, fv[i], fv[k], 0);
                        CHECK(same(got[nk], want), "cpu %d -O%d constant op %d (%g, %g): %g, want %g",
                              cpu, level, op, fv[i], fv[k], got[nk], want);
                    }
            free(got);
            for (int w = 0; w < 2; w++) {
                snprintf(name, sizeof name, "iops%d", w);
                void (*fn)(long long, long long, long long *) = (void (*)(long long, long long, long long *))
                    av_jit_fn(j, (av_str){name, (ptrdiff_t)strlen(name)});
                for (int i = 0; i < NI; i++) {
                    for (int k = 0; k < NI; k++) {
                        long long x = w ? iv[i] : (int)iv[i], y = w ? iv[k] : (int)iv[k], r[7];
                        unsigned long long ux = w ? (unsigned long long)x : (unsigned)x, uy = w ? (unsigned long long)y : (unsigned)y;
                        fn(x, y, r);
                        long long want[7] = {x < y ? x : y, x > y ? x : y,
                            (long long)(ux < uy ? ux : uy), (long long)(ux > uy ? ux : uy),
                            __builtin_popcountll(ux), ux ? __builtin_ctzll(ux) : 64, ux ? __builtin_clzll(ux) - (w ? 0 : 32) : 64};
                        if (!w) {
                            want[2] = (int)want[2]; want[3] = (int)want[3];
                            if (!ux) want[5] = want[6] = 32;
                        }
                        for (int q = 0; q < 7; q++)
                            CHECK(r[q] == want[q], "cpu %d -O%d i%d op %d (%lld, %lld): %lld, want %lld",
                                  cpu, level, w ? 64 : 32, q, x, y, r[q], want[q]);
                    }
                }
            }
            av_jit_free(j);
            av_freechain(&a);
        }
    }
}

// Vectors: every operation on every vector type, compared lane by lane
// with C, at each optimization level and for several CPUs (operations
// the CPU lacks are taken apart lane by lane: the same answers).
enum { VNOPS = 37 };
static av_type const vlt[8] = {AV_I8, AV_U8, AV_I16, AV_U16, AV_I32, AV_I64, AV_F32, AV_F64};
static int const vls[8] = {1, 1, 2, 2, 4, 8, 4, 8};

static long long vgeti(int e, unsigned char const *p, int i)   // lane i, extended by its type
{
    switch (e) {
    case 0: return (signed char)p[i];
    case 1: return p[i];
    case 2: { short v; memcpy(&v, p + 2*i, 2); return v; }
    case 3: { unsigned short v; memcpy(&v, p + 2*i, 2); return v; }
    case 4: { int v; memcpy(&v, p + 4*i, 4); return v; }
    default: { long long v; memcpy(&v, p + 8*i, 8); return v; }
    }
}

static double vgetf(int e, unsigned char const *p, int i)
{
    if (e == 6) { float v; memcpy(&v, p + 4*i, 4); return v; }
    double v;
    memcpy(&v, p + 8*i, 8);
    return v;
}

static void vseti(int e, unsigned char *p, int i, long long v) { memcpy(p + vls[e]*i, &v, (size_t)vls[e]); }

static void vsetf(int e, unsigned char *p, int i, double v)
{
    if (e == 6) { float x = (float)v; memcpy(p + 4*i, &x, 4); }
    else memcpy(p + 8*i, &v, 8);
}

static unsigned long long vmaskw(int e) { return vls[e] == 8 ? ~0ull : (1ull << 8*vls[e]) - 1; }
static long long vwrap(int e, unsigned long long v)   // to lane e's range
{
    unsigned char b[8];
    memcpy(b, &v, 8);
    return vgeti(e, b, 0);
}

// operation op on lane values: integers (i) or floats (d); 0 if not defined there
static int vref(int op, int e, long long x, long long y, double fx, double fy, double fz, long long *ri, double *rf)
{
    int flt = e >= 6, bits = 8*vls[e];
    unsigned long long ux = (unsigned long long)x & vmaskw(e), uy = (unsigned long long)y & vmaskw(e);
    if (flt) {
        switch (op) {
        case 0: *rf = fx + fy; break; case 1: *rf = fx - fy; break; case 2: *rf = fx * fy; break;
        case 3: *rf = fx / fy; break;
        case 13: *rf = -fx; break;
        case 15: *rf = fmin(fx, fy); break; case 16: *rf = fmax(fx, fy); break;
        case 19: *rf = sqrt(fx); break; case 20: *rf = fabs(fx); break; case 21: *rf = floor(fx); break;
        case 22: *rf = ceil(fx); break; case 23: *rf = trunc(fx); break; case 24: *rf = round(fx); break;
        case 25: *rf = rint(fx); break; case 26: *rf = e == 6 ? fmaf((float)fx, (float)fy, (float)fz) : fma(fx, fy, fz); break;
        default: return 0;
        }
        if (e == 6 && op < 19) *rf = (float)*rf;
        if (e == 6 && op >= 19 && op <= 25) {
            float f = (float)fx;
            *rf = op == 19 ? sqrtf(f) : op == 20 ? fabsf(f) : op == 21 ? floorf(f) : op == 22 ? ceilf(f)
                : op == 23 ? truncf(f) : op == 24 ? roundf(f) : rintf(f);
        }
        return 1;
    }
    int uns = e == 1 || e == 3;
    unsigned long long r;
    switch (op) {
    case 0: r = ux + uy; break;
    case 1: r = ux - uy; break;
    case 2: r = ux * uy; break;
    case 3: r = uns ? ux / uy : (unsigned long long)(x / y); break;
    case 4: r = ux / uy; break;
    case 5: r = uns ? ux % uy : (unsigned long long)(x % y); break;
    case 6: r = ux % uy; break;
    case 7: r = ux & uy; break; case 8: r = ux | uy; break; case 9: r = ux ^ uy; break;
    case 10: r = uy >= (unsigned)bits ? 0 : ux << uy; break;
    case 11: r = uns ? (uy >= (unsigned)bits ? 0 : ux >> uy) : (unsigned long long)(x >> (uy >= (unsigned)bits ? bits - 1 : (int)uy)); break;
    case 12: r = uy >= (unsigned)bits ? 0 : ux >> uy; break;
    case 13: r = 0 - ux; break;
    case 14: r = ~ux; break;
    case 15: r = (uns ? ux < uy : x < y) ? ux : uy; break;
    case 16: r = (uns ? ux > uy : x > y) ? ux : uy; break;
    case 17: r = ux < uy ? ux : uy; break;
    case 18: r = ux > uy ? ux : uy; break;
    default: return 0;
    }
    *ri = vwrap(e, r);
    return 1;
}

static int vcmpref(int op, int e, long long x, long long y, double fx, double fy)
{
    if (e >= 6) {
        switch (op) {
        case AV_EQ: return fx == fy; case AV_NE: return fx != fy; case AV_LT: return fx < fy;
        case AV_LE: return fx <= fy; case AV_GT: return fx > fy; case AV_GE: return fx >= fy;
        case AV_ORD: return fx == fx && fy == fy; default: return fx != fx || fy != fy;
        }
    }
    unsigned long long ux = (unsigned long long)x & vmaskw(e), uy = (unsigned long long)y & vmaskw(e);
    if (e == 1 || e == 3) { x = (long long)ux; y = (long long)uy; }
    switch (op) {
    case AV_EQ: return x == y; case AV_NE: return x != y; case AV_LT: return x < y; case AV_LE: return x <= y;
    case AV_GT: return x > y; case AV_GE: return x >= y; case AV_ULT: return ux < uy; case AV_ULE: return ux <= uy;
    case AV_UGT: return ux > uy; default: return ux >= uy;
    }
}

static av_val vapply(av_fn *f, int op, av_val x, av_val y, av_val z)
{
    static av_val (*const bin[13])(av_fn *, av_val, av_val) = {
        av_add, av_sub, av_mul, av_div, av_udiv, av_rem, av_urem, av_and, av_or, av_xor, av_shl, av_shr, av_ushr,
    };
    static av_val (*const un[7])(av_fn *, av_val) = {av_sqrt, av_fabs, av_floor, av_ceil, av_trunc, av_round, av_rint};
    if (op < 13) return bin[op](f, x, y);
    if (op == 13) return av_neg(f, x);
    if (op == 14) return av_not(f, x);
    if (op <= 18) return (op == 15 ? av_min : op == 16 ? av_max : op == 17 ? av_umin : av_umax)(f, x, y);
    if (op <= 25) return un[op - 19](f, x);
    return av_fma(f, x, y, z);
}

static int vdefined(int op, int e)
{
    if (e >= 6) return op <= 3 || op == 13 || op == 15 || op == 16 || op >= 19;
    return op <= 18;
}

static void vectors(void)
{
    int cpus[4] = {0, AV_SSE3 | AV_SSSE3 | AV_SSE41 | AV_SSE42, AV_AVX | AV_SSE41, av_hostcpu()};
    unsigned char in[4][32];   // operands
    static double const fs[] = {0.0, -0.0, 1.5, -2.5, 2.5, 0.49999999999999994, 1e10, -7.25, 3.0, -3.0, 100.75, 0.1};
    for (int cpu = 0; cpu < 4; cpu++) {
        for (int level = 0; level < 3; level += 1 + (cpu & 1)) {
            av_arena a = av_newarena(1 << 20);
            av_module *m = av_new(&a);
            av_cpu(m, cpus[cpu]);
            char name[48];
            for (int e = 0; e < 8; e++) {
                for (int w = 16; w <= 32; w += 16) {
                    av_type t = av_vector(m, vlt[e], w / vls[e]);
                    for (int op = 0; op < VNOPS; op++) {
                        if (op < 27 && !vdefined(op, e)) continue;
                        if ((op == 28 || op == 29 || op == 36) && e >= 6) continue;   // a scalar shift count
                        snprintf(name, sizeof name, "v%d_%d_%d", e, w, op);
                        av_fn *f = av_func(m, (av_str){name, (ptrdiff_t)strlen(name)}, AV_VOID);
                        av_val p = av_param(f, AV_PTR), r = av_param(f, AV_PTR), k = av_param(f, AV_I32);
                        av_val x = av_load(f, t, p), y = av_load(f, t, av_add(f, p, av_int(f, AV_I64, 32)));
                        av_val z = av_load(f, t, av_add(f, p, av_int(f, AV_I64, 64)));
                        av_val v;
                        if (op < 27) v = vapply(f, op, x, y, z);
                        else if (op == 27) v = av_eq(f, x, y);
                        else if (op == 28) v = av_shl(f, x, k);
                        else if (op == 29) v = av_shr(f, x, k);
                        else if (op == 30) v = av_splat(f, t, av_lane(f, x, 1));
                        else if (op == 31) v = av_setlane(f, x, w / vls[e] - 1, av_lane(f, y, 0));
                        else if (op == 32) {   // a shuffle of two, picked by k's low bits
                            int32_t ix[32];
                            int n = w / vls[e];
                            for (int i = 0; i < n; i++) ix[i] = (i * 7 + 3) % (2*n);
                            ix[1] = -1;
                            v = av_shuffle(f, x, y, n, ix);
                        } else if (op == 33) {
                            int32_t ix[32];
                            int n = w / vls[e];
                            for (int i = 0; i < n; i++) ix[i] = n - 1 - i;
                            v = av_shuffle(f, x, AV_NONE, n, ix);
                        } else if (op == 34) v = av_select(f, av_lt(f, x, y), x, y);
                        else if (op == 35) v = av_bitcast(f, av_vector(m, AV_I8, w), x);
                        else v = av_ushr(f, x, k);
                        av_store(f, r, v);
                        av_ret(f, AV_NONE);
                    }
                    // compares, each op
                    for (int c = 0; c < 12; c++) {
                        if (e >= 6 ? c >= AV_ULT && c <= AV_UGE : c >= AV_ORD) continue;
                        snprintf(name, sizeof name, "c%d_%d_%d", e, w, c);
                        av_fn *f = av_func(m, (av_str){name, (ptrdiff_t)strlen(name)}, AV_VOID);
                        av_val p = av_param(f, AV_PTR), r = av_param(f, AV_PTR);
                        av_val x = av_load(f, t, p), y = av_load(f, t, av_add(f, p, av_int(f, AV_I64, 32)));
                        av_store(f, r, av_cmp(f, c, x, y));
                        av_ret(f, AV_NONE);
                    }
                    // conversions to every type with as many lanes
                    for (int e2 = 0; e2 < 8; e2++) {
                        int n = w / vls[e], w2 = n * vls[e2];
                        if (w2 != 16 && w2 != 32) continue;
                        for (int u = 0; u < 2; u++) {
                            snprintf(name, sizeof name, "k%d_%d_%d_%d", e, w, e2, u);
                            av_fn *f = av_func(m, (av_str){name, (ptrdiff_t)strlen(name)}, AV_VOID);
                            av_val p = av_param(f, AV_PTR), r = av_param(f, AV_PTR);
                            av_val x = av_load(f, t, p);
                            av_type t2 = av_vector(m, vlt[e2], n);
                            av_store(f, r, u ? av_ucast(f, t2, x) : av_cast(f, t2, x));
                            av_ret(f, AV_NONE);
                        }
                    }
                }
            }
            av_jit *j = jit(&a, m, level);
            if (!j) { fails++; av_freechain(&a); continue; }
            for (int e = 0; e < 8; e++) {
                for (int w = 16; w <= 32; w += 16) {
                    int n = w / vls[e];
                    for (int trial = 0; trial < 6; trial++) {
                        // operands: varied bits, small shift counts, floats from the table
                        for (int q = 0; q < 3; q++) {
                            for (int i = 0; i < n; i++) {
                                unsigned long long s = (unsigned long long)(trial * 131 + q * 31 + i * 17 + e) * 0x9e3779b97f4a7c15ull;
                                s ^= s >> 29;
                                if (e >= 6) vsetf(e, in[q], i, fs[(s >> 7) % (sizeof fs / sizeof *fs)]);
                                else if (q == 1 && trial % 3 == 0) vseti(e, in[q], i, (long long)(s % (unsigned)(8*vls[e] + 3)));
                                else if (trial == 5) vseti(e, in[q], i, (long long)(s & 3) - 1);
                                else vseti(e, in[q], i, (long long)s);
                            }
                        }
                        unsigned char buf[128], out[32];
                        memcpy(buf, in[0], 32);
                        memcpy(buf + 32, in[1], 32);
                        memcpy(buf + 64, in[2], 32);
                        int kc = trial * 3 % (8*vls[e] + 2);
                        for (int op = 0; op < VNOPS; op++) {
                            if (op < 27 && !vdefined(op, e)) continue;
                            if ((op == 28 || op == 29 || op == 36) && e >= 6) continue;
                            if (e < 6 && op >= 3 && op <= 6) {   // divisors: no zero, no overflow
                                for (int i = 0; i < n; i++) {
                                    long long d = vgeti(e, in[1], i);
                                    if (d == 0 || d == -1) vseti(e, buf + 32, i, 3);
                                }
                            }
                            snprintf(name, sizeof name, "v%d_%d_%d", e, w, op);
                            void (*fn)(void *, void *, int) = (void (*)(void *, void *, int))av_jit_fn(j, (av_str){name, (ptrdiff_t)strlen(name)});
                            memset(out, 0xcc, 32);
                            fn(buf, out, kc);
                            for (int i = 0; i < n; i++) {
                                long long x = vgeti(e, buf, i), y = vgeti(e, buf + 32, i), ri = 0;
                                double fx = e >= 6 ? vgetf(e, buf, i) : 0, fy = e >= 6 ? vgetf(e, buf + 32, i) : 0, rf = 0;
                                double fz = e >= 6 ? vgetf(e, buf + 64, i) : 0;
                                int isf = e >= 6;
                                if (op < 27) vref(op, e, x, y, fx, fy, fz, &ri, &rf);
                                else if (op == 27) { ri = isf ? -(fx == fy) : -(x == y); isf = 0; }
                                else if (op == 28) vref(10, e, x, kc, 0, 0, 0, &ri, &rf);
                                else if (op == 29) {
                                    if (isf) continue;
                                    vref(11, e, x, kc, 0, 0, 0, &ri, &rf);
                                } else if (op == 36) {
                                    if (isf) continue;
                                    vref(12, e, x, kc, 0, 0, 0, &ri, &rf);
                                } else if (op == 30) { ri = vgeti(e, buf, 1); rf = isf ? vgetf(e, buf, 1) : 0; }
                                else if (op == 31) {
                                    int s = i == n - 1;
                                    ri = vgeti(e, s ? buf + 32 : buf, s ? 0 : i);
                                    rf = isf ? vgetf(e, s ? buf + 32 : buf, s ? 0 : i) : 0;
                                } else if (op == 32 || op == 33) {
                                    int ix = op == 33 ? n - 1 - i : i == 1 ? -1 : (i * 7 + 3) % (2*n);
                                    unsigned char const *src = ix >= n ? buf + 32 : buf;
                                    if (ix < 0) { ri = 0; rf = 0; }
                                    else { ri = vgeti(e, src, ix % n); rf = isf ? vgetf(e, src, ix % n) : 0; }
                                } else if (op == 34) {
                                    int lt = vcmpref(AV_LT, e, x, y, fx, fy);
                                    ri = lt ? x : y;
                                    rf = lt ? fx : fy;
                                } else if (op == 35) {
                                    ri = x;
                                    rf = fx;
                                }
                                if (op == 27) {   // a mask of integers as wide as the lanes
                                    long long got = vgeti(vls[e] == 1 ? 0 : vls[e] == 2 ? 2 : vls[e] == 4 ? 4 : 5, out, i);
                                    CHECK(got == ri, "cpu %d -O%d %s lane %d: %lld, want %lld", cpu, level, name, i, got, ri);
                                } else if (isf) {
                                    double got = vgetf(e, out, i);
                                    CHECK(same(got, rf) || (op == 35 && memcmp(out + i*vls[e], buf + i*vls[e], (size_t)vls[e]) == 0),
                                          "cpu %d -O%d %s lane %d (%g, %g): %g, want %g", cpu, level, name, i, fx, fy, got, rf);
                                } else {
                                    long long got = vgeti(e, out, i);
                                    CHECK(got == ri, "cpu %d -O%d %s lane %d (%lld, %lld, k %d): %lld, want %lld",
                                          cpu, level, name, i, x, y, kc, got, ri);
                                }
                            }
                            memcpy(buf + 32, in[1], 32);
                        }
                        for (int c = 0; c < 12; c++) {
                            if (e >= 6 ? c >= AV_ULT && c <= AV_UGE : c >= AV_ORD) continue;
                            snprintf(name, sizeof name, "c%d_%d_%d", e, w, c);
                            void (*fn)(void *, void *) = (void (*)(void *, void *))av_jit_fn(j, (av_str){name, (ptrdiff_t)strlen(name)});
                            fn(buf, out);
                            int me = vls[e] == 1 ? 0 : vls[e] == 2 ? 2 : vls[e] == 4 ? 4 : 5;
                            for (int i = 0; i < n; i++) {
                                long long want = -vcmpref(c, e, vgeti(e, buf, i), vgeti(e, buf + 32, i),
                                                          e >= 6 ? vgetf(e, buf, i) : 0, e >= 6 ? vgetf(e, buf + 32, i) : 0);
                                CHECK(vgeti(me, out, i) == want, "cpu %d -O%d %s lane %d", cpu, level, name, i);
                            }
                        }
                        for (int e2 = 0; e2 < 8; e2++) {
                            int w2 = n * vls[e2];
                            if (w2 != 16 && w2 != 32) continue;
                            unsigned char src[32];
                            memcpy(src, buf, 32);
                            if (e >= 6) for (int i = 0; i < n; i++) vsetf(e, src, i, fmod(vgetf(e, buf, i), 100.0));
                            for (int u = 0; u < 2; u++) {
                                snprintf(name, sizeof name, "k%d_%d_%d_%d", e, w, e2, u);
                                void (*fn)(void *, void *) = (void (*)(void *, void *))av_jit_fn(j, (av_str){name, (ptrdiff_t)strlen(name)});
                                fn(src, out);
                                for (int i = 0; i < n; i++) {
                                    long long x = e < 6 ? vgeti(e, src, i) : 0;
                                    double fx = e >= 6 ? vgetf(e, src, i) : 0;
                                    // ucast: a narrower source is unsigned from 32 bits on (as the scalar casts)
                                    if (e < 5 && u && (vls[e2] == 8 || e2 >= 6)) x = (unsigned)(int)x;
                                    if (e2 >= 6) {
                                        double want = e >= 6 ? fx : u && e == 5 ? (double)(unsigned long long)x : (double)x;
                                        if (e2 == 6) want = e >= 6 ? (float)fx : u && e == 5 ? (float)(unsigned long long)x : (float)x;
                                        CHECK(same(vgetf(e2, out, i), want), "cpu %d -O%d %s lane %d: %g, want %g",
                                              cpu, level, name, i, vgetf(e2, out, i), want);
                                    } else {
                                        long long want = vwrap(e2, (unsigned long long)(e >= 6 ? (long long)fx : x));
                                        CHECK(vgeti(e2, out, i) == want, "cpu %d -O%d %s lane %d: %lld, want %lld",
                                              cpu, level, name, i, vgeti(e2, out, i), want);
                                    }
                                }
                            }
                        }
                    }
                }
            }
            av_jit_free(j);
            av_freechain(&a);
        }
    }
}

// Vectors across calls: in registers and on the stack as C passes them,
// 32-byte ones between anvil functions (ymm with AVX, else memory), many
// live at once (spilled), and live across calls.
typedef int v4i_ __attribute__((vector_size(16)));
typedef float v4f_ __attribute__((vector_size(16)));
typedef double v2d_ __attribute__((vector_size(16)));
static void vcalls(void)
{
    int cpus[3] = {0, AV_AVX | AV_SSE41, av_hostcpu()};
    for (int cpu = 0; cpu < 3; cpu++) {
        for (int level = 0; level < 3; level++) {
            av_arena a = av_newarena(1 << 18);
            av_module *m = av_new(&a);
            av_cpu(m, cpus[cpu]);
            av_type V4I = av_vector(m, AV_I32, 4), V8I = av_vector(m, AV_I32, 8), V4F = av_vector(m, AV_F32, 4);
            av_type V2D = av_vector(m, AV_F64, 2);
            // v4i cabi(v4f a, double d, v2d b, 9 more v4i, int k): C's convention, the last ones on the stack
            av_fn *f = av_func(m, AV_S("cabi"), V4I);
            av_val pa = av_param(f, V4F), pd = av_param(f, AV_F64), pb = av_param(f, V2D), more[9];
            for (int i = 0; i < 9; i++) more[i] = av_param(f, V4I);
            av_val pk = av_param(f, AV_I32);
            av_val s = av_cast(f, V4I, pa);
            s = av_add(f, s, av_splat(f, V4I, av_cast(f, AV_I32, av_add(f, pd, av_lane(f, pb, 1)))));
            for (int i = 0; i < 9; i++) s = av_add(f, av_mul(f, s, av_splat(f, V4I, av_int(f, AV_I32, 3))), more[i]);
            av_ret(f, av_add(f, s, av_splat(f, V4I, pk)));
            // v8i g(v4i a, v8i b, v4i c) = b + (a[0] + c[3])
            f = av_func(m, AV_S("vg"), V8I);
            av_val ga = av_param(f, V4I), gb = av_param(f, V8I), gc = av_param(f, V4I);
            av_ret(f, av_add(f, gb, av_splat(f, V8I, av_add(f, av_lane(f, ga, 0), av_lane(f, gc, 3)))));
            // void vcall(int *p): 16 vectors live across a call, then all summed
            f = av_func(m, AV_S("vcall"), AV_VOID);
            av_val p = av_param(f, AV_PTR), v[16];
            for (int i = 0; i < 16; i++) v[i] = av_load(f, V4I, av_add(f, p, av_int(f, AV_I64, 16*i)));
            av_val w = av_load(f, V8I, av_add(f, p, av_int(f, AV_I64, 256)));
            av_val r = av_call(f, av_sym(f, AV_S("vg")), V8I, AV_ARGS(v[1], w, v[2]));
            av_val acc = av_var(f, V4I);
            av_set(f, acc, v[0]);
            for (int i = 1; i < 16; i++) av_set(f, acc, av_add(f, av_mul(f, acc, av_splat(f, V4I, av_int(f, AV_I32, 5))), v[i]));
            av_store(f, p, acc);
            av_store(f, av_add(f, p, av_int(f, AV_I64, 256)), r);
            av_ret(f, AV_NONE);
            av_jit *j = jit(&a, m, level);
            if (!j) { fails++; av_freechain(&a); continue; }
            v4i_ (*cabi)(v4f_, double, v2d_, v4i_, v4i_, v4i_, v4i_, v4i_, v4i_, v4i_, v4i_, v4i_, int) =
                (v4i_ (*)(v4f_, double, v2d_, v4i_, v4i_, v4i_, v4i_, v4i_, v4i_, v4i_, v4i_, v4i_, int))av_jit_fn(j, AV_S("cabi"));
            v4i_ mv[9];
            for (int i = 0; i < 9; i++) mv[i] = (v4i_){i, -i, 100 * i, 7};
            v4f_ af = {1.5f, -2.5f, 3.0f, 40.0f};
            v4i_ got = cabi(af, 2.0, (v2d_){0.5, 5.0}, mv[0], mv[1], mv[2], mv[3], mv[4], mv[5], mv[6], mv[7], mv[8], 11);
            v4i_ want = (v4i_){1, -2, 3, 40} + 7;
            for (int i = 0; i < 9; i++) want = want * 3 + mv[i];
            want += 11;
            CHECK(!memcmp(&got, &want, 16), "cpu %d -O%d vector arguments as C passes them", cpu, level);
            int buf[72], ref[72];
            for (int i = 0; i < 72; i++) buf[i] = ref[i] = i * 3 - 50;
            void (*vc)(int *) = (void (*)(int *))av_jit_fn(j, AV_S("vcall"));
            vc(buf);
            for (int l = 0; l < 4; l++) {
                unsigned x = (unsigned)ref[l];   // wraps, as the JIT code does
                for (int i = 1; i < 16; i++) x = x * 5 + (unsigned)ref[4*i + l];
                CHECK((unsigned)buf[l] == x, "cpu %d -O%d vectors live across a call: lane %d", cpu, level, l);
            }
            for (int l = 0; l < 8; l++) CHECK(buf[64 + l] == ref[64 + l] + ref[4] + ref[11], "cpu %d -O%d 32-byte vector call: lane %d", cpu, level, l);
            av_jit_free(j);
            av_freechain(&a);
        }
    }
}

// av_x86: one instruction of each form, with and without AVX
static void x86ops(void)
{
    for (int cpu = 0; cpu < 2; cpu++) {
        av_arena a = av_newarena(1 << 16);
        av_module *m = av_new(&a);
        av_cpu(m, cpu ? av_hostcpu() : 0);
        av_type V16 = av_vector(m, AV_U8, 16), V4 = av_vector(m, AV_I32, 4);
        av_fn *f = av_func(m, AV_S("bad"), AV_VOID);   // misuse: errors
        av_val x = av_load(f, V16, av_param(f, AV_PTR)), y = x;
        av_x86(f, AV_S("nosuch"), V4, 1, (av_val[]){x}, 0);
        av_x86(f, AV_S("pshufd"), V4, 2, (av_val[]){x, y}, 0);
        int ne = 0;
        for (av_error *er = av_errors(m); er; er = er->next) ne++;
        CHECK(ne == 2, "av_x86 misuse: %d errors", ne);
        av_freechain(&a);
        a = av_newarena(1 << 16);
        m = av_new(&a);
        av_cpu(m, cpu ? av_hostcpu() : 0);
        V16 = av_vector(m, AV_U8, 16), V4 = av_vector(m, AV_I32, 4);
        f = av_func(m, AV_S("x"), AV_I64);   // x(p): pshufb, pinsrd, pextrd, pmovmskb, ptestz
        av_val p = av_param(f, AV_PTR);
        x = av_load(f, V16, p), y = av_load(f, V16, av_add(f, p, av_int(f, AV_I64, 16)));
        av_val s = av_x86(f, AV_S("pshufb"), V16, 2, (av_val[]){x, y}, 0);
        av_val ins = av_x86(f, AV_S("pinsrd"), V4, 2, (av_val[]){s, av_int(f, AV_I32, -7)}, 2);
        av_val e = av_x86(f, AV_S("pextrd"), AV_I32, 1, (av_val[]){ins}, 2);
        av_val k = av_x86(f, AV_S("pmovmskb"), AV_I32, 1, (av_val[]){s}, 0);
        av_val z = av_x86(f, AV_S("ptestz"), AV_I32, 2, (av_val[]){x, av_vconst(f, V16, (unsigned char[16]){0})}, 0);
        av_val r = av_add(f, av_mul(f, av_cast(f, AV_I64, e), av_int(f, AV_I64, 1 << 20)),
                   av_add(f, av_cast(f, AV_I64, k), av_mul(f, av_cast(f, AV_I64, z), av_int(f, AV_I64, 1 << 17))));
        av_ret(f, av_add(f, r, av_cast(f, AV_I64, av_lane(f, s, 15))));
        av_jit *j = jit(&a, m, cpu);
        if (j) {
            unsigned char in[32];
            for (int i = 0; i < 16; i++) { in[i] = (unsigned char)(i * 17 + 1); in[16 + i] = (unsigned char)(i & 1 ? 15 - i : 0x80); }
            unsigned char sh[16];
            int mk = 0;
            for (int i = 0; i < 16; i++) { sh[i] = in[16 + i] & 0x80 ? 0 : in[in[16 + i] & 15]; mk |= (sh[i] >> 7) << i; }
            long want = -7L * (1 << 20) + mk + (1 << 17) + sh[15];   // ptestz with 0: 1
            long (*fn)(void *) = (long (*)(void *))av_jit_fn(j, AV_S("x"));
            CHECK(fn(in) == want, "cpu %d av_x86: %ld, want %ld", cpu, fn(in), want);
            av_jit_free(j);
        } else fails++;
        av_freechain(&a);
    }
}

// The shorthands, and docs/tutorial.md's snippets as it shows them: they
// run, the dump and the error read as shown, an open construct is an error.
static void shorthands(void)
{
    av_arena a = av_newarena(1 << 16);
    av_module *m = av_new(&a);
    av_fn *f = av_func(m, AV_S("add3"), AV_I64);
    av_val x = av_param(f, AV_I64);
    av_ret(f, av_add(f, x, av_i64(f, 3)));

    f = av_func(m, AV_S("fact"), AV_I64);
    av_val n = av_param(f, AV_I64);
    av_val r = av_var(f, AV_I64);
    av_set(f, r, av_i64(f, 1));
    av_loop(f);
        av_breakif(f, av_le(f, n, av_i64(f, 1)));
        av_set(f, r, av_mul(f, r, n));
        av_set(f, n, av_sub(f, n, av_i64(f, 1)));
    av_end(f);
    av_ret(f, r);
    av_str d = av_dump(&a, m);
    CHECK(d.data && strstr(d.data, "function i64 $fact(i64 %1)\n@0:\n  #0  %2 =i64 copy 1\n@1:\n"
                           "  #2  %5 =i32 le i64 %1, 1\n  #3  br %5, @2, @4\n"), "the tutorial's dump");

    av_type point = av_struct(m, 2, (av_type[]){AV_F64, AV_F64});
    f = av_func(m, AV_S("norm2"), AV_F64);
    av_val p = av_addrof(f, av_param(f, point));
    av_val px = av_load(f, AV_F64, av_field(f, p, point, 0));
    av_val py = av_load(f, AV_F64, av_field(f, p, point, 1));
    av_ret(f, av_add(f, av_mul(f, px, px), av_mul(f, py, py)));

    // int shorts(long v): labs(v) + (int)0.5f*4 + (null == 0) + (int)1.5 + 0
    f = av_func(m, AV_S("shorts"), AV_I32);
    av_val v = av_param(f, AV_I64);
    av_val s = av_cast(f, AV_I32, av_callsym(f, av_cstr("labs"), AV_I64, AV_ARGS(v)));
    s = av_add(f, s, av_cast(f, AV_I32, av_mul(f, av_f32(f, 0.5f), av_f32(f, 4))));
    s = av_add(f, s, av_eq(f, av_null(f), av_int(f, AV_PTR, 0)));
    s = av_add(f, s, av_cast(f, AV_I32, av_f64(f, 1.5)));
    av_ret(f, av_add(f, s, av_i32(f, 0)));

    av_jit *j = jit(&a, m, 1);
    if (j) {
        struct point { double x, y; };
        long (*add3)(long) = (long (*)(long))av_jit_fn(j, AV_S("add3"));
        long (*fact)(long) = (long (*)(long))av_jit_fn(j, AV_S("fact"));
        double (*norm2)(struct point) = (double (*)(struct point))av_jit_fn(j, AV_S("norm2"));
        int (*shorts)(long) = (int (*)(long))av_jit_fn(j, AV_S("shorts"));
        CHECK(add3(4) == 7 && fact(10) == 3628800 && norm2((struct point){3, 4}) == 25, "tutorial functions");
        CHECK(shorts(-10) == 14, "shorthands: %d, want 14", shorts(-10));
        av_jit_free(j);
    }
    CHECK(av_cstr(0).data == 0 && av_cstr(0).len == 0 && av_cstr("abc").len == 3, "av_cstr");

    av_module *e = av_new(&a);
    f = av_func(e, AV_S("bad"), AV_I32);
    x = av_param(f, AV_I32);
    av_ret(f, av_add(f, x, av_f64(f, 1)));
    CHECK(av_errors(e) && av_errors(e)->msg.len == 44 &&
          !memcmp(av_errors(e)->msg.data, "bad: @0, #0: add: type mismatch, i32 and f64", 44), "the tutorial's error");
    av_module *o = av_new(&a);   // brainfuck's "[[": loops never closed, a return inside
    f = av_func(o, AV_S("run"), AV_VOID);
    av_loop(f);
    av_breakif(f, av_param(f, AV_I32));
    av_loop(f);
    av_ret(f, AV_NONE);
    CHECK(!av_jit_new(&a, o, 0, 0) && av_errors(o) && strstr(av_errors(o)->msg.data, "run: av_loop is never closed"),
          "an open loop is an error, not a crash");
    av_optlevel(o, 1);
    CHECK(!av_object(&a, o).data, "an open loop is an error, optimized");
    av_freechain(&a);
}

// Mistakes are reported, not crashes.
static void errors(void)
{
    av_arena a = av_newarena(1 << 16);
    av_module *m = av_new(&a);
    av_symflags(m, AV_S("x"), 1 << 20);
    CHECK(av_errors(m) && strstr(av_errors(m)->msg.data, "unknown flags"), "av_symflags bits");
    // the target comes first: types (vector value forms, pointer sizes) are its
    av_module *t = av_new(&a);
    av_target(t, AV_AARCH64);
    CHECK(!av_errors(t), "av_target on a new module");
    av_type i32 = AV_I32;
    av_module *u = av_new(&a);
    av_struct(u, 1, &i32);
    av_target(u, AV_AARCH64);
    CHECK(av_errors(u) && strstr(av_errors(u)->msg.data, "before making types"), "av_target after a type");
    av_module *v = av_new(&a);
    av_vector(v, AV_I32, 4);
    av_target(v, AV_X86_64_WIN);
    CHECK(av_errors(v) != 0, "av_target after a vector type");
    av_module *w = av_new(&a);
    av_global(w, AV_S("g"), AV_NOINLINE);
    CHECK(av_errors(w) && strstr(av_errors(w)->msg.data, "unknown flags"), "av_global flags");
    av_module *x = av_new(&a);
    av_fn *xf = av_func(x, AV_S("f"), AV_I32);
    av_ret(xf, av_wmemsize(xf));
    CHECK(av_errors(x) && strstr(av_errors(x)->msg.data, "only on wasm32"), "av_wmemsize on x86-64");
    av_freechain(&a);
}

// Allocation failure at every allocation point. An arena whose grow hook
// hands out blocks of exactly the size asked (so nearly every allocation
// grows it) fails its k-th grow, for every k a clean run makes; a fixed
// arena (no grow) is exhausted at sizes across the range. Building: the
// module must come back null or report one "out of memory" and refuse
// output. Output: one "out of memory", then (the failed arena freed, so
// ASan sees stale pointers into it) the module either gives the same
// bytes as a clean run or is reported unusable: still that one error.
typedef struct { long n, fail, live; } oomctx;
static void *oomgrow(void *ctx, ptrdiff_t *size)
{
    oomctx *c = (oomctx *)ctx;
    if (++c->n == c->fail) return 0;
    void *p = malloc((size_t)*size);
    if (p) c->live++;
    return p;
}
static void oomdrop(void *ctx, void *p, ptrdiff_t size)
{
    (void)size;
    ((oomctx *)ctx)->live--;
    free(p);
}
static av_arena oomarena(oomctx *c, long fail)
{
    c->n = c->live = 0;
    c->fail = fail;
    av_arena a = {0, 0, oomgrow, oomdrop, c, 0};
    return a;
}

// a module of most features: debug info, aggregates, a switch, I128
// (lowered to calls), sqrt (lowered without SSE4.1... to a call or not),
// data with relocations, strings, a static function inlined at -O2
static void oommod(av_module *m)
{
    av_srcfile(m, AV_S("oom.c"));
    av_type pt = av_struct(m, 3, (av_type[]){AV_I32, AV_F64, AV_I8});
    av_dtype di = av_dt_scalar(m, AV_S("int"), AV_I32);
    av_data *d = av_global(m, AV_S("tab"), 0);
    av_dint(d, AV_I32, 7);
    av_dzero(d, 4);
    av_daddr(d, AV_S("main"), 0);
    av_fn *f = av_func(m, AV_S("half"), AV_F64);
    av_symflags(m, AV_S("half"), AV_STATIC);
    av_loc(f, 3, 1);
    av_val x = av_param(f, AV_F64);
    av_ret(f, av_sqrt(f, av_mul(f, x, av_float(f, AV_F64, 0.25))));
    f = av_func(m, AV_S("main"), AV_I32);
    av_loc(f, 10, 1);
    av_val argc = av_param(f, AV_I32);
    av_name(f, argc, AV_S("argc"));
    av_dt_value(f, argc, di);
    av_val p = av_local(f, pt);
    av_store(f, av_field(f, p, pt, 0), argc);
    av_store(f, av_field(f, p, pt, 1), av_call(f, av_sym(f, AV_S("half")), AV_F64,
                                                AV_ARGS(av_cast(f, AV_F64, argc))));
    av_val r = av_var(f, AV_I32);
    av_set(f, r, av_int(f, AV_I32, 0));
    av_loc(f, 12, 3);
    av_switch(f, argc);
    for (int c = 0; c < 6; c++) {
        av_case(f, c);
        av_set(f, r, av_add(f, r, av_int(f, AV_I32, c * 3 + 1)));
        av_break(f);
    }
    av_default(f);
    av_set(f, r, av_load(f, AV_I32, av_sym(f, AV_S("tab"))));
    av_end(f);
    av_val w = av_cast(f, AV_I128, av_load(f, AV_I32, av_field(f, p, pt, 0)));
    w = av_udiv(f, av_mul(f, w, av_int(f, AV_I128, 1000000007)), av_int(f, AV_I128, 13));
    av_set(f, r, av_add(f, r, av_cast(f, AV_I32, w)));
    av_call(f, av_sym(f, AV_S("puts")), AV_I32, AV_ARGS(av_string(f, AV_S("hi"))));
    av_ret(f, av_add(f, r, av_cast(f, AV_I32, av_load(f, AV_F64, av_field(f, p, pt, 1)))));
}

enum { OOM_OBJ, OOM_LINK, OOM_JIT, OOM_DUMP };
static int oomerrs(av_module *m)   // 1 if the errors are exactly one "out of memory"
{
    av_error *e = av_errors(m);
    return e && !e->next && !strcmp(e->msg.data, "out of memory");
}
// One output into arena a; its bytes (malloc'd copy), or null on failure.
static unsigned char *oomout(av_arena *a, av_module *m, int kind, ptrdiff_t *len)
{
    av_str s = {0, 0};
    unsigned char *r = 0;
    if (kind == OOM_JIT) {
        av_jit *j = av_jit_new(a, m, 0, 0);
        if (!j) return 0;
        long (*fn)(long) = (long (*)(long))av_jit_fn(j, AV_S("sumsq"));
        long v = fn ? fn(10) : -1;
        av_jit_free(j);
        *len = sizeof(v);
        r = malloc(sizeof(v));
        memcpy(r, &v, sizeof(v));
        return r;
    }
    if (kind == OOM_OBJ) s = av_object(a, m);
    if (kind == OOM_LINK) s = av_link(a, m, 0);
    if (kind == OOM_DUMP) s = av_dump(a, m);
    if (!s.data) return 0;
    *len = s.len;
    r = malloc((size_t)s.len);
    memcpy(r, s.data, (size_t)s.len);
    return r;
}

static void oomone(void (*mk)(av_module *), int target, int level, int threads, int kind, char const *what)
{
    oomctx c;
    // building: every allocation point
    av_arena a = oomarena(&c, 0);
    av_module *m = av_new(&a);
    av_target(m, target);
    mk(m);
    long nb = c.n;
    av_freechain(&a);
    for (long k = 1; k <= nb; k++) {
        a = oomarena(&c, k);
        m = av_new(&a);
        if (m) {
            av_target(m, target);
            mk(m);
            CHECK(oomerrs(m), "%s: building, allocation %ld of %ld fails: not one out of memory", what, k, nb);
            av_arena o = av_newarena(1 << 16);
            CHECK(!av_object(&o, m).data, "%s: output after out of memory while building", what);
            av_freechain(&o);
        }
        av_freechain(&a);
        CHECK(c.live == 0, "%s: building: %ld blocks not given back", what, c.live);
    }
    // output: every allocation point of the output arena
    av_arena ma = av_newarena(1 << 16);
    m = av_new(&ma);
    av_target(m, target);
    if (threads) av_hostthreads(m, threads);
    av_optlevel(m, level);
    mk(m);
    a = oomarena(&c, 0);
    ptrdiff_t rlen = 0, len = 0;
    unsigned char *ref = oomout(&a, m, kind, &rlen);
    long no = c.n;
    av_freechain(&a);
    av_freechain(&ma);
    CHECK(ref, "%s: no clean output", what);
    if (!ref) { av_printerrors(m); return; }
    int same = 0, unusable = 0;
    for (long k = 1; k <= no + 1; k++) {
        ma = av_newarena(1 << 16);
        m = av_new(&ma);
        av_target(m, target);
        if (threads) av_hostthreads(m, threads);
        av_optlevel(m, level);
        mk(m);
        a = oomarena(&c, k);
        unsigned char *got = oomout(&a, m, kind, &len);
        av_freechain(&a);
        CHECK(c.live == 0, "%s: output: %ld blocks not given back", what, c.live);
        if (got) {   // k past the last allocation (or one it does without)
            CHECK(len == rlen && !memcmp(got, ref, (size_t)len), "%s: output differs", what);
            free(got);
        } else {
            CHECK(oomerrs(m), "%s: output, allocation %ld of %ld fails: not one out of memory", what, k, no);
            a = av_newarena(1 << 16);
            got = oomout(&a, m, kind, &len);
            if (got) {
                same++;
                CHECK(len == rlen && !memcmp(got, ref, (size_t)len), "%s: output after out of memory (allocation %ld) differs", what, k);
                CHECK(!av_errors(m), "%s: errors left after a good output", what);
            } else {
                unusable++;
                CHECK(oomerrs(m), "%s: output after out of memory (allocation %ld): not one out of memory", what, k);
            }
            free(got);
            av_freechain(&a);
        }
        av_freechain(&ma);
    }
    // fixed arenas, exhausted at sizes across the range (building and output)
    static char mem[1 << 21];
    for (long sz = 0; sz < (long)sizeof(mem); sz = sz * 9 / 8 + 64) {
        av_arena fa = {mem, mem + sz, 0, 0, 0, 0};
        m = av_new(&fa);
        if (!m) continue;
        av_target(m, target);
        mk(m);
        if (av_errors(m)) CHECK(oomerrs(m), "%s: fixed arena of %ld: not one out of memory", what, sz);
        ma = av_newarena(1 << 16);
        m = av_new(&ma);
        av_target(m, target);
        av_optlevel(m, level);
        mk(m);
        fa.beg = mem;
        unsigned char *got = oomout(&fa, m, kind, &len);
        if (got) CHECK(len == rlen && !memcmp(got, ref, (size_t)len), "%s: output in a fixed arena differs", what);
        else CHECK(oomerrs(m), "%s: output in a fixed arena of %ld: not one out of memory", what, sz);
        free(got);
        av_freechain(&ma);
    }
    free(ref);
    if (getenv("API_VERBOSE"))
        printf("%s: %ld build and %ld output allocations; after failure %d usable, %d unusable\n", what, nb, no, same, unusable);
}

static void oom(void)
{
    oomone(build, AV_X86_64, 0, 0, OOM_JIT, "JIT -O0");
    oomone(build, AV_X86_64, 2, 0, OOM_JIT, "JIT -O2");
    oomone(oommod, AV_X86_64, 0, 0, OOM_OBJ, "object -O0");
    oomone(oommod, AV_X86_64, 2, 0, OOM_OBJ, "object -O2");
    oomone(oommod, AV_X86_64, 2, 2, OOM_OBJ, "object -O2, 2 threads");
    oomone(oommod, AV_X86_64, 1, 0, OOM_LINK, "executable -O1");
    oomone(oommod, AV_AARCH64, 1, 0, OOM_OBJ, "AArch64 object -O1");
    oomone(oommod, AV_X86_64_WIN, 1, 0, OOM_OBJ, "Windows object -O1");
    oomone(oommod, AV_X86_64, 0, 0, OOM_DUMP, "dump");
}

int main(int argc, char **argv)
{
    enum { N = 6 };
    pthread_t t[N];
    for (long i = 0; i < N; i++) pthread_create(&t[i], 0, worker, (void *)i);
    for (int i = 0; i < N; i++) pthread_join(t[i], 0);
    overflow();
    floatops();
    vectors();
    vcalls();
    x86ops();
    errors();
    shorthands();
    if (argc > 1 && !strcmp(argv[1], "oom")) oom();   // slow: run.sh runs it under ASan
    if (!fails) printf("api ok\n");
    return fails != 0;
}
