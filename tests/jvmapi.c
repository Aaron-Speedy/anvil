// anvil's API on the JVM (tests/jvm.sh): libN.jar, a library (Lib) whose
// exports Use.java calls, with an import of java.lang.Math.hypot and the
// memory read from Java; progN.jar, a program (Prog) as class file
// version 49, its main printing through __jvm_write; and the error for a
// function too large for a method. N is the optimization level, 0 or 2.
// (anvil.h's implementation is linked in: anvil_o in tests/lib.sh; to build
// this file alone, add -DANVIL_IMPLEMENTATION)
#define ANVIL_HOSTED
#include "anvil.h"
#include <stdio.h>

static int out(av_module *m, av_str r, char const *path)
{
    if (!r.data) { av_printerrors(m); return 1; }
    return !av_writefile(path, r, 0);
}

static void lib(av_module *m)
{
    // fact(n): a loop on I64
    av_fn *f = av_func(m, AV_S("fact"), AV_I64);
    av_val n = av_param(f, AV_I64), r = av_var(f, AV_I64);
    av_set(f, r, av_int(f, AV_I64, 1));
    av_loop(f);
        av_breakif(f, av_le(f, n, av_int(f, AV_I64, 1)));
        av_set(f, r, av_mul(f, r, n));
        av_set(f, n, av_sub(f, n, av_int(f, AV_I64, 1)));
    av_end(f);
    av_ret(f, r);
    // classify(x): a switch, through a function pointer from indirect(x)
    f = av_func(m, AV_S("classify"), AV_I32);
    av_val x = av_param(f, AV_I32), c = av_var(f, AV_I32);
    av_switch(f, x);
    av_case(f, 1); av_set(f, c, av_int(f, AV_I32, 10)); av_break(f);
    av_case(f, 2); av_case(f, 3); av_set(f, c, av_int(f, AV_I32, 20)); av_break(f);
    av_default(f); av_set(f, c, av_int(f, AV_I32, -1));
    av_end(f);
    av_ret(f, c);
    f = av_func(m, AV_S("indirect"), AV_I32);
    x = av_param(f, AV_I32);
    av_val fp = av_var(f, AV_PTR);
    av_set(f, fp, av_sym(f, AV_S("classify")));
    av_ret(f, av_call(f, fp, AV_I32, AV_ARGS(x)));
    // dist(a, b): java.lang.Math.hypot, imported
    av_wasmimport(m, AV_S("hyp"), AV_S("java/lang/Math"), AV_S("hypot"));
    f = av_func(m, AV_S("dist"), AV_F64);
    av_val a = av_param(f, AV_F64), b = av_param(f, AV_F64);
    av_ret(f, av_call(f, av_sym(f, AV_S("hyp")), AV_F64, AV_ARGS(a, b)));
    // greeting(): the address of a string in data, read from Java
    av_data *d = av_global(m, AV_S("hello"), AV_RDONLY);
    av_dbytes(d, "hi from C", 10);
    f = av_func(m, AV_S("greeting"), AV_PTR);
    av_ret(f, av_sym(f, AV_S("hello")));
    // bump(): a counter in data
    d = av_global(m, AV_S("counter"), 0);
    av_dalign(d, 4);
    av_dint(d, AV_I32, 41);
    f = av_func(m, AV_S("bump"), AV_I32);
    av_val g = av_sym(f, AV_S("counter"));
    av_val v = av_add(f, av_load(f, AV_I32, g), av_int(f, AV_I32, 1));
    av_store(f, g, v);
    av_ret(f, v);
    av_wasmexport(m, AV_S("fact"), AV_S("fact"));
    av_wasmexport(m, AV_S("indirect"), AV_S("indirect"));
    av_wasmexport(m, AV_S("dist"), AV_S("dist"));
    av_wasmexport(m, AV_S("greeting"), AV_S("greeting"));
    av_wasmexport(m, AV_S("bump"), AV_S("bump"));
}

static void prog(av_module *m)
{
    av_data *d = av_global(m, AV_S("msg"), AV_RDONLY | AV_STATIC);
    av_dbytes(d, "hello from anvil\n", 17);
    av_fn *f = av_func(m, AV_S("main"), AV_I32);
    av_val ps[3];
    ps[0] = av_int(f, AV_I32, 1);
    ps[1] = av_sym(f, AV_S("msg"));
    ps[2] = av_int(f, AV_I32, 17);
    av_call(f, av_sym(f, AV_S("__jvm_write")), AV_I32, 3, ps);
    av_ret(f, av_int(f, AV_I32, 41));
}

int main(void)
{
    int bad = 0;
    for (int o = 0; o <= 2; o += 2) {
        char p[32];
        av_arena a = av_newarena(1 << 20);
        av_module *m = av_new(&a);
        av_target(m, AV_JVM);
        av_optlevel(m, o);
        lib(m);
        av_linkopts lo = {0};
        lo.shared = 1;
        lo.jvmclass = AV_S("Lib");
        snprintf(p, sizeof p, "lib%d.jar", o);
        bad |= out(m, av_link(&a, m, &lo), p);
        av_freechain(&a);
        m = av_new(&a);
        av_target(m, AV_JVM);
        av_optlevel(m, o);
        prog(m);
        av_linkopts po = {0};
        po.jvmclass = AV_S("Prog");
        po.jvmversion = 49;
        snprintf(p, sizeof p, "prog%d.jar", o);
        bad |= out(m, av_link(&a, m, &po), p);
        av_freechain(&a);
    }
    // a function over 64 KiB of bytecode: an error, not a broken class
    av_arena a = av_newarena(1 << 20);
    av_module *m = av_new(&a);
    av_target(m, AV_JVM);
    av_fn *f = av_func(m, AV_S("huge"), AV_I32);
    av_val x = av_param(f, AV_I32), s = av_var(f, AV_I32);
    av_set(f, s, x);
    for (int i = 0; i < 12000; i++) av_set(f, s, av_add(f, av_mul(f, s, av_int(f, AV_I32, 3 + i)), x));
    av_ret(f, s);
    av_str r = av_object(&a, m);
    if (r.data) { printf("huge: no error\n"); bad = 1; }
    else { av_printerrors(m); }
    av_freechain(&a);
    return bad;
}
