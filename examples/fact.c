// Build factorial and run it in process.
//   cc -o fact fact.c && ./fact
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>

int main(void)
{
    av_arena   a = av_newarena(1 << 20);
    av_module *m = av_new(&a);

    // long fact(long n)
    av_fn *f = av_func(m, AV_S("fact"), AV_I64);
    av_val n = av_param(f, AV_I64);
    av_val r = av_var(f, AV_I64);
    av_set(f, r, av_i64(f, 1));
    av_loop(f);
        av_breakif(f, av_le(f, n, av_i64(f, 1)));
        av_set(f, r, av_mul(f, r, n));
        av_set(f, n, av_sub(f, n, av_i64(f, 1)));
    av_end(f);
    av_ret(f, r);

    av_jit *j = av_jit_new(&a, m, 0, 0);
    if (!j) {
        return av_printerrors(m);   // what was wrong, with where it was
    }
    long (*fact)(long) = (long (*)(long))av_jit_fn(j, AV_S("fact"));
    printf("10! = %ld\n", fact(10));
    av_jit_free(j);
    av_freechain(&a);
    return 0;
}
