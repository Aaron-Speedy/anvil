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
    errors();
    if (!fails) printf("api ok\n");
    return fails != 0;
}
