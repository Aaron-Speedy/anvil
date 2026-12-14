// anvil's API on wasm32 (tests/wasm.sh): libN.wasm, exported functions its
// script calls; progN.wasm, a WASI program printing through fd_write that
// exports say as speak; objN.o, the same as an object for wasm-ld. With
// ANVIL_TARGET=js (tests/js.sh) the same as JavaScript (AV_JS): libN.js,
// progN.js, which the same host code runs.
// (anvil.h's implementation is linked in: anvil_o in tests/lib.sh; to build
// this file alone, add -DANVIL_IMPLEMENTATION)
#define ANVIL_HOSTED
#include "anvil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int out(av_module *m, av_str r, char const *path)
{
    if (!r.data) { av_printerrors(m); return 1; }
    return !av_writefile(path, r, 0);
}

static void lib(av_module *m)
{
    // fact(n): loop
    av_fn *f = av_func(m, AV_S("fact"), AV_I64);
    av_val n = av_param(f, AV_I64), r = av_var(f, AV_I64);
    av_set(f, r, av_int(f, AV_I64, 1));
    av_loop(f);
        av_breakif(f, av_le(f, n, av_int(f, AV_I64, 1)));
        av_set(f, r, av_mul(f, r, n));
        av_set(f, n, av_sub(f, n, av_int(f, AV_I64, 1)));
    av_end(f);
    av_ret(f, r);
    // classify(x): switch, nested ifs
    f = av_func(m, AV_S("classify"), AV_I32);
    av_val x = av_param(f, AV_I32), c = av_var(f, AV_I32);
    av_switch(f, x);
    av_case(f, 1); av_set(f, c, av_int(f, AV_I32, 10)); av_break(f);
    av_case(f, 2); av_case(f, 3); av_set(f, c, av_int(f, AV_I32, 20)); av_break(f);
    av_case(f, 100); av_set(f, c, av_int(f, AV_I32, 30)); av_break(f);
    av_default(f);
        av_if(f, av_lt(f, x, av_int(f, AV_I32, 0)));
            av_set(f, c, av_int(f, AV_I32, -1));
        av_else(f);
            av_set(f, c, av_int(f, AV_I32, 0));
        av_end(f);
    av_end(f);
    av_ret(f, c);
    // sumarr(n): a stack array, stores, loads, calls fact
    f = av_func(m, AV_S("sumarr"), AV_I64);
    n = av_param(f, AV_I32);
    av_type arr = av_array(m, AV_I64, 16);
    av_val a = av_local(f, arr), i = av_var(f, AV_I32), s = av_var(f, AV_I64);
    av_set(f, i, av_int(f, AV_I32, 0));
    av_loop(f);
        av_breakif(f, av_ge(f, i, n));
        av_store(f, av_index(f, a, AV_I64, i), av_call(f, av_sym(f, AV_S("fact")), AV_I64, AV_ARGS(av_cast(f, AV_I64, i))));
        av_set(f, i, av_add(f, i, av_int(f, AV_I32, 1)));
    av_end(f);
    av_set(f, s, av_int(f, AV_I64, 0));
    av_set(f, i, av_int(f, AV_I32, 0));
    av_loop(f);
        av_breakif(f, av_ge(f, i, n));
        av_set(f, s, av_add(f, s, av_load(f, AV_I64, av_index(f, a, AV_I64, i))));
        av_set(f, i, av_add(f, i, av_int(f, AV_I32, 1)));
    av_end(f);
    av_ret(f, s);
    // narrow(x): I8 arithmetic wraps and sign extends
    f = av_func(m, AV_S("narrow"), AV_I32);
    x = av_param(f, AV_I32);
    av_val b8 = av_cast(f, AV_I8, x);
    av_val y = av_add(f, b8, av_int(f, AV_I8, 100));
    av_ret(f, av_cast(f, AV_I32, y));
    // fsum(a, b): doubles, conversion
    f = av_func(m, AV_S("fmix"), AV_F64);
    av_val p = av_param(f, AV_F64), q = av_param(f, AV_F32);
    av_ret(f, av_add(f, av_mul(f, p, av_cast(f, AV_F64, q)), av_cast(f, AV_F64, av_cast(f, AV_I32, p))));
    // indirect: calls through a pointer
    f = av_func(m, AV_S("indirect"), AV_I32);
    x = av_param(f, AV_I32);
    av_val fp = av_var(f, AV_PTR);
    av_set(f, fp, av_sym(f, AV_S("classify")));
    av_ret(f, av_call(f, fp, AV_I32, AV_ARGS(x)));
    // a global counter in data
    av_data *d = av_global(m, AV_S("counter"), 0);
    av_dalign(d, 4);
    av_dint(d, AV_I32, 41);
    f = av_func(m, AV_S("bump"), AV_I32);
    av_val g = av_sym(f, AV_S("counter"));
    av_val v = av_add(f, av_load(f, AV_I32, g), av_int(f, AV_I32, 1));
    av_store(f, g, v);
    av_ret(f, v);
    // gotos: an irreducible loop (two entries)
    f = av_func(m, AV_S("irr"), AV_I32);
    x = av_param(f, AV_I32);
    av_val k = av_var(f, AV_I32);
    av_set(f, k, av_int(f, AV_I32, 0));
    av_label L1 = av_newlabel(f), L2 = av_newlabel(f), L3 = av_newlabel(f);
    av_br(f, av_gt(f, x, av_int(f, AV_I32, 5)), L1, L2);
    av_place(f, L1);
    av_set(f, k, av_add(f, k, av_int(f, AV_I32, 1)));
    av_set(f, x, av_sub(f, x, av_int(f, AV_I32, 1)));
    av_br(f, av_gt(f, x, av_int(f, AV_I32, 0)), L2, L3);
    av_place(f, L2);
    av_set(f, k, av_add(f, k, av_int(f, AV_I32, 100)));
    av_set(f, x, av_sub(f, x, av_int(f, AV_I32, 1)));
    av_br(f, av_gt(f, x, av_int(f, AV_I32, 0)), L1, L3);
    av_place(f, L3);
    av_ret(f, k);
}

// ucast8(x): an I8's promoted int as unsigned, to I64 (0xfffffffd for -3)
static void more(av_module *m)
{
    av_fn *f = av_func(m, AV_S("ucast8"), AV_I64);
    av_val x = av_param(f, AV_I32);
    av_ret(f, av_ucast(f, AV_I64, av_cast(f, AV_I8, x)));
    // chained(x): a static chain (av_chain, av_callc), directly and through
    // a pointer: k = 2x, inner(x) + inner(1) = 3x + 1 + 2x
    f = av_func(m, AV_S("inner"), AV_I32);
    av_symflags(m, AV_S("inner"), AV_STATIC | AV_NOINLINE);
    x = av_param(f, AV_I32);
    av_val c = av_chain(f);
    av_ret(f, av_add(f, x, av_load(f, AV_I32, c)));
    f = av_func(m, AV_S("chained"), AV_I32);
    x = av_param(f, AV_I32);
    av_val k = av_local(f, AV_I32), fp = av_var(f, AV_PTR);
    av_store(f, k, av_mul(f, x, av_int(f, AV_I32, 2)));
    av_set(f, fp, av_sym(f, AV_S("inner")));
    av_val r1 = av_callc(f, av_sym(f, AV_S("inner")), k, AV_I32, AV_ARGS(x));
    av_val r2 = av_callc(f, fp, k, AV_I32, AV_ARGS(av_int(f, AV_I32, 1)));
    av_ret(f, av_add(f, r1, r2));
    // heap(): memory.size and memory.grow (av_wmemsize, av_wmemgrow and clang's builtin names), the
    // linker's __heap_base and __heap_end; 2111 when all hold
    f = av_func(m, AV_S("heap"), AV_I32);
    av_val ms = av_sym(f, AV_S("__builtin_wasm_memory_size")), mg = av_sym(f, AV_S("__builtin_wasm_memory_grow"));
    av_val old = av_call(f, ms, AV_I32, AV_ARGS(av_int(f, AV_I32, 0)));
    av_val got = av_wmemgrow(f, av_int(f, AV_I32, 1));   // av_wmemgrow and the builtin name: 2 pages
    av_call(f, mg, AV_I32, AV_ARGS(av_int(f, AV_I32, 0), av_int(f, AV_I32, 1)));
    av_val now = av_wmemsize(f);
    av_val hb = av_cast(f, AV_I32, av_sym(f, AV_S("__heap_base")));
    av_val he = av_cast(f, AV_I32, av_sym(f, AV_S("__heap_end")));
    av_store(f, av_cast(f, AV_PTR, av_sub(f, av_mul(f, now, av_int(f, AV_I32, 65536)), av_int(f, AV_I32, 4))), now);
    av_val t = av_mul(f, av_sub(f, now, old), av_int(f, AV_I32, 1000));
    t = av_add(f, t, av_mul(f, av_cast(f, AV_I32, av_eq(f, got, old)), av_int(f, AV_I32, 100)));
    t = av_add(f, t, av_mul(f, av_cast(f, AV_I32, av_ge(f, hb, av_int(f, AV_I32, 1 << 20))), av_int(f, AV_I32, 10)));
    t = av_add(f, t, av_cast(f, AV_I32, av_eq(f, he, av_mul(f, old, av_int(f, AV_I32, 65536)))));
    av_ret(f, t);
    // a constructor: _initialize (a library's) runs it; initd() reads 7
    av_data *d = av_global(m, AV_S("inited"), 0);
    av_dalign(d, 4);
    av_dint(d, AV_I32, 0);
    f = av_func(m, AV_S("setup"), AV_VOID);
    av_symflags(m, AV_S("setup"), AV_STATIC);
    av_store(f, av_sym(f, AV_S("inited")), av_int(f, AV_I32, 7));
    av_ret(f, AV_NONE);
    d = av_global(m, AV_S("setup_ctor"), AV_STATIC);
    av_symsection(m, AV_S("setup_ctor"), AV_S(".init_array"));
    av_daddr(d, AV_S("setup"), 0);
    f = av_func(m, AV_S("initd"), AV_I32);
    av_ret(f, av_load(f, AV_I32, av_sym(f, AV_S("inited"))));
    // fnaddr(): classify's address, its index in __indirect_function_table
    f = av_func(m, AV_S("fnaddr"), AV_I32);
    av_ret(f, av_cast(f, AV_I32, av_sym(f, AV_S("classify"))));
}

static void prog(av_module *m)
{
    av_type ps[4] = {AV_I32, AV_PTR, AV_I32, AV_PTR};
    av_extern(m, AV_S("fd_write"), AV_I32, 4, ps, 0);
    av_wasmimport(m, AV_S("fd_write"), AV_S("wasi_snapshot_preview1"), AV_S("fd_write"));
    av_wasmexport(m, AV_S("say"), AV_S("speak"));
    av_wasmexport(m, AV_S("main"), AV_S(""));
    av_fn *f = av_func(m, AV_S("say"), AV_VOID);
    av_val s = av_param(f, AV_PTR), n = av_param(f, AV_I32);
    av_type iov = av_struct(m, 2, (av_type[]){AV_PTR, AV_I32});
    av_val v = av_local(f, iov), w = av_local(f, AV_I32);
    av_store(f, av_field(f, v, iov, 0), s);
    av_store(f, av_field(f, v, iov, 1), n);
    av_call(f, av_sym(f, AV_S("fd_write")), AV_I32, AV_ARGS(av_int(f, AV_I32, 1), v, av_int(f, AV_I32, 1), w));
    av_ret(f, AV_NONE);
    f = av_func(m, AV_S("main"), AV_I32);
    av_val argc = av_param(f, AV_I32);
    av_param(f, AV_PTR);
    av_call(f, av_sym(f, AV_S("say")), AV_VOID, AV_ARGS(av_string(f, AV_S("hello from anvil\n")), av_int(f, AV_I32, 17)));
    av_ret(f, av_add(f, argc, av_int(f, AV_I32, 40)));
}

int main(void)
{
    int bad = 0;
    int js = getenv("ANVIL_TARGET") && !strcmp(getenv("ANVIL_TARGET"), "js");
    char const *ext = js ? "js" : "wasm";
    for (int opt = 0; opt <= 2; opt += 2) {
        av_arena a = av_newarena(1 << 20);
        av_module *m = av_new(&a);
        av_target(m, js ? AV_JS : AV_WASM32);
        av_optlevel(m, opt);
        lib(m);
        more(m);
        av_linkopts lo = {0};
        lo.shared = 1;
        lo.wasmmaxpages = 40;   // memory.grow past it fails
        char path[32];
        snprintf(path, sizeof path, "lib%d.%s", opt, ext);
        bad |= out(m, av_link(&a, m, &lo), path);
        av_freechain(&a);
        a = av_newarena(1 << 20);
        m = av_new(&a);
        av_target(m, js ? AV_JS : AV_WASM32);
        av_optlevel(m, opt);
        prog(m);
        snprintf(path, sizeof path, "prog%d.%s", opt, ext);
        av_linkopts po = {0};
        po.wasmstack = 65536;
        bad |= out(m, av_link(&a, m, &po), path);
        snprintf(path, sizeof path, "obj%d.o", opt);
        bad |= out(m, av_object(&a, m), path);
        av_freechain(&a);
    }
    return bad;
}
