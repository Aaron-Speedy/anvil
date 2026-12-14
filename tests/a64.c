// a64: hand-written cases built through the API for x86-64 and AArch64:
// switch tables, recursion, globals, varargs both ways, many arguments,
// aggregates of every class, atomics, float and bit operations, overflow
// checks, alloca, a static chain, 128-bit integers, large frames. main
// prints through rt_print and rt_printd; both targets must print the same.
//
//   a64 x86              build for x86-64 and run in the JIT
//   a64 a64 OUT RT.o     link an AArch64 executable (RT.o: tests/a64rt.c)
//   a64 a64 OUT          or write an object
//   a64 win OUT RT.o ... the same for Windows (tests/win.sh: RT.o and the
//                        import libraries; an object with OUT alone)
// ANVIL_OPT sets the optimization level, ANVIL_PIC=1 makes it position-
// independent.
// (anvil.h's implementation is linked in: anvil_o in tests/lib.sh; to build
// this file alone, add -DANVIL_IMPLEMENTATION)
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static av_module *M;
static av_fn *F;

#define I(t, v) av_int(F, t, v)
#define I64(v) av_int(F, AV_I64, v)
#define I32(v) av_int(F, AV_I32, v)
#define D(v) av_float(F, AV_F64, v)
#define SYM(s) av_sym(F, AV_S(s))

static void print(av_val v)
{
    av_type t = av_typeof(F, v);
    if (t == AV_F64 || t == AV_F32) {
        av_val d = t == AV_F32 ? av_cast(F, AV_F64, v) : v;
        av_call(F, SYM("rt_printd"), AV_VOID, AV_ARGS(d));
        return;
    }
    av_val x = t == AV_I64 ? v : t == AV_PTR ? av_bitcast(F, AV_I64, v) : av_cast(F, AV_I64, v);
    av_call(F, SYM("rt_print"), AV_VOID, AV_ARGS(x));
}

// sw(x): a dense switch (a jump table) and a sparse one (a search)
static void build_switch(void)
{
    F = av_func(M, AV_S("sw"), AV_I64);
    av_val x = av_param(F, AV_I32);
    av_val r = av_var(F, AV_I64);
    av_set(F, r, I64(0));
    av_switch(F, x);
    for (int k = 0; k < 12; k++) {
        av_case(F, k * 2 + 3);
        av_set(F, r, av_add(F, r, I64(100 + k)));
        if (k % 3) av_break(F);
    }
    av_default(F);
        av_set(F, r, I64(-1));
    av_end(F);
    av_switch(F, av_cast(F, AV_I64, x));
    static const long long sparse[] = {-1000000, -7, 5, 31, 1 << 20, 99999999999LL};
    for (int k = 0; k < 6; k++) {
        av_case(F, sparse[k]);
        av_set(F, r, av_add(F, r, I64(1000 * (k + 1))));
        av_break(F);
    }
    av_end(F);
    av_ret(F, r);
}

// fib(n), recursive; ack(m, n)
static void build_rec(void)
{
    F = av_func(M, AV_S("fib"), AV_I64);
    av_val n = av_param(F, AV_I64);
    av_if(F, av_lt(F, n, I64(2)));
        av_ret(F, n);
    av_end(F);
    av_val a = av_call(F, SYM("fib"), AV_I64, AV_ARGS(av_sub(F, n, I64(1))));
    av_val b = av_call(F, SYM("fib"), AV_I64, AV_ARGS(av_sub(F, n, I64(2))));
    av_ret(F, av_add(F, a, b));

    F = av_func(M, AV_S("ack"), AV_I32);
    av_val m = av_param(F, AV_I32), k = av_param(F, AV_I32);
    av_if(F, av_eq(F, m, I32(0)));
        av_ret(F, av_add(F, k, I32(1)));
    av_end(F);
    av_if(F, av_eq(F, k, I32(0)));
        av_ret(F, av_call(F, SYM("ack"), AV_I32, AV_ARGS(av_sub(F, m, I32(1)), I32(1))));
    av_end(F);
    av_val in = av_call(F, SYM("ack"), AV_I32, AV_ARGS(m, av_sub(F, k, I32(1))));
    av_ret(F, av_call(F, SYM("ack"), AV_I32, AV_ARGS(av_sub(F, m, I32(1)), in)));
}

// globals: a table of addresses, a string, bytes, a large static array
static void build_globals(void)
{
    av_data *d = av_global(M, AV_S("gtab"), 0);
    av_dint(d, AV_I64, 11);
    av_dint(d, AV_I32, -5);
    av_dint(d, AV_I16, 300);
    av_dint(d, AV_I8, -3);
    av_dint(d, AV_U8, 200);
    av_daddr(d, AV_S("gstr"), 2);
    av_daddr(d, AV_S("fib"), 0);
    d = av_global(M, AV_S("gstr"), AV_RDONLY);
    av_dbytes(d, "hello, world", 13);
    d = av_global(M, AV_S("gbig"), AV_STATIC);
    av_dzero(d, 200000);

    F = av_func(M, AV_S("globals"), AV_I64);
    av_val g = SYM("gtab");
    av_val s = av_load(F, AV_I64, g);
    s = av_add(F, s, av_cast(F, AV_I64, av_load(F, AV_I32, av_add(F, g, I64(8)))));
    s = av_add(F, s, av_cast(F, AV_I64, av_load(F, AV_I16, av_add(F, g, I64(12)))));
    s = av_add(F, s, av_cast(F, AV_I64, av_load(F, AV_I8, av_add(F, g, I64(14)))));
    s = av_add(F, s, av_cast(F, AV_I64, av_load(F, AV_U8, av_add(F, g, I64(15)))));
    av_val str = av_load(F, AV_PTR, av_add(F, g, I64(16)));
    s = av_add(F, av_mul(F, s, I64(256)), av_cast(F, AV_I64, av_load(F, AV_U8, str)));   // 'l'
    av_val fp = av_load(F, AV_PTR, av_add(F, g, I64(24)));
    s = av_add(F, s, av_call(F, fp, AV_I64, AV_ARGS(I64(10))));
    // the far end of a large array, through a variable index
    av_val big = SYM("gbig");
    av_val i = av_var(F, AV_I64);
    av_set(F, i, I64(0));
    av_loop(F);
        av_breakif(F, av_ge(F, i, I64(25000)));
        av_store(F, av_index(F, big, AV_I64, i), av_mul(F, i, I64(3)));
        av_set(F, i, av_add(F, i, I64(1)));
    av_end(F);
    s = av_add(F, s, av_load(F, AV_I64, av_add(F, big, I64(8 * 24999))));
    av_store(F, av_add(F, g, I64(14)), I(AV_I8, 9));
    s = av_add(F, s, av_cast(F, AV_I64, av_load(F, AV_I8, av_add(F, g, I64(14)))));
    av_ret(F, s);
}

// vsum(n, ...): n pairs of (i64, f64) summed as i + 10*f
static void build_varargs(av_type st, av_type hfa, av_type big)
{
    F = av_func(M, AV_S("vsum"), AV_F64);
    av_val n = av_param(F, AV_I32);
    av_variadic(F);
    av_val ap = av_local(F, AV_VALIST);
    av_vastart(F, ap);
    av_val acc = av_var(F, AV_F64), i = av_var(F, AV_I32);
    av_set(F, acc, D(0));
    av_set(F, i, I32(0));
    av_loop(F);
        av_breakif(F, av_ge(F, i, n));
        av_val x = av_vaarg(F, AV_I64, ap);
        av_val y = av_vaarg(F, AV_F64, ap);
        av_set(F, acc, av_add(F, av_add(F, acc, av_cast(F, AV_F64, x)), av_mul(F, y, D(10))));
        av_set(F, i, av_add(F, i, I32(1)));
    av_end(F);
    // then a small struct, an HFA and a large struct
    av_val s = av_addrof(F, av_vaarg(F, st, ap));
    av_set(F, acc, av_add(F, acc, av_cast(F, AV_F64, av_load(F, AV_I32, av_field(F, s, st, 1)))));
    av_val h = av_addrof(F, av_vaarg(F, hfa, ap));
    av_set(F, acc, av_add(F, acc, av_cast(F, AV_F64, av_load(F, AV_F32, av_field(F, h, hfa, 2)))));
    av_val b = av_addrof(F, av_vaarg(F, big, ap));
    av_set(F, acc, av_add(F, acc, av_cast(F, AV_F64, av_load(F, AV_I64, av_field(F, b, big, 4)))));
    av_ret(F, acc);
}

// many(12 integers of several types, 10 doubles, 2 floats)
static void build_many(void)
{
    F = av_func(M, AV_S("many"), AV_I64);
    av_val p[24];
    static const av_type it[12] = {AV_I8, AV_U16, AV_I32, AV_I64, AV_PTR, AV_U8, AV_I16, AV_I32,
                                   AV_I64, AV_I8, AV_I32, AV_I64};
    for (int k = 0; k < 12; k++) p[k] = av_param(F, it[k]);
    for (int k = 12; k < 22; k++) p[k] = av_param(F, AV_F64);
    for (int k = 22; k < 24; k++) p[k] = av_param(F, AV_F32);
    av_val acc = av_var(F, AV_I64);
    av_set(F, acc, I64(1));
    for (int k = 0; k < 24; k++) {
        av_val x = av_typeof(F, p[k]) == AV_PTR ? av_bitcast(F, AV_I64, p[k]) : av_cast(F, AV_I64, p[k]);
        av_set(F, acc, av_add(F, av_mul(F, acc, I64(31)), x));
    }
    av_ret(F, acc);
}

static av_val callmany(void)
{
    av_val a[24];
    static const av_type it[12] = {AV_I8, AV_U16, AV_I32, AV_I64, AV_PTR, AV_U8, AV_I16, AV_I32,
                                   AV_I64, AV_I8, AV_I32, AV_I64};
    for (int k = 0; k < 12; k++) {
        av_val v = I64(-(long long)k * 1234567 + 99);
        a[k] = it[k] == AV_PTR ? av_bitcast(F, AV_PTR, v) : av_cast(F, it[k], v);
    }
    for (int k = 12; k < 22; k++) a[k] = D(k * 1.5 - 7);
    for (int k = 22; k < 24; k++) a[k] = av_float(F, AV_F32, k * 0.25);
    return av_call(F, SYM("many"), AV_I64, 24, a);
}

// aggregates: mk*(k) return them, eat*(x) take them
static av_type T_small, T_hfa, T_big, T_mixed, T_hfad;
static void build_aggs(void)
{
    av_type sm[2] = {AV_I8, AV_I32};
    T_small = av_struct(M, 2, sm);                        // 8 bytes, in x0
    av_type hf[4] = {AV_F32, AV_F32, AV_F32, AV_F32};
    T_hfa = av_struct(M, 4, hf);                          // s0-s3
    av_type hd[3] = {AV_F64, AV_F64, AV_F64};
    T_hfad = av_struct(M, 3, hd);                         // d0-d2
    av_type bg[5] = {AV_I64, AV_I64, AV_I64, AV_F64, AV_I64};
    T_big = av_struct(M, 5, bg);                          // by reference, x8 for results
    av_type mx[3] = {AV_F32, AV_I32, AV_F64};
    T_mixed = av_struct(M, 3, mx);                        // 16 bytes in x0, x1
    av_type ts[5] = {T_small, T_hfa, T_hfad, T_big, T_mixed};
    char const *names[5] = {"mk0", "mk1", "mk2", "mk3", "mk4"};
    for (int t = 0; t < 5; t++) {
        F = av_func(M, (av_str){(char *)names[t], 3}, ts[t]);
        av_val k = av_param(F, AV_I32);
        av_val s = av_local(F, ts[t]);
        int nf = t == 0 ? 2 : t == 1 ? 4 : t == 2 ? 3 : t == 3 ? 5 : 3;
        for (int i = 0; i < nf; i++) {
            av_val fa = av_field(F, s, ts[t], i);
            av_type ft = t == 0 ? sm[i] : t == 1 ? AV_F32 : t == 2 ? AV_F64 : t == 3 ? bg[i] : mx[i];
            av_val v = av_add(F, av_mul(F, k, I32(i + 3)), I32(t * 10 + i));
            av_store(F, fa, av_cast(F, ft, v));
        }
        av_ret(F, av_load(F, ts[t], s));
    }
    char const *enames[5] = {"ea0", "ea1", "ea2", "ea3", "ea4"};
    for (int t = 0; t < 5; t++) {   // eat(i32 pad, agg, agg, i64 last): a checksum of the fields
        F = av_func(M, (av_str){(char *)enames[t], 3}, AV_F64);
        av_val pad = av_param(F, AV_I32);
        av_val x = av_param(F, ts[t]);
        av_val y = av_param(F, ts[t]);
        av_val last = av_param(F, AV_I64);
        av_val acc = av_var(F, AV_F64);
        av_set(F, acc, av_cast(F, AV_F64, pad));
        int nf = t == 0 ? 2 : t == 1 ? 4 : t == 2 ? 3 : t == 3 ? 5 : 3;
        for (int w = 0; w < 2; w++) {
            av_val a = av_addrof(F, w ? y : x);
            for (int i = 0; i < nf; i++) {
                av_type ft = t == 0 ? sm[i] : t == 1 ? AV_F32 : t == 2 ? AV_F64 : t == 3 ? bg[i] : mx[i];
                av_val v = av_load(F, ft, av_field(F, a, ts[t], i));
                av_set(F, acc, av_add(F, av_mul(F, acc, D(3)), av_cast(F, AV_F64, v)));
            }
        }
        av_ret(F, av_add(F, acc, av_cast(F, AV_F64, last)));
    }
    char const *bnames[5] = {"eb0", "eb1", "eb2", "eb3", "eb4"};
    for (int t = 0; t < 5; t++) {   // eb(i32, seven aggregates, i64): registers run out
        F = av_func(M, (av_str){(char *)bnames[t], 3}, AV_F64);
        av_val pad = av_param(F, AV_I32);
        av_val xs[7];
        for (int w = 0; w < 7; w++) xs[w] = av_param(F, ts[t]);
        av_val last = av_param(F, AV_I64);
        av_val acc = av_var(F, AV_F64);
        av_set(F, acc, av_cast(F, AV_F64, pad));
        int nf = t == 0 ? 2 : t == 1 ? 4 : t == 2 ? 3 : t == 3 ? 5 : 3;
        for (int w = 0; w < 7; w++) {
            av_val a = av_addrof(F, xs[w]);
            for (int i = 0; i < nf; i++) {
                av_type ft = t == 0 ? sm[i] : t == 1 ? AV_F32 : t == 2 ? AV_F64 : t == 3 ? bg[i] : mx[i];
                av_val v = av_load(F, ft, av_field(F, a, ts[t], i));
                av_set(F, acc, av_add(F, av_mul(F, acc, D(3)), av_cast(F, AV_F64, v)));
            }
        }
        av_ret(F, av_add(F, acc, av_cast(F, AV_F64, last)));
    }
}

// atomics on every width
static void build_atomics(void)
{
    F = av_func(M, AV_S("atomics"), AV_I64);
    av_val acc = av_var(F, AV_I64);
    av_set(F, acc, I64(0));
    static const av_type ts[4] = {AV_I8, AV_I16, AV_I32, AV_I64};
    for (int t = 0; t < 4; t++) {
        av_val p = av_local(F, AV_I64);
        av_store(F, p, I64(0));
        av_astore(F, p, I(ts[t], 0x55));
        for (int op = AV_AXCHG; op <= AV_ANAND; op++) {
            av_val old = av_atomic(F, op, p, I(ts[t], 0x3c + op));
            av_set(F, acc, av_add(F, av_mul(F, acc, I64(7)), av_cast(F, AV_I64, old)));
        }
        av_val c1 = av_cmpxchg(F, p, av_aload(F, ts[t], p), I(ts[t], -2));   // succeeds
        av_val c2 = av_cmpxchg(F, p, I(ts[t], 5), I(ts[t], 9));             // fails
        av_fence(F);
        av_set(F, acc, av_add(F, av_mul(F, acc, I64(7)), av_cast(F, AV_I64, c1)));
        av_set(F, acc, av_add(F, av_mul(F, acc, I64(7)), av_cast(F, AV_I64, c2)));
        av_set(F, acc, av_add(F, av_mul(F, acc, I64(7)), av_cast(F, AV_I64, av_aload(F, ts[t], p))));
    }
    av_ret(F, acc);
}

// float operations; bit operations; overflow checks: printed one by one
static void build_ops_main_part(void)
{
    double xs[] = {2.5, -2.5, 0.5, -0.0, 3.7, -1e300, 1.0 / 3};
    for (int k = 0; k < 7; k++) {
        av_val v = av_var(F, AV_F64);
        av_set(F, v, D(xs[k]));
        print(av_sqrt(F, av_fabs(F, v)));
        print(av_floor(F, v));
        print(av_ceil(F, v));
        print(av_trunc(F, v));
        print(av_round(F, v));
        print(av_rint(F, v));
        print(av_copysign(F, D(1.5), v));
        print(av_fma(F, v, D(3), D(0.1)));
        print(av_min(F, v, D(-0.0)));
        print(av_max(F, v, D(0.0)));
        av_val fv = av_cast(F, AV_F32, v);
        print(av_round(F, fv));
        print(av_min(F, fv, av_float(F, AV_F32, 1)));
        print(av_cast(F, AV_I32, av_cast(F, AV_F64, av_cast(F, AV_I32, av_fma(F, v, D(1000), D(0))))));
    }
    long long ints[] = {0, 1, -1, 0x123456789abcdefLL, (long long)0x8000000000000000ULL, 0x00f0000000000000LL, 40};
    for (int k = 0; k < 7; k++) {
        av_val v = av_var(F, AV_I64), w = av_var(F, AV_I32);
        av_set(F, v, I64(ints[k]));
        av_set(F, w, av_cast(F, AV_I32, v));
        print(av_ctz(F, v)); print(av_clz(F, v)); print(av_popcount(F, v)); print(av_bswap(F, v));
        print(av_ctz(F, w)); print(av_clz(F, w)); print(av_popcount(F, w)); print(av_bswap(F, w));
        av_val c = av_var(F, AV_I32);
        av_set(F, c, I32(k * 13 + 5));
        av_val b8 = av_cast(F, AV_I8, v), u16 = av_cast(F, AV_U16, v);
        print(av_shl(F, b8, c)); print(av_shr(F, b8, c)); print(av_ushr(F, u16, c));
        print(av_shl(F, v, av_cast(F, AV_I64, c))); print(av_shr(F, w, c));
        av_val o1, o2, o3, o4;
        print(av_addo(F, v, I64(0x7fffffffffffffffLL), &o1)); print(o1);
        print(av_umulo(F, w, I32(70000), &o2)); print(o2);
        print(av_mulo(F, v, I64(3), &o3)); print(o3);
        print(av_usubo(F, w, I32(5), &o4)); print(o4);
        print(av_ucast(F, AV_F64, v)); print(av_ucast(F, AV_F32, v));
        print(av_ucast(F, AV_I64, av_ucast(F, AV_F64, av_ushr(F, v, I64(1)))));
        print(av_udiv(F, v, I64(7))); print(av_rem(F, v, I64(-5))); print(av_urem(F, w, I32(9)));
        print(av_div(F, w, I32(-3))); print(av_umin(F, v, I64(5))); print(av_max(F, w, I32(-3)));
        // constant divisors: powers of two, negative ones, large and odd ones
        static const long long dv[] = {2, 8, -16, 1LL << 40, 7, -1000000007, 0x7fffffffffffffffLL, 3, 641};
        static const int dw[] = {2, 8, -16, 1 << 20, 7, -1000007, 0x7fffffff, 3, 641};
        for (int q = 0; q < 9; q++) {
            print(av_div(F, v, I64(dv[q]))); print(av_rem(F, v, I64(dv[q])));
            print(av_udiv(F, v, I64(dv[q]))); print(av_urem(F, v, I64(dv[q])));
            print(av_div(F, w, I32(dw[q]))); print(av_rem(F, w, I32(dw[q])));
            print(av_udiv(F, w, I32(dw[q]))); print(av_urem(F, w, I32(dw[q])));
            print(av_div(F, b8, I(AV_I8, 3))); print(av_urem(F, u16, I(AV_U16, 10)));
        }
    }
}

// thread-locals: initialized, zero, and one defined outside (rt_tls = 5)
static void build_tls(void)
{
    av_data *d = av_global(M, AV_S("tl1"), AV_TLS);
    av_dint(d, AV_I64, 41);
    d = av_global(M, AV_S("tl2"), AV_TLS);
    av_dzero(d, 64);
    av_symflags(M, AV_S("rt_tls"), AV_TLS);
    F = av_func(M, AV_S("tls"), AV_I64);
    av_val a = SYM("tl1"), b = av_add(F, SYM("tl2"), I64(24)), c = SYM("rt_tls");
    av_store(F, a, av_add(F, av_load(F, AV_I64, a), I64(1)));
    av_store(F, b, av_add(F, av_load(F, AV_I64, b), I64(7)));
    av_store(F, c, av_add(F, av_load(F, AV_I64, c), I64(2)));
    av_ret(F, av_add(F, av_mul(F, av_load(F, AV_I64, a), I64(1000)),
                     av_add(F, av_mul(F, av_load(F, AV_I64, b), I64(10)), av_load(F, AV_I64, c))));
}

// a static chain; alloca; 128-bit integers; a large frame
static void build_misc(void)
{
    F = av_func(M, AV_S("chained"), AV_I64);
    av_val ch = av_chain(F);
    av_val x = av_param(F, AV_I64);
    av_ret(F, av_add(F, av_load(F, AV_I64, ch), x));

    F = av_func(M, AV_S("stack"), AV_I64);
    av_val n = av_param(F, AV_I64);
    av_val sv = av_stacksave(F);
    av_val p = av_alloca(F, av_mul(F, n, I64(8)), 16);
    av_val i = av_var(F, AV_I64), s = av_var(F, AV_I64);
    av_set(F, i, I64(0));
    av_set(F, s, I64(0));
    av_loop(F);
        av_breakif(F, av_ge(F, i, n));
        av_store(F, av_index(F, p, AV_I64, i), av_mul(F, i, i));
        av_set(F, i, av_add(F, i, I64(1)));
    av_end(F);
    av_val big = av_local(F, av_array(M, AV_I64, 9000));   // beyond every short offset
    av_store(F, av_index(F, big, AV_I64, I64(8999)), I64(77));
    av_store(F, av_index(F, big, AV_I64, I64(1)), av_load(F, AV_I64, av_index(F, p, AV_I64, av_sub(F, n, I64(1)))));
    av_set(F, i, I64(0));
    av_loop(F);
        av_breakif(F, av_ge(F, i, n));
        av_set(F, s, av_add(F, s, av_load(F, AV_I64, av_index(F, p, AV_I64, i))));
        av_set(F, i, av_add(F, i, I64(1)));
    av_end(F);
    av_stackrestore(F, sv);
    av_val r = av_add(F, s, av_add(F, av_load(F, AV_I64, av_index(F, big, AV_I64, I64(8999))),
                                   av_load(F, AV_I64, av_index(F, big, AV_I64, I64(1)))));
    av_ret(F, av_call(F, SYM("fib"), AV_I64, AV_ARGS(av_and(F, r, I64(15)))));

    // w128(i32 pad, i128 a, i128 b): odd arguments before 128-bit ones
    F = av_func(M, AV_S("w128"), AV_I128);
    av_val pad = av_param(F, AV_I32);
    av_val a = av_param(F, AV_I128), b = av_param(F, AV_I128);
    av_val t = av_add(F, av_mul(F, a, b), av_cast(F, AV_I128, pad));
    t = av_xor(F, t, av_shl(F, b, av_int(F, AV_I128, 70)));
    t = av_sub(F, t, av_ushr(F, a, av_int(F, AV_I128, 3)));
    av_ret(F, t);

    // spills: many values live across calls
    F = av_func(M, AV_S("pressure"), AV_I64);
    av_val q = av_param(F, AV_I64);
    av_val vs[40];
    for (int k = 0; k < 40; k++) vs[k] = av_mul(F, av_add(F, q, I64(k)), I64(k + 1));
    av_val acc = av_call(F, SYM("fib"), AV_I64, AV_ARGS(I64(5)));
    av_val fs[20];
    for (int k = 0; k < 20; k++) fs[k] = av_mul(F, av_cast(F, AV_F64, vs[k]), D(0.5 + k));
    acc = av_add(F, acc, av_call(F, SYM("fib"), AV_I64, AV_ARGS(I64(6))));
    for (int k = 0; k < 40; k++) acc = av_add(F, av_mul(F, acc, I64(3)), vs[k]);
    for (int k = 0; k < 20; k++) acc = av_add(F, acc, av_cast(F, AV_I64, fs[k]));
    av_ret(F, acc);
}

int main(int argc, char **argv)
{
    if (argc < 2) return 2;
    int win = !strcmp(argv[1], "win"), a64 = !strcmp(argv[1], "a64") || win;
    av_arena a = av_newarena(1 << 22);
    M = av_new(&a);
    if (a64) av_target(M, win ? AV_X86_64_WIN : AV_AARCH64);
    if (getenv("ANVIL_OPT")) av_optlevel(M, atoi(getenv("ANVIL_OPT")));
    if (getenv("ANVIL_PIC")) av_pic(M, 1);   // globals through the GOT
    build_switch();
    build_rec();
    build_globals();
    build_aggs();
    av_type vst = T_small, vhfa = T_hfa, vbig = T_big;
    build_varargs(vst, vhfa, vbig);
    build_many();
    build_atomics();
    build_misc();
    build_tls();

    F = av_func(M, AV_S("main"), AV_I32);
    for (int k = -3; k < 40; k += 2) print(av_call(F, SYM("sw"), AV_I64, AV_ARGS(I32(k))));
    print(av_call(F, SYM("sw"), AV_I64, AV_ARGS(I32(-1000000))));
    print(av_call(F, SYM("sw"), AV_I64, AV_ARGS(I32(1 << 20))));
    print(av_call(F, SYM("fib"), AV_I64, AV_ARGS(I64(20))));
    print(av_call(F, SYM("ack"), AV_I32, AV_ARGS(I32(2), I32(3))));
    print(av_call(F, SYM("globals"), AV_I64, 0, 0));
    {
        av_val va[30];
        int nv = 0;
        va[nv++] = I32(11);
        for (int k = 0; k < 11; k++) { va[nv++] = I64(k * 7 - 3); va[nv++] = D(k * 0.5); }
        va[nv++] = av_call(F, SYM("mk0"), T_small, AV_ARGS(I32(4)));
        va[nv++] = av_call(F, SYM("mk1"), T_hfa, AV_ARGS(I32(5)));
        va[nv++] = av_call(F, SYM("mk3"), T_big, AV_ARGS(I32(6)));
        print(av_call(F, SYM("vsum"), AV_F64, nv, va));
    }
    print(callmany());
    {
        av_type ts[5] = {T_small, T_hfa, T_hfad, T_big, T_mixed};
        char const *mk[5] = {"mk0", "mk1", "mk2", "mk3", "mk4"}, *ea[5] = {"ea0", "ea1", "ea2", "ea3", "ea4"};
        for (int t = 0; t < 5; t++) {
            av_val x = av_call(F, av_sym(F, (av_str){(char *)mk[t], 3}), ts[t], AV_ARGS(I32(t + 2)));
            av_val y = av_call(F, av_sym(F, (av_str){(char *)mk[t], 3}), ts[t], AV_ARGS(I32(-t)));
            print(av_call(F, av_sym(F, (av_str){(char *)ea[t], 3}), AV_F64, AV_ARGS(I32(7), x, y, I64(5))));
            // seven of them: registers run out, the rest go on the stack
            av_val args[9];
            args[0] = I32(1);
            for (int k = 1; k < 8; k++) args[k] = k & 1 ? x : y;
            args[8] = I64(-9);
            char const *eb[5] = {"eb0", "eb1", "eb2", "eb3", "eb4"};
            print(av_call(F, av_sym(F, (av_str){(char *)eb[t], 3}), AV_F64, 9, args));
        }
    }
    print(av_call(F, SYM("atomics"), AV_I64, 0, 0));
    build_ops_main_part();
    {
        av_val cell = av_local(F, AV_I64);
        av_store(F, cell, I64(1000));
        print(av_callc(F, SYM("chained"), cell, AV_I64, AV_ARGS(I64(23))));
    }
    print(av_call(F, SYM("stack"), AV_I64, AV_ARGS(I64(37))));
    {
        av_val a1 = av_or(F, av_shl(F, av_int(F, AV_I128, 0x1234), av_int(F, AV_I128, 64)), av_int(F, AV_I128, 0x5678));
        av_val b1 = av_int(F, AV_I128, -987654321);
        av_val r = av_call(F, SYM("w128"), AV_I128, AV_ARGS(I32(3), a1, b1));
        print(av_cast(F, AV_I64, r));
        print(av_cast(F, AV_I64, av_ushr(F, r, av_int(F, AV_I128, 64))));
        print(av_lt(F, r, b1));
        print(av_ult(F, r, b1));
    }
    print(av_call(F, SYM("pressure"), AV_I64, AV_ARGS(I64(12345))));
    print(av_call(F, SYM("tls"), AV_I64, 0, 0));
    print(av_call(F, SYM("tls"), AV_I64, 0, 0));
    av_ret(F, I32(0));
    if (av_printerrors(M)) return 3;
    if (!a64) {
        av_jit *j = av_jit_new(&a, M, 0, 0);
        if (!j) return av_printerrors(M), 3;
        int (*mainfn)(void) = (int (*)(void))av_jit_fn(j, AV_S("main"));
        int r = mainfn();
        fflush(stdout);
        return r;
    }
    if (argc < 3) return 2;
    if (argc < 4) {   // an object
        av_str o = av_object(&a, M);
        if (!o.data) return av_printerrors(M), 3;
        return !av_writefile(argv[2], o, 0);
    }
    av_str rt[8];
    int nrt = 0;
    for (int k = 3; k < argc && nrt < 8; k++) rt[nrt++] = av_readfile(&a, argv[k]);
    av_linkopts lo = {rt, nrt, 0, 0, {0, 0}, {0, 0}};
    av_str x = av_link(&a, M, &lo);
    if (!x.data) return av_printerrors(M), 3;
    return !av_writefile(argv[2], x, 1);
}

// for the JIT: what tests/a64rt.c gives the AArch64 build
__thread long rt_tls = 5;
void rt_print(long long v);
void rt_printd(double v);
void rt_print(long long v) { printf("%lld\n", v); }
void rt_printd(double v)
{
    unsigned long long u;
    memcpy(&u, &v, 8);
    printf("#%016llx\n", u);
}
