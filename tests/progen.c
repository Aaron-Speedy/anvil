// progen: random programs, built through anvil and written as C
//
// From a seed, generate a few functions of random statements (integer and
// float arithmetic of every type, conversions, comparisons, if/else,
// loops with break and continue, switches, stack arrays, globals, calls)
// in two forms at once: anvil API calls and equivalent C, written so the
// C has no undefined behaviour. main (in C) runs both and prints results.
//
//   progen SEED c out.c     C half with main
//   progen SEED o out.o     anvil half as an object
//   progen SEED x out C.o   executable linked by anvil
//   progen SEED j C.o       run in process
//
// With ANVIL_TARGET=aarch64 the anvil half is for AArch64 and the C half
// freestanding (for clang --target=aarch64, with tests/a64rt.c's printf);
// x links any number of objects. With ANVIL_TARGET=win64 it is for Windows
// (a COFF object; x links a PE executable). With ANVIL_TARGET=wasm32 it is
// a relocatable object for wasm-ld (the C half for clang --target=wasm32);
// with ANVIL_TARGET=js the same, the module's target AV_JS.
// (anvil.h's implementation is linked in: anvil_o in tests/lib.sh; to build
// this file alone, add -DANVIL_IMPLEMENTATION)
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

static unsigned long long rng;
static unsigned rnd(unsigned n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (unsigned)((rng >> 11) % n);
}

static FILE *out;
static av_module *M;
static av_fn *F;

// C text is built in growing strings
typedef struct { char *s; size_t n, cap; } Str;
static char *vfmt(char const *fmt, va_list ap)
{
    va_list aq;
    va_copy(aq, ap);
    int n = vsnprintf(0, 0, fmt, aq);
    va_end(aq);
    char *s = malloc((size_t)n + 1);
    vsnprintf(s, (size_t)n + 1, fmt, ap);
    return s;
}

static void sput(Str *b, char const *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *tmp = vfmt(fmt, ap);
    int n = (int)strlen(tmp);
    va_end(ap);
    if (b->n + (size_t)n + 1 > b->cap) {
        b->cap = (b->n + (size_t)n + 1) * 2;
        b->s = realloc(b->s, b->cap);
    }
    memcpy(b->s + b->n, tmp, (size_t)n + 1);
    b->n += (size_t)n;
    free(tmp);
}

enum { I8, U8, I16, U16, I32, I64, F32, F64, NT };
static av_type avt[NT] = {AV_I8, AV_U8, AV_I16, AV_U16, AV_I32, AV_I64, AV_F32, AV_F64};
static char const *ct[NT] = {"int8_t", "uint8_t", "int16_t", "uint16_t", "int32_t", "int64_t",
                             "float", "double"};
static int isf(int t) { return t >= F32; }

typedef struct { char *c; av_val v; int t; } E;   // an expression

static char *fmtstr(char const *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *s = vfmt(fmt, ap);
    va_end(ap);
    return s;
}

// variables of the current function
typedef struct { char name[16]; av_val v; int t; } Var;
static Var vars[64];
static int nvars;
static av_val arr, garr;   // local array (8 x i64), global array (16 x i64)
static int infn, loopdepth, nfuncs;
static Str body;
static int indent;

static void line(char const *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    char *tmp = vfmt(fmt, ap);
    va_end(ap);
    sput(&body, "%*s%s\n", indent*4, "", tmp);
    free(tmp);
}

static E econst(int t)
{
    E e;
    e.t = t;
    if (isf(t)) {
        double d = (double)((int)rnd(2001) - 1000) / (1 << rnd(4));
        e.c = fmtstr("(%s)%.17g", ct[t], d);
        e.v = av_float(F, avt[t], d);
        return e;
    }
    long long v;
    switch (rnd(4)) {
    case 0: v = (long long)rnd(8) - 4; break;
    case 1: v = (long long)rnd(1000); break;
    case 2: v = (long long)(((unsigned long long)rnd(1u << 31) << 33) ^ rnd(1u << 31)); break;
    default: v = -(long long)rnd(1u << 30) * 7; break;
    }
    switch (t) {
    case I8: v = (int8_t)v; break;
    case U8: v = (uint8_t)v; break;
    case I16: v = (int16_t)v; break;
    case U16: v = (uint16_t)v; break;
    case I32: v = (int32_t)v; break;
    }
    e.c = t == I64 ? fmtstr("(int64_t)%lldLL", v) : fmtstr("(%s)%lld", ct[t], v);
    if (t == I64 && v == INT64_MIN) e.c = fmtstr("INT64_MIN");
    e.v = av_int(F, avt[t], v);
    return e;
}

static Var *pickvar(int t)
{
    int cand[64], n = 0;
    for (int i = 0; i < nvars; i++) if (vars[i].t == t) cand[n++] = i;
    return n ? &vars[cand[rnd((unsigned)n)]] : 0;
}

static E expr(int t, int depth);

// C conversion of an expression of type from to type to, as av_cast does.
static E convert(E a, int to, int uns)
{
    E e;
    e.t = to;
    int from = a.t;
    if (!isf(from) && !isf(to)) {
        if (to == I64 && from != I64 && uns) e.c = fmtstr("(int64_t)(uint32_t)(int32_t)(%s)", a.c);
        else e.c = fmtstr("(%s)(%s)", ct[to], a.c);
        e.v = uns ? av_ucast(F, avt[to], a.v) : av_cast(F, avt[to], a.v);
        return e;
    }
    if (!isf(from) && isf(to)) {
        if (uns && from == I64) e.c = fmtstr("(%s)(uint64_t)(%s)", ct[to], a.c);
        else if (uns) e.c = fmtstr("(%s)(uint32_t)(int32_t)(%s)", ct[to], a.c);
        else e.c = fmtstr("(%s)(%s)", ct[to], a.c);
        e.v = uns ? av_ucast(F, avt[to], a.v) : av_cast(F, avt[to], a.v);
        return e;
    }
    if (isf(from) && isf(to)) {
        e.c = fmtstr("(%s)(%s)", ct[to], a.c);
        e.v = av_cast(F, avt[to], a.v);
        return e;
    }
    abort();
}

static E binop(int t, int depth)
{
    E a = expr(t, depth + 1), b = expr(t, depth + 1), e;
    e.t = t;
    int op = (int)rnd(isf(t) ? 4 : 11);
    static char const *cop[] = {"+", "-", "*", "/", "/", "%", "%", "&", "|", "^", "<<"};
    if (isf(t)) {
        av_val (*fn[])(av_fn *, av_val, av_val) = {av_add, av_sub, av_mul, av_div};
        if (op == 3) {
            // the divisor is never zero: a zero of either sign becomes 1
            // (gcc does not keep the sign of zeros, see hash)
            e.c = fmtstr("(%s)((%s) / ((%s) == 0 ? (%s)1 : (%s)))", ct[t], a.c, b.c, ct[t], b.c);
            av_val d = av_var(F, avt[t]);
            av_set(F, d, b.v);
            av_if(F, av_eq(F, d, av_float(F, avt[t], 0)));
                av_set(F, d, av_float(F, avt[t], 1));
            av_end(F);
            e.v = av_div(F, a.v, d);
            return e;
        }
        e.c = fmtstr("(%s)((%s) %s (%s))", ct[t], a.c, cop[op], b.c);
        e.v = fn[op](F, a.v, b.v);
        return e;
    }
    // integers: C arithmetic on the promoted value, made unsigned where
    // signed overflow could happen, then truncated back
    char const *ut = t == I64 ? "uint64_t" : "uint32_t";
    char const *st = t == I64 ? "int64_t" : "int32_t";
    switch (op) {
    case 0: case 1: case 2: case 7: case 8: case 9:
        e.c = fmtstr("(%s)((%s)(%s)(%s) %s (%s)(%s)(%s))", ct[t], ut, st, a.c, cop[op], ut, st, b.c);
        break;
    case 10: {
        int w = t == I64 ? 63 : 31;
        e.c = fmtstr("(%s)((%s)(%s)(%s) << ((%s)(%s) & %d))", ct[t], ut, st, a.c, st, b.c, w);
        break;
    }
    }
    av_val (*fn[])(av_fn *, av_val, av_val) = {av_add, av_sub, av_mul, 0, 0, 0, 0, av_and,
                                                av_or, av_xor, av_shl};
    if (op < 3 || op >= 7) {
        e.v = fn[op](F, a.v, b.v);
        return e;
    }
    // division: the divisor made nonzero and never -1: (b & -2) | 2
    av_val d = av_or(F, av_and(F, b.v, av_int(F, avt[t], -2)), av_int(F, avt[t], 2));
    char *dc = fmtstr("(((%s)(%s) & -2) | 2)", st, b.c);
    int uns = op == 4 || op == 6;
    if (uns) {
        e.c = fmtstr("(%s)((%s)(%s)(%s) %s (%s)%s)", ct[t], ut, st, a.c, cop[op], ut, dc);
        e.v = op == 4 ? av_udiv(F, a.v, d) : av_urem(F, a.v, d);
    } else {
        e.c = fmtstr("(%s)((%s)(%s) %s %s)", ct[t], st, a.c, cop[op], dc);
        e.v = op == 3 ? av_div(F, a.v, d) : av_rem(F, a.v, d);
    }
    return e;
}

static E shiftr(int t, int depth)
{
    E a = expr(t, depth + 1), b = expr(rnd(2) ? I32 : t, depth + 1), e;
    e.t = t;
    int w = t == I64 ? 63 : 31;
    char const *ut = t == I64 ? "uint64_t" : "uint32_t";
    char const *st = t == I64 ? "int64_t" : "int32_t";
    char const *bt = b.t == I64 ? "int64_t" : "int32_t";
    if (rnd(2)) {
        e.c = fmtstr("(%s)((%s)(%s) >> ((%s)(%s) & %d))", ct[t], st, a.c, bt, b.c, w);
        e.v = av_shr(F, a.v, b.v);
    } else {
        e.c = fmtstr("(%s)((%s)(%s)(%s) >> ((%s)(%s) & %d))", ct[t], ut, st, a.c, bt, b.c, w);
        e.v = av_ushr(F, a.v, b.v);
    }
    return e;
}

static E compare(int depth)
{
    int t = (int)rnd(NT);
    E a = expr(t, depth + 1), b = expr(t, depth + 1), e;
    e.t = I32;
    int op = (int)rnd(isf(t) ? 6 : 10);
    static char const *cop[] = {"==", "!=", "<", "<=", ">", ">=", "<", "<=", ">", ">="};
    if (op >= 6) {
        char const *ut = t == I64 ? "uint64_t" : "uint32_t";
        char const *st = t == I64 ? "int64_t" : "int32_t";
        e.c = fmtstr("((%s)(%s)(%s) %s (%s)(%s)(%s))", ut, st, a.c, cop[op], ut, st, b.c);
    } else {
        e.c = fmtstr("((%s) %s (%s))", a.c, cop[op], b.c);
    }
    e.v = av_cmp(F, op, a.v, b.v);
    return e;
}

static E expr(int t, int depth)
{
    int k = depth > 3 ? (int)rnd(2) : (int)rnd(10);
    E e;
    switch (k) {
    case 0: {
        Var *v = pickvar(t);
        if (v) {
            e.t = t;
            e.c = fmtstr("%s", v->name);
            e.v = v->v;
            return e;
        }
        return econst(t);
    }
    case 1: return econst(t);
    case 2: case 3: case 4: return binop(t, depth);
    case 5:
        if (!isf(t)) return shiftr(t, depth);
        return binop(t, depth);
    case 6:
        if (t == I32) return compare(depth);
        // fallthrough
    case 7: {   // conversion from another type
        int from = (int)rnd(NT);
        if (isf(from) && !isf(t)) from = I32;
        return convert(expr(from, depth + 1), t, (int)rnd(2));
    }
    case 8: {   // load from the local or global array
        if (t != I64) return convert(expr(I64, depth + 1), t, 0);
        E i = expr(I32, depth + 1);
        int g = (int)rnd(2);
        e.t = I64;
        e.c = fmtstr("%s[(%s) & %d]", g ? "G" : "arr", i.c, g ? 15 : 7);
        av_val idx = av_and(F, i.v, av_int(F, AV_I32, g ? 15 : 7));
        e.v = av_load(F, AV_I64, av_index(F, g ? garr : arr, AV_I64, idx));
        return e;
    }
    default: {   // neg / not
        E a = expr(t, depth + 1);
        e.t = t;
        if (isf(t)) {
            e.c = fmtstr("(-(%s))", a.c);
            e.v = av_neg(F, a.v);
        } else if (rnd(2)) {
            char const *ut = t == I64 ? "uint64_t" : "uint32_t";
            char const *st = t == I64 ? "int64_t" : "int32_t";
            e.c = fmtstr("(%s)(-(%s)(%s)(%s))", ct[t], ut, st, a.c);
            e.v = av_neg(F, a.v);
        } else {
            e.c = fmtstr("(%s)(~(%s))", ct[t], a.c);
            e.v = av_not(F, a.v);
        }
        return e;
    }
    }
}

// hash a value into h: floats by their bits, NaN and zero made canonical
// (gcc folds 0.0 - x into -x even at -O0, so zeros' signs differ)
static void hash(E e)
{
    av_val h = vars[0].v;
    av_val x;
    char *xc;
    if (isf(e.t)) {
        // h = h*31 + (x == x ? (int64)bits(x as double) : 1)
        av_val d = e.t == F32 ? av_cast(F, AV_F64, e.v) : e.v;
        av_val t = av_var(F, AV_F64);
        av_set(F, t, d);
        av_val r = av_var(F, AV_I64);
        av_set(F, r, av_int(F, AV_I64, 1));
        av_if(F, av_eq(F, t, t));
            av_set(F, r, av_bitcast(F, AV_I64, t));
            av_if(F, av_eq(F, t, av_float(F, AV_F64, 0)));
                av_set(F, r, av_int(F, AV_I64, 0));
            av_end(F);
        av_end(F);
        x = r;
        xc = fmtstr("fbits((double)(%s))", e.c);
    } else {
        x = av_cast(F, AV_I64, e.v);
        xc = fmtstr("(int64_t)(%s)", e.c);
    }
    av_set(F, h, av_add(F, av_mul(F, h, av_int(F, AV_I64, 31)), x));
    line("h = (int64_t)((uint64_t)h * 31 + (uint64_t)%s);", xc);
}

static void stmts(int n, int depth);

static void stmt(int depth)
{
    int k = depth > 2 ? (int)rnd(4) : (int)rnd(11);
    switch (k) {
    case 0: case 1: {   // assignment
        Var *v = &vars[1 + rnd((unsigned)(nvars - 1))];
        E e = expr(v->t, 0);
        line("%s = %s;", v->name, e.c);
        av_set(F, v->v, e.v);
    } break;
    case 2: hash(expr((int)rnd(NT), 0)); break;
    case 3: {   // store to an array
        E i = expr(I32, 1), x = expr(I64, 1);
        int g = (int)rnd(2);
        line("%s[(%s) & %d] = %s;", g ? "G" : "arr", i.c, g ? 15 : 7, x.c);
        av_val idx = av_and(F, i.v, av_int(F, AV_I32, g ? 15 : 7));
        av_store(F, av_index(F, g ? garr : arr, AV_I64, idx), x.v);
    } break;
    case 4: case 5: {   // if / else
        E c = compare(1);
        line("if (%s) {", c.c);
        av_if(F, c.v);
        indent++;
        stmts(1 + (int)rnd(3), depth + 1);
        indent--;
        if (rnd(2)) {
            line("} else {");
            av_else(F);
            indent++;
            stmts(1 + (int)rnd(3), depth + 1);
            indent--;
        }
        line("}");
        av_end(F);
    } break;
    case 6: case 7: {   // counted loop; the counter is not in vars
        static int nloops;
        Var cv, *v = &cv;
        snprintf(v->name, sizeof(v->name), "iL%d", nloops++);
        v->t = I32;
        v->v = av_var(F, AV_I32);
        int n = 1 + (int)rnd(6);
        sput(&body, "%*sint32_t %s;\n", indent*4, "", v->name);
        line("for (%s = 0; %s < %d; %s++) {", v->name, v->name, n, v->name);
        av_set(F, v->v, av_int(F, AV_I32, 0));
        av_loop(F);
        av_breakif(F, av_ge(F, v->v, av_int(F, AV_I32, n)));
        indent++;
        loopdepth++;
        stmts(1 + (int)rnd(4), depth + 1);
        loopdepth--;
        indent--;
        line("}");
        av_next(F);
        av_set(F, v->v, av_add(F, v->v, av_int(F, AV_I32, 1)));
        av_end(F);
    } break;
    case 8: {   // break / continue under a condition
        if (!loopdepth) { hash(expr(I64, 0)); break; }
        E c = compare(2);
        int brk = (int)rnd(2);
        line("if (%s) %s;", c.c, brk ? "break" : "continue");
        if (brk) av_breakif(F, c.v);
        else av_continueif(F, c.v);
    } break;
    case 9: {   // switch
        E x = expr(I32, 1);
        line("switch ((%s) & 7) {", x.c);
        av_switch(F, av_and(F, x.v, av_int(F, AV_I32, 7)));
        int ncase = 1 + (int)rnd(4);
        int used = 0;
        for (int i = 0; i < ncase; i++) {
            int cv = (int)rnd(8);
            if (used & (1 << cv)) continue;
            used |= 1 << cv;
            line("case %d:", cv);
            av_case(F, cv);
            indent++;
            stmts(1 + (int)rnd(2), depth + 1);
            if (rnd(3)) {
                line("break;");
                av_break(F);
            }
            indent--;
        }
        if (rnd(2)) {
            line("default:");
            av_default(F);
            indent++;
            stmts(1, depth + 1);
            indent--;
        }
        line("}");
        av_end(F);
    } break;
    default: {   // call an earlier function
        if (!infn) { hash(expr(I64, 0)); break; }
        int callee = (int)rnd((unsigned)infn);
        E a = expr(I64, 1), b = expr(I64, 1), c = expr(F64, 1);
        Var *v = &vars[1 + rnd((unsigned)(nvars - 1))];
        while (v->t != I64) v = &vars[1 + rnd((unsigned)(nvars - 1))];
        line("%s = PFX(f%d)(%s, %s, %s);", v->name, callee, a.c, b.c, c.c);
        char name[16];
        snprintf(name, sizeof(name), "a_f%d", callee);
        av_val r = av_call(F, av_sym(F, (av_str){name, (ptrdiff_t)strlen(name)}), AV_I64,
                           AV_ARGS(a.v, b.v, c.v));
        av_set(F, v->v, r);
    } break;
    }
}

// Statements listed in $PROGEN_MUTE (comma-separated numbers) are kept
// but never run: wrapped in "if (0)" on both sides. For reducing tests.
static int nstmt;
static int muted(int k)
{
    char const *m = getenv("PROGEN_MUTE");
    while (m && *m) {
        if (atoi(m) == k) return 1;
        m = strchr(m, ',');
        if (m) m++;
    }
    return 0;
}

static void stmts(int n, int depth)
{
    for (int i = 0; i < n; i++) {
        int k = nstmt++;
        av_loc(F, k + 1, 0);   // statement numbers, for reading dumps
        if (muted(k)) {
            line("if (0) { /* %d */", k);
            av_if(F, av_int(F, AV_I32, 0));
            indent++;
            stmt(depth);
            indent--;
            line("}");
            av_end(F);
        } else {
            stmt(depth);
        }
    }
}

static void genfn(int k, Str *cfile)
{
    char name[16];
    snprintf(name, sizeof(name), "a_f%d", k);
    F = av_func(M, (av_str){name, (ptrdiff_t)strlen(name)}, AV_I64);
    nvars = 0;
    body.n = 0;
    if (body.s) body.s[0] = 0;
    indent = 1;
    // h, then parameters, then locals of every type
    Var *h = &vars[nvars++];
    strcpy(h->name, "h");
    h->t = I64;
    h->v = av_var(F, AV_I64);
    av_set(F, h->v, av_int(F, AV_I64, 7));
    if (getenv("PROGEN_DEBUG")) av_name(F, h->v, AV_S("h"));
    char const *pn[3] = {"p0", "p1", "p2"};
    int pt[3] = {I64, I64, F64};
    for (int i = 0; i < 3; i++) {
        Var *v = &vars[nvars++];
        strcpy(v->name, pn[i]);
        v->t = pt[i];
        v->v = av_param(F, avt[pt[i]]);
        if (getenv("PROGEN_DEBUG")) av_name(F, v->v, (av_str){v->name, 2});
    }
    sput(cfile, "int64_t PFX(f%d)(int64_t p0, int64_t p1, double p2)\n{\n", k);
    sput(cfile, "    int64_t h = 7;\n    int64_t arr[8] = {0};\n");
    arr = av_local(F, av_array(M, AV_I64, 8));
    for (int i = 0; i < 8; i++) av_store(F, av_index(F, arr, AV_I64, av_int(F, AV_I32, i)),
                                         av_int(F, AV_I64, 0));
    garr = av_sym(F, AV_S("a_G"));
    for (int t = 0; t < NT; t++) {
        for (int j = 0; j < 2; j++) {
            Var *v = &vars[nvars++];
            snprintf(v->name, sizeof(v->name), "v%d_%d", t, j);
            v->t = t;
            v->v = av_var(F, avt[t]);
            if (getenv("PROGEN_DEBUG")) av_name(F, v->v, (av_str){v->name, (ptrdiff_t)strlen(v->name)});
            E c = econst(t);
            av_set(F, v->v, c.v);
            sput(cfile, "    %s %s = %s;\n", ct[t], v->name, c.c);
        }
    }
    infn = k;
    stmts(4 + (int)rnd(10), 0);
    for (int i = 0; i < nvars; i++) {
        E e = {vars[i].name, vars[i].v, vars[i].t};
        if (i) hash(e);
    }
    sput(cfile, "%s", body.s ? body.s : "");
    sput(cfile, "    return h;\n}\n\n");
    av_ret(F, h->v);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: progen SEED c|o|x|j ...\n");
        return 2;
    }
    rng = strtoull(argv[1], 0, 10) * 0x9e3779b97f4a7c15ull + 1;
    for (int i = 0; i < 4; i++) rnd(2);
    av_arena a = av_newarena(1 << 22);
    M = av_new(&a);
    char const *tgt = getenv("ANVIL_TARGET");
    int a64 = tgt && (!strcmp(tgt, "aarch64") || !strcmp(tgt, "llvm-aarch64"));
    if (a64) av_target(M, tgt[0] == 'l' ? AV_LLVM_AARCH64 : AV_AARCH64);
    if (tgt && !strcmp(tgt, "win64")) av_target(M, AV_X86_64_WIN);
    if (tgt && !strcmp(tgt, "wasm32")) av_target(M, AV_WASM32);
    if (tgt && !strcmp(tgt, "c")) av_target(M, AV_C);   // o: the C source
    if (tgt && !strcmp(tgt, "js")) av_target(M, AV_JS);   // o: a wasm32 object, for av_link's JavaScript
    if (tgt && !strcmp(tgt, "llvm")) av_target(M, AV_LLVM);   // o: LLVM IR
    if (getenv("ANVIL_OPT")) av_optlevel(M, atoi(getenv("ANVIL_OPT")));
#ifdef ANVIL_IMPLEMENTATION   // bisecting passes: the implementation's own statics
    if (getenv("ANVIL_OPTSTOP")) av_optstop_ = atoi(getenv("ANVIL_OPTSTOP"));
    if (getenv("ANVIL_OPTBITS")) av_optbits_ = atoi(getenv("ANVIL_OPTBITS"));
#endif
    if (getenv("PROGEN_DEBUG")) av_srcfile(M, AV_S("prog.c"));   // line = statement + 1
    char mode = argv[2][0];
    Str cf = {0};
    nfuncs = 1 + (int)rnd(4);
    av_data *g = av_global(M, AV_S("a_G"), 0);
    long long ginit[16];
    for (int i = 0; i < 16; i++) {
        ginit[i] = (long long)rnd(1u << 31) * (long long)rnd(1000) - 100000;
        av_dint(g, AV_I64, ginit[i]);
    }
    for (int k = 0; k < nfuncs; k++) genfn(k, &cf);
    if (mode == 'c') {
        out = fopen(argv[3], "w");
        if (!out) return 1;
        if (a64) fprintf(out, "#include <stdint.h>\nint printf(const char *, ...);\nint puts(const char *);\n"
                              "void *memcpy(void *, const void *, unsigned long);\n");
        else fprintf(out, "#include <stdio.h>\n#include <stdint.h>\n#include <string.h>\n");
        fprintf(out, "static int64_t fbits(double x) { int64_t r; if (x != x) return 1;"
                     " if (x == 0) return 0; memcpy(&r, &x, 8); return r; }\n");
        fprintf(out, "int64_t c_G[16] = {");
        for (int i = 0; i < 16; i++) fprintf(out, "%s%lldLL", i ? ", " : "", ginit[i]);
        fprintf(out, "};\nextern int64_t a_G[16];\n");
        for (int k = 0; k < nfuncs; k++) fprintf(out, "int64_t a_f%d(int64_t, int64_t, double);\n", k);
        fprintf(out, "#define PFX(x) c_##x\n#define G c_G\n%s", cf.s);
        fprintf(out, "int main(void)\n{\n    int bad = 0;\n");
        for (int k = 0; k < nfuncs; k++) {
            for (int r = 0; r < 3; r++) {
                long long x = (long long)rnd(2000) - 1000, y = (long long)rnd(1u << 31) * 3;
                double z = (double)((int)rnd(200) - 100) / 4;
                fprintf(out, "    { int64_t c = c_f%d(%lldLL, %lldLL, %.17g), "
                             "a = a_f%d(%lldLL, %lldLL, %.17g);\n", k, x, y, z, k, x, y, z);
                fprintf(out, "      printf(\"%%lld %%lld\\n\", (long long)c, (long long)a);"
                             " bad |= c != a; }\n");
            }
        }
        fprintf(out, "    for (int i = 0; i < 16; i++) bad |= c_G[i] != a_G[i];\n");
        fprintf(out, "    puts(bad ? \"MISMATCH\" : \"same\");\n    return bad;\n}\n");
        return fclose(out) != 0;
    }
    if (av_printerrors(M)) return 3;
    if (mode == 'o') {
        av_str o = av_object(&a, M);
        if (!o.data) return av_printerrors(M), 3;
        return !av_writefile(argv[3], o, 0);
    }
    if (mode == 'd' || mode == 'D') {   // D: after optimization
        if (mode == 'D') av_object(&a, M);
        av_str d = av_dump(&a, M);
        fwrite(d.data, 1, (size_t)d.len, stdout);
        return 0;
    }
    if (mode == 'x') {
        av_str objs[8];
        int n = 0;
        for (int i = 4; i < argc && n < 8; i++) objs[n++] = av_readfile(&a, argv[i]);
        av_linkopts lo = {objs, n, 0, 0, {0, 0}, {0, 0}};
        av_str x = av_link(&a, M, &lo);
        if (!x.data) return av_printerrors(M), 3;
        return !av_writefile(argv[3], x, 1);
    }
    if (mode == 'j') {
        av_str obj = av_readfile(&a, argv[3]);
        av_jit *j = av_jit_objs(&a, M, &obj, 1, 0, 0);
        if (!j) return av_printerrors(M), 3;
        int (*mainfn)(void) = (int (*)(void))av_jit_fn(j, AV_S("main"));
        int r = mainfn();
        fflush(stdout);
        return r;
    }
    return 2;
}
