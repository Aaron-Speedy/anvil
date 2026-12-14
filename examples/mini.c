// A small language compiled to an executable: functions, variables,
// while, if and else, of 64-bit integers, with print. gdb steps through
// the result by the source's lines.
//   cc -o mini mini.c && ./mini fib.mini && ./a.out
//
//   fn fib(n) { if n < 2 { return n; } return fib(n - 1) + fib(n - 2); }
//   fn main() { var i = 0; while i < 10 { print(fib(i)); i = i + 1; } return 0; }
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "../anvil.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char const *p;      // the rest of the source
static int         line = 1;
static char const *file;
static av_fn      *f;      // the function being built
static struct { av_str name; av_val v; } vars[100];   // in scope, innermost last
static int         nvars;

static void fail(char const *msg)
{
    fprintf(stderr, "%s:%d: %s\n", file, line, msg);
    exit(1);
}
static void space(void)
{
    for (;;) {
        if (*p == '\n') line++;
        if (isspace((unsigned char)*p)) p++;
        else if (p[0] == '/' && p[1] == '/') while (*p && *p != '\n') p++;
        else return;
    }
}
static int eat(char const *s)   // a word or a symbol
{
    space();
    size_t n = strlen(s);
    if (strncmp(p, s, n) || (isalpha((unsigned char)*s) && isalnum((unsigned char)p[n]))) return 0;
    p += n;
    return 1;
}
static void need(char const *s)
{
    if (!eat(s)) {
        fprintf(stderr, "%s:%d: expected '%s'\n", file, line, s);
        exit(1);
    }
}
static av_str name(void)
{
    space();
    char const *b = p;
    while (isalnum((unsigned char)*p) || *p == '_') p++;
    if (p == b) fail("expected a name");
    return (av_str){(char *)b, p - b};
}
static int same(av_str a, char const *s) { return a.len == (ptrdiff_t)strlen(s) && !memcmp(a.data, s, (size_t)a.len); }
static void define(av_str n, av_val v)
{
    if (nvars == 100) fail("too many variables");
    vars[nvars].name = n;
    vars[nvars++].v = v;
}
static av_val lookup(av_str n)
{
    for (int i = nvars - 1; i >= 0; i--)
        if (vars[i].name.len == n.len && !memcmp(vars[i].name.data, n.data, (size_t)n.len)) return vars[i].v;
    fail("unknown variable");
    return AV_NONE;
}

// expr: sum (cmp sum)?   sum: product (+ product | - product)*
// product: primary (* primary | / primary | % primary)*
// primary: number | name | name(args) | (expr) | -primary
static av_val expr(void);
static av_val primary(void)
{
    space();
    if (eat("(")) { av_val v = expr(); need(")"); return v; }
    if (eat("-")) return av_neg(f, primary());
    if (isdigit((unsigned char)*p)) return av_i64(f, strtoll(p, (char **)&p, 10));
    av_str n = name();
    if (!eat("(")) return lookup(n);
    av_val args[8];
    int32_t nargs = 0;
    if (!eat(")")) {
        do {
            if (nargs == 8) fail("too many arguments");
            args[nargs++] = expr();
        } while (eat(","));
        need(")");
    }
    if (same(n, "print")) {
        if (nargs != 1) fail("print takes one argument");
        av_callsym(f, AV_S("printf"), AV_I32, AV_ARGS(av_string(f, AV_S("%ld\n")), args[0]));
        return av_i64(f, 0);
    }
    return av_callsym(f, n, AV_I64, nargs, args);
}
static av_val product(void)
{
    av_val v = primary();
    for (;;) {
        if (eat("*"))      v = av_mul(f, v, primary());
        else if (eat("/")) v = av_div(f, v, primary());
        else if (eat("%")) v = av_rem(f, v, primary());
        else return v;
    }
}
static av_val sum(void)
{
    av_val v = product();
    for (;;) {
        if (eat("+"))      v = av_add(f, v, product());
        else if (eat("-")) v = av_sub(f, v, product());
        else return v;
    }
}
static av_val expr(void)
{
    static struct { char const *op; int32_t cmp; } cmps[] = {
        {"==", AV_EQ}, {"!=", AV_NE}, {"<=", AV_LE}, {">=", AV_GE}, {"<", AV_LT}, {">", AV_GT},
    };
    av_val v = sum();
    for (int i = 0; i < 6; i++)   // comparisons give an I32 0 or 1
        if (eat(cmps[i].op)) return av_cast(f, AV_I64, av_cmp(f, cmps[i].cmp, v, sum()));
    return v;
}
static void block(void);
static void statement(void)
{
    space();
    av_loc(f, line, 1);   // the instructions that follow come from this line
    if (eat("var")) {
        av_str n = name();
        av_val v = av_var(f, AV_I64);
        av_name(f, v, n);   // for gdb
        need("=");
        av_set(f, v, expr());
        define(n, v);
        need(";");
    } else if (eat("if")) {
        av_if(f, expr());
        block();
        if (eat("else")) {
            av_else(f);
            block();
        }
        av_end(f);
    } else if (eat("while")) {
        av_loop(f);
        av_breakif(f, av_eq(f, expr(), av_i64(f, 0)));
        block();
        av_end(f);
    } else if (eat("return")) {
        av_ret(f, expr());
        need(";");
    } else {   // assignment or a call
        char const *save = p;
        av_str n = name();
        if (eat("=")) {
            av_set(f, lookup(n), expr());
        } else {
            p = save;
            expr();
        }
        need(";");
    }
}
static void block(void)
{
    int outer = nvars;
    need("{");
    while (!eat("}")) statement();
    nvars = outer;
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: mini FILE\n");
        return 1;
    }
    av_arena a = av_newarena(1 << 20);
    file = argv[1];
    av_str src = av_readfile(&a, file);   // 0-terminated
    if (!src.data) {
        fprintf(stderr, "mini: cannot read %s\n", file);
        return 1;
    }
    p = src.data;
    av_module *m = av_new(&a);
    av_optlevel(m, 1);
    av_srcfile(m, av_cstr(file));   // debug information: lines of this file

    while (eat("fn")) {
        // fn name(a, b) { ... }: long name(long a, long b)
        av_str fname = name();
        f = av_func(m, fname, AV_I64);
        av_loc(f, line, 1);
        nvars = 0;
        need("(");
        if (!eat(")")) {
            do {
                av_str n = name();
                av_val v = av_param(f, AV_I64);
                av_name(f, v, n);
                define(n, v);
            } while (eat(","));
            need(")");
        }
        block();
        av_ret(f, av_i64(f, 0));   // falling off the end returns 0
    }
    space();
    if (*p) fail("expected fn");

    av_str exe = av_link(&a, m, 0);   // dynamic, against libc for printf
    if (!exe.data) {
        return av_printerrors(m);
    }
    return !av_writefile("a.out", exe, 1);
}
