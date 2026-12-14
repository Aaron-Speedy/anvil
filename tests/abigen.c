// abigen: random calling-convention tests between anvil and C
//
// From a seed, make random types (structs, unions, arrays of the C scalar
// types) and a random function signature, then write the same caller and
// callee twice: in C (for gcc) and through the anvil API. Every pairing
// is run: C->C, C->anvil, anvil->C, anvil->anvil. Callees record every
// argument they receive and return a known value, callers record what
// comes back, so the four runs must print the same thing.
//
//   abigen SEED c out.c      the C half (with main)
//   abigen SEED o out.o      the anvil half as an object
//   abigen SEED x out C.o    an executable linked by anvil
//   abigen SEED j C.o        run in process (JIT)
//
// With ANVIL_TARGET=aarch64: AArch64 (no long double), the C half
// freestanding for clang (tests/a64rt.c has printf); x links any number
// of objects. With ANVIL_TARGET=win64: Windows (COFF objects, PE executables;
// the C half for mingw-w64 gcc). With ANVIL_TARGET=wasm32: a relocatable
// object for wasm-ld beside clang --target=wasm32-wasip1's C half (long
// double is double in anvil there, so none is generated). ANVIL_TARGET=js:
// the same, the module's target AV_JS (its object is a wasm32 object).
// (anvil.h's implementation is linked in: anvil_o in tests/lib.sh; to build
// this file alone, add -DANVIL_IMPLEMENTATION)
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long long rng;
static unsigned rnd(unsigned n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (unsigned)((rng >> 11) % n);
}

enum { SC, ST, UN, AR };
enum { SCHAR, UCHAR, SHORT, USHORT, INT, UINT, LONG, FLOAT, DOUBLE, PTR, LDOUBLE, INT128, NSC };
static char const *cname[] = {
    "signed char", "unsigned char", "short", "unsigned short", "int", "unsigned",
    "long long", "float", "double", "void *", "long double", "__int128",
};
static av_type avsc[] = {AV_I8, AV_U8, AV_I16, AV_U16, AV_I32, AV_I32, AV_I64, AV_F32, AV_F64,
                         AV_PTR, AV_F80, AV_I128};
static int isfp(int sc) { return sc == FLOAT || sc == DOUBLE || sc == LDOUBLE; }

typedef struct T T;
struct T {
    int kind, sc, n, id;
    T *f[6];
    av_type av;
};

static T types[8192];
static int ntypes, nstructs;
static int a64;   // AArch64 or wasm32: no long double
static int w32;   // wasm32: 4-byte pointers

static T *scalar(int sc)
{
    T *t = &types[ntypes++];
    t->kind = SC;
    t->sc = sc;
    return t;
}

static T *gentype(int depth, int allowagg)
{
    if (!allowagg || depth > 2 || rnd(3) == 0) {
        int sc = (int)rnd(NSC);
        if ((sc == LDOUBLE || sc == INT128) && rnd(2)) sc = DOUBLE;   // less often
        if (sc == LDOUBLE && a64) sc = DOUBLE;
        return scalar(sc);
    }
    T *t = &types[ntypes++];
    t->kind = rnd(6) == 0 ? UN : rnd(5) == 0 ? AR : ST;
    t->id = nstructs++;
    if (t->kind == AR) {
        t->n = 1 + (int)rnd(4);
        t->f[0] = gentype(depth + 1, rnd(3) == 0);
        if (w32 && t->n == 1 && t->f[0]->kind == SC && t->f[0]->sc == INT128) t->f[0]->sc = LONG;
        return t;
    }
    t->n = 1 + (int)rnd(t->kind == UN ? 3 : 5);
    for (int i = 0; i < t->n; i++) t->f[i] = gentype(depth + 1, 1);
    if (w32 && t->n == 1 && t->f[0]->kind == SC && t->f[0]->sc == INT128) t->f[0]->sc = LONG;   // anvil: not done
    return t;
}

// C declarations, innermost first
static void cdecl_(FILE *o, T *t, int *done)
{
    if (t->kind == SC || done[t->id]) return;
    for (int i = 0; i < (t->kind == AR ? 1 : t->n); i++) cdecl_(o, t->f[i], done);
    done[t->id] = 1;
    if (t->kind == AR) {
        fprintf(o, "typedef struct { ");
    } else {
        fprintf(o, "typedef %s { ", t->kind == UN ? "union" : "struct");
    }
    for (int i = 0; i < (t->kind == AR ? 1 : t->n); i++) {
        T *f = t->f[i];
        if (f->kind == SC) fprintf(o, "%s ", cname[f->sc]);
        else fprintf(o, "t%d ", f->id);
        if (t->kind == AR) fprintf(o, "a[%d]; ", t->n);
        else fprintf(o, "f%d; ", i);
    }
    fprintf(o, "} t%d;\n", t->id);
}

static void ctype(FILE *o, T *t)
{
    if (t->kind == SC) fprintf(o, "%s", cname[t->sc]);
    else fprintf(o, "t%d", t->id);
}

static av_type avtype(av_module *m, T *t)
{
    if (t->av) return t->av;
    if (t->kind == SC) return t->av = avsc[t->sc];
    if (t->kind == AR) {
        // a struct wrapping an array, as in C
        av_type a = av_array(m, avtype(m, t->f[0]), t->n);
        return t->av = av_struct(m, 1, &a);
    }
    av_type f[6];
    for (int i = 0; i < t->n; i++) f[i] = avtype(m, t->f[i]);
    return t->av = t->kind == UN ? av_union(m, t->n, f) : av_struct(m, t->n, f);
}

// Leaves: every scalar reachable through first union members.
typedef struct { int sc; char path[128]; long long off; } Leaf;
static Leaf leaves[8192];
static int nleaves;

static void leafwalk(av_module *m, T *t, char const *path, long long off)
{
    if (t->kind == SC) {
        Leaf *l = &leaves[nleaves++];
        l->sc = t->sc;
        snprintf(l->path, sizeof(l->path), "%s", path);
        l->off = off;
        return;
    }
    char p[128];
    if (t->kind == AR) {
        av_type at = avtype(m, t);
        for (int i = 0; i < t->n; i++) {
            snprintf(p, sizeof(p), "%s.a[%d]", path, i);
            leafwalk(m, t->f[0], p, off + av_offsetof(m, at, 0) + i*av_sizeof(m, avtype(m, t->f[0])));
        }
        return;
    }
    for (int i = 0; i < (t->kind == UN ? 1 : t->n); i++) {
        snprintf(p, sizeof(p), "%s.f%d", path, i);
        leafwalk(m, t->f[i], p, off + av_offsetof(m, avtype(m, t), i));
    }
}

static int leaves_of(av_module *m, T *t)
{
    nleaves = 0;
    leafwalk(m, t, "", 0);
    return nleaves;
}

// A constant for a leaf, as C source and as numbers.
static void constant(int sc, unsigned seed, long long *iv, double *dv)
{
    unsigned long long r = seed * 2654435761u + 12345;
    switch (sc) {
    case SCHAR:  *iv = (signed char)r; break;
    case UCHAR:  *iv = (unsigned char)r; break;
    case SHORT:  *iv = (short)r; break;
    case USHORT: *iv = (unsigned short)r; break;
    case INT:    *iv = (int)r; break;
    case UINT:   *iv = (unsigned)r; break;
    case LONG: case INT128: *iv = (long long)(r * 0x9e3779b97f4a7c15ull); break;
    case PTR:    *iv = (long long)(r & 0xffffff); break;
    default:     *dv = (double)(int)(r % 20001 - 10000) / 8; break;
    }
}

static void cconst(FILE *o, int sc, unsigned seed)
{
    long long iv = 0;
    double dv = 0;
    constant(sc, seed, &iv, &dv);
    if (sc == FLOAT) fprintf(o, "(float)%.17g", dv);
    else if (sc == DOUBLE) fprintf(o, "(double)%.17g", dv);
    else if (sc == LDOUBLE) fprintf(o, "(long double)%.17g", dv);
    else if (sc == PTR) fprintf(o, "(void *)%lldL", iv);
    else if (sc == LONG) fprintf(o, "%lldLL", iv);
    else if (sc == INT128) fprintf(o, "((__int128)%lldLL << 64 | (unsigned long long)%lldLL)", iv ^ 0x5555, iv);
    else if (sc == UINT) fprintf(o, "%lluU", (unsigned long long)iv);
    else fprintf(o, "%lld", iv);
}

// The signature
static T *ret;      // null for void
static T *params[24];
static int nparams, variadic, nfixed;

static void gensig(void)
{
    ret = rnd(5) == 0 ? 0 : gentype(0, 1);
    variadic = rnd(5) == 0;
    nparams = (int)rnd(variadic ? 10 : 18);
    nfixed = variadic ? 1 + (int)rnd(3) : nparams;
    if (variadic && nparams < nfixed) nparams = nfixed;
    for (int i = 0; i < nparams; i++) {
        if (i >= nfixed) {
            static const int va[] = {INT, LONG, DOUBLE, PTR, LDOUBLE};
            int k = (int)rnd(7);
            if (k < 5) params[i] = scalar(a64 && va[k] == LDOUBLE ? DOUBLE : va[k]);
            else {
                // a record (scalars would be promoted)
                T *t;
                do t = gentype(0, 1); while (t->kind == SC);
                params[i] = t;
            }
        } else {
            params[i] = gentype(0, rnd(2));
        }
    }
}

static void writec(FILE *o)
{
    av_arena a = av_newarena(1 << 20);
    av_module *m = av_new(&a);   // for layouts
    if (a64) fprintf(o, "#include <stdarg.h>\nint printf(const char *, ...);\nint puts(const char *);\n");
    else fprintf(o, "#include <stdio.h>\n#include <stdarg.h>\n");
    fprintf(o, "void rec_i(long long x) { printf(\"%%lld\\n\", x); }\n");
    fprintf(o, "void rec_d(double x) { printf(\"%%.17g\\n\", x); }\n");
    static int done[8192];
    if (ret) cdecl_(o, ret, done);
    for (int i = 0; i < nparams; i++) cdecl_(o, params[i], done);
    // the function type
    fprintf(o, "typedef ");
    if (ret) ctype(o, ret); else fprintf(o, "void");
    fprintf(o, " fn_t(");
    for (int i = 0; i < nfixed; i++) {
        if (i) fprintf(o, ", ");
        ctype(o, params[i]);
    }
    if (variadic) fprintf(o, ", ...");
    if (!nfixed) fprintf(o, "void");
    fprintf(o, ");\nfn_t ce_c, ce_a;\nvoid cr_a(fn_t *);\n");
    // C callee
    if (ret) ctype(o, ret); else fprintf(o, "void");
    fprintf(o, " ce_c(");
    for (int i = 0; i < nfixed; i++) {
        if (i) fprintf(o, ", ");
        ctype(o, params[i]);
        fprintf(o, " p%d", i);
    }
    if (variadic) fprintf(o, ", ...");
    if (!nfixed) fprintf(o, "void");
    fprintf(o, ")\n{\n");
    if (variadic) fprintf(o, "    va_list ap;\n    va_start(ap, p%d);\n", nfixed - 1);
    for (int i = 0; i < nparams; i++) {
        if (i >= nfixed) {
            fprintf(o, "    ");
            ctype(o, params[i]);
            fprintf(o, " p%d = va_arg(ap, ", i);
            ctype(o, params[i]);
            fprintf(o, ");\n");
        }
        int n = leaves_of(m, params[i]);
        for (int k = 0; k < n; k++) {
            Leaf *l = &leaves[k];
            fprintf(o, "    rec_%c((%s)p%d%s);\n", isfp(l->sc) ? 'd' : 'i',
                    isfp(l->sc) ? "double" : "long long", i, l->path);
            if (l->sc == INT128) fprintf(o, "    rec_i((long long)(p%d%s >> 64));\n", i, l->path);
        }
    }
    if (variadic) fprintf(o, "    va_end(ap);\n");
    if (ret) {
        fprintf(o, "    ");
        ctype(o, ret);
        fprintf(o, " r;\n");
        int n = leaves_of(m, ret);
        for (int k = 0; k < n; k++) {
            fprintf(o, "    r%s = ", leaves[k].path);
            cconst(o, leaves[k].sc, 1000 + (unsigned)k);
            fprintf(o, ";\n");
        }
        fprintf(o, "    return r;\n");
    }
    fprintf(o, "}\n");
    // C caller
    fprintf(o, "void cr_c(fn_t *fn)\n{\n");
    for (int i = 0; i < nparams; i++) {
        fprintf(o, "    ");
        ctype(o, params[i]);
        fprintf(o, " p%d;\n", i);
        int n = leaves_of(m, params[i]);
        for (int k = 0; k < n; k++) {
            fprintf(o, "    p%d%s = ", i, leaves[k].path);
            cconst(o, leaves[k].sc, (unsigned)(i*100 + k));
            fprintf(o, ";\n");
        }
    }
    fprintf(o, "    ");
    if (ret) {
        ctype(o, ret);
        fprintf(o, " r = ");
    }
    fprintf(o, "fn(");
    for (int i = 0; i < nparams; i++) fprintf(o, "%sp%d", i ? ", " : "", i);
    fprintf(o, ");\n");
    if (ret) {
        int n = leaves_of(m, ret);
        for (int k = 0; k < n; k++) {
            Leaf *l = &leaves[k];
            int f = isfp(l->sc);
            fprintf(o, "    rec_%c((%s)r%s);\n", f ? 'd' : 'i', f ? "double" : "long long", l->path);
            if (l->sc == INT128) fprintf(o, "    rec_i((long long)(r%s >> 64));\n", l->path);
        }
    }
    fprintf(o, "}\n");
    fprintf(o, "int main(void)\n{\n");
    fprintf(o, "    cr_c(ce_c); puts(\"--\");\n");
    fprintf(o, "    cr_c(ce_a); puts(\"--\");\n");
    fprintf(o, "    cr_a(ce_c); puts(\"--\");\n");
    fprintf(o, "    cr_a(ce_a);\n    return 0;\n}\n");
}

static void rec(av_fn *f, int sc, av_val v)
{
    int isf = isfp(sc);
    av_val x;
    if (isf) x = sc != DOUBLE ? av_cast(f, AV_F64, v) : v;
    else if (sc == UINT) x = av_ucast(f, AV_I64, v);
    else if (sc == PTR) x = w32 ? av_ucast(f, AV_I64, av_bitcast(f, AV_I32, v)) : av_bitcast(f, AV_I64, v);
    else x = av_cast(f, AV_I64, v);
    av_call(f, av_sym(f, isf ? AV_S("rec_d") : AV_S("rec_i")), AV_VOID, 1, &x);
    if (sc == INT128) {
        x = av_cast(f, AV_I64, av_shr(f, v, av_int(f, AV_I128, 64)));
        av_call(f, av_sym(f, AV_S("rec_i")), AV_VOID, 1, &x);
    }
}

static av_val leafconst(av_fn *f, int sc, unsigned seed)
{
    long long iv = 0;
    double dv = 0;
    constant(sc, seed, &iv, &dv);
    if (isfp(sc)) return av_float(f, avsc[sc], dv);
    if (sc == PTR) return w32 ? av_bitcast(f, AV_PTR, av_int(f, AV_I32, iv)) : av_bitcast(f, AV_PTR, av_int(f, AV_I64, iv));
    if (sc == INT128) {
        av_val hi = av_shl(f, av_int(f, AV_I128, iv ^ 0x5555), av_int(f, AV_I128, 64));
        return av_or(f, hi, av_ucast(f, AV_I128, av_int(f, AV_I64, iv)));
    }
    return av_int(f, avsc[sc], iv);
}

static void buildav(av_module *m)
{
    av_type rt = ret ? avtype(m, ret) : AV_VOID;
    for (int i = 0; i < nparams; i++) avtype(m, params[i]);
    // callee
    av_fn *f = av_func(m, AV_S("ce_a"), rt);
    av_val pv[24];
    for (int i = 0; i < nfixed; i++) pv[i] = av_param(f, avtype(m, params[i]));
    av_val ap = AV_NONE;
    if (variadic) {
        av_variadic(f);
        ap = av_local(f, AV_VALIST);
        av_vastart(f, ap);
    }
    for (int i = 0; i < nparams; i++) {
        T *t = params[i];
        if (i >= nfixed) pv[i] = av_vaarg(f, avtype(m, t), ap);
        if (t->kind == SC) {
            rec(f, t->sc, pv[i]);
            continue;
        }
        av_val p = av_addrof(f, pv[i]);
        int n = leaves_of(m, t);
        for (int k = 0; k < n; k++) {
            av_val a = av_add(f, p, av_int(f, AV_I64, leaves[k].off));
            rec(f, leaves[k].sc, av_load(f, avsc[leaves[k].sc], a));
        }
    }
    if (!ret) {
        av_ret(f, AV_NONE);
    } else if (ret->kind == SC) {
        av_ret(f, leafconst(f, ret->sc, 1000));
    } else {
        av_val r = av_local(f, rt);
        int n = leaves_of(m, ret);
        for (int k = 0; k < n; k++) {
            av_store(f, av_add(f, r, av_int(f, AV_I64, leaves[k].off)),
                     leafconst(f, leaves[k].sc, 1000 + (unsigned)k));
        }
        av_ret(f, av_load(f, rt, r));
    }
    // caller
    f = av_func(m, AV_S("cr_a"), AV_VOID);
    av_val fn = av_param(f, AV_PTR);
    av_val args[24];
    for (int i = 0; i < nparams; i++) {
        T *t = params[i];
        if (t->kind == SC) {
            args[i] = leafconst(f, t->sc, (unsigned)(i*100));
            if (rnd(2)) {   // sometimes from a variable rather than a constant
                av_val v = av_var(f, avsc[t->sc]);
                av_set(f, v, args[i]);
                args[i] = v;
            }
            continue;
        }
        av_val p = av_local(f, avtype(m, t));
        int n = leaves_of(m, t);
        for (int k = 0; k < n; k++) {
            av_store(f, av_add(f, p, av_int(f, AV_I64, leaves[k].off)),
                     leafconst(f, leaves[k].sc, (unsigned)(i*100 + k)));
        }
        args[i] = av_load(f, avtype(m, t), p);
    }
    av_val r = variadic ? av_callv(f, fn, rt, nfixed, nparams, args) : av_call(f, fn, rt, nparams, args);
    if (ret && ret->kind == SC) {
        rec(f, ret->sc, r);
    } else if (ret) {
        av_val p = av_addrof(f, r);
        int n = leaves_of(m, ret);
        for (int k = 0; k < n; k++) {
            av_val a = av_add(f, p, av_int(f, AV_I64, leaves[k].off));
            rec(f, leaves[k].sc, av_load(f, avsc[leaves[k].sc], a));
        }
    }
    av_ret(f, AV_NONE);
}

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: abigen SEED c|o|x|j ...\n");
        return 2;
    }
    rng = strtoull(argv[1], 0, 10) * 0x9e3779b97f4a7c15ull + 1;
    for (int i = 0; i < 4; i++) rnd(2);
    char const *tgt = getenv("ANVIL_TARGET");
    w32 = tgt && (!strcmp(tgt, "wasm32") || !strcmp(tgt, "js"));
    a64 = (tgt && (!strcmp(tgt, "aarch64") || !strcmp(tgt, "llvm-aarch64"))) || w32;
    gensig();
    char mode = argv[2][0];
    if (mode == 'c') {
        FILE *o = fopen(argv[3], "w");
        if (!o) return 1;
        writec(o);
        return fclose(o) != 0;
    }
    av_arena a = av_newarena(1 << 22);
    av_module *m = av_new(&a);
    if (w32) av_target(m, strcmp(tgt, "js") ? AV_WASM32 : AV_JS);
    else if (a64) av_target(m, AV_AARCH64);
    if (tgt && !strcmp(tgt, "win64")) av_target(m, AV_X86_64_WIN);
    if (tgt && !strcmp(tgt, "llvm")) av_target(m, AV_LLVM);   // o: LLVM IR
    if (tgt && !strcmp(tgt, "llvm-aarch64")) av_target(m, AV_LLVM_AARCH64);
    if (getenv("ANVIL_OPT")) av_optlevel(m, atoi(getenv("ANVIL_OPT")));
    buildav(m);
    if (av_printerrors(m)) return 3;
    if (mode == 'd') {   // the anvil half as text, after lowering
        av_object(&a, m);
        av_str d = av_dump(&a, m);
        fwrite(d.data, 1, (size_t)d.len, stdout);
        return 0;
    }
    if (mode == 'o') {
        av_str o = av_object(&a, m);
        if (!o.data) return av_printerrors(m), 3;
        return !av_writefile(argv[3], o, 0);
    }
    if (mode == 'x') {
        av_str objs[8];
        int n = 0;
        for (int i = 4; i < argc && n < 8; i++) objs[n++] = av_readfile(&a, argv[i]);
        av_linkopts lo = {objs, n, 0, 0, {0, 0}, {0, 0}};
        av_str x = av_link(&a, m, &lo);
        if (!x.data) return av_printerrors(m), 3;
        return !av_writefile(argv[3], x, 1);
    }
    if (mode == 'j') {
        av_str obj = av_readfile(&a, argv[3]);
        av_jit *j = av_jit_objs(&a, m, &obj, 1, 0, 0);
        if (!j) return av_printerrors(m), 3;
        int (*mainfn)(void) = (int (*)(void))av_jit_fn(j, AV_S("main"));
        int r = mainfn();
        fflush(stdout);
        return r;
    }
    return 2;
}
