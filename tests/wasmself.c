// wasmself: anvil itself running as WebAssembly. Built by avcc -target
// wasm32-wasi (the core only, no hosted layer) and run under node's WASI,
// it makes the same small program as an object for x86-64 Linux (linked
// by the host's cc) and for wasm32 (linked by wasm-ld with wasi-libc):
// tests/wasm.sh runs both and compares their output with this program's
// own, built natively.
//
//   wasmself x86|wasm out.o
#define ANVIL_IMPLEMENTATION
#include "../anvil.h"
#include <stdio.h>
#include <string.h>

static char heap[32 << 20];

// int collatz(int n): steps to 1; int main(void) prints a table of them
// and a switch over the residues, at -O2.
static void build(av_module *m, int wasm)
{
    av_fn *f = av_func(m, AV_S("collatz"), AV_I32);
    av_val n = av_var(f, AV_I64), k = av_var(f, AV_I32);
    av_set(f, n, av_cast(f, AV_I64, av_param(f, AV_I32)));
    av_set(f, k, av_int(f, AV_I32, 0));
    av_loop(f);
        av_breakif(f, av_eq(f, n, av_int(f, AV_I64, 1)));
        av_if(f, av_eq(f, av_and(f, n, av_int(f, AV_I64, 1)), av_int(f, AV_I64, 0)));
            av_set(f, n, av_shr(f, n, av_int(f, AV_I64, 1)));
        av_else(f);
            av_set(f, n, av_add(f, av_mul(f, n, av_int(f, AV_I64, 3)), av_int(f, AV_I64, 1)));
        av_end(f);
        av_set(f, k, av_add(f, k, av_int(f, AV_I32, 1)));
    av_end(f);
    av_ret(f, k);

    av_type ps[1] = {AV_PTR};
    av_extern(m, AV_S("printf"), AV_I32, 1, ps, 1);
    f = av_func(m, wasm ? AV_S("__main_void") : AV_S("main"), AV_I32);   // wasi-libc calls main(void) so, as clang names it
    av_val i = av_var(f, AV_I32), sum = av_var(f, AV_I64);
    av_set(f, sum, av_int(f, AV_I64, 0));
    av_set(f, i, av_int(f, AV_I32, 1));
    av_loop(f);
        av_breakif(f, av_ge(f, i, av_int(f, AV_I32, 28)));
        av_val args[1] = {i};
        av_val c = av_call(f, av_sym(f, AV_S("collatz")), AV_I32, 1, args);
        av_val r = av_var(f, AV_I32);
        av_switch(f, av_urem(f, c, av_int(f, AV_I32, 4)));
        av_case(f, 0); av_set(f, r, av_int(f, AV_I32, 'a')); av_break(f);
        av_case(f, 1); av_set(f, r, av_int(f, AV_I32, 'b')); av_break(f);
        av_case(f, 2); av_set(f, r, av_int(f, AV_I32, 'c')); av_break(f);
        av_default(f); av_set(f, r, av_int(f, AV_I32, 'd'));
        av_end(f);
        av_set(f, sum, av_add(f, sum, av_mul(f, av_cast(f, AV_I64, c), av_cast(f, AV_I64, i))));
        av_val pa[4] = {av_string(f, AV_S("%d %d %c\n")), i, c, r};
        av_callv(f, av_sym(f, AV_S("printf")), AV_I32, 1, 4, pa);
    av_next(f);
        av_set(f, i, av_add(f, i, av_int(f, AV_I32, 1)));
    av_end(f);
    av_val pe[2] = {av_string(f, AV_S("sum %lld\n")), sum};
    av_callv(f, av_sym(f, AV_S("printf")), AV_I32, 1, 2, pe);
    av_ret(f, av_int(f, AV_I32, 0));
}

int main(int argc, char **argv)
{
    if (argc < 3) return 2;
    av_arena a = {heap, heap + sizeof(heap), 0, 0, 0, 0};
    av_module *m = av_new(&a);
    int wasm = !strcmp(argv[1], "wasm");
    av_target(m, wasm ? AV_WASM32 : AV_X86_64);
    av_optlevel(m, 2);
    build(m, wasm);
    av_str out = av_object(&a, m);
    if (!out.data) {
        for (av_error *e = av_errors(m); e; e = e->next) fprintf(stderr, "%.*s\n", (int)e->msg.len, e->msg.data);
        return 1;
    }
    FILE *o = fopen(argv[2], "wb");
    if (!o || fwrite(out.data, 1, (size_t)out.len, o) != (size_t)out.len) return 1;
    return fclose(o) != 0;
}
