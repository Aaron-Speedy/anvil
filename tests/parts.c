// Parts (av_part): one program built as a server part (x86-64, run here
// by the JIT) and a client part (wasm32, run by node: tests/parts/host.mjs
// on pipes), calling each other: every type that crosses, encoded byte for
// byte as docs/parts.md says, calls nested both ways, posts, refused
// messages, and the errors for what cannot cross.
//   cc -std=c99 -o parts tests/parts.c -lm && ./parts DIR
#define _GNU_SOURCE
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "../anvil.h"
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---------------------------------------------------------------- the program

typedef struct { av_type pt, rec, nest, big, bytes; } types;

static types mktypes(av_module *m)
{
    types t;
    av_type pt[2] = {AV_F64, AV_F64};
    t.pt = av_struct(m, 2, pt);
    av_type rec[8] = {AV_I8, AV_U8, AV_I16, AV_U16, AV_I32, AV_I64, AV_F32, AV_F64};
    t.rec = av_struct(m, 8, rec);
    av_type nest[2] = {t.pt, av_array(m, AV_I16, 3)};
    t.nest = av_struct(m, 2, nest);
    t.big = av_array(m, AV_I32, 20);
    t.bytes = av_partbytes(m);
    return t;
}

static av_val I32(av_fn *f, int64_t v) { return av_int(f, AV_I32, v); }
static av_val I64(av_fn *f, int64_t v) { return av_int(f, AV_I64, v); }

// the sum of a bytes value's bytes
static av_val bsum(av_fn *f, types *T, av_val b)
{
    av_val a = av_addrof(f, b);
    av_val p = av_load(f, AV_PTR, av_field(f, a, T->bytes, 0));
    av_val n = av_load(f, AV_PTR, av_field(f, a, T->bytes, 1));
    av_val i = av_var(f, AV_PTR), s = av_var(f, AV_I64);
    av_set(f, i, av_int(f, AV_PTR, 0));
    av_set(f, s, I64(f, 0));
    av_loop(f);
        av_breakif(f, av_uge(f, i, n));
        av_set(f, s, av_add(f, s, av_cast(f, AV_I64, av_load(f, AV_U8, av_add(f, p, i)))));
        av_set(f, i, av_add(f, i, av_int(f, AV_PTR, 1)));
    av_end(f);
    return s;
}

static av_val scalars8(av_fn *f, av_val *p, av_type const *ts)
{
    for (int i = 0; i < 8; i++) p[i] = av_param(f, ts[i]);
    // a checksum all of them affect: sum of k * value, the floats times 1000
    av_val s = av_var(f, AV_I64);
    av_set(f, s, I64(f, 0));
    for (int i = 0; i < 8; i++) {
        av_val v = ts[i] == AV_F32 || ts[i] == AV_F64 ? av_cast(f, AV_I64, av_mul(f, p[i], av_float(f, ts[i], 1000)))
                 : ts[i] == AV_U8 || ts[i] == AV_U16 ? av_ucast(f, AV_I64, p[i]) : av_cast(f, AV_I64, p[i]);
        av_set(f, s, av_add(f, s, av_mul(f, v, I64(f, i + 1))));
    }
    return s;
}

static av_type const SC[8] = {AV_I8, AV_U8, AV_I16, AV_U16, AV_I32, AV_I64, AV_F32, AV_F64};

// s_rec and c_rec2's body: each rec field + 1; i64 += bytes' sum;
// i32 += big's sum; f64 += nest.pt.x * nest.pt.y + nest.arr[2]
static void recbody(av_fn *f, types *T, av_val r, av_val n, av_val big, av_val b, int extra)
{
    av_val ra = av_addrof(f, r), na = av_addrof(f, n), ba = av_addrof(f, big);
    av_val o = av_local(f, T->rec);
    for (int i = 0; i < 8; i++) {
        av_type t = SC[i];
        av_val v = av_load(f, t, av_field(f, ra, T->rec, i));
        v = t == AV_F32 || t == AV_F64 ? av_add(f, v, av_float(f, t, 1)) : av_add(f, v, av_int(f, t, 1 + extra));
        av_store(f, av_field(f, o, T->rec, i), v);
    }
    av_val s = av_var(f, AV_I32), i = av_var(f, AV_I32);
    av_set(f, s, I32(f, 0));
    av_set(f, i, I32(f, 0));
    av_loop(f);
        av_breakif(f, av_ge(f, i, I32(f, 20)));
        av_set(f, s, av_add(f, s, av_load(f, AV_I32, av_index(f, ba, AV_I32, i))));
        av_set(f, i, av_add(f, i, I32(f, 1)));
    av_end(f);
    av_val a4 = av_field(f, o, T->rec, 4);
    av_store(f, a4, av_add(f, av_load(f, AV_I32, a4), s));
    av_val a5 = av_field(f, o, T->rec, 5);
    av_store(f, a5, av_add(f, av_load(f, AV_I64, a5), bsum(f, T, b)));
    av_val pa = av_field(f, na, T->nest, 0);
    av_val x = av_load(f, AV_F64, av_field(f, pa, T->pt, 0)), y = av_load(f, AV_F64, av_field(f, pa, T->pt, 1));
    av_val a2 = av_load(f, AV_I16, av_field(f, av_field(f, na, T->nest, 1), av_array(f->m, AV_I16, 3), 2));
    av_val a7 = av_field(f, o, T->rec, 7);
    av_store(f, a7, av_add(f, av_add(f, av_load(f, AV_F64, a7), av_mul(f, x, y)), av_cast(f, AV_F64, a2)));
    av_ret(f, av_load(f, T->rec, o));
}

enum { BAD_NONE, BAD_CALL, BAD_PTR, BAD_DATA };

// The whole program, built for one part: everything is built in every part
// (as a C front end sees the whole file); placement decides what stays.
static av_module *build(av_arena *a, int client, int bad)
{
    av_module *m = av_new(a);
    if (client) av_target(m, AV_WASM32);
    av_optlevel(m, client ? 1 : 2);   // the stubs and handlers through the optimizer
    av_part(m, client ? AV_S("client") : AV_S("server"), client ? 0 : AV_PART_HOME);
    av_srcfile(m, AV_S("app.c"));
    types T = mktypes(m);
    av_fn *f;
    av_val p[8];

    // shared: compiled into each part that uses it
    f = av_func(m, AV_S("twice"), AV_I32);
    av_loc(f, 10, 1);
    av_ret(f, av_mul(f, av_param(f, AV_I32), I32(f, 2)));
    av_symflags(m, AV_S("twice"), AV_STATIC);

    // ---- the server part
    av_partfn(m, AV_S("s_all"), AV_S("server"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("s_all"), AV_I64);
    av_loc(f, 20, 1);
    av_ret(f, scalars8(f, p, SC));

    av_partfn(m, AV_S("s_rec"), AV_S("server"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("s_rec"), T.rec);
    av_loc(f, 30, 1);
    {
        av_val r = av_param(f, T.rec), n = av_param(f, T.nest), b = av_param(f, T.big), s = av_param(f, T.bytes);
        recbody(f, &T, r, n, b, s, 0);
    }

    av_data *d = av_global(m, AV_S("s_noted"), 0);
    av_dint(d, AV_I64, 0);
    av_partfn(m, AV_S("s_note"), AV_S("server"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("s_note"), AV_VOID);
    av_loc(f, 40, 1);
    {
        av_val s = av_param(f, T.bytes), k = av_param(f, AV_I32);
        av_val g = av_sym(f, AV_S("s_noted"));
        av_store(f, g, av_add(f, av_add(f, av_load(f, AV_I64, g), bsum(f, &T, s)), av_cast(f, AV_I64, k)));
        av_ret(f, AV_NONE);
    }
    av_partfn(m, AV_S("s_total"), AV_S("server"), 0);   // server only, not a boundary
    f = av_func(m, AV_S("s_total"), AV_I64);
    av_loc(f, 45, 1);
    av_ret(f, av_load(f, AV_I64, av_sym(f, AV_S("s_noted"))));

    av_partfn(m, AV_S("s_ping"), AV_S("server"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("s_ping"), AV_I32);
    av_loc(f, 50, 1);
    {
        av_val n = av_param(f, AV_I32);
        av_if(f, av_le(f, n, I32(f, 0)));
            av_ret(f, I32(f, 1000));
        av_end(f);
        av_loc(f, 52, 5);
        av_val r = av_call(f, av_sym(f, AV_S("c_pong")), AV_I32, AV_ARGS(av_sub(f, n, I32(f, 1))));
        av_ret(f, av_add(f, av_mul(f, r, I32(f, 3)), n));
    }

    av_partfn(m, AV_S("s_secret"), AV_S("server"), 0);
    f = av_func(m, AV_S("s_secret"), AV_I32);
    av_loc(f, 60, 1);
    av_ret(f, I32(f, 42));

    if (bad == BAD_PTR) {   // a boundary function taking a pointer
        av_partfn(m, AV_S("s_bad"), AV_S("server"), AV_PART_BOUNDARY);
        f = av_func(m, AV_S("s_bad"), AV_I32);
        av_loc(f, 70, 1);
        av_param(f, AV_I32);
        av_val q = av_param(f, AV_PTR);
        av_ret(f, av_load(f, AV_I32, q));
    }

    // ---- the client part
    av_partfn(m, AV_S("c_pong"), AV_S("client"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("c_pong"), AV_I32);
    av_loc(f, 100, 1);
    {
        av_val n = av_param(f, AV_I32);
        av_if(f, av_le(f, n, I32(f, 0)));
            av_ret(f, I32(f, 7));
        av_end(f);
        av_val t = av_call(f, av_sym(f, AV_S("twice")), AV_I32, AV_ARGS(n));
        av_val r = av_call(f, av_sym(f, AV_S("s_ping")), AV_I32, AV_ARGS(av_sub(f, n, I32(f, 1))));
        av_ret(f, av_add(f, av_mul(f, r, I32(f, 5)), t));
    }

    av_partfn(m, AV_S("c_mid"), AV_S("client"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("c_mid"), T.pt);
    av_loc(f, 110, 1);
    {
        av_val x = av_addrof(f, av_param(f, T.pt)), y = av_addrof(f, av_param(f, T.pt));
        av_val o = av_local(f, T.pt);
        for (int i = 0; i < 2; i++) {
            av_val s = av_add(f, av_load(f, AV_F64, av_field(f, x, T.pt, i)), av_load(f, AV_F64, av_field(f, y, T.pt, i)));
            av_store(f, av_field(f, o, T.pt, i), av_div(f, s, av_float(f, AV_F64, 2)));
        }
        av_ret(f, av_load(f, T.pt, o));
    }

    d = av_global(m, AV_S("c_heardsum"), 0);
    av_dint(d, AV_I64, 0);
    av_partfn(m, AV_S("c_hear"), AV_S("client"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("c_hear"), AV_VOID);
    av_loc(f, 120, 1);
    {
        av_val g = av_sym(f, AV_S("c_heardsum"));
        av_store(f, g, av_add(f, av_mul(f, av_load(f, AV_I64, g), I64(f, 1000)), bsum(f, &T, av_param(f, T.bytes))));
        av_ret(f, AV_NONE);
    }
    av_partfn(m, AV_S("c_heard"), AV_S("client"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("c_heard"), AV_I64);
    av_loc(f, 125, 1);
    av_ret(f, av_load(f, AV_I64, av_sym(f, AV_S("c_heardsum"))));

    av_partfn(m, AV_S("c_relay"), AV_S("client"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("c_relay"), AV_I64);
    av_loc(f, 130, 1);
    for (int i = 0; i < 8; i++) p[i] = av_param(f, SC[i]);
    av_ret(f, av_call(f, av_sym(f, AV_S("s_all")), AV_I64, 8, p));

    av_partfn(m, AV_S("c_relay2"), AV_S("client"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("c_relay2"), T.rec);
    av_loc(f, 140, 1);
    {
        av_val r = av_param(f, T.rec), n = av_param(f, T.nest), b = av_param(f, T.big), s = av_param(f, T.bytes);
        av_val got = av_call(f, av_sym(f, AV_S("s_rec")), T.rec, AV_ARGS(r, n, b, s));
        recbody(f, &T, got, n, b, s, 10);   // and again, here
    }

    av_partfn(m, AV_S("c_tell"), AV_S("client"), AV_PART_BOUNDARY);
    f = av_func(m, AV_S("c_tell"), AV_VOID);
    av_loc(f, 150, 1);
    {
        av_val s = av_param(f, T.bytes), k = av_param(f, AV_I32);
        av_call(f, av_sym(f, AV_S("s_note")), AV_VOID, AV_ARGS(s, av_add(f, k, I32(f, 1))));
        av_ret(f, AV_NONE);
    }

    if (bad == BAD_CALL) {   // the client calls a server function that is not a boundary
        av_partfn(m, AV_S("c_peek"), AV_S("client"), 0);
        f = av_func(m, AV_S("c_peek"), AV_I32);
        av_loc(f, 160, 1);
        av_loc(f, 162, 5);
        av_ret(f, av_call(f, av_sym(f, AV_S("s_secret")), AV_I32, 0, 0));
        av_wasmexport(m, AV_S("c_peek"), AV_S(""));
    }
    if (bad == BAD_PTR) {
        av_partfn(m, AV_S("c_poke"), AV_S("client"), 0);
        f = av_func(m, AV_S("c_poke"), AV_I32);
        av_loc(f, 170, 1);
        av_val q = av_local(f, AV_I32);
        av_loc(f, 171, 5);
        av_ret(f, av_call(f, av_sym(f, AV_S("s_bad")), AV_I32, AV_ARGS(I32(f, 1), q)));
    }
    if (bad == BAD_DATA) {   // client data holding a server-only function's address
        av_partfn(m, AV_S("c_table"), AV_S("client"), 0);
        f = av_func(m, AV_S("c_table"), AV_PTR);
        av_loc(f, 180, 1);
        av_ret(f, av_sym(f, AV_S("c_tab")));
        d = av_global(m, AV_S("c_tab"), 0);
        av_daddr(d, AV_S("s_total"), 0);
    }
    return m;
}

// ---------------------------------------------------------------- the transport: frames on pipes to node

static int tonode = -1, fromnode = -1;
static int32_t (*s_recv)(void const *, int32_t, void *, int32_t);
static unsigned char lastmsg[4096];
static int lastlen;

static void wr(int fd, void const *p, size_t n)
{
    for (char const *c = p; n;) {
        ssize_t k = write(fd, c, n);
        if (k <= 0) { perror("parts: write"); exit(2); }
        c += k; n -= (size_t)k;
    }
}

static int rd(int fd, void *p, size_t n)
{
    for (char *c = p; n;) {
        ssize_t k = read(fd, c, n);
        if (k <= 0) return 0;
        c += k; n -= (size_t)k;
    }
    return 1;
}

static void frame(char type, void const *p, uint32_t n)
{
    unsigned char h[5] = {(unsigned char)(n + 1), (unsigned char)((n + 1) >> 8), (unsigned char)((n + 1) >> 16),
                          (unsigned char)((n + 1) >> 24), (unsigned char)type};
    wr(tonode, h, 5);
    wr(tonode, p, n);
}

typedef struct { char const *data; size_t len; } piece;

static uint32_t gather(piece const *ps, int32_t n)
{
    uint32_t len = 0;
    for (int32_t k = 0; k < n; k++) {
        if (len + ps[k].len > sizeof lastmsg) { printf("parts: message too long\n"); exit(2); }
        memcpy(lastmsg + len, ps[k].data, ps[k].len);
        len += (uint32_t)ps[k].len;
    }
    lastlen = (int)len;
    return len;
}

// read frames until a reply, running the messages that come first
static int32_t awaitreply(void *reply, int32_t cap)
{
    for (;;) {
        unsigned char h[5];
        if (!rd(fromnode, h, 5)) { printf("parts: node closed the pipe\n"); exit(2); }
        uint32_t n = (uint32_t)h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16 | (uint32_t)h[3] << 24;
        unsigned char in[1 << 14];   // (not static: messages nest)
        if (n - 1 > sizeof in || !rd(fromnode, in, n - 1)) { printf("parts: bad frame\n"); exit(2); }
        if (h[4] == 'R') {
            if ((int32_t)(n - 1) > cap) { printf("parts: reply too long\n"); exit(2); }
            memcpy(reply, in, n - 1);
            return (int32_t)(n - 1);
        }
        unsigned char out[4096];
        int32_t r = s_recv(in, (int32_t)(n - 1), out, (int32_t)sizeof out);
        if (r < 0) { printf("parts: the server refused a message\n"); exit(2); }
        if (in[1] == 2) frame('R', out, (uint32_t)r);
    }
}

void av_part_post(piece const *ps, int32_t n)
{
    uint32_t len = gather(ps, n);
    frame('M', lastmsg, len);
}

int32_t av_part_call(piece const *ps, int32_t n, void *reply, int32_t cap)
{
    uint32_t len = gather(ps, n);
    frame('M', lastmsg, len);
    return awaitreply(reply, cap);
}

static void *resolve(void *ctx, av_str name)
{
    (void)ctx;
    if (name.len == 12 && !memcmp(name.data, "av_part_post", 12)) return (void *)av_part_post;
    if (name.len == 12 && !memcmp(name.data, "av_part_call", 12)) return (void *)av_part_call;
    return 0;
}

// ---------------------------------------------------------------- expected encodings

typedef struct { unsigned char b[512]; int n; } wire;
static void put(wire *w, uint64_t v, int k) { for (int i = 0; i < k; i++) w->b[w->n++] = (unsigned char)(v >> 8 * i); }
static void putf(wire *w, float x) { uint32_t u; memcpy(&u, &x, 4); put(w, u, 4); }
static void putd(wire *w, double x) { uint64_t u; memcpy(&u, &x, 8); put(w, u, 8); }
static uint32_t fnv(char const *s) { uint32_t h = 2166136261u; while (*s) { h ^= (unsigned char)*s++; h *= 16777619u; } return h; }
static void header(wire *w, int kind, char const *sig) { w->n = 0; put(w, 1, 1); put(w, (uint64_t)kind, 1); put(w, 0, 2); put(w, fnv(sig), 4); }

typedef struct { int8_t a; uint8_t b; int16_t c; uint16_t d; int32_t e; int64_t g; float h; double k; } rec;
typedef struct { double x, y; } pt;
typedef struct { pt p; int16_t arr[3]; } nest;
typedef struct { int32_t v[20]; } big;

static void putrec(wire *w, rec r) { put(w, (uint8_t)r.a, 1); put(w, r.b, 1); put(w, (uint16_t)r.c, 2); put(w, r.d, 2); put(w, (uint32_t)r.e, 4); put(w, (uint64_t)r.g, 8); putf(w, r.h); putd(w, r.k); }

static int64_t chk8(int8_t a, uint8_t b, int16_t c, uint16_t d, int32_t e, int64_t g, float h, double k)
{
    return a + 2 * b + 3 * c + 4 * d + 5 * (int64_t)e + 6 * g + 7 * (int64_t)(h * 1000) + 8 * (int64_t)(k * 1000);
}

static rec recf(rec r, nest n, big b, char const *s, size_t sl, int extra)
{
    r.a = (int8_t)(r.a + 1 + extra); r.b = (uint8_t)(r.b + 1 + extra); r.c = (int16_t)(r.c + 1 + extra); r.d = (uint16_t)(r.d + 1 + extra);
    r.e += 1 + extra; r.g += 1 + extra; r.h += 1; r.k += 1;
    for (int i = 0; i < 20; i++) r.e += b.v[i];
    for (size_t i = 0; i < sl; i++) r.g += (unsigned char)s[i];
    r.k += n.p.x * n.p.y + n.arr[2];
    return r;
}

static int receq(rec x, rec y) { return x.a == y.a && x.b == y.b && x.c == y.c && x.d == y.d && x.e == y.e && x.g == y.g && x.h == y.h && x.k == y.k; }

static char const *errs(av_module *m)
{
    static char buf[4096];
    buf[0] = 0;
    for (av_error *e = av_errors(m); e; e = e->next) {
        size_t l = strlen(buf);
        snprintf(buf + l, sizeof buf - l, "%.*s\n", (int)e->msg.len, e->msg.data);
    }
    return buf;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, 0, _IONBF, 0);
    char const *dir = argc > 1 ? argv[1] : ".";
    char const *node = getenv("NODE") ? getenv("NODE") : "node";
    av_arena a = av_newarena(1 << 20);

    // ---- both parts of one program
    av_module *sv = build(&a, 0, BAD_NONE), *cl = build(&a, 1, BAD_NONE);
    av_str ms = av_partmanifest(&a, sv), mc = av_partmanifest(&a, cl);
    CHECK(ms.data && mc.data, "manifests: %s%s", errs(sv), errs(cl));
    if (!ms.data || !mc.data) return 1;
    CHECK(strstr(ms.data, "\"part\": \"server\", \"inbox\"") && strstr(mc.data, "\"part\": \"client\", \"inbox\""), "manifest parts");
    char const *sigs[] = {"s_all(i8,u8,i16,u16,i32,i64,f32,f64)->i64",
                          "s_rec({i8,u8,i16,u16,i32,i64,f32,f64},{{f64,f64},[i16*3]},[i32*20],bytes)->{i8,u8,i16,u16,i32,i64,f32,f64}",
                          "s_note(bytes,i32)", "s_ping(i32)->i32", "c_pong(i32)->i32",
                          "c_mid({f64,f64},{f64,f64})->{f64,f64}", "c_hear(bytes)", "c_heard()->i64",
                          "c_relay(i8,u8,i16,u16,i32,i64,f32,f64)->i64"};
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; i++) {
        char want[512];
        snprintf(want, sizeof want, "\"id\": %u, \"sig\": \"%s\"", fnv(sigs[i]), sigs[i]);
        CHECK(strstr(ms.data, want) && strstr(mc.data, want), "manifest lacks %s:\n%s", want, ms.data);
    }
    CHECK(strstr(ms.data, "\"name\": \"s_note\", \"part\": \"server\", \"kind\": \"post\"") != 0, "post kind");
    CHECK(!strstr(ms.data, "s_secret") && !strstr(ms.data, "s_total"), "non-boundary functions in the manifest");
    av_writefile(strcat(strcpy((char[512]){0}, dir), "/parts.json"), mc, 0);

    av_linkopts lo = {0};
    lo.shared = 1;
    av_str w = av_link(&a, cl, &lo);
    CHECK(w.data, "client link: %s", errs(cl));
    char wpath[512];
    snprintf(wpath, sizeof wpath, "%s/client.wasm", dir);
    if (!w.data || !av_writefile(wpath, w, 0)) return 1;
    // what the client part kept: its own functions and the shared one it
    // uses, not the server's (a wasm module names its exports and imports)
    CHECK(memmem(w.data, (size_t)w.len, "av_part_call", 12) && memmem(w.data, (size_t)w.len, "av_part_recv", 12), "client imports and exports");
    CHECK(!memmem(w.data, (size_t)w.len, "s_secret", 8), "the server's own function is in the client");

    av_jit *j = av_jit_new(&a, sv, resolve, 0);
    CHECK(j, "server JIT: %s", errs(sv));
    if (!j) return 1;
    s_recv = (int32_t (*)(void const *, int32_t, void *, int32_t))av_jit_fn(j, AV_S("av_part_recv"));
    CHECK(s_recv && !av_jit_sym(j, AV_S("c_mid_impl")), "server av_part_recv");
    // the server's own functions, called in process, and the stubs of the client's
    int64_t (*s_all)(int8_t, uint8_t, int16_t, uint16_t, int32_t, int64_t, float, double) = (int64_t (*)(int8_t, uint8_t, int16_t, uint16_t, int32_t, int64_t, float, double))av_jit_fn(j, AV_S("s_all"));
    int64_t (*s_total)(void) = (int64_t (*)(void))av_jit_fn(j, AV_S("s_total"));
    int64_t (*c_relay)(int8_t, uint8_t, int16_t, uint16_t, int32_t, int64_t, float, double) = (int64_t (*)(int8_t, uint8_t, int16_t, uint16_t, int32_t, int64_t, float, double))av_jit_fn(j, AV_S("c_relay"));
    rec (*c_relay2)(rec, nest, big, piece) = (rec (*)(rec, nest, big, piece))av_jit_fn(j, AV_S("c_relay2"));
    pt (*c_mid)(pt, pt) = (pt (*)(pt, pt))av_jit_fn(j, AV_S("c_mid"));
    int32_t (*c_pong)(int32_t) = (int32_t (*)(int32_t))av_jit_fn(j, AV_S("c_pong"));
    void (*c_hear)(piece) = (void (*)(piece))av_jit_fn(j, AV_S("c_hear"));
    int64_t (*c_heard)(void) = (int64_t (*)(void))av_jit_fn(j, AV_S("c_heard"));
    void (*c_tell)(piece, int32_t) = (void (*)(piece, int32_t))av_jit_fn(j, AV_S("c_tell"));
    if (!s_all || !s_total || !c_relay || !c_relay2 || !c_mid || !c_pong || !c_hear || !c_heard || !c_tell) { printf("FAIL: missing functions\n"); return 1; }

    // ---- refused messages, straight to av_part_recv
    {
        unsigned char out[256];
        wire m;
        header(&m, 2, "s_ping(i32)->i32"); put(&m, 0, 4);
        CHECK(s_recv(m.b, m.n, out, 256) == 4 && out[0] == 0xe8 && out[1] == 3, "s_ping(0) by message");
        CHECK(s_recv(m.b, m.n, out, 3) == -1, "reply room too small");
        CHECK(s_recv(m.b, m.n - 1, out, 256) == -1, "short message");
        m.b[m.n++] = 0;
        CHECK(s_recv(m.b, m.n, out, 256) == -1, "trailing byte");
        header(&m, 1, "s_ping(i32)->i32"); put(&m, 0, 4);
        CHECK(s_recv(m.b, m.n, out, 256) == -1, "a call sent as a post");
        header(&m, 2, "s_ping(i64)->i32"); put(&m, 0, 8);
        CHECK(s_recv(m.b, m.n, out, 256) == -1, "another signature's id");
        header(&m, 2, "s_ping(i32)->i32"); m.b[0] = 2; put(&m, 0, 4);
        CHECK(s_recv(m.b, m.n, out, 256) == -1, "encoding version 2");
        header(&m, 1, "s_note(bytes,i32)"); put(&m, 0xfffffff0u, 4); put(&m, 0, 4);
        CHECK(s_recv(m.b, m.n, out, 256) == -1, "a bytes length past the end");
        CHECK(s_recv(m.b, 3, out, 256) == -1, "no header");
    }

    // ---- node runs the client part
    int p1[2], p2[2];
    if (pipe(p1) || pipe(p2)) return 1;
    pid_t pid = fork();
    if (!pid) {
        dup2(p1[0], 0); dup2(p2[1], 1);
        close(p1[0]); close(p1[1]); close(p2[0]); close(p2[1]);
        char host[512];
        snprintf(host, sizeof host, "%s/tests/parts/host.mjs", getenv("ANVIL_DIR") ? getenv("ANVIL_DIR") : ".");
        char man[512];
        snprintf(man, sizeof man, "%s/parts.json", dir);
        execlp(node, node, host, wpath, man, (char *)0);
        perror("parts: node");
        _exit(127);
    }
    close(p1[0]); close(p2[1]);
    tonode = p1[1]; fromnode = p2[0];
    signal(SIGPIPE, SIG_IGN);

    // every scalar type, native caller -> wasm callee -> native callee
    int8_t A = -5; uint8_t B = 250; int16_t C = -300; uint16_t D = 60000; int32_t E = -123456; int64_t G = -1000000000000LL; float H = 1.5f; double K = -2.25;
    int64_t want = chk8(A, B, C, D, E, G, H, K);
    CHECK(s_all(A, B, C, D, E, G, H, K) == want, "s_all in process");
    int64_t got = c_relay(A, B, C, D, E, G, H, K);
    CHECK(got == want, "c_relay: %lld, not %lld", (long long)got, (long long)want);
    wire x;
    header(&x, 2, "c_relay(i8,u8,i16,u16,i32,i64,f32,f64)->i64");
    put(&x, (uint8_t)A, 1); put(&x, B, 1); put(&x, (uint16_t)C, 2); put(&x, D, 2); put(&x, (uint32_t)E, 4); put(&x, (uint64_t)G, 8); putf(&x, H); putd(&x, K);
    CHECK(lastlen == x.n && !memcmp(lastmsg, x.b, (size_t)x.n), "c_relay's message bytes");

    // structs, nested, an array (a loop), bytes: both ways
    rec r = {-7, 200, -2000, 50000, 99, 1LL << 40, 0.25f, 3.5};
    nest n = {{1.5, -4}, {7, 8, -9}};
    big bg;
    for (int i = 0; i < 20; i++) bg.v[i] = i * i - 50;
    char const *txt = "hello, parts";
    rec r2 = c_relay2(r, n, bg, (piece){txt, strlen(txt)});
    rec r2w = recf(recf(r, n, bg, txt, strlen(txt), 0), n, bg, txt, strlen(txt), 10);
    CHECK(receq(r2, r2w), "c_relay2: %d %d %d %d %d %lld %g %g", r2.a, r2.b, r2.c, r2.d, r2.e, (long long)r2.g, (double)r2.h, r2.k);
    header(&x, 2, "c_relay2({i8,u8,i16,u16,i32,i64,f32,f64},{{f64,f64},[i16*3]},[i32*20],bytes)->{i8,u8,i16,u16,i32,i64,f32,f64}");
    putrec(&x, r);
    putd(&x, n.p.x); putd(&x, n.p.y); for (int i = 0; i < 3; i++) put(&x, (uint16_t)n.arr[i], 2);
    for (int i = 0; i < 20; i++) put(&x, (uint32_t)bg.v[i], 4);
    put(&x, strlen(txt), 4); memcpy(x.b + x.n, txt, strlen(txt)); x.n += (int)strlen(txt);
    CHECK(lastlen == x.n && !memcmp(lastmsg, x.b, (size_t)x.n), "c_relay2's message bytes (%d, %d)", lastlen, x.n);

    pt mid = c_mid((pt){1, 2}, (pt){4, -8});
    CHECK(mid.x == 2.5 && mid.y == -3, "c_mid: %g %g", mid.x, mid.y);
    header(&x, 2, "c_mid({f64,f64},{f64,f64})->{f64,f64}"); putd(&x, 1); putd(&x, 2); putd(&x, 4); putd(&x, -8);
    CHECK(lastlen == x.n && !memcmp(lastmsg, x.b, (size_t)x.n), "c_mid's message bytes");

    // calls nested four deep, alternating parts
    {
        int32_t cp[8], sp[8];
        cp[0] = 7; sp[0] = 1000;
        for (int k = 1; k < 8; k++) { cp[k] = 5 * sp[k - 1] + 2 * k; sp[k] = 3 * cp[k - 1] + k; }
        int32_t pw = c_pong(6);
        CHECK(pw == cp[6], "c_pong(6): %d, not %d", pw, cp[6]);
    }

    // posts both ways, ordered by the pipe; a call after them waits for them
    c_hear((piece){"\x01\x02", 2});
    c_hear((piece){"", 0});
    header(&x, 1, "c_hear(bytes)"); put(&x, 0, 4);
    CHECK(lastlen == x.n && !memcmp(lastmsg, x.b, (size_t)x.n), "c_hear's message bytes");
    c_tell((piece){"ab", 2}, 5);   // the client posts s_note("ab", 6) back
    int64_t heard = c_heard();
    CHECK(heard == 3000, "c_heard: %lld", (long long)heard);
    CHECK(s_total() == 'a' + 'b' + 6, "s_note by a post from the client: %lld", (long long)s_total());

    close(tonode);
    int st = 0;
    waitpid(pid, &st, 0);
    CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "node exit %d", st);
    av_jit_free(j);

    // ---- what cannot cross: errors naming the function and line
    av_module *e = build(&a, 1, BAD_CALL);
    CHECK(!av_link(&a, e, &lo).data && strstr(errs(e), "c_peek: @0, #0 (app.c:162): calls s_secret, which runs on part server and is not a boundary function"),
          "a call to a non-boundary function:\n%s", errs(e));
    e = build(&a, 0, BAD_CALL);   // the server part does not keep c_peek: no error there
    CHECK(av_object(&a, e).data, "the server with c_peek: %s", errs(e));
    e = build(&a, 1, BAD_PTR);
    CHECK(!av_link(&a, e, &lo).data && strstr(errs(e), "c_poke: @") && strstr(errs(e), "(app.c:171): calls boundary function s_bad on part server: s_bad: parameter 2 is a pointer"),
          "a pointer across, at the call:\n%s", errs(e));
    e = build(&a, 0, BAD_PTR);
    CHECK(!av_object(&a, e).data && strstr(errs(e), "s_bad: @0, #0 (app.c:70): boundary function: s_bad: parameter 2 is a pointer, which cannot cross parts"),
          "a pointer across, at the definition:\n%s", errs(e));
    CHECK(!av_partmanifest(&a, build(&a, 0, BAD_PTR)).data, "manifest with a pointer");
    e = build(&a, 1, BAD_DATA);
    CHECK(!av_link(&a, e, &lo).data && strstr(errs(e), "c_tab holds the address of s_total, which runs on part server"),
          "data across:\n%s", errs(e));
    {   // a boundary function placed here but not defined; a bytes result
        av_module *q = av_new(&a);
        av_part(q, AV_S("server"), AV_PART_HOME);
        av_partfn(q, AV_S("nowhere"), AV_S("server"), AV_PART_BOUNDARY);
        av_partfn(q, AV_S("give"), AV_S("server"), AV_PART_BOUNDARY);
        av_fn *f = av_func(q, AV_S("give"), av_partbytes(q));
        av_ret(f, av_load(f, av_partbytes(q), av_local(f, av_partbytes(q))));
        CHECK(!av_object(&a, q).data && strstr(errs(q), "nowhere: a boundary function placed on part server is not defined in it")
              && strstr(errs(q), "give: the result is bytes inside an aggregate or as a result"), "%s", errs(q));
    }
    av_freechain(&a);
    printf("%s\n", fails ? "parts: FAILED" : "parts ok");
    return fails != 0;
}
