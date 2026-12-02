// apifuzz: drive the API (and the object reader) with arbitrary input
//
//   apifuzz FILE          one input (as AFL runs it)
//   apifuzz -r SEED N     N random inputs
//
// The first byte picks a mode. Mode 0 reads the input as a sequence of
// API calls with arbitrary arguments: wrong types, foreign or garbage
// handles, unbalanced control flow, tiny arenas. Then everything is dumped,
// compiled to an object, linked and laid out for the JIT (not run).
// Mode 1 links the rest of the input as an ELF object. Nothing may crash;
// bad input must come back as errors.
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned char const *in;
static size_t inlen, inpos;

static unsigned byte(void) { return inpos < inlen ? in[inpos++] : 0; }
static int more(void) { return inpos < inlen; }
static unsigned u16_(void) { unsigned a = byte(); return a | byte() << 8; }
static long long i64_(void)
{
    unsigned long long v = 0;
    int n = (int)byte() % 9;
    for (int i = 0; i < n; i++) v = v << 8 | byte();
    return (long long)v;
}

#define NV 256
static av_val vals[NV];
static av_label labels[64];
static av_type types[32];
static av_data *datas[8];
static av_fn *fns[4];
static int nv, nl, nt, nd, nf;

static av_val pickv(void)
{
    unsigned b = byte();
    if (b == 255) { av_val g = {(int)(u16_() | byte() << 16 | byte() << 24)}; return g; }
    if (b == 254 || !nv) return AV_NONE;
    return vals[b % (unsigned)nv];
}

static void addv(av_val v)
{
    if (nv < NV) vals[nv++] = v;
    else vals[byte() % NV] = v;
}

static av_label pickl(void)
{
    unsigned b = byte();
    if (b == 255 || !nl) { av_label g = {(int)(u16_() | byte() << 16)}; return g; }
    return labels[b % (unsigned)nl];
}

static av_type pickt(void)
{
    unsigned b = byte();
    if (b < 12) return (av_type)b;   // builtins, including VOID and VALIST
    if (b < 200 && nt) return types[b % (unsigned)nt];
    return (av_type)(b * 7 - 300);   // likely invalid
}

static av_str pickname(char *buf)
{
    static char const *names[] = {"f", "g", "main", "printf", "data", "x", "", "puts",
                                  "a\0b", "_start", "tls", "w"};
    unsigned b = byte() % 12;
    strcpy(buf, names[b]);
    av_str s = {buf, (ptrdiff_t)strlen(buf)};
    if (b == 8) s.len = 3;
    return s;
}

static av_val (*bins[])(av_fn *, av_val, av_val) = {
    av_add, av_sub, av_mul, av_div, av_udiv, av_rem, av_urem, av_and, av_or, av_xor,
    av_shl, av_shr, av_ushr, av_eq, av_ne, av_lt, av_le, av_gt, av_ge, av_ult, av_ule,
    av_ugt, av_uge,
};

static void apifuzz(int target)
{
    static char mem[1 << 22];
    av_arena a = av_newarena(4096);
    size_t cap = 4096 + (size_t)u16_() * 64;
    av_arena fixed = {mem, mem + (cap < sizeof(mem) ? cap : sizeof(mem)), 0, 0, 0, 0};
    int grow = (int)byte() & 1;
    av_arena *ar = grow ? &a : &fixed;
    av_module *m = av_new(ar);
    if (!m) return;
    av_target(m, target);
    nv = nl = nt = nd = nf = 0;
    av_fn *f = 0;
    char name[16];
    while (more()) {
        unsigned op = byte() % 64;
        if (op > 3 && !f && op < 50) op = 0;
        switch (op) {
        case 0: {
            if (nf == 4) { f = fns[byte() % 4]; break; }
            av_str nm = pickname(name);
            f = av_func(m, nm, pickt());
            fns[nf++] = f;
            nv = nl = 0;
        } break;
        case 1: if (nf) f = fns[byte() % (unsigned)nf]; break;
        case 2: {
            av_type ft[4];
            int n = (int)byte() % 5;
            for (int i = 0; i < n; i++) ft[i] = pickt();
            av_type t;
            switch (byte() % 5) {
            case 0: t = av_struct(m, n, ft); break;
            case 1: t = av_union(m, n, ft); break;
            case 2: t = av_array(m, pickt(), i64_()); break;
            case 3: { long long sz = i64_(); t = av_opaque(m, sz, (int)byte()); } break;
            default: t = av_aligned(m, pickt(), (int)byte()); break;
            }
            if (nt < 32) types[nt++] = t;
            av_sizeof(m, t);
            av_offsetof(m, t, (int)byte() - 2);
        } break;
        case 3: {
            switch (byte() % 8) {
            case 0: if (nd < 8) { av_str nm = pickname(name); datas[nd++] = av_global(m, nm, (int)byte() & 15); } break;
            case 1: if (nd) { av_data *d = datas[byte() % (unsigned)nd]; av_type t = pickt(); av_dint(d, t, i64_()); } break;
            case 2: if (nd) { av_data *d = datas[byte() % (unsigned)nd]; av_type t = pickt(); av_dfloat(d, t, (double)i64_()); } break;
            case 3: if (nd) av_dbytes(datas[byte() % (unsigned)nd], "hello", byte() % 6); break;
            case 4: if (nd) av_dzero(datas[byte() % (unsigned)nd], i64_() % 100000); break;
            case 5: if (nd) { av_data *d = datas[byte() % (unsigned)nd]; av_str nm = pickname(name); av_daddr(d, nm, i64_()); } break;
            case 6: if (nd) av_dalign(datas[byte() % (unsigned)nd], (int)byte()); break;
            default: { av_str nm = pickname(name); av_symflags(m, nm, (int)byte() & 15); } break;
            }
        } break;
        case 4: addv(av_param(f, pickt())); break;
        case 5: av_variadic(f); break;
        case 6: { av_type t = pickt(); addv(av_int(f, t, i64_())); } break;
        case 7: { av_type t = pickt(); addv(av_float(f, t, (double)i64_() / 3)); } break;
        case 8: addv(av_sym(f, pickname(name))); break;
        case 9: addv(av_string(f, pickname(name))); break;
        case 10: addv(av_var(f, pickt())); break;
        case 11: { av_val d = pickv(); av_set(f, d, pickv()); } break;
        case 12: addv(av_local(f, pickt())); break;
        case 13: { av_val n = pickv(); addv(av_alloca(f, n, (int)byte())); } break;
        case 14: { av_val v = pickv(); av_name(f, v, pickname(name)); } break;
        case 15: case 16: case 17: case 18: {
            av_val x = pickv();
            av_val y = pickv();
            addv(bins[byte() % (sizeof(bins)/sizeof(bins[0]))](f, x, y));
        } break;
        case 19: { int k = (int)byte() & 1; av_val v = pickv(); addv(k ? av_neg(f, v) : av_not(f, v)); } break;
        case 20: { int k = (int)byte() % 14 - 1; av_val x = pickv(); addv(av_cmp(f, k, x, pickv())); } break;
        case 21: {
            av_type t = pickt();
            av_val v = pickv();
            switch (byte() % 3) {
            case 0: addv(av_cast(f, t, v)); break;
            case 1: addv(av_ucast(f, t, v)); break;
            default: addv(av_bitcast(f, t, v)); break;
            }
        } break;
        case 22: case 23: { av_type t = pickt(); addv(av_load(f, t, pickv())); } break;
        case 24: case 25: { av_val p = pickv(); av_store(f, p, pickv()); } break;
        case 26: { av_val p = pickv(); av_type t = pickt(); int i = (int)byte() - 1; addv(av_field(f, p, t, i)); } break;
        case 27: { av_val p = pickv(); av_type t = pickt(); av_val i = pickv(); addv(av_index(f, p, t, i)); } break;
        case 28: { av_val d = pickv(); av_val s2 = pickv(); av_copy(f, d, s2, pickt()); } break;
        case 29: addv(av_addrof(f, pickv())); break;
        case 30: case 31: {
            av_val callee = pickv();
            av_type t = pickt();
            int n = (int)byte() % 10;
            av_val args[10];
            for (int i = 0; i < n; i++) args[i] = pickv();
            addv(av_call(f, callee, t, n, args));
        } break;
        case 32: av_vastart(f, pickv()); break;
        case 33: { av_type t = pickt(); addv(av_vaarg(f, t, pickv())); } break;
        case 34: if (nl < 64) labels[nl++] = av_newlabel(f); break;
        case 35: av_place(f, pickl()); break;
        case 36: av_jmp(f, pickl()); break;
        case 37: { av_val c = pickv(); av_label t = pickl(); av_label e = pickl(); av_br(f, c, t, e); } break;
        case 38: {
            av_val v = pickv();
            av_label d = pickl();
            int n = (int)byte() % 5;
            int64_t cs[5];
            av_label ls[5];
            for (int i = 0; i < n; i++) {
                cs[i] = (int64_t)byte() - 2;
                ls[i] = pickl();
            }
            av_jumptable(f, v, d, n, cs, ls);
        } break;
        case 39: case 40: av_ret(f, pickv()); break;
        case 41: av_unreachable(f); break;
        case 42: av_if(f, pickv()); break;
        case 43: av_else(f); break;
        case 44: av_loop(f); break;
        case 45: av_next(f); break;
        case 46: av_switch(f, pickv()); break;
        case 47: av_case(f, (int64_t)byte() - 3); break;
        case 48: av_default(f); break;
        case 49: case 50: case 51: av_end(f); break;
        case 52: av_break(f); break;
        case 53: av_continue(f); break;
        case 54: av_breakif(f, pickv()); break;
        case 55: av_continueif(f, pickv()); break;
        case 56: { int l = (int)byte(); av_loc(f, l, (int)byte()); } break;
        case 57: av_srcfile(m, pickname(name)); break;
        case 58: av_typeof(f, pickv()); break;
        default: break;
        }
    }
    static char out[1 << 23];
    av_arena oa = {out, out + sizeof(out), 0, 0, 0, 0};
    av_mark mk = av_save(&oa);
    av_dump(&oa, m);
    av_reset(&oa, mk);
    av_object(&oa, m);
    av_reset(&oa, mk);
    av_link(&oa, m, 0);
    av_reset(&oa, mk);
    av_image *img = av_image_new(&oa, m, 0, 0, 0, 0);
    if (img && av_image_size(img) < (1 << 22)) {
        void *buf = calloc(1, (size_t)av_image_size(img) + 1);
        av_image_place(img, buf);
        free(buf);
    }
    for (av_error *e = av_errors(m); e; e = e->next) {
        if (!e->msg.data) abort();
        if (getenv("APIFUZZ_VERBOSE")) fprintf(stderr, "%s\n", e->msg.data);
    }
    if (getenv("APIFUZZ_VERBOSE")) {
        av_str d = av_dump(&oa, m);
        if (d.data) fwrite(d.data, 1, (size_t)d.len, stderr);
    }
    av_freechain(&a);
}

static void objfuzz(void)
{
    static char mem[1 << 23];
    av_arena a = {mem, mem + sizeof(mem), 0, 0, 0, 0};
    av_module *m = av_new(&a);
    av_fn *f = av_func(m, AV_S("main"), AV_I32);
    av_ret(f, av_int(f, AV_I32, 0));
    av_str obj = {(char *)in + inpos, (ptrdiff_t)(inlen - inpos)};
    av_linkopts lo = {&obj, 1, 0, 0, {0, 0}, {0, 0}};
    av_link(&a, m, &lo);
}

static void run(unsigned char const *data, size_t len)
{
    in = data;
    inlen = len;
    inpos = 0;
    if (byte() & 1) {
        objfuzz();
        return;
    }
    apifuzz(AV_X86_64);
    inpos = 1;   // the same calls again, for AArch64
    apifuzz(AV_AARCH64);
}

#if defined(APIFUZZ_LIBFUZZER)
// libFuzzer (clang -fsanitize=fuzzer,address,undefined -DAPIFUZZ_LIBFUZZER)
int LLVMFuzzerTestOneInput(unsigned char const *data, size_t len);
int LLVMFuzzerTestOneInput(unsigned char const *data, size_t len)
{
    run(data, len);
    return 0;
}
#elif defined(__AFL_FUZZ_TESTCASE_LEN)
// AFL++ persistent mode (fuzz/build.sh)
#include <unistd.h>
__AFL_FUZZ_INIT();
int main(void)
{
    __AFL_INIT();
    unsigned char *buf = __AFL_FUZZ_TESTCASE_BUF;
    while (__AFL_LOOP(10000)) {
        run(buf, (size_t)__AFL_FUZZ_TESTCASE_LEN);
    }
    return 0;
}
#else
int main(int argc, char **argv)
{
    if (argc == 4 && !strcmp(argv[1], "-r")) {
        unsigned long long s = strtoull(argv[2], 0, 10) * 0x9e3779b97f4a7c15ull + 1;
        int n = atoi(argv[3]);
        static unsigned char buf[4096];
        for (int k = 0; k < n; k++) {
            size_t len = 1 + (s >> 20) % sizeof(buf);
            for (size_t i = 0; i < len; i++) {
                s ^= s << 13; s ^= s >> 7; s ^= s << 17;
                buf[i] = (unsigned char)(s >> 24);
            }
            buf[0] &= 0xfe;   // API mode; objects get their own corpus
            run(buf, len);
        }
        return 0;
    }
    if (argc != 2) {
        fprintf(stderr, "usage: apifuzz FILE | apifuzz -r SEED N\n");
        return 2;
    }
    FILE *fp = fopen(argv[1], "rb");
    if (!fp) return 1;
    static unsigned char buf[1 << 20];
    size_t len = fread(buf, 1, sizeof(buf), fp);
    fclose(fp);
    run(buf, len);
    return 0;
}
#endif
