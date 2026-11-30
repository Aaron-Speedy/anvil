// api: checks of API features one by one, in the JIT, from several threads.
// tests/run.sh builds it with -fsanitize=thread (modules compiled in
// parallel threads must share nothing) and runs it; it prints "api ok".
//   cc -O1 -g -rdynamic -fsanitize=thread -o api tests/api.c -lm && ./api
#define ANVIL_IMPLEMENTATION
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
                long acc = 0;
                long long r;
                for (int i = 0; i < NV; i++)
                    for (int k = 0; k < NV; k += 3)
                        acc = acc + acc + want_ovf(op, ovftypes[ti], wrap(ovftypes[ti], vals[i]), wrap(ovftypes[ti], vals[k]), &r);
                CHECK(fn() == acc, "-O%d constants op %d type %d", level, op, ti);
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

// Mistakes are reported, not crashes.
static void errors(void)
{
    av_arena a = av_newarena(1 << 16);
    av_module *m = av_new(&a);
    av_symflags(m, AV_S("x"), 1 << 20);
    CHECK(av_errors(m) && strstr(av_errors(m)->msg.data, "unknown flags"), "av_symflags bits");
    av_freechain(&a);
}

int main(void)
{
    enum { N = 6 };
    pthread_t t[N];
    for (long i = 0; i < N; i++) pthread_create(&t[i], 0, worker, (void *)i);
    for (int i = 0; i < N; i++) pthread_join(t[i], 0);
    overflow();
    floatops();
    errors();
    if (!fails) printf("api ok\n");
    return fails != 0;
}
