// qbe2av: translate QBE IL into anvil API calls (a test tool)
//
// This exists to run QBE's test suite through anvil. It parses the IL
// (its documented syntax, not QBE's code) and builds each function with
// the anvil API: temporaries become variables, phis become assignments
// on the incoming edges, aggregates are passed as anvil aggregate values.
//
//   qbe2av -o out.o file.ssa             relocatable object
//   qbe2av -x out file.ssa [objs...]     executable, linked by anvil
//   qbe2av -j file.ssa [objs...] -- args JIT, run main, exit with its status
//   qbe2av -d file.ssa                   dump the anvil IR
// (anvil.h's implementation is linked in: anvil_o in tests/lib.sh; to build
// this file alone, add -DANVIL_IMPLEMENTATION)
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *src;
static int line = 1;
static av_module *M;
static av_arena A;

static void die(char const *msg, char const *a)
{
    fprintf(stderr, "qbe2av:%d: %s%s%s\n", line, msg, a ? " " : "", a ? a : "");
    exit(2);
}

// ---------------------------------------------------------------- lexer

enum { T_EOF, T_IDENT, T_TEMP, T_GLOB, T_LABEL, T_TYPE, T_INT, T_FLT, T_STR, T_PUNCT };

typedef struct {
    int kind;
    char text[256];
    long long ival;
    double fval;
    char fcls;          // 's' or 'd'
    char *str;          // decoded string
    int slen;
    int bol;            // first token on its line
} Tok;

static Tok tok, peek;
static int havepeek;

static int isid(int c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
        || c == '_' || c == '.';
}

static void lex1(Tok *t)
{
    memset(t, 0, sizeof(*t));
    for (;;) {
        while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') {
            if (*src == '\n') {
                line++;
                t->bol = 1;
            }
            src++;
        }
        if (*src == '#') {
            while (*src && *src != '\n') src++;
            continue;
        }
        break;
    }
    char c = *src;
    if (!c) {
        t->kind = T_EOF;
        return;
    }
    if (c == '%' || c == '$' || c == '@' || c == ':') {
        t->kind = c == '%' ? T_TEMP : c == '$' ? T_GLOB : c == '@' ? T_LABEL : T_TYPE;
        src++;
        if (c == '$' && *src == '"') {   // quoted symbol name
            src++;
            int n = 0;
            while (*src && *src != '"') t->text[n++] = *src++;
            src++;
            return;
        }
        int n = 0;
        while (isid(*src) && n < 255) t->text[n++] = *src++;
        return;
    }
    if (c == '"') {
        src++;
        int cap = 64, n = 0;
        char *s = malloc(cap);
        while (*src && *src != '"') {
            int ch = *src++;
            if (ch == '\\') {
                ch = *src++;
                switch (ch) {
                case 'n': ch = '\n'; break;
                case 't': ch = '\t'; break;
                case 'r': ch = '\r'; break;
                case 'a': ch = '\a'; break;
                case 'b': ch = '\b'; break;
                case 'f': ch = '\f'; break;
                case 'v': ch = '\v'; break;
                case '0': case '1': case '2': case '3':
                case '4': case '5': case '6': case '7': {
                    int v = ch - '0';
                    for (int i = 0; i < 2 && *src >= '0' && *src <= '7'; i++) v = v*8 + *src++ - '0';
                    ch = v;
                } break;
                case 'x': {
                    int v = 0;
                    while ((*src >= '0' && *src <= '9') || (*src >= 'a' && *src <= 'f')
                           || (*src >= 'A' && *src <= 'F')) {
                        int d = *src <= '9' ? *src - '0' : (*src | 32) - 'a' + 10;
                        v = v*16 + d;
                        src++;
                    }
                    ch = v;
                } break;
                }
            }
            if (n + 1 >= cap) s = realloc(s, cap *= 2);
            s[n++] = (char)ch;
        }
        if (*src) src++;
        t->kind = T_STR;
        t->str = s;
        t->slen = n;
        return;
    }
    if ((c == 's' || c == 'd') && src[1] == '_') {
        t->kind = T_FLT;
        t->fcls = c;
        char *end;
        t->fval = strtod(src + 2, &end);
        src = end;
        return;
    }
    if ((c >= '0' && c <= '9') || c == '-') {
        t->kind = T_INT;
        char *end;
        if (c == '-') t->ival = strtoll(src, &end, 10);
        else t->ival = (long long)strtoull(src, &end, 10);
        src = end;
        return;
    }
    if (c == '.' && src[1] == '.' && src[2] == '.') {
        t->kind = T_PUNCT;
        strcpy(t->text, "...");
        src += 3;
        return;
    }
    if (isid(c)) {
        t->kind = T_IDENT;
        int n = 0;
        while (isid(*src) && n < 255) t->text[n++] = *src++;
        return;
    }
    if (c == '.' && src[1] == '.' && src[2] == '.') {
        t->kind = T_PUNCT;
        strcpy(t->text, "...");
        src += 3;
        return;
    }
    t->kind = T_PUNCT;
    t->text[0] = c;
    src++;
}

static void next(void)
{
    if (havepeek) {
        tok = peek;
        havepeek = 0;
    } else {
        lex1(&tok);
    }
}

static Tok *lookahead(void)
{
    if (!havepeek) {
        lex1(&peek);
        havepeek = 1;
    }
    return &peek;
}

static int ispunct_(char const *p) { return tok.kind == T_PUNCT && !strcmp(tok.text, p); }
static int isident(char const *p) { return tok.kind == T_IDENT && !strcmp(tok.text, p); }

static void expect(char const *p)
{
    if (!ispunct_(p)) die("expected", p);
    next();
}

static char *dup(char const *s) { return strcpy(malloc(strlen(s) + 1), s); }
static av_str str(char const *s) { return (av_str){(char *)s, (ptrdiff_t)strlen(s)}; }

// ---------------------------------------------------------------- types

typedef struct { char *name; av_type t; } Agg;
static Agg aggs[1024];
static int naggs;

static av_type findagg(char const *name)
{
    for (int i = 0; i < naggs; i++) if (!strcmp(aggs[i].name, name)) return aggs[i].t;
    die("unknown type", name);
    return 0;
}

static av_type basetype(char const *s)
{
    if (!strcmp(s, "w")) return AV_I32;
    if (!strcmp(s, "l")) return AV_I64;
    if (!strcmp(s, "s")) return AV_F32;
    if (!strcmp(s, "d")) return AV_F64;
    if (!strcmp(s, "b") || !strcmp(s, "sb")) return AV_I8;
    if (!strcmp(s, "ub")) return AV_U8;
    if (!strcmp(s, "h") || !strcmp(s, "sh")) return AV_I16;
    if (!strcmp(s, "uh")) return AV_U16;
    return 0;
}

// fields until '}' of one struct, appended into f
static int fields(av_type *f, int max)
{
    int n = 0;
    while (!ispunct_("}")) {
        av_type t;
        if (tok.kind == T_TYPE) t = findagg(tok.text);
        else if (tok.kind == T_IDENT && basetype(tok.text)) t = basetype(tok.text);
        else die("bad field", tok.text);
        next();
        long long cnt = 1;
        if (tok.kind == T_INT) {
            cnt = tok.ival;
            next();
        }
        if (cnt == 1) f[n++] = t;
        else f[n++] = av_array(M, t, cnt);
        if (n >= max) die("too many fields", 0);
        if (ispunct_(",")) next();
    }
    next();
    return n;
}

static void parsetype(void)
{
    next();   // type
    if (tok.kind != T_TYPE) die("expected type name", 0);
    char *name = dup(tok.text);
    next();
    expect("=");
    int align = 0;
    if (isident("align")) {
        next();
        align = (int)tok.ival;
        next();
    }
    expect("{");
    av_type t;
    if (tok.kind == T_INT) {   // opaque
        long long size = tok.ival;
        next();
        expect("}");
        t = av_opaque(M, size, align ? align : 1);
    } else if (ispunct_("{")) {   // union
        av_type alts[64];
        int na = 0;
        while (ispunct_("{")) {
            next();
            av_type f[256];
            int n = fields(f, 256);
            alts[na++] = n == 1 ? f[0] : av_struct(M, n, f);
        }
        expect("}");
        t = av_union(M, na, alts);
    } else {
        av_type f[256];
        int n = fields(f, 256);
        t = av_struct(M, n, f);
    }
    if (align) t = av_aligned(M, t, align);
    aggs[naggs].name = name;
    aggs[naggs++].t = t;
}

// ---------------------------------------------------------------- data

static void parsedata(int flags)
{
    next();   // data
    if (tok.kind != T_GLOB) die("expected data name", 0);
    char *name = dup(tok.text);
    next();
    expect("=");
    int align = 0;
    if (isident("align")) {
        next();
        align = (int)tok.ival;
        next();
    }
    av_data *d = av_global(M, str(name), flags);
    if (align) av_dalign(d, align);
    expect("{");
    while (!ispunct_("}")) {
        if (isident("z")) {
            next();
            av_dzero(d, tok.ival);
            next();
        } else {
            av_type t = basetype(tok.text);
            if (!t) die("bad data item", tok.text);
            next();
            while (tok.kind == T_INT || tok.kind == T_FLT || tok.kind == T_STR || tok.kind == T_GLOB) {
                if (tok.kind == T_INT) {
                    if (t == AV_F32 || t == AV_F64) {
                        if (t == AV_F32) av_dint(d, AV_I32, tok.ival);
                        else av_dint(d, AV_I64, tok.ival);
                    } else {
                        av_dint(d, t, tok.ival);
                    }
                } else if (tok.kind == T_FLT) {
                    av_dfloat(d, t == AV_F32 ? AV_F32 : AV_F64, tok.fval);
                } else if (tok.kind == T_STR) {
                    av_dbytes(d, tok.str, tok.slen);
                } else {
                    char *sym = dup(tok.text);
                    long long add = 0;
                    if (lookahead()->kind == T_PUNCT && peek.text[0] == '+') {
                        next();
                        next();
                        add = tok.ival;
                    }
                    if (t != AV_I64) die("symbol in non-l data item", sym);
                    av_daddr(d, str(sym), add);
                }
                next();
            }
        }
        if (ispunct_(",")) next();
    }
    next();
}

// ---------------------------------------------------------------- functions

typedef struct { char cls; char *name; long long ival; double fval; char kind; int thread; } Arg;
// kind: 't' temp, 'g' global, 'i' int, 'f' float

typedef struct {
    char *dst;
    char  dcls;        // w l s d, or 'a' for aggregate
    av_type dagg;
    char  op[32];
    Arg   args[3];
    int   nargs;
    // calls
    Arg  *cargs;
    char *ccls;        // per arg: w l s d b h B H (sub-word) or 'a'
    av_type *cagg;
    int   ncargs;
    // phi
    char **plabels;
    int   nphi;
    char *l1, *l2;
    int   line;
} Ins;

typedef struct {
    char *name;
    Ins  *ins;
    int   nins, cap;
    av_label lbl;
    // phi copies to perform at the end of this block: dst shadow, src arg
    struct { char *shadow; Arg src; char cls; } *pc;
    int   npc, cpc;
} Blk;

typedef struct { char *name; av_val v; char cls; } Var;

static Var vars[65536];
static int nvars;
static av_fn *F;

static av_type clstype(char c)
{
    switch (c) {
    case 'w': return AV_I32;
    case 'l': return AV_I64;
    case 's': return AV_F32;
    case 'd': return AV_F64;
    }
    return AV_I32;
}

static Var *findvar(char const *name)
{
    for (int i = nvars - 1; i >= 0; i--) if (!strcmp(vars[i].name, name)) return &vars[i];
    return 0;
}

static Var *getvar(char const *name, char cls)
{
    Var *v = findvar(name);
    if (v) return v;
    if (nvars >= 65536) die("too many temporaries", 0);
    v = &vars[nvars++];
    v->name = dup(name);
    v->cls = cls;
    v->v = av_var(F, clstype(cls));
    av_name(F, v->v, str(name));
    return v;
}

static Arg parsearg(void)
{
    Arg a = {0};
    if (isident("thread")) {
        a.thread = 1;
        next();
    }
    if (tok.kind == T_TEMP) { a.kind = 't'; a.name = dup(tok.text); }
    else if (tok.kind == T_GLOB) { a.kind = 'g'; a.name = dup(tok.text); }
    else if (tok.kind == T_INT) { a.kind = 'i'; a.ival = tok.ival; }
    else if (tok.kind == T_FLT) { a.kind = 'f'; a.fval = tok.fval; a.cls = tok.fcls; }
    else die("bad operand", tok.text);
    next();
    if (a.kind == 'g' && ispunct_("+")) {   // $sym + n is not in the grammar, but harmless
        next();
        a.ival = tok.ival;
        next();
    }
    return a;
}

// The value of an operand in a context of class cls.
static av_val val(Arg a, char cls)
{
    av_type t = clstype(cls);
    switch (a.kind) {
    case 'i':
        if (cls == 's') {
            av_val x = av_int(F, AV_I32, a.ival);
            return av_bitcast(F, AV_F32, x);
        }
        if (cls == 'd') return av_bitcast(F, AV_F64, av_int(F, AV_I64, a.ival));
        return av_int(F, t, a.ival);
    case 'f':
        if (cls == 's' || cls == 'd') return av_float(F, t, a.fval);
        die("float constant in integer context", 0);
        break;
    case 'g': {
        av_val p = av_sym(F, str(a.name));
        if (a.ival) p = av_add(F, p, av_int(F, AV_I64, a.ival));
        if (cls == 'w') return av_cast(F, AV_I32, p);
        return av_cast(F, AV_I64, p);
    }
    case 't': {
        Var *v = findvar(a.name);
        if (!v) v = getvar(a.name, cls);   // used before any definition
        if (v->cls == cls) return v->v;
        if (v->cls == 'l' && cls == 'w') return av_cast(F, AV_I32, v->v);
        if (v->cls == 'w' && cls == 'l') return av_cast(F, AV_I64, v->v);
        die("operand class mismatch", a.name);
    }
    }
    return AV_NONE;
}

static void setvar(char const *name, char cls, av_val x)
{
    Var *v = getvar(name, cls);
    if (v->cls != cls) die("temporary redefined with another class", name);
    av_set(F, v->v, x);
}


static int startswith(char const *s, char const *p) { return !strncmp(s, p, strlen(p)); }

static int cmpop(char const *op, int *code, char *cls)
{
    static const struct { char const *name; int code; } tab[] = {
        {"eq", AV_EQ}, {"ne", AV_NE}, {"sle", AV_LE}, {"slt", AV_LT}, {"sge", AV_GE},
        {"sgt", AV_GT}, {"ule", AV_ULE}, {"ult", AV_ULT}, {"uge", AV_UGE}, {"ugt", AV_UGT},
        {"le", AV_LE}, {"lt", AV_LT}, {"ge", AV_GE}, {"gt", AV_GT}, {"o", AV_ORD},
        {"uo", AV_UNO},
    };
    if (op[0] != 'c') return 0;
    size_t n = strlen(op);
    if (n < 3) return 0;
    *cls = op[n - 1];
    if (!strchr("wlsd", *cls)) return 0;
    for (size_t i = 0; i < sizeof(tab)/sizeof(tab[0]); i++) {
        if (strlen(tab[i].name) == n - 2 && !strncmp(op + 1, tab[i].name, n - 2)) {
            int isf = *cls == 's' || *cls == 'd';
            if (isf && (op[1] == 's' || (op[1] == 'u' && op[2] != 'o'))) continue;
            if (!isf && (tab[i].code == AV_ORD || tab[i].code == AV_UNO
                         || (tab[i].name[0] != 's' && tab[i].name[0] != 'u'
                             && tab[i].code != AV_EQ && tab[i].code != AV_NE))) continue;
            *code = tab[i].code;
            return 1;
        }
    }
    return 0;
}

static Blk *blocks;
static int nblocks;

static Blk *findblk(char const *name)
{
    for (int i = 0; i < nblocks; i++) if (!strcmp(blocks[i].name, name)) return &blocks[i];
    die("unknown block", name);
    return 0;
}

static int startblk;   // index of the first block

static void emit(Ins *in, int first)
{
    char const *op = in->op;
    char c = in->dcls;
    int code;
    char ccls;
    if (!strcmp(op, "phi")) return;
    if (!strcmp(op, "jmp")) { av_jmp(F, findblk(in->l1)->lbl); return; }
    if (!strcmp(op, "jnz")) {
        av_val cv = val(in->args[0], 'w');
        Var *v = in->args[0].kind == 't' ? findvar(in->args[0].name) : 0;
        if (v && v->cls == 'l') cv = av_ne(F, v->v, av_int(F, AV_I64, 0));
        av_br(F, cv, findblk(in->l1)->lbl, findblk(in->l2)->lbl);
        return;
    }
    if (!strcmp(op, "hlt")) { av_unreachable(F); return; }
    if (!strcmp(op, "ret")) return;   // handled by the caller
    if (!strcmp(op, "dbgloc")) {
        av_loc(F, (int)in->args[0].ival, in->nargs > 1 ? (int)in->args[1].ival : 0);
        return;
    }
    static const struct { char const *name; av_val (*fn)(av_fn *, av_val, av_val); } bin[] = {
        {"add", av_add}, {"sub", av_sub}, {"mul", av_mul}, {"div", av_div},
        {"udiv", av_udiv}, {"rem", av_rem}, {"urem", av_urem}, {"or", av_or},
        {"xor", av_xor}, {"and", av_and}, {"sar", av_shr}, {"shr", av_ushr},
        {"shl", av_shl},
    };
    for (size_t i = 0; i < sizeof(bin)/sizeof(bin[0]); i++) {
        if (!strcmp(op, bin[i].name)) {
            int shift = op[0] == 's' && op[1] == 'h' ? 1 : !strcmp(op, "sar");
            av_val a = val(in->args[0], c);
            av_val b = val(in->args[1], shift ? 'w' : c);
            setvar(in->dst, c, bin[i].fn(F, a, b));
            return;
        }
    }
    if (!strcmp(op, "neg")) { setvar(in->dst, c, av_neg(F, val(in->args[0], c))); return; }
    if (!strcmp(op, "copy")) { setvar(in->dst, c, val(in->args[0], c)); return; }
    if (cmpop(op, &code, &ccls)) {
        av_val r = av_cmp(F, code, val(in->args[0], ccls), val(in->args[1], ccls));
        if (c == 'l') r = av_cast(F, AV_I64, r);
        setvar(in->dst, c, r);
        return;
    }
    if (!strcmp(op, "extsw") || !strcmp(op, "extuw")) {
        av_val a = val(in->args[0], 'w');
        setvar(in->dst, c, op[3] == 's' ? av_cast(F, AV_I64, a) : av_ucast(F, AV_I64, a));
        return;
    }
    if (!strcmp(op, "extsh") || !strcmp(op, "extuh") || !strcmp(op, "extsb") || !strcmp(op, "extub")) {
        av_type small = op[4] == 'h' ? (op[3] == 's' ? AV_I16 : AV_U16) : (op[3] == 's' ? AV_I8 : AV_U8);
        av_val a = av_cast(F, small, val(in->args[0], 'w'));
        setvar(in->dst, c, av_cast(F, clstype(c), a));
        return;
    }
    if (!strcmp(op, "exts")) { setvar(in->dst, c, av_cast(F, AV_F64, val(in->args[0], 's'))); return; }
    if (!strcmp(op, "truncd")) { setvar(in->dst, c, av_cast(F, AV_F32, val(in->args[0], 'd'))); return; }
    if (!strcmp(op, "stosi") || !strcmp(op, "stoui") || !strcmp(op, "dtosi") || !strcmp(op, "dtoui")) {
        av_val a = val(in->args[0], op[0]);
        setvar(in->dst, c, op[3] == 's' ? av_cast(F, clstype(c), a) : av_ucast(F, clstype(c), a));
        return;
    }
    if (!strcmp(op, "swtof") || !strcmp(op, "uwtof") || !strcmp(op, "sltof") || !strcmp(op, "ultof")) {
        av_val a = val(in->args[0], op[1]);
        setvar(in->dst, c, op[0] == 's' ? av_cast(F, clstype(c), a) : av_ucast(F, clstype(c), a));
        return;
    }
    if (!strcmp(op, "cast")) {
        char from = c == 'w' ? 's' : c == 'l' ? 'd' : c == 's' ? 'w' : 'l';
        setvar(in->dst, c, av_bitcast(F, clstype(c), val(in->args[0], from)));
        return;
    }
    if (startswith(op, "load")) {
        char const *k = op + 4;
        av_type t = !*k ? clstype(c) : !strcmp(k, "sw") || !strcmp(k, "uw") ? AV_I32
                  : basetype(k) ? basetype(k) : clstype(c);
        if (!strcmp(k, "b")) t = AV_I8;
        av_val x = av_load(F, t, val(in->args[0], 'l'));
        if (t != clstype(c)) {
            x = !strcmp(k, "uw") ? av_ucast(F, clstype(c), x) : av_cast(F, clstype(c), x);
        }
        setvar(in->dst, c, x);
        return;
    }
    if (startswith(op, "store")) {
        char const *k = op + 5;
        av_type t = basetype(k);
        char vc = t == AV_F32 ? 's' : t == AV_F64 ? 'd' : t == AV_I64 ? 'l' : 'w';
        av_val x = val(in->args[0], vc);
        if (t == AV_I8 || t == AV_I16) x = av_cast(F, t, x);
        av_store(F, val(in->args[1], 'l'), x);
        return;
    }
    if (startswith(op, "alloc")) {
        int align = atoi(op + 5);
        if (first && in->args[0].kind == 'i') {
            av_type t = av_opaque(M, in->args[0].ival, align);
            setvar(in->dst, c, av_cast(F, AV_I64, av_local(F, t)));
        } else {
            setvar(in->dst, c, av_cast(F, AV_I64, av_alloca(F, val(in->args[0], 'l'), align)));
        }
        return;
    }
    if (!strcmp(op, "blit")) {
        av_copy(F, av_opaque(M, in->args[2].ival, 1), val(in->args[1], 'l'), val(in->args[0], 'l'));
        return;
    }
    if (!strcmp(op, "vastart")) { av_vastart(F, val(in->args[0], 'l')); return; }
    if (!strcmp(op, "vaarg")) { setvar(in->dst, c, av_vaarg(F, clstype(c), val(in->args[0], 'l'))); return; }
    if (!strcmp(op, "call")) {
        av_val *args = malloc(sizeof(av_val) * (size_t)(in->ncargs + 1));
        for (int i = 0; i < in->ncargs; i++) {
            char k = in->ccls[i];
            if (k == 'a') {
                args[i] = av_load(F, in->cagg[i], val(in->cargs[i], 'l'));
            } else if (strchr("bBhH", k)) {
                av_type st = k == 'b' ? AV_I8 : k == 'B' ? AV_U8 : k == 'h' ? AV_I16 : AV_U16;
                args[i] = av_cast(F, st, val(in->cargs[i], 'w'));
            } else {
                args[i] = val(in->cargs[i], k);
            }
        }
        av_val callee = val(in->args[0], 'l');
        av_type rt = !in->dst ? AV_VOID : c == 'a' ? in->dagg : clstype(c);
        av_val r = av_call(F, callee, rt, in->ncargs, args);
        free(args);
        if (!in->dst) return;
        if (c == 'a') setvar(in->dst, 'l', av_cast(F, AV_I64, av_addrof(F, r)));
        else setvar(in->dst, c, r);
        return;
    }
    die("unknown instruction", op);
}

static char *curfn;

static void parsefunc(int flags)
{
    next();   // function
    char rcls = 0;
    av_type ragg = AV_VOID;
    if (tok.kind == T_IDENT && basetype(tok.text)) {
        av_type bt = basetype(tok.text);
        rcls = bt == AV_I64 ? 'l' : bt == AV_F32 ? 's' : bt == AV_F64 ? 'd' : 'w';
        ragg = bt;
        next();
    } else if (tok.kind == T_TYPE) {
        rcls = 'a';
        ragg = findagg(tok.text);
        next();
    }
    if (tok.kind != T_GLOB) die("expected function name", 0);
    curfn = dup(tok.text);
    av_type ret = rcls == 'a' ? ragg : rcls ? ragg : AV_VOID;
    F = av_func(M, str(curfn), ret);
    if (flags) av_symflags(M, str(curfn), flags);
    nvars = 0;
    next();
    expect("(");
    while (!ispunct_(")")) {
        if (ispunct_("...")) {
            av_variadic(F);
            next();
        } else if (isident("env")) {
            die("env parameters are not supported", 0);
        } else if (tok.kind == T_TYPE) {
            av_type t = findagg(tok.text);
            next();
            av_val p = av_param(F, t);
            setvar(tok.text, 'l', av_cast(F, AV_I64, av_addrof(F, p)));
            next();
        } else {
            av_type t = basetype(tok.text);
            char cls = tok.text[0];
            if (!t) die("bad parameter type", tok.text);
            if (strchr("bh", cls) || tok.text[1]) cls = 'w';
            next();
            av_val p = av_param(F, t);
            if (t == clstype(cls)) {
                Var *v = getvar(tok.text, cls);
                v->v = p;   // the parameter is the variable
                av_name(F, p, str(tok.text));
            } else {
                setvar(tok.text, cls, av_cast(F, AV_I32, p));
            }
            next();
        }
        if (ispunct_(",")) next();
    }
    next();
    expect("{");
    // parse blocks
    nblocks = 0;
    int cblocks = 64;
    blocks = calloc((size_t)cblocks, sizeof(Blk));
    while (!ispunct_("}")) {
        if (tok.kind != T_LABEL) {
            if (!nblocks) {   // instructions before the first label
                blocks[nblocks++].name = dup("<start>");
            } else {
                die("expected label", tok.text);
            }
        } else {
            if (nblocks == cblocks) {
                blocks = realloc(blocks, sizeof(Blk) * (size_t)(cblocks *= 2));
                memset(blocks + nblocks, 0, sizeof(Blk) * (size_t)(cblocks - nblocks));
            }
            blocks[nblocks++].name = dup(tok.text);
            next();
        }
        Blk *b = &blocks[nblocks - 1];
        while (tok.kind != T_LABEL && !ispunct_("}")) {
            if (b->nins == b->cap) b->ins = realloc(b->ins, sizeof(Ins) * (size_t)(b->cap = b->cap*2 + 8));
            Ins *in = &b->ins[b->nins++];
            memset(in, 0, sizeof(*in));
            in->line = line;
            if (tok.kind == T_TEMP) {
                in->dst = dup(tok.text);
                next();
                if (!ispunct_("=")) die("expected =", 0);
                next();   // '=' may be glued to the class: '=w'
                if (tok.kind == T_TYPE) {
                    in->dcls = 'a';
                    in->dagg = findagg(tok.text);
                    next();
                } else if (tok.kind == T_IDENT && strlen(tok.text) == 1) {
                    in->dcls = tok.text[0];
                    next();
                } else if (tok.kind == T_IDENT) {
                    // "=w" followed by space was lexed as "w"; else e.g. "wadd" impossible
                    die("bad result class", tok.text);
                }
            }
            if (tok.kind != T_IDENT) die("expected instruction", tok.text);
            snprintf(in->op, sizeof(in->op), "%.31s", tok.text);
            next();
            if (!strcmp(in->op, "jmp")) {
                in->l1 = dup(tok.text);
                next();
            } else if (!strcmp(in->op, "jnz")) {
                in->args[in->nargs++] = parsearg();
                expect(",");
                in->l1 = dup(tok.text);
                next();
                expect(",");
                in->l2 = dup(tok.text);
                next();
            } else if (!strcmp(in->op, "ret")) {
                if (!tok.bol && (tok.kind == T_TEMP || tok.kind == T_INT || tok.kind == T_FLT
                        || tok.kind == T_GLOB || isident("thread"))) {
                    in->args[in->nargs++] = parsearg();
                }
            } else if (!strcmp(in->op, "hlt")) {
            } else if (!strcmp(in->op, "phi")) {
                int cap = 4;
                in->plabels = malloc(sizeof(char *) * 4);
                in->cargs = malloc(sizeof(Arg) * 4);
                while (tok.kind == T_LABEL && !tok.bol) {
                    if (in->nphi == cap) {
                        cap *= 2;
                        in->plabels = realloc(in->plabels, sizeof(char *) * (size_t)cap);
                        in->cargs = realloc(in->cargs, sizeof(Arg) * (size_t)cap);
                    }
                    in->plabels[in->nphi] = dup(tok.text);
                    next();
                    in->cargs[in->nphi++] = parsearg();
                    if (ispunct_(",")) next();
                }
            } else if (!strcmp(in->op, "call")) {
                in->args[in->nargs++] = parsearg();
                expect("(");
                int cap = 8;
                in->cargs = malloc(sizeof(Arg) * 8);
                in->ccls = malloc(8);
                in->cagg = malloc(sizeof(av_type) * 8);
                while (!ispunct_(")")) {
                    if (ispunct_("...")) {
                        next();
                        if (ispunct_(",")) next();
                        continue;
                    }
                    if (in->ncargs == cap) {
                        cap *= 2;
                        in->cargs = realloc(in->cargs, sizeof(Arg) * (size_t)cap);
                        in->ccls = realloc(in->ccls, (size_t)cap);
                        in->cagg = realloc(in->cagg, sizeof(av_type) * (size_t)cap);
                    }
                    if (isident("env")) die("env arguments are not supported", 0);
                    char k;
                    av_type agg = 0;
                    if (tok.kind == T_TYPE) {
                        k = 'a';
                        agg = findagg(tok.text);
                    } else {
                        char const *s = tok.text;
                        k = !strcmp(s, "sb") || !strcmp(s, "b") ? 'b' : !strcmp(s, "ub") ? 'B'
                          : !strcmp(s, "sh") || !strcmp(s, "h") ? 'h' : !strcmp(s, "uh") ? 'H' : s[0];
                        if (!strchr("wlsdbBhH", k)) die("bad argument class", s);
                    }
                    next();
                    in->ccls[in->ncargs] = k;
                    in->cagg[in->ncargs] = agg;
                    in->cargs[in->ncargs++] = parsearg();
                    if (ispunct_(",")) next();
                }
                next();
            } else {
                while (!tok.bol && (tok.kind == T_TEMP || tok.kind == T_INT || tok.kind == T_FLT
                       || tok.kind == T_GLOB || isident("thread"))) {
                    if (in->nargs == 3) die("too many operands", 0);
                    in->args[in->nargs++] = parsearg();
                    if (ispunct_(",")) next();
                }
            }
        }
    }
    next();

    // phis: shadow variables set at the end of each predecessor
    int nshadow = 0;
    for (int bi = 0; bi < nblocks; bi++) {
        Blk *b = &blocks[bi];
        for (int i = 0; i < b->nins; i++) {
            Ins *in = &b->ins[i];
            if (strcmp(in->op, "phi")) continue;
            char sname[300];
            snprintf(sname, sizeof(sname), "phi.%d.%s", nshadow++, in->dst);
            getvar(sname, in->dcls);
            for (int k = 0; k < in->nphi; k++) {
                Blk *p = findblk(in->plabels[k]);
                if (p->npc == p->cpc) p->pc = realloc(p->pc, sizeof(*p->pc) * (size_t)(p->cpc = p->cpc*2 + 4));
                p->pc[p->npc].shadow = dup(sname);
                p->pc[p->npc].src = in->cargs[k];
                p->pc[p->npc++].cls = in->dcls;
            }
            in->l1 = dup(sname);
        }
    }
    // declare every defined temporary with its class first
    for (int bi = 0; bi < nblocks; bi++) {
        for (int i = 0; i < blocks[bi].nins; i++) {
            Ins *in = &blocks[bi].ins[i];
            if (in->dst) getvar(in->dst, in->dcls == 'a' ? 'l' : in->dcls);
        }
    }
    for (int bi = 0; bi < nblocks; bi++) blocks[bi].lbl = av_newlabel(F);
    for (int bi = 0; bi < nblocks; bi++) {
        Blk *b = &blocks[bi];
        av_place(F, b->lbl);
        for (int i = 0; i < b->nins; i++) {
            Ins *in = &b->ins[i];
            if (!strcmp(in->op, "phi")) setvar(in->dst, in->dcls, findvar(in->l1)->v);
        }
        int term = 0;
        for (int i = 0; i < b->nins; i++) {
            Ins *in = &b->ins[i];
            av_loc(F, in->line, 0);
            int isterm = !strcmp(in->op, "jmp") || !strcmp(in->op, "jnz")
                      || !strcmp(in->op, "ret") || !strcmp(in->op, "hlt");
            if (isterm) {
                term = 1;
                // condition first, then the phi copies, then the jump
                Ins tmp = *in;
                if (!strcmp(in->op, "jnz")) {
                    Var *cv = findvar(in->args[0].name ? in->args[0].name : "");
                    av_val c = in->args[0].kind == 't' && cv && cv->cls == 'l'
                             ? av_ne(F, cv->v, av_int(F, AV_I64, 0)) : val(in->args[0], 'w');
                    av_val held = av_var(F, AV_I32);
                    av_set(F, held, c);
                    for (int k = 0; k < b->npc; k++) {
                        av_set(F, findvar(b->pc[k].shadow)->v, val(b->pc[k].src, b->pc[k].cls));
                    }
                    av_br(F, held, findblk(in->l1)->lbl, findblk(in->l2)->lbl);
                    break;
                }
                for (int k = 0; k < b->npc; k++) {
                    av_set(F, findvar(b->pc[k].shadow)->v, val(b->pc[k].src, b->pc[k].cls));
                }
                if (!strcmp(in->op, "ret")) {
                    if (!in->nargs) av_ret(F, AV_NONE);
                    else if (rcls == 'a') av_ret(F, av_load(F, ragg, val(in->args[0], 'l')));
                    else {
                        av_val x = val(in->args[0], rcls);
                        if (ret != clstype(rcls)) x = av_cast(F, ret, x);
                        av_ret(F, x);
                    }
                    break;
                }
                emit(&tmp, bi == startblk);
                break;
            }
            emit(in, bi == 0);
        }
        if (!term) {
            for (int k = 0; k < b->npc; k++) {
                av_set(F, findvar(b->pc[k].shadow)->v, val(b->pc[k].src, b->pc[k].cls));
            }
            if (bi == nblocks - 1) av_ret(F, AV_NONE);   // falls off the end
        }
    }
}

static void parse(void)
{
    next();
    while (tok.kind != T_EOF) {
        int flags = AV_STATIC;
        if (isident("type")) {
            parsetype();
            continue;
        }
        if (isident("dbgfile")) {
            next();
            av_srcfile(M, (av_str){tok.str, tok.slen});
            next();
            continue;
        }
        for (;;) {
            if (isident("export")) { flags &= ~AV_STATIC; next(); }
            else if (isident("thread")) { flags |= AV_TLS; next(); }
            else if (isident("section")) {
                next();
                next();
                if (tok.kind == T_STR) next();
            } else break;
        }
        if (isident("data")) parsedata(flags);
        else if (isident("function")) parsefunc(flags);
        else die("unexpected", tok.text);
    }
}

static int errors(void)
{
    int n = av_printerrors(M);
    return n;
}

int main(int argc, char **argv)
{
    char mode = 0, *out = 0, *file = 0;
    char **objs = 0;
    int nobjs = 0, i;
    objs = malloc(sizeof(char *) * (size_t)argc);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--")) { i++; break; }
        if (!strcmp(argv[i], "-o") || !strcmp(argv[i], "-x")) {
            mode = argv[i][1];
            out = argv[++i];
        } else if (!strcmp(argv[i], "-j")) mode = 'j';
        else if (!strcmp(argv[i], "-d")) mode = 'd';
        else if (!file) file = argv[i];
        else objs[nobjs++] = argv[i];
    }
    if (!file || !mode) {
        fprintf(stderr, "usage: qbe2av -o out.o | -x exe | -j | -d file.ssa [objs] [-- args]\n");
        return 2;
    }
    A = av_newarena(1 << 24);
    av_str text = av_readfile(&A, file);
    if (!text.data) die("cannot read", file);
    src = malloc((size_t)text.len + 1);
    memcpy(src, text.data, (size_t)text.len);
    src[text.len] = 0;
    M = av_new(&A);
    if (getenv("ANVIL_OPT")) av_optlevel(M, atoi(getenv("ANVIL_OPT")));
    parse();
    if (errors()) return 3;
    av_str *ob = malloc(sizeof(av_str) * (size_t)(nobjs + 1));
    for (int k = 0; k < nobjs; k++) {
        ob[k] = av_readfile(&A, objs[k]);
        if (!ob[k].data) die("cannot read", objs[k]);
    }
    switch (mode) {
    case 'd': {
        av_str d = av_dump(&A, M);
        fwrite(d.data, 1, (size_t)d.len, stdout);
        return 0;
    }
    case 'o': {
        av_str o = av_object(&A, M);
        if (!o.data) return errors(), 3;
        return !av_writefile(out, o, 0);
    }
    case 'x': {
        av_linkopts lo = {0};
        lo.objs = ob;
        lo.nobjs = nobjs;
        av_str x = av_link(&A, M, &lo);
        if (!x.data) return errors(), 3;
        return !av_writefile(out, x, 1);
    }
    case 'j': {
        av_jit *j = av_jit_objs(&A, M, ob, nobjs, 0, 0);
        if (!j) return errors(), 3;
        int (*mainfn)(int, char **) = (int (*)(int, char **))av_jit_fn(j, AV_S("main"));
        if (!mainfn) die("no main", 0);
        argv[i - 1] = file;
        int r = mainfn(argc - (i - 1), argv + (i - 1));
        fflush(stdout);
        return r;
    }
    }
    return 0;
}
