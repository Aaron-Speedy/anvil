// An expression compiler: the expression in x and y becomes a function
// double calc(double x, double y), compiled to machine code and called.
//   cc -o calc calc.c -lm && ./calc '(x + 1) * (y - 2) / 4' 3 10
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "../anvil.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char const *p;   // the rest of the expression
static av_fn *f;        // the function being built
static av_val x, y;     // its parameters

static void fail(void)
{
    fprintf(stderr, "calc: unexpected '%s'\n", *p ? p : "end");
    exit(1);
}
static int eat(char c)
{
    while (*p == ' ') p++;
    return *p == c ? (p++, 1) : 0;
}

// expr: term (+ term | - term)*   term: unary (* unary | / unary)*
// unary: -unary | sqrt unary | (expr) | x | y | number
static av_val expr(void);
static av_val unary(void)
{
    if (eat('-')) return av_neg(f, unary());
    if (eat('(')) { av_val v = expr(); if (!eat(')')) fail(); return v; }
    if (eat('x')) return x;
    if (eat('y')) return y;
    if (!strncmp(p, "sqrt", 4)) { p += 4; return av_sqrt(f, unary()); }
    char *end;
    double d = strtod(p, &end);
    if (end == p) fail();
    p = end;
    return av_f64(f, d);
}
static av_val term(void)
{
    av_val v = unary();
    for (;;) {
        if (eat('*'))      v = av_mul(f, v, unary());
        else if (eat('/')) v = av_div(f, v, unary());
        else return v;
    }
}
static av_val expr(void)
{
    av_val v = term();
    for (;;) {
        if (eat('+'))      v = av_add(f, v, term());
        else if (eat('-')) v = av_sub(f, v, term());
        else return v;
    }
}

int main(int argc, char **argv)
{
    if (argc != 4) {
        fprintf(stderr, "usage: calc EXPR X Y\n");
        return 1;
    }
    av_arena   a = av_newarena(1 << 20);
    av_module *m = av_new(&a);
    av_optlevel(m, 1);

    f = av_func(m, AV_S("calc"), AV_F64);
    x = av_param(f, AV_F64);
    y = av_param(f, AV_F64);
    p = argv[1];
    av_ret(f, expr());
    while (*p == ' ') p++;
    if (*p) fail();   // input left over

    av_jit *j = av_jit_new(&a, m, 0, 0);
    if (!j) {
        return av_printerrors(m);
    }
    double (*calc)(double, double) = (double (*)(double, double))av_jit_fn(j, AV_S("calc"));
    printf("%g\n", calc(atof(argv[2]), atof(argv[3])));
    av_jit_free(j);
    av_freechain(&a);
    return 0;
}
