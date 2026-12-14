// dbg: build a small program with source locations, for tests/gdb.sh
//
//   dbg DIR    writes DIR/dbg.c (the source it pretends to be compiled
//              from) and DIR/dbg (the executable, linked by anvil); built
//              with -DDBG_JIT it runs the code in the JIT instead; also
//              DIR/inl.c and DIR/inl (and inl.o): calls inlined at -O1
// (anvil.h's implementation is linked in: anvil_o in tests/lib.sh; to build
// this file alone, add -DANVIL_IMPLEMENTATION)
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>
#include <string.h>

static char const source[] =
    "int square(int x)\n"                          // 1
    "{\n"                                           // 2
    "    int y = x * x;\n"                          // 3
    "    return y;\n"                               // 4
    "}\n"                                           // 5
    "\n"                                            // 6
    "int sum(int n)\n"                              // 7
    "{\n"                                           // 8
    "    int s = 0;\n"                              // 9
    "    for (int i = 0; i < n; i++)\n"             // 10
    "        s += square(i);\n"                     // 11
    "    return s;\n"                               // 12
    "}\n"                                           // 13
    "\n"                                            // 14
    "struct pt { double x, y; };\n"                 // 15
    "_Bool big(int r) { return r > 9; }\n"         // 16
    "int main(void)\n"                              // 17
    "{\n"                                           // 18
    "    struct pt p = {1.5, 2.5};\n"               // 19
    "    int r = sum(4);\n"                         // 20
    "    printf(\"%d %g\\n\", r, p.x + p.y);\n"     // 21
    "    return !big(r);\n"                         // 22
    "}\n";                                          // 23

static char const inl_source[] =
    "static int twice(int x)\n"                   // 1
    "{\n"                                          // 2
    "    return x * 2;\n"                          // 3
    "}\n"                                          // 4
    "static int thrice(int x)\n"                  // 5
    "{\n"                                          // 6
    "    return twice(x) + x;\n"                   // 7
    "}\n"                                          // 8
    "int main(int argc, char **argv)\n"           // 9
    "{\n"                                          // 10
    "    return thrice(argc) - 6;\n"               // 11
    "}\n";                                         // 12

// inl.c's program at -O1: twice inlined into thrice, thrice into main
static int inl(char const *dir)
{
    char path[4096];
    av_arena a = av_newarena(1 << 20);
    av_module *m = av_new(&a);
    av_optlevel(m, 1);
    snprintf(path, sizeof(path), "%s/inl.c", dir);
    av_srcfile(m, (av_str){path, (ptrdiff_t)strlen(path)});
    FILE *f = fopen(path, "w");
    if (!f) return 1;
    fputs(inl_source, f);
    fclose(f);
    av_fn *tw = av_func(m, AV_S("twice"), AV_I32);
    av_symflags(m, AV_S("twice"), AV_STATIC);
    av_loc(tw, 1, 1);
    av_val x = av_param(tw, AV_I32);
    av_name(tw, x, AV_S("x"));
    av_loc(tw, 3, 5);
    av_ret(tw, av_mul(tw, x, av_int(tw, AV_I32, 2)));
    av_fn *th = av_func(m, AV_S("thrice"), AV_I32);
    av_symflags(m, AV_S("thrice"), AV_STATIC);
    av_loc(th, 5, 1);
    av_val y = av_param(th, AV_I32);
    av_name(th, y, AV_S("x"));
    av_loc(th, 7, 5);
    av_ret(th, av_add(th, av_call(th, av_sym(th, AV_S("twice")), AV_I32, AV_ARGS(y)), y));
    av_fn *mn = av_func(m, AV_S("main"), AV_I32);
    av_loc(mn, 9, 1);
    av_val argc = av_param(mn, AV_I32);
    av_name(mn, argc, AV_S("argc"));
    av_param(mn, AV_PTR);
    av_loc(mn, 11, 5);
    av_ret(mn, av_sub(mn, av_call(mn, av_sym(mn, AV_S("thrice")), AV_I32, AV_ARGS(argc)), av_int(mn, AV_I32, 6)));
    av_str exe = av_link(&a, m, 0);
    if (!exe.data) return av_printerrors(m);
    snprintf(path, sizeof(path), "%s/inl", dir);
    if (!av_writefile(path, exe, 1)) return 1;
    av_str obj = av_object(&a, m);
    if (!obj.data) return av_printerrors(m);
    snprintf(path, sizeof(path), "%s/inl.o", dir);
    return !av_writefile(path, obj, 0);
}

int main(int argc, char **argv)
{
    if (argc != 2) return 2;
#ifndef DBG_JIT
    if (inl(argv[1])) return 1;
#endif
    char path[4096];
    av_arena a = av_newarena(1 << 20);
    av_module *m = av_new(&a);
    snprintf(path, sizeof(path), "%s/dbg.c", argv[1]);
    av_srcfile(m, (av_str){path, (ptrdiff_t)strlen(path)});
    FILE *f = fopen(path, "w");
    if (!f) return 1;
    fputs(source, f);
    fclose(f);

    // a mangled symbol, square in the debugger (av_dbgname)
    av_fn *sq = av_func(m, AV_S("dbg.square.1"), AV_I32);
    av_dbgname(sq, AV_S("square"));
    av_loc(sq, 1, 1);
    av_val x = av_param(sq, AV_I32);
    av_name(sq, x, AV_S("x"));
    av_loc(sq, 3, 5);
    av_val y = av_var(sq, AV_I32);
    av_name(sq, y, AV_S("y"));
    av_set(sq, y, av_mul(sq, x, x));
    av_loc(sq, 4, 5);
    av_ret(sq, y);

    av_fn *sm = av_func(m, AV_S("sum"), AV_I32);
    av_loc(sm, 7, 1);
    av_val n = av_param(sm, AV_I32);
    av_name(sm, n, AV_S("n"));
    av_loc(sm, 9, 5);
    av_val s = av_var(sm, AV_I32);
    av_name(sm, s, AV_S("s"));
    av_set(sm, s, av_int(sm, AV_I32, 0));
    av_loc(sm, 10, 10);
    av_val i = av_var(sm, AV_I32);
    av_name(sm, i, AV_S("i"));
    av_set(sm, i, av_int(sm, AV_I32, 0));
    av_loop(sm);
        av_loc(sm, 10, 21);
        av_breakif(sm, av_ge(sm, i, n));
        av_loc(sm, 11, 9);
        av_val sqi = av_call(sm, av_sym(sm, AV_S("dbg.square.1")), AV_I32, AV_ARGS(i));
        av_set(sm, s, av_add(sm, s, sqi));
    av_next(sm);
        av_loc(sm, 10, 28);
        av_set(sm, i, av_add(sm, i, av_int(sm, AV_I32, 1)));
    av_end(sm);
    av_loc(sm, 12, 5);
    av_ret(sm, s);

    av_fn *bg = av_func(m, AV_S("big"), AV_U8);   // a _Bool: true and false in the debugger
    av_dt_return(bg, av_dt_scalar(m, AV_S("_Bool"), AV_U8));
    av_loc(bg, 16, 1);
    av_val br = av_param(bg, AV_I32);
    av_name(bg, br, AV_S("r"));
    av_loc(bg, 16, 20);
    av_ret(bg, av_cast(bg, AV_U8, av_gt(bg, br, av_int(bg, AV_I32, 9))));

    av_fn *nl = av_func(m, AV_S("nolines"), AV_I32);   // no source lines: line 0, not big's
    av_ret(nl, av_int(nl, AV_I32, 0));

    av_type pt = av_struct(m, 2, (av_type[]){AV_F64, AV_F64});
    av_fn *mn = av_func(m, AV_S("main"), AV_I32);
    av_loc(mn, 17, 1);
    av_loc(mn, 19, 5);
    av_val p = av_local(mn, pt);
    av_name(mn, p, AV_S("p"));
    av_store(mn, av_field(mn, p, pt, 0), av_float(mn, AV_F64, 1.5));
    av_store(mn, av_field(mn, p, pt, 1), av_float(mn, AV_F64, 2.5));
    av_loc(mn, 20, 5);
    av_val r = av_var(mn, AV_I32);
    av_name(mn, r, AV_S("r"));
    av_set(mn, r, av_call(mn, av_sym(mn, AV_S("sum")), AV_I32, AV_ARGS(av_int(mn, AV_I32, 4))));
    av_loc(mn, 21, 5);
    av_val xy = av_add(mn, av_load(mn, AV_F64, av_field(mn, p, pt, 0)),
                       av_load(mn, AV_F64, av_field(mn, p, pt, 1)));
    av_call(mn, av_sym(mn, AV_S("printf")), AV_I32,
            AV_ARGS(av_string(mn, AV_S("%d %g\n")), r, xy));
    av_loc(mn, 22, 5);
    av_val ok = av_call(mn, av_sym(mn, AV_S("big")), AV_U8, AV_ARGS(r));
    av_ret(mn, av_eq(mn, ok, av_int(mn, AV_U8, 0)));

#ifdef DBG_JIT   // run it in the JIT instead (gdb reads its debug info through the JIT interface)
    av_jit *j = av_jit_new(&a, m, 0, 0);
    if (!j) return av_printerrors(m);
    int (*jmain)(void) = (int (*)(void))av_jit_fn(j, AV_S("main"));
    int rc = jmain();
    av_jit_free(j);
    return rc;
#endif
    av_str exe = av_link(&a, m, 0);
    if (!exe.data) return av_printerrors(m);
    snprintf(path, sizeof(path), "%s/dbg", argv[1]);
    if (!av_writefile(path, exe, 1)) return 1;
    av_str obj = av_object(&a, m);
    if (!obj.data) return av_printerrors(m);
    snprintf(path, sizeof(path), "%s/dbg.o", argv[1]);
    return !av_writefile(path, obj, 0);
}
