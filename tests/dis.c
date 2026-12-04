// dis: checks of the disassembler and av_listing (tests/dis.sh runs them)
//
//   dis list in.o out.s           the listing
//   dis same a.o b.o              exit 0 if b.o is the same object as a.o:
//                                 sections, bytes, symbols, relocations
//   dis insns in.o out.bin out.txt
//                                 every instruction the listing decodes in
//                                 the code sections, end to end in out.bin,
//                                 and its text (objdump's, for out.bin)
//   dis fuzz seed count           random objects: errors, never crashes
//   dis jumps in.o                jumps (with the compare or ALU operation
//                                 before a jcc, fused with it) that cross or
//                                 end at a 32-byte boundary: exit 1 if any
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// the implementation's short names (anvil.h undefines them)
#define i32 int32_t
#define i64 int64_t
#define u8  uint8_t
#define iz  ptrdiff_t
#define b32 int32_t
#define S(s) AV_S(s)
#define NEW(m, n, t) ((t *)av_new_(m, n, (iz)sizeof(t), (iz)16))

static av_arena A;

static av_module *readobj(char const *path, av_obj *o)
{
    av_module *m = av_new(&A);
    av_str s = av_readfile(&A, path);
    if (!s.data || !av_readobj_(m, s, o, av_cstr_(path))) {
        fprintf(stderr, "%s: cannot read\n", path);
        exit(2);
    }
    return m;
}

static b32 listed(av_osec *s)
{
    return s->type != SHT_NULL && s->type != SHT_SYMTAB && s->type != SHT_STRTAB && s->type != SHT_RELA
        && s->type != SHT_GROUP;
}

// a symbol's identity: its name, or a local's place
static void where(av_module *m, av_buf *b, av_obj *o, i32 sym, i64 add)
{
    av_osym *s = &o->syms[sym];
    if (sym && s->bind == STB_LOCAL && s->sec > 0) av_fmt_(m, b, "%S+%D", o->secs[s->sec].name, s->value + add);
    else av_fmt_(m, b, "%S+%D", s->name, add);
    av_put1_(m, b, 0);
}

static int same(char const *pa, char const *pb)
{
    av_obj a = {0}, b = {0};
    av_module *m = readobj(pa, &a);
    readobj(pb, &b);
    int bad = 0;
    for (i32 i = 1; i < a.nsecs; i++) {
        av_osec *s = &a.secs[i], *t = 0;
        if (!listed(s) || av_eq_(s->name, S(".note.gnu.property"))) continue;   // as adds its own notes
        int nth = 0;
        for (i32 k = 1; k < i; k++) nth += av_eq_(a.secs[k].name, s->name);
        for (i32 k = 1; k < b.nsecs && !t; k++) if (av_eq_(b.secs[k].name, s->name) && !nth--) t = &b.secs[k];
        char const *why = !t ? "missing" : s->type != t->type ? "type" : (s->flags & ~0x40u) != (t->flags & ~0x40u) ? "flags"
                        : s->align != t->align ? "alignment" : s->size != t->size || s->b.len != t->b.len ? "size"
                        : memcmp(s->b.data, t->b.data, (size_t)s->b.len) ? "bytes"
                        : (s->flags & SHF_MERGE) && s->entsize != t->entsize ? "entsize"
                        : s->nrels != t->nrels ? "relocation count" : 0;
        for (i32 k = 0; !why && k < s->nrels; k++) {
            av_orel *r = &s->rels[k], *q = 0;
            for (i32 j = 0; j < t->nrels && !q; j++) if (t->rels[j].off == r->off) q = &t->rels[j];
            av_buf x = {0}, y = {0};
            if (q) where(m, &x, &a, r->sym, r->add), where(m, &y, &b, q->sym, q->add);
            if (!q || q->type != r->type || strcmp((char *)x.data, (char *)y.data)) {
                fprintf(stderr, "%s: %.*s: relocation at %lld: %s vs %s\n", pb, (int)s->name.len, s->name.data,
                        (long long)r->off, x.data ? (char *)x.data : "", q ? (char *)y.data : "none");
                why = "relocations";
            }
        }
        if (why) {
            fprintf(stderr, "%s: section %.*s: %s\n", pb, (int)s->name.len, s->name.data, why);
            bad = 1;
        }
    }
    for (i32 i = 1; i < b.nsecs; i++) {   // as adds .note.gnu.property, and empty .text, .data, .bss
        av_osec *t = &b.secs[i];
        b32 found = 0;
        for (i32 k = 1; k < a.nsecs; k++) found |= av_eq_(a.secs[k].name, t->name);
        if (listed(t) && !found && (t->b.len || t->size) && !av_eq_(t->name, S(".note.gnu.property"))) {
            fprintf(stderr, "%s: extra section %.*s\n", pb, (int)t->name.len, t->name.data);
            bad = 1;
        }
    }
    for (int pass = 0; pass < 2; pass++) {   // each symbol of one in the other
        av_obj *x = pass ? &b : &a, *y = pass ? &a : &b;
        for (i32 i = 1; i < x->nsyms; i++) {
            av_osym *s = &x->syms[i], *t = 0;
            if (s->type == STT_SECTION || s->type == STT_FILE || (s->sec == SEC_UNDEF && s->bind == STB_LOCAL)) continue;
            if (s->name.len > 1 && s->name.data[0] == '.' && s->name.data[1] == 'L') continue;
            for (i32 k = 1; k < y->nsyms && !t; k++) {
                av_osym *u = &y->syms[k];
                if (av_eq_(u->name, s->name) && u->type != STT_SECTION && u->type != STT_FILE
                        && (u->sec <= 0 ? u->sec == s->sec : s->sec > 0 && av_eq_(y->secs[u->sec].name, x->secs[s->sec].name))
                        && u->value == s->value) t = u;
            }
            char const *why = !t ? "missing" : t->bind != s->bind ? "binding" : t->type != s->type ? "type"
                            : t->vis != s->vis ? "visibility" : t->size != s->size ? "size" : 0;
            if (why) {
                fprintf(stderr, "%s: symbol %.*s: %s\n", pass ? pa : pb, (int)s->name.len, s->name.data, why);
                bad = 1;
            }
        }
    }
    return bad;
}

static int insns(char const *in, char const *bin, char const *txt)
{
    av_obj o = {0};
    av_module *m = readobj(in, &o);
    FILE *fb = fopen(bin, "wb"), *ft = fopen(txt, "w");
    if (!fb || !ft) return 2;
    av_lst L = {0};
    L.m = m;
    L.o = &o;
    i64 *key = NEW(m, o.nsyms + 1, i64);
    for (i32 i = 0; i < o.nsyms; i++) key[i] = o.syms[i].value;
    long at = 0, n = 0, total = 0;
    for (i32 i = 1; i < o.nsecs; i++) {
        av_osec *s = &o.secs[i];
        if (!(s->flags & SHF_EXECINSTR) || s->type != SHT_PROGBITS) continue;
        if (!av_lstprep_(&L, i, key)) return 2;
        av_lstscan_(&L);
        for (iz pos = 0; pos < s->b.len; pos++) {
            total++;
            if ((L.kind[pos] & 3) != LK_INSN) continue;
            av_dins d;
            i32 len = av_dis1_(s->b.data + pos, s->b.len - pos, at, &d);
            av_buf t = {0};
            av_disfmt_(m, &t, &d, 0, at);
            fprintf(ft, "%lx: %.*s\n", at, (int)t.len, t.data);
            fwrite(s->b.data + pos, 1, (size_t)len, fb);
            at += len;
            total += len - 1;
            pos += len - 1;
            n++;
        }
    }
    fclose(fb);
    fclose(ft);
    printf("%ld instructions, %ld of %ld bytes\n", n, at, total);
    return 0;
}

static int prefix(char const *s, char const *p) { return !strncmp(s, p, strlen(p)); }

// Intel's JCC erratum: anvil keeps jumps off 32-byte boundaries at -O2
static int jumps(char const *in)
{
    av_obj o = {0};
    av_module *m = readobj(in, &o);
    av_lst L = {0};
    L.m = m;
    L.o = &o;
    i64 *key = NEW(m, o.nsyms + 1, i64);
    for (i32 i = 0; i < o.nsyms; i++) key[i] = o.syms[i].value;
    long n = 0, bad = 0;
    for (i32 i = 1; i < o.nsecs; i++) {
        av_osec *s = &o.secs[i];
        if (!(s->flags & SHF_EXECINSTR) || s->type != SHT_PROGBITS) continue;
        if (!av_lstprep_(&L, i, key)) return 2;
        av_lstscan_(&L);
        iz prev = -1, prevend = -1;
        b32 alu = 0;
        for (iz pos = 0; pos < s->b.len; pos++) {
            if ((L.kind[pos] & 3) != LK_INSN) continue;
            av_dins d;
            i32 len = av_dis1_(s->b.data + pos, s->b.len - pos, pos, &d);
            if (len <= 0) break;
            b32 j = d.mn[0] == 'j', jcc = j && !prefix(d.mn, "jmp");
            if (j || prefix(d.mn, "call") || prefix(d.mn, "ret")) {
                iz from = jcc && alu && prevend == pos ? prev : pos, end = pos + len;
                n++;
                if ((from >> 5) != ((end - 1) >> 5) || !(end & 31)) {
                    bad++;
                    printf("%.*s+%lx: %s\n", (int)s->name.len, s->name.data, (long)pos, d.mn);
                }
            }
            alu = prefix(d.mn, "cmp") || prefix(d.mn, "test") || prefix(d.mn, "add") || prefix(d.mn, "sub")
               || prefix(d.mn, "and") || prefix(d.mn, "inc") || prefix(d.mn, "dec");
            prev = pos;
            prevend = pos + len;
            pos += len - 1;
        }
    }
    printf("%ld jumps, %ld cross or end at a 32-byte boundary\n", n, bad);
    return bad != 0;
}

// random objects: real ones with bytes changed, and random bytes
static int fuzz(unsigned long long seed, int count, char const *base)
{
    av_str obj = av_readfile(&A, base);
    if (!obj.data) return 2;
    unsigned long long x = seed * 0x9e3779b97f4a7c15ull + 1;
    for (int c = 0; c < count; c++) {
        av_mark save = av_save(&A);
        char *p = av_alloc(&A, obj.len, 1);
        memcpy(p, obj.data, (size_t)obj.len);
        int k = 1 + c % 16;
        while (k--) {
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            iz at = (iz)((x >> 16) % (unsigned long long)obj.len);
            p[at] = (char)(x >> 8 & 1 ? x >> 24 : p[at] ^ (1 << (x % 8)));
        }
        av_module *m = av_new(&A);
        av_str r = av_listing(&A, m, (av_str){p, obj.len});
        if (!r.data && !av_errors(m)) { fprintf(stderr, "case %d: no listing, no error\n", c); return 1; }
        av_reset(&A, save);
    }
    // every byte string as code
    for (int c = 0; c < count * 16; c++) {
        u8 b[16];
        for (int i = 0; i < 16; i++) { x ^= x << 13; x ^= x >> 7; x ^= x << 17; b[i] = (u8)(x >> 32); }
        av_dins d;
        i32 n = av_dis1_(b, 1 + c % 16, 0, &d);
        if (n < 0 || n > 1 + c % 16) { fprintf(stderr, "bad length\n"); return 1; }
        if (n) {
            av_mark save = av_save(&A);
            av_module *m = av_new(&A);
            av_buf t = {0};
            av_disfmt_(m, &t, &d, 0, 0);
            av_reset(&A, save);
        }
    }
    printf("fuzz: %d objects, %d byte strings\n", count, count * 16);
    return 0;
}

int main(int argc, char **argv)
{
    A = av_newarena(1 << 24);
    if (argc == 4 && !strcmp(argv[1], "list")) {
        av_module *m = av_new(&A);
        av_str r = av_listing(&A, m, av_readfile(&A, argv[2]));
        if (!r.data) { av_printerrors(m); return 1; }
        return !av_writefile(argv[3], r, 0);
    }
    if (argc == 4 && !strcmp(argv[1], "same")) return same(argv[2], argv[3]);
    if (argc == 5 && !strcmp(argv[1], "insns")) return insns(argv[2], argv[3], argv[4]);
    if (argc == 3 && !strcmp(argv[1], "jumps")) return jumps(argv[2]);
    if (argc == 5 && !strcmp(argv[1], "fuzz")) return fuzz(strtoull(argv[2], 0, 10), atoi(argv[3]), argv[4]);
    fprintf(stderr, "usage: dis list in.o out.s | same a.o b.o | insns in.o out.bin out.txt | fuzz seed count base.o\n");
    return 2;
}
