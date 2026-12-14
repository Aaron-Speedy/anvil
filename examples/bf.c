// A brainfuck compiler: the program becomes one function run(tape),
// compiled to machine code and called. [ and ] are av_loop and av_end.
//   cc -o bf bf.c && ./bf '++++++++[>++++++++<-]>+.+.+.'
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: bf PROGRAM\n");
        return 1;
    }
    av_arena   a = av_newarena(1 << 20);
    av_module *m = av_new(&a);
    av_optlevel(m, 1);

    // void run(unsigned char *p)
    av_fn *f = av_func(m, AV_S("run"), AV_VOID);
    av_val p = av_param(f, AV_PTR);   // a parameter is a variable
    for (char const *c = argv[1]; *c; c++) {
        av_val one = av_int(f, AV_U8, 1);
        switch (*c) {
        case '>': av_set(f, p, av_add(f, p, av_i64(f, 1))); break;
        case '<': av_set(f, p, av_sub(f, p, av_i64(f, 1))); break;
        case '+': av_store(f, p, av_add(f, av_load(f, AV_U8, p), one)); break;
        case '-': av_store(f, p, av_sub(f, av_load(f, AV_U8, p), one)); break;
        case '.': av_callsym(f, AV_S("putchar"), AV_I32, AV_ARGS(av_cast(f, AV_I32, av_load(f, AV_U8, p)))); break;
        case ',': av_store(f, p, av_cast(f, AV_U8, av_callsym(f, AV_S("getchar"), AV_I32, 0, 0))); break;
        case '[': av_loop(f); av_breakif(f, av_eq(f, av_load(f, AV_U8, p), av_int(f, AV_U8, 0))); break;
        case ']': av_end(f); break;
        }
    }
    av_ret(f, AV_NONE);

    av_jit *j = av_jit_new(&a, m, 0, 0);
    if (!j) {
        return av_printerrors(m);   // unbalanced: "run: av_loop is never closed with av_end"
    }
    static unsigned char tape[30000];
    void (*run)(unsigned char *) = (void (*)(unsigned char *))av_jit_fn(j, AV_S("run"));
    run(tape);
    av_jit_free(j);
    av_freechain(&a);
    return 0;
}
