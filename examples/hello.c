// Write a dynamically linked executable that calls printf.
//   cc -o hello hello.c && ./hello && ./a.out world
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "../anvil.h"

int main(void)
{
    av_arena   a = av_newarena(1 << 20);
    av_module *m = av_new(&a);
    av_srcfile(m, AV_S("hello.c"));

    // int main(int argc, char **argv)
    av_fn *f = av_func(m, AV_S("main"), AV_I32);
    av_loc(f, 1, 1);
    av_val argc = av_param(f, AV_I32);
    av_val argv = av_param(f, AV_PTR);
    av_name(f, argc, AV_S("argc"));
    av_name(f, argv, AV_S("argv"));

    av_loc(f, 2, 5);
    av_val who = av_var(f, AV_PTR);
    av_name(f, who, AV_S("who"));
    av_set(f, who, av_string(f, AV_S("nobody")));
    av_if(f, av_gt(f, argc, av_int(f, AV_I32, 1)));
        av_loc(f, 3, 9);
        av_val p = av_index(f, argv, AV_PTR, av_int(f, AV_I32, 1));
        av_set(f, who, av_load(f, AV_PTR, p));
    av_end(f);

    av_loc(f, 4, 5);
    av_val printf_ = av_sym(f, AV_S("printf"));
    av_call(f, printf_, AV_I32, AV_ARGS(av_string(f, AV_S("hello, %s\n")), who));
    av_loc(f, 5, 5);
    av_ret(f, av_int(f, AV_I32, 0));

    av_str exe = av_link(&a, m, 0);
    if (!exe.data) {
        return av_printerrors(m);
    }
    return !av_writefile("a.out", exe, 1);
}
