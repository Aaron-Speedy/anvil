// avcc: a C compiler built from cparse (front end) and anvil (back end)
//
// A demonstration of anvil: cparse preprocesses, parses and type-checks
// C; this file walks cparse's typed tree and builds anvil functions and
// data from it; anvil makes objects, executables, or runs the code. Only
// the public APIs of the two libraries are used.
//
//   avcc [options] file.c... [file.o...]
//     -c            compile only, to file.o (or -o)
//     -o FILE       output name (default a.out)
//     -run          compile and run main in process; the rest are its arguments
//     -g            debug info
//     -E            preprocess only
//     -I -D -U -include -std=   as for cc (cparse's preprocessor)
//     -l NAME       link against libNAME (shared)
//     -static       a static executable (only for programs not using libc)
//     -O0 -O1 -O2   optimization (-O3 and the like: -O2)
//     -march= -mavx2 -msse4.1 ...   CPU features: code and feature macros
//     -W*, -f*, other -m*, -pipe and other cc flags are accepted and ignored
//
// Supported: C89 to C23 as cparse parses it, K&R definitions, structs,
// unions (anonymous members too), bit-fields, VLAs, compound literals,
// designated initializers, static initializers with addresses, switch
// with GNU case ranges, goto and computed goto, setjmp, varargs,
// statement expressions, _Generic, typeof, the GNU builtins, thread-local
// variables, glibc's asm("name") symbol renames, __int128, _Complex,
// GNU vectors, _BitInt of any width, nested functions (trampolines for
// their addresses), inline assembly and asm goto, the codegen attributes
// (constructor, destructor, section, alias, weak, cleanup, used,
// aligned, noinline, always_inline), Clang blocks, and the MSVC forms
// that mean something on Linux (__int64, __declspec, __try/__finally).
// Executables are linked against libc and libm.
//
// long double is the x87 80-bit type. The atomic builtins and _Atomic
// objects are real atomics (sequentially consistent). GNU vectors and
// gcc's x86 intrinsics (SSE to AVX2 and FMA) are anvil's vector
// operations. Not supported: MMX intrinsics, MSVC inline assembly,
// catching hardware exceptions with __except. Bit-field types promote as cparse
// types them, which for fields wider than int differs from gcc.
//
// -target wasm32-wasi (wasm32-wasip1, wasm32-unknown-wasi): WebAssembly
// modules for WASI, against wasi-libc (--sysroot, AVCC_WASI_SYSROOT;
// default /usr/share/wasi-sysroot) with clang's predefined macros
// (AVCC_WASMCC) and C23 unless -std says otherwise, linked by av_link
// (-fuse-ld=wasm-ld or AVCC_WASMLD: by that linker instead;
// -Wl,--no-gc-sections keeps unused code) with crt1-command.o, -lsetjmp,
// -lc and compiler-rt's builtins (AVCC_WASMRT); -c makes wasm-ld objects. ILP32; main is named
// as clang names it (__main_argc_argv, __main_void). One ABI difference
// from clang: long double is double (8 bytes; clang's is IEEE quad, 16),
// so code passing long double to clang-built code, or printing it with
// %Lf through wasi-libc, does not agree. setjmp and longjmp use the
// exception handling proposal (node 22+). Not on wasm32: -run, inline
// assembly, x86 intrinsics, __builtin_setjmp, threads.
//
// -target c: C source through anvil's C target (AV_C), for x86-64 Linux's
// headers and layout: -c writes NAME.avc.c (or -o's file), C99 that is
// also C++11, for gcc, clang, tcc, g++, clang++; without -c the C goes to
// $AVCC_CCC (default cc -O2) with the objects and libraries, to link.
// With -g it has #line directives naming the source, and variables keep
// their names (-fno-c-lines: the C's own lines, to debug the C itself).
// Not on this target: inline assembly, vectors and x86 intrinsics, nested
// functions, __builtin_setjmp, -run, -S.
// -target js: JavaScript (anvil's AV_JS): compiled as for wasm32-wasi
// (the same headers, libraries and ABI; -c makes the same objects, and
// __ANVIL_JS__ is defined), linked by av_link into one ES module whose
// instantiate(imports) returns the exports (docs/js.md; js/wasi.js runs
// WASI programs). -g writes OUT.map, a source map of the C source. -S
// writes NAME.js: the file alone, its global functions exported, what it
// does not define imported from "env".
//
// -target llvm (x86-64 Linux; -target llvm-aarch64 for AArch64 Linux),
// or -emit-llvm with any of those targets, as clang spells it: LLVM IR
// through anvil's LLVM target (AV_LLVM, AV_LLVM_AARCH64). -S writes
// NAME.ll (file-scope asm as module asm); -c writes an object, or with
// -emit-llvm bitcode (NAME.bc), and linking builds the executable, all
// through $AVCC_LLVMCC (default clang; for AArch64 clang
// --target=aarch64-linux-gnu) at avcc's -O level (-c -emit-llvm: bitcode
// by it from the IR). -g gives the IR debug
// info (lines, functions, variables). Not on this target: vectors and x86
// intrinsics (vectors are aggregates), __builtin_setjmp, -run, -shared.
#define _POSIX_C_SOURCE 200809L   // clock_gettime (AVCC_TIME)
#define CPARSE_IMPLEMENTATION
#define CPARSE_HOSTED
#ifdef AVCC_CPARSE   // another cparse: cc -DAVCC_CPARSE='"path/cparse.h"'
#include AVCC_CPARSE
#else
#include "../../cparse/cparse.h"
#endif
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "../anvil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <dirent.h>

// ---------------------------------------------------------------- utility

static cp_unit *U;
static av_module *M;
static int optlevel;
static int timing;      // AVCC_TIME: phase times to stderr
static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}
static int cpufeat;     // av_cpu features: -march=, -mavx2 and the like
static int a64;         // -target aarch64: AArch64 code, freestanding static links
static int win;         // -target x86_64-windows-gnu: Windows (mingw-w64's headers and libraries)
static int wasm;        // -target wasm32-wasi: WebAssembly, WASI (wasi-libc's headers and libraries)
static int quietty;     // sty: no error for a type it lacks, but 2
static int cgen;        // -target c: C source (anvil's AV_C), for x86-64 Linux's headers and layout
static int cnolines;    // -fno-c-lines: no #line directives in it (-g: the C names the source)
static int jvm;         // -target jvm: the JVM (wasm is set too: the same ILP32 C ABI)
static int js;          // -target js: JavaScript (AV_JS), otherwise as wasm32-wasi
static int llvm;        // -target llvm, -emit-llvm: LLVM IR (anvil's AV_LLVM, AV_LLVM_AARCH64)
static char *partname;  // -part server|client: build that part of the program (docs/parts.md)
static char *manifest;  // -manifest file: its boundary functions, as JSON
static char const *wasiroot;   // its sysroot: --sysroot, AVCC_WASI_SYSROOT, /usr/share/wasi-sysroot
static int nobuiltin;   // -fno-builtin, -ffreestanding: memcpy and the like are only calls
static av_fn *F;
static cp_arena CA;     // for cparse's string helpers
#define AVCC_MAJOR "1"   // __AVCC__ and __AVCC_MINOR__, and --version
#define AVCC_MINOR "1"

static int nerrors, gdebug;
static char const *curfile;

static void *xalloc(size_t n)
{
    void *p = calloc(1, n ? n : 1);
    if (!p) { fprintf(stderr, "avcc: out of memory\n"); exit(1); }
    return p;
}

static char *xstrdup(char const *s, size_t n)
{
    char *r = xalloc(n + 1);
    memcpy(r, s, n);
    return r;
}

static char *fmt(char const *f, ...)
{
    va_list ap;
    va_start(ap, f);
    int n = vsnprintf(0, 0, f, ap);
    va_end(ap);
    char *s = xalloc((size_t)n + 1);
    va_start(ap, f);
    vsnprintf(s, (size_t)n + 1, f, ap);
    va_end(ap);
    return s;
}

static void error(cp_node *n, char const *f, ...)
{
    va_list ap;
    va_start(ap, f);
    if (n) {
        cp_loc l = cp_locof(U, n);
        fprintf(stderr, "%.*s:%d:%d: error: ", (int)l.file.len, l.file.data, l.line, l.col);
    } else {
        fprintf(stderr, "%s: error: ", curfile);
    }
    vfprintf(stderr, f, ap);
    fputc('\n', stderr);
    va_end(ap);
    nerrors++;
}

static int deps;                  // -MD 1, -MMD 2 (no system headers)
static char *depfile, *deptarget;
static int depphony;              // -MP
static int relocatable;           // -r: objects into one, by the system linker

static cp_str readstdin(void)
{
    size_t n = 0, cap = 1 << 16;
    char *b = malloc(cap);
    for (size_t r; b && (r = fread(b + n, 1, cap - n, stdin)) > 0;) {
        n += r;
        if (n == cap) b = realloc(b, cap *= 2);
    }
    return (cp_str){b, b ? (ptrdiff_t)n : 0};
}

static int contains(cp_str s, char const *p)
{
    size_t n = strlen(p);
    for (ptrdiff_t k = 0; k + (ptrdiff_t)n <= s.len; k++) if (!memcmp(s.data + k, p, n)) return 1;
    return 0;
}

static int startswith(cp_str s, char const *p)
{
    size_t n = strlen(p);
    return (size_t)s.len >= n && !memcmp(s.data, p, n);
}

static av_str avs(char const *s) { av_str r = {(char *)s, (ptrdiff_t)strlen(s)}; return r; }

// pointer-keyed hash map
typedef struct { void const *k; void *v; } MapE;
typedef struct { MapE *e; size_t cap, n; } Map;

static void **mapref(Map *m, void const *k, int add)
{
    if (add && (m->n + 1) * 2 > m->cap) {
        Map nm = {0, m->cap ? m->cap * 2 : 64, 0};
        nm.e = xalloc(nm.cap * sizeof(MapE));
        for (size_t i = 0; i < m->cap; i++) {
            if (m->e[i].k) *mapref(&nm, m->e[i].k, 1) = m->e[i].v;
        }
        free(m->e);
        *m = nm;
    }
    if (!m->cap) return 0;
    size_t h = ((uintptr_t)k * 0x9e3779b97f4a7c15ull) >> 7;
    for (size_t i = h & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) {
        if (m->e[i].k == k) return &m->e[i].v;
        if (!m->e[i].k) {
            if (!add) return 0;
            m->e[i].k = k;
            m->n++;
            return &m->e[i].v;
        }
    }
}

static void *mapget(Map *m, void const *k) { void **p = mapref(m, k, 0); return p ? *p : 0; }
static void mapput(Map *m, void const *k, void *v) { *mapref(m, k, 1) = v; }

static void mapclear(Map *m)
{
    free(m->e);
    m->e = 0;
    m->cap = m->n = 0;
}

// handles stored in maps
static void *hv(av_val v) { return (void *)(intptr_t)v.id; }
static av_val vh(void *p) { av_val v = {(int32_t)(intptr_t)p}; return v; }

// ---------------------------------------------------------------- types

static cp_type *ST(cp_type *t) { return t ? cp_strip(t) : 0; }

static int isint(cp_type *t)  { return cp_typeis(t, CP_IS_INTEGER) || cp_typeis(t, CP_IS_ENUM); }
static int isflt(cp_type *t)  { return cp_typeis(t, CP_IS_FLOATING); }
static int isptr(cp_type *t)  { return cp_typeis(t, CP_IS_POINTER); }
static int iscplx(cp_type *t)
{
    t = ST(t);
    return t && t->kind == CP_T_BUILTIN && (t->flags & CP_TF_COMPLEX);
}
static int isvec(cp_type *t) { t = ST(t); return t && t->kind == CP_T_VECTOR; }
// _BitInt wider than 128: an array of 64-bit limbs, by address
static int isbig(cp_type *t) { t = ST(t); return t && t->kind == CP_T_BITINT && t->len > 128; }
// _Complex, vector and big _BitInt values are handled like records: by address
static int isrec(cp_type *t)  { return cp_typeis(t, CP_IS_RECORD) || iscplx(t) || isvec(t) || isbig(t); }
// of those, the arithmetic ones: other types convert to them
static int isboxed(cp_type *t) { return iscplx(t) || isbig(t); }
static int isarr(cp_type *t)  { return cp_typeis(t, CP_IS_ARRAY); }
static int isfunc(cp_type *t) { return cp_typeis(t, CP_IS_FUNC); }
static int isvoid(cp_type *t) { return !t || cp_typeis(t, CP_IS_VOID); }
static int isbool(cp_type *t) { return cp_typeis(t, CP_IS_BOOL); }
static int isvla(cp_type *t)  { t = ST(t); return t && t->kind == CP_T_ARRAY && ((t->flags & CP_TF_VLA) || t->size < 0); }

static int isuns(cp_type *t)
{
    t = ST(t);
    if (!t) return 0;
    if (t->kind == CP_T_POINTER) return 1;
    if (t->kind == CP_T_ENUM) return t->base ? isuns(t->base) : 0;
    return cp_typeis(t, CP_IS_UNSIGNED) || cp_typeis(t, CP_IS_BOOL);
}


// scalar anvil type of a C type (arrays and functions decay to PTR)
static av_type sty(cp_type *t, cp_node *where)
{
    t = ST(t);
    if (!t) return AV_I32;
    switch (t->kind) {
    case CP_T_POINTER: case CP_T_ARRAY: case CP_T_FUNC: case CP_T_BLOCKPTR: return AV_PTR;
    case CP_T_VECTOR: return AV_PTR;   // by address, like records
    case CP_T_ENUM: return t->base ? sty(t->base, where) : AV_I32;
    case CP_T_BITINT:
        if (t->len <= 8) return isuns(t) ? AV_U8 : AV_I8;
        if (t->len <= 16) return isuns(t) ? AV_U16 : AV_I16;
        if (t->len <= 32) return AV_I32;
        if (t->len <= 64) return AV_I64;
        if (t->len <= 128) return AV_I128;
        return AV_PTR;   // by address
        break;
    case CP_T_BUILTIN:
        if (t->flags & CP_TF_COMPLEX) return AV_PTR;   // by address, like records
        switch (t->basic) {
        case CP_BT_VOID: return AV_VOID;
        case CP_BT_BOOL: case CP_BT_UCHAR: return AV_U8;
        case CP_BT_CHAR: return a64 ? AV_U8 : AV_I8;   // AArch64's char is unsigned
        case CP_BT_SCHAR: return AV_I8;
        case CP_BT_SHORT: return AV_I16;
        case CP_BT_USHORT: return AV_U16;
        case CP_BT_INT: case CP_BT_UINT: return AV_I32;
        case CP_BT_LONG: case CP_BT_ULONG: return t->size == 4 ? AV_I32 : AV_I64;   // (Windows: 4)
        case CP_BT_LLONG: case CP_BT_ULLONG: return AV_I64;
        case CP_BT_INT128: case CP_BT_UINT128: return AV_I128;
        case CP_BT_FLOAT: case CP_BT_FLOAT32: return AV_F32;
        case CP_BT_DOUBLE: case CP_BT_FLOAT64: case CP_BT_FLOAT32X: return AV_F64;
        case CP_BT_LDOUBLE: case CP_BT_FLOAT64X: return t->size == 8 ? AV_F64 : AV_F80;   // (wasm32: 8)
        case CP_BT_NULLPTR: return AV_PTR;
        }
        break;
    }
    if (quietty) {   // (externfn: a declaration only)
        quietty = 2;
        return AV_I64;
    }
    cp_str n = cp_typename(&CA, U, t);
    error(where, "type '%.*s' is not supported", (int)n.len, n.data);
    return AV_I64;
}

// the element type of a _Complex type
static av_type celem(cp_type *t)
{
    t = ST(t);
    switch (t->basic) {
    case CP_BT_FLOAT: case CP_BT_FLOAT32: return AV_F32;
    case CP_BT_DOUBLE: case CP_BT_FLOAT64: case CP_BT_FLOAT32X: return AV_F64;
    case CP_BT_LDOUBLE: case CP_BT_FLOAT64X: return t->size == ((t->flags & CP_TF_COMPLEX) ? 16 : 8) ? AV_F64 : AV_F80;
    case CP_BT_CHAR: return a64 ? AV_U8 : AV_I8;
    case CP_BT_SCHAR: return AV_I8;
    case CP_BT_UCHAR: case CP_BT_BOOL: return AV_U8;
    case CP_BT_SHORT: return AV_I16;
    case CP_BT_USHORT: return AV_U16;
    case CP_BT_INT: case CP_BT_UINT: return AV_I32;
    default: return AV_I64;
    }
}

static Map typemap;   // record/array cp_type -> av_type + 1

static av_type rect(cp_type *t, cp_node *where);

// An anvil aggregate laid out like the C one: fields at cparse's offsets,
// bit-field storage and gaps as byte arrays.
typedef struct { av_type *f; int n, cap; int64_t at; } FieldList;

static void addfield(FieldList *fl, av_type t)
{
    if (fl->n == fl->cap) fl->f = realloc(fl->f, sizeof(av_type) * (size_t)(fl->cap = fl->cap*2 + 8));
    fl->f[fl->n++] = t;
    fl->at += av_sizeof(M, t);
}

static void padto(FieldList *fl, int64_t off)
{
    if (off > fl->at) addfield(fl, av_array(M, AV_U8, off - fl->at));
}

static av_type mtype(cp_type *t, cp_node *where)
{
    t = ST(t);
    if (isrec(t) || isarr(t)) return rect(t, where);
    return sty(t, where);
}

static cp_field *member(cp_type *t, cp_str name);

// An anonymous struct or union member is a declaration without
// declarators; its offset is found through its first named field.
static cp_type *anonrec(cp_node *d)
{
    if (d->kind != CP_D_DECL || d->list || !d->type) return 0;
    cp_type *t = ST(d->type->sem ? d->type->sem : d->type);
    return t && isrec(t) ? t : 0;
}

static int anonoff(cp_type *outer, cp_type *anon, int64_t *off)
{
    cp_field *f;
    int32_t n = cp_fields(&CA, anon, &f);
    if (n <= 0) return 0;
    cp_field *g = member(outer, f[0].name);
    if (!g) return 0;
    *off = g->offset - f[0].offset;
    return 1;
}

static void recfields(FieldList *fl, cp_type *t, int64_t base, cp_node *where)
{
    for (cp_node *d = t->members; d; d = d->next) {
        cp_type *an = anonrec(d);
        if (an) {
            int64_t off;
            if (!anonoff(t, an, &off) || base + off < fl->at) continue;
            padto(fl, base + off);
            addfield(fl, rect(an, where));
            continue;
        }
        if (d->kind != CP_D_DECL) continue;
        for (cp_node *m = d->list; m; m = m->next) {
            if (m->kind != CP_D_DECLARATOR || !m->ty) continue;
            int64_t off = base + m->offset;
            if (m->bitwidth >= 0) {
                if (m->bitwidth == 0) continue;
                int64_t lo = base*8 + m->bitoffset, hi = lo + m->bitwidth;
                int64_t b0 = lo / 8, b1 = (hi + 7) / 8;
                if (b1 <= fl->at) continue;          // already covered
                if (b0 < fl->at) b0 = fl->at;
                padto(fl, b0);
                addfield(fl, av_array(M, AV_U8, b1 - b0));
                continue;
            }
            cp_type *mt = ST(m->ty);
            if (off < fl->at) {
                return;   // overlapping layout: give up, caller falls back
            }
            padto(fl, off);
            if (isarr(mt) && mt->size == 0) continue;   // flexible array
            addfield(fl, mtype(mt, where));
        }
    }
}

static av_type rect(cp_type *t, cp_node *where)
{
    t = ST(t);
    void *c = mapget(&typemap, t);
    if (c) return (av_type)(intptr_t)c - 1;
    av_type r;
    if (iscplx(t)) {
        r = av_complex(M, celem(t));
        mapput(&typemap, t, (void *)(intptr_t)(r + 1));
        return r;
    }
    if (isbig(t)) {
        av_type a = av_array(M, AV_I64, (t->len + 63) / 64);
        r = av_struct(M, 1, &a);
        mapput(&typemap, t, (void *)(intptr_t)(r + 1));
        return r;
    }
    if (t->kind == CP_T_STRUCT && t->name.len == 8 && !memcmp(t->name.data, "av_bytes", 8)
        && t->size == 2 * av_sizeof(M, AV_PTR)) {   // parts/parts.h's: bytes that cross parts
        r = av_partbytes(M);
        mapput(&typemap, t, (void *)(intptr_t)(r + 1));
        return r;
    }
    if (a64 && t->kind == CP_T_STRUCT && t->tok < 0 && t->name.len == 13 && !memcmp(t->name.data, "__va_list_tag", 13)) {
        // cparse's va_list is x86-64's (24 bytes); AArch64's is 32
        r = av_opaque(M, 32, 8);
        mapput(&typemap, t, (void *)(intptr_t)(r + 1));
        return r;
    }
    if (isvec(t)) {
        av_type et = sty(t->base, where);
        int64_t es = av_sizeof(M, et);
        r = av_vector(M, et, (int32_t)(es ? t->size / es : 0));
        mapput(&typemap, t, (void *)(intptr_t)(r + 1));
        return r;
    }
    if (t->kind == CP_T_ARRAY) {
        if (t->size < 0) {
            r = av_array(M, AV_U8, 0);   // a VLA: sized at run time
        } else {
            av_type e = mtype(t->base, where);
            int64_t es = av_sizeof(M, e);
            r = av_array(M, e, es ? t->size / es : 0);
        }
    } else if (t->kind == CP_T_UNION) {
        av_type f[512];
        int n = 0;
        for (cp_node *d = t->members; d; d = d->next) {
            if (d->kind != CP_D_DECL) continue;
            cp_type *an = anonrec(d);
            if (an && n < 512) f[n++] = rect(an, where);
            for (cp_node *m = d->list; m && n < 512; m = m->next) {
                if (m->kind != CP_D_DECLARATOR || !m->ty) continue;
                if (m->bitwidth >= 0) {
                    if (m->bitwidth) f[n++] = sty(m->ty, where);
                    continue;
                }
                cp_type *mt = ST(m->ty);
                if (isarr(mt) && mt->size == 0) continue;
                f[n++] = mtype(mt, where);
            }
        }
        r = av_union(M, n, f);
    } else if (t->kind == CP_T_STRUCT) {
        FieldList fl = {0};
        recfields(&fl, t, 0, where);
        r = av_struct(M, fl.n, fl.f);
        free(fl.f);
    } else {
        r = av_opaque(M, t->size > 0 ? t->size : 0, (int)(t->align > 0 ? t->align : 1));
    }
    int64_t size = t->size > 0 ? t->size : 0;
    int32_t align = (int32_t)(t->align > 0 ? t->align : 1);
    cp_type *et = t;
    while (et && et->kind == CP_T_ARRAY) et = ST(et->base);
    if (isvec(et) && align > 16 && et->align == align) align = 16;   // as gcc without AVX (and anvil's stack)
    if (av_sizeof(M, r) > size && t->kind != CP_T_ARRAY) {
        r = av_opaque(M, size, align);   // packed or odd layouts
    }
    if (av_alignof(M, r) < align) r = av_aligned(M, r, align);
    if (av_sizeof(M, r) < size) {
        av_type f[2] = {r, av_array(M, AV_U8, size - av_sizeof(M, r))};
        r = av_struct(M, 2, f);
        if (av_alignof(M, r) < align) r = av_aligned(M, r, align);
    }
    if (av_sizeof(M, r) != size) r = av_opaque(M, size, align);
    mapput(&typemap, t, (void *)(intptr_t)(r + 1));
    return r;
}

// value type: what an expression of type t yields after decay
static av_type vty(cp_type *t, cp_node *where)
{
    t = ST(t);
    if (isrec(t)) return AV_PTR;   // records are handled by address
    return sty(t, where);
}

static cp_type *ptarget(cp_type *t)
{
    t = ST(t);
    return t ? ST(cp_target(t)) : 0;
}

// ---------------------------------------------------------------- debug types

static Map dtmap;

static av_dtype dtype(cp_type *t);

// a record's debug type, its fields still to add (dtfields)
static av_dtype dtrecord(cp_type *t)
{
    cp_str name = cp_typename(&CA, U, t);   // "struct tag": the tag alone, none if anonymous
    for (int k = 0; k < 2; k++) {
        cp_str kw = k ? cp_cstr("union ") : cp_cstr("struct ");
        if (name.len >= kw.len && !memcmp(name.data, kw.data, (size_t)kw.len)) {
            name.data += kw.len;
            name.len -= kw.len;
        }
    }
    if (name.len && name.data[0] == '<') name.len = 0;
    av_dtype d = av_dt_record(M, (av_str){name.data, name.len}, t->kind == CP_T_UNION, t->size);
    mapput(&dtmap, t, (void *)(intptr_t)d);
    return d;
}

static void dtfields(cp_type *t, av_dtype d)
{
    cp_field *f;
    int32_t n = cp_fields(&CA, t, &f);
    for (int32_t i = 0; i < n; i++) {
        av_dtype ft = dtype(f[i].type);
        if (ft <= 0) continue;
        if (f[i].bitwidth >= 0) {
            av_dt_field(M, d, (av_str){f[i].name.data, f[i].name.len}, ft,
                        f[i].bitoffset / 8, (int32_t)(f[i].bitoffset % 8), f[i].bitwidth);
        } else {
            av_dt_field(M, d, (av_str){f[i].name.data, f[i].name.len}, ft, f[i].offset, 0, 0);
        }
    }
}

static av_dtype dtype(cp_type *t)
{
    t = ST(t);
    if (!t || isvoid(t)) return 0;
    void *c = mapget(&dtmap, t);
    if (c) return c == (void *)(intptr_t)-1 ? 0 : (av_dtype)(intptr_t)c;
    av_dtype d = 0;
    cp_str name = cp_typename(&CA, U, t);
    av_str nm = {name.data, name.len};
    switch (t->kind) {
    case CP_T_BUILTIN: case CP_T_ENUM: case CP_T_BITINT:
        if (t->kind == CP_T_BUILTIN && ((t->flags & CP_TF_COMPLEX)
                                       || t->basic == CP_BT_INT128 || t->basic == CP_BT_UINT128)) break;
        d = av_dt_scalar(M, nm, sty(t, 0));
        break;
    case CP_T_POINTER: {
        cp_type *b = ST(t->base);
        if (b && (b->kind == CP_T_STRUCT || b->kind == CP_T_UNION) && !mapget(&dtmap, b)) {
            // a pointer to a record: the record first, so a field of it that
            // is this pointer (struct N { P next; }, P a typedef) finds both
            av_dtype r = dtrecord(b);
            d = av_dt_pointer(M, r);
            mapput(&dtmap, t, (void *)(intptr_t)d);
            dtfields(b, r);
            return d;
        }
        mapput(&dtmap, t, (void *)(intptr_t)-1);   // a cycle through this pointer: no type
        d = av_dt_pointer(M, isfunc(t->base) ? 0 : dtype(t->base));
    } break;
    case CP_T_ARRAY: {
        av_dtype e = dtype(t->base);
        if (e) d = av_dt_array(M, e, t->len);
    } break;
    case CP_T_STRUCT: case CP_T_UNION:
        d = dtrecord(t);
        dtfields(t, d);
        break;
    }
    if (mapget(&dtmap, t) == (void *)(intptr_t)-1 && d) mapput(&dtmap, t, (void *)(intptr_t)d);
    else if (!mapget(&dtmap, t)) mapput(&dtmap, t, (void *)(intptr_t)d);
    return d == -1 ? 0 : d;
}

static void dtvalue(av_val v, cp_type *t)
{
    if (!gdebug) return;
    av_dtype d = dtype(t);
    if (d > 0) av_dt_value(F, v, d);
}

// ---------------------------------------------------------------- values

static int aflt(av_type t) { return t == AV_F32 || t == AV_F64 || t == AV_F80; }

static av_val I64(int64_t v) { return av_int(F, AV_I64, v); }
static av_val I32(int64_t v) { return av_int(F, AV_I32, v); }


typedef struct { av_type t; int uns; } MT;   // machine type and signedness

// _Complex: values are addresses of two elements, real then imaginary
static int64_t esize(av_type et) { return et == AV_F80 ? 16 : av_sizeof(M, et); }

static void cget(av_val p, av_type et, av_val *re, av_val *im)
{
    *re = av_load(F, et, p);
    *im = av_load(F, et, av_add(F, p, av_int(F, AV_I64, esize(et))));
}

static av_val cnew(cp_type *ct, av_val re, av_val im)
{
    av_type et = celem(ct);
    av_val p = av_local(F, rect(ct, 0));
    av_store(F, p, re);
    av_store(F, av_add(F, p, av_int(F, AV_I64, esize(et))), im);
    return p;
}

static MT mt(cp_type *t, cp_node *where);
static av_val mcvt(av_val v, MT from, MT to);
static av_val zero(av_type t);

// v, of type from, as the two parts of a complex value with elements et
static void cparts(av_val v, cp_type *from, av_type et, av_val *re, av_val *im)
{
    MT em = {et, 0};
    if (iscplx(from)) {
        av_type ft = celem(from);
        MT fm = {ft, 0};
        cget(v, ft, re, im);
        *re = mcvt(*re, fm, em);
        *im = mcvt(*im, fm, em);
    } else {
        *re = mcvt(v, mt(from, 0), em);
        *im = zero(et);
    }
}

// _BitInt(N): a value of t held in a wider machine type, wrapped to N bits
static av_val bitwrap(av_val v, cp_type *t)
{
    t = ST(t);
    if (!t || t->kind != CP_T_BITINT) return v;
    int n = (int)t->len;
    av_type vt = av_typeof(F, v);
    int w = vt == AV_I128 ? 128 : vt == AV_I64 || vt == AV_PTR ? 64 : 32;
    if (n >= w || n == 8 || n == 16 || n == 32 || n == 64) return v;
    av_type wt = w == 32 ? AV_I32 : vt;
    av_val x = av_typeof(F, v) == wt ? v : av_cast(F, wt, v);
    av_val sh = av_int(F, wt, w - n);
    x = av_shl(F, x, sh);
    x = cp_typeis(t, CP_IS_UNSIGNED) ? av_ushr(F, x, sh) : av_shr(F, x, sh);
    return wt == vt ? x : av_cast(F, vt, x);
}

static av_val cvt0(av_val v, cp_type *from, cp_type *to, cp_node *where);

// Convert value v of C type from to C type to.
static av_val cvt(av_val v, cp_type *from, cp_type *to, cp_node *where)
{
    av_val r = cvt0(v, from, to, where);
    if (ST(to) && ST(to)->kind == CP_T_BITINT && !isbool(to)) r = bitwrap(r, to);
    return r;
}

static av_val tobig(av_val v, cp_type *from, cp_type *to);
static av_val bigop(int op, av_val x, cp_type *xt, av_val y, cp_type *yt, cp_type *rt, cp_node *e);

static av_val cvt0(av_val v, cp_type *from, cp_type *to, cp_node *where)
{
    if (isbig(to) && !(isbig(from) && ST(from) == ST(to))) return tobig(v, from, to);
    if (isbig(from) && !isbig(to) && !isvoid(to)) {
        av_val lo = av_load(F, AV_I64, v);
        if (isbool(to)) {   // any limb set
            int64_t n = (ST(from)->len + 63) / 64;
            av_val any = lo;
            for (int64_t i = 1; i < n; i++) any = av_or(F, any, av_load(F, AV_I64, av_add(F, v, I64(8*i))));
            return av_cast(F, AV_U8, av_ne(F, any, I64(0)));
        }
        if (isflt(to)) return cp_typeis(from, CP_IS_UNSIGNED) ? av_ucast(F, vty(to, where), lo) : av_cast(F, vty(to, where), lo);
        return mcvt(lo, (MT){AV_I64, 0}, mt(to, where));
    }
    from = ST(from);
    to = ST(to);
    if (isvoid(to)) return v;
    if (iscplx(to) && !(iscplx(from) && celem(from) == celem(to))) {
        av_val re, im;
        cparts(v, from, celem(to), &re, &im);
        return cnew(to, re, im);
    }
    if (iscplx(from) && !iscplx(to)) {
        av_type ft = celem(from);
        av_val re, im;
        cget(v, ft, &re, &im);
        if (isbool(to)) {
            return av_cast(F, AV_U8, av_or(F, av_ne(F, re, zero(ft)), av_ne(F, im, zero(ft))));
        }
        MT fm = {ft, 0};
        return isrec(to) ? v : mcvt(re, fm, mt(to, where));
    }
    if (isvec(to) && from && !isrec(from) && !isarr(from) && !isfunc(from) && ST(from)->size == ST(to)->size) {
        av_val p = av_local(F, rect(to, where));   // a scalar's bits as a vector
        av_store(F, p, v);
        return p;
    }
    if (isvec(from) && !isrec(to) && !isvoid(to) && ST(from)->size == ST(to)->size) {
        return av_load(F, vty(to, where), v);   // a vector's bits as a scalar
    }
    if (isrec(to) || isrec(from)) return v;
    av_type ft = from ? vty(from, where) : av_typeof(F, v), tt = vty(to, where);   // no type: a builtin's value
    if (isbool(to) && !isbool(from)) {
        av_val z = isflt(from) ? av_float(F, ft, 0) : av_int(F, ft, 0);
        return av_cast(F, AV_U8, av_ne(F, v, z));
    }
    if (ft == tt) return v;
    if (aflt(ft) && aflt(tt)) return av_cast(F, tt, v);
    if (aflt(ft)) return isuns(to) ? av_ucast(F, tt, v) : av_cast(F, tt, v);
    return isuns(from) ? av_ucast(F, tt, v) : av_cast(F, tt, v);
}

// integer promotion of a C type (as anvil type and signedness)

static MT mt(cp_type *t, cp_node *where)
{
    MT r = {vty(t, where), isuns(t)};
    // an unsigned int bit-field narrower than int promotes to int (every
    // value fits), so it compares and divides signed
    if (r.uns && r.t == AV_I32 && where && where->kind == CP_E_MEMBER && where->ref
            && where->ref->bitwidth >= 0 && where->ref->bitwidth < 32) r.uns = 0;
    return r;
}

static MT promote(MT a)
{
    if (a.t == AV_I8 || a.t == AV_U8 || a.t == AV_I16 || a.t == AV_U16) {
        a.t = AV_I32;
        a.uns = 0;
    }
    return a;
}

static MT common(MT a, MT b)
{
    if (a.t == AV_F80 || b.t == AV_F80) return (MT){AV_F80, 0};
    if (a.t == AV_F64 || b.t == AV_F64) return (MT){AV_F64, 0};
    if (a.t == AV_F32 || b.t == AV_F32) return (MT){AV_F32, 0};
    a = promote(a);
    b = promote(b);
    if (a.t == AV_PTR || b.t == AV_PTR) return (MT){AV_PTR, 1};
    if (a.t == AV_I128 || b.t == AV_I128) {
        return (MT){AV_I128, (a.t == AV_I128 && a.uns) || (b.t == AV_I128 && b.uns)};
    }
    if (a.t == b.t) return (MT){a.t, a.uns | b.uns};
    return a.t == AV_I64 ? a : b;
}

static av_val mcvt(av_val v, MT from, MT to)
{
    if (from.t == to.t) return v;
    if (aflt(from.t) && aflt(to.t)) return av_cast(F, to.t, v);
    if (aflt(from.t)) return to.uns ? av_ucast(F, to.t, v) : av_cast(F, to.t, v);
    return from.uns ? av_ucast(F, to.t, v) : av_cast(F, to.t, v);
}

// ---------------------------------------------------------------- function state

typedef struct { int mem; av_val v; } Local;   // mem: v is the address
static Map locals;       // cp_sym -> Local
static Map labels;       // label/case statement node -> av_label id
static Map vlasz;        // VLA semantic type (its length expression, which copies share) -> I64 variable with its size
static void *vlakey(cp_type *t) { return t->expr ? (void *)t->expr : (void *)t; }
static Map gnames;       // cp_sym -> link name
static Map addrlabels;   // label statement -> index for computed goto
static Map asmmem;       // variables named by asm memory operands
static av_label brklbl, contlbl;

// GNU C nested functions. A function whose variables nested functions
// use keeps those variables in one stack block, its environment; a
// nested function gets its parent's environment as the static chain
// (anvil's av_chain, r10 as with gcc). Slot 0 of an environment holds
// the function's own chain, so deeper functions can walk up. Taking a
// nested function's address makes a trampoline (__avcc_tramp, emitted
// into every module that needs it) when the parent starts.
typedef struct Env Env;
struct Env {
    cp_sym *fn;
    Env    *parent;
    Map     off;       // variable or nested function (trampoline) -> offset + 1
    Map     live;      // variables the parent really keeps there
    int64_t size;
    int     ntramp;
    cp_sym *tramps[64];
};
static Map envs;               // function -> its Env
static Env *curenv;            // of the function being compiled, or 0
static av_val envp, chainv;    // its environment block; its static chain
static cp_sym *curfnsym;
static cp_node **nestq;        // nested definitions met in the body
static int nnest, cnest;
static int usetramp;           // the module needs __avcc_tramp
static av_val trampkeep;       // where the first trampoline's address is kept
static av_val gotovar;     // computed goto: the target's number
static av_label gotolbl;   // and the one block that dispatches on it
static av_val vlasp[256];          // stack saves of blocks holding VLAs
static int nvlasp, brkh, conth;   // and the depth a break/continue returns to
// cleanup attributes: calls owed when their block is left
// blk: the statement whose end runs it (a block, a for with declarations, a __try)
typedef struct { av_val fn, addr; cp_node *blk, *fin; } Cleanup;   // fin: a __finally block
static Cleanup cln[512];
static cp_node *curblk;   // the innermost block or for statement being compiled
// VLAs allocated so far in the blocks being compiled, with the stack before
// each: a goto to a label they do not reach gives their space back
typedef struct { cp_node *blk; int32_t tok; av_val sp; } Vla;
static Vla vlas[256];
static int nvlas;
static int ncln, brkc, contc;
static av_label leavelbl;   // __leave: the end of the __try block
static int leavec;

static void stmt(cp_node *s);

static int encloses(cp_node *b, cp_node *n)
{
    for (; n; n = n->parent) {
        if (n == b) return 1;
    }
    return 0;
}

static void runcleanups(int downto)
{
    for (int i = ncln - 1; i >= downto; i--) {
        if (cln[i].fin) {   // compiled at every exit (its own cleanups: none of ours)
            int keep = ncln;
            ncln = i;
            stmt(cln[i].fin);
            ncln = keep;
        } else {
            av_call(F, cln[i].fn, AV_VOID, 1, &cln[i].addr);
        }
    }
}
static int returns_twice, nanon;
static int gpustage(cp_sym *s);
static int simderr;   // the unit used a SIMD intrinsic (reported once)
static int builtin_setjmp;   // the function calls __builtin_setjmp: never inlined
static cp_type *fnret;
static cp_node *curfn;

static void stmt(cp_node *s);
static av_val rval(cp_node *e);
static av_val addr(cp_node *e);
static void discard(cp_node *e);
static void initlocal(av_val base, cp_type *t, cp_node *init);
static char const *staticobj(cp_type *t, cp_node *init, int flags, char const *name);
static int64_t forcealign;   // an aligned attribute on the variable

static av_label lbl(cp_node *n)
{
    void *p = mapget(&labels, n);
    if (p) { av_label l = {(int32_t)(intptr_t)p}; return l; }
    av_label l = av_newlabel(F);
    mapput(&labels, n, (void *)(intptr_t)l.id);
    return l;
}

// a fresh label placed now: code after a jump becomes reachable again
static void deadend(void) { av_place(F, av_newlabel(F)); }

static int gpuloc;   // the unit has GPU functions: lines for their errors, even without -g

static void loc(cp_node *n)
{
    // lines for anvil's errors: GPU functions (their errors name the
    // line) and -part, even without -g (no debug info then)
    if (!(gdebug || gpuloc || partname) || !n) return;
    cp_loc l = cp_locof(U, n);
    if (!l.line) return;
    av_srcfile(M, (av_str){l.file.data, l.file.len});
    av_loc(F, l.line, l.col);
}

// runtime byte size of a type
static av_val sizeval(cp_type *t, cp_node *where)
{
    t = ST(t);
    if (isvla(t)) {
        void *p = mapget(&vlasz, vlakey(t));
        if (p) return vh(p);
        // an array of VLAs whose length is known
        if (t->len >= 0 && t->base) return av_mul(F, I64(t->len), sizeval(t->base, where));
        error(where, "size of variable length array not available here");
        return I64(1);
    }
    return I64(t && t->size > 0 ? t->size : (isvoid(t) || isfunc(t)) ? 1 : 0);
}

// evaluate the sizes of variable length arrays in a syntactic type
static void evalvla(cp_type *syn)
{
    for (; syn; syn = syn->base) {
        if (syn->kind == CP_T_ARRAY) {
            evalvla(syn->base);
            cp_type *sem = ST(syn->sem);
            if (syn->expr && sem && isvla(sem) && !mapget(&vlasz, vlakey(sem))) {
                av_val n0 = rval(syn->expr);
                av_val n = isuns(syn->expr->ty) ? av_ucast(F, AV_I64, n0) : av_cast(F, AV_I64, n0);
                av_val sz = av_var(F, AV_I64);
                av_set(F, sz, av_mul(F, n, sizeval(sem->base, syn->expr)));
                mapput(&vlasz, vlakey(sem), hv(sz));
            }
            return;
        }
        if (syn->kind != CP_T_POINTER && syn->kind != CP_T_FUNC) return;
    }
}


static char const *linkname(cp_sym *s)
{
    char const *n = mapget(&gnames, s);
    if (n) return n;
    if (wasm && !jvm && s->kind == CP_SYM_FUNC && !s->depth && s->name.len == 4 && !memcmp(s->name.data, "main", 4)) {
        // as clang names it: wasi-libc's _start calls __main_void, which
        // gets the arguments for __main_argc_argv
        cp_type *ft = ST(s->ty);
        return ft && ft->kind == CP_T_FUNC && ft->nargs ? "__main_argc_argv" : "__main_void";
    }
    // __builtin_X calls X, but anvil's own builtins (wasm32's memory.size
    // and memory.grow) keep their names
    if (startswith(s->name, "__builtin_") && !startswith(s->name, "__builtin_wasm_")) return xstrdup(s->name.data + 10, (size_t)s->name.len - 10);
    return xstrdup(s->name.data, (size_t)s->name.len);
}


// ---------------------------------------------------------------- attributes

// an attribute of entity s from any of its declarations (on a declarator
// or on its declaration's specifiers)
static cp_attr *symattr(cp_sym *s, char const *name)
{
    for (cp_symref *r = s ? s->decls : 0; r; r = r->next) {
        cp_node *n = r->node;
        cp_attr *a = n ? cp_findattr(U, n->attrs, name) : 0;
        if (a) return a;
        // after a '*' of the declarator, as in char *__attribute__((cleanup(f))) s
        for (cp_type *t = n ? n->type : 0; t && (t->kind == CP_T_POINTER || t->kind == CP_T_BLOCKPTR) && !a; t = t->base) {
            a = cp_findattr(U, t->attrs, name);
        }
        if (a) return a;
        cp_node *d = n ? cp_ancestor(n, CP_D_DECL) : 0;
        if (!d && n) d = cp_ancestor(n, CP_D_FUNC);
        a = d ? cp_findattr(U, d->attrs, name) : 0;
        if (a) return a;
    }
    return 0;
}

// a function whose calls are rare: cold or noreturn (abort, exit, assert)
static int coldfn(cp_sym *s)
{
    static char const *const names[] = {"abort", "exit", "_exit", "_Exit", "quick_exit", "__assert_fail",
        "__assert_perror_fail", "__stack_chk_fail", "longjmp", "siglongjmp", "_longjmp", "err", "errx",
        "verr", "verrx", "__builtin_trap", 0};
    if (!s || s->kind != CP_SYM_FUNC) return 0;
    for (int i = 0; names[i]; i++) {
        if ((size_t)s->name.len == strlen(names[i]) && !memcmp(s->name.data, names[i], (size_t)s->name.len)) return 1;
    }
    if (symattr(s, "cold") || symattr(s, "noreturn") || symattr(s, "__noreturn__") || symattr(s, "__cold__")) return 1;
    for (cp_symref *r = s->decls; r; r = r->next) {
        cp_node *d = r->node ? cp_ancestor(r->node, CP_D_DECL) : 0;
        if (!d && r->node) d = cp_ancestor(r->node, CP_D_FUNC);
        if (d && (d->flags & CP_SC_NORETURN)) return 1;
    }
    return 0;
}

// what __builtin_expect says of a condition: 0 or 1, or -1 nothing
static int expectof(cp_node *e)
{
    if (!e) return -1;
    if (e->kind == CP_E_UNARY && e->op == CP_NOT) {
        int x = expectof(e->a);
        return x < 0 ? -1 : !x;
    }
    if (e->kind != CP_E_CALL || !e->a || e->a->kind != CP_E_IDENT) return -1;
    cp_str n = e->a->text;
    if (!(n.len == 16 && !memcmp(n.data, "__builtin_expect", 16))) return -1;
    cp_node *k = e->list ? e->list->next : 0;
    int64_t v;
    if (!k || !k->isconst || !cp_constint(k, &v)) return -1;
    return v != 0;
}

// the first string, number or identifier in an attribute's arguments
static char *attrstr(cp_attr *a)
{
    for (int32_t i = a->beg; i < a->end && i < U->ntoks; i++) {
        cp_str t = U->toks[i].text;
        if (t.len >= 2 && t.data[0] == '"') return xstrdup(t.data + 1, (size_t)t.len - 2);
    }
    return 0;
}

static int64_t attrint(cp_attr *a, int64_t dflt)
{
    for (int32_t i = a->beg; i < a->end && i < U->ntoks; i++) {
        cp_str t = U->toks[i].text;
        if (t.len && t.data[0] >= '0' && t.data[0] <= '9') return strtoll(xstrdup(t.data, (size_t)t.len), 0, 0);
    }
    return dflt;
}

static cp_str attrident(cp_attr *a)
{
    // the identifier after the first "(" that follows a name token
    int32_t i = a->beg;
    while (i < a->end && i < U->ntoks) {
        cp_str t = U->toks[i].text;
        int isname = t.len && (t.data[0] == '_' || ((t.data[0] | 32) >= 'a' && (t.data[0] | 32) <= 'z'));
        if (isname && i + 2 < U->ntoks && U->toks[i + 1].text.len == 1 && U->toks[i + 1].text.data[0] == '('
                && !(t.len == 13 && !memcmp(t.data, "__attribute__", 13))) {
            cp_str r = U->toks[i + 2].text;
            if (r.len && (r.data[0] == '_' || ((r.data[0] | 32) >= 'a' && (r.data[0] | 32) <= 'z'))) return r;
        }
        i++;
    }
    cp_str none = {0, 0};
    return none;
}

// a file-scope function by name
static cp_sym *findfunc(cp_str name)
{
    for (cp_sym *s = U->syms; s && name.len; s = s->next) {
        if (s->kind == CP_SYM_FUNC && s->name.len == name.len && !memcmp(s->name.data, name.data, (size_t)name.len)) {
            return s;
        }
    }
    return 0;
}

// flags and placement from a global's or function's attributes
static int symattrflags(cp_sym *s, int fl)
{
    if (symattr(s, "weak") || symattr(s, "weakref")) fl |= AV_WEAK;
    return fl;
}


// ---------------------------------------------------------------- lvalues

static int isatomicq(cp_type *t);
static av_val upaddr(cp_sym *v);
typedef struct Block Block;
struct Block {
    cp_node *lit;         // the CP_E_BLOCK
    cp_sym  *owner;       // the function it appears in
    char const *name;     // its invoke function
    cp_sym **vars; int64_t *offs; int *byref; int nvars;
    int64_t size;
};
static Block *curblock;
static av_val blocklit(cp_node *e);
static Map blockcap;
static av_val blockself;
static av_val nestaddr(cp_sym *fn);
static av_val envof(cp_sym *fn);
static void envexit(void);

enum { LV_VAR, LV_MEM, LV_BIT };
typedef struct { int k; av_val p; cp_type *t; int64_t boff; int bw; int cls; } LV;

static av_val lvload(LV lv, cp_node *where)
{
    if (lv.k == LV_VAR) return lv.p;
    if (lv.k == LV_MEM && isvoid(lv.t)) return AV_NONE;   // *(void *)p: nothing to read
    av_type t = sty(lv.t, where);
    if (lv.k == LV_MEM) {
        if (isrec(lv.t) || isarr(lv.t)) return lv.p;
        if (isatomicq(lv.t) && av_sizeof(M, t) <= 8 && t != AV_F80) return av_aload(F, t, lv.p);
        // after a setjmp returns again, memory must hold the latest values (as gcc gives)
        return cp_typeis(lv.t, CP_IS_VOLATILE) || returns_twice ? av_vload(F, t, lv.p) : av_loadc(F, t, lv.p, lv.cls);
    }
    // bit-field: load the bytes covering it, shift and mask in 64 bits
    int64_t b0 = lv.boff / 8, sh = lv.boff % 8;
    if (sh + lv.bw > 64) {   // packed: spans nine bytes
        av_val p = av_add(F, lv.p, I64(b0));
        av_val lo = av_load(F, AV_I64, p);
        av_val hi = av_ucast(F, AV_I64, av_load(F, AV_U8, av_add(F, p, I64(8))));
        av_val x = av_or(F, av_ushr(F, lo, I64(sh)), av_shl(F, hi, I64(64 - sh)));
        x = av_shl(F, x, I64(64 - lv.bw));
        x = isuns(lv.t) ? av_ushr(F, x, I64(64 - lv.bw)) : av_shr(F, x, I64(64 - lv.bw));
        return av_cast(F, t, x);
    }
    int u = sh + lv.bw <= 8 ? 1 : sh + lv.bw <= 16 ? 2 : sh + lv.bw <= 32 ? 4 : 8;
    av_type ut = u == 1 ? AV_U8 : u == 2 ? AV_U16 : u == 4 ? AV_I32 : AV_I64;
    av_val p = av_add(F, lv.p, I64(b0));
    av_val x = av_ucast(F, AV_I64, av_load(F, ut, p));
    x = av_shl(F, x, I64(64 - sh - lv.bw));
    x = isuns(lv.t) || isbool(lv.t) ? av_ushr(F, x, I64(64 - lv.bw)) : av_shr(F, x, I64(64 - lv.bw));
    return av_cast(F, t, x);
}

static void lvstore(LV lv, av_val v, cp_node *where)
{
    if (lv.k == LV_VAR) {
        av_set(F, lv.p, v);
        return;
    }
    if (lv.k == LV_MEM) {
        if (isrec(lv.t)) av_copy(F, rect(lv.t, where), lv.p, v);
        else if (isatomicq(lv.t) && av_sizeof(M, av_typeof(F, v)) <= 8 && av_typeof(F, v) != AV_F80
                 && (isint(lv.t) || isptr(lv.t))) av_astore(F, lv.p, v);
        else if (isatomicq(lv.t) && (av_typeof(F, v) == AV_F32 || av_typeof(F, v) == AV_F64)) {
            av_astore(F, lv.p, av_bitcast(F, av_typeof(F, v) == AV_F32 ? AV_I32 : AV_I64, v));
        }
        else if (cp_typeis(lv.t, CP_IS_VOLATILE) || returns_twice) av_vstore(F, lv.p, v);
        else av_storec(F, lv.p, v, lv.cls);
        return;
    }
    int64_t b0 = lv.boff / 8, sh = lv.boff % 8;
    if (sh + lv.bw > 64) {   // packed: spans nine bytes
        av_val p = av_add(F, lv.p, I64(b0));
        av_val y = av_ucast(F, AV_I64, v);
        uint64_t lomask = ~0ull << sh, himask = (1ull << (sh + lv.bw - 64)) - 1;
        av_val lo = av_load(F, AV_I64, p);
        lo = av_or(F, av_and(F, lo, I64((int64_t)~lomask)), av_shl(F, y, I64(sh)));
        av_store(F, p, lo);
        av_val hp = av_add(F, p, I64(8));
        av_val hi = av_ucast(F, AV_I64, av_load(F, AV_U8, hp));
        hi = av_or(F, av_and(F, hi, I64((int64_t)~himask)),
                   av_and(F, av_ushr(F, y, I64(64 - sh)), I64((int64_t)himask)));
        av_store(F, hp, av_cast(F, AV_U8, hi));
        return;
    }
    int u = sh + lv.bw <= 8 ? 1 : sh + lv.bw <= 16 ? 2 : sh + lv.bw <= 32 ? 4 : 8;
    av_type ut = u == 1 ? AV_U8 : u == 2 ? AV_U16 : u == 4 ? AV_I32 : AV_I64;
    av_val p = av_add(F, lv.p, I64(b0));
    uint64_t mask = (lv.bw == 64 ? ~0ull : ((1ull << lv.bw) - 1)) << sh;
    av_val x = av_ucast(F, AV_I64, av_load(F, ut, p));
    av_val y = av_ucast(F, AV_I64, v);
    y = av_and(F, av_shl(F, y, I64(sh)), I64((int64_t)mask));
    x = av_or(F, av_and(F, x, I64((int64_t)~mask)), y);
    av_store(F, p, av_cast(F, ut, x));
}

static Local *local(cp_sym *s) { return mapget(&locals, s); }

// a named member of record t (anonymous members flattened), cached
typedef struct { cp_field *f; int32_t n; } Fields;
static Map fieldmap;

static cp_field *member(cp_type *t, cp_str name)
{
    t = ST(t);
    Fields *fs = mapget(&fieldmap, t);
    if (!fs) {
        fs = xalloc(sizeof(*fs));
        fs->n = cp_fields(&CA, t, &fs->f);
        mapput(&fieldmap, t, fs);
    }
    for (int32_t i = 0; i < fs->n; i++) {
        cp_field *f = &fs->f[i];
        if (f->name.len == name.len && !memcmp(f->name.data, name.data, (size_t)name.len)) return f;
    }
    return 0;
}

// C's effective-type rule as anvil alias classes, at -O2 unless
// -fno-strict-aliasing: integer types by rank (signed and unsigned
// alike, enums as their type), each floating type, all pointers as one.
// Character types, records, unions, vectors and whatever is reached
// through a union member may alias anything (class 0).
static int strictalias = 1;
static int aliascls(cp_node *e)
{
    if (optlevel < 2 || !strictalias || !e) return 0;
    for (cp_node *x = e; x; ) {
        if (x->kind == CP_E_MEMBER) {
            cp_type *rt = ST(x->op == CP_ARROW ? ptarget(x->a->ty) : x->a->ty);
            if (!rt || rt->kind == CP_T_UNION) return 0;
            x = x->op == CP_ARROW ? 0 : x->a;
        } else if (x->kind == CP_E_INDEX && isarr(x->a->ty)) {
            x = x->a;
        } else if (x->kind == CP_E_INDEX && isarr(x->b->ty)) {
            x = x->b;
        } else {
            break;
        }
    }
    cp_type *t = ST(e->ty);
    if (t && t->kind == CP_T_ENUM) t = t->base ? ST(t->base) : 0;
    if (!t) return 0;
    if (t->kind == CP_T_POINTER) return 20;
    if (t->kind != CP_T_BUILTIN || (t->quals & CP_Q_ATOMIC)) return 0;
    switch (t->basic) {
    case CP_BT_BOOL:   return 1;
    case CP_BT_SHORT:  case CP_BT_USHORT: return 2;
    case CP_BT_INT:    case CP_BT_UINT:   return 3;
    case CP_BT_LONG:   case CP_BT_ULONG:  return 4;
    case CP_BT_LLONG:  case CP_BT_ULLONG: return 5;
    case CP_BT_INT128: case CP_BT_UINT128: return 6;
    case CP_BT_FLOAT:  return 7;
    case CP_BT_DOUBLE: return 8;
    case CP_BT_LDOUBLE: return 9;
    }
    return 0;
}

static LV lval0(cp_node *e);

static LV lval(cp_node *e)
{
    LV lv = lval0(e);
    if (lv.k == LV_MEM) lv.cls = aliascls(e);
    return lv;
}

static LV lval0(cp_node *e)
{
    LV lv = {LV_MEM, AV_NONE, e->ty, 0, 0, 0};
    if (e->kind == CP_E_UNARY && (e->op == CP_K_REAL || e->op == CP_K_IMAG) && iscplx(e->a->ty)) {
        av_val p = addr(e->a);
        lv.p = e->op == CP_K_REAL ? p : av_add(F, p, I64(esize(celem(e->a->ty))));
        return lv;
    }
    switch (e->kind) {
    case CP_E_IDENT: {
        cp_sym *s = e->ref ? e->ref->sym : e->sym;
        Local *l = s ? local(s) : 0;
        if (l) {
            lv.k = l->mem ? LV_MEM : LV_VAR;
            lv.p = l->v;
            return lv;
        }
        if (!s) {
            error(e, "undeclared identifier '%.*s'", (int)e->text.len, e->text.data);
            lv.k = LV_VAR;
            lv.p = av_var(F, vty(e->ty, e));
            return lv;
        }
        if (curblock && mapget(&blockcap, s)) {   // captured by the block being compiled
            int i = (int)(intptr_t)mapget(&blockcap, s) - 1;
            av_val at = av_add(F, blockself, I64(curblock->offs[i]));
            lv.p = curblock->byref[i] ? av_load(F, AV_PTR, at) : at;
            return lv;
        }
        if (s->func && s->kind == CP_SYM_FUNC) {   // a nested function
            lv.p = nestaddr(s);
            return lv;
        }
        if (s->func && !mapget(&gnames, s)) {   // a variable of an enclosing function
            av_val a = upaddr(s);
            if (a.id) {
                lv.p = a;
                return lv;
            }
        }
        if ((s->flags & CP_YF_THREADDUR) && !(s->flags & CP_YF_DEFINED)) {   // extern _Thread_local
            av_symflags(M, avs(linkname(s)), AV_TLS | (symattr(s, "weak") ? AV_WEAK : 0));
        }
        lv.p = av_sym(F, avs(linkname(s)));
        return lv;
    }
    case CP_E_INDEX: {
        cp_node *a = e->a, *b = e->b;
        if (isvec(a->ty) || isvec(b->ty)) {   // a vector's lane
            if (!isvec(a->ty)) { cp_node *t = a; a = b; b = t; }
            av_val base = addr(a);
            int64_t k, es = ST(ST(a->ty)->base)->size;
            if (b->isconst == 1 && cp_constint(b, &k)) {   // a constant lane: a constant offset
                lv.p = av_add(F, base, I64(k * es));
                return lv;
            }
            av_val i = isuns(b->ty) ? av_ucast(F, AV_I64, rval(b)) : av_cast(F, AV_I64, rval(b));
            lv.p = av_add(F, base, av_mul(F, i, I64(es)));
            return lv;
        }
        if (!isptr(a->ty) && !isarr(a->ty)) { cp_node *t = a; a = b; b = t; }
        av_val base = rval(a);
        av_val i = rval(b);
        i = isuns(b->ty) ? av_ucast(F, AV_I64, i) : av_cast(F, AV_I64, i);
        av_val es = sizeval(ptarget(a->ty), e);
        lv.p = av_add(F, base, av_mul(F, i, es));
        return lv;
    }
    case CP_E_MEMBER: {
        av_val base;
        cp_type *rt;
        if (e->op == CP_ARROW) {
            base = rval(e->a);
            rt = ptarget(e->a->ty);
        } else {
            base = addr(e->a);
            rt = ST(e->a->ty);
        }
        cp_field *f = member(rt, e->text);
        int64_t off = f ? f->offset : 0;
        if (!f) error(e, "no member '%.*s'", (int)e->text.len, e->text.data);
        if (f && f->bitwidth >= 0) {
            lv.k = LV_BIT;
            lv.p = base;
            lv.boff = f->bitoffset;
            lv.bw = f->bitwidth;
            return lv;
        }
        lv.p = off ? av_add(F, base, I64(off)) : base;
        return lv;
    }
    case CP_E_UNARY:
        if (e->op == CP_STAR) {
            lv.p = rval(e->a);
            return lv;
        }
        if (e->op == CP_K_EXTENSION) return lval(e->a);
        break;
    case CP_E_COMPOUND: case CP_E_STRING: case CP_E_CALL: case CP_E_STMTEXPR:
    case CP_E_COND: case CP_E_ASSIGN: case CP_E_COMMA: case CP_E_CAST:
        lv.p = addr(e);
        return lv;
    case CP_E_GENERIC:
        if (e->ref) return lval(e->ref->a);
        break;
    }
    error(e, "not an lvalue");
    lv.k = LV_VAR;
    lv.p = av_var(F, AV_I64);
    return lv;
}

// address of an object: lvalues, records and arrays, string literals
static av_val addr(cp_node *e)
{
    cp_type *t = ST(e->ty);
    switch (e->kind) {
    case CP_E_STRING: {
        char const *n = staticobj(t, e, AV_STATIC | AV_RDONLY, 0);
        return av_sym(F, avs(n));
    }
    case CP_E_COMPOUND: {
        if (!F) break;
        av_val p = av_local(F, rect(t, e));
        if (isrec(t) || isarr(t)) initlocal(p, t, e->a);
        else initlocal(p, t, e->a);
        return p;
    }
    case CP_E_CALL: case CP_E_STMTEXPR: case CP_E_COND: case CP_E_ASSIGN: case CP_E_COMMA:
    case CP_E_CAST: {
        if (isrec(t)) return rval(e);
        // a scalar rvalue whose address is needed: spill it
        av_val v = rval(e);
        av_val p = av_local(F, sty(t, e));
        av_store(F, p, v);
        return p;
    }
    case CP_E_IDENT: {
        cp_sym *s = e->ref ? e->ref->sym : 0;
        if (s && s->kind == CP_SYM_FUNC) return s->func ? nestaddr(s) : av_sym(F, avs(linkname(s)));
        if (!s && (startswith(e->text, "__func__") || startswith(e->text, "__FUNCTION__")
                   || startswith(e->text, "__PRETTY_FUNCTION__"))) {
            cp_sym *fs = curfn->list->sym;
            char const *n = fmt(".Lfn%d", nanon++);
            av_data *d = av_global(M, avs(n), AV_STATIC | AV_RDONLY);
            av_dalign(d, 1);
            av_dbytes(d, fs->name.data, fs->name.len);
            av_dint(d, AV_I8, 0);
            return av_sym(F, avs(n));
        }
        break;
    }
    case CP_E_UNARY:
        if (e->op == CP_STAR && isfunc(t)) return rval(e->a);
        break;
    }
    LV lv = lval(e);
    if (lv.k == LV_VAR) {
        error(e, "internal: address of a register variable");
        return av_local(F, AV_I64);
    }
    if (lv.k == LV_BIT) error(e, "address of a bit-field");
    return lv.p;
}

// ---------------------------------------------------------------- expressions

static int isptrlike(cp_type *t) { t = ST(t); return isptr(t) || isarr(t) || isfunc(t); }

static av_val zero(av_type t) { return aflt(t) ? av_float(F, t, 0) : av_int(F, t, 0); }

// value as a branch condition (nonzero test)
static av_val truth(av_val v, cp_type *t, cp_node *where)
{
    if (iscplx(t)) {
        av_type et = celem(t);
        av_val re, im;
        cget(v, et, &re, &im);
        return av_or(F, av_ne(F, re, zero(et)), av_ne(F, im, zero(et)));
    }
    if (isbig(t)) {
        av_val any = I64(0);
        for (int64_t i = 0; i < (ST(t)->len + 63) / 64; i++) any = av_or(F, any, av_load(F, AV_I64, av_add(F, v, I64(8*i))));
        return av_ne(F, any, I64(0));
    }
    av_type at = vty(t, where);
    if (aflt(at)) return av_ne(F, v, zero(at));
    return v;
}

static void cond(cp_node *e, av_label t, av_label f);

static av_val boolval(cp_node *e)
{
    av_label t = av_newlabel(F), f = av_newlabel(F), done = av_newlabel(F);
    av_val r = av_var(F, AV_I32);
    cond(e, t, f);
    av_place(F, t);
    av_set(F, r, I32(1));
    av_jmp(F, done);
    av_place(F, f);
    av_set(F, r, I32(0));
    av_place(F, done);
    return r;
}

// whether e uses the address of a weak symbol (cparse folds it as nonzero)
static int hasweak(cp_node *e, int depth)
{
    if (!e || depth > 8) return 0;
    if (e->kind == CP_E_IDENT && e->ref && e->ref->sym) {
        cp_sym *s = e->ref->sym;
        return !(s->flags & CP_YF_DEFINED) && symattr(s, "weak") != 0;
    }
    return hasweak(e->a, depth + 1) || hasweak(e->b, depth + 1) || hasweak(e->c, depth + 1);
}

static int32_t labelwalk(void *ctx, cp_node *n, cp_node *parent)
{
    (void)parent;
    if (n->kind == CP_S_LABEL || n->kind == CP_S_CASE || n->kind == CP_S_DEFAULT) *(int *)ctx = 1;
    return !*(int *)ctx;
}

// whether a statement holds labels (cases too) that code outside may reach
static int haslabel(cp_node *s)
{
    int found = 0;
    if (s) cp_walk(s, labelwalk, &found);
    return found;
}

static void cond(cp_node *e, av_label t, av_label f)
{
    if (e->isconst == 1 && !hasweak(e, 0)) {
        av_jmp(F, e->cval ? t : f);
        deadend();
        return;
    }
    if (e->kind == CP_E_BINARY && (e->op == CP_ANDAND || e->op == CP_OROR)) {
        av_label mid = av_newlabel(F);
        if (e->op == CP_ANDAND) cond(e->a, mid, f);
        else cond(e->a, t, mid);
        av_place(F, mid);
        cond(e->b, t, f);
        return;
    }
    if (e->kind == CP_E_UNARY && e->op == CP_NOT) {
        cond(e->a, f, t);
        return;
    }
    av_val v = truth(rval(e), e->ty, e);
    av_br(F, v, t, f);
    deadend();
}

static int cmpop(int op, int uns)
{
    switch (op) {
    case CP_EQ: return AV_EQ;
    case CP_NE: return AV_NE;
    case CP_LT: return uns ? AV_ULT : AV_LT;
    case CP_LE: return uns ? AV_ULE : AV_LE;
    case CP_GT: return uns ? AV_UGT : AV_GT;
    default:    return uns ? AV_UGE : AV_GE;
    }
}

// a op b in machine type m (operands already converted)
static av_val arith(int op, av_val a, av_val b, MT m, cp_node *where)
{
    switch (op) {
    case CP_PLUS: case CP_ADDEQ:   return av_add(F, a, b);
    case CP_MINUS: case CP_SUBEQ:  return av_sub(F, a, b);
    case CP_STAR: case CP_MULEQ:   return av_mul(F, a, b);
    case CP_SLASH: case CP_DIVEQ:  return m.uns && !aflt(m.t) ? av_udiv(F, a, b) : av_div(F, a, b);
    case CP_PERCENT: case CP_MODEQ: return m.uns ? av_urem(F, a, b) : av_rem(F, a, b);
    case CP_AMP: case CP_ANDEQ:    return av_and(F, a, b);
    case CP_OR: case CP_OREQ:      return av_or(F, a, b);
    case CP_XOR: case CP_XOREQ:    return av_xor(F, a, b);
    case CP_SHL: case CP_SHLEQ:    return av_shl(F, a, b);
    case CP_SHR: case CP_SHREQ:    return m.uns ? av_ushr(F, a, b) : av_shr(F, a, b);
    }
    error(where, "unsupported operator");
    return a;
}

static av_val toi64(av_val v, cp_type *t)
{
    return isuns(t) ? av_ucast(F, AV_I64, v) : av_cast(F, AV_I64, v);
}

// pointer p plus or minus integer i (of type it), scaled by the pointee
static av_val ptradd(av_val p, cp_type *pt, av_val i, cp_type *it, int sub, cp_node *where)
{
    av_val off = av_mul(F, toi64(i, it), sizeval(ptarget(pt), where));
    return sub ? av_sub(F, p, off) : av_add(F, p, off);
}


// x op y where either is _Complex; rt is the complex type computed in
// (for comparisons: either operand's), ret the result's C type
static av_val cbinop(int op, av_val x, cp_type *xt, av_val y, cp_type *yt, cp_type *ct, cp_node *e)
{
    av_type et = ct ? celem(ct) : AV_F64;
    if (!ct) {   // a comparison: in the widest element type
        av_type ta = iscplx(xt) ? celem(xt) : vty(xt, e), tb = iscplx(yt) ? celem(yt) : vty(yt, e);
        et = esize(ta) >= esize(tb) ? ta : tb;
        if (aflt(ta) != aflt(tb)) et = aflt(ta) ? ta : tb;
    }
    MT em = {et, 0};
    av_val a, b, c, d;
    int xr = !iscplx(xt), yr = !iscplx(yt);   // real operands
    cparts(x, xt, et, &a, &b);
    cparts(y, yt, et, &c, &d);
    switch (op) {
    case CP_EQ: case CP_NE: {
        av_val eq = av_and(F, av_eq(F, a, c), av_eq(F, b, d));
        return op == CP_EQ ? eq : av_eq(F, eq, I32(0));
    }
    case CP_PLUS: case CP_ADDEQ:
        return cnew(ct, arith(CP_PLUS, a, c, em, e), arith(CP_PLUS, b, d, em, e));
    case CP_MINUS: case CP_SUBEQ:
        return cnew(ct, arith(CP_MINUS, a, c, em, e), arith(CP_MINUS, b, d, em, e));
    case CP_STAR: case CP_MULEQ:
        if (xr) return cnew(ct, arith(CP_STAR, a, c, em, e), arith(CP_STAR, a, d, em, e));
        if (yr) return cnew(ct, arith(CP_STAR, a, c, em, e), arith(CP_STAR, b, c, em, e));
        if (!aflt(et)) {
            return cnew(ct, av_sub(F, av_mul(F, a, c), av_mul(F, b, d)),
                        av_add(F, av_mul(F, a, d), av_mul(F, b, c)));
        }
        break;
    case CP_SLASH: case CP_DIVEQ:
        if (yr) return cnew(ct, arith(CP_SLASH, a, c, em, e), arith(CP_SLASH, b, c, em, e));
        if (!aflt(et)) {   // (a+bi)/(c+di) on integers
            av_val den = av_add(F, av_mul(F, c, c), av_mul(F, d, d));
            return cnew(ct, av_div(F, av_add(F, av_mul(F, a, c), av_mul(F, b, d)), den),
                        av_div(F, av_sub(F, av_mul(F, b, c), av_mul(F, a, d)), den));
        }
        break;
    default:
        error(e, "operator not defined on complex values");
        return x;
    }
    // libgcc's __mulxc3 and __divxc3 families (C Annex G: infinities and NaNs)
    char const *fn = op == CP_STAR || op == CP_MULEQ
        ? (et == AV_F32 ? "__mulsc3" : et == AV_F64 ? "__muldc3" : "__mulxc3")
        : (et == AV_F32 ? "__divsc3" : et == AV_F64 ? "__divdc3" : "__divxc3");
    av_val args[4] = {a, b, c, d};
    av_val r = av_call(F, av_sym(F, avs(fn)), rect(ct, e), 4, args);
    return av_addrof(F, r);
}


// GNU vectors: lane by lane through memory
static int vlanes(cp_type *t, int64_t *es)
{
    t = ST(t);
    *es = ST(t->base)->size > 0 ? ST(t->base)->size : 1;
    return (int)(t->size / *es);
}

// lane i of x (a vector of type xt), or x itself if a scalar
static av_val vlane(av_val x, cp_type *xt, int i, cp_type *et)
{
    if (!isvec(xt)) return cvt(x, xt, et, 0);
    int64_t es;
    vlanes(xt, &es);
    cp_type *xe = ST(ST(xt)->base);
    return cvt(av_load(F, sty(xe, 0), av_add(F, x, I64(i*es))), xe, et, 0);
}

// A vector anvil keeps in registers: 16 or 32 bytes of integer lanes up
// to 8 bytes, or of floats or doubles. Its operations are anvil's; values
// are still handled by address (a local holds each result).
static int regvec(cp_type *t)
{
    t = ST(t);
    if (a64 || win || wasm || cgen || llvm || !isvec(t) || (t->size != 16 && t->size != 32)) return 0;   // AArch64, Windows, wasm, C, LLVM: aggregates
    cp_type *b = ST(t->base);
    if (isflt(b)) return !iscplx(b) && (b->size == 4 || b->size == 8);
    return isint(b) && !isbool(b) && b->size <= 8;
}

static av_val vput(av_val v, cp_type *t, cp_node *e)
{
    av_val r = av_local(F, rect(t, e));
    av_store(F, r, v);
    return r;
}

// x as a vector of type vt: loaded, or a scalar (of C type xt) in every lane
static av_val vval(av_val x, cp_type *xt, cp_type *vt, cp_node *e)
{
    if (isvec(xt)) return av_load(F, rect(vt, e), x);
    cp_type *et = ST(ST(vt)->base);
    return av_splat(F, rect(vt, e), cvt(x, xt, et, e));
}

// the lanes of a constant vector: a compound literal of constants
static int vconsts(cp_node *e, int32_t *k, int n)
{
    while (e && e->kind == CP_E_CAST) e = e->a;
    if (!e || e->kind != CP_E_COMPOUND || !e->a || e->a->kind != CP_E_INITLIST) return 0;
    int i = 0;
    for (cp_node *it = e->a->list; it; it = it->next, i++) {
        int64_t v;
        if (i >= n || it->b || !it->a || it->a->kind == CP_E_INITLIST || !it->a->isconst || !cp_constint(it->a, &v)) return 0;
        k[i] = (int32_t)v;
    }
    for (; i < n; i++) k[i] = 0;
    return 1;
}

static av_val rvbinop(int op, av_val x, cp_type *xt, av_val y, cp_type *yt, cp_type *rt, cp_node *e)
{
    cp_type *vt = isvec(xt) ? ST(xt) : ST(yt);   // the operands' vector type
    int uns = isuns(ST(vt->base)), flt = isflt(ST(vt->base));
    av_val a = vval(x, xt, vt, e), r;
    if ((op == CP_SHL || op == CP_SHR) && !isvec(yt)) {   // one count for every lane
        av_val c = !yt ? y : isuns(yt) ? av_ucast(F, AV_I64, y) : av_cast(F, AV_I64, y);
        r = op == CP_SHL ? av_shl(F, a, c) : uns ? av_ushr(F, a, c) : av_shr(F, a, c);
        return vput(r, rt, e);
    }
    av_val b = vval(y, yt, vt, e);
    switch (op) {
    case CP_PLUS: r = av_add(F, a, b); break;
    case CP_MINUS: r = av_sub(F, a, b); break;
    case CP_STAR: r = av_mul(F, a, b); break;
    case CP_SLASH: r = uns && !flt ? av_udiv(F, a, b) : av_div(F, a, b); break;
    case CP_PERCENT: r = uns ? av_urem(F, a, b) : av_rem(F, a, b); break;
    case CP_AMP: r = av_and(F, a, b); break;
    case CP_OR: r = av_or(F, a, b); break;
    case CP_XOR: r = av_xor(F, a, b); break;
    case CP_SHL: r = av_shl(F, a, b); break;
    case CP_SHR: r = uns ? av_ushr(F, a, b) : av_shr(F, a, b); break;
    default: r = av_cmp(F, cmpop(op, uns && !flt), a, b); break;
    }
    return vput(r, rt, e);
}

static av_val vbinop(int op, av_val x, cp_type *xt, av_val y, cp_type *yt, cp_type *rt, cp_node *e)
{
    if (regvec(rt) && (!isvec(xt) || regvec(xt)) && (!isvec(yt) || regvec(yt))) {
        return rvbinop(op, x, xt, y, yt, rt, e);
    }
    rt = ST(rt);
    int64_t es;
    int n = vlanes(rt, &es);
    cp_type *re = ST(rt->base);
    // the lanes compute in the operands' element type (comparisons
    // produce -1 or 0 lanes of the result's integer type)
    cp_type *ot = isvec(xt) ? ST(ST(xt)->base) : isvec(yt) ? ST(ST(yt)->base) : re;
    av_val r = av_local(F, rect(rt, e));
    MT om = mt(ot, e), pm = promote(om);
    for (int i = 0; i < n; i++) {
        av_val a = mcvt(vlane(x, xt, i, ot), om, pm), b = mcvt(vlane(y, yt, i, ot), om, pm);
        av_val v;
        if (op == CP_EQ || op == CP_NE || op == CP_LT || op == CP_LE || op == CP_GT || op == CP_GE) {
            av_val c = av_cmp(F, cmpop(op, pm.uns && !aflt(pm.t)), a, b);
            v = av_neg(F, av_cast(F, sty(re, e), c));
        } else {
            v = mcvt(arith(op, a, b, pm, e), pm, mt(re, e));
        }
        av_store(F, av_add(F, r, I64(i*es)), v);
    }
    return r;
}

static av_val vunop(int op, av_val x, cp_type *t, cp_node *e)
{
    if (regvec(t) && (op == CP_MINUS || op == CP_TILDE)) {
        av_val a = av_load(F, rect(t, e), x);
        return vput(op == CP_MINUS ? av_neg(F, a) : av_not(F, a), t, e);
    }
    int64_t es;
    int n = vlanes(t, &es);
    cp_type *et = ST(ST(t)->base);
    av_val r = av_local(F, rect(t, e));
    MT m = mt(et, e), pm = promote(m);
    for (int i = 0; i < n; i++) {
        av_val a = mcvt(vlane(x, t, i, et), m, pm);
        av_val v = op == CP_MINUS ? av_neg(F, a) : op == CP_TILDE ? av_not(F, a) : a;
        av_store(F, av_add(F, r, I64(i*es)), mcvt(v, pm, m));
    }
    return r;
}

static av_val binary(cp_node *e)
{
    int op = e->op;
    cp_node *a = e->a, *b = e->b;
    if (op == CP_ANDAND || op == CP_OROR) return boolval(e);
    if (isvec(a->ty) || isvec(b->ty)) {
        av_val x = rval(a), y = rval(b);
        return vbinop(op, x, a->ty, y, b->ty, e->ty, e);
    }
    if (isbig(a->ty) || isbig(b->ty)) {
        av_val x = rval(a), y = rval(b);
        return bigop(op, x, a->ty, y, b->ty, e->ty, e);
    }
    if (iscplx(a->ty) || iscplx(b->ty)) {
        cp_type *ct = iscplx(e->ty) ? ST(e->ty) : 0;   // none for comparisons
        av_val x = rval(a), y = rval(b);
        return cbinop(op, x, a->ty, y, b->ty, ct, e);
    }
    if (op == CP_PLUS || op == CP_MINUS) {
        int pa = isptrlike(a->ty), pb = isptrlike(b->ty);
        if (pa && pb) {
            av_val d = av_sub(F, av_cast(F, AV_I64, rval(a)), av_cast(F, AV_I64, rval(b)));
            cp_type *et = ST(ptarget(a->ty));
            int64_t sz = et && !isvla(et) ? et->size : 0;
            if (sz > 0) {   // an exact division: a shift, then the odd part's inverse mod 2^64
                int k = 0;
                while (!(sz & 1)) { sz >>= 1; k++; }
                if (k) d = av_shr(F, d, I64(k));
                if (sz != 1) {
                    uint64_t inv = (uint64_t)sz;   // Newton: each step doubles the correct bits
                    for (int i = 0; i < 5; i++) inv *= 2 - (uint64_t)sz * inv;
                    d = av_mul(F, d, I64((int64_t)inv));
                }
            } else {
                d = av_div(F, d, sizeval(ptarget(a->ty), e));
            }
            av_type pt = sty(e->ty, e);   // ptrdiff_t (32 bits on wasm32)
            return pt == AV_I64 ? d : av_cast(F, pt, d);
        }
        if (pa) { av_val p = rval(a); return ptradd(p, a->ty, rval(b), b->ty, op == CP_MINUS, e); }
        if (pb) { av_val i = rval(a); return ptradd(rval(b), b->ty, i, a->ty, 0, e); }
    }
    if (op == CP_EQ || op == CP_NE || op == CP_LT || op == CP_LE || op == CP_GT || op == CP_GE) {
        MT ma = mt(a->ty, a), mb = mt(b->ty, b);
        if (isptrlike(a->ty) || isptrlike(b->ty)) {
            ma.t = isptrlike(a->ty) ? AV_PTR : ma.t;
            mb.t = isptrlike(b->ty) ? AV_PTR : mb.t;
            MT c = {AV_PTR, 1};
            av_val x = mcvt(rval(a), ma, c);
            av_val y = mcvt(rval(b), mb, c);
            return av_cmp(F, cmpop(op, 1), x, y);
        }
        MT c = common(ma, mb);
        av_val x = mcvt(rval(a), ma, c);
        av_val y = mcvt(rval(b), mb, c);
        return av_cmp(F, cmpop(op, c.uns && !aflt(c.t)), x, y);
    }
    MT r = mt(e->ty, e);
    if (op == CP_SHL || op == CP_SHR) {
        av_val x = mcvt(rval(a), mt(a->ty, a), r);
        av_val y = rval(b);
        MT mb = promote(mt(b->ty, b));
        y = mcvt(y, mt(b->ty, b), mb);
        return bitwrap(arith(op, x, y, r, e), e->ty);
    }
    av_val x = mcvt(rval(a), mt(a->ty, a), r);
    av_val y = mcvt(rval(b), mt(b->ty, b), r);
    return bitwrap(arith(op, x, y, r, e), e->ty);
}

// lhs op= rhs, ++ and --; returns the new value (or old for postfix)
// the new value of lhs op= rhs (or ++/--), from the old one; rv is the
// already evaluated right operand
static av_val updval(av_val old, cp_node *e, cp_node *lhs, int op, cp_node *rhs, av_val rv)
{
    cp_type *lt = ST(lhs->ty);
    if (isbig(lt) || (rhs && isbig(rhs->ty))) {
        if (!rhs) return bigop(op == CP_INC ? CP_PLUS : CP_MINUS, old, lt, I64(1), 0, lt, e);
        av_val r = bigop(op, old, lt, rv, rhs->ty, isbig(lt) ? lt : rhs->ty, e);
        return cvt(r, isbig(lt) ? lt : rhs->ty, lt, e);
    }
    if (isvec(lt)) {
        static const int binop[][2] = {
            {CP_ADDEQ, CP_PLUS}, {CP_SUBEQ, CP_MINUS}, {CP_MULEQ, CP_STAR}, {CP_DIVEQ, CP_SLASH},
            {CP_MODEQ, CP_PERCENT}, {CP_ANDEQ, CP_AMP}, {CP_OREQ, CP_OR}, {CP_XOREQ, CP_XOR},
            {CP_SHLEQ, CP_SHL}, {CP_SHREQ, CP_SHR}, {CP_INC, CP_PLUS}, {CP_DEC, CP_MINUS},
        };
        int bop = CP_PLUS;
        for (size_t k = 0; k < sizeof binop / sizeof *binop; k++) if (binop[k][0] == op) bop = binop[k][1];
        if (!rhs) return vbinop(bop, old, lt, I32(1), 0, lt, e);
        return vbinop(bop, old, lt, rv, rhs->ty, lt, e);
    }
    if (iscplx(lt) || (rhs && iscplx(rhs->ty))) {
        cp_type *ct = iscplx(lt) ? lt : ST(rhs->ty);
        av_val r;
        if (rhs) r = cbinop(op, old, lt, rv, rhs->ty, ct, e);
        else {   // ++ and -- change the real part
            av_val re, im;
            cget(old, celem(lt), &re, &im);
            av_val one = aflt(celem(lt)) ? av_float(F, celem(lt), 1) : av_int(F, celem(lt), 1);
            r = cnew(lt, op == CP_INC ? av_add(F, re, one) : av_sub(F, re, one), im);
        }
        return cvt(r, ct, lt, e);
    }
    if (isptr(lt)) {
        av_val i = rhs ? rv : I64(1);
        return ptradd(old, lt, i, rhs ? rhs->ty : 0, op == CP_SUBEQ || op == CP_DEC, e);
    }
    if (isbool(lt) && !rhs) {
        return op == CP_INC ? av_int(F, AV_U8, 1)
                            : av_cast(F, AV_U8, av_eq(F, av_cast(F, AV_I32, old), I32(0)));
    }
    MT ml = mt(lt, lhs), c;
    av_val y;
    if (!rhs) {
        c = promote(ml);
        y = aflt(c.t) ? av_float(F, c.t, 1) : av_int(F, c.t, 1);
        op = op == CP_INC ? CP_ADDEQ : CP_SUBEQ;
    } else if (op == CP_SHLEQ || op == CP_SHREQ) {
        c = promote(ml);
        MT mb = promote(mt(rhs->ty, rhs));
        y = mcvt(rv, mt(rhs->ty, rhs), mb);
    } else {
        MT mr = mt(rhs->ty, rhs);
        c = common(ml, mr);
        y = mcvt(rv, mr, c);
    }
    av_val r = arith(op, mcvt(old, ml, c), y, c, e);
    if (isbool(lt)) return av_cast(F, AV_U8, av_ne(F, r, zero(c.t)));
    return bitwrap(mcvt(r, c, ml), lt);
}

static int isatomicq(cp_type *t)
{
    return t && ((t->sem ? t->sem : t)->quals & CP_Q_ATOMIC);
}

// op= on an _Atomic object in memory: one atomic instruction when x86 has
// it, else a compare-and-swap loop
static av_val atomicupdate(cp_node *e, LV lv, cp_node *lhs, int op, cp_node *rhs, int post)
{
    cp_type *lt = ST(lhs->ty);
    av_val rv = rhs ? rval(rhs) : AV_NONE;
    av_type t = sty(lt, lhs);
    int aop = op == CP_ADDEQ || op == CP_INC ? AV_AADD : op == CP_SUBEQ || op == CP_DEC ? AV_ASUB
            : op == CP_ANDEQ ? AV_AAND : op == CP_OREQ ? AV_AOR : op == CP_XOREQ ? AV_AXOR : -1;
    if (aop >= 0 && (isptr(lt) || (isint(lt) && !isbool(lt) && t != AV_I128))
            && (!rhs || isint(rhs->ty))) {
        av_val y;
        if (isptr(lt)) {
            int64_t sz = ptarget(lt) && ptarget(lt)->size > 0 ? ptarget(lt)->size : 1;
            y = rhs ? av_mul(F, toi64(rv, rhs->ty), I64(sz)) : I64(sz);
        } else {
            y = rhs ? mcvt(rv, mt(rhs->ty, rhs), mt(lt, lhs)) : av_int(F, t, 1);
        }
        av_val old = av_atomic(F, aop, lv.p, y);
        if (post) return old;
        return updval(old, e, lhs, op, rhs, rv);
    }
    av_type it = t == AV_F32 ? AV_I32 : t == AV_F64 ? AV_I64 : t;
    if (av_sizeof(M, t) > 8 || isrec(lt)) {
        error(e, "this atomic operation is not supported");
        return rv;
    }
    av_val oldv = av_var(F, t), res = av_var(F, t);
    av_set(F, oldv, av_aload(F, t, lv.p));
    av_loop(F);
        av_val nv = updval(oldv, e, lhs, op, rhs, rv);
        av_set(F, res, post ? oldv : nv);
        av_val ob = it == t ? oldv : av_bitcast(F, it, oldv);
        av_val nb = it == t ? nv : av_bitcast(F, it, nv);
        av_val prev = av_cmpxchg(F, lv.p, ob, nb);
        av_if(F, av_eq(F, prev, ob));
            av_break(F);
        av_end(F);
        av_set(F, oldv, it == t ? prev : av_bitcast(F, t, prev));
    av_end(F);
    return res;
}

static av_val update(cp_node *e, cp_node *lhs, int op, cp_node *rhs, int post)
{
    LV lv = lval(lhs);
    if (lv.k == LV_MEM && isatomicq(lhs->ty)) return atomicupdate(e, lv, lhs, op, rhs, post);
    av_val old = lvload(lv, lhs);
    av_val rv = rhs ? rval(rhs) : AV_NONE;
    av_val nv = updval(old, e, lhs, op, rhs, rv);
    if (post && lv.k == LV_VAR) {
        av_val keep = av_var(F, av_typeof(F, old));
        av_set(F, keep, old);
        old = keep;
    }
    lvstore(lv, nv, e);
    if (lv.k == LV_BIT && !post) nv = lvload(lv, e);   // the value as the field holds it
    return post ? old : nv;
}

// A union parameter of GCC's transparent_union (glibc's __SOCKADDR_ARG
// for connect, accept; cparse marks it CP_TF_TRANSPARENT) given a value
// of a member's type: the value goes as the first member, as GCC passes
// it; that member's type, or 0 (another union: an error).
static cp_type *tumember(cp_type *u)
{
    cp_type *t = 0;
    if (!(ST(u)->flags & CP_TF_TRANSPARENT)) return 0;
    for (cp_node *d = ST(u)->members; d && !t; d = d->next) {
        if (d->kind != CP_D_DECL || anonrec(d)) return 0;
        for (cp_node *m = d->list; m && !t; m = m->next) if (m->kind == CP_D_DECLARATOR && m->ty) t = ST(m->ty);
    }
    return t && (isptr(t) || isint(t) || isflt(t)) ? t : 0;
}

// A struct or union from src, which cparse lets through as any type
// (an undeclared function's int result, say): the value's address, or
// after an error a zeroed one.
static av_val recval(cp_type *to, cp_node *src, cp_node *where)
{
    cp_type *from = ST(src->ty);
    if (!cp_typeis(ST(to), CP_IS_RECORD) || cp_typeis(from, CP_IS_RECORD)) return rval(src);
    error(src, "incompatible types: %s where a struct or union is wanted%s",
          isflt(from) ? "a floating value" : isptr(from) ? "a pointer" : "an integer",
          src->kind == CP_E_CALL ? " (is the function declared?)" : "");
    discard(src);
    return av_local(F, rect(to, where));
}

static av_val assign(cp_node *e)
{
    if (e->op != CP_ASSIGN) return update(e, e->a, e->op, e->b, 0);
    cp_type *lt = ST(e->a->ty);
    if (isrec(lt)) {
        av_val src = recval(lt, e->b, e);
        if (isboxed(lt)) src = cvt(src, e->b->ty, lt, e);
        av_val dst = addr(e->a);
        av_copy(F, rect(lt, e), dst, src);
        return dst;
    }
    LV lv = lval(e->a);
    av_val v = cvt(rval(e->b), e->b->ty, lt, e);
    if (lv.k == LV_BIT) {
        // the value of the assignment is the truncated one
        lvstore(lv, v, e);
        return lvload(lv, e);
    }
    lvstore(lv, v, e);
    return v;
}

// ---------------------------------------------------------------- calls

static int namedis(cp_node *callee, char const *name)
{
    if (!callee || callee->kind != CP_E_IDENT) return 0;
    size_t n = strlen(name);
    return (size_t)callee->text.len == n && !memcmp(callee->text.data, name, n);
}


static cp_node *argn(cp_node *e, int i)
{
    cp_node *a = e->list;
    while (a && i--) a = a->next;
    return a;
}

static MT defpromote(cp_type *t, cp_node *where)
{
    MT m = mt(t, where);
    if (m.t == AV_F32) m.t = AV_F64;
    return promote(m);
}


// The C library's math functions as builtins cparse has no prototype
// for: a call to the function itself, with arguments converted by its
// signature. Codes: d double, f float, l long double, i int, L long,
// p pointer; the first is the result. mathsig gives the signature of
// __builtin_<name> ("d:dd": returns double, takes two) and its precision
// in *prec (d, or f or l from the suffix); 0 if it is not one.
static char const *mathsig(cp_str name, int *prec)
{
    static const char *const sigs[] = {
        "d:d", "sin cos tan asin acos atan sinh cosh tanh asinh acosh atanh exp exp2 expm1 "
               "log log2 log10 log1p sqrt cbrt fabs floor ceil round trunc rint nearbyint "
               "erf erfc tgamma lgamma logb significand",
        "d:dd", "pow atan2 fmod fmin fmax hypot copysign remainder nextafter fdim drem",
        "d:ddd", "fma",
        "L:d", "lround lrint",
        "i:d", "ilogb",
        "d:di", "ldexp scalbn",
        "d:dp", "frexp modf",
        "d:p", "nan",
        0,
    };
    cp_str n = {name.data + 10, name.len - 10};
    char suffix = n.len ? n.data[n.len - 1] : 0;
    for (int k = 0; sigs[k]; k += 2) {
        char const *list = sigs[k + 1];
        for (char const *w = list; *w;) {
            char const *end = strchr(w, ' ');
            size_t wl = end ? (size_t)(end - w) : strlen(w);
            int match = 0, p = 'd';
            if ((size_t)n.len == wl && !memcmp(n.data, w, wl)) match = 1;
            else if ((size_t)n.len == wl + 1 && !memcmp(n.data, w, wl) && (suffix == 'f' || suffix == 'l')) {
                match = 1;
                p = suffix;
            }
            if (match) {
                *prec = p;
                return sigs[k];
            }
            w += wl + (end != 0);
        }
    }
    return 0;
}

static av_val mathbuiltin(cp_node *e, cp_str name, int *done)
{
    int prec;
    char const *sig = mathsig(name, &prec);
    if (!sig) return AV_NONE;
    cp_str n = {name.data + 10, name.len - 10};
    av_type ft = prec == 'f' ? AV_F32 : prec == 'l' ? AV_F80 : AV_F64;
    #define CODE(ch) ((ch) == 'd' ? ft : (ch) == 'i' ? AV_I32 : (ch) == 'L' ? (win || wasm ? AV_I32 : AV_I64) : AV_PTR)
    av_val args[3];
    int na = 0;
    cp_node *a = e->list;
    for (char const *q = sig + 2; *q && a; q++, a = a->next) {
        av_type t = CODE(*q);
        MT from = mt(a->ty, a), to = {t, 0};
        args[na++] = t == AV_PTR ? rval(a) : mcvt(rval(a), from, to);
    }
    av_type rt = CODE(sig[0]);
    #undef CODE
    char fname[64];
    snprintf(fname, sizeof fname, "%.*s", (int)n.len, n.data);
    *done = 1;
    av_val r = av_call(F, av_sym(F, avs(xstrdup(fname, strlen(fname)))), rt, na, args);
    MT rm = {rt, 0};
    return mcvt(r, rm, mt(e->ty, e));
}

static av_val builtin(cp_node *e, int *done);

static av_val call(cp_node *e)
{
    int done = 0;
    av_val r = builtin(e, &done);
    if (done) {   // an integer result as the type cparse gives the call
        cp_type *rt = ST(e->ty);
        if (r.id && rt && isint(rt) && !isboxed(rt) && av_typeof(F, r) != sty(rt, e)) r = av_cast(F, sty(rt, e), r);
        return r;
    }
    cp_node *c = e->a;
    cp_type *ct = ST(c->ty);
    cp_type *ft = isptr(ct) ? ptarget(ct) : ct;
    av_val callee, blk = AV_NONE;
    if (ST(ct) && ST(ct)->kind == CP_T_BLOCKPTR) {   // a block: invoke(block, args)
        ft = ST(ST(ct)->base);
        blk = rval(c);
    }
    cp_sym *cs = c->kind == CP_E_IDENT && c->ref ? c->ref->sym : 0;
    av_val chain = AV_NONE;
    if (cs && cs->kind == CP_SYM_FUNC && cs->func) {   // a nested function: pass the chain
        callee = av_sym(F, avs(linkname(cs)));
        chain = envof(cs->func);
    } else if (cs && cs->kind == CP_SYM_FUNC) callee = av_sym(F, avs(linkname(cs)));
    else if (c->kind == CP_E_IDENT && !c->ref) {
        callee = av_sym(F, avs(xstrdup(c->text.data, (size_t)c->text.len)));   // implicit
    } else if (blk.id) callee = av_load(F, AV_PTR, av_add(F, blk, I64(16)));
    else callee = rval(c);
    int n = 0;
    for (cp_node *a = e->list; a; a = a->next) n++;
    av_val *args = xalloc(sizeof(av_val) * (size_t)(n + 2));
    int proto = ft && ft->kind == CP_T_FUNC && !(ft->flags & CP_TF_NOPROTO);
    int i = 0;
    if (blk.id) {   // the block goes first
        args[0] = blk;
        args++;
    }
    for (cp_node *a = e->list; a; a = a->next, i++) {
        cp_type *at = ST(a->ty);
        cp_type *pt0 = proto && i < ft->nargs ? ST(ft->args[i]) : 0;
        if (pt0 && (isboxed(pt0))) {
            args[i] = av_load(F, rect(pt0, a), cvt(rval(a), at, pt0, a));
        } else if (isrec(at)) {
            args[i] = av_load(F, rect(at, a), rval(a));
        } else if (proto && i < ft->nargs) {
            cp_type *pt = ST(ft->args[i]);
            if (isarr(pt)) pt = 0;   // adjusted to a pointer
            cp_type *tu = pt && cp_typeis(pt, CP_IS_UNION) && !cp_typeis(at, CP_IS_UNION) ? tumember(pt) : 0;
            if (tu) args[i] = cvt(rval(a), at, tu, a);   // a transparent union: passed as its first member
            else if (pt && cp_typeis(pt, CP_IS_RECORD)) args[i] = av_load(F, rect(pt, a), recval(pt, a, a));
            else args[i] = pt ? cvt(rval(a), at, pt, a) : rval(a);
        } else {
            args[i] = mcvt(rval(a), mt(at, a), defpromote(at, a));
        }
    }
    cp_type *rt = ft && ft->kind == CP_T_FUNC ? ST(ft->base) : 0;
    av_type art = isvoid(rt) ? AV_VOID : isrec(rt) ? rect(rt, e) : sty(rt, e);
    if (blk.id) {
        args--;
        n++;
    }
    if (chain.id) r = av_callc(F, callee, chain, art, n, args);
    else if (proto && (ft->flags & CP_TF_VARIADIC)) r = av_callv(F, callee, art, ft->nargs + (blk.id != 0), n, args);
    else r = av_call(F, callee, art, n, args);
    if (cs && coldfn(cs)) av_cold(F);
    free(args);
    if (isrec(rt)) return av_addrof(F, r);
    if (isvoid(rt)) return av_int(F, AV_I32, 0);
    return r;
}

// ---------------------------------------------------------------- builtins

// __builtin_popcount, ctz, clz, ffs, parity, with l or ll for 64 bits
static int bitbuiltin(cp_str n)
{
    static char const *const f[] = {"popcount", "ctz", "clz", "ffs", "parity"};
    char b[32];
    for (int i = 0; i < 15; i++) {
        snprintf(b, sizeof b, "__builtin_%s%s", f[i / 3], i % 3 == 0 ? "" : i % 3 == 1 ? "l" : "ll");
        if ((size_t)n.len == strlen(b) && !memcmp(n.data, b, strlen(b))) return 1;
    }
    return 0;
}

// the operand type of a bit builtin by its suffix: none int, l long
// (32 bits on Windows), ll long long
static av_type lsuffix(cp_str n)
{
    if (n.len > 2 && n.data[n.len - 1] == 'l' && n.data[n.len - 2] == 'l') return AV_I64;
    return n.data[n.len - 1] == 'l' && !win && !wasm ? AV_I64 : AV_I32;
}

static char const *libcbuiltins[] = {
    "memcpy", "memmove", "memset", "memcmp", "memchr", "strlen", "strcmp", "strncmp",
    "strcpy", "strncpy", "strcat", "strncat", "strchr", "strrchr", "strstr", "strdup",
    "abort", "exit", "_exit", "malloc", "calloc", "realloc", "free", "printf", "fprintf",
    "sprintf", "snprintf", "vprintf", "vfprintf", "vsprintf", "vsnprintf", "puts", "putchar",
    "fputs", "fputc", "fwrite", "abs", "labs", "llabs", "sqrt", "sqrtf", "sin", "cos", "tan",
    "exp", "log", "log2", "log10", "pow", "floor", "ceil", "round", "trunc", "fmod", "fmin",
    "fmax", "floorf", "ceilf", "roundf", "truncf", "fabsf", "fabs", "copysign", "copysignf",
    "isdigit", "isalpha", "isspace", "toupper", "tolower", "ldexp", "frexp", "modf", "atan2",
    "asin", "acos", "atan", "sinh", "cosh", "tanh", "hypot", "cbrt", "expm1", "log1p",
    "strspn", "strcspn", "strpbrk", "bzero", "stpcpy", "mempcpy", "index", "rindex", 0,
};

static int64_t constof(cp_node *);

// A memory order argument (__ATOMIC_RELAXED 0 ... __ATOMIC_SEQ_CST 5) as
// anvil's; not a constant: sequentially consistent
static int memorder(cp_node *o)
{
    int64_t v = 5;
    if (!o || !cp_constint(o, &v)) return AV_SEQCST;
    return v == 0 ? AV_RELAXED : v == 1 || v == 2 ? AV_ACQUIRE : v == 3 ? AV_RELEASE : v == 4 ? AV_ACQREL : AV_SEQCST;
}

// The __sync, __atomic and __c11_atomic builtins, on anvil's atomics.
// Every memory order is treated as sequentially consistent.
static av_val atomicop(cp_node *e, cp_str name, int *done)
{
    char n[160];
    if (name.len >= 64) return AV_NONE;   // no builtin is that long
    memcpy(n, name.data, (size_t)name.len);
    n[name.len] = 0;
    if (strncmp(n, "__atomic_", 9) && strncmp(n, "__sync_", 7) && strncmp(n, "__c11_atomic_", 13)) {
        return AV_NONE;
    }
    if (!strncmp(n, "__c11_atomic_", 13)) {   // clang: same as __atomic_*_n
        static char m[128];
        snprintf(m, sizeof m, "__atomic_%.60s", n + 13);
        if (!strcmp(n + 13, "load") || !strcmp(n + 13, "store") || !strcmp(n + 13, "exchange")
                || !strncmp(n + 13, "compare_exchange", 16)) {
            snprintf(m, sizeof m, "__atomic_%.60s%s", !strncmp(n + 13, "compare", 7) ? "compare_exchange" : n + 13, "_n");
        }
        if (!strcmp(n + 13, "init")) {
            cp_node *p0 = argn(e, 0), *p1 = argn(e, 1);
            cp_type *pt = ptarget(p0->ty);
            av_store(F, rval(p0), mcvt(rval(p1), mt(p1->ty, p1), mt(pt, e)));
            *done = 1;
            return I32(0);
        }
        snprintf(n, sizeof n, "%s", m);
    }
    cp_node *a0 = argn(e, 0), *a1 = argn(e, 1), *a2 = argn(e, 2);
    if (!strcmp(n, "__sync_synchronize") || !strcmp(n, "__atomic_thread_fence")
            || !strcmp(n, "__c11_atomic_thread_fence")) {
        if (a0) discard(a0);
        av_fence(F);
        *done = 1;
        return I32(0);
    }
    if (!strcmp(n, "__atomic_signal_fence") ) {
        if (a0) discard(a0);
        *done = 1;
        return I32(0);
    }
    if (!strcmp(n, "__atomic_always_lock_free") || !strcmp(n, "__atomic_is_lock_free")) {
        int64_t sz = a0 ? constof(a0) : 0;
        if (a1) discard(a1);
        *done = 1;
        return I32(sz == 1 || sz == 2 || sz == 4 || sz == 8);
    }
    if (!a0) return AV_NONE;
    cp_type *pt = ptarget(a0->ty);
    if (!pt) return AV_NONE;
    // the generic forms work on any object of 1, 2, 4 or 8 bytes
    int generic = !isint(pt) && !isptr(pt);
    av_type t;
    if (generic) {
        int64_t sz = pt->size;
        t = sz == 1 ? AV_U8 : sz == 2 ? AV_U16 : sz == 4 ? AV_I32 : sz == 8 ? AV_I64 : AV_VOID;
        if (t == AV_VOID) {
            error(e, "%s on a %lld-byte object is not supported", n, (long long)sz);
            *done = 1;
            return I32(0);
        }
    } else {
        t = sty(pt, e);
    }
    MT m = generic ? (MT){t, 1} : mt(pt, e);
    // the value argument, converted to the object's type
    #define VALUE(x) (mcvt(rval(x), mt((x)->ty, x), m))
    static const struct { char const *name; int op, aop; } rmw[] = {
        {"add", CP_PLUS, AV_AADD}, {"sub", CP_MINUS, AV_ASUB}, {"or", CP_OR, AV_AOR},
        {"and", CP_AMP, AV_AAND}, {"xor", CP_XOR, AV_AXOR}, {"nand", 0, AV_ANAND},
    };
    for (int k = 0; k < 6 && !generic; k++) {
        char f1[48], f2[48], f3[48], f4[48];
        snprintf(f1, sizeof f1, "__sync_fetch_and_%s", rmw[k].name);
        snprintf(f2, sizeof f2, "__sync_%s_and_fetch", rmw[k].name);
        snprintf(f3, sizeof f3, "__atomic_fetch_%s", rmw[k].name);
        snprintf(f4, sizeof f4, "__atomic_%s_fetch", rmw[k].name);
        int fetchfirst = !strcmp(n, f1) || !strcmp(n, f3);
        if (!fetchfirst && strcmp(n, f2) && strcmp(n, f4)) continue;
        av_val p = rval(a0);
        av_val v;
        if (isptr(pt)) {   // pointer arithmetic is in bytes for atomics
            v = toi64(rval(a1), a1->ty);
        } else {
            v = VALUE(a1);
        }
        if (a2) discard(a2);
        av_val old = av_atomic(F, rmw[k].aop, p, v);
        *done = 1;
        if (fetchfirst) return old;
        if (!rmw[k].op) return av_not(F, av_and(F, old, v));
        if (isptr(pt)) return rmw[k].op == CP_PLUS ? av_add(F, old, v) : av_sub(F, old, v);
        return arith(rmw[k].op, old, v, m, e);
    }
    if (!strcmp(n, "__atomic_load_n") || !strcmp(n, "__atomic_load")) {
        av_val p = rval(a0);
        cp_node *ord = !strcmp(n, "__atomic_load") ? a2 : a1;
        int o = memorder(ord);
        av_val v = av_aload_order(F, t, p, o == AV_RELAXED || o == AV_ACQUIRE ? o : AV_SEQCST);
        *done = 1;
        if (!strcmp(n, "__atomic_load")) {   // (p, ret, order)
            av_store(F, rval(a1), v);
            if (a2) discard(a2);
            return I32(0);
        }
        if (a1) discard(a1);
        return v;
    }
    if (!strcmp(n, "__atomic_store_n") || !strcmp(n, "__atomic_store")
            || !strcmp(n, "__sync_lock_release") || !strcmp(n, "__atomic_clear")) {
        av_val p = rval(a0);
        av_val v;
        if (!strcmp(n, "__sync_lock_release") || !strcmp(n, "__atomic_clear")) {
            v = av_int(F, t, 0);
            int o = !strcmp(n, "__atomic_clear") ? memorder(a1) : AV_RELEASE;
            if (a1) discard(a1);
            av_astore_order(F, p, v, o == AV_RELAXED || o == AV_RELEASE ? o : AV_SEQCST);
        } else {
            v = !strcmp(n, "__atomic_store") ? av_load(F, t, rval(a1)) : VALUE(a1);
            int o = memorder(a2);
            if (a2) discard(a2);
            av_astore_order(F, p, v, o == AV_RELAXED || o == AV_RELEASE ? o : AV_SEQCST);
        }
        *done = 1;
        return I32(0);
    }
    if (!strcmp(n, "__atomic_test_and_set")) {
        av_val old = av_atomic(F, AV_AXCHG, rval(a0), av_int(F, AV_U8, 1));
        if (a1) discard(a1);
        *done = 1;
        return av_cast(F, AV_U8, av_ne(F, old, av_int(F, AV_U8, 0)));
    }
    if (!strcmp(n, "__atomic_exchange_n") || !strcmp(n, "__sync_lock_test_and_set")
            || !strcmp(n, "__atomic_exchange")) {
        av_val p = rval(a0);
        int gen = !strcmp(n, "__atomic_exchange");
        av_val v = gen ? av_load(F, t, rval(a1)) : VALUE(a1);
        av_val old = av_atomic(F, AV_AXCHG, p, v);
        *done = 1;
        if (gen) {   // (p, val, ret, order)
            av_store(F, rval(a2), old);
            for (cp_node *x = argn(e, 3); x; x = x->next) discard(x);
            return I32(0);
        }
        if (a2) discard(a2);
        return old;
    }
    if (!strcmp(n, "__sync_bool_compare_and_swap") || !strcmp(n, "__sync_val_compare_and_swap")
            || !strcmp(n, "__atomic_compare_exchange_n") || !strcmp(n, "__atomic_compare_exchange")) {
        int atomic = n[2] == 'a';
        av_val p = rval(a0);
        av_val expp = atomic ? rval(a1) : AV_NONE;
        av_val expected = atomic ? av_load(F, t, expp) : VALUE(a1);
        av_val desired = !strcmp(n, "__atomic_compare_exchange") ? av_load(F, t, rval(a2)) : VALUE(a2);
        for (cp_node *x = argn(e, 3); x; x = x->next) discard(x);
        av_val old = av_cmpxchg(F, p, expected, desired);
        av_val ok = av_eq(F, old, expected);
        if (atomic) {   // on failure, expected gets the value seen
            av_if(F, av_eq(F, ok, I32(0)));
                av_store(F, expp, old);
            av_end(F);
        }
        *done = 1;
        return n[7] == 'v' ? old : av_cast(F, AV_U8, ok);
    }
    #undef VALUE
    return AV_NONE;
}

// memcpy, memmove and memset of up to 64 bytes, a constant count: loads
// and stores, all loads first (so overlapping moves work), the tail as
// one access overlapping the one before it
static av_val smallmem(cp_node *c, cp_node *a0, cp_node *a1, cp_node *a2)
{
    int k = namedis(c, "__builtin_memcpy") || namedis(c, "__builtin_memmove") ? 'c'
          : namedis(c, "__builtin_memset") ? 's' : 0;
    cp_sym *s = c->ref ? c->ref->sym : 0;
    if (!k && !nobuiltin && s && s->kind == CP_SYM_FUNC && !s->func) {
        k = namedis(c, "memcpy") || namedis(c, "memmove") ? 'c' : namedis(c, "memset") ? 's' : 0;
    }
    int64_t n;
    if (!k || !a2->isconst || !cp_constint(a2, &n) || n < 0 || n > 64) return AV_NONE;
    if (!isptrlike(a0->ty) || (k == 'c' ? !isptrlike(a1->ty) : !isint(ST(a1->ty)))) return AV_NONE;
    av_val d = rval(a0), x = rval(a1);
    int64_t off[9];
    int m = 0, w = n >= 8 ? 8 : n >= 4 ? 4 : n >= 2 ? 2 : 1;
    for (int64_t at = 0; at + w <= n; at += w) off[m++] = at;
    if (n && off[m - 1] + w < n) off[m++] = n - w;
    static av_type const ty[9] = {0, AV_I8, AV_I16, 0, AV_I32, 0, 0, 0, AV_I64};
    av_val v[9];
    int sz[9];
    for (int i = 0; i < m; i++) sz[i] = w;
    if (k == 's') {
        av_val b = av_ucast(F, AV_I64, av_cast(F, AV_U8, toi64(x, a1->ty)));   // the byte, zero-extended
        av_val w8 = av_mul(F, b, I64(0x0101010101010101));
        for (int i = 0; i < m; i++) v[i] = sz[i] == 8 ? w8 : av_cast(F, ty[sz[i]], w8);
    } else {
        for (int i = 0; i < m; i++) v[i] = av_load(F, ty[sz[i]], av_add(F, x, I64(off[i])));
    }
    for (int i = 0; i < m; i++) av_store(F, av_add(F, d, I64(off[i])), v[i]);
    return d;
}

// C's math functions that are anvil operations (float and double; long
// double stays a call): sqrt with a call for negative operands (errno),
// fabs, floor, ceil, trunc, round, rint, fmin, fmax, copysign, fma.
static av_val mathop(cp_node *e)
{
    cp_node *c = e->a;
    cp_sym *s = c->ref ? c->ref->sym : 0;
    cp_str n = c->text;
    if (n.len > 10 && !memcmp(n.data, "__builtin_", 10)) { n.data += 10; n.len -= 10; }
    else if (nobuiltin || !s || s->kind != CP_SYM_FUNC || s->func || s->linkage == CP_LINK_INTERNAL) return AV_NONE;
    static char const *const names[] = {"sqrt", "fabs", "floor", "ceil", "trunc", "round", "rint",
                                        "fmin", "fmax", "copysign", "fma", 0};
    int k = 0, flt = 0;
    for (; names[k]; k++) {
        size_t l = strlen(names[k]);
        if ((size_t)n.len >= l && (size_t)n.len <= l + 1 && !memcmp(n.data, names[k], l)) {
            flt = (size_t)n.len == l + 1;
            if (!flt || n.data[l] == 'f') break;
        }
    }
    if (!names[k]) return AV_NONE;
    int na = k == 10 ? 3 : k >= 7 ? 2 : 1;
    av_type ft = flt ? AV_F32 : AV_F64;
    av_val x[3];
    int i = 0;
    for (cp_node *a = e->list; a; a = a->next, i++) {
        if (i >= na || !(isint(ST(a->ty)) || (isflt(ST(a->ty)) && !iscplx(a->ty)))) return AV_NONE;
    }
    if (i != na) return AV_NONE;
    i = 0;
    MT to = {ft, 0};
    for (cp_node *a = e->list; a; a = a->next, i++) x[i] = mcvt(rval(a), mt(a->ty, a), to);
    static av_val (*const un[7])(av_fn *, av_val) = {av_sqrt, av_fabs, av_floor, av_ceil, av_trunc, av_round, av_rint};
    av_val r;
    if (k == 0) {   // sqrt: libm's for x < 0, which sets errno
        r = av_var(F, ft);
        av_set(F, r, av_sqrt(F, x[0]));
        av_if(F, av_lt(F, x[0], av_float(F, ft, 0)));
            av_set(F, r, av_call(F, av_sym(F, flt ? AV_S("sqrtf") : AV_S("sqrt")), ft, 1, x));
        av_end(F);
    } else if (k < 7) r = un[k](F, x[0]);
    else if (k == 7) r = av_min(F, x[0], x[1]);
    else if (k == 8) r = av_max(F, x[0], x[1]);
    else if (k == 9) r = av_copysign(F, x[0], x[1]);
    else r = av_fma(F, x[0], x[1], x[2]);
    MT rm = {ft, 0};
    return mcvt(r, rm, mt(e->ty, e));
}

// ---------------------------------------------------------------- x86 intrinsics
//
// gcc's <immintrin.h> is mostly vector extension code; the rest calls
// __builtin_ia32_* builtins, done here as anvil's vector operations, or
// as one instruction (av_x86) where anvil has no operation for it. The
// name is looked up without "__builtin_ia32_" and a final 128 or 256.
// A table entry: the operation (an instruction for av_x86, or one of the
// generic ones below starting with '.'), the lanes (b w d q: signed
// integers, B W D Q unsigned, s f32, f f64), and the result and arguments:
// v a vector (the result: as big as the first argument), x one of 16 bytes
// and y of 32, i an int, l a long, k a constant, p a pointer, F a float, G
// a double, 0 nothing.

typedef struct { char const *name, *op, *lanes, *sig; } X86B;
static const X86B x86b[] = {
    // one instruction
    {"packsswb", "packsswb", "w", "vvv"}, {"packssdw", "packssdw", "d", "vvv"}, {"packuswb", "packuswb", "w", "vvv"},
    {"packusdw", "packusdw", "d", "vvv"}, {"pavgb", "pavgb", "B", "vvv"}, {"pavgw", "pavgw", "W", "vvv"},
    {"pmulhuw", "pmulhuw", "W", "vvv"}, {"pmulhw", "pmulhw", "w", "vvv"}, {"pmuludq", "pmuludq", "d", "vvv"},
    {"pmuldq", "pmuldq", "d", "vvv"}, {"pmaddwd", "pmaddwd", "w", "vvv"}, {"pmaddubsw", "pmaddubsw", "b", "vvv"},
    {"pmulhrsw", "pmulhrsw", "w", "vvv"}, {"psadbw", "psadbw", "B", "vvv"}, {"mpsadbw", "mpsadbw", "B", "vvvk"},
    {"paddsb", "paddsb", "b", "vvv"}, {"paddsw", "paddsw", "w", "vvv"}, {"paddusb", "paddusb", "B", "vvv"},
    {"paddusw", "paddusw", "W", "vvv"}, {"psubsb", "psubsb", "b", "vvv"}, {"psubsw", "psubsw", "w", "vvv"},
    {"psubusb", "psubusb", "B", "vvv"}, {"psubusw", "psubusw", "W", "vvv"},
    {"addsubps", "addsubps", "s", "vvv"}, {"addsubpd", "addsubpd", "f", "vvv"}, {"haddps", "haddps", "s", "vvv"},
    {"haddpd", "haddpd", "f", "vvv"}, {"hsubps", "hsubps", "s", "vvv"}, {"hsubpd", "hsubpd", "f", "vvv"},
    {"phaddw", "phaddw", "w", "vvv"}, {"phaddd", "phaddd", "d", "vvv"}, {"phaddsw", "phaddsw", "w", "vvv"},
    {"phsubw", "phsubw", "w", "vvv"}, {"phsubd", "phsubd", "d", "vvv"}, {"phsubsw", "phsubsw", "w", "vvv"},
    {"pshufb", "pshufb", "b", "vvv"}, {"psignb", "psignb", "b", "vvv"}, {"psignw", "psignw", "w", "vvv"},
    {"psignd", "psignd", "d", "vvv"}, {"dpps", "dpps", "s", "vvvk"}, {"dppd", "dppd", "f", "vvvk"},
    {"insertps", "insertps", "s", "vvvk"}, {"cmpps", "cmpps", "s", "vvvk"}, {"cmppd", "cmppd", "f", "vvvk"},
    {"cmpss", "cmpss", "s", "vvvk"}, {"cmpsd", "cmpsd", "f", "vvvk"}, {"roundss", "roundss", "s", "vvvk"},
    {"roundsd", "roundsd", "f", "vvvk"}, {"minps", "minps", "s", "vvv"}, {"maxps", "maxps", "s", "vvv"},
    {"minpd", "minpd", "f", "vvv"}, {"maxpd", "maxpd", "f", "vvv"}, {"minss", "minss", "s", "vvv"},
    {"maxss", "maxss", "s", "vvv"}, {"minsd", "minsd", "f", "vvv"}, {"maxsd", "maxsd", "f", "vvv"},
    {"rcpss", "rcpss", "s", "vv="}, {"rsqrtss", "rsqrtss", "s", "vv="},
    {"aesenc", "aesenc", "q", "vvv"}, {"aesenclast", "aesenclast", "q", "vvv"}, {"aesdec", "aesdec", "q", "vvv"},
    {"aesdeclast", "aesdeclast", "q", "vvv"}, {"pclmulqdq", "pclmulqdq", "q", "vvvk"},
    {"vpermilvarps", "vpermilps", "s", "vvv"}, {"vpermilvarpd", "vpermilpd", "f", "vvv"},
    {"permvarsf", "vpermps", "s", "vvv:"}, {"permvarsi", "vpermd", "d", "vvv:"},
    {"rcpps", "rcpps", "s", "vv"}, {"rsqrtps", "rsqrtps", "s", "vv"}, {"pabsb", "pabsb", "b", "vv"},
    {"pabsw", "pabsw", "w", "vv"}, {"pabsd", "pabsd", "d", "vv"}, {"phminposuw", "phminposuw", "W", "vv"},
    {"pmovsxbw", "pmovsxbw", "b", "Mx"}, {"pmovsxbd", "pmovsxbd", "b", "Mx"}, {"pmovsxbq", "pmovsxbq", "b", "Mx"},
    {"pmovsxwd", "pmovsxwd", "w", "Mx"}, {"pmovsxwq", "pmovsxwq", "w", "Mx"}, {"pmovsxdq", "pmovsxdq", "d", "Mx"},
    {"pmovzxbw", "pmovzxbw", "b", "Mx"}, {"pmovzxbd", "pmovzxbd", "b", "Mx"}, {"pmovzxbq", "pmovzxbq", "b", "Mx"},
    {"pmovzxwd", "pmovzxwd", "w", "Mx"}, {"pmovzxwq", "pmovzxwq", "w", "Mx"}, {"pmovzxdq", "pmovzxdq", "d", "Mx"},
    {"roundps", "roundps", "s", "vvk"}, {"roundpd", "roundpd", "f", "vvk"},
    {"cvtps2dq", "cvtps2dq", "s", "vv"}, {"cvtpd2dq", "cvtpd2dq", "f", "xv"}, {"cvttpd2dq", "cvttpd2dq", "f", "xv"},
    {"cvtdq2pd", "cvtdq2pd", "d", "xx"}, {"cvtpd2ps", "cvtpd2ps", "f", "xv"}, {"cvtps2pd", "cvtps2pd", "s", "xx"},
    {"aesimc", "aesimc", "q", "vv"}, {"aeskeygenassist", "aeskeygenassist", "q", "vvk"},
    {"movmskps", "movmskps", "s", "iv"}, {"movmskpd", "movmskpd", "f", "iv"}, {"pmovmskb", "pmovmskb", "b", "iv"},
    {"cvtss2si", "cvtss2si", "s", "iv"}, {"cvtss2si64", "cvtss2si", "s", "lv"}, {"cvtsd2si", "cvtsd2si", "f", "iv"},
    {"cvtsd2si64", "cvtsd2si", "f", "lv"}, {"cvttss2si", "cvttss2si", "s", "iv"}, {"cvttss2si64", "cvttss2si", "s", "lv"},
    {"cvttsd2si", "cvttsd2si", "f", "iv"}, {"cvttsd2si64", "cvttsd2si", "f", "lv"},
    {"cvtsi2ss", "cvtsi2ss", "s", "vvi"}, {"cvtsi642ss", "cvtsi2ss", "s", "vvl"},
    {"cvtsi2sd", "cvtsi2sd", "f", "vvi"}, {"cvtsi642sd", "cvtsi2sd", "f", "vvl"},
    {"ptestz", "ptestz", "q", "ivv"}, {"ptestc", "ptestc", "q", "ivv"}, {"ptestnzc", "ptestnzc", "q", "ivv"},
    {"vtestzps", "vtestzps", "s", "ivv"}, {"vtestcps", "vtestcps", "s", "ivv"}, {"vtestnzcps", "vtestnzcps", "s", "ivv"},
    {"vtestzpd", "vtestzpd", "f", "ivv"}, {"vtestcpd", "vtestcpd", "f", "ivv"}, {"vtestnzcpd", "vtestnzcpd", "f", "ivv"},
    {"pcmpistri", "pcmpistri", "b", "ivvk"}, {"pcmpistrm", "pcmpistrm", "b", "vvvk"},
    {"pcmpistria", "pcmpistria", "b", "ivvk"}, {"pcmpistric", "pcmpistric", "b", "ivvk"},
    {"pcmpistrio", "pcmpistrio", "b", "ivvk"}, {"pcmpistris", "pcmpistris", "b", "ivvk"},
    {"pcmpistriz", "pcmpistriz", "b", "ivvk"},
    {"cvtps2dq", "cvtps2dq", "s", "vv"},
    // anvil's operations
    {"addss", ".add0", "s", "vvv"}, {"subss", ".sub0", "s", "vvv"}, {"mulss", ".mul0", "s", "vvv"},
    {"divss", ".div0", "s", "vvv"}, {"addsd", ".add0", "f", "vvv"}, {"subsd", ".sub0", "f", "vvv"},
    {"mulsd", ".mul0", "f", "vvv"}, {"divsd", ".div0", "f", "vvv"}, {"sqrtss", ".sqrt0", "s", "vv"},
    {"sqrtsd", ".sqrt0", "f", "vv"}, {"sqrtps", ".sqrt", "s", "vv"}, {"sqrtpd", ".sqrt", "f", "vv"},
    {"andps", ".and", "s", "vvv"}, {"andnps", ".andn", "s", "vvv"}, {"orps", ".or", "s", "vvv"},
    {"xorps", ".xor", "s", "vvv"}, {"andpd", ".and", "f", "vvv"}, {"andnpd", ".andn", "f", "vvv"},
    {"orpd", ".or", "f", "vvv"}, {"xorpd", ".xor", "f", "vvv"}, {"pandn", ".andn", "q", "vvv"},
    {"andnotsi", ".andn", "q", "vvv"},
    {"pmaxsb", ".max", "b", "vvv"}, {"pmaxub", ".max", "B", "vvv"}, {"pmaxsw", ".max", "w", "vvv"},
    {"pmaxuw", ".max", "W", "vvv"}, {"pmaxsd", ".max", "d", "vvv"}, {"pmaxud", ".umax", "d", "vvv"},
    {"pminsb", ".min", "b", "vvv"}, {"pminub", ".min", "B", "vvv"}, {"pminsw", ".min", "w", "vvv"},
    {"pminuw", ".min", "W", "vvv"}, {"pminsd", ".min", "d", "vvv"}, {"pminud", ".umin", "d", "vvv"},
    {"psllwi", ".shl", "w", "vvi"}, {"pslldi", ".shl", "d", "vvi"}, {"psllqi", ".shl", "q", "vvi"},
    {"psrlwi", ".ushr", "w", "vvi"}, {"psrldi", ".ushr", "d", "vvi"}, {"psrlqi", ".ushr", "q", "vvi"},
    {"psrawi", ".shr", "w", "vvi"}, {"psradi", ".shr", "d", "vvi"},
    {"psllw", ".shlx", "w", "vvx"}, {"pslld", ".shlx", "d", "vvx"}, {"psllq", ".shlx", "q", "vvx"},
    {"psrlw", ".ushrx", "w", "vvx"}, {"psrld", ".ushrx", "d", "vvx"}, {"psrlq", ".ushrx", "q", "vvx"},
    {"psraw", ".shrx", "w", "vvx"}, {"psrad", ".shrx", "d", "vvx"},
    {"psllv2di", ".shl", "q", "vvv"}, {"psllv4di", ".shl", "q", "vvv"}, {"psllv4si", ".shl", "d", "vvv"},
    {"psllv8si", ".shl", "d", "vvv"}, {"psrlv2di", ".ushr", "q", "vvv"}, {"psrlv4di", ".ushr", "q", "vvv"},
    {"psrlv4si", ".ushr", "d", "vvv"}, {"psrlv8si", ".ushr", "d", "vvv"}, {"psrav4si", ".shr", "d", "vvv"},
    {"psrav8si", ".shr", "d", "vvv"},
    {"cvtdq2ps", ".cvt", "ds", "vv"}, {"cvttps2dq", ".cvt", "sd", "vv"},
    {"cvtdq2pd256", ".cvt", "df", "yx"}, {"cvtps2pd256", ".cvt", "sf", "yx"},
    {"cvtpd2ps256", ".cvt", "fs", "xy"}, {"cvttpd2dq256", ".cvt", "fd", "xy"},
    {"cvtpd2dq256", "cvtpd2dq", "f", "xy"}, {"cvtps2dq256", "cvtps2dq", "s", "vv"},
    {"cvtss2sd", ".cvt0", "f", "vvv"}, {"cvtsd2ss", ".cvt0", "s", "vvv"},
    {"comieq", ".comi", "s", "ivv="}, {"comilt", ".comi", "s", "ivv<"}, {"comile", ".comi", "s", "ivv{"},
    {"comigt", ".comi", "s", "ivv>"}, {"comige", ".comi", "s", "ivv}"}, {"comineq", ".comi", "s", "ivv!"},
    {"ucomieq", ".comi", "s", "ivv="}, {"ucomilt", ".comi", "s", "ivv<"}, {"ucomile", ".comi", "s", "ivv{"},
    {"ucomigt", ".comi", "s", "ivv>"}, {"ucomige", ".comi", "s", "ivv}"}, {"ucomineq", ".comi", "s", "ivv!"},
    {"comisdeq", ".comi", "f", "ivv="}, {"comisdlt", ".comi", "f", "ivv<"}, {"comisdle", ".comi", "f", "ivv{"},
    {"comisdgt", ".comi", "f", "ivv>"}, {"comisdge", ".comi", "f", "ivv}"}, {"comisdneq", ".comi", "f", "ivv!"},
    {"ucomisdeq", ".comi", "f", "ivv="}, {"ucomisdlt", ".comi", "f", "ivv<"}, {"ucomisdle", ".comi", "f", "ivv{"},
    {"ucomisdgt", ".comi", "f", "ivv>"}, {"ucomisdge", ".comi", "f", "ivv}"}, {"ucomisdneq", ".comi", "f", "ivv!"},
    {"cmpeqps", ".cmp", "s", "vvv="}, {"cmpltps", ".cmp", "s", "vvv<"}, {"cmpleps", ".cmp", "s", "vvv{"},
    {"cmpgtps", ".cmp", "s", "vvv>"}, {"cmpgeps", ".cmp", "s", "vvv}"}, {"cmpneqps", ".cmp", "s", "vvv!"},
    {"cmpnltps", ".cmp", "s", "vvv1"}, {"cmpnleps", ".cmp", "s", "vvv2"}, {"cmpngtps", ".cmp", "s", "vvv3"},
    {"cmpngeps", ".cmp", "s", "vvv4"}, {"cmpordps", ".cmp", "s", "vvvo"}, {"cmpunordps", ".cmp", "s", "vvvu"},
    {"cmpeqpd", ".cmp", "f", "vvv="}, {"cmpltpd", ".cmp", "f", "vvv<"}, {"cmplepd", ".cmp", "f", "vvv{"},
    {"cmpgtpd", ".cmp", "f", "vvv>"}, {"cmpgepd", ".cmp", "f", "vvv}"}, {"cmpneqpd", ".cmp", "f", "vvv!"},
    {"cmpnltpd", ".cmp", "f", "vvv1"}, {"cmpnlepd", ".cmp", "f", "vvv2"}, {"cmpngtpd", ".cmp", "f", "vvv3"},
    {"cmpngepd", ".cmp", "f", "vvv4"}, {"cmpordpd", ".cmp", "f", "vvvo"}, {"cmpunordpd", ".cmp", "f", "vvvu"},
    {"cmpeqss", ".cmp0", "s", "vvv="}, {"cmpltss", ".cmp0", "s", "vvv<"}, {"cmpless", ".cmp0", "s", "vvv{"},
    {"cmpneqss", ".cmp0", "s", "vvv!"}, {"cmpnltss", ".cmp0", "s", "vvv1"}, {"cmpnless", ".cmp0", "s", "vvv2"},
    {"cmpordss", ".cmp0", "s", "vvvo"}, {"cmpunordss", ".cmp0", "s", "vvvu"},
    {"cmpeqsd", ".cmp0", "f", "vvv="}, {"cmpltsd", ".cmp0", "f", "vvv<"}, {"cmplesd", ".cmp0", "f", "vvv{"},
    {"cmpneqsd", ".cmp0", "f", "vvv!"}, {"cmpnltsd", ".cmp0", "f", "vvv1"}, {"cmpnlesd", ".cmp0", "f", "vvv2"},
    {"cmpordsd", ".cmp0", "f", "vvvo"}, {"cmpunordsd", ".cmp0", "f", "vvvu"},
    {"vec_ext_v16qi", ".lane", "b", "ivk"}, {"vec_ext_v8hi", ".lane", "W", "ivk"}, {"vec_ext_v4si", ".lane", "d", "ivk"},
    {"vec_ext_v2di", ".lane", "q", "lvk"}, {"vec_ext_v4sf", ".lane", "s", "Fvk"},
    {"vec_set_v16qi", ".setlane", "b", "vvik"}, {"vec_set_v8hi", ".setlane", "w", "vvik"},
    {"vec_set_v4si", ".setlane", "d", "vvik"}, {"vec_set_v2di", ".setlane", "q", "vvlk"},
    {"blendvps", ".blendv", "s", "vvvv"}, {"blendvpd", ".blendv", "f", "vvvv"}, {"pblendvb", ".blendv", "b", "vvvv"},
    {"pbroadcastb", ".splat", "b", "Mx"}, {"pbroadcastw", ".splat", "w", "Mx"}, {"pbroadcastd", ".splat", "d", "Mx"},
    {"pbroadcastq", ".splat", "q", "Mx"}, {"vbroadcastss_ps", ".splat", "s", "Mx"}, {"vbroadcastsd_pd256", ".splat", "f", "yx"},
    {"vbroadcastss", ".splatp", "s", "xp"}, {"vbroadcastss256", ".splatp", "s", "yp"}, {"vbroadcastsd256", ".splatp", "f", "yp"},
    {"vbroadcastf128_ps256", ".bcast128", "s", "yp"}, {"vbroadcastf128_pd256", ".bcast128", "f", "yp"},
    {"vbroadcastsi256", ".bcastv", "q", "yx"},
    {"vfmaddps", ".fma", "s", "vvvv"}, {"vfmaddpd", ".fma", "f", "vvvv"}, {"vfmsubps", ".fms", "s", "vvvv"},
    {"vfmsubpd", ".fms", "f", "vvvv"}, {"vfnmaddps", ".fnma", "s", "vvvv"}, {"vfnmaddpd", ".fnma", "f", "vvvv"},
    {"vfnmsubps", ".fnms", "s", "vvvv"}, {"vfnmsubpd", ".fnms", "f", "vvvv"},
    {"vfmaddsubps", ".fmas", "s", "vvvv"}, {"vfmaddsubpd", ".fmas", "f", "vvvv"},
    {"vfmsubaddps", ".fmsa", "s", "vvvv"}, {"vfmsubaddpd", ".fmsa", "f", "vvvv"},
    {"vfmaddss3", ".fma0", "s", "vvvv"}, {"vfmaddsd3", ".fma0", "f", "vvvv"}, {"vfmsubss3", ".fms0", "s", "vvvv"},
    {"vfmsubsd3", ".fms0", "f", "vvvv"}, {"vfnmaddss3", ".fnma0", "s", "vvvv"}, {"vfnmaddsd3", ".fnma0", "f", "vvvv"},
    {"vfnmsubss3", ".fnms0", "s", "vvvv"}, {"vfnmsubsd3", ".fnms0", "f", "vvvv"},
    // shuffles with constant lanes
    {"shufps", ".shufps", "s", "vvvk"}, {"shufpd", ".shufpd", "f", "vvvk"}, {"pshufd", ".pshufd", "d", "vvk"},
    {"pshuflw", ".pshuflw", "w", "vvk"}, {"pshufhw", ".pshufhw", "w", "vvk"},
    {"unpcklps", ".unpckl", "s", "vvv"}, {"unpckhps", ".unpckh", "s", "vvv"}, {"unpcklpd", ".unpckl", "f", "vvv"},
    {"unpckhpd", ".unpckh", "f", "vvv"}, {"punpcklbw", ".unpckl", "b", "vvv"}, {"punpckhbw", ".unpckh", "b", "vvv"},
    {"punpcklwd", ".unpckl", "w", "vvv"}, {"punpckhwd", ".unpckh", "w", "vvv"}, {"punpckldq", ".unpckl", "d", "vvv"},
    {"punpckhdq", ".unpckh", "d", "vvv"}, {"punpcklqdq", ".unpckl", "q", "vvv"}, {"punpckhqdq", ".unpckh", "q", "vvv"},
    {"movss", ".move0", "s", "vvv"}, {"movsd", ".move0", "f", "vvv"}, {"movhlps", ".movhlps", "s", "vvv"},
    {"movlhps", ".movlhps", "s", "vvv"}, {"movshdup", ".movshdup", "s", "vv"}, {"movsldup", ".movsldup", "s", "vv"},
    {"movddup256", ".movddup", "f", "vv"}, {"movq", ".movq", "q", "vv"},
    {"palignr", ".palignr", "B", "vvvk"}, {"pslldqi", ".pslldq", "B", "vvk"}, {"psrldqi", ".psrldq", "B", "vvk"},
    {"blendps", ".blend", "s", "vvvk"}, {"blendpd", ".blend", "f", "vvvk"}, {"pblendw", ".blend", "w", "vvvk"},
    {"pblendd", ".blend", "d", "vvvk"},
    {"vperm2f128_ps256", ".perm2", "s", "vvvk"}, {"vperm2f128_pd256", ".perm2", "f", "vvvk"},
    {"vperm2f128_si256", ".perm2", "d", "vvvk"}, {"permti256", ".perm2", "q", "vvvk"},
    {"vpermilps", ".vpermil", "s", "vvk"}, {"vpermilpd", ".vpermil", "f", "vvk"},
    {"permdf256", ".permq", "f", "vvk"}, {"permdi256", ".permq", "q", "vvk"},
    {"vextractf128_ps256", ".ext128", "s", "xyk"}, {"vextractf128_pd256", ".ext128", "f", "xyk"},
    {"vextractf128_si256", ".ext128", "d", "xyk"}, {"extract128i256", ".ext128", "q", "xyk"},
    {"vinsertf128_ps256", ".ins128", "s", "yyxk"}, {"vinsertf128_pd256", ".ins128", "f", "yyxk"},
    {"vinsertf128_si256", ".ins128", "d", "yyxk"}, {"insert128i256", ".ins128", "q", "yyxk"},
    {"ps256_ps", ".zext", "s", "yx"}, {"pd256_pd", ".zext", "f", "yx"}, {"si256_si", ".zext", "d", "yx"},
    {"ps_ps256", ".lo128", "s", "xy"}, {"pd_pd256", ".lo128", "f", "xy"}, {"si_si256", ".lo128", "d", "xy"},
    // memory
    {"loadhps", ".loadh", "q", "vvp"}, {"loadlps", ".loadl", "q", "vvp"}, {"storehps", ".storeh", "q", "0pv"},
    {"storelps", ".storel", "q", "0pv"}, {"lddqu", ".load", "B", "xp"}, {"lddqu256", ".load", "B", "yp"},
    {"movntdqa", ".load", "q", "xp"}, {"movntdqa256", ".load", "q", "yp"},
    {"movntps", ".store", "s", "0pv"}, {"movntpd", ".store", "f", "0pv"}, {"movntdq", ".store", "q", "0pv"},
    {"movntps256", ".store", "s", "0pv"}, {"movntpd256", ".store", "f", "0pv"}, {"movntdq256", ".store", "q", "0pv"},
    {"movnti", ".storei", "d", "0pi"}, {"movnti64", ".storei", "q", "0pl"},
    {"maskloadps", ".maskld", "s", "vpv"}, {"maskloadpd", ".maskld", "f", "vpv"}, {"maskloadd", ".maskld", "d", "vpv"},
    {"maskloadq", ".maskld", "q", "vpv"}, {"maskstoreps", ".maskst", "s", "0pvv"}, {"maskstorepd", ".maskst", "f", "0pvv"},
    {"maskstored", ".maskst", "d", "0pvv"}, {"maskstoreq", ".maskst", "q", "0pvv"},
    {"maskmovdqu", ".maskmov", "b", "0vvp"},
    // no effect, or the instruction as inline assembly
    {"vzeroupper", ".nop", "q", "0"}, {"vzeroall", ".nop", "q", "0"},
    {"sfence", ".asm", "sfence", "0"}, {"lfence", ".asm", "lfence", "0"}, {"mfence", ".asm", "mfence", "0"},
    {"pause", ".asm", "pause", "0"}, {"clflush", ".asmp", "clflush (%0)", "0p"},
    {"ldmxcsr", ".mxcsr", "ldmxcsr", "0i"}, {"stmxcsr", ".mxcsr", "stmxcsr", "i"},
    {"prefetch", ".nop", "q", "0pkk"},
};

// the anvil vector type of lanes l (a lane letter) and size bytes
static av_type xvt(char l, int64_t size)
{
    static char const k[] = "bBwWdDqQsf";
    static const av_type e[] = {AV_I8, AV_U8, AV_I16, AV_U16, AV_I32, AV_I32, AV_I64, AV_I64, AV_F32, AV_F64};
    int i = 0;
    while (k[i] && k[i] != l) i++;
    av_type et = k[i] ? e[i] : AV_I64;
    return av_vector(M, et, (int32_t)(size / av_sizeof(M, et)));
}

static Map xres;   // builtin call -> size of its vector result

static int64_t xsize(cp_node *a)
{
    if (isvec(a->ty)) return ST(a->ty)->size;
    return (int64_t)(intptr_t)mapget(&xres, a);
}

static av_val xret(av_val v, cp_node *e, int64_t size)
{
    mapput(&xres, e, (void *)(intptr_t)size);
    av_val r = av_local(F, av_opaque(M, size, 16));
    av_store(F, r, v);
    return r;
}

static int xconst(cp_node *a, int64_t *v)
{
    while (a && a->kind == CP_E_CAST) a = a->a;
    return a && a->isconst == 1 && cp_constint(a, v);
}

// __has_builtin of __builtin_ia32_<base>: x86builtin's table (with or
// without a final 128 or 256) and its scalar ones; scalar only: those
// alone (no vectors: Windows)
static int x86known(cp_str base, int scalaronly)
{
    static char const *const scalar[] = {"bextr_u32", "bextr_u64", "bsrdi", "bsrsi", "bzhi_di", "bzhi_si",
        "lzcnt_u16", "lzcnt_u32", "lzcnt_u64", "tzcnt_u16", "tzcnt_u32", "tzcnt_u64", "rdpmc", "rdtsc", "rdtscp",
        "readeflags_u32", "readeflags_u64", "writeeflags_u32", "writeeflags_u64", "rolhi", "rolqi", "rorhi",
        "rorqi", "pause", 0};
    static char const *const prefix[] = {"addcarryx_", "crc32", "pdep_", "pext_", "sbb_", "gather", "pcmpestr", 0};
    for (int i = 0; scalar[i]; i++) if (cp_equals(base, cp_cstr((char *)scalar[i]))) return 1;
    for (int i = 0; prefix[i] && (!scalaronly || i < 5); i++) if (startswith(base, prefix[i])) return 1;
    if (scalaronly) return 0;
    for (int pass = 0; pass < 2; pass++) {
        cp_str k = base;
        if (pass) {
            if (k.len < 4 || (memcmp(k.data + k.len - 3, "128", 3) && memcmp(k.data + k.len - 3, "256", 3))) break;
            k.len -= 3;
        }
        for (size_t i = 0; i < sizeof x86b / sizeof x86b[0]; i++) if (cp_equals(k, cp_cstr((char *)x86b[i].name))) return 1;
    }
    return 0;
}

static av_val x86builtin(cp_node *e, cp_str name, int *done)
{
    cp_str base = {name.data + 15, name.len - 15};
    int big = 0;
    char key[64];
    if (base.len <= 0 || base.len >= 60) return AV_NONE;
    const X86B *b = 0;
    for (int pass = 0; pass < 2 && !b; pass++) {   // the whole name, then without 128 or 256
        ptrdiff_t n = base.len;
        if (pass) {
            if (n < 4 || (memcmp(base.data + n - 3, "128", 3) && memcmp(base.data + n - 3, "256", 3))) break;
            big = base.data[n - 3] == '2';
            n -= 3;
        }
        memcpy(key, base.data, (size_t)n);
        key[n] = 0;
        for (size_t i = 0; i < sizeof x86b / sizeof x86b[0] && !b; i++) if (!strcmp(x86b[i].name, key)) b = &x86b[i];
    }
    {   // the scalar ones (ia32intrin.h, bmi, bmi2, lzcnt, adx)
        cp_node *g[4] = {0};
        int ng = 0;
        for (cp_node *a = e->list; a && ng < 4; a = a->next) g[ng++] = a;
        int w64 = strstr(key, "di") || strstr(key, "u64") || strstr(key, "_di") ? 1 : 0;
        av_type it = w64 ? AV_I64 : AV_I32;
        #define ARG(i) (g[i] ? mcvt(rval(g[i]), mt(g[i]->ty, g[i]), (MT){it, 1}) : I32(0))
        if (!strcmp(key, "bsrsi") || !strcmp(key, "bsrdi")) {
            *done = 1;
            return av_cast(F, AV_I32, av_sub(F, av_int(F, it, w64 ? 63 : 31), av_clz(F, ARG(0))));
        }
        if (!strcmp(key, "lzcnt_u32") || !strcmp(key, "lzcnt_u64") || !strcmp(key, "tzcnt_u32") || !strcmp(key, "tzcnt_u64")) {
            *done = 1;
            return key[0] == 'l' ? av_clz(F, ARG(0)) : av_ctz(F, ARG(0));
        }
        if (!strcmp(key, "lzcnt_u16") || !strcmp(key, "tzcnt_u16")) {
            *done = 1;
            av_val x = av_and(F, ARG(0), I32(0xffff));
            if (key[0] == 'l') return av_cast(F, AV_U16, av_sub(F, av_clz(F, x), I32(16)));
            return av_cast(F, AV_U16, av_ctz(F, av_or(F, x, I32(0x10000))));
        }
        if (!strcmp(key, "bzhi_si") || !strcmp(key, "bzhi_di") || !strcmp(key, "bextr_u32") || !strcmp(key, "bextr_u64")) {
            // bzhi: the bits below n; bextr: len bits from start (both counts modulo 256)
            *done = 1;
            int bz = key[1] == 'z', bits = w64 ? 64 : 32;
            av_val x = ARG(0), c = ARG(1);
            av_val start = bz ? av_int(F, it, 0) : av_and(F, c, av_int(F, it, 255));
            av_val len = av_and(F, bz ? c : av_ushr(F, c, av_int(F, it, 8)), av_int(F, it, 255));
            av_val r = av_var(F, it);
            av_set(F, r, av_int(F, it, 0));
            av_if(F, av_ult(F, start, av_int(F, it, bits)));
                av_set(F, r, av_ushr(F, x, start));
                av_if(F, av_ult(F, len, av_int(F, it, bits)));
                    av_set(F, r, av_and(F, r, av_sub(F, av_shl(F, av_int(F, it, 1), len), av_int(F, it, 1))));
                av_end(F);
            av_end(F);
            return r;
        }
        if (!strncmp(key, "pdep_", 5) || !strncmp(key, "pext_", 5)) {
            *done = 1;
            av_val r = av_var(F, it);
            av_asmop out = {AV_S("=r"), r}, in[2] = {{AV_S("r"), ARG(0)}, {AV_S("r"), ARG(1)}};
            av_inlineasm(F, key[1] == 'd' ? AV_S("pdep %2, %1, %0") : AV_S("pext %2, %1, %0"), 1, &out, 2, in, AV_S(""));
            return r;
        }
        if (!strncmp(key, "pcmpestr", 8) && ng == 4) {   // (a, la, b, lb, imm): as inline assembly
            cp_node *g4 = g[3]->next;
            int64_t k;
            if (!g4 || !xconst(g4, &k)) return AV_NONE;
            *done = 1;
            av_type vt = av_vector(M, AV_I8, 16);
            av_val a = av_load(F, vt, rval(g[0])), bv = av_load(F, vt, rval(g[2]));
            av_val la = mcvt(rval(g[1]), mt(g[1]->ty, g[1]), (MT){AV_I32, 0}), lb = mcvt(rval(g[3]), mt(g[3]->ty, g[3]), (MT){AV_I32, 0});
            char c = key[8] == 'm' ? 'm' : !key[9] || key[9] == '1' ? 'i' : key[9];   // pcmpestri(128), pcmpestria...
            av_val r = av_var(F, c == 'm' ? vt : AV_I32);
            char const *cc = c == 'a' ? "a" : c == 'c' ? "c" : c == 'o' ? "o" : c == 's' ? "s" : "z";
            char txt[96];
            if (c == 'm') snprintf(txt, sizeof txt, "pcmpestrm $%d, %%2, %%1", (int)(k & 255));
            else if (c == 'i') snprintf(txt, sizeof txt, "pcmpestri $%d, %%2, %%1", (int)(k & 255));
            else snprintf(txt, sizeof txt, "pcmpestri $%d, %%2, %%1\n\tset%s %%b0\n\tmovzbl %%b0, %%k0", (int)(k & 255), cc);
            av_asmop out = {c == 'm' ? AV_S("=Yz") : c == 'i' ? AV_S("=c") : AV_S("=q"), r};
            av_asmop in[4] = {{AV_S("x"), a}, {AV_S("x"), bv}, {AV_S("a"), la}, {AV_S("d"), lb}};
            av_inlineasm(F, avs(txt), 1, &out, 4, in, c == 'i' || c == 'm' ? AV_S("cc") : AV_S("cc,rcx"));
            if (c == 'm') return xret(r, e, 16);
            return r;
        }
        if (!strncmp(key, "crc32", 5)) {
            *done = 1;
            char c = key[5] == 'q' ? 'b' : key[5] == 'h' ? 'w' : key[5] == 's' ? 'l' : 'q';
            av_type vt = c == 'q' ? AV_I64 : AV_I32;
            av_val r = av_var(F, vt), v = mcvt(rval(g[1]), mt(g[1]->ty, g[1]), (MT){vt, 1});
            av_set(F, r, mcvt(rval(g[0]), mt(g[0]->ty, g[0]), (MT){vt, 1}));
            av_asmop out = {AV_S("+r"), r}, in = {AV_S("r"), v};
            char const *txt = c == 'b' ? "crc32b %b1, %k0" : c == 'w' ? "crc32w %w1, %k0" : c == 'l' ? "crc32l %k1, %k0" : "crc32q %q1, %q0";
            av_inlineasm(F, avs(txt), 1, &out, 1, &in, AV_S(""));
            return r;
        }
        if (!strcmp(key, "rdtsc") || !strcmp(key, "rdtscp") || !strcmp(key, "rdpmc")) {
            *done = 1;
            av_val lo = av_var(F, AV_I64), hi = av_var(F, AV_I64), cx = av_var(F, AV_I64);
            av_asmop out[3] = {{AV_S("=a"), lo}, {AV_S("=d"), hi}, {AV_S("=c"), cx}};
            av_asmop in = {AV_S("c"), key[2] == 'p' ? ARG(0) : I32(0)};
            av_inlineasm(F, avs(key), key[2] == 'p' ? 2 : 3, out, key[2] == 'p' ? 1 : 0, &in, AV_S(""));
            if (!strcmp(key, "rdtscp")) av_store(F, rval(g[0]), av_cast(F, AV_I32, cx));
            return av_or(F, av_shl(F, hi, I64(32)), av_and(F, lo, I64(0xffffffff)));
        }
        if (!strcmp(key, "readeflags_u64") || !strcmp(key, "readeflags_u32")) {
            *done = 1;
            av_val r = av_var(F, AV_I64);
            av_asmop out = {AV_S("=r"), r};
            av_inlineasm(F, AV_S("pushfq\n\tpop %0"), 1, &out, 0, 0, AV_S(""));
            return r;
        }
        if (!strcmp(key, "writeeflags_u64") || !strcmp(key, "writeeflags_u32")) {
            *done = 1;
            av_asmop in = {AV_S("r"), mcvt(rval(g[0]), mt(g[0]->ty, g[0]), (MT){AV_I64, 1})};
            av_inlineasm(F, AV_S("push %0\n\tpopfq"), 0, 0, 1, &in, AV_S("cc"));
            return I32(0);
        }
        if (!strcmp(key, "rolqi") || !strcmp(key, "rolhi") || !strcmp(key, "rorqi") || !strcmp(key, "rorhi")) {
            *done = 1;
            int bits = key[3] == 'q' ? 8 : 16;
            av_val x = av_and(F, mcvt(rval(g[0]), mt(g[0]->ty, g[0]), (MT){AV_I32, 1}), I32(bits == 8 ? 0xff : 0xffff));
            av_val n = av_and(F, mcvt(rval(g[1]), mt(g[1]->ty, g[1]), (MT){AV_I32, 1}), I32(bits - 1));
            av_val l = key[1] == 'o' && key[2] == 'l' ? n : av_and(F, av_sub(F, I32(bits), n), I32(bits - 1));
            av_val r = av_or(F, av_shl(F, x, l), av_ushr(F, x, av_sub(F, I32(bits), l)));
            return av_cast(F, bits == 8 ? AV_U8 : AV_U16, r);
        }
        if (!strncmp(key, "addcarryx_", 10) || !strncmp(key, "sbb_", 4)) {   // (c, a, b, out): the carry out
            *done = 1;
            int sub = key[0] == 's';
            av_val c = av_and(F, mcvt(rval(g[0]), mt(g[0]->ty, g[0]), (MT){it, 1}), av_int(F, it, 1));
            av_val x = ARG(1), y = ARG(2), o1, o2;
            av_val r = sub ? av_usubo(F, x, y, &o1) : av_uaddo(F, x, y, &o1);
            r = sub ? av_usubo(F, r, c, &o2) : av_uaddo(F, r, c, &o2);
            av_store(F, rval(g[3]), r);
            return av_cast(F, AV_U8, av_or(F, o1, o2));
        }
        #undef ARG
    }
    if (!b && !strncmp(key, "gather", 6) && (key[6] == 's' || key[6] == 'd') && key[7] == 'i' && key[8] == 'v') {
        // gathers: lane by lane, where the mask's lane has the sign set
        cp_node *g[5] = {0};
        int ng = 0;
        for (cp_node *a = e->list; a && ng < 5; a = a->next) g[ng++] = a;
        int64_t scale;
        if (ng != 5 || !xconst(g[4], &scale)) return AV_NONE;
        *done = 1;
        int n = key[9] - '0';
        char ek = key[10];   // d f64, i i64 or i32, s f32
        int wide = key[11] == 'f' ? key[10] == 'd' : key[10] == 'd';   // 2df/4df: f64; 2di/4di: i64
        av_type et = key[11] == 'f' ? (ek == 'd' ? AV_F64 : AV_F32) : (ek == 'd' ? AV_I64 : AV_I32);
        (void)wide;
        int64_t es = av_sizeof(M, et), rs = n * es < 16 ? 16 : n * es;
        int dix = key[6] == 'd';   // 64-bit indices
        av_type rt = av_vector(M, et, (int32_t)(rs / es));
        av_type it = dix ? AV_I64 : AV_I32;
        int64_t isz = xsize(g[2]);
        av_type ivt = av_vector(M, it, (int32_t)(isz / av_sizeof(M, it)));
        av_type mt2 = av_vector(M, es == 8 ? AV_I64 : AV_I32, (int32_t)(rs / es));
        av_val acc = av_var(F, rt), base = rval(g[1]);
        av_set(F, acc, av_load(F, rt, rval(g[0])));
        av_val idx = av_load(F, ivt, rval(g[2])), mk = av_load(F, mt2, rval(g[3]));
        for (int i = 0; i < n; i++) {
            av_if(F, av_lt(F, av_lane(F, mk, i), av_int(F, es == 8 ? AV_I64 : AV_I32, 0)));
                av_val off = av_mul(F, av_cast(F, AV_I64, av_lane(F, idx, i)), I64(scale));
                av_set(F, acc, av_setlane(F, acc, i, av_load(F, et, av_add(F, base, off))));
            av_end(F);
        }
        for (int i = n; i < rs / es; i++) av_set(F, acc, av_setlane(F, acc, i, et == AV_F32 ? av_float(F, AV_F32, 0) : av_int(F, et, 0)));
        return xret(acc, e, rs);
    }
    if (!b) return AV_NONE;
    *done = 1;
    cp_node *arg[4] = {0};
    int na = 0;
    for (cp_node *a = e->list; a && na < 4; a = a->next) arg[na++] = a;
    char const *sig = b->sig;
    char l = b->lanes[0];
    int nsig = 0;
    while (sig[1 + nsig] && strchr("vxyMikpFGl", sig[1 + nsig])) nsig++;
    if (na != nsig) {
        error(e, "%.*s: %d arguments, %d wanted", (int)name.len, name.data, na, nsig);
        return I32(0);
    }
    // the operands: vectors loaded, integers converted, constants read
    av_val v[4] = {AV_NONE, AV_NONE, AV_NONE, AV_NONE};
    int64_t k[4] = {0}, sz[4] = {0};
    for (int i = 0; i < na; i++) {
        char c = sig[1 + i];
        if (c == 'v' || c == 'x' || c == 'y' || c == 'M') {
            sz[i] = c == 'x' || c == 'M' ? 16 : c == 'y' ? 32 : xsize(arg[i]);
            if (sz[i] != 16 && sz[i] != 32) sz[i] = 16;
            v[i] = av_load(F, xvt(l, sz[i]), rval(arg[i]));
        } else if (c == 'k') {
            if (!xconst(arg[i], &k[i])) {
                error(arg[i], "%.*s needs a constant", (int)name.len, name.data);
                return I32(0);
            }
        } else if (c == 'p') {
            v[i] = cvt(rval(arg[i]), arg[i]->ty, 0, arg[i]);
        } else {
            av_type t = c == 'l' ? AV_I64 : c == 'F' ? AV_F32 : c == 'G' ? AV_F64 : AV_I32;
            av_val x = rval(arg[i]);
            v[i] = arg[i]->ty ? mcvt(x, mt(arg[i]->ty, arg[i]), (MT){t, 0}) : x;
        }
    }
    char rs = sig[0];
    int64_t rsz = rs == 'x' ? 16 : rs == 'y' ? 32 : rs == 'M' ? (big ? 32 : 16) : sz[0];
    av_type vt = xvt(l, rsz);
    char const *op = b->op;
    char cm = sig[1 + nsig];   // a comparison, after the arguments
    av_val r = AV_NONE;
    if (op[0] != '.') {   // one instruction
        av_type t = rs == 'i' ? AV_I32 : rs == 'l' ? AV_I64 : vt;
        int imm = 0, n = 0;
        av_val ops[2];
        for (int i = 0; i < na; i++) {
            if (sig[1 + i] == 'k') imm = (int)k[i];
            else ops[n++] = v[i];
        }
        if (cm == '=') ops[n++] = ops[0];   // rcpss a: rcpss a, a
        if (cm == ':') { av_val x = ops[0]; ops[0] = ops[1]; ops[1] = x; }   // vpermps: the indices first
        r = av_x86(F, avs(op), t, n, ops, imm);
        if (rs == 'i' || rs == 'l') return r;
        return xret(r, e, rsz);
    }
    op++;
    int n = (int)(rsz / (l == 'b' || l == 'B' ? 1 : l == 'w' || l == 'W' ? 2 : l == 'd' || l == 'D' || l == 's' ? 4 : 8));
    int32_t ix[64];
    if (!strcmp(op, "nop")) return I32(0);
    if (!strcmp(op, "asm") || !strcmp(op, "asmp")) {
        av_asmop in = {AV_S("r"), v[0]};
        av_inlineasm(F, avs(b->lanes), 0, 0, op[3] ? 1 : 0, &in, AV_S("memory"));
        return I32(0);
    }
    if (!strcmp(op, "mxcsr")) {
        av_val cell = av_local(F, AV_I32);
        if (b->lanes[0] == 'l') av_store(F, cell, v[0]);
        av_asmop m = {AV_S("m"), cell};
        av_inlineasm(F, b->lanes[0] == 'l' ? AV_S("ldmxcsr %0") : AV_S("stmxcsr %0"), 0, 0, 1, &m, AV_S("memory"));
        return b->lanes[0] == 'l' ? I32(0) : av_load(F, AV_I32, cell);
    }
    av_val x = v[0], y = v[1];
    if (!strcmp(op, "and")) r = av_and(F, x, y);
    else if (!strcmp(op, "andn")) r = av_and(F, av_not(F, av_bitcast(F, xvt('q', rsz), x)), av_bitcast(F, xvt('q', rsz), y)), r = av_bitcast(F, vt, r);
    else if (!strcmp(op, "or")) r = av_or(F, x, y);
    else if (!strcmp(op, "xor")) r = av_xor(F, x, y);
    else if (!strcmp(op, "max")) r = av_max(F, x, y);
    else if (!strcmp(op, "min")) r = av_min(F, x, y);
    else if (!strcmp(op, "umax")) r = av_umax(F, x, y);
    else if (!strcmp(op, "umin")) r = av_umin(F, x, y);
    else if (!strcmp(op, "sqrt")) r = av_sqrt(F, x);
    else if (!strcmp(op, "shl")) r = av_shl(F, x, y);
    else if (!strcmp(op, "shr")) r = av_shr(F, x, y);
    else if (!strcmp(op, "ushr")) r = av_ushr(F, x, y);
    else if (!strcmp(op, "shlx") || !strcmp(op, "shrx") || !strcmp(op, "ushrx")) {   // the count: the low quadword
        av_val c = av_lane(F, av_bitcast(F, xvt('q', 16), y), 0);
        r = op[0] == 's' && op[2] == 'l' ? av_shl(F, x, c) : op[0] == 's' ? av_shr(F, x, c) : av_ushr(F, x, c);
    } else if (!strcmp(op, "cvt")) {
        r = av_cast(F, xvt(b->lanes[1], rsz), x);
    } else if (!strcmp(op, "add0") || !strcmp(op, "sub0") || !strcmp(op, "mul0") || !strcmp(op, "div0")) {
        av_val a0 = av_lane(F, x, 0), b0 = av_lane(F, y, 0);
        av_val s = op[0] == 'a' ? av_add(F, a0, b0) : op[0] == 's' ? av_sub(F, a0, b0) : op[0] == 'm' ? av_mul(F, a0, b0) : av_div(F, a0, b0);
        r = av_setlane(F, x, 0, s);
    } else if (!strcmp(op, "sqrt0")) {
        r = av_setlane(F, x, 0, av_sqrt(F, av_lane(F, x, 0)));
    } else if (!strcmp(op, "cvt0")) {   // lane 0 of y converted into x
        r = av_setlane(F, x, 0, av_cast(F, l == 'f' ? AV_F64 : AV_F32, av_lane(F, av_bitcast(F, xvt(l == 'f' ? 's' : 'f', 16), y), 0)));
    } else if (!strcmp(op, "comi")) {
        av_val a0 = av_lane(F, x, 0), b0 = av_lane(F, y, 0);
        int c = cm == '=' ? AV_EQ : cm == '<' ? AV_LT : cm == '{' ? AV_LE : cm == '>' ? AV_GT : cm == '}' ? AV_GE : AV_NE;
        return av_cmp(F, c, a0, b0);
    } else if (!strcmp(op, "cmp") || !strcmp(op, "cmp0")) {
        int c, neg = 0, swap = 0;
        switch (cm) {
        case '=': c = AV_EQ; break; case '<': c = AV_LT; break; case '{': c = AV_LE; break;
        case '>': c = AV_GT; break; case '}': c = AV_GE; break; case '!': c = AV_NE; break;
        case '1': c = AV_LT; neg = 1; break; case '2': c = AV_LE; neg = 1; break;
        case '3': c = AV_GT; neg = 1; break; case '4': c = AV_GE; neg = 1; break;
        case 'o': c = AV_ORD; break; default: c = AV_UNO; break;
        }
        (void)swap;
        av_val m = av_cmp(F, c, x, y);
        if (neg) m = av_not(F, m);
        m = av_bitcast(F, vt, m);
        r = op[3] ? av_setlane(F, x, 0, av_lane(F, m, 0)) : m;
    } else if (!strcmp(op, "lane")) {
        int64_t i = k[1];
        av_val s = av_lane(F, x, (int32_t)(i & (n - 1)));
        return rs == 'F' ? s : rs == 'l' ? s : av_cast(F, AV_I32, s);
    } else if (!strcmp(op, "setlane")) {
        r = av_setlane(F, x, (int32_t)(k[2] & (n - 1)), y);
    } else if (!strcmp(op, "blendv")) {   // y where the mask's lane has its sign set
        av_type mt2 = xvt(l == 's' ? 'd' : l == 'f' ? 'q' : 'b', rsz);
        av_val mk = av_shr(F, av_bitcast(F, mt2, v[2]), av_int(F, AV_I32, l == 's' ? 31 : l == 'f' ? 63 : 7));
        r = av_select(F, mk, y, x);
    } else if (!strcmp(op, "splat")) {
        r = av_splat(F, vt, av_lane(F, x, 0));
    } else if (!strcmp(op, "splatp")) {
        r = av_splat(F, vt, av_load(F, l == 'f' ? AV_F64 : AV_F32, x));
    } else if (!strcmp(op, "bcast128") || !strcmp(op, "bcastv")) {
        av_val h = !strcmp(op, "bcastv") ? av_bitcast(F, xvt(l, 16), x) : av_load(F, xvt(l, 16), x);
        int m2 = n / 2;
        for (int i = 0; i < n; i++) ix[i] = i % m2;
        r = av_shuffle(F, h, AV_NONE, n, ix);
    } else if (!strncmp(op, "fm", 2) || !strncmp(op, "fn", 2)) {   // fused multiply-adds
        int lane0 = op[strlen(op) - 1] == '0';
        av_val a0 = x, b0 = y, c0 = v[2];
        if (lane0) { a0 = av_lane(F, x, 0); b0 = av_lane(F, y, 0); c0 = av_lane(F, c0, 0); }
        if (!strncmp(op, "fn", 2)) a0 = av_neg(F, a0);
        if ((!strncmp(op, "fms", 3) && strcmp(op, "fmsa")) || !strncmp(op, "fnms", 4)) c0 = av_neg(F, c0);
        if (!strcmp(op, "fmas") || !strcmp(op, "fmsa")) {   // odd lanes add (fmas) or subtract
            av_val nc = av_neg(F, c0);
            for (int i = 0; i < n; i++) ix[i] = (i & 1) == (op[3] == 's') ? i : i + n;
            c0 = av_shuffle(F, c0, nc, n, ix);
        }
        av_val s = av_fma(F, a0, b0, c0);
        r = lane0 ? av_setlane(F, x, 0, s) : s;
    } else if (!strcmp(op, "load")) {
        r = av_load(F, vt, x);
    } else if (!strcmp(op, "store") || !strcmp(op, "storei")) {
        av_store(F, x, y);
        return I32(0);
    } else if (!strcmp(op, "loadh") || !strcmp(op, "loadl")) {
        av_val q = av_load(F, AV_I64, y);
        r = av_bitcast(F, vt, av_setlane(F, av_bitcast(F, xvt('q', 16), x), op[4] == 'h', q));
        return xret(r, e, 16);
    } else if (!strcmp(op, "storeh") || !strcmp(op, "storel")) {
        av_store(F, x, av_lane(F, av_bitcast(F, xvt('q', 16), y), op[5] == 'h'));
        return I32(0);
    } else if (!strcmp(op, "maskld") || !strcmp(op, "maskst") || !strcmp(op, "maskmov")) {
        // lane by lane: only the lanes whose mask has the sign set are touched
        av_val p = !strcmp(op, "maskmov") ? v[2] : x, mk = y;
        av_val val = !strcmp(op, "maskst") ? v[2] : !strcmp(op, "maskmov") ? x : AV_NONE;
        int64_t vs = sz[1];
        int m2 = (int)(vs / (l == 'b' ? 1 : l == 's' || l == 'd' ? 4 : 8));
        av_type it = l == 'b' ? AV_I8 : l == 's' || l == 'd' ? AV_I32 : AV_I64;
        av_type lt = l == 's' ? AV_F32 : l == 'f' ? AV_F64 : it;
        av_val mi = av_bitcast(F, av_vector(M, it, m2), mk);
        av_val acc = av_var(F, xvt(l, vs));
        if (!strcmp(op, "maskld")) av_set(F, acc, av_splat(F, xvt(l, vs), lt == AV_F32 ? av_float(F, AV_F32, 0) : lt == AV_F64 ? av_float(F, AV_F64, 0) : av_int(F, lt, 0)));
        for (int i = 0; i < m2; i++) {
            av_if(F, av_lt(F, av_lane(F, mi, i), av_int(F, it, 0)));
                av_val at = av_add(F, p, I64(i * av_sizeof(M, lt)));
                if (!strcmp(op, "maskld")) av_set(F, acc, av_setlane(F, acc, i, av_load(F, lt, at)));
                else av_store(F, at, av_lane(F, val, i));
            av_end(F);
        }
        if (strcmp(op, "maskld")) return I32(0);
        return xret(acc, e, vs);
    } else {   // shuffles: the indices from the operation and the constant
        int64_t c = 0;
        for (int i = 0; i < na; i++) if (sig[1 + i] == 'k') c = k[i];
        int two = 0, half = 16 / (int)(rsz / n), nl = n;   // half: lanes per 128 bits
        av_val sx = x, sy = AV_NONE;
        for (int i = 0; i < nl; i++) {
            int lane = i % half, blk = i / half * half;   // within its 128 bits
            int s = 0, j = i;   // source (0 x, 1 y) and its lane
            if (!strcmp(op, "shufps")) { s = lane >= 2; j = blk + (int)(c >> 2*lane & 3); }
            else if (!strcmp(op, "shufpd")) { s = lane; j = blk + (int)(c >> i & 1); }
            else if (!strcmp(op, "pshufd")) j = blk + (int)(c >> 2*lane & 3);
            else if (!strcmp(op, "pshuflw")) j = blk + (lane < 4 ? (int)(c >> 2*lane & 3) : lane);
            else if (!strcmp(op, "pshufhw")) j = blk + (lane >= 4 ? 4 + (int)(c >> 2*(lane - 4) & 3) : lane);
            else if (!strcmp(op, "unpckl")) { s = lane & 1; j = blk + lane / 2; }
            else if (!strcmp(op, "unpckh")) { s = lane & 1; j = blk + half / 2 + lane / 2; }
            else if (!strcmp(op, "move0")) { s = i == 0; j = i; }
            else if (!strcmp(op, "movhlps")) { s = i < 2; j = i < 2 ? i + 2 : i; }
            else if (!strcmp(op, "movlhps")) { s = i >= 2; j = i < 2 ? i : i - 2; }
            else if (!strcmp(op, "movshdup")) j = i | 1;
            else if (!strcmp(op, "movsldup")) j = i & ~1;
            else if (!strcmp(op, "movddup")) j = i & ~1;
            else if (!strcmp(op, "movq")) { j = i == 0 ? 0 : -1; }
            else if (!strcmp(op, "palignr")) {   // bytes of the pair y:x (y low), shifted right by c
                int64_t sh = c / 8 + lane;   // the builtin counts bits
                s = sh < half ? 1 : 0;
                j = sh >= 2*half ? -1 : blk + (int)(sh % half);
            } else if (!strcmp(op, "pslldq")) { int64_t sh = lane - c / 8; j = sh < 0 ? -1 : blk + (int)sh; }
            else if (!strcmp(op, "psrldq")) { int64_t sh = lane + c / 8; j = sh >= half ? -1 : blk + (int)sh; }
            else if (!strcmp(op, "blend")) { s = (int)(c >> (i % 8) & 1); j = i; }
            else if (!strcmp(op, "perm2")) {   // 128-bit halves picked from x:y, or zero
                int sel = (int)(c >> (i < half ? 0 : 4) & 15);
                s = sel >> 1 & 1;
                j = sel & 8 ? -1 : (sel & 1) * half + lane;
            } else if (!strcmp(op, "vpermil")) j = blk + (int)(half == 4 ? c >> 2*lane & 3 : c >> i & 1);
            else if (!strcmp(op, "permq")) j = (int)(c >> 2*i & 3);
            else if (!strcmp(op, "ext128")) j = (int)(c & 1) * nl + i;
            else if (!strcmp(op, "ins128")) {
                int up = i >= nl / 2;
                s = up == (int)(c & 1);
                j = s ? i % (nl / 2) : i;
            } else if (!strcmp(op, "zext")) j = i < nl / 2 ? i : -1;
            else if (!strcmp(op, "lo128")) j = i;
            else { error(e, "builtin %.*s is not supported", (int)name.len, name.data); return I32(0); }
            if (s) two = 1;
            ix[i] = j < 0 ? -1 : s ? j + 64 : j;
        }
        if (!strcmp(op, "palignr")) { sx = x; sy = y; }
        int nx = (int)(sz[0] / (rsz / n));   // lanes of the first source
        if (two) sy = y;
        if (two && !strcmp(op, "ins128")) {   // y has half as many lanes: widened with zeros
            int32_t wx[32];
            for (int i = 0; i < nx; i++) wx[i] = i < nx / 2 ? i : -1;
            sy = av_shuffle(F, y, AV_NONE, nx, wx);
        }
        for (int i = 0; i < nl; i++) if (ix[i] >= 64) ix[i] = ix[i] - 64 + nx;
        if (!strcmp(op, "ext128") || !strcmp(op, "lo128") || !strcmp(op, "zext")) two = 0;
        r = av_shuffle(F, sx, two ? sy : AV_NONE, nl, ix);
    }
    if (!r.id) return I32(0);
    return xret(r, e, rsz);
}

static av_val builtin(cp_node *e, int *done)
{
    cp_node *c = e->a;
    if (!c || c->kind != CP_E_IDENT) return AV_NONE;
    cp_str name = c->text;
    cp_node *a0 = argn(e, 0), *a1 = argn(e, 1), *a2 = argn(e, 2);
    *done = 1;
    // (va_list is an array on System V, a pointer on Windows and wasm32:
    // the va_list object is where the array decays to, or the variable,
    // which may be in a register: then through a copy in memory)
    if (namedis(c, "__builtin_va_start") || namedis(c, "__builtin_c23_va_start")) {
        if (!win && !wasm) { av_vastart(F, rval(a0)); return I32(0); }
        LV lv = lval(a0);
        av_val p = lv.k == LV_VAR ? av_local(F, AV_VALIST) : lv.p;
        av_vastart(F, p);
        if (lv.k == LV_VAR) av_set(F, lv.p, av_load(F, AV_PTR, p));
        return I32(0);
    }
    if (namedis(c, "__builtin_va_end")) { discard(a0); return I32(0); }
    if (namedis(c, "__builtin_va_copy")) {
        if (!win && !wasm) { av_val d = rval(a0); av_copy(F, AV_VALIST, d, rval(a1)); return I32(0); }
        av_val v = rval(a1);   // a pointer: copied as one
        LV lv = lval(a0);
        if (lv.k == LV_VAR) av_set(F, lv.p, v); else av_store(F, lv.p, v);
        return I32(0);
    }
    if (namedis(c, "__builtin_va_arg")) {
        cp_type *t = ST(e->ty);
        if (!win && !wasm) {
            av_val ap = rval(a0);
            if (isrec(t)) return av_addrof(F, av_vaarg(F, rect(t, e), ap));
            return av_vaarg(F, sty(t, e), ap);
        }
        LV lv = lval(a0);
        av_val ap = lv.p;
        if (lv.k == LV_VAR) {
            ap = av_local(F, AV_VALIST);
            av_store(F, ap, lv.p);
        }
        av_val r = isrec(t) ? av_addrof(F, av_vaarg(F, rect(t, e), ap)) : av_vaarg(F, sty(t, e), ap);
        if (lv.k == LV_VAR) av_set(F, lv.p, av_load(F, AV_PTR, ap));
        return r;
    }
    if (namedis(c, "__builtin_expect") || namedis(c, "__builtin_expect_with_probability")
            || namedis(c, "__builtin_assume_aligned")) {
        av_val v = rval(a0);
        for (cp_node *x = a1; x; x = x->next) discard(x);
        return cvt(v, a0->ty, e->ty, e);
    }
    if (namedis(c, "__builtin_unreachable") || namedis(c, "__builtin_trap")) {
        av_unreachable(F);
        deadend();
        return I32(0);
    }
    if (namedis(c, "__builtin_alloca") || namedis(c, "alloca")
            || namedis(c, "__builtin_alloca_with_align")) {
        return av_alloca(F, toi64(rval(a0), a0->ty), 16);
    }
    if (a2 && !a2->next) {
        av_val r = smallmem(c, a0, a1, a2);
        if (r.id) return r;
    }
    {
        av_val r = mathop(e);
        if (r.id) return r;
    }
    if (namedis(c, "__builtin_constant_p")) return I32(a0 && a0->isconst ? 1 : 0);
    if (namedis(c, "__builtin_choose_expr") && a2) {   // cparse folds it when the choice is constant
        cp_node *sel = constof(a0) ? a1 : a2;
        if (isvoid(sel->ty)) { discard(sel); return I32(0); }
        return rval(sel);
    }
    if (namedis(c, "__builtin_prefetch") || namedis(c, "__builtin_ia32_pause")
            || namedis(c, "__builtin_speculation_safe_value")) {
        av_val v = I32(0);
        for (cp_node *x = a0; x; x = x->next) {
            if (x == a0 && namedis(c, "__builtin_speculation_safe_value")) v = rval(x);
            else discard(x);
        }
        return v;
    }
    if (startswith(name, "__builtin_bswap")) {
        int bits = atoi(name.data + 15);
        av_val x = av_ucast(F, bits == 64 ? AV_I64 : AV_I32, rval(a0));
        x = av_bswap(F, x);
        if (bits == 16) x = av_ushr(F, x, I32(16));
        return av_cast(F, sty(e->ty, e), x);
    }
    if (bitbuiltin(name)) {
        av_type t = lsuffix(name);
        av_val x = av_ucast(F, t, rval(a0)), r;
        char k = name.data[10];
        if (k == 'p') r = av_popcount(F, x);
        else if (k == 'c') r = name.data[11] == 't' ? av_ctz(F, x) : av_clz(F, x);
        else {   // ffs: ctz + 1, and 0 for 0
            r = av_and(F, av_add(F, av_ctz(F, x), t == AV_I64 ? I64(1) : I32(1)),
                       av_neg(F, av_ucast(F, t, av_ne(F, x, t == AV_I64 ? I64(0) : I32(0)))));
        }
        if (k == 'p' && name.data[11] == 'a') r = av_and(F, r, t == AV_I64 ? I64(1) : I32(1));
        return av_cast(F, AV_I32, r);
    }
    if (namedis(c, "__builtin_isnan")) {
        av_val x = rval(a0);
        return av_ne(F, x, x);
    }
    if (namedis(c, "__builtin_isinf") || namedis(c, "__builtin_isinf_sign")
            || namedis(c, "__builtin_isfinite") || namedis(c, "__builtin_signbit")
            || namedis(c, "__builtin_signbitf") || namedis(c, "__builtin_fabs")
            || namedis(c, "__builtin_fabsf")) {
        av_val x = rval(a0);
        x = sty(a0->ty, e) != AV_F64 ? av_cast(F, AV_F64, x) : x;
        av_val bits = av_bitcast(F, AV_I64, x);
        av_val mag = av_and(F, bits, I64(INT64_MAX));
        av_val inf = I64(0x7ff0000000000000);
        if (name.data[10] == 'f') {
            av_val r = av_bitcast(F, AV_F64, mag);
            return sty(e->ty, e) == AV_F32 ? av_cast(F, AV_F32, r) : r;
        }
        if (name.data[10] == 's') return av_cast(F, AV_I32, av_ushr(F, bits, I64(63)));
        if (name.data[12] == 'f') return av_lt(F, mag, inf);
        av_val isinf = av_eq(F, mag, inf);
        if (name.len > 18) {   // isinf_sign
            av_val neg = av_lt(F, bits, I64(0));
            return av_mul(F, isinf, av_sub(F, I32(1), av_mul(F, neg, I32(2))));
        }
        return isinf;
    }
    if (namedis(c, "__builtin_huge_val") || namedis(c, "__builtin_inf")) return av_float(F, AV_F64, 1e308 * 10);
    if (namedis(c, "__builtin_huge_valf") || namedis(c, "__builtin_inff")) return av_float(F, AV_F32, 1e308 * 10);
    if (namedis(c, "__builtin_nan")) return av_bitcast(F, AV_F64, I64(0x7ff8000000000000));
    if (namedis(c, "__builtin_nanf")) return av_bitcast(F, AV_F32, I32(0x7fc00000));
    // unknown sizes (GCC's answer when it cannot tell); the operands are
    // not evaluated
    if ((namedis(c, "__builtin_object_size") || namedis(c, "__builtin_dynamic_object_size")) && a1) {
        return av_int(F, AV_I64, constof(a1) & 2 ? 0 : -1);
    }
    if (namedis(c, "__builtin_assume")) return I32(0);   // not evaluated
    if ((namedis(c, "__builtin_launder") || namedis(c, "__builtin_extract_return_addr")) && a0) return rval(a0);
    if (namedis(c, "__builtin_clrsb") || namedis(c, "__builtin_clrsbl") || namedis(c, "__builtin_clrsbll")) {
        // the redundant sign bits: clz of x ^ (x >> (w - 1)), less one
        av_type t = lsuffix(name);
        int w = t == AV_I64 ? 64 : 32;
        av_val x = av_cast(F, t, rval(a0));
        x = av_xor(F, x, av_shr(F, x, av_int(F, t, w - 1)));
        av_val r = av_var(F, t);
        av_set(F, r, av_int(F, t, w - 1));
        av_if(F, av_ne(F, x, av_int(F, t, 0)));
            av_set(F, r, av_sub(F, av_clz(F, x), av_int(F, t, 1)));
        av_end(F);
        return av_cast(F, AV_I32, r);
    }
    if (namedis(c, "__builtin_infl") || namedis(c, "__builtin_huge_vall")) return av_float(F, AV_F80, 1e308 * 10);
    if (namedis(c, "__builtin_signbitl")) {   // the sign is bit 79
        av_val p = av_local(F, AV_F80);
        av_store(F, p, mcvt(rval(a0), mt(a0->ty, a0), (MT){AV_F80, 0}));
        return av_ushr(F, av_ucast(F, AV_I32, av_load(F, AV_I16, av_add(F, p, I64(8)))), I32(15));
    }
    // math.h's comparison macros (quiet: false when either side is NaN),
    // on the operands' common floating type
    if ((namedis(c, "__builtin_isgreater") || namedis(c, "__builtin_isgreaterequal")
            || namedis(c, "__builtin_isless") || namedis(c, "__builtin_islessequal")
            || namedis(c, "__builtin_islessgreater") || namedis(c, "__builtin_isunordered")
            || namedis(c, "__builtin_iseqsig")) && a0 && a1) {
        av_type t = AV_F32;
        for (cp_node *x = a0; x && x != a1->next; x = x->next) {
            av_type xt = isflt(x->ty) ? vty(x->ty, x) : AV_F64;
            if (xt == AV_F80 || (xt == AV_F64 && t == AV_F32)) t = xt;
        }
        av_val x = mcvt(rval(a0), mt(a0->ty, a0), (MT){t, 0}), y = mcvt(rval(a1), mt(a1->ty, a1), (MT){t, 0});
        cp_str k = {name.data + 12, name.len - 12};   // after __builtin_is
        int op = k.data[0] == 'u' ? AV_UNO : k.data[0] == 'e' ? AV_EQ : k.data[0] == 'g' ? (k.len > 7 ? AV_GE : AV_GT)
               : k.len == 4 ? AV_LT : k.len == 9 ? AV_LE : -1;
        if (op >= 0) return av_cmp(F, op, x, y);
        return av_or(F, av_lt(F, x, y), av_gt(F, x, y));   // islessgreater
    }
    if (namedis(c, "__builtin_isnormal") && a0) {   // finite, and at least the smallest normal
        av_type t = isflt(a0->ty) ? vty(a0->ty, a0) : AV_F64;
        av_val ax = av_fabs(F, mcvt(rval(a0), mt(a0->ty, a0), (MT){t, 0}));
        av_val mn = t == AV_F80 ? av_float80(F, 0x8000000000000000ull, 1)
                  : av_float(F, t, t == AV_F32 ? 1.17549435e-38 : 2.2250738585072014e-308);
        return av_and(F, av_ge(F, ax, mn), av_lt(F, ax, av_float(F, t, 1e308 * 10)));
    }
    // GCC's __builtin_setjmp and __builtin_longjmp. The buffer is five
    // words; like GCC, the first three hold the frame pointer, the resume
    // address and the stack pointer. The setjmp is an inline asm, so every
    // value live across it is in memory and the function saves every
    // callee-saved register (anvil does both for any asm); the function
    // takes its locals in memory (returns_twice) and is never inlined.
    // longjmp restores rbp and rsp and jumps back into the asm, which then
    // gives 1.
    if (namedis(c, "__builtin_setjmp") && a0 && !a1) {
        if (a64 || wasm || cgen || llvm) {
            error(e, "__builtin_setjmp is not supported for %s", llvm ? "the LLVM target" : a64 ? "aarch64" : wasm ? "wasm32" : "the C target");
            return I32(0);
        }
        av_val r = av_var(F, AV_I32);
        av_asmop out = {AV_S("=a"), r}, in = {AV_S("r"), rval(a0)};
        av_inlineasm(F, AV_S("lea 1f(%%rip), %%rax\n\tmovq %%rbp, (%1)\n\tmovq %%rax, 8(%1)\n\t"
                             "movq %%rsp, 16(%1)\n\txorl %%eax, %%eax\n\tjmp 2f\n1:\n\tmovl $1, %%eax\n2:"),
                     1, &out, 1, &in, AV_S("memory, cc"));
        return r;
    }
    if (namedis(c, "__builtin_longjmp") && a0 && a1 && !a1->next) {
        if (a64 || wasm || cgen || llvm) {
            error(e, "__builtin_longjmp is not supported for %s", llvm ? "the LLVM target" : a64 ? "aarch64" : wasm ? "wasm32" : "the C target");
            return I32(0);
        }
        av_asmop in = {AV_S("r"), rval(a0)};
        discard(a1);   // GCC requires 1, and the setjmp gives 1
        av_inlineasm(F, AV_S("movq 8(%0), %%rax\n\tmovq 16(%0), %%rsp\n\tmovq (%0), %%rbp\n\tjmp *%%rax"),
                     0, 0, 1, &in, AV_S("rax, memory"));
        av_unreachable(F);
        deadend();
        return I32(0);
    }
    // complex parts, as gcc does inline
    {
        cp_str b = name;
        if (startswith(b, "__builtin_")) { b.data += 10; b.len -= 10; }
        int part = startswith(b, "creal") ? 1 : startswith(b, "cimag") ? 2 : startswith(b, "conj") ? 3 : 0;
        size_t bl = part == 3 ? 4 : 5;
        if (part && a0 && iscplx(a0->ty) && ((size_t)b.len == bl || ((size_t)b.len == bl + 1
                && (b.data[bl] == 'f' || b.data[bl] == 'l')))) {
            av_val re, im;
            cget(rval(a0), celem(a0->ty), &re, &im);
            *done = 1;
            MT pm = {celem(a0->ty), 0};
            if (part == 1) return mcvt(re, pm, mt(e->ty, e));
            if (part == 2) return mcvt(im, pm, mt(e->ty, e));
            return cvt(cnew(a0->ty, re, av_neg(F, im)), a0->ty, e->ty, e);
        }
    }
    if (namedis(c, "__builtin_shufflevector") && a0 && a1 && isvec(e->ty)) {
        // constant indices; -1 (any lane) as 0
        cp_type *rt = ST(e->ty);
        int64_t es;
        int n = vlanes(rt, &es), na = vlanes(a0->ty, &es);
        int32_t ix[64];
        int k = 0, ok = n <= 64;
        for (cp_node *x = a1->next; x && k < n && ok; x = x->next) {
            int64_t v = 0;
            ok = x->isconst && cp_constint(x, &v) && v >= -1 && v < 2*na;
            ix[k++] = (int32_t)v;
        }
        ok &= k == n;
        if (!ok) {
            error(e, "__builtin_shufflevector needs constant lane indices");
            *done = 1;
            return av_local(F, rect(rt, e));
        }
        av_val x = rval(a0), y = rval(a1);
        *done = 1;
        if (regvec(a0->ty) && regvec(rt)) {
            av_type vt = rect(a0->ty, e);
            return vput(av_shuffle(F, av_load(F, vt, x), av_load(F, vt, y), n, ix), rt, e);
        }
        av_val r = av_local(F, rect(rt, e));
        for (int i = 0; i < n; i++) {
            av_val src = ix[i] >= na ? y : x;
            av_type vt = sty(ST(rt->base), e);
            av_val v = ix[i] < 0 ? av_int(F, AV_I64, 0) : av_load(F, vt, av_add(F, src, I64((ix[i] % na) * es)));
            if (ix[i] < 0) v = isflt(ST(rt->base)) ? av_float(F, vt, 0) : av_int(F, vt, 0);
            av_store(F, av_add(F, r, I64(i*es)), v);
        }
        return r;
    }
    if (namedis(c, "__builtin_shuffle") && a0 && a1 && isvec(e->ty)) {
        cp_node *mk = a2 ? a2 : a1;   // (a, mask) or (a, b, mask)
        int32_t ix[64];
        int64_t es0;
        int n0 = vlanes(e->ty, &es0), na0 = vlanes(a0->ty, &es0);
        if (regvec(a0->ty) && regvec(e->ty) && n0 <= 64 && vconsts(mk, ix, n0)) {   // a constant mask
            for (int i = 0; i < n0; i++) ix[i] &= a2 ? 2*na0 - 1 : na0 - 1;
            av_type vt = rect(a0->ty, e);
            av_val x = av_load(F, vt, rval(a0)), y = a2 ? av_load(F, vt, rval(a1)) : AV_NONE;
            *done = 1;
            return vput(av_shuffle(F, x, y, n0, ix), e->ty, e);
        }
        av_val x = rval(a0), y = a2 ? rval(a1) : AV_NONE, mv = rval(mk);
        cp_type *rt = ST(e->ty), *et = ST(rt->base), *mt_ = ST(ST(mk->ty)->base);
        int64_t es, ms;
        int n = vlanes(rt, &es), na = vlanes(a0->ty, &es);
        vlanes(mk->ty, &ms);
        av_val r = av_local(F, rect(rt, e));
        av_type vt = sty(et, e);
        for (int i = 0; i < n; i++) {
            av_val k = toi64(av_load(F, sty(mt_, e), av_add(F, mv, I64(i*ms))), mt_);
            k = av_and(F, k, I64(a2 ? 2*na - 1 : na - 1));
            av_val src = a2 ? av_var(F, AV_PTR) : x;
            if (a2) {   // lanes of the second vector follow the first
                av_set(F, src, x);
                av_if(F, av_ge(F, k, I64(na)));
                    av_set(F, src, y);
                    av_set(F, k, av_sub(F, k, I64(na)));
                av_end(F);
            }
            av_val v = av_load(F, vt, av_add(F, src, av_mul(F, k, I64(es))));
            av_store(F, av_add(F, r, I64(i*es)), v);
        }
        *done = 1;
        return r;
    }
    if (namedis(c, "__builtin_convertvector") && a0 && isvec(e->ty)) {
        cp_type *rt = ST(e->ty), *et = ST(rt->base);
        av_val x = rval(a0);
        int64_t es;
        int n = vlanes(rt, &es);
        *done = 1;
        if (regvec(rt) && regvec(a0->ty)) {   // lane for lane, as the scalar conversions
            cp_type *fe = ST(ST(a0->ty)->base);
            av_val v = av_load(F, rect(a0->ty, e), x);
            int u = isflt(fe) ? isuns(et) : isuns(fe);
            return vput(u ? av_ucast(F, rect(rt, e), v) : av_cast(F, rect(rt, e), v), rt, e);
        }
        av_val r = av_local(F, rect(rt, e));
        for (int i = 0; i < n; i++) av_store(F, av_add(F, r, I64(i*es)), vlane(x, a0->ty, i, et));
        return r;
    }
    if (namedis(c, "__builtin_complex") && a0 && a1) {
        cp_type *ct = ST(e->ty);
        av_type et = celem(ct);
        MT em = {et, 0};
        av_val re = mcvt(rval(a0), mt(a0->ty, a0), em), im = mcvt(rval(a1), mt(a1->ty, a1), em);
        *done = 1;
        return cnew(ct, re, im);
    }
    if (namedis(c, "__builtin_fpclassify") && argn(e, 5)) {   // (nan, inf, normal, subnormal, zero, x)
        cp_node *xn = argn(e, 5);
        av_val k[5];
        for (int i = 0; i < 5; i++) k[i] = mcvt(rval(argn(e, i)), mt(argn(e, i)->ty, e), (MT){AV_I32, 0});
        av_type xt = vty(xn->ty, xn);
        av_val x = rval(xn), ax = av_var(F, xt), r = av_var(F, AV_I32);
        double mn = xt == AV_F32 ? 1.17549435e-38 : 2.2250738585072014e-308;
        av_set(F, ax, x);
        av_if(F, av_lt(F, x, zero(xt))); av_set(F, ax, av_neg(F, x)); av_end(F);
        av_set(F, r, k[2]);
        av_if(F, av_lt(F, ax, xt == AV_F80 ? av_float80(F, 0x8000000000000000ull, 1) : av_float(F, xt, mn))); av_set(F, r, k[3]); av_end(F);
        av_if(F, av_eq(F, x, zero(xt))); av_set(F, r, k[4]); av_end(F);
        av_if(F, av_eq(F, ax, av_float(F, xt, 1e308 * 10))); av_set(F, r, k[1]); av_end(F);
        av_if(F, av_ne(F, x, x)); av_set(F, r, k[0]); av_end(F);
        *done = 1;
        return r;
    }
    if (namedis(c, "__builtin_frame_address")) return av_frameaddr(F, (int32_t)constof(a0));
    if (namedis(c, "__builtin_return_address")) return av_retaddr(F, (int32_t)constof(a0));
    int ovp = namedis(c, "__builtin_add_overflow_p") || namedis(c, "__builtin_sub_overflow_p")
           || namedis(c, "__builtin_mul_overflow_p");   // the third operand only gives a type
    if (ovp || namedis(c, "__builtin_add_overflow") || namedis(c, "__builtin_sub_overflow")
            || namedis(c, "__builtin_mul_overflow")) {
        // compute in 64 bits; check the result fits the destination
        cp_node *a2 = argn(e, 2);
        cp_type *rt = ovp ? ST(a2->ty) : ptarget(a2->ty);
        char k = name.data[10];
        {   // both operands representable in a 32- or 64-bit result type:
            // anvil's checked operation on that type (one jo or jc)
            cp_type *ta = ST(a0->ty), *tb = ST(a1->ty);
            int rs = (int)ST(rt)->size, ru = isuns(rt);
            int fits = (rs == 4 || rs == 8) && cp_typeis(ST(rt), CP_IS_INTEGER) && !cp_typeis(ST(rt), CP_IS_BOOL);
            for (int q = 0; q < 2 && fits; q++) {
                cp_type *t = q ? tb : ta;
                int ts = (int)t->size, tu = isuns(t);
                fits = cp_typeis(t, CP_IS_INTEGER) && (tu == ru ? ts <= rs : tu && ts < rs);
            }
            if (fits) {
                av_val xa = cvt(rval(a0), a0->ty, rt, e), ya = cvt(rval(a1), a1->ty, rt, e), o;
                av_val p = ovp ? av_local(F, sty(rt, e)) : rval(a2);
                av_val res = k == 'a' ? (ru ? av_uaddo : av_addo)(F, xa, ya, &o)
                           : k == 's' ? (ru ? av_usubo : av_subo)(F, xa, ya, &o)
                           : (ru ? av_umulo : av_mulo)(F, xa, ya, &o);
                av_store(F, p, res);
                return o;
            }
        }
        if (ST(rt)->size <= 8 && ST(a0->ty)->size <= 8 && ST(a1->ty)->size <= 8) {
            // exactly, in 128 bits; the result must survive the round trip
            av_val x = isuns(a0->ty) ? av_ucast(F, AV_I128, rval(a0)) : av_cast(F, AV_I128, rval(a0));
            av_val y = isuns(a1->ty) ? av_ucast(F, AV_I128, rval(a1)) : av_cast(F, AV_I128, rval(a1));
            av_val p = ovp ? av_local(F, sty(rt, e)) : rval(a2);
            av_val r = k == 'a' ? av_add(F, x, y) : k == 's' ? av_sub(F, x, y) : av_mul(F, x, y);
            av_val res = av_cast(F, sty(rt, e), r);
            av_store(F, p, res);
            av_val back = isuns(rt) ? av_ucast(F, AV_I128, res) : av_cast(F, AV_I128, res);
            return av_ne(F, back, r);
        }
        // wider operands: in 64 bits, checking the wraparound (approximate)
        av_val x = toi64(rval(a0), a0->ty), y = toi64(rval(a1), a1->ty);
        av_val p = ovp ? av_local(F, sty(rt, e)) : rval(a2);
        av_val r = k == 'a' ? av_add(F, x, y) : k == 's' ? av_sub(F, x, y) : av_mul(F, x, y);
        av_val res = av_cast(F, sty(rt, e), r);
        av_store(F, p, res);
        av_val back = toi64(res, rt);
        av_val ovf = av_ne(F, back, r);
        if (ST(rt)->size == 8 || ST(a0->ty)->size == 8 || ST(a1->ty)->size == 8) {
            // 64-bit operands: detect wraparound of the 64-bit operation itself
            int uns = isuns(rt);
            av_val o = av_var(F, AV_I32);
            av_set(F, o, ovf);
            if (k == 'a') {
                if (uns) av_set(F, o, av_or(F, o, av_ult(F, r, x)));
                else av_set(F, o, av_or(F, o, av_lt(F, av_and(F, av_xor(F, r, x), av_xor(F, r, y)), I64(0))));
            } else if (k == 's') {
                if (uns) av_set(F, o, av_or(F, o, av_ult(F, x, y)));
                else av_set(F, o, av_or(F, o, av_lt(F, av_and(F, av_xor(F, x, y), av_xor(F, x, r)), I64(0))));
            } else {
                av_if(F, av_ne(F, x, I64(0)));
                    av_if(F, uns ? I32(0) : av_eq(F, x, I64(-1)));   // INT64_MIN / -1 traps
                        av_set(F, o, av_or(F, o, av_eq(F, y, I64(INT64_MIN))));
                    av_else(F);
                        av_val q = uns ? av_udiv(F, r, x) : av_div(F, r, x);
                        av_set(F, o, av_or(F, o, av_ne(F, q, y)));
                    av_end(F);
                av_end(F);
            }
            return o;
        }
        return ovf;
    }
    *done = 0;
    av_val r = atomicop(e, name, done);
    if (*done) return r;
    if (namedis(c, "__builtin_cpu_init")) {
        *done = 1;
        return I32(0);
    }
    if (namedis(c, "__builtin_cpu_supports") && a0 && (a64 || wasm || cgen)) {   // no x86 features
        *done = 1;
        return I32(0);
    }
    if (namedis(c, "__builtin_cpu_supports") && a0) {   // cpuid: leaf 1 (ecx, edx) or 7 (ebx)
        static struct { char const *n; int leaf, reg, bit; } const fs[] = {
            {"mmx", 1, 3, 23}, {"sse", 1, 3, 25}, {"sse2", 1, 3, 26}, {"sse3", 1, 2, 0}, {"pclmul", 1, 2, 1},
            {"ssse3", 1, 2, 9}, {"fma", 1, 2, 12}, {"sse4.1", 1, 2, 19}, {"sse4.2", 1, 2, 20},
            {"popcnt", 1, 2, 23}, {"aes", 1, 2, 25}, {"avx", 1, 2, 28}, {"f16c", 1, 2, 29},
            {"bmi", 7, 1, 3}, {"avx2", 7, 1, 5}, {"bmi2", 7, 1, 8}, {"avx512f", 7, 1, 16},
        };
        cp_node *sn = a0;
        while (sn && sn->kind == CP_E_CAST) sn = sn->a;
        *done = 1;
        int k = -1;
        for (int i = 0; sn && sn->kind == CP_E_STRING && i < (int)(sizeof fs / sizeof fs[0]); i++) {
            size_t n = strlen(fs[i].n);
            cp_str tx = sn->sval;
            while (tx.len && !tx.data[tx.len - 1]) tx.len--;
            if ((size_t)tx.len == n && !memcmp(tx.data, fs[i].n, n)) k = i;
        }
        if (k < 0) {
            error(e, "__builtin_cpu_supports: unknown feature");
            return I32(0);
        }
        av_val r[4] = {av_var(F, AV_I32), av_var(F, AV_I32), av_var(F, AV_I32), av_var(F, AV_I32)};
        av_asmop out[4] = {{AV_S("=a"), r[0]}, {AV_S("=b"), r[1]}, {AV_S("=c"), r[2]}, {AV_S("=d"), r[3]}};
        av_asmop in[2] = {{AV_S("0"), I32(fs[k].leaf)}, {AV_S("2"), I32(0)}};
        av_inlineasm(F, AV_S("cpuid"), 4, out, 2, in, AV_S(""));
        return av_and(F, av_ushr(F, r[fs[k].reg], I32(fs[k].bit)), I32(1));
    }
    if (startswith(name, "__builtin_ia32_") && !a64 && !wasm && !cgen && !llvm
            && (!win || x86known((cp_str){name.data + 15, name.len - 15}, 1))) {   // Windows: no vectors
        av_val r2 = x86builtin(e, name, done);
        if (*done) return r2;
    }
    // __builtin_foo: the C library's foo
    if (startswith(name, "__builtin_")) {
        for (int i = 0; libcbuiltins[i]; i++) {
            if ((size_t)name.len == 10 + strlen(libcbuiltins[i])
                    && !memcmp(name.data + 10, libcbuiltins[i], (size_t)name.len - 10)) {
                return AV_NONE;   // handled as a call: see linkname
            }
        }
        cp_sym *s = c->ref ? c->ref->sym : 0;
        int wsize = wasm && cp_equals(name, cp_cstr("__builtin_wasm_memory_size"));
        if (wasm && (wsize || cp_equals(name, cp_cstr("__builtin_wasm_memory_grow")))) {
            // memory.size(0) and memory.grow(0, pages), in pages
            int na = 0;
            for (cp_node *a = e->list; a; a = a->next) na++;
            *done = 1;
            if (na != (wsize ? 1 : 2)) {
                error(e, "%.*s takes %d arguments", (int)name.len, name.data, wsize ? 1 : 2);
                return I32(0);
            }
            discard(e->list);   // the memory: 0
            av_val r = wsize ? av_wmemsize(F)
                     : av_wmemgrow(F, mcvt(rval(e->list->next), mt(e->list->next->ty, e), (MT){AV_I32, 1}));
            return mcvt(r, (MT){AV_I32, 1}, mt(e->ty, e));
        }
        if (!s || (s->flags & CP_YF_IMPLICIT)) {
            av_val r2 = mathbuiltin(e, name, done);
            if (*done) return r2;
            *done = 1;
            if (startswith(name, "__builtin_ia32_") || startswith(name, "__builtin_neon_")) {
                // SIMD intrinsics (<emmintrin.h>, <arm_neon.h>): one error
                // per unit that says what to do, not one per intrinsic
                if (!simderr) error(e, "SIMD intrinsics are not supported (%.*s): avcc compiles without SSE "
                                    "or NEON and does not define __SSE2__ or __ARM_NEON; build the code's "
                                    "scalar path (stb_image: STBI_NO_SIMD)", (int)name.len, name.data);
                else nerrors++;
                simderr = 1;
            } else {
                error(e, "builtin %.*s is not supported", (int)name.len, name.data);
            }
            return av_int(F, vty(e->ty, e) ? vty(e->ty, e) : AV_I32, 0);
        }
    }
    return AV_NONE;
}

// ---------------------------------------------------------------- rvalues

static av_val stmtexpr(cp_node *e);

static av_val condexpr(cp_node *e)
{
    cp_type *t = ST(e->ty);
    int isv = isvoid(t);
    av_type rt = isv ? AV_I32 : vty(t, e);
    if (e->b && e->a->isconst == 1 && !hasweak(e->a, 0)) {   // only the operand chosen
        cp_node *x = e->a->cval ? e->b : e->c;
        if (isv) { discard(x); return I32(0); }
        return cvt(rval(x), x->ty, t, e);
    }
    av_val r = av_var(F, rt);
    av_label yes = av_newlabel(F), no = av_newlabel(F), done = av_newlabel(F);
    if (!e->b) {   // a ?: c
        av_val x = rval(e->a);
        av_set(F, r, isv ? I32(0) : cvt(x, e->a->ty, t, e));
        av_br(F, truth(x, e->a->ty, e), done, no);
    } else {
        cond(e->a, yes, no);
        av_place(F, yes);
        if (isv) discard(e->b);
        else av_set(F, r, cvt(rval(e->b), e->b->ty, t, e));
        av_jmp(F, done);
    }
    av_place(F, no);
    if (isv) discard(e->c);
    else av_set(F, r, cvt(rval(e->c), e->c->ty, t, e));
    av_place(F, done);
    return r;
}

// a long double as its 80 bits (the host is x86-64 too)
static void ldbits(long double v, uint64_t *mant, uint16_t *se)
{
    unsigned char b[16] = {0};
    memcpy(b, &v, 10);
    memcpy(mant, b, 8);
    memcpy(se, b + 8, 2);
}

static long double ldlit(cp_node *e)
{
    char buf[128];
    size_t n = (size_t)e->text.len < sizeof(buf) - 1 ? (size_t)e->text.len : sizeof(buf) - 1;
    memcpy(buf, e->text.data, n);
    buf[n] = 0;
    return strtold(buf, 0);
}

// cparse folds floating constants in double; where long double is
// involved, fold again here in long double
static int isldt(cp_type *t)
{
    t = ST(t);
    return t && t->kind == CP_T_BUILTIN && (t->basic == CP_BT_LDOUBLE || t->basic == CP_BT_FLOAT64X);
}

static int involvesld(cp_node *e)
{
    if (!e || e->kind == CP_E_SIZEOF || e->kind == CP_E_ALIGNOF) return 0;
    if (isldt(e->ty)) return 1;
    return involvesld(e->a) || involvesld(e->b) || involvesld(e->c);
}

static int namedis(cp_node *callee, char const *name);

static int ldeval(cp_node *e, long double *v)
{
    long double x, y;
    cp_type *t = ST(e->ty);
    switch (e->kind) {
    case CP_E_FLOAT: *v = ldlit(e); return 1;
    case CP_E_CALL: {   // NAN, INFINITY and HUGE_VAL are builtin calls
        cp_node *c = e->a;
        static char const *nan[] = {"__builtin_nan", "__builtin_nanf", "__builtin_nanl"};
        static char const *inf[] = {"__builtin_inf", "__builtin_inff", "__builtin_infl",
                                    "__builtin_huge_val", "__builtin_huge_valf", "__builtin_huge_vall"};
        for (int i = 0; i < 3; i++) {
            if (namedis(c, nan[i])) { *v = (long double)__builtin_nan(""); return 1; }
        }
        for (int i = 0; i < 6; i++) {
            if (namedis(c, inf[i])) { *v = (long double)__builtin_inf(); return 1; }
        }
    } break;
    case CP_E_UNARY:
        if (e->op == CP_K_EXTENSION || e->op == CP_PLUS) return ldeval(e->a, v);
        if (e->op == CP_MINUS && ldeval(e->a, &x)) { *v = -x; return 1; }
        break;
    case CP_E_BINARY:
        if (!ldeval(e->a, &x) || !ldeval(e->b, &y)) break;
        switch (e->op) {
        case CP_PLUS:  *v = x + y; return 1;
        case CP_MINUS: *v = x - y; return 1;
        case CP_STAR:  *v = x * y; return 1;
        case CP_SLASH: *v = x / y; return 1;
        }
        break;
    case CP_E_CAST:
        if (!ldeval(e->a, &x)) break;
        if (isldt(t)) *v = x;
        else if (sty(t, e) == AV_F64) *v = (double)x;
        else if (sty(t, e) == AV_F32) *v = (float)x;
        else if (isint(t)) *v = isuns(t) ? (long double)(uint64_t)x : (long double)(int64_t)x;
        else break;
        return 1;
    }
    if (e->isconst == 1 && isint(t)) {
        *v = isuns(t) ? (long double)(uint64_t)e->cval : (long double)e->cval;
        return 1;
    }
    if (e->isconst == 2) {
        *v = e->fval;
        return 1;
    }
    return 0;
}


// 128-bit constant expressions, which cparse does not fold
__extension__ typedef unsigned __int128 u128;
__extension__ typedef __int128 i128;

static int is128(cp_type *t) { return isint(t) && sty(t, 0) == AV_I128; }

// value of integer type t made from x: wrapped and extended to 128 bits
static u128 wrap128(u128 x, cp_type *t)
{
    int64_t size = ST(t) ? ST(t)->size : 8;
    if (size >= 16) return x;
    int bits = (int)size * 8;
    if (isbool(t)) return x != 0;
    x &= ((u128)1 << bits) - 1;
    if (!isuns(t) && ((x >> (bits - 1)) & 1)) x |= ~(u128)0 << bits;
    return x;
}

static int i128eval(cp_node *e, u128 *out)
{
    cp_type *t = ST(e->ty);
    u128 a, b;
    if (!t || !isint(t)) return 0;
    if (e->isconst == 1 && !is128(t)) {
        *out = wrap128((u128)(i128)e->cval, t);
        return 1;
    }
    switch (e->kind) {
    case CP_E_INT: case CP_E_CHAR:
        *out = wrap128((u128)(i128)e->ival, t);
        return 1;
    case CP_E_CAST:
        if (e->a->isconst == 2) {
            double d = e->a->fval;
            *out = wrap128(isuns(t) ? (u128)d : (u128)(i128)d, t);
            return 1;
        }
        if (!i128eval(e->a, &a)) return 0;
        *out = wrap128(a, t);
        return 1;
    case CP_E_UNARY:
        if (!i128eval(e->a, &a)) return 0;
        switch (e->op) {
        case CP_PLUS: case CP_K_EXTENSION: *out = a; return 1;
        case CP_MINUS: *out = wrap128(-a, t); return 1;
        case CP_TILDE: *out = wrap128(~a, t); return 1;
        case CP_NOT: *out = a == 0; return 1;
        }
        return 0;
    case CP_E_BINARY: {
        if (!i128eval(e->a, &a) || !i128eval(e->b, &b)) return 0;
        cp_type *at = ST(e->a->ty);
        int uns = isuns(at) || (is128(ST(e->b->ty)) && isuns(e->b->ty) && !is128(at));
        uns = isuns(t) || (isuns(at) && is128(at));
        u128 r;
        switch (e->op) {
        case CP_PLUS: r = a + b; break;
        case CP_MINUS: r = a - b; break;
        case CP_STAR: r = a * b; break;
        case CP_SLASH: if (!b) return 0; r = uns ? a / b : (u128)((i128)a / (i128)b); break;
        case CP_PERCENT: if (!b) return 0; r = uns ? a % b : (u128)((i128)a % (i128)b); break;
        case CP_SHL: r = a << (b & 127); break;
        case CP_SHR: r = isuns(at) ? a >> (b & 127) : (u128)((i128)a >> (b & 127)); break;
        case CP_AMP: r = a & b; break;
        case CP_OR: r = a | b; break;
        case CP_XOR: r = a ^ b; break;
        default: return 0;
        }
        *out = wrap128(r, t);
        return 1;
    }
    }
    return 0;
}

// a 128-bit constant as an anvil value
static av_val const128(u128 x)
{
    i128 s = (i128)x;
    if (s >= INT64_MIN && s <= INT64_MAX) return av_int(F, AV_I128, (int64_t)s);
    av_val hi = av_shl(F, av_int(F, AV_I128, (int64_t)(x >> 64)), av_int(F, AV_I128, 64));
    return av_or(F, hi, av_ucast(F, AV_I128, av_int(F, AV_I64, (int64_t)(uint64_t)x)));
}

// the value of a constant involving long double, in e's own type
static int ldconst(cp_node *e, av_val *r)
{
    long double v;
    cp_type *t = ST(e->ty);
    if (!involvesld(e) || !ldeval(e, &v)) return 0;
    av_type at = vty(t, e);
    if (at == AV_F80) {
        uint64_t m;
        uint16_t se;
        ldbits(v, &m, &se);
        *r = av_float80(F, m, se);
    } else if (aflt(at)) {
        *r = av_float(F, at, (double)v);
    } else if (isint(t)) {
        *r = av_int(F, at, isuns(t) ? (int64_t)(uint64_t)v : (int64_t)v);
    } else {
        return 0;
    }
    return 1;
}

static av_val floatlit(cp_node *e)
{
    av_type t = vty(e->ty, e);
    long double v = e->kind == CP_E_FLOAT ? ldlit(e) : (long double)e->fval;
    if (t == AV_F80) {
        uint64_t m;
        uint16_t se;
        ldbits(v, &m, &se);
        return av_float80(F, m, se);
    }
    return av_float(F, t, (double)v);
}

static av_val tobig(av_val v, cp_type *from, cp_type *to);

static av_val rval(cp_node *e)
{
    cp_type *t = ST(e->ty);
    if (isbig(t) && (e->kind == CP_E_INT || e->isconst == 1)) {   // up to 64-bit constants
        return tobig(I64(e->kind == CP_E_INT ? e->ival : e->cval), 0, t);
    }
    if (iscplx(t) && (e->kind == CP_E_FLOAT || e->kind == CP_E_INT || e->kind == CP_E_CHAR)) {
        av_type et = celem(t);   // an imaginary constant
        av_val im;
        if (e->kind != CP_E_FLOAT) im = aflt(et) ? av_float(F, et, (double)e->ival) : av_int(F, et, e->ival);
        else if (et == AV_F80) {
            uint64_t mant;
            uint16_t se;
            ldbits(ldlit(e), &mant, &se);
            im = av_float80(F, mant, se);
        } else im = av_float(F, et, e->fval);
        return cnew(t, zero(et), im);
    }
    if (e->isconst) {
        av_val r;
        if (ldconst(e, &r)) return r;
    }
    // cparse folds in 64 bits: 128-bit constants are folded here
    if (t && isint(t) && sty(t, e) == AV_I128) {
        u128 x;
        if (i128eval(e, &x)) return const128(x);
    } else if (e->isconst == 1 && t && (isint(t) || isptr(t)) && !hasweak(e, 0)) {
        return av_int(F, vty(t, e), e->cval);
    }
    if (e->isconst == 2 && t && isflt(t)) {
        if (vty(t, e) == AV_F80) return floatlit(e);
        return av_float(F, vty(t, e), e->fval);
    }
    switch (e->kind) {
    case CP_E_IDENT: {
        cp_sym *s = e->ref ? e->ref->sym : 0;
        if (!s && e->text.len == 7 && !memcmp(e->text.data, "nullptr", 7)) return av_int(F, AV_PTR, 0);
        if (!s && e->text.len > 8 && e->text.data[0] == '_' && e->text.data[1] == '_'
                && (startswith(e->text, "__func__") || startswith(e->text, "__FUNCTION__")
                    || startswith(e->text, "__PRETTY_FUNCTION__"))) return addr(e);
        if (isarr(t) || isrec(t) || (s && s->kind == CP_SYM_FUNC) || isfunc(t)) return addr(e);
        return lvload(lval(e), e);
    }
    case CP_E_INT: case CP_E_CHAR: return av_int(F, vty(t, e), e->ival);
    case CP_E_FLOAT: return floatlit(e);
    case CP_E_STRING: return addr(e);
    case CP_E_CALL: return call(e);
    case CP_E_INDEX: case CP_E_MEMBER:
        if (isarr(t) || isrec(t) || isfunc(t)) return addr(e);
        return lvload(lval(e), e);
    case CP_E_UNARY:
        switch (e->op) {
        case CP_STAR:
            if (isarr(t) || isrec(t) || isfunc(t)) return addr(e);
            return lvload(lval(e), e);
        case CP_AMP: return addr(e->a);
        case CP_K_EXTENSION: return rval(e->a);
        case CP_K_REAL: case CP_K_IMAG: {
            if (!iscplx(e->a->ty)) {
                av_val v = rval(e->a);
                return e->op == CP_K_REAL ? v : zero(vty(e->a->ty, e));
            }
            av_val re, im;
            cget(rval(e->a), celem(e->a->ty), &re, &im);
            return e->op == CP_K_REAL ? re : im;
        }
        case CP_PLUS: case CP_MINUS: case CP_TILDE:
            if (isvec(e->ty)) return vunop(e->op, rval(e->a), e->a->ty, e);
            if (isbig(e->ty)) {
                av_val x = rval(e->a);
                if (e->op == CP_MINUS) return bigop(CP_MINUS, I64(0), 0, x, e->a->ty, e->ty, e);
                if (e->op == CP_TILDE) return bigop(CP_XOR, x, e->a->ty, I64(-1), 0, e->ty, e);
                return cvt(x, e->a->ty, e->ty, e);
            }
            if (iscplx(e->ty)) {   // -z negates both parts; ~z is the conjugate
                av_val re, im;
                cget(rval(e->a), celem(e->a->ty), &re, &im);
                if (e->op == CP_MINUS) { re = av_neg(F, re); im = av_neg(F, im); }
                if (e->op == CP_TILDE) im = av_neg(F, im);
                return cnew(e->ty, re, im);
            }
            {
            MT m = mt(e->ty, e);
            av_val v = mcvt(rval(e->a), mt(e->a->ty, e->a), m);
            if (e->op == CP_PLUS) return v;
            return bitwrap(e->op == CP_MINUS ? av_neg(F, v) : av_not(F, v), e->ty);
            }
        case CP_NOT: {
            av_val v = rval(e->a);
            if (iscplx(e->a->ty)) return av_eq(F, truth(v, e->a->ty, e), I32(0));
            av_type at = vty(e->a->ty, e);
            return av_eq(F, v, zero(at));
        }
        case CP_INC: case CP_DEC: return update(e, e->a, e->op, 0, 0);
        }
        break;
    case CP_E_POSTFIX: return update(e, e->a, e->op, 0, 1);
    case CP_E_SIZEOF: {
        cp_type *ot = e->a ? e->a->ty : e->type ? e->type->sem : 0;
        if (!e->a && e->type) evalvla(e->type);
        av_val r = sizeval(ot, e);   // size_t: 32 bits on wasm32
        return sty(e->ty, e) == AV_I64 ? r : av_cast(F, sty(e->ty, e), r);
    }
    case CP_E_ALIGNOF: {
        cp_type *ot = ST(e->a ? e->a->ty : e->type ? e->type->sem : 0);
        return av_int(F, sty(e->ty, e), ot ? ot->align : 1);
    }
    case CP_E_CAST: {
        if (e->type) evalvla(e->type);
        if (isvoid(t)) {
            discard(e->a);
            return I32(0);
        }
        if (isrec(t) && !isboxed(t) && !(isvec(t) && e->a->ty && !isrec(e->a->ty))) return rval(e->a);
        return cvt(rval(e->a), e->a->ty, t, e);
    }
    case CP_E_COMPOUND: {
        av_val p = addr(e);
        if (isarr(t) || isrec(t)) return p;
        return av_load(F, sty(t, e), p);
    }
    case CP_E_BINARY: return binary(e);
    case CP_E_ASSIGN: return assign(e);
    case CP_E_COND: return condexpr(e);
    case CP_E_COMMA:
        discard(e->a);
        return rval(e->b);
    case CP_E_GENERIC:
        if (e->ref) return rval(e->ref->a);
        break;
    case CP_E_STMTEXPR: return stmtexpr(e);
    case CP_E_BLOCK: return blocklit(e);
    case CP_E_LABELADDR: {
        cp_node *l = e->ref;
        void *ix = mapget(&addrlabels, l);
        return av_int(F, AV_PTR, (intptr_t)ix);
    }
    }
    cp_str k = cp_nodename(e->kind);
    error(e, "unsupported expression (%.*s)", (int)k.len, k.data);
    return av_int(F, t && !isvoid(t) ? vty(t, e) : AV_I32, 0);
}

static void discard(cp_node *e)
{
    if (!e) return;
    if (e->kind == CP_E_CAST && isvoid(e->ty)) {
        discard(e->a);
        return;
    }
    if (e->isconst) return;
    if (e->kind == CP_E_COMMA) {
        discard(e->a);
        discard(e->b);
        return;
    }
    rval(e);
}

// ---------------------------------------------------------------- initializers

// The members of a record that initializers fill, in order: named members
// and anonymous records, not unnamed bit-fields.
typedef struct { cp_type *t; int64_t off; int64_t boff; int bw; cp_str name; } Mem;
typedef struct { Mem *m; int n; } Mems;
static Map memsmap;

static Mems *members(cp_type *t)
{
    t = ST(t);
    Mems *ms = mapget(&memsmap, t);
    if (ms) return ms;
    ms = xalloc(sizeof(*ms));
    int cap = 0;
    for (cp_node *d = t->members; d; d = d->next) {
        cp_type *an = anonrec(d);
        int64_t aoff;
        if (an && anonoff(t, an, &aoff)) {
            if (ms->n == cap) ms->m = realloc(ms->m, sizeof(Mem) * (size_t)(cap = cap*2 + 8));
            Mem *x = &ms->m[ms->n++];
            x->t = an;
            x->off = aoff;
            x->boff = -1;
            x->bw = -1;
            x->name.data = 0;
            x->name.len = 0;
            continue;
        }
        if (d->kind != CP_D_DECL) continue;
        for (cp_node *m = d->list; m; m = m->next) {
            if (m->kind != CP_D_DECLARATOR || !m->ty) continue;
            if (m->bitwidth >= 0 && !m->text.len) continue;
            if (!m->text.len && !isrec(m->ty)) continue;
            if (ms->n == cap) ms->m = realloc(ms->m, sizeof(Mem) * (size_t)(cap = cap*2 + 8));
            Mem *x = &ms->m[ms->n++];
            x->t = ST(m->ty);
            x->off = m->offset;
            x->boff = m->bitwidth >= 0 ? m->bitoffset : -1;
            x->bw = m->bitwidth;
            x->name = m->text;
        }
    }
    mapput(&memsmap, t, ms);
    return ms;
}

// index of the member holding name: directly, or inside an anonymous record
static int findmem(Mems *ms, cp_str name, int *direct)
{
    for (int i = 0; i < ms->n; i++) {
        if (ms->m[i].name.len == name.len && !memcmp(ms->m[i].name.data, name.data, (size_t)name.len)) {
            *direct = 1;
            return i;
        }
    }
    for (int i = 0; i < ms->n; i++) {
        if (!ms->m[i].name.len && member(ms->m[i].t, name)) {
            *direct = 0;
            return i;
        }
    }
    return -1;
}

typedef struct { int64_t off; char const *sym; int64_t add; } Rel;
typedef struct InitCtx InitCtx;
struct InitCtx {
    void (*fn)(InitCtx *, cp_type *t, int64_t off, int64_t boff, int bw, cp_node *v);
    av_val base;   // dynamic: the object's address
    uint8_t *b;    // static: the bytes
    int64_t size;
    Rel *r;
    int nr, cr;
    int ok;
    int inrange;     // a range's values are evaluated once, as gcc does:
    int nseen;       // the first element's, kept for the others
    cp_node *seen[32];
    av_val seenv[32];
    cp_node *lead;   // an item whose designator an unbraced initagg takes
};

static int isstrlit(cp_node *v)
{
    while (v && v->kind == CP_E_UNARY && v->op == CP_K_EXTENSION) v = v->a;
    return v && v->kind == CP_E_STRING;
}

// aggregates for initializers (a _Complex is initialized like a scalar)
static int isagg(cp_type *t) { return (isrec(t) && !isboxed(t)) || isarr(t); }

static int fits(cp_node *v, cp_type *t)
{
    t = ST(t);
    if (v->kind == CP_E_INITLIST) return 1;
    if (isarr(t)) return isstrlit(v);
    if (isrec(t)) return v->ty && cp_sametype(v->ty, t);
    return 1;
}

static int64_t constof(cp_node *e)
{
    int64_t v = 0;
    if (!e || !cp_constint(e, &v)) error(e, "not an integer constant");
    return v;
}

static void initval(InitCtx *c, cp_type *t, int64_t off, int64_t boff, int bw, cp_node *v);
static cp_node *initagg(InitCtx *c, cp_type *t, int64_t off, cp_node *it, int braced);

// assign v (after designators d) into the subobject t at off
static void designated(InitCtx *c, cp_type *t, int64_t off, int64_t boff, int bw, cp_node *d, cp_node *v)
{
    t = ST(t);
    if (!d) {
        initval(c, t, off, boff, bw, v);
        return;
    }
    if (d->kind == CP_E_DINDEX && isarr(t)) {
        cp_type *et = ST(t->base);
        int64_t lo = constof(d->a), hi = d->b ? constof(d->b) : lo;
        for (int64_t k = lo; k <= hi; k++) designated(c, et, off + k*et->size, -1, 0, d->next, v);
        return;
    }
    if (d->kind == CP_E_DFIELD && isrec(t)) {
        Mems *ms = members(t);
        int direct = 1;
        int i = findmem(ms, d->text, &direct);
        if (i < 0) {
            error(d, "no member '%.*s'", (int)d->text.len, d->text.data);
            return;
        }
        Mem *m = &ms->m[i];
        if (!direct) designated(c, m->t, off + m->off, -1, 0, d, v);
        else designated(c, m->t, off + m->off, m->boff >= 0 ? off*8 + m->boff : -1, m->bw, d->next, v);
        return;
    }
    error(d, "bad designator");
}

static void initval(InitCtx *c, cp_type *t, int64_t off, int64_t boff, int bw, cp_node *v)
{
    t = ST(t);
    if (isvec(t)) {   // a vector: its elements, in order
        if (v->kind != CP_E_INITLIST) {
            c->fn(c, t, off, boff, bw, v);
            return;
        }
        int64_t es;
        int n = vlanes(t, &es), i = 0;
        for (cp_node *it = v->list; it && i < n; it = it->next, i++) {
            initval(c, t->base, off + i*es, -1, 0, it->a);
        }
        return;
    }
    if (isboxed(t)) {   // a scalar, though handled by address
        if (v->kind == CP_E_INITLIST) {
            if (v->list) initval(c, t, off, boff, bw, v->list->a);
            return;
        }
        c->fn(c, t, off, boff, bw, v);
        return;
    }
    if (v->kind == CP_E_INITLIST && isarr(t) && v->list && !v->list->next && v->list->a
            && v->list->a->kind != CP_E_INITLIST && isstrlit(v->list->a) && isint(t->base)) {
        v = v->list->a;   // char s[] = {"..."}: the braces are optional
    }
    if (v->kind == CP_E_INITLIST) {
        if (isagg(t)) initagg(c, t, off, v->list, 1);
        else if (v->list) initval(c, t, off, boff, bw, v->list->a);
        return;
    }
    if (isagg(t) && !fits(v, t)) {
        // brace elision from a single value: the first scalar inside
        if (isarr(t)) initval(c, t->base, off, -1, 0, v);
        else if (members(t)->n) {
            Mem *m = &members(t)->m[0];
            initval(c, m->t, off + m->off, m->boff >= 0 ? off*8 + m->boff : -1, m->bw, v);
        }
        return;
    }
    c->fn(c, t, off, boff, bw, v);
}

// a designator chain: the rest of it designates inside the subobject t,
// and the items after it continue there, as far as t goes
static cp_node *initchain(InitCtx *c, cp_type *t, int64_t off, cp_node *it, cp_node *d)
{
    cp_node *first = it, *keep = it->b;
    first->b = d->next;
    c->lead = first;
    it = initagg(c, t, off, it, 0);
    first->b = keep;
    if (it == first) it = it->next;   // not taken: never loop on it
    return it;
}

static cp_node *initagg(InitCtx *c, cp_type *t, int64_t off, cp_node *it, int braced)
{
    t = ST(t);
    if (isarr(t)) {
        cp_type *et = ST(t->base);
        int64_t es = et->size > 0 ? et->size : 0, n = t->len, idx = 0;
        while (it) {
            cp_node *v = it->a, *d = it->b;
            if (d) {
                if (!braced && it != c->lead) return it;
                if (d->kind != CP_E_DINDEX) { error(d, "bad designator"); return 0; }
                int64_t lo = constof(d->a), hi = d->b ? constof(d->b) : lo;
                if (d->next && hi == lo && isagg(et)) {   // [1].x = v, w: w follows v inside
                    it = initchain(c, et, off + lo*es, it, d);
                    idx = lo + 1;
                    continue;
                }
                int outer = c->inrange;
                if (hi > lo && !outer) { c->inrange = 1; c->nseen = 0; }
                for (int64_t k = lo; k <= hi; k++) designated(c, et, off + k*es, -1, 0, d->next, v);
                c->inrange = outer;
                idx = hi + 1;
                it = it->next;
                continue;
            }
            if (n >= 0 && idx >= n) {
                if (!braced) return it;
                it = it->next;
                continue;
            }
            if (isagg(et) && !fits(v, et)) {
                it = initagg(c, et, off + idx*es, it, 0);
                idx++;
                continue;
            }
            initval(c, et, off + idx*es, -1, 0, v);
            idx++;
            it = it->next;
        }
        return 0;
    }
    Mems *ms = members(t);
    int i = 0, isunion = ST(t)->kind == CP_T_UNION;
    while (it) {
        cp_node *v = it->a, *d = it->b;
        if (d) {
            if (!braced && it != c->lead) return it;
            if (d->kind != CP_E_DFIELD) { error(d, "bad designator"); return 0; }
            int direct = 1;
            int j = findmem(ms, d->text, &direct);
            if (j < 0) { error(d, "no member '%.*s'", (int)d->text.len, d->text.data); return 0; }
            Mem *m = &ms->m[j];
            if (direct && d->next && isagg(m->t)) {   // .s.c = v, w: w follows v inside
                it = initchain(c, m->t, off + m->off, it, d);
                i = j + 1;
                continue;
            }
            if (!direct) designated(c, m->t, off + m->off, -1, 0, d, v);
            else designated(c, m->t, off + m->off, m->boff >= 0 ? off*8 + m->boff : -1, m->bw, d->next, v);
            i = j + 1;
            it = it->next;
            continue;
        }
        if (i >= ms->n || (isunion && i > 0)) {
            if (!braced) return it;
            it = it->next;
            continue;
        }
        Mem *m = &ms->m[i];
        if (isagg(m->t) && !fits(v, m->t)) {
            it = initagg(c, m->t, off + m->off, it, 0);
            i++;
            continue;
        }
        initval(c, m->t, off + m->off, m->boff >= 0 ? off*8 + m->boff : -1, m->bw, v);
        i++;
        it = it->next;
    }
    return 0;
}

// static initializers: bytes and relocations

static int caddr(cp_node *e, char const **sym, int64_t *off);

// the value of a constant expression: an integer (sym null) or an address
static int cvalue(cp_node *e, char const **sym, int64_t *off)
{
    cp_type *t = ST(e->ty);
    if (e->isconst == 1) {
        *sym = 0;
        *off = e->cval;
        return 1;
    }
    if (isarr(t) || isfunc(t)) return caddr(e, sym, off);
    switch (e->kind) {
    case CP_E_UNARY:
        if (e->op == CP_AMP) return caddr(e->a, sym, off);
        if (e->op == CP_K_EXTENSION) return cvalue(e->a, sym, off);
        break;
    case CP_E_CAST:
        if (isint(t) && ST(t)->size < 8) break;
        return cvalue(e->a, sym, off);
    case CP_E_BINARY:
        if (e->op == CP_PLUS || e->op == CP_MINUS) {
            cp_node *p = e->a, *i = e->b;
            if (!isptrlike(p->ty)) { p = e->b; i = e->a; }
            if (!isptrlike(p->ty) || !i->isconst) break;
            if (!cvalue(p, sym, off)) return 0;
            cp_type *pt = ptarget(p->ty);
            int64_t es = pt && pt->size > 0 ? pt->size : 1;
            *off += (e->op == CP_MINUS ? -1 : 1) * i->cval * es;
            return 1;
        }
        break;
    case CP_E_COND:
        if (e->a->isconst == 1) return cvalue(e->a->cval ? (e->b ? e->b : e->a) : e->c, sym, off);
        break;
    case CP_E_COMMA:
        return cvalue(e->b, sym, off);
    case CP_E_LABELADDR:   // computed goto: labels are numbered
        *sym = 0;
        *off = (intptr_t)mapget(&addrlabels, e->ref);
        return 1;
    }
    return 0;
}

// the address of a constant lvalue
static int caddr(cp_node *e, char const **sym, int64_t *off)
{
    switch (e->kind) {
    case CP_E_IDENT: {
        cp_sym *s = e->ref ? e->ref->sym : 0;
        if (!s || (s->kind == CP_SYM_VAR && !(s->flags & (CP_YF_STATICDUR | CP_YF_THREADDUR))
                   && s->depth > 0 && !mapget(&gnames, s))) return 0;
        *sym = linkname(s);
        *off = 0;
        return 1;
    }
    case CP_E_STRING:
        *sym = staticobj(e->ty, e, AV_STATIC | AV_RDONLY, 0);
        *off = 0;
        return 1;
    case CP_E_COMPOUND:
        *sym = staticobj(e->ty, e->a, AV_STATIC, 0);
        *off = 0;
        return 1;
    case CP_E_MEMBER: {
        cp_type *rt;
        if (e->op == CP_ARROW) {
            if (!cvalue(e->a, sym, off)) return 0;
            rt = ptarget(e->a->ty);
        } else {
            if (!caddr(e->a, sym, off)) return 0;
            rt = ST(e->a->ty);
        }
        cp_field *f = member(rt, e->text);
        if (!f) return 0;
        *off += f->offset;
        return 1;
    }
    case CP_E_INDEX: {
        cp_node *a = e->a, *b = e->b;
        if (!isptrlike(a->ty)) { cp_node *t = a; a = b; b = t; }
        if (!b->isconst || !cvalue(a, sym, off)) return 0;
        cp_type *et = ptarget(a->ty);
        *off += b->cval * (et && et->size > 0 ? et->size : 1);
        return 1;
    }
    case CP_E_UNARY:
        if (e->op == CP_STAR) return cvalue(e->a, sym, off);
        if (e->op == CP_K_EXTENSION) return caddr(e->a, sym, off);
        break;
    }
    return 0;
}

static void putbytes(InitCtx *c, int64_t off, uint64_t v, int64_t n)
{
    for (int64_t i = 0; i < n && off + i < c->size; i++) c->b[off + i] = (uint8_t)(v >> (8*i));
}

// the value of a constant _Complex expression
static int ceval(cp_node *e, long double *re, long double *im)
{
    long double a, b, c, d;
    cp_type *t = ST(e->ty);
    if (iscplx(t) && (e->kind == CP_E_FLOAT || e->kind == CP_E_INT || e->kind == CP_E_CHAR)) {
        *re = 0;
        *im = e->kind == CP_E_FLOAT ? ldlit(e) : (long double)e->ival;
        return 1;
    }
    if (!iscplx(t)) {
        *im = 0;
        if (ldeval(e, re)) return 1;
        if (e->isconst == 1) { *re = isuns(t) ? (long double)(uint64_t)e->cval : (long double)e->cval; return 1; }
        if (e->isconst == 2) { *re = e->fval; return 1; }
        return 0;
    }
    switch (e->kind) {
    case CP_E_CAST:
        return ceval(e->a, re, im);
    case CP_E_UNARY:
        if (!ceval(e->a, &a, &b)) return 0;
        if (e->op == CP_MINUS) { *re = -a; *im = -b; return 1; }
        if (e->op == CP_TILDE) { *re = a; *im = -b; return 1; }
        if (e->op == CP_PLUS || e->op == CP_K_EXTENSION) { *re = a; *im = b; return 1; }
        return 0;
    case CP_E_BINARY:
        if (!ceval(e->a, &a, &b) || !ceval(e->b, &c, &d)) return 0;
        if (e->op == CP_PLUS) { *re = a + c; *im = b + d; return 1; }
        if (e->op == CP_MINUS) { *re = a - c; *im = b - d; return 1; }
        if (e->op == CP_STAR) { *re = a*c - b*d; *im = a*d + b*c; return 1; }
        return 0;
    case CP_E_CALL:
        if (namedis(e->a, "__builtin_complex") && e->list && e->list->next) {
            long double x, y, z;
            if (!ceval(e->list, re, &x) || !ceval(e->list->next, &y, &z)) return 0;
            *im = y;
            return 1;
        }
        return 0;
    }
    return 0;
}

static void putld(uint8_t *p, av_type et, long double v)
{
    if (et == AV_F80) memcpy(p, &v, 10);
    else if (et == AV_F64) { double d = (double)v; memcpy(p, &d, 8); }
    else if (et == AV_F32) { float f = (float)v; memcpy(p, &f, 4); }
    else { int64_t i = (int64_t)v; memcpy(p, &i, (size_t)esize(et)); }
}

static void sfn(InitCtx *c, cp_type *t, int64_t off, int64_t boff, int bw, cp_node *v)
{
    t = ST(t);
    if (off < 0 || off >= c->size) {
        if (t->size) return;   // excess or out of range: ignored
    }
    if (isarr(t) && isstrlit(v)) {
        while (v->kind != CP_E_STRING) v = v->a;
        int64_t n = v->sval.len;
        if (n > t->size - 0 && t->size >= 0) n = t->size;
        for (int64_t i = 0; i < n && off + i < c->size; i++) c->b[off + i] = (uint8_t)v->sval.data[i];
        return;
    }
    if (isbig(t)) {   // a constant up to 64 bits, extended
        int64_t k = v->kind == CP_E_INT ? v->ival : v->cval;
        if (v->kind != CP_E_INT && v->isconst != 1) {
            error(v, "initializer is not a constant");
            c->ok = 0;
            return;
        }
        int uns = cp_typeis(v->ty, CP_IS_UNSIGNED);
        for (int64_t i = 0; i < (t->len + 63) / 64; i++) {
            putbytes(c, off + 8*i, i == 0 ? (uint64_t)k : (k < 0 && !uns) ? ~(uint64_t)0 : 0, 8);
        }
        return;
    }
    if (iscplx(t)) {
        long double re, im;
        if (!ceval(v, &re, &im)) {
            error(v, "initializer is not a constant");
            c->ok = 0;
            return;
        }
        av_type et = celem(t);
        putld(c->b + off, et, re);
        putld(c->b + off + esize(et), et, im);
        return;
    }
    if (isrec(t)) {
        cp_node *x = v;
        while (x->kind == CP_E_UNARY && x->op == CP_K_EXTENSION) x = x->a;
        if (x->kind == CP_E_COMPOUND) {
            initval(c, t, off, -1, 0, x->a);
            return;
        }
        error(v, "initializer is not a constant");
        c->ok = 0;
        return;
    }
    // a later initializer replaces an earlier one
    for (int i = 0; i < c->nr; i++) {
        if (c->r[i].off < off + (t->size > 0 ? t->size : 1) && c->r[i].off + (wasm ? 4 : 8) > off) {
            c->r[i--] = c->r[--c->nr];
        }
    }
    av_type at = sty(t, v);
    uint64_t bits;
    long double ldv;
    if (at == AV_I128) {
        u128 x;
        if (!i128eval(v, &x)) {
            error(v, "initializer is not a constant");
            c->ok = 0;
            return;
        }
        putbytes(c, off, (uint64_t)x, 8);
        putbytes(c, off + 8, (uint64_t)(x >> 64), 8);
        return;
    }
    if ((involvesld(v) || (!v->isconst && aflt(at))) && ldeval(v, &ldv)) {
        if (at == AV_F80) {
            memcpy(c->b + off, &ldv, 10);
            return;
        }
        if (at == AV_F64) { double d = (double)ldv; memcpy(&bits, &d, 8); }
        else if (at == AV_F32) { float f = (float)ldv; uint32_t u; memcpy(&u, &f, 4); bits = u; }
        else if (isbool(t)) bits = ldv != 0;
        else bits = isuns(t) ? (uint64_t)ldv : (uint64_t)(int64_t)ldv;
        if (bw > 0) goto bitfield;
        putbytes(c, off, bits, t->size);
        return;
    }
    if (v->isconst == 2 || (v->isconst == 1 && aflt(at))) {
        double d = v->isconst == 2 ? v->fval : isuns(v->ty) ? (double)(uint64_t)v->cval : (double)v->cval;
        if (at == AV_F80) {
            long double ld = (long double)d;
            if (v->isconst == 1) ld = isuns(v->ty) ? (long double)(uint64_t)v->cval : (long double)v->cval;
            memcpy(c->b + off, &ld, 10);
            return;
        }
        if (at == AV_F32) { float f = (float)d; uint32_t u; memcpy(&u, &f, 4); bits = u; }
        else if (at == AV_F64) memcpy(&bits, &d, 8);
        else if (isbool(t)) bits = d != 0;
        else bits = isuns(t) ? (uint64_t)d : (uint64_t)(int64_t)d;
    } else {
        char const *sym = 0;
        int64_t add = 0;
        if (!cvalue(v, &sym, &add)) {
            error(v, "initializer is not a constant");
            c->ok = 0;
            return;
        }
        if (sym) {
            if (t->size != (wasm ? 4 : 8)) {
                error(v, "address does not fit the initialized object");
                return;
            }
            if (c->nr == c->cr) c->r = realloc(c->r, sizeof(*c->r) * (size_t)(c->cr = c->cr*2 + 8));
            c->r[c->nr].off = off;
            c->r[c->nr].sym = sym;
            c->r[c->nr].add = add;
            c->nr++;
            return;
        }
        bits = (uint64_t)add;
        if (isbool(t)) bits = bits != 0;
    }
    if (bw > 0) {
bitfield:
        for (int i = 0; i < bw; i++) {
            int64_t bit = boff + i;
            uint8_t *p = &c->b[bit / 8];
            if ((bits >> i) & 1) *p |= (uint8_t)(1 << (bit % 8));
            else *p &= (uint8_t)~(1 << (bit % 8));
        }
        return;
    }
    putbytes(c, off, bits, t->size);
}


// a static object: returns its symbol name (made up if name is null)
// measures an initializer: c->size becomes the end of the last byte written
static void mfn(InitCtx *c, cp_type *t, int64_t off, int64_t boff, int bw, cp_node *v)
{
    (void)boff; (void)bw;
    t = ST(t);
    int64_t n = t->size > 0 ? t->size : 0;
    if (isarr(t) && isstrlit(v)) {
        while (v->kind != CP_E_STRING) v = v->a;
        if (t->size <= 0) n = v->sval.len;
    } else if (isrec(t)) {
        cp_node *x = v;
        while (x->kind == CP_E_UNARY && x->op == CP_K_EXTENSION) x = x->a;
        if (x->kind == CP_E_COMPOUND) {
            initval(c, t, off, -1, 0, x->a);
            return;
        }
    }
    if (off + n > c->size) c->size = off + n;
}

static char const *staticobj(cp_type *t, cp_node *init, int flags, char const *name)
{
    t = ST(t);
    int64_t size = t->size;
    if (size < 0 && isarr(t)) size = ST(t->base)->size > 0 ? ST(t->base)->size : 1;
    if (size < 0) size = 0;
    Mems *ms = init && isrec(t) ? members(t) : 0;
    if (ms && ms->n && isarr(ms->m[ms->n - 1].t) && ST(ms->m[ms->n - 1].t)->size <= 0) {
        // a flexible array member initialized (GNU C): the object grows
        InitCtx m = {mfn, AV_NONE, 0, size, 0, 0, 0, 1, 0, 0, {0}, {{0}}, 0};
        initval(&m, t, 0, -1, 0, init);
        size = m.size;
    }
    if (!name) name = fmt(".Lc%d", nanon++);
    InitCtx c = {sfn, AV_NONE, xalloc((size_t)size + 1), size, 0, 0, 0, 1, 0, 0, {0}, {{0}}, 0};
    if (init) initval(&c, t, 0, -1, 0, init);
    if (c.nr) flags &= ~AV_RDONLY;
    av_data *d = av_global(M, avs(name), flags);
    int64_t al = t->align > 0 ? t->align : 1;
    if (forcealign > al) al = forcealign;
    av_dalign(d, (int32_t)al);
    // relocations in offset order
    for (int i = 1; i < c.nr; i++) {
        for (int j = i; j > 0 && c.r[j].off < c.r[j-1].off; j--) {
            Rel x = c.r[j];
            c.r[j] = c.r[j-1];
            c.r[j-1] = x;
        }
    }
    int64_t at = 0;
    for (int i = 0; i < c.nr; i++) {
        if (c.r[i].off < at) continue;
        if (c.r[i].off > at) av_dbytes(d, c.b + at, c.r[i].off - at);
        av_daddr(d, avs(c.r[i].sym), c.r[i].add);
        at = c.r[i].off + (wasm ? 4 : 8);   // a pointer
    }
    int nonzero = 0;
    for (int64_t i = at; i < size; i++) nonzero |= c.b[i];
    if (nonzero) av_dbytes(d, c.b + at, size - at);
    else if (size > at) av_dzero(d, size - at);
    free(c.b);
    free(c.r);
    return name;
}

// dynamic initializers: stores into a local object

static void zerofill(av_val p, int64_t size)
{
    if (size > 256) {
        av_call(F, av_sym(F, AV_S("memset")), AV_PTR, AV_ARGS(p, I32(0), I64(size)));
        return;
    }
    int64_t k = 0;
    for (; k + 8 <= size; k += 8) av_store(F, av_add(F, p, I64(k)), I64(0));
    for (; k < size; k++) av_store(F, av_add(F, p, I64(k)), av_int(F, AV_U8, 0));
}

static void dfn(InitCtx *c, cp_type *t, int64_t off, int64_t boff, int bw, cp_node *v)
{
    t = ST(t);
    av_val p = off ? av_add(F, c->base, I64(off)) : c->base;
    if (isarr(t) && isstrlit(v)) {
        cp_node *s = v;
        while (s->kind != CP_E_STRING) s = s->a;
        int64_t n = ST(s->ty)->size;
        if (n > t->size) n = t->size;
        if (n > 0) av_copy(F, av_opaque(M, n, 1), p, rval(s));
        return;
    }
    av_val x = AV_NONE;
    for (int i = 0; c->inrange && i < c->nseen && !x.id; i++) if (c->seen[i] == v) x = c->seenv[i];
    if (!x.id) {
        x = isrec(t) ? recval(t, v, v) : rval(v);
        if (c->inrange && c->nseen < 32) { c->seen[c->nseen] = v; c->seenv[c->nseen++] = x; }
    }
    if (isrec(t)) {
        if (isboxed(t)) x = cvt(x, v->ty, t, v);
        av_copy(F, rect(t, v), p, x);
        return;
    }
    x = cvt(x, v->ty, t, v);
    if (bw > 0) {
        LV lv = {LV_BIT, c->base, t, boff, bw, 0};
        lvstore(lv, x, v);
        return;
    }
    av_store(F, p, x);
}

static void initlocal(av_val base, cp_type *t, cp_node *init)
{
    t = ST(t);
    if (init->kind != CP_E_INITLIST && cp_typeis(t, CP_IS_RECORD) && !cp_typeis(ST(init->ty), CP_IS_RECORD)) {
        recval(t, init, init);   // not brace elision: an error
        return;
    }
    InitCtx c = {dfn, base, 0, t->size, 0, 0, 0, 1, 0, 0, {0}, {{0}}, 0};
    if (init->kind == CP_E_INITLIST || (isagg(t) && !fits(init, t))
            || (isarr(t) && isstrlit(init))) {
        zerofill(base, t->size);
    }
    initval(&c, t, 0, -1, 0, init);
}

// ---------------------------------------------------------------- statements

static int isvolatile(cp_type *t) { return cp_typeis(t, CP_IS_VOLATILE); }

static void localdecl(cp_node *d)
{
    for (cp_node *m = d->list; m; m = m->next) {
        if (m->kind != CP_D_DECLARATOR) continue;
        cp_sym *s = m->sym;
        cp_type *t = ST(m->ty);
        if (d->flags & CP_SC_TYPEDEF) {
            evalvla(m->type);
            continue;
        }
        if (!s || !t || isfunc(t) || (d->flags & CP_SC_EXTERN)) continue;
        if (d->flags & (CP_SC_STATIC | CP_SC_THREAD_LOCAL)) {
            char const *name = fmt("%.*s.%d", (int)s->name.len, s->name.data, nanon++);
            mapput(&gnames, s, (void *)name);
            int fl = AV_STATIC | ((d->flags & CP_SC_THREAD_LOCAL) ? AV_TLS : 0);
            if (cp_typeis(t, CP_IS_CONST) && !isrec(t)) fl |= AV_RDONLY;
            staticobj(t, m->a, fl, name);
            continue;
        }
        loc(m);
        Local *l = xalloc(sizeof(*l));
        av_str nm = {(char *)s->name.data, s->name.len};
        if (isvla(t)) {
            evalvla(m->type);
            l->mem = 1;
            if (nvlas < 256) vlas[nvlas++] = (Vla){curblk, m->tok, av_stacksave(F)};
            l->v = av_alloca(F, sizeval(t, m), 16);
        } else if (curenv && mapget(&curenv->off, s)) {   // used by nested functions
            evalvla(m->type);
            l->mem = 1;
            l->v = av_add(F, envp, I64((intptr_t)mapget(&curenv->off, s) - 1));
            mapput(&curenv->live, s, (void *)1);
        } else if (!isagg(t) && !isboxed(t) && !(s->flags & CP_YF_ADDRTAKEN) && !returns_twice
                   && !symattr(s, "cleanup") && !symattr(s, "__block") && !mapget(&asmmem, s)
                   && !isvolatile(m->ty)) {
            evalvla(m->type);
            l->v = av_var(F, sty(t, m));
        } else {
            evalvla(m->type);
            l->mem = 1;
            l->v = av_local(F, isrec(t) || isarr(t) ? rect(t, m) : sty(t, m));
        }
        if (nm.len) {
            av_name(F, l->v, nm);
            if (!isvla(t)) dtvalue(l->v, t);
        }
        mapput(&locals, s, l);
        if (!m->a && !l->mem) av_undef(F, l->v);   // indeterminate each time it is reached
        if (m->a) {
            if (l->mem) {
                initlocal(l->v, t, m->a);
            } else {
                cp_node *v = m->a;
                if (v->kind == CP_E_INITLIST) v = v->list ? v->list->a : 0;
                if (v) av_set(F, l->v, cvt(rval(v), v->ty, t, v));
                else av_set(F, l->v, zero(sty(t, m)));
            }
        }
        cp_attr *ca = symattr(s, "cleanup");
        cp_sym *cf = ca ? findfunc(attrident(ca)) : 0;
        if (cf && ncln < 512) {   // called with the variable's address when its block ends
            cln[ncln].fn = av_sym(F, avs(linkname(cf)));
            cln[ncln].addr = l->v;
            cln[ncln++].blk = curblk;
        }
    }
}

typedef struct { cp_node **c; int n, cap; cp_node *dflt; } Cases;

static int32_t casewalk(void *ctx, cp_node *n, cp_node *parent)
{
    Cases *cs = ctx;
    (void)parent;
    if (n->kind == CP_S_SWITCH) return 0;
    if (n->kind == CP_S_CASE) {
        if (cs->n == cs->cap) cs->c = realloc(cs->c, sizeof(cp_node *) * (size_t)(cs->cap = cs->cap*2 + 8));
        cs->c[cs->n++] = n;
    }
    if (n->kind == CP_S_DEFAULT) cs->dflt = n;
    if (n->kind >= CP_E_IDENT && n->kind <= CP_E_EXT && n->kind != CP_E_STMTEXPR) return 0;
    return 1;
}

static void switchstmt(cp_node *s)
{
    cp_type *ct = s->a->ty;
    MT m = promote(mt(ct, s));
    av_val v = mcvt(rval(s->a), mt(ct, s), m);
    Cases cs = {0};
    cp_walk(s->b, casewalk, &cs);
    av_label brk = av_newlabel(F);
    int64_t n = 0;
    for (int i = 0; i < cs.n; i++) {
        cp_node *c = cs.c[i];
        int64_t lo = constof(c->a), hi = c->b ? constof(c->b) : lo;
        if (hi - lo >= 64) {
            // a wide range: one compare (a case for each value would make
            // phis with an input for each)
            av_val d = av_sub(F, v, av_int(F, m.t, lo));
            av_label next = av_newlabel(F);
            av_br(F, av_ule(F, d, av_int(F, m.t, hi - lo)), lbl(c), next);
            av_place(F, next);
            continue;
        }
        n += hi - lo + 1;
    }
    int64_t *vals = xalloc(sizeof(int64_t) * (size_t)(n + 1));
    av_label *ls = xalloc(sizeof(av_label) * (size_t)(n + 1));
    int64_t k = 0;
    for (int i = 0; i < cs.n; i++) {
        cp_node *c = cs.c[i];
        int64_t lo = constof(c->a), hi = c->b ? constof(c->b) : lo;
        if (hi - lo >= 64) continue;
        for (int64_t x = lo; x <= hi; x++) {
            vals[k] = x;
            ls[k++] = lbl(c);
        }
    }
    av_jumptable(F, v, cs.dflt ? lbl(cs.dflt) : brk, (int32_t)k, vals, ls);
    free(vals);
    free(ls);
    free(cs.c);
    deadend();
    av_label saved = brklbl;
    int hb = brkh, cb = brkc;
    brklbl = brk;
    brkh = nvlasp;
    brkc = ncln;
    stmt(s->b);
    brklbl = saved;
    brkh = hb;
    brkc = cb;
    av_place(F, brk);
}

static void retstmt(cp_node *s)
{
    if (isvoid(fnret)) {
        if (s->a) discard(s->a);
        runcleanups(0);
        envexit();
        av_ret(F, AV_NONE);
    } else if (!s->a) {
        runcleanups(0);
        envexit();
        if (isrec(fnret)) av_ret(F, av_load(F, rect(fnret, s), av_local(F, rect(fnret, s))));
        else av_ret(F, zero(sty(fnret, s)));
    } else if (isrec(fnret)) {
        av_val x = recval(fnret, s->a, s);
        if (isboxed(fnret)) x = cvt(x, s->a->ty, fnret, s);
        av_val v = av_load(F, rect(fnret, s), x);
        runcleanups(0);
        envexit();
        av_ret(F, v);
    } else {
        av_val v = cvt(rval(s->a), s->a->ty, fnret, s);
        runcleanups(0);
        envexit();
        av_ret(F, v);
    }
    deadend();
}

static void loopbody(cp_node *body, av_label brk, av_label cont)
{
    av_label sb = brklbl, sc = contlbl;
    int hb = brkh, hc = conth;
    int cb = brkc, cc = contc;
    brklbl = brk;
    contlbl = cont;
    brkh = conth = nvlasp;
    brkc = contc = ncln;
    stmt(body);
    brklbl = sb;
    contlbl = sc;
    brkh = hb;
    conth = hc;
    brkc = cb;
    contc = cc;
}

static int hasvla(cp_node *block)
{
    for (cp_node *x = block->list; x; x = x->next) {
        if (x->kind != CP_D_DECL || (x->flags & (CP_SC_TYPEDEF | CP_SC_STATIC | CP_SC_EXTERN))) continue;
        for (cp_node *m = x->list; m; m = m->next) {
            if (m->kind == CP_D_DECLARATOR && isvla(m->ty)) return 1;
        }
    }
    return 0;
}

// GNU inline assembly, through av_inlineasm. Register outputs that are
// not plain variables go through a temporary.
static cp_str strval(cp_node *n)
{
    cp_str r = {0, 0};
    if (n && n->kind == CP_E_STRING) r = n->sval;
    return r;
}

static void asmstmt(cp_node *s)
{
    cp_str tmpl = strval(s->a);
    char buf[8192];
    size_t bn = 0;
    // operands, outputs first, for names and the template
    cp_node *ops[32];
    int nout = 0, nin = 0;
    for (cp_node *o = s->b; o && nout < 30; o = o->next) if (o->kind == CP_S_ASMOPERAND) ops[nout++] = o;
    for (cp_node *o = s->c; o && nout + nin < 30; o = o->next) if (o->kind == CP_S_ASMOPERAND) ops[nout + nin++] = o;
    // asm goto: its labels, numbered after the operands
    av_label glabels[64];
    cp_node *gnodes[64];
    int nglab = 0;
    for (cp_node *l = s->list; l && nglab < 64; l = l->next) {
        if (!l->ref) { error(l, "asm goto: unknown label"); return; }
        gnodes[nglab] = l;
        glabels[nglab++] = lbl(l->ref);
    }
    // %[name] -> %N, %l[name] -> %lN
    for (ptrdiff_t i = 0; i < tmpl.len && bn + 8 < sizeof(buf); i++) {
        char c = tmpl.data[i];
        if (c == '%' && i + 1 < tmpl.len && tmpl.data[i + 1] == '[') {
            ptrdiff_t e = i + 2;
            while (e < tmpl.len && tmpl.data[e] != ']') e++;
            cp_str nm = {tmpl.data + i + 2, e - i - 2};
            int k = -1;
            for (int x = 0; x < nout + nin; x++) {
                if (ops[x]->text.len == nm.len && !memcmp(ops[x]->text.data, nm.data, (size_t)nm.len)) k = x;
            }
            if (k < 0) { error(s, "asm: no operand named %.*s", (int)nm.len, nm.data); return; }
            bn += (size_t)snprintf(buf + bn, sizeof(buf) - bn, "%%%d", k);
            i = e;
            continue;
        }
        if (c == '%' && i + 2 < tmpl.len && tmpl.data[i + 2] == '[' && tmpl.data[i + 1] == 'l') {
            ptrdiff_t e = i + 3;
            while (e < tmpl.len && tmpl.data[e] != ']') e++;
            cp_str nm = {tmpl.data + i + 3, e - i - 3};
            int k = -1;
            for (int x = 0; x < nglab; x++) {
                if (gnodes[x]->text.len == nm.len && !memcmp(gnodes[x]->text.data, nm.data, (size_t)nm.len)) k = x;
            }
            if (k < 0) { error(s, "asm: no label named %.*s", (int)nm.len, nm.data); return; }
            bn += (size_t)snprintf(buf + bn, sizeof(buf) - bn, "%%l%d", nout + nin + k);
            i = e;
            continue;
        }
        if (c == '%' && i + 2 < tmpl.len && tmpl.data[i + 2] == '[' && strchr("kwbqcPa", tmpl.data[i + 1])) {
            ptrdiff_t e = i + 3;
            while (e < tmpl.len && tmpl.data[e] != ']') e++;
            cp_str nm = {tmpl.data + i + 3, e - i - 3};
            int k = -1;
            for (int x = 0; x < nout + nin; x++) {
                if (ops[x]->text.len == nm.len && !memcmp(ops[x]->text.data, nm.data, (size_t)nm.len)) k = x;
            }
            if (k < 0) { error(s, "asm: no operand named %.*s", (int)nm.len, nm.data); return; }
            bn += (size_t)snprintf(buf + bn, sizeof(buf) - bn, "%%%c%d", tmpl.data[i + 1], k);
            i = e;
            continue;
        }
        buf[bn++] = c;
    }
    if (!s->ival) {   // basic asm: no operands, % is literal
        bn = 0;
        for (ptrdiff_t i = 0; i < tmpl.len && bn + 2 < sizeof(buf); i++) {
            if (tmpl.data[i] == '%') buf[bn++] = '%';
            buf[bn++] = tmpl.data[i];
        }
    }
    av_asmop aops[32];
    LV outlv[32];
    av_val tmpv[32];
    for (int i = 0; i < nout + nin; i++) {
        cp_node *o = ops[i];
        cp_str c = strval(o->b);
        int mem = 0, plus = 0;
        for (ptrdiff_t k = 0; k < c.len; k++) {
            mem |= c.data[k] == 'm' || c.data[k] == 'o';
            plus |= c.data[k] == '+';
        }
        int alsoreg = 0;
        for (ptrdiff_t k = 0; k < c.len; k++) alsoreg |= strchr("rqgabcdSDRQxvYtuf", c.data[k]) != 0;
        if (alsoreg) mem = 0;   // "rm", "g": use a register
        aops[i].constraint = (av_str){c.data, c.len};
        tmpv[i] = AV_NONE;
        if (mem) {
            aops[i].val = addr(o->a);
            continue;
        }
        if (i < nout) {
            outlv[i] = lval(o->a);
            av_type t = sty(o->a->ty, o);
            if (isvec(o->a->ty)) {   // a vector (by address): through a variable of its type
                if (llvm) { error(o, "vector operands of inline assembly are not supported for the LLVM target"); return; }
                t = regvec(o->a->ty) ? rect(o->a->ty, o) : AV_I64;
                tmpv[i] = av_var(F, t);
                if (plus) av_set(F, tmpv[i], av_load(F, t, outlv[i].p));
                aops[i].val = tmpv[i];
                continue;
            }
            if (outlv[i].k == LV_VAR && !isbool(o->a->ty)) {
                aops[i].val = outlv[i].p;
            } else {
                av_type vt = t == AV_I8 || t == AV_U8 || t == AV_I16 || t == AV_U16 ? t : t;
                tmpv[i] = av_var(F, vt);
                if (plus) av_set(F, tmpv[i], lvload(outlv[i], o));
                aops[i].val = tmpv[i];
            }
        } else {
            if (o->a->isconst == 1) aops[i].val = av_int(F, vty(o->a->ty, o), o->a->cval);
            else if (isvec(o->a->ty)) {   // its value, from its address
                if (llvm) { error(o, "vector operands of inline assembly are not supported for the LLVM target"); return; }
                aops[i].val = av_load(F, regvec(o->a->ty) ? rect(o->a->ty, o) : AV_I64, rval(o->a));
            } else {
                aops[i].val = rval(o->a);
            }
        }
    }
    char clob[1024];
    size_t cn = 0;
    for (cp_node *x = s->d; x; x = x->next) {
        cp_str c = strval(x);
        if (cn + (size_t)c.len + 2 < sizeof(clob)) {
            memcpy(clob + cn, c.data, (size_t)c.len);
            cn += (size_t)c.len;
            clob[cn++] = ',';
        }
    }
    if (nglab) {
        av_inlineasmgoto(F, (av_str){buf, (ptrdiff_t)bn}, nout, aops, nin, aops + nout,
                         (av_str){clob, (ptrdiff_t)cn}, nglab, glabels);
    } else {
        av_inlineasm(F, (av_str){buf, (ptrdiff_t)bn}, nout, aops, nin, aops + nout,
                     (av_str){clob, (ptrdiff_t)cn});
    }
    for (int i = 0; i < nout; i++) {
        if (tmpv[i].id && isvec(ops[i]->a->ty)) av_store(F, outlv[i].p, tmpv[i]);
        else if (tmpv[i].id) lvstore(outlv[i], cvt(tmpv[i], ops[i]->a->ty, ops[i]->a->ty, s), s);
    }
}

// MSVC __asm blocks: Intel syntax, one instruction a line (; starts a
// comment), C variables named in operands. Each line becomes AT&T for
// anvil's assembler; variables are register operands read and written
// back; labels are local; every register named is clobbered.
static int msreg(cp_str t, int *size)
{
    static char const *const r[] = {"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi","r8","r9","r10","r11",
        "r12","r13","r14","r15","eax","ecx","edx","ebx","esp","ebp","esi","edi","r8d","r9d","r10d","r11d",
        "r12d","r13d","r14d","r15d","ax","cx","dx","bx","sp","bp","si","di","al","cl","dl","bl","ah","ch",
        "dh","bh","sil","dil", 0};
    for (int i = 0; r[i]; i++) {
        size_t n = strlen(r[i]);
        if ((size_t)t.len != n) continue;
        int ok = 1;
        for (size_t k = 0; k < n && ok; k++) ok = (t.data[k] | 0x20) == r[i][k];
        if (ok) { *size = i < 16 ? 8 : i < 32 ? 4 : i < 40 ? 2 : 1; return i; }
    }
    return -1;
}

static int mseq(cp_str t, char const *w)
{
    size_t n = strlen(w);
    if ((size_t)t.len != n) return 0;
    for (size_t k = 0; k < n; k++) if ((t.data[k] | 0x20) != w[k]) return 0;
    return 1;
}

static cp_sym *msvar(cp_str name, int at)
{
    cp_sym *best = 0;
    for (cp_sym *x = U->syms; x; x = x->next) {
        if ((x->kind != CP_SYM_VAR && x->kind != CP_SYM_PARAM) || x->name.len != name.len || memcmp(x->name.data, name.data, (size_t)name.len)) continue;
        if (x->func && x->func != curfnsym) continue;
        if (x->decl && x->decl->tok > at) continue;   // declared after the asm
        if (!best || (x->func && (!best->func || x->decl->tok > best->decl->tok))) best = x;
    }
    return best;
}

static void msasm(cp_node *s)
{
    cp_token *tk = U->toks;
    int a = s->tok, z = (int)s->ival;
    char buf[8192];
    size_t bn = 0;
    av_asmop ops[30];
    cp_sym *vs[30];
    LV lvs[30];
    av_val tmps[30];
    int nops = 0, used = 0;   // registers named (bits)
    cp_str labels[32];
    int nlab = 0;
    // labels first: a name followed by ':' at the start of a line
    for (int i = a; i + 1 < z; i++) {
        if (tk[i + 1].kind == CP_COLON && (i == a || tk[i - 1].line != tk[i].line) && nlab < 9) labels[nlab++] = tk[i].text;
    }
    int i = a;
    while (i < z) {
        // one line: skip __asm, braces and comments
        int line = tk[i].line, e = i;
        while (e < z && tk[e].line == line) e++;
        int j = i, end = e;
        for (int k = i; k < e; k++) if (tk[k].kind == CP_SEMI) { end = k; break; }
        while (j < end && (tk[j].kind == CP_K_ASM || tk[j].kind == CP_LBRACE || tk[j].kind == CP_RBRACE
                           || mseq(tk[j].text, "__asm") || mseq(tk[j].text, "_asm"))) j++;
        while (end > j && tk[end - 1].kind == CP_RBRACE) end--;
        i = e;
        if (j >= end) continue;
        if (j + 1 < end && tk[j + 1].kind == CP_COLON) {   // a label
            for (int l = 0; l < nlab; l++) if (labels[l].len == tk[j].text.len && !memcmp(labels[l].data, tk[j].text.data, (size_t)tk[j].text.len))
                bn += (size_t)snprintf(buf + bn, sizeof buf - bn, "%d:\n", 1 + l);
            j += 2;
            if (j >= end) continue;
        }
        cp_str mn = tk[j++].text;
        // operands, split at top-level commas
        int ob[4], oe[4], no = 0;
        if (j < end) {
            ob[0] = j;
            int depth = 0;
            for (int k = j; k < end; k++) {
                if (tk[k].kind == CP_LBRACK) depth++;
                if (tk[k].kind == CP_RBRACK) depth--;
                if (tk[k].kind == CP_COMMA && !depth && no < 3) { oe[no++] = k; ob[no] = k + 1; }
            }
            oe[no++] = end;
        }
        char opt[4][256];
        int osz[4], sfx = 0;   // operand sizes known from registers or ptr
        for (int q = 0; q < no; q++) {
            char *o = opt[q];
            size_t on = 0;
            osz[q] = 0;
            int k = ob[q];
            if (k < oe[q] && k + 1 < oe[q] && mseq(tk[k + 1].text, "ptr")) {
                cp_str w = tk[k].text;
                sfx = mseq(w, "byte") ? 1 : mseq(w, "word") ? 2 : mseq(w, "dword") ? 4 : mseq(w, "qword") ? 8 : 0;
                k += 2;
            }
            int rs, r;
            if (k + 1 == oe[q] && (r = msreg(tk[k].text, &rs)) >= 0) {
                on += (size_t)snprintf(o + on, 256 - on, "%%%.*s", (int)tk[k].text.len, tk[k].text.data);
                for (size_t c = 1; c < on; c++) o[c] = (char)(o[c] | 0x20);
                osz[q] = rs;
                used |= 1 << (r & 15);
            } else if (k < oe[q] && tk[k].kind == CP_LBRACK) {   // [base + index*scale + disp]
                char base[16] = "", idx[16] = "";
                long long disp = 0, scale = 1;
                int sign = 1;
                for (k++; k < oe[q] && tk[k].kind != CP_RBRACK; k++) {
                    cp_str t = tk[k].text;
                    if (tk[k].kind == CP_PLUS) { sign = 1; continue; }
                    if (tk[k].kind == CP_MINUS) { sign = -1; continue; }
                    if ((r = msreg(t, &rs)) >= 0) {
                        used |= 1 << (r & 15);
                        char *dst = !base[0] && !(k + 1 < oe[q] && tk[k + 1].kind == CP_STAR) ? base : idx;
                        snprintf(dst, 16, "%%%.*s", (int)t.len, t.data);
                        for (char *c = dst + 1; *c; c++) *c = (char)(*c | 0x20);
                        if (k + 2 < oe[q] && tk[k + 1].kind == CP_STAR) { scale = strtoll(tk[k + 2].text.data, 0, 0); k += 2; }
                        continue;
                    }
                    if (tk[k].kind == CP_INTLIT || (t.len && t.data[0] >= '0' && t.data[0] <= '9')) {
                        long long v = strtoll(t.data, 0, 0);
                        if (t.len > 1 && (t.data[t.len - 1] | 0x20) == 'h') v = strtoll(t.data, 0, 16);
                        if (k + 2 < oe[q] && tk[k + 1].kind == CP_STAR && msreg(tk[k + 2].text, &rs) >= 0) {
                            scale = v;   // scale*reg
                            continue;
                        }
                        while (k + 2 < oe[q] && tk[k + 1].kind == CP_STAR && tk[k + 2].text.len
                               && tk[k + 2].text.data[0] >= '0' && tk[k + 2].text.data[0] <= '9') {
                            v *= strtoll(tk[k + 2].text.data, 0, 0);   // constant products
                            k += 2;
                        }
                        disp += sign * v;
                        continue;
                    }
                    error(s, "__asm: %.*s in an address is not supported", (int)t.len, t.data);
                    return;
                }
                on += (size_t)snprintf(o + on, 256 - on, "%lld(%s%s%s", disp, base, idx[0] ? "," : "", idx);
                if (idx[0]) on += (size_t)snprintf(o + on, 256 - on, ",%lld", scale);
                on += (size_t)snprintf(o + on, 256 - on, ")");
            } else if (k + 1 == oe[q] && (tk[k].text.len && tk[k].text.data[0] >= '0' && tk[k].text.data[0] <= '9')) {
                cp_str t = tk[k].text;
                long long v = (t.len > 1 && (t.data[t.len - 1] | 0x20) == 'h') ? strtoll(t.data, 0, 16) : strtoll(t.data, 0, 0);
                snprintf(o, 256, "$%lld", v);
            } else if (k + 2 == oe[q] && tk[k].kind == CP_MINUS) {
                snprintf(o, 256, "$-%lld", strtoll(tk[k + 1].text.data, 0, 0));
            } else if (k + 1 == oe[q] && tk[k].kind == CP_IDENT) {   // a label or a C variable
                int l = 0;
                for (; l < nlab; l++) if (labels[l].len == tk[k].text.len && !memcmp(labels[l].data, tk[k].text.data, (size_t)tk[k].text.len)) break;
                if (l < nlab) {
                    int def = 0;   // defined before this line: backward
                    for (int x = a; x < j; x++) def |= x + 1 < z && tk[x + 1].kind == CP_COLON && tk[x].text.len == labels[l].len
                                                      && !memcmp(tk[x].text.data, labels[l].data, (size_t)labels[l].len);
                    snprintf(o, 256, "%d%c", 1 + l, def ? 'b' : 'f');
                } else {
                    cp_sym *v = msvar(tk[k].text, s->tok);
                    if (!v || !(isint(ST(v->ty)) || isptr(ST(v->ty))) || ST(v->ty)->size > 8) {
                        error(s, "__asm: '%.*s' is not an integer variable in scope", (int)tk[k].text.len, tk[k].text.data);
                        return;
                    }
                    int n = 0;
                    for (; n < nops && vs[n] != v; n++) ;
                    if (n == nops) {
                        if (nops == 30) { error(s, "__asm: too many variables"); return; }
                        cp_node fake = {0};
                        fake.kind = CP_E_IDENT;
                        fake.sym = v;
                        fake.ty = v->ty;
                        fake.text = v->name;
                        fake.tok = s->tok;
                        vs[nops] = v;
                        lvs[nops] = lval(&fake);
                        tmps[nops] = AV_NONE;
                        ops[nops].constraint = AV_S("+r");
                        if (lvs[nops].k == LV_VAR) ops[nops].val = lvs[nops].p;
                        else {
                            tmps[nops] = av_var(F, sty(v->ty, s));
                            av_set(F, tmps[nops], lvload(lvs[nops], s));
                            ops[nops].val = tmps[nops];
                        }
                        nops++;
                    }
                    int sz = (int)ST(v->ty)->size;
                    snprintf(o, 256, "%%%c%d", sz == 8 ? 'q' : sz == 4 ? 'k' : sz == 2 ? 'w' : 'b', n);
                    osz[q] = sz;
                }
            } else {
                error(s, "__asm: operand not supported");
                return;
            }
        }
        // AT&T: the mnemonic (with a size when no register gives one), operands reversed
        int known = 0;
        for (int q = 0; q < no; q++) known |= osz[q] != 0;
        char m[32];
        snprintf(m, sizeof m, "%.*s", (int)mn.len, mn.data);
        for (char *c = m; *c; c++) *c = (char)(*c | 0x20);
        bn += (size_t)snprintf(buf + bn, sizeof buf - bn, "%s%s", m,
                               !known && sfx ? (sfx == 1 ? "b" : sfx == 2 ? "w" : sfx == 4 ? "l" : "q") : "");
        for (int q = no - 1; q >= 0; q--) bn += (size_t)snprintf(buf + bn, sizeof buf - bn, "%s%s", q == no - 1 ? " " : ", ", opt[q]);
        bn += (size_t)snprintf(buf + bn, sizeof buf - bn, "\n");
        if (bn > sizeof buf - 600) { error(s, "__asm: block too long"); return; }
    }
    // the operands: % in the template is %% except for ours
    char out[16384];
    size_t on = 0;
    for (size_t k = 0; k < bn && on + 4 < sizeof out; k++) {
        if (buf[k] == '%' && !(k + 1 < bn && (buf[k + 1] == 'q' || buf[k + 1] == 'k' || buf[k + 1] == 'w' || buf[k + 1] == 'b')
                               && k + 2 < bn && buf[k + 2] >= '0' && buf[k + 2] <= '9')) out[on++] = '%';
        out[on++] = buf[k];
    }
    char clob[256];
    size_t cn = (size_t)snprintf(clob, sizeof clob, "memory,cc");
    static char const *const r64[] = {"rax","rcx","rdx","rbx","rsp","rbp","rsi","rdi","r8","r9","r10","r11","r12","r13","r14","r15"};
    for (int r = 0; r < 16; r++) if ((used >> r) & 1 && r != 4) cn += (size_t)snprintf(clob + cn, sizeof clob - cn, ",%s", r64[r]);
    av_inlineasm(F, (av_str){out, (ptrdiff_t)on}, nops, ops, 0, 0, (av_str){clob, (ptrdiff_t)cn});
    for (int n = 0; n < nops; n++) if (tmps[n].id) lvstore(lvs[n], tmps[n], s);
}

static void stmt(cp_node *s)
{
    if (!s) return;
    if (s->kind != CP_S_COMPOUND && s->kind != CP_D_DECL) loc(s);
    switch (s->kind) {
    case CP_S_COMPOUND: {
        int vla = hasvla(s) && nvlasp < 256;
        if (vla) vlasp[nvlasp++] = av_stacksave(F);
        int mark = ncln, vmark = nvlas;
        cp_node *outer = curblk;
        curblk = s;
        for (cp_node *x = s->list; x; x = x->next) stmt(x);
        runcleanups(mark);
        ncln = mark;
        nvlas = vmark;
        curblk = outer;
        if (vla) av_stackrestore(F, vlasp[--nvlasp]);
        return;
    }
    case CP_D_DECL: localdecl(s); return;
    case CP_D_STATICASSERT: case CP_D_EMPTY: case CP_S_NULL: case CP_S_ATTR:
    case CP_S_LOCALLABEL:
        return;
    case CP_S_EXPR: discard(s->a); return;
    case CP_S_IF: {
        // a constant condition: the other branch is not compiled (code
        // under if (0) may name what does not exist, as gcc allows)
        if (s->a->isconst == 1 && !hasweak(s->a, 0) && !haslabel(s->a->cval ? s->c : s->b)) {
            stmt(s->a->cval ? s->b : s->c);
            return;
        }
        av_label t = av_newlabel(F), f = av_newlabel(F), done = av_newlabel(F);
        int ex = expectof(s->a);
        cond(s->a, t, f);
        av_place(F, t);
        if (ex == 0) av_cold(F);
        stmt(s->b);
        av_jmp(F, done);
        av_place(F, f);
        if (ex == 1 && s->c) av_cold(F);
        stmt(s->c);
        av_place(F, done);
        return;
    }
    case CP_S_WHILE: {
        av_label top = av_newlabel(F), body = av_newlabel(F), done = av_newlabel(F);
        av_place(F, top);
        cond(s->a, body, done);
        av_place(F, body);
        loopbody(s->b, done, top);
        av_jmp(F, top);
        av_place(F, done);
        return;
    }
    case CP_S_DO: {
        av_label top = av_newlabel(F), next = av_newlabel(F), done = av_newlabel(F);
        av_place(F, top);
        loopbody(s->b, done, next);
        av_place(F, next);
        loc(s->a);
        cond(s->a, top, done);
        av_place(F, done);
        return;
    }
    case CP_S_FOR: {
        av_label top = av_newlabel(F), body = av_newlabel(F), next = av_newlabel(F),
                 done = av_newlabel(F);
        int mark = ncln;   // the declaration's cleanups run when the loop ends
        cp_node *outer = curblk;
        curblk = s;
        if (s->d) stmt(s->d);
        av_place(F, top);
        if (s->a) {
            loc(s->a);
            cond(s->a, body, done);
        }
        av_place(F, body);
        loopbody(s->b, done, next);
        av_place(F, next);
        if (s->c) {
            loc(s->c);
            discard(s->c);
        }
        av_jmp(F, top);
        av_place(F, done);
        runcleanups(mark);
        ncln = mark;
        curblk = outer;
        return;
    }
    case CP_S_SWITCH: switchstmt(s); return;
    case CP_S_CASE: case CP_S_DEFAULT:
        av_place(F, lbl(s));
        stmt(s->c);
        return;
    case CP_S_LABEL:
        av_place(F, lbl(s));
        stmt(s->a);
        return;
    case CP_D_FUNC:   // a nested function: compiled after this one
        if (nnest == cnest) nestq = realloc(nestq, sizeof(*nestq) * (size_t)(cnest = cnest*2 + 8));
        nestq[nnest++] = s;
        return;
    case CP_S_GOTO:
        if (s->ref) {
            int i = 0;   // the cleanups of statements not around the label run
            while (i < ncln && encloses(cln[i].blk, s->ref)) i++;
            runcleanups(i);
            int v = 0;   // VLAs before the label in blocks around it stay
            while (v < nvlas && encloses(vlas[v].blk, s->ref) && vlas[v].tok < s->ref->tok) v++;
            if (v < nvlas) av_stackrestore(F, vlas[v].sp);
            av_jmp(F, lbl(s->ref));
        } else error(s, "goto to an unknown label");
        deadend();
        return;
    case CP_S_GOTOPTR: {
        // every goto *p jumps to one dispatch block, placed at the end
        av_val v = av_cast(F, AV_I64, rval(s->a));
        if (!gotovar.id) {
            gotovar = av_var(F, AV_I64);
            gotolbl = av_newlabel(F);
        }
        av_set(F, gotovar, v);
        av_jmp(F, gotolbl);
        deadend();
        return;
    }
    case CP_S_BREAK:
        runcleanups(brkc);
        if (nvlasp > brkh) av_stackrestore(F, vlasp[brkh]);
        av_jmp(F, brklbl);
        deadend();
        return;
    case CP_S_CONTINUE:
        runcleanups(contc);
        if (nvlasp > conth) av_stackrestore(F, vlasp[conth]);
        av_jmp(F, contlbl);
        deadend();
        return;
    case CP_S_RETURN: retstmt(s); return;
    case CP_S_TRY: {
        // __finally runs on every way out of the __try block; __except
        // handlers never run (Linux has no structured exceptions)
        av_label end = av_newlabel(F), sl = leavelbl;
        int sc = leavec;
        leavelbl = end;
        leavec = ncln;
        cp_node *h = s->b;
        int fin = h && h->kind == CP_S_FINALLY && ncln < 512;
        if (fin) {
            memset(&cln[ncln], 0, sizeof(cln[ncln]));
            cln[ncln].fin = h->b;
            cln[ncln++].blk = s;
        }
        stmt(s->a);
        av_jmp(F, end);
        av_place(F, end);
        if (fin) {
            ncln--;
            stmt(h->b);
        }
        leavelbl = sl;
        leavec = sc;
        return;
    }
    case CP_S_LEAVE:
        runcleanups(leavec + 1);
        av_jmp(F, leavelbl);
        deadend();
        return;
    case CP_S_MSASM: msasm(s); return;
    case CP_S_ASM: asmstmt(s); return;
    }
    cp_str k = cp_nodename(s->kind);
    error(s, "unsupported statement (%.*s)", (int)k.len, k.data);
}

static av_val stmtexpr(cp_node *e)
{
    cp_node *c = e->a;
    av_val r = I32(0);
    for (cp_node *x = c ? c->list : 0; x; x = x->next) {
        if (!x->next && x->kind == CP_S_EXPR && x->a && !isvoid(x->a->ty)) {
            loc(x);
            r = rval(x->a);
            if (!isrec(x->a->ty) && !isarr(x->a->ty)) {
                // keep the value in a variable: later code may be placed after
                av_val keep = av_var(F, av_typeof(F, r));
                av_set(F, keep, r);
                r = keep;
            }
        } else {
            stmt(x);
        }
    }
    return r;
}

// __has_builtin: true for the builtins avcc compiles. cparse answers as
// the configured compiler would (guess), which is most of GCC's or
// Clang's; avcc has fewer. Keep this in step with builtin(), mathop,
// smallmem and atomicop; cc/tests/builtins.sh checks the names builtin()
// tests for.
static int32_t hasbuiltin(void *ctx, cp_str n, int32_t guess)
{
    (void)ctx;
    static char const *const yes[] = {
        "add_overflow", "add_overflow_p", "alloca", "alloca_with_align", "assume", "assume_aligned",
        "bswap16", "bswap32", "bswap64", "c23_va_start", "choose_expr", "cimag", "cimagf", "cimagl",
        "clrsb", "clrsbl", "clrsbll", "complex", "conj", "conjf", "conjl", "constant_p",
        "convertvector", "creal", "crealf", "creall", "dynamic_object_size", "expect",
        "expect_with_probability", "extract_return_addr", "fabs", "fabsf", "fpclassify",
        "frame_address", "huge_val", "huge_valf", "huge_vall", "ia32_pause", "inf", "inff", "infl",
        "iseqsig", "isfinite", "isgreater", "isgreaterequal", "isinf", "isinf_sign", "isless",
        "islessequal", "islessgreater", "isnan", "isnormal", "isunordered", "launder", "longjmp",
        "memcpy", "memmove", "memset", "mul_overflow", "mul_overflow_p", "nan", "nanf", "nanl",
        "object_size", "offsetof", "prefetch", "return_address", "setjmp", "shuffle", "signbit",
        "signbitf", "signbitl", "speculation_safe_value", "sub_overflow", "sub_overflow_p", "trap",
        "types_compatible_p", "unreachable", "va_arg", "va_copy", "va_end", "va_start", "shufflevector", 0,
    };
    if (startswith(n, "__atomic_") || startswith(n, "__sync_") || startswith(n, "__c11_atomic_")) return guess;
    if (startswith(n, "__builtin_ia32_")) return !a64 && !wasm && !cgen && !llvm && x86known((cp_str){n.data + 15, n.len - 15}, win);
    if (!startswith(n, "__builtin_") || n.len == 10) return 0;
    cp_str b = {n.data + 10, n.len - 10};
    if (cp_equals(b, cp_cstr("cpu_init")) || cp_equals(b, cp_cstr("cpu_supports"))) return !a64 && !wasm && !cgen;   // cpuid
    if ((a64 || wasm || cgen || llvm) && (cp_equals(b, cp_cstr("setjmp")) || cp_equals(b, cp_cstr("longjmp")))) return 0;   // x86-64 asm
    if (cp_equals(b, cp_cstr("wasm_memory_size")) || cp_equals(b, cp_cstr("wasm_memory_grow"))) return wasm;
    for (int i = 0; yes[i]; i++) if (cp_equals(b, cp_cstr((char *)yes[i]))) return 1;
    for (int i = 0; libcbuiltins[i]; i++) if (cp_equals(b, cp_cstr((char *)libcbuiltins[i]))) return 1;
    int prec;
    return bitbuiltin(n) || mathsig(n, &prec) != 0;
}

// ---------------------------------------------------------------- functions

static int32_t prescan(void *ctx, cp_node *n, cp_node *parent)
{
    (void)ctx;
    (void)parent;
    if (n->kind == CP_E_CALL && n->a && n->a->kind == CP_E_IDENT) {
        cp_str t = n->a->text;
        if (namedis(n->a, "__builtin_setjmp")) builtin_setjmp = 1;
        if (startswith(t, "setjmp") || startswith(t, "_setjmp") || startswith(t, "sigsetjmp") || builtin_setjmp
                || startswith(t, "__sigsetjmp") || startswith(t, "savectx")
                || startswith(t, "vfork") || startswith(t, "getcontext")) {
            returns_twice = 1;
        }
    }
    if (n->kind == CP_S_ASM) {   // memory operands that name variables: keep those in memory
        cp_node *lists[2] = {n->b, n->c};   // outputs, inputs (either may be empty)
        for (int li = 0; li < 2; li++) {
            for (cp_node *o = lists[li]; o; o = o->next) {
                if (o->kind != CP_S_ASMOPERAND || !o->b || !o->a) continue;
                cp_str c = strval(o->b);
                if (!memchr(c.data, 'm', (size_t)c.len)) continue;
                cp_node *x = o->a;
                while (x->kind == CP_E_CAST || (x->kind == CP_E_UNARY && x->op == CP_K_EXTENSION)) x = x->a;
                if (x->kind == CP_E_IDENT && x->ref && x->ref->sym) mapput(&asmmem, x->ref->sym, (void *)1);
            }
        }
    }
    if (n->kind == CP_E_LABELADDR && n->ref && !mapget(&addrlabels, n->ref)) {
        mapput(&addrlabels, n->ref, (void *)(intptr_t)(addrlabels.n + 1));
    }
    return 1;
}


// ---------------------------------------------------------------- Clang blocks
//
// A block literal is a stack object: isa, flags, reserved, invoke, the
// descriptor (reserved, size), then the captured variables, copied (or,
// for __block variables, their addresses). The invoke function takes
// the block first. A minimal runtime (weak, so a real one wins) supplies
// _NSConcreteStackBlock and friends, _Block_copy and _Block_release.

static Block *blocksq;       // met in the current function, compiled after it
static int nblocks, cblocks, useblocks;
static Map blockinner;       // symbols declared inside the block being scanned

static int32_t blkdecls(void *ctx, cp_node *n, cp_node *parent)
{
    (void)ctx;
    (void)parent;
    if ((n->kind == CP_D_DECLARATOR || n->kind == CP_D_FUNC) && n->sym) mapput(&blockinner, n->sym, (void *)1);
    return 1;
}

static int32_t blkcaps(void *ctx, cp_node *n, cp_node *parent)
{
    Block *b = ctx;
    (void)parent;
    if (n->kind != CP_E_IDENT || !n->ref || !n->ref->sym) return 1;
    cp_sym *v = n->ref->sym;
    if ((v->kind != CP_SYM_VAR && v->kind != CP_SYM_PARAM) || mapget(&blockinner, v) || !v->func) return 1;
    if (mapget(&gnames, v)) return 1;   // static locals are global
    for (int i = 0; i < b->nvars; i++) if (b->vars[i] == v) return 1;
    b->vars = realloc(b->vars, sizeof(*b->vars) * (size_t)(b->nvars + 1));
    b->offs = realloc(b->offs, sizeof(*b->offs) * (size_t)(b->nvars + 1));
    b->byref = realloc(b->byref, sizeof(*b->byref) * (size_t)(b->nvars + 1));
    int byref = symattr(v, "__block") != 0;
    cp_type *t = ST(v->ty);
    int64_t sz = byref ? 8 : t && t->size > 0 ? t->size : 8, al = byref ? 8 : t && t->align > 0 ? t->align : 8;
    b->size = (b->size + al - 1) & -al;
    b->vars[b->nvars] = v;
    b->offs[b->nvars] = b->size;
    b->byref[b->nvars++] = byref;
    b->size += sz;
    return 1;
}

// a block literal: its object on the stack
static av_val blocklit(cp_node *e)
{
    if (nblocks == cblocks) blocksq = realloc(blocksq, sizeof(*blocksq) * (size_t)(cblocks = cblocks*2 + 8));
    Block *b = &blocksq[nblocks++];
    memset(b, 0, sizeof(*b));
    b->lit = e;
    b->owner = curfnsym;
    b->name = fmt("%.*s.block.%d", curfnsym ? (int)curfnsym->name.len : 0,
                  curfnsym ? curfnsym->name.data : "", nanon++);
    b->size = 32;
    mapclear(&blockinner);
    cp_type *syn = e->type;
    for (cp_node *p = syn ? syn->params : 0; p; p = p->next) {
        for (cp_node *m = p->kind == CP_D_DECL ? p->list : 0; m; m = m->next) {
            if (m->sym) mapput(&blockinner, m->sym, (void *)1);
        }
    }
    cp_walk(e->a, blkdecls, 0);
    cp_walk(e->a, blkcaps, b);
    b->size = (b->size + 7) & -8;
    useblocks = 1;
    av_val p = av_local(F, av_opaque(M, b->size, 8));
    av_store(F, p, av_sym(F, AV_S("_NSConcreteStackBlock")));
    av_store(F, av_add(F, p, I64(8)), I32(0));
    av_store(F, av_add(F, p, I64(12)), I32(0));
    av_store(F, av_add(F, p, I64(16)), av_sym(F, avs(b->name)));
    av_data *d = av_global(M, avs(fmt("%s.desc", b->name)), AV_STATIC | AV_RDONLY);
    av_dint(d, AV_I64, 0);
    av_dint(d, AV_I64, b->size);
    av_store(F, av_add(F, p, I64(24)), av_sym(F, avs(fmt("%s.desc", b->name))));
    for (int i = 0; i < b->nvars; i++) {
        cp_sym *v = b->vars[i];
        cp_node id = {0};
        id.kind = CP_E_IDENT;
        id.ty = v->ty;
        id.sym = v;
        id.text = v->name;
        av_val at = av_add(F, p, I64(b->offs[i]));
        if (b->byref[i]) {
            av_store(F, at, addr(&id));
        } else if (isrec(v->ty)) {
            av_copy(F, rect(v->ty, e), at, rval(&id));
        } else {
            av_store(F, at, rval(&id));
        }
    }
    return p;
}

// the type a block returns: written, or that of its first return
static int32_t blkret(void *ctx, cp_node *n, cp_node *parent)
{
    (void)parent;
    if (n->kind == CP_E_BLOCK) return 0;
    if (n->kind == CP_S_RETURN && n->a && !*(cp_type **)ctx) *(cp_type **)ctx = n->a->ty;
    return 1;
}

static void blockfn(Block *b)
{
    cp_node *e = b->lit;
    cp_type *ft = ST(ST(e->ty)->base);
    fnret = ST(ft->base);
    if (isvoid(fnret)) {   // an unwritten return type: from the returns
        cp_type *rt = 0;
        cp_walk(e->a, blkret, &rt);
        if (rt) fnret = ST(rt);
    }
    av_type rt = isvoid(fnret) ? AV_VOID : isrec(fnret) ? rect(fnret, e) : sty(fnret, e);
    F = av_func(M, avs(b->name), rt);
    av_symflags(M, avs(b->name), AV_STATIC);
    mapclear(&locals);
    mapclear(&labels);
    mapclear(&vlasz);
    returns_twice = builtin_setjmp = 0;
    nvlasp = brkh = conth = 0;
    ncln = brkc = contc = nvlas = 0;
    curblk = 0;
    curenv = 0;
    chainv = AV_NONE;
    gotovar = AV_NONE;
    blockself = av_param(F, AV_PTR);
    for (cp_node *p = e->type ? e->type->params : 0; p; p = p->next) {
        for (cp_node *m = p->kind == CP_D_DECL ? p->list : 0; m; m = m->next) {
            if (m->kind != CP_D_DECLARATOR || isvoid(m->ty) || !m->sym) continue;
            cp_type *t = ST(m->ty);
            av_val v = av_param(F, isrec(t) ? rect(t, m) : sty(t, m));
            Local *l = xalloc(sizeof(*l));
            if (isrec(t)) {
                l->mem = 1;
                l->v = av_addrof(F, v);
            } else {
                l->mem = 1;
                l->v = av_local(F, av_typeof(F, v));
                av_store(F, l->v, v);
            }
            mapput(&locals, m->sym, l);
        }
    }
    curblock = b;
    mapclear(&blockcap);
    for (int i = 0; i < b->nvars; i++) mapput(&blockcap, b->vars[i], (void *)(intptr_t)(i + 1));
    stmt(e->a);
    if (isvoid(fnret)) av_ret(F, AV_NONE);
    else if (isrec(fnret)) av_ret(F, av_load(F, rt, av_local(F, rt)));
    else av_ret(F, zero(rt));
    curblock = 0;
    F = 0;
}

// ---------------------------------------------------------------- nested functions

static cp_sym *scanfn;
static Env *scanenv;

static cp_type *functype(cp_type *syn);

static void envadd(Env *e, cp_sym *v, int64_t size, int64_t align)
{
    if (mapget(&e->off, v)) return;
    if (e->size < 8) e->size = 8;   // slot 0: the function's own chain
    if (align < 1) align = 1;
    e->size = (e->size + align - 1) & -align;
    mapput(&e->off, v, (void *)(intptr_t)(e->size + 1));
    e->size += size > 0 ? size : 1;
}

// inside a nested function: what it uses of scanfn
static int32_t capwalk(void *ctx, cp_node *n, cp_node *parent)
{
    (void)ctx;
    if (n->kind != CP_E_IDENT || !n->ref || !n->ref->sym) return 1;
    cp_sym *v = n->ref->sym;
    if (v->func != scanfn) return 1;
    if (v->kind == CP_SYM_VAR || v->kind == CP_SYM_PARAM) {
        cp_type *t = ST(v->ty);
        if (t && !isvla(t)) envadd(scanenv, v, t->size, t->align);
    } else if (v->kind == CP_SYM_FUNC && !(parent && parent->kind == CP_E_CALL && parent->a == n)) {
        envadd(scanenv, v, 8, 8);   // its trampoline
    }
    return 1;
}

// the body of scanfn: nested definitions, and nested functions whose
// address it takes itself
static int32_t nestwalk(void *ctx, cp_node *n, cp_node *parent)
{
    (void)ctx;
    if (n->kind == CP_D_FUNC) {
        cp_sym *f = n->list ? n->list->sym : 0;
        if (f && !mapget(&gnames, f)) {
            static int seq;
            mapput(&gnames, f, fmt("%.*s.%.*s.%d", (int)scanfn->name.len, scanfn->name.data,
                                    (int)f->name.len, f->name.data, ++seq));
        }
        scanenv->size = scanenv->size < 8 ? 8 : scanenv->size;   // has nested functions
        cp_walk(n->a, capwalk, 0);
        return 0;
    }
    if (n->kind == CP_E_IDENT && n->ref && n->ref->sym && n->ref->sym->kind == CP_SYM_FUNC
            && n->ref->sym->func == scanfn && !(parent && parent->kind == CP_E_CALL && parent->a == n)) {
        envadd(scanenv, n->ref->sym, 8, 8);
    }
    return 1;
}

// the environment of function fn, which must enclose the current one
static av_val envof(cp_sym *fn)
{
    if (curenv && curenv->fn == fn) return envp;
    Env *e = curenv ? curenv->parent : (Env *)mapget(&envs, curfnsym ? curfnsym->func : 0);
    av_val p = chainv;
    while (e && e->fn != fn) {
        p = av_load(F, AV_PTR, p);   // slot 0: that function's own chain
        e = e->parent;
    }
    return p;
}

// a variable or trampoline of an enclosing function: its address, or none
static av_val upaddr(cp_sym *v)
{
    cp_sym *own = v->func;
    if (!own || own == curfnsym || !chainv.id) return AV_NONE;
    Env *e = mapget(&envs, own);
    if (!e) return AV_NONE;
    intptr_t off = (intptr_t)mapget(&e->off, v);
    if (!off || (v->kind != CP_SYM_FUNC && !mapget(&e->live, v))) return AV_NONE;
    return av_add(F, envof(own), I64(off - 1));
}

// a nested function's address: its trampoline
static av_val nestaddr(cp_sym *fn)
{
    if (fn->func == curfnsym && curenv) {
        intptr_t off = (intptr_t)mapget(&curenv->off, fn);
        if (off) return av_load(F, AV_PTR, av_add(F, envp, I64(off - 1)));
    }
    av_val a = upaddr(fn);
    return a.id ? av_load(F, AV_PTR, a) : av_sym(F, avs(linkname(fn)));
}

// at entry: the environment, and the trampolines of nested functions
static void enventer(void)
{
    if (!curenv) return;
    envp = av_local(F, av_opaque(M, curenv->size > 8 ? curenv->size : 8, 16));
    if (chainv.id) av_store(F, envp, chainv);
    curenv->ntramp = 0;
    for (size_t i = 0; i < curenv->off.cap; i++) {
        cp_sym *v = (cp_sym *)curenv->off.e[i].k;
        if (!v || v->kind != CP_SYM_FUNC || curenv->ntramp == 64) continue;
        curenv->tramps[curenv->ntramp++] = v;
    }
    for (int i = 0; i < curenv->ntramp; i++) {
        cp_sym *v = curenv->tramps[i];
        intptr_t off = (intptr_t)mapget(&curenv->off, v);
        av_val args[2] = {av_sym(F, avs(linkname(v))), envp};
        av_val t = av_call(F, av_sym(F, AV_S("__avcc_tramp")), AV_PTR, 2, args);
        if (!i) {   // where to free from at exit
            trampkeep = av_local(F, AV_PTR);
            av_store(F, trampkeep, t);
        }
        av_store(F, av_add(F, envp, I64(off - 1)), t);
        usetramp = 1;
    }
}

// before every return: free the trampolines
static void envexit(void)
{
    if (!curenv || !curenv->ntramp) return;
    av_val a = av_load(F, AV_PTR, trampkeep);
    av_call(F, av_sym(F, AV_S("__avcc_trampfree")), AV_VOID, 1, &a);
}

static cp_type *functype(cp_type *syn)
{
    while (syn && syn->kind != CP_T_FUNC) syn = syn->base;
    return syn;
}

static void funcdef(cp_node *d)
{
    cp_node *decl = d->list;
    cp_sym *s = decl->sym;
    cp_type *ft = ST(decl->ty);
    curfn = d;
    fnret = ST(ft->base);
    char const *name = linkname(s);
    av_type rt = isvoid(fnret) ? AV_VOID : isrec(fnret) ? rect(fnret, d) : sty(fnret, d);
    F = av_func(M, avs(name), rt);
    if (gdebug && !isvoid(fnret)) {
        av_dtype d = dtype(fnret);
        if (d > 0) av_dt_return(F, d);
    }
    if (s->linkage == CP_LINK_INTERNAL || s->func) av_symflags(M, avs(name), AV_STATIC);
    else if ((d->flags & CP_SC_INLINE) || symattr(s, "weak")) av_symflags(M, avs(name), AV_WEAK);
    int inlfl;
    {   // inlining hints keep the linkage flags
        int fl = s->linkage == CP_LINK_INTERNAL || s->func ? AV_STATIC
               : (d->flags & CP_SC_INLINE) || symattr(s, "weak") ? AV_WEAK : 0;
        if (symattr(s, "noinline")) fl |= AV_NOINLINE;
        if (symattr(s, "always_inline") || symattr(s, "__forceinline")) fl |= AV_INLINE;
        if (fl & (AV_NOINLINE | AV_INLINE)) av_symflags(M, avs(name), fl);
        inlfl = fl;
    }
    for (int k = 0; k < 2; k++) {   // constructors and destructors: .init_array / .fini_array
        cp_attr *a = symattr(s, k ? "destructor" : "constructor");
        if (!a) continue;
        int64_t prio = attrint(a, -1);
        char const *sec = prio >= 0 ? fmt(k ? ".fini_array.%05d" : ".init_array.%05d", (int)prio)
                                    : (k ? ".fini_array" : ".init_array");
        char const *ent = fmt(".Lctor%d", nanon++);
        av_data *dd = av_global(M, avs(ent), AV_STATIC);
        av_daddr(dd, avs(name), 0);
        av_symsection(M, avs(ent), avs(sec));
    }
    // nested functions: the environment, and the chain from the parent
    curfnsym = s;
    chainv = s->func ? av_chain(F) : AV_NONE;
    Env *env = xalloc(sizeof(*env));
    memset(env, 0, sizeof(*env));
    env->fn = s;
    env->parent = s->func ? mapget(&envs, s->func) : 0;
    scanfn = s;
    scanenv = env;
    cp_walk(d->a, nestwalk, 0);
    curenv = env->size ? env : 0;
    if (curenv) mapput(&envs, s, env);
    nnest = 0;
    nblocks = 0;
    mapclear(&locals);
    mapclear(&labels);
    mapclear(&vlasz);
    mapclear(&addrlabels);
    mapclear(&asmmem);
    returns_twice = builtin_setjmp = 0;
    nvlasp = brkh = conth = 0;
    ncln = brkc = contc = nvlas = 0;
    curblk = 0;
    cp_walk(d->a, prescan, 0);
    if (builtin_setjmp) av_symflags(M, avs(name), (inlfl & ~AV_INLINE) | AV_NOINLINE);
    loc(d);
    // parameters
    cp_type *syn = functype(decl->type);
    // an old-style definition with no prototype in scope takes its
    // arguments promoted (with one, gcc follows the prototype)
    int kr = 0;
    cp_node *ps[1024];
    int np = 0;
    for (cp_node *p = syn ? syn->params : 0; p && np < 1024; p = p->next) {
        if (p->kind == CP_E_IDENT) {
            cp_type *st = ST(decl->sym ? decl->sym->ty : 0);
            kr = (ft->flags & CP_TF_NOPROTO) && (!st || st->kind != CP_T_FUNC || (st->flags & CP_TF_NOPROTO));
        }
        if (p->kind == CP_D_DECL) {
            for (cp_node *m = p->list; m; m = m->next) {
                if (m->kind == CP_D_DECLARATOR && !isvoid(m->ty)) ps[np++] = m;
            }
        } else if (p->kind == CP_E_IDENT) {
            cp_node *found = 0;
            for (cp_node *k = d->b; k && !found; k = k->next) {
                for (cp_node *m = k->list; m; m = m->next) {
                    if (m->text.len == p->text.len && !memcmp(m->text.data, p->text.data, (size_t)p->text.len)) found = m;
                }
            }
            ps[np++] = found ? found : p;
        }
    }
    av_val pv[1024];
    for (int i = 0; i < np; i++) {
        cp_node *m = ps[i];
        cp_type *t = ST(m->ty);
        if (!t) t = ST(m->sym ? m->sym->ty : 0);
        if (isarr(t) || isfunc(t)) t = 0;   // adjusted to a pointer
        av_type at = !t ? AV_PTR : isrec(t) ? rect(t, m) : sty(t, m);
        if (kr && t && !isrec(t)) {
            MT pm = defpromote(t, m);
            at = pm.t;
        }
        pv[i] = av_param(F, at);
    }
    if (ft->flags & CP_TF_VARIADIC) av_variadic(F);
    enventer();
    for (int i = 0; i < np; i++) {
        cp_node *m = ps[i];
        cp_sym *ps_ = m->sym;
        cp_type *t = ST(m->ty);
        if (!ps_) continue;
        Local *l = xalloc(sizeof(*l));
        av_str nm = {(char *)ps_->name.data, ps_->name.len};
        av_val v = pv[i];
        intptr_t eo = curenv ? (intptr_t)mapget(&curenv->off, ps_) : 0;
        if (eo) {   // used by nested functions: kept in the environment
            l->mem = 1;
            l->v = av_add(F, envp, I64(eo - 1));
            if (t && isrec(t)) av_copy(F, rect(t, m), l->v, av_addrof(F, v));
            else {
                if (kr && t && !isarr(t)) v = mcvt(v, defpromote(t, m), mt(t, m));
                av_store(F, l->v, v);
            }
            mapput(&curenv->live, ps_, (void *)1);
        } else if (t && isrec(t)) {
            l->mem = 1;
            l->v = av_addrof(F, v);
        } else {
            if (kr && t && !isarr(t)) {
                MT pm = defpromote(t, m);
                v = mcvt(v, pm, mt(t, m));
            }
            if ((ps_->flags & CP_YF_ADDRTAKEN) || returns_twice || isvolatile(m->ty) || mapget(&asmmem, ps_)) {
                l->mem = 1;
                l->v = av_local(F, av_typeof(F, v));
                av_store(F, l->v, v);
            } else if (kr) {
                l->v = av_var(F, av_typeof(F, v));
                av_set(F, l->v, v);
            } else {
                l->v = v;
            }
        }
        if (nm.len) {
            av_name(F, l->v, nm);
            dtvalue(l->v, t);
        }
        mapput(&locals, ps_, l);
    }
    for (int i = 0; i < np; i++) evalvla(ps[i]->type);
    gotovar = AV_NONE;
    stmt(d->a);
    // falling off the end
    envexit();
    if (isvoid(fnret)) av_ret(F, AV_NONE);
    else if (isrec(fnret)) av_ret(F, av_load(F, rt, av_local(F, rt)));
    else av_ret(F, zero(rt));
    if (gotovar.id) {   // the computed goto dispatch: label numbers to labels
        av_place(F, gotolbl);
        int n = (int)addrlabels.n;
        int64_t *vals = xalloc(sizeof(int64_t) * (size_t)(n + 1));
        av_label *ls = xalloc(sizeof(av_label) * (size_t)(n + 1));
        int k = 0;
        for (size_t i = 0; i < addrlabels.cap; i++) {
            if (!addrlabels.e[i].k) continue;
            vals[k] = (intptr_t)addrlabels.e[i].v;
            ls[k++] = lbl((cp_node *)addrlabels.e[i].k);
        }
        av_label bad = av_newlabel(F);
        av_jumptable(F, gotovar, bad, k, vals, ls);
        av_place(F, bad);
        av_unreachable(F);
        free(vals);
        free(ls);
    }
    F = 0;
    // then the blocks and the nested functions met in the body
    int nb = nblocks;
    Block *bq = xalloc(sizeof(*bq) * (size_t)(nb + 1));
    if (nb) memcpy(bq, blocksq, sizeof(*bq) * (size_t)nb);
    for (int i = 0; i < nb; i++) blockfn(&bq[i]);
    free(bq);
    int nq = nnest;
    cp_node **q = xalloc(sizeof(*q) * (size_t)(nq + 1));
    if (nq) memcpy(q, nestq, sizeof(*q) * (size_t)nq);
    for (int i = 0; i < nq; i++) funcdef(q[i]);
    free(q);
}



// ---------------------------------------------------------------- big _BitInt

static int usebig;   // the module needs the __avcc_bi helpers

static int64_t limbs(cp_type *t) { return (ST(t)->len + 63) / 64; }

static av_val bicall(char const *fn, av_type rt, int n, av_val *args)
{
    usebig = 1;
    return av_call(F, av_sym(F, avs(fn)), rt, n, args);
}

// a big _BitInt from a value of type from
static av_val tobig(av_val v, cp_type *from, cp_type *to)
{
    int64_t n = limbs(to);
    av_val r = av_local(F, rect(to, 0));
    if (isbig(from)) {   // copy what fits, extend the rest
        int64_t m = limbs(from);
        av_val args[6] = {r, I64(n), v, I64(m), I32(!cp_typeis(from, CP_IS_UNSIGNED)), I64(ST(to)->len)};
        bicall("__avcc_bi_conv", AV_VOID, 6, args);
        return r;
    }
    av_val x = !from ? v : isflt(from) ? av_cast(F, AV_I64, v) : mcvt(v, mt(from, 0), (MT){AV_I64, 0});
    av_val args[4] = {r, I64(n), x, I32(!from || !isuns(from))};
    bicall("__avcc_bi_set", AV_VOID, 4, args);
    av_val w[4] = {r, I64(n), I64(ST(to)->len), I32(!cp_typeis(to, CP_IS_UNSIGNED))};
    bicall("__avcc_bi_wrap", AV_VOID, 4, w);
    return r;
}

static av_val bigop(int op, av_val x, cp_type *xt, av_val y, cp_type *yt, cp_type *rt, cp_node *e)
{
    // the operation's type: the big operand's (comparisons: the wider)
    cp_type *ct = isbig(rt) ? ST(rt) : !isbig(xt) ? ST(yt) : !isbig(yt) ? ST(xt)
                : ST(xt)->len >= ST(yt)->len ? ST(xt) : ST(yt);
    int sgn = !cp_typeis(ct, CP_IS_UNSIGNED);
    int64_t n = limbs(ct);
    av_val a = tobig(x, xt, ct);
    if (op == CP_SHL || op == CP_SHR || op == CP_SHLEQ || op == CP_SHREQ) {
        av_val k = isbig(yt) ? av_load(F, AV_I64, y) : mcvt(y, mt(yt, e), (MT){AV_I64, 0});
        av_val r = av_local(F, rect(ct, e));
        av_val args[5] = {r, a, k, I64(n), I32(op == CP_SHL || op == CP_SHLEQ ? 0 : sgn ? 1 : 2)};
        bicall("__avcc_bi_shift", AV_VOID, 5, args);
        av_val w[4] = {r, I64(n), I64(ct->len), I32(sgn)};
        bicall("__avcc_bi_wrap", AV_VOID, 4, w);
        return r;
    }
    av_val b = tobig(y, yt, ct);
    static const struct { int op, code; } ops[] = {
        {CP_PLUS, 0}, {CP_ADDEQ, 0}, {CP_MINUS, 1}, {CP_SUBEQ, 1}, {CP_AMP, 2}, {CP_ANDEQ, 2},
        {CP_OR, 3}, {CP_OREQ, 3}, {CP_XOR, 4}, {CP_XOREQ, 4}, {CP_STAR, 5}, {CP_MULEQ, 5},
        {CP_SLASH, 6}, {CP_DIVEQ, 6}, {CP_PERCENT, 7}, {CP_MODEQ, 7},
    };
    for (size_t i = 0; i < sizeof ops / sizeof *ops; i++) {
        if (ops[i].op != op) continue;
        av_val r = av_local(F, rect(ct, e));
        av_val args[6] = {r, a, b, I64(n), I32(ops[i].code), I32(sgn)};
        bicall("__avcc_bi_op", AV_VOID, 6, args);
        av_val w[4] = {r, I64(n), I64(ct->len), I32(sgn)};
        bicall("__avcc_bi_wrap", AV_VOID, 4, w);
        return r;
    }
    av_val args[4] = {a, b, I64(n), I32(sgn)};
    av_val c = bicall("__avcc_bi_cmp", AV_I32, 4, args);   // -1, 0, 1
    switch (op) {
    case CP_EQ: return av_eq(F, c, I32(0));
    case CP_NE: return av_ne(F, c, I32(0));
    case CP_LT: return av_lt(F, c, I32(0));
    case CP_LE: return av_le(F, c, I32(0));
    case CP_GT: return av_gt(F, c, I32(0));
    case CP_GE: return av_ge(F, c, I32(0));
    }
    error(e, "operator not supported on _BitInt wider than 128 bits");
    return x;
}


// ---------------------------------------------------------------- runtime

// What some features need at run time, in C, compiled into each module
// that uses them (static, or weak where a real runtime may exist).
static char const rt_tramp[] =
    // nested function addresses: mov r10, chain; mov r11, fn; jmp r11,
    // from a per-thread pool of executable pages, freed in call order
    "#ifdef _WIN32\n"
    "void *VirtualAlloc(void *, __SIZE_TYPE__, unsigned, unsigned);\n"
    "#define __avcc_pages() VirtualAlloc(0, 65536, 0x3000, 0x40)\n"
    "#else\n"
    "void *mmap(void *, __SIZE_TYPE__, int, int, int, long);\n"
    "#define __avcc_pages() mmap(0, 65536, 7, 0x22, -1, 0)\n"
    "#endif\n"
    "static __thread char *__avcc_trampnext, *__avcc_trampend;\n"
    "static void *__avcc_tramp(void *fn, void *chain) {\n"
    "    char *p = __avcc_trampnext;\n"
    "    if (p + 32 > __avcc_trampend) { p = __avcc_pages(); __avcc_trampend = p + 65536; }\n"
    "    __avcc_trampnext = p + 32;\n"
    "    *(unsigned short *)p = 0xba49; *(void **)(p + 2) = chain;\n"
    "    *(unsigned short *)(p + 10) = 0xbb49; *(void **)(p + 12) = fn;\n"
    "    *(unsigned *)(p + 20) = 0xe3ff41;\n"
    "    return p;\n"
    "}\n"
    "static void __avcc_trampfree(void *p) { if (p) __avcc_trampnext = p; }\n";
static char const rt_blocks[] =
    // the blocks runtime, minimal: copies of a block are plain heap copies
    "void *malloc(__SIZE_TYPE__); void *memcpy(void *, const void *, __SIZE_TYPE__); void free(void *);\n"
    "__attribute__((weak)) char _NSConcreteStackBlock[32], _NSConcreteGlobalBlock[32], _NSConcreteMallocBlock[32];\n"
    "__attribute__((weak)) void *_Block_copy(const void *b) {\n"
    "    __SIZE_TYPE__ n = (__SIZE_TYPE__)((long long *)*(void **)((char *)b + 24))[1];\n"   // (avcc's layout, 32-bit targets too)
    "    void **c = memcpy(malloc(n), b, n);\n"
    "    c[0] = _NSConcreteMallocBlock;\n"
    "    return c;\n"
    "}\n"
    "__attribute__((weak)) void _Block_release(const void *b) {\n"
    "    if (*(void **)b == _NSConcreteMallocBlock) free((void *)b);\n"
    "}\n";
static char const rt_big[] =
    // _BitInt wider than 128 bits: little-endian 64-bit limbs; each
    // result is wrapped to its width by __avcc_bi_wrap
    "typedef unsigned long long L;\n"
    "static void __avcc_bi_wrap(L *r, long long n, long long bits, int sg) {\n"
    "    long long sh = n*64 - bits;\n"
    "    if (sh > 0) r[n-1] = sg ? (L)((long long)(r[n-1] << sh) >> sh) : r[n-1] << sh >> sh;\n"
    "}\n"
    "static void __avcc_bi_set(L *r, long long n, long long v, int sg) {\n"
    "    r[0] = v;\n"
    "    for (long long i = 1; i < n; i++) r[i] = sg && v < 0 ? ~0ull : 0;\n"
    "}\n"
    "static void __avcc_bi_conv(L *r, long long n, L const *a, long long m, int sg, long long bits) {\n"
    "    L fill = sg && (long long)a[m-1] < 0 ? ~0ull : 0;\n"
    "    for (long long i = 0; i < n; i++) r[i] = i < m ? a[i] : fill;\n"
    "    __avcc_bi_wrap(r, n, bits, sg);\n"
    "}\n"
    "static int __avcc_bi_cmp(L const *a, L const *b, long long n, int sg) {\n"
    "    for (long long i = n - 1; i >= 0; i--) {\n"
    "        if (a[i] == b[i]) continue;\n"
    "        if (i == n - 1 && sg) return (long long)a[i] < (long long)b[i] ? -1 : 1;\n"
    "        return a[i] < b[i] ? -1 : 1;\n"
    "    }\n"
    "    return 0;\n"
    "}\n"
    // kind 0: left, 1: arithmetic right, 2: logical right
    "static void __avcc_bi_shift(L *r, L const *a, long long k, long long n, int kind) {\n"
    "    L t[n], fill = kind == 1 && (long long)a[n-1] < 0 ? ~0ull : 0;\n"
    "    long long q = k / 64, b = k % 64;\n"
    "    for (long long i = 0; i < n; i++) {\n"
    "        long long jl = kind ? i + q : i - q - 1, jh = kind ? i + q + 1 : i - q;\n"
    "        L lo = jl >= 0 && jl < n ? a[jl] : kind ? fill : 0, hi = jh >= 0 && jh < n ? a[jh] : kind ? fill : 0;\n"
    "        t[i] = kind ? lo >> b | hi << 1 << (63 - b) : hi << b | lo >> 1 >> (63 - b);\n"
    "    }\n"
    "    for (long long i = 0; i < n; i++) r[i] = t[i];\n"
    "}\n"
    "static void __avcc_bi_neg(L *r, long long n) {\n"
    "    int c = 1;\n"
    "    for (long long i = 0; i < n; i++) { r[i] = ~r[i] + c; c = c && !r[i]; }\n"
    "}\n"
    // code: 0 add, 1 subtract, 2 and, 3 or, 4 xor, 5 multiply, 6 divide, 7 remainder
    "static void __avcc_bi_op(L *r, L const *a, L const *b, long long n, int code, int sg) {\n"
    "    L t[n], c = 0;\n"
    "    for (long long i = 0; i < n; i++) t[i] = 0;\n"
    "    if (code <= 4) {\n"
    "        for (long long i = 0; i < n; i++) {\n"
    "            L x = a[i], y = b[i], s;\n"
    "            if (code == 0) { s = x + y; t[i] = s + c; c = s < x || t[i] < s; }\n"
    "            else if (code == 1) { s = x - y; t[i] = s - c; c = x < y || s < c; }\n"
    "            else t[i] = code == 2 ? x & y : code == 3 ? x | y : x ^ y;\n"
    "        }\n"
    "    } else if (code == 5) {\n"
    "        for (long long i = 0; i < n; i++) {\n"
    "            c = 0;\n"
    "            for (long long j = 0; i + j < n; j++) {\n"
    "                unsigned __int128 p = (unsigned __int128)a[i] * b[j] + t[i+j] + c;\n"
    "                t[i+j] = (L)p;\n"
    "                c = (L)(p >> 64);\n"
    "            }\n"
    "        }\n"
    "    } else {   // magnitudes by shift and subtract, then the signs\n"
    "        L ua[n], ub[n], rem[n];\n"
    "        int na = sg && (long long)a[n-1] < 0, nb = sg && (long long)b[n-1] < 0;\n"
    "        for (long long i = 0; i < n; i++) { ua[i] = a[i]; ub[i] = b[i]; rem[i] = 0; }\n"
    "        if (na) __avcc_bi_neg(ua, n);\n"
    "        if (nb) __avcc_bi_neg(ub, n);\n"
    "        for (long long bit = n*64 - 1; bit >= 0; bit--) {\n"
    "            __avcc_bi_shift(rem, rem, 1, n, 0);\n"
    "            rem[0] |= ua[bit/64] >> bit%64 & 1;\n"
    "            if (__avcc_bi_cmp(rem, ub, n, 0) >= 0) {\n"
    "                __avcc_bi_op(rem, rem, ub, n, 1, 0);\n"
    "                t[bit/64] |= 1ull << bit%64;\n"
    "            }\n"
    "        }\n"
    "        if (code == 7) for (long long i = 0; i < n; i++) t[i] = rem[i];\n"
    "        if (code == 6 ? na != nb : na) __avcc_bi_neg(t, n);\n"
    "    }\n"
    "    for (long long i = 0; i < n; i++) r[i] = t[i];\n"
    "}\n";

static cp_config *ccfg;

static void funcdef(cp_node *d);
static void globals(void);

// compile what the module's code needs of the runtime into it
static void compilert(void)
{
    char const *parts[3] = {usetramp ? rt_tramp : "", useblocks ? rt_blocks : "", usebig ? rt_big : ""};
    char *src = fmt("%s%s%s", parts[0], parts[1], parts[2]);
    if (!*src) return;
    cp_unit *save = U;
    U = cp_parse(&CA, (cp_str){src, (ptrdiff_t)strlen(src)}, (cp_str){"<avcc runtime>", 14}, ccfg);
    for (cp_error *e = U ? U->errors : 0; e; e = e->next) {
        cp_str m = cp_errorstr(&CA, e);
        if (!e->warning) fprintf(stderr, "avcc: runtime: %.*s\n", (int)m.len, m.data);
    }
    if (U) {
        globals();
        for (cp_node *d = U->decls; d; d = d->next) if (d->kind == CP_D_FUNC) funcdef(d);
    }
    U = save;
}

// ---------------------------------------------------------------- translation units

// asm("name") after a declarator renames the symbol (glibc uses this)
static void asmlabels(void)
{
    for (cp_sym *s = U->syms; s; s = s->next) {
        if (s->kind != CP_SYM_FUNC && s->kind != CP_SYM_VAR) continue;
        for (cp_symref *r = s->decls; r; r = r->next) {
            for (cp_attr *a = r->node ? r->node->attrs : 0; a; a = a->next) {
                if (a->kind != CP_A_ASMLABEL) continue;
                char buf[512];
                size_t n = 0;
                for (int32_t k = a->beg; k < a->end; k++) {   // "" "name": concatenated
                    cp_token *t = &U->toks[k];
                    if (t->kind != CP_STRLIT || t->text.len < 2) continue;
                    size_t l = (size_t)t->text.len - 2;
                    if (n + l >= sizeof(buf)) break;
                    memcpy(buf + n, t->text.data + 1, l);
                    n += l;
                }
                if (n) mapput(&gnames, s, xstrdup(buf, n));
            }
        }
    }
}

static void globals(void)
{
    for (cp_sym *s = U->syms; s; s = s->next) {
        if (s->kind != CP_SYM_VAR || s->depth != 0 || !(s->flags & CP_YF_DEFINED)) continue;
        cp_node *def = s->def && s->def->kind == CP_D_DECLARATOR ? s->def : 0;
        cp_type *t = ST(s->ty);
        if (!t || isfunc(t)) continue;
        int fl = 0;
        if (s->linkage == CP_LINK_INTERNAL) fl |= AV_STATIC;
        if ((s->flags & CP_YF_THREADDUR) || symattr(s, "thread")) fl |= AV_TLS;
        if (symattr(s, "shared")) fl |= AV_SHARED;   // a GPU group's (gpu.h's __shared__)
        if (cp_typeis(s->ty, CP_IS_CONST)) fl |= AV_RDONLY;
        fl = symattrflags(s, fl);
        cp_attr *al = symattr(s, "aligned");
        if (!al) al = symattr(s, "align");   // __declspec(align(n))
        forcealign = al ? attrint(al, 16) : 0;
        staticobj(t, def ? def->a : 0, fl, linkname(s));
        forcealign = 0;
        cp_attr *sa = symattr(s, "section");
        char *sec = sa ? attrstr(sa) : 0;
        if (sec) av_symsection(M, avs(linkname(s)), avs(sec));
        if (gdebug) {
            av_dtype d = dtype(t);
            if (d > 0) av_dt_global(M, avs(linkname(s)), d);
        }
    }
}

// Which function definitions to emit: everything external, plus static
// and inline functions reachable from emitted code or data (as gcc does,
// so unused inline functions in headers are never compiled).
static Map needed;
static cp_node **work;
static int nwork, cwork;

static int32_t vapackwalk(void *ctx, cp_node *n, cp_node *parent)
{
    (void)parent;
    if (namedis(n, "__builtin_va_arg_pack") || namedis(n, "__builtin_va_arg_pack_len")) *(int *)ctx = 1;
    return 1;
}

static int inlineonly(cp_sym *s);
static int gnuinline(cp_node *d);

// Parts (-part): __attribute__((client)) or ((server)) places a function
// on that part; ((boundary)) lets the other part call it (parts/parts.h
// spells them __client__, __server__, __boundary__). Without -part they
// mean nothing: one native program, boundary calls plain calls.
static char const *placement(cp_sym *s)
{
    if (!s || s->kind != CP_SYM_FUNC) return 0;
    int c = symattr(s, "client") != 0, v = symattr(s, "server") != 0;
    return c && v ? 0 : c ? "client" : v ? "server" : 0;   // (both: an error, from compileunit)
}

// placed on the part not being built: only declared here
static int elsewhere(cp_sym *s)
{
    char const *pl = partname ? placement(s) : 0;
    return pl && strcmp(pl, partname);
}

static void need(cp_sym *s)
{
    if (!s || s->kind != CP_SYM_FUNC || !s->def || s->def->kind != CP_D_FUNC) return;
    if (mapget(&needed, s) || elsewhere(s)) return;
    // an inline-only definition (GNU extern inline) passing on its variadic
    // arguments (glibc's error.h and fortified printf): calls go to the
    // external function, as gcc may also do
    cp_node *d = s->def;
    if (inlineonly(s) || ((d->flags & CP_SC_INLINE) && (d->flags & CP_SC_EXTERN) && gnuinline(d))) {
        int pack = 0;
        cp_walk(d->a, vapackwalk, &pack);
        if (pack) return;
    }
    mapput(&needed, s, (void *)1);
    if (nwork == cwork) work = realloc(work, sizeof(*work) * (size_t)(cwork = cwork*2 + 64));
    work[nwork++] = s->def;
}

static int32_t needwalk(void *ctx, cp_node *n, cp_node *parent)
{
    (void)ctx;
    (void)parent;
    if (n->kind == CP_E_IDENT && n->ref && n->ref->sym) need(n->ref->sym);
    if (n->kind == CP_D_DECLARATOR && n->sym) {   // cleanup functions
        cp_attr *a = symattr(n->sym, "cleanup");
        if (a) need(findfunc(attrident(a)));
    }
    return 1;
}

// cparse leaves a member access it cannot resolve untyped, also inside
// sizeof, which is never compiled: configure tests rely on the error
// C99 6.7.4p7: an inline definition only (no external one) when every
// file-scope declaration says inline and none extern
// an attribute anywhere in a declarator (after a return type's *, say)
static int treeattr(cp_node *n, char const *name, int depth)
{
    if (!n || depth > 8) return 0;
    if (cp_findattr(U, n->attrs, name)) return 1;
    for (cp_type *t = n->type; t; t = t->base) if (cp_findattr(U, t->attrs, name)) return 1;
    for (cp_type *t = n->ty; t; t = t->base) if (cp_findattr(U, t->attrs, name)) return 1;
    cp_node *k[4] = {n->a, n->b, n->c, n->d};
    for (int i = 0; i < 4; i++) if (treeattr(k[i], name, depth + 1)) return 1;
    for (cp_node *x = n->list; x; x = x->next) if (treeattr(x, name, depth + 1)) return 1;
    return 0;
}

static int inlineonly(cp_sym *s)
{
    for (cp_symref *r = s->decls; r; r = r->next) {   // GNU's extern inline (gcc's intrinsics): inline only
        cp_node *d = r->node ? cp_ancestor(r->node, CP_D_FUNC) : 0;
        if (d && d->list && (symattr(s, "gnu_inline") || treeattr(d->list, "gnu_inline", 0))) {
            return (d->flags & CP_SC_INLINE) && (d->flags & CP_SC_EXTERN);
        }
    }
    for (cp_symref *r = s->decls; r; r = r->next) {   // its declarations only
        cp_node *d = r->node ? cp_ancestor(r->node, CP_D_DECL) : 0;
        if (!d && r->node) d = cp_ancestor(r->node, CP_D_FUNC);
        if (!d) continue;
        if (!(d->flags & CP_SC_INLINE) || (d->flags & CP_SC_EXTERN)) return 0;
    }
    return 1;
}

// a definition with the gnu_inline attribute (anywhere before its body)
static int gnuinline(cp_node *d)
{
    int32_t end = d->a ? d->a->tok : d->tok;
    for (int32_t k = d->tok; k >= 0 && k < end && k < U->ntoks; k++) {
        cp_str t = U->toks[k].text;
        if ((t.len == 10 && !memcmp(t.data, "gnu_inline", 10)) || (t.len == 14 && !memcmp(t.data, "__gnu_inline__", 14))) return 1;
    }
    return 0;
}

static void externfn(cp_sym *s);
static void gpudesc(cp_sym *s);

static int compileunit(void)
{
    if (nerrors) return 0;
    mapclear(&gnames);
    mapclear(&needed);
    nwork = 0;
    asmlabels();
    globals();
    for (cp_node *d = U->decls; d; d = d->next) {
        if (d->kind == CP_D_FUNC && d->list && d->list->sym) {
            cp_sym *s = d->list->sym;
            // gnu_inline: extern inline is an inline definition only
            int inl = inlineonly(s) || ((d->flags & CP_SC_INLINE) && (d->flags & CP_SC_EXTERN) && gnuinline(d));
            if (s->linkage != CP_LINK_INTERNAL && !inl) need(s);
            if (symattr(s, "constructor") || symattr(s, "destructor") || symattr(s, "used") || gpustage(s) >= 0) need(s);
        } else if (d->kind == CP_D_DECL) {
            for (cp_node *m = d->list; m; m = m->next) {
                if (m->kind == CP_D_DECLARATOR && m->a) cp_walk(m->a, needwalk, 0);
            }
        }
    }
    // aliases: their targets are needed
    for (cp_sym *s = U->syms; s; s = s->next) {
        if (s->depth || (s->kind != CP_SYM_FUNC && s->kind != CP_SYM_VAR)) continue;
        cp_attr *a = symattr(s, "alias");
        char *t = a ? attrstr(a) : 0;
        if (t) need(findfunc((cp_str){t, (ptrdiff_t)strlen(t)}));
    }
    for (int i = 0; i < nwork; i++) cp_walk(work[i]->a, needwalk, 0);
    usetramp = 0;
    usebig = 0;
    useblocks = 0;
    mapclear(&envs);
    gpuloc = 0;
    for (cp_node *d = U->decls; d; d = d->next) {
        if (d->kind == CP_D_FUNC && d->list && d->list->sym && gpustage(d->list->sym) >= 0) gpuloc = 1;
    }
    for (cp_node *d = U->decls; d; d = d->next) {
        if (d->kind == CP_D_FUNC && d->list && mapget(&needed, d->list->sym)) funcdef(d);
    }
    compilert();
    // weak references, and aliases
    for (cp_sym *s = U->syms; s; s = s->next) {
        if (s->depth || (s->kind != CP_SYM_FUNC && s->kind != CP_SYM_VAR)) continue;
        if ((s->kind == CP_SYM_FUNC && !mapget(&needed, s)) || (s->kind == CP_SYM_VAR && !(s->flags & CP_YF_DEFINED))) {
            cp_attr *a = symattr(s, "alias");
            char *t = a ? attrstr(a) : 0;
            if (t) {
                av_alias(M, avs(linkname(s)), avs(t));
                av_symflags(M, avs(linkname(s)), symattrflags(s, s->linkage == CP_LINK_INTERNAL ? AV_STATIC : 0));
            }
        }
        if (!(s->flags & CP_YF_DEFINED) && symattr(s, "weak")) av_symflags(M, avs(linkname(s)), AV_WEAK);
        if ((wasm || cgen) && s->kind == CP_SYM_FUNC && !mapget(&needed, s)) externfn(s);
        else if (partname && elsewhere(s)) externfn(s);   // a boundary function's stub needs its type
        char const *pl = placement(s);
        if (partname && s->kind == CP_SYM_FUNC && symattr(s, "client") && symattr(s, "server")) {
            error(s->decl, "'%.*s' is marked both client and server", (int)s->name.len, s->name.data);
        }
        if (partname && pl) {
            if (symattr(s, "boundary") && s->linkage == CP_LINK_INTERNAL) {
                error(s->decl, "boundary function '%.*s' is static: it is called from another part", (int)s->name.len, s->name.data);
            }
            av_partfn(M, avs(linkname(s)), avs(pl), symattr(s, "boundary") ? AV_PART_BOUNDARY : 0);
        } else if (partname && symattr(s, "boundary")) {
            error(s->decl, "boundary function '%.*s' has no part: mark it client or server", (int)s->name.len, s->name.data);
        }
    }
    if (wasm) {   // what avcc calls itself
        av_type ps[3] = {AV_PTR, AV_I32, AV_I32};
        av_extern(M, AV_S("memset"), AV_PTR, 3, ps, 0);
    }
    // GPU functions: a descriptor in the part they are placed on (with
    // -part), run on that part's devices; never called across parts
    for (cp_node *d = U->decls; d && !nerrors; d = d->next) {
        cp_sym *s = d->kind == CP_D_FUNC && d->list ? d->list->sym : 0;
        if (!s || gpustage(s) < 0) continue;
        if (symattr(s, "boundary")) {
            error(s->decl, "GPU function '%.*s' cannot be a boundary function: launch it from a function of its part", (int)s->name.len, s->name.data);
        } else if (!elsewhere(s)) {
            gpudesc(s);
        }
    }
    return !nerrors;
}

// GPU functions: __attribute__((kernel)), ((vertex)) or ((pixel)) (gpu.h
// spells them __kernel__, __vertex__, __pixel__). Each gets a descriptor
// name__gpu, gpu.h's gpu_fn: its code for Vulkan, WebGPU and WebGL2 (or
// why it cannot run there), and its CPU entry point.
static int gpustage(cp_sym *s)
{
    if (symattr(s, "kernel")) return AV_GPU_KERNEL;
    if (symattr(s, "vertex")) return AV_GPU_VERTEX;
    if (symattr(s, "pixel")) return AV_GPU_PIXEL;
    return -1;
}

static void gpubytes(char const *name, av_str b, int text)   // read-only bytes, 0-terminated text
{
    av_data *d = av_global(M, avs(name), AV_STATIC | AV_RDONLY);
    av_dalign(d, 4);
    av_dbytes(d, b.data, b.len);
    if (text) av_dzero(d, 1);
}

static void gpudesc(cp_sym *s)
{
    char const *name = linkname(s);
    int stage = gpustage(s);
    cp_type *ft = ST(s->ty);
    int64_t argsize = 0;
    if (ft && ft->kind == CP_T_FUNC && ft->nargs > 0 && isptr(ft->args[0])) {
        cp_type *b = ST(ST(ft->args[0])->base);
        if (b && !isvoid(b) && b->size > 0) argsize = b->size;
    }
    static av_arena ga;   // the compiled code, until it is copied into the module
    static int gamade;
    if (!gamade) { ga = av_newarena(1 << 22); gamade = 1; }
    av_mark mk = av_save(&ga);
    av_gpuout o[3];
    char const *code[3] = {0, 0, 0}, *why[3] = {0, 0, 0};
    for (int k = 0; k < 3; k++) {
        double t0 = timing ? now() : 0;
        o[k] = av_gpu(&ga, M, avs(name), stage, k);
        if (timing) fprintf(stderr, "avcc: %s for %s %.2f ms\n", name, k == 0 ? "SPIR-V" : k == 1 ? "WGSL" : "GLSL", now() - t0);
        if (o[k].code.data) {
            code[k] = fmt("%s__gpu%d", name, k);
            gpubytes(code[k], o[k].code, k > 0);
        } else {   // "name (line N): ..." with the file's name for "line "
            why[k] = fmt("%s__gpuwhy%d", name, k);
            av_str w = o[k].why;
            char const *pre = fmt("%s (line ", name);
            size_t pl = strlen(pre);
            if (!gdebug && (size_t)w.len > pl && !memcmp(w.data, pre, pl)) {
                cp_loc l = cp_locof(U, s->def);
                char const *f = fmt("%s (%.*s:%.*s", name, (int)l.file.len, l.file.data, (int)((size_t)w.len - pl), w.data + pl);
                w = avs(f);
            }
            gpubytes(why[k], w, 1);
        }
    }
    int ok = o[0].code.data ? 0 : o[1].code.data ? 1 : 2;
    int32_t flags = o[ok].flags, records = o[2].records, spvlen = o[0].code.data ? (int32_t)o[0].code.len : 0;
    int64_t flat = (int64_t)o[ok].flat;
    av_reset(&ga, mk);
    int words = av_gpucpu(M, avs(name), stage);
    if (words < 0) return;
    char const *nm = fmt("%s__gpuname", name);
    gpubytes(nm, avs(name), 1);
    av_data *d = av_global(M, avs(fmt("%s__gpu", name)), 0);
    av_dalign(d, 8);
    av_daddr(d, avs(nm), 0);
    av_daddr(d, avs(stage == AV_GPU_KERNEL ? name : fmt("%s__cpu", name)), 0);
    for (int k = 0; k < 3; k++) {
        if (code[k]) av_daddr(d, avs(code[k]), 0);
        else av_dint(d, AV_PTR, 0);
    }
    for (int k = 0; k < 3; k++) {
        if (why[k]) av_daddr(d, avs(why[k]), 0);
        else av_dint(d, AV_PTR, 0);
    }
    av_dint(d, AV_I32, spvlen);
    av_dint(d, AV_I32, stage);
    av_dint(d, AV_I32, flags);
    av_dint(d, AV_I32, words);
    av_dint(d, AV_I64, flat);
    av_dint(d, AV_I32, records);
    av_dint(d, AV_I32, argsize);
}

// WebAssembly imports a function with its type: an external function's
// from its prototype (unprototyped ones: from their calls); the C target
// declares it so
static void externfn(cp_sym *s)
{
    cp_type *ft = ST(s->ty);
    if (!ft || ft->kind != CP_T_FUNC || (ft->flags & CP_TF_NOPROTO)) return;
    if (jvm) {   // glibc's headers declare _Float128 functions: unused, not imported
        for (int i = 0; i <= ft->nargs; i++) {
            cp_type *t = ST(i < ft->nargs ? ft->args[i] : ft->base);
            if (t && t->kind == CP_T_BUILTIN && !(t->flags & CP_TF_COMPLEX) && t->basic >= CP_BT_FLOAT128 && t->basic != CP_BT_NULLPTR) return;
        }
    }
    quietty = 1;   // a function of types avcc lacks (_Float128) is skipped: never called
    av_type *ps = xalloc(sizeof(av_type) * (size_t)(ft->nargs + 1));
    for (int i = 0; i < ft->nargs; i++) {
        cp_type *pt = ST(ft->args[i]);
        ps[i] = !pt || isarr(pt) || pt->kind == CP_T_FUNC ? AV_PTR : isrec(pt) ? rect(pt, s->decl) : sty(pt, s->decl);
    }
    cp_type *rt = ST(ft->base);
    av_type r = isvoid(rt) ? AV_VOID : isrec(rt) ? rect(rt, s->decl) : sty(rt, s->decl);
    int bad = quietty == 2;
    quietty = 0;
    if (!bad) av_extern(M, avs(linkname(s)), r, ft->nargs, ps, (ft->flags & CP_TF_VARIADIC) != 0);
    free(ps);
}

// ---------------------------------------------------------------- driver

typedef struct { char **v; int n, cap; } Strs;

static void push(Strs *s, char *x)
{
    if (s->n == s->cap) s->v = realloc(s->v, sizeof(char *) * (size_t)(s->cap = s->cap*2 + 8));
    s->v[s->n++] = x;
}

// -manifest: the boundary functions of every file compiled, one a line as
// av_partmanifest writes them; a function two files declare differently
// is an error (their ids would not match)
static char *mhead;
static Strs mfns, mfrom;

static int mergemanifest(av_str j, char const *file)
{
    char *t = fmt("%.*s", (int)j.len, j.data), *nl = strchr(t, '\n');
    if (!nl) return 1;   // no functions
    *nl = 0;
    if (!mhead) mhead = t;
    for (char *l = nl + 1; *l;) {
        char *e = strchr(l, '\n');
        if (e) *e = 0;
        size_t n = strlen(l);
        if (n >= 2 && !strcmp(l + n - 2, "]}")) l[n -= 2] = 0;   // the last
        else if (n && l[n - 1] == ',') l[--n] = 0;
        char *name = strstr(l, "\"name\": "), *nend = name ? strstr(name + 9, "\", ") : 0;
        int seen = 0;
        for (int k = 0; name && nend && k < mfns.n && !seen; k++) {
            char *o = strstr(mfns.v[k], "\"name\": ");
            if (strncmp(o, name, (size_t)(nend - name + 2))) continue;
            seen = 1;
            if (strcmp(mfns.v[k], l)) {
                fprintf(stderr, "avcc: boundary function %.*s differs between %s and %s:\n  %s\n  %s\n",
                        (int)(nend - name - 9), name + 9, mfrom.v[k], file, mfns.v[k], l);
                return 0;
            }
        }
        if (!seen) {
            push(&mfns, l);
            push(&mfrom, (char *)file);
        }
        if (!e) break;
        l = e + 1;
    }
    return 1;
}

static int writemanifest(void)
{
    if (!mhead) {   // objects carry no manifest
        fprintf(stderr, "avcc: -manifest %s: no source compiled here (it lists the boundary functions of the sources)\n", manifest);
        return 0;
    }
    char *j = mhead;
    for (int k = 0; k < mfns.n; k++) j = fmt("%s%s\n%s", j, k ? "," : "", mfns.v[k]);
    j = fmt("%s]}\n", j);
    if (!av_writefile(manifest, (av_str){j, (ptrdiff_t)strlen(j)}, 0)) {
        fprintf(stderr, "avcc: cannot write %s\n", manifest);
        return 0;
    }
    return 1;
}

static int endswith(char const *s, char const *x)
{
    size_t n = strlen(s), k = strlen(x);
    return n >= k && !strcmp(s + n - k, x);
}

static char *objname(char const *src)
{
    char const *b = strrchr(src, '/');
    b = b ? b + 1 : src;
    char *r = xstrdup(b, strlen(b));
    if (endswith(r, ".c")) r[strlen(r) - 1] = 'o';
    return r;
}

static void *dlopen_(char const *, int);
FILE *popen(char const *, char const *);
int pclose(FILE *);

// A file of the system's compiler and C library (crt1.o, libc.a), or 0.



// shared libraries: found in the -L directories, then the system's

// a shared library's DT_SONAME


// the unit's file-scope asm statements, one per line; its length in *len
static char *toplevelasmtext(size_t *len)
{
    size_t n = 0, cap = 0;
    char *text = 0;
    for (cp_node *d = U->decls; d; d = d->next) {
        if (d->kind != CP_S_ASM || !d->a) continue;
        cp_str t = strval(d->a);
        if (n + (size_t)t.len + 2 > cap) text = realloc(text, cap = (n + (size_t)t.len + 2) * 2);
        memcpy(text + n, t.data, (size_t)t.len);
        n += (size_t)t.len;
        text[n++] = '\n';
    }
    *len = n;
    return text;
}

// the target's assembler (a C compiler driver, for .S files too) and
// linker for -r: the host's, clang for AArch64 (AVCC_A64CC), mingw-w64's
// for Windows (AVCC_WINCC, whose objects are COFF)
static char const *targetcc(void)
{
    if (a64) return getenv("AVCC_A64CC") ? getenv("AVCC_A64CC") : "clang --target=aarch64-linux-gnu";
    if (wasm) return getenv("AVCC_WASMCC") ? getenv("AVCC_WASMCC") : "clang --target=wasm32-wasip1";
    if (win) return getenv("AVCC_WINCC") ? getenv("AVCC_WINCC") : "x86_64-w64-mingw32-gcc";
    return "cc";
}

// the LLVM target's compiler driver (IR to objects and executables)
static char const *llvmcc(void)
{
    if (getenv("AVCC_LLVMCC")) return getenv("AVCC_LLVMCC");
    // (-Wno-override-module: clang's own triple, x86_64-pc-linux-gnu say, may differ in its vendor)
    return a64 ? "clang --target=aarch64-linux-gnu -Wno-override-module" : "clang -Wno-override-module";
}

static char const *targetld(void)
{
    return a64 ? "ld.lld" : win ? "x86_64-w64-mingw32-ld" : wasm ? "wasm-ld" : "ld";
}

// the unit's file-scope asm statements, assembled by the target's
// assembler into obj; 0 if there are none, or on an error (counted)
static int toplevelasm(char const *obj)
{
    size_t n;
    char *text = toplevelasmtext(&n);
    if (!n) return 0;
    char *src = fmt("%s.s", obj);
    FILE *f = fopen(src, "w");
    if (!f || fwrite(text, 1, n, f) != n || fclose(f)) {
        error(U->decls, "cannot write %s", src);
        return 0;
    }
    free(text);
    int r = system(fmt("%s -c -x assembler -o '%s' '%s'", targetcc(), obj, src));
    remove(src);
    cp_node *first = U->decls;
    while (first->kind != CP_S_ASM || !first->a) first = first->next;
    if (r) error(first, "file-scope asm does not assemble");
    return !r;
}

// make rules for -MD and -MMD: the object depends on every file read
static void writedeps(char const *obj)
{
    char const *target = deptarget ? deptarget : obj;
    char *name = depfile ? depfile : 0;
    if (!name) {   // next to the object, .o as .d
        size_t n = strlen(obj);
        name = xalloc(n + 3);
        memcpy(name, obj, n + 1);
        if (n > 2 && !strcmp(name + n - 2, ".o")) name[n - 1] = 'd';
        else strcat(name, ".d");
    }
    FILE *f = fopen(name, "w");
    if (!f) return;
    fprintf(f, "%s:", target);
    for (int k = 0; k < U->nfiles; k++) {
        if ((deps == 2 && U->files[k].system) || U->files[k].path.data[0] == '<') continue;   // <predefined>
        fprintf(f, " \\\n %.*s", (int)U->files[k].path.len, U->files[k].path.data);
    }
    fputc('\n', f);
    for (int k = 1; depphony && k < U->nfiles; k++) {
        if ((deps == 2 && U->files[k].system) || U->files[k].path.data[0] == '<') continue;
        fprintf(f, "\n%.*s:\n", (int)U->files[k].path.len, U->files[k].path.data);
    }
    fclose(f);
}

static av_jit *jitimage;   // -run: its destructors run at exit
static void jitfini(void) { av_jit_ctors(jitimage, 1); }

// Windows: anvil's PE linker with mingw-w64's libraries (the C runtime,
// UCRT through libmsvcrt.a, kernel32, libgcc, -l ones), its built-in entry
// WebAssembly: the objects to files, then wasm-ld with wasi-libc's start
// file, libc and compiler-rt's builtins (from the sysroot)
static char *useld;   // -fuse-ld=: an outside linker (wasm32)
static int keepall;   // -Wl,--no-gc-sections (wasm32)

// The archive -lNAME names, from the -L directories, then dir; 0 if none.
static char *findlib(Strs *ldirs, char const *dir, char const *name)
{
    for (int k = 0; k <= ldirs->n; k++) {
        char *p = fmt("%s/lib%s.a", k < ldirs->n ? ldirs->v[k] : dir, name);
        FILE *f = fopen(p, "rb");
        if (f) { fclose(f); return p; }
    }
    return 0;
}

// compiler-rt's wasm32 builtins in clang's resource directory,
// /usr/lib/clang/VERSION/lib/wasm32-unknown-wasip1 (Arch's wasi-compiler-rt,
// Debian's libclang-rt-dev-wasm32), the newest version first; 0 if none.
static char *clangrt(void)
{
    char *best = 0;
    long bestv = -1;
    DIR *d = opendir("/usr/lib/clang");
    if (!d) return 0;
    for (struct dirent *e; (e = readdir(d));) {
        if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
        char *p = fmt("/usr/lib/clang/%s/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a", e->d_name);
        FILE *f = fopen(p, "rb");
        if (!f) continue;
        fclose(f);
        long v = strtol(e->d_name, 0, 10);
        if (v > bestv) bestv = v, best = p;
    }
    closedir(d);
    return best;
}

static int wasmlink(av_arena *aa, av_module *last, av_str *objbytes, int nob, Strs *objs, int ncomp,
                    Strs *libs, Strs *ldirs, char *out, int nostart, int shared)
{
    char const *o = out ? out : "a.out";
    char const *lib = fmt("%s/lib/wasm32-wasip1", wasiroot);
    char *rt = fmt("%s/libclang_rt.builtins.a", lib);
    FILE *rf = fopen(rt, "rb");
    if (!rf) {   // clang's own: AVCC_WASMRT, else clang's resource directory
        if (getenv("AVCC_WASMRT")) {
            rt = fmt("%s/lib/wasm32-unknown-wasip1/libclang_rt.builtins.a", getenv("AVCC_WASMRT"));
            rf = fopen(rt, "rb");
        } else if ((rt = clangrt())) rf = fopen(rt, "rb");
    }
    if (rf) fclose(rf);
    else rt = 0;
    char *ld = useld ? useld : getenv("AVCC_WASMLD");
    if (js && useld) {
        fprintf(stderr, "avcc: -target js links with anvil's linker (no -fuse-ld)\n");
        return 1;
    }
    if (js) ld = 0;
    if (!ld) {   // anvil's linker: the start file, the objects, then the libraries
        av_str *in = xalloc(sizeof *in * (size_t)(nob + libs->n + 8));
        int n = 0;
        if (!nostart && !shared) {
            in[n] = av_readfile(aa, fmt("%s/crt1-command.o", lib));
            if (!in[n++].data) { fprintf(stderr, "avcc: cannot read %s/crt1-command.o (--sysroot)\n", lib); return 1; }
        }
        for (int k = 0; k < nob; k++) in[n++] = objbytes[k];
        for (int k = 0; k <= libs->n + 1 && !nostart; k++) {
            char const *nm = k < libs->n ? libs->v[k] : k == libs->n ? "setjmp" : "c";
            char *p = findlib(ldirs, lib, nm);
            if (!p) { fprintf(stderr, "avcc: no lib%s.a\n", nm); return 1; }
            in[n++] = av_readfile(aa, p);
        }
        for (int k = 0; k < libs->n && nostart; k++) {
            char *p = findlib(ldirs, lib, libs->v[k]);
            if (!p) { fprintf(stderr, "avcc: no lib%s.a\n", libs->v[k]); return 1; }
            in[n++] = av_readfile(aa, p);
        }
        if (rt && !nostart) in[n++] = av_readfile(aa, rt);
        av_linkopts lo = {0};
        lo.objs = in;
        lo.nobjs = n;
        lo.shared = shared;
        lo.wasmkeepall = keepall;
        av_str map = {0, 0};
        if (js && gdebug) {   // -g: the source map, beside the module
            char const *b = strrchr(o, '/');
            lo.jsmap = &map;
            lo.jsmapurl = avs(fmt("%s.map", b ? b + 1 : o));
        }
        av_str w = av_link(aa, last, &lo);
        if (!w.data) return av_printerrors(last) ? 1 : 1;
        if (!av_writefile(o, w, 0) || (map.data && !av_writefile(fmt("%s.map", o), map, 0))) {
            fprintf(stderr, "avcc: cannot write %s\n", o);
            return 1;
        }
        return 0;
    }
    char *cmd = fmt("%s -m wasm32 -L'%s'", ld, lib);
    if (keepall) cmd = fmt("%s --no-gc-sections", cmd);
    if (shared) cmd = fmt("%s --no-entry --export-dynamic", cmd);
    else if (!nostart) cmd = fmt("%s '%s/crt1-command.o'", cmd, lib);
    Strs tmp = {0};
    av_str lo = last->fns || last->datas ? av_object(aa, last) : (av_str){0, 0};
    if ((last->fns || last->datas) && !lo.data) return av_printerrors(last) ? 1 : 1;
    for (int k = 0; k <= ncomp; k++) {
        av_str b = k < ncomp ? objbytes[k] : lo;
        if (!b.data) continue;
        char *t = fmt("%s.%d.wasm.o", o, k);
        if (!av_writefile(t, b, 0)) {
            fprintf(stderr, "avcc: cannot write %s\n", t);
            return 1;
        }
        push(&tmp, t);
        cmd = fmt("%s '%s'", cmd, t);
    }
    (void)nob;
    for (int k = 0; k < objs->n; k++) cmd = fmt("%s '%s'", cmd, objs->v[k]);
    for (int k = 0; k < ldirs->n; k++) cmd = fmt("%s -L'%s'", cmd, ldirs->v[k]);
    for (int k = 0; k < libs->n; k++) cmd = fmt("%s -l'%s'", cmd, libs->v[k]);
    if (!nostart) {
        cmd = fmt("%s -lsetjmp -lc", cmd);
        if (rt) cmd = fmt("%s '%s'", cmd, rt);
    }
    cmd = fmt("%s -o '%s'", cmd, o);
    if (getenv("AVCC_VERBOSE")) fprintf(stderr, "%s\n", cmd);
    int r = system(cmd);
    for (int k = 0; k < tmp.n; k++) remove(tmp.v[k]);
    return r != 0;
}

// The JVM: the objects and avcc's C library for it (cc/jvm/libc.c,
// compiled here unless -nostdlib; AVCC_JVMLIBC names another source or a
// compiled object) linked by av_link into a jar whose main class is
// named after the output (hello.jar: hello; AVCC_JVMCLASS another).
static int jvmlink(av_arena *aa, av_module *last, av_str *objbytes, int nob, char *out, int nostart, int shared,
                   char const *self)
{
    char const *o = out ? out : "a.out";
    av_str *in = xalloc(sizeof *in * (size_t)(nob + 2));
    int n = 0;
    for (int k = 0; k < nob; k++) in[n++] = objbytes[k];
    if (!nostart) {
        char const *src = getenv("AVCC_JVMLIBC");
        if (!src) {   // next to avcc's source: from where avcc is, or from here
            char const *sl = strrchr(self, '/');
            char *dir = sl ? xstrdup(self, (size_t)(sl - self)) : xstrdup(".", 1);
            char const *const tries[] = {"%s/cc/jvm/libc.c", "%s/../cc/jvm/libc.c", "%s/jvm/libc.c", "%s/../../cc/jvm/libc.c"};
            for (int k = 0; k < 4 && !src; k++) {
                char *p = fmt(tries[k], dir);
                FILE *f = fopen(p, "rb");
                if (f) { fclose(f); src = p; }
            }
            if (!src) {
                char const *here = __FILE__, *hs = strrchr(here, '/');
                char *p = hs ? fmt("%.*s/jvm/libc.c", (int)(hs - here), here) : "jvm/libc.c";
                FILE *f = fopen(p, "rb");
                if (f) { fclose(f); src = p; }
            }
            if (!src) { fprintf(stderr, "avcc: no C library for the JVM (cc/jvm/libc.c; AVCC_JVMLIBC; -nostdlib)\n"); return 1; }
        }
        char *obj = endswith(src, ".c") ? fmt("%s.libc.o", o) : (char *)src;
        if (endswith(src, ".c") && system(fmt("'%s' -target jvm -O2 -c -o '%s' '%s'", self, obj, src))) return 1;
        in[n] = av_readfile(aa, obj);
        if (endswith(src, ".c")) remove(obj);
        if (!in[n++].data) { fprintf(stderr, "avcc: cannot read %s\n", obj); return 1; }
    }
    av_linkopts lo = {0};
    lo.objs = in;
    lo.nobjs = n;
    lo.shared = shared;
    char const *cn = getenv("AVCC_JVMCLASS");
    if (!cn) {   // the output's name, without directories and extension, as a Java name
        char const *b = strrchr(o, '/') ? strrchr(o, '/') + 1 : o;
        char *c = xstrdup(b, strlen(b));
        char *dot = strchr(c, '.');
        if (dot) *dot = 0;
        for (char *p = c; *p; p++) if (!((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_' || *p == '$')) *p = '_';
        if (!*c || (*c >= '0' && *c <= '9')) c = fmt("C%s", c);
        cn = c;
    }
    lo.jvmclass = avs(cn);
    av_str w = av_link(aa, last, &lo);
    if (!w.data) return av_printerrors(last) ? 1 : 1;
    if (!av_writefile(o, w, 0)) {
        fprintf(stderr, "avcc: cannot write %s\n", o);
        return 1;
    }
    return 0;
}

static int winlink(av_arena *aa, av_module *last, av_str *objbytes, int nob, Strs *libs, Strs *ldirs,
                   char *out, int shared, char *sonm)
{
    char const *cc = getenv("AVCC_WINCC") ? getenv("AVCC_WINCC") : "x86_64-w64-mingw32-gcc";
    static char const *const std[] = {"mingw32", "mingwex", "msvcrt", "pthread", "kernel32", "user32", "advapi32", "shell32"};
    int n0 = (int)(sizeof std / sizeof std[0]);
    av_str *all = xalloc(sizeof(av_str) * (size_t)(nob + n0 + libs->n + 1));
    int n = 0;
    for (int k = 0; k < nob; k++) all[n++] = objbytes[k];
    for (int k = 0; k < n0 + libs->n + 1; k++) {
        char const *l = k < n0 ? std[k] : k < n0 + libs->n ? libs->v[k - n0] : 0;
        if (k >= n0 && l && (!strcmp(l, "c") || !strcmp(l, "m") || !strcmp(l, "pthread"))) continue;
        char *f = 0;
        for (int d = 0; l && d < ldirs->n && !f; d++) {
            char *p = fmt("%s/lib%s.a", ldirs->v[d], l);
            FILE *t = fopen(p, "rb");
            if (t) { fclose(t); f = p; }
        }
        if (!f) {   // ask the compiler where its library is
            FILE *p = popen(l ? fmt("%s -print-file-name=lib%s.a", cc, l) : fmt("%s -print-libgcc-file-name", cc), "r");
            char line[4096] = {0};
            if (p && fgets(line, sizeof line, p)) line[strcspn(line, "\n")] = 0;
            if (p) pclose(p);
            if (strchr(line, '/')) f = xstrdup(line, strlen(line));
        }
        av_str b = f ? av_readfile(aa, f) : (av_str){0, 0};
        if (!b.data) {
            fprintf(stderr, "avcc: cannot find %s for Windows\n", l ? fmt("lib%s.a", l) : "libgcc.a");
            return 1;
        }
        all[n++] = b;
    }
    av_linkopts lo = {0};
    lo.objs = all;
    lo.nobjs = n;
    lo.shared = shared;
    char const *name = out ? out : shared ? "a.dll" : "a.exe";
    if (shared) {
        char const *base = strrchr(name, '/');
        lo.soname = avs(sonm ? sonm : base ? (char *)base + 1 : (char *)name);
    }
    av_str x = av_link(aa, last, &lo);
    if (!x.data) return av_printerrors(last) ? 1 : 1;
    if (!av_writefile(name, x, 1)) {
        fprintf(stderr, "avcc: cannot write %s\n", name);
        return 1;
    }
    return 0;
}

// -target t: the flags of one target (avcc takes the last -target given)
static int settarget(char const *t)
{
    win = wasm = cgen = jvm = llvm = js = a64 = 0;
    if (!strcmp(t, "js") || !strcmp(t, "javascript")) wasm = js = 1;
    else if (!strcmp(t, "c") || !strcmp(t, "C") || !strncmp(t, "c-", 2)) {   // c-windows: for Windows' headers
        a64 = 0;
        cgen = 1;
        win = t[1] && (strstr(t, "windows") || strstr(t, "mingw") || strstr(t, "win32"));
        if (t[1] && !win) {
            fprintf(stderr, "avcc: unsupported target %s (c, or c-windows)\n", t);
            return 2;
        }
    } else if (!strcmp(t, "llvm") || !strcmp(t, "llvm-x86_64") || !strcmp(t, "llvm-aarch64")) {
        llvm = 1;
        a64 = !strcmp(t, "llvm-aarch64");
    } else if (!strncmp(t, "aarch64", 7) || !strncmp(t, "arm64", 5)) a64 = 1;
    else if (!strncmp(t, "x86_64", 6) || !strncmp(t, "amd64", 5)) {
        a64 = 0;
        win = strstr(t, "windows") || strstr(t, "mingw") || strstr(t, "win32");
    } else if (!strncmp(t, "jvm", 3) || !strncmp(t, "java", 4)) {
        a64 = 0;
        wasm = jvm = 1;
    } else if (!strncmp(t, "wasm32", 6) && (!t[6] || strstr(t, "wasi"))) {
        a64 = 0;
        wasm = 1;
    } else {
        fprintf(stderr, "avcc: unsupported target %s (x86_64, x86_64-windows-gnu, aarch64, wasm32-wasi, js, jvm, c, c-windows, llvm or llvm-aarch64)\n", t);
        return 2;
    }
    return 0;
}

int main(int argc, char **argv)
{
    timing = getenv("AVCC_TIME") != 0;
    Strs srcs = {0}, objs = {0}, ppargs = {0}, libs = {0}, runargs = {0}, asms = {0}, ldirs = {0}, cfiles = {0}, llfiles = {0};
    push(&ppargs, "-D__AVCC__=" AVCC_MAJOR);   // first: -U can take them back
    push(&ppargs, "-D__AVCC_MINOR__=" AVCC_MINOR);
    char *out = 0;
    int emitllvm = 0;   // -emit-llvm: -c writes bitcode
    char const *target = 0;   // -target's (the last one), applied after the options
    int dumpmachine = 0, march64 = 0;   // -march=armv8: AArch64 (with -target llvm: llvm-aarch64)
    int compileonly = 0, asmout = 0, preprocess = 0, run = 0, isstatic = 0, runfile = 0, dumpir = 0, nostart = 0;
    int asneeded = 1;   // libraries nothing uses are left out (libm is always given)
    int rdynamic = 0;   // -rdynamic, -Wl,-E: the executable exports its globals
    int shared = 0, pic = 0;
    char *sonm = 0;
    int symbolic = 0;   // -Wl,-Bsymbolic
    int maxpage = 0;    // -Wl,-z,max-page-size=N
    char lang = 0;   // from -x: 'c', 's', or 0 (by extension)
    for (int i = 1; i < argc; i++) {
        char *a = argv[i];
        if (runfile) {   // after -run FILE: the program's arguments
            push(&runargs, a);
            continue;
        }
        if (a[0] != '-' || !a[1]) {
            if (lang == 'c' || !a[1]) push(&srcs, a);   // "-": C from stdin
            else if (lang == 's') push(&asms, a);
            else if (endswith(a, ".c") || endswith(a, ".i")) push(&srcs, a);
            else if (endswith(a, ".s") || endswith(a, ".S")) push(&asms, a);
            else push(&objs, a);
            if (run) runfile = 1;
            continue;
        }
        // queries that configure scripts and build systems make
        if (!strcmp(a, "-dumpmachine")) { dumpmachine = 1; continue; }
        if ((!strcmp(a, "-target") && i + 1 < argc) || !strncmp(a, "--target=", 9)) {   // the last one wins
            target = a[1] == '-' ? a + 9 : argv[++i];
            continue;
        }
        if (!strncmp(a, "-march=armv8", 12) || !strncmp(a, "-march=armv9", 12)) { march64 = 1; continue; }
        if (!strncmp(a, "--sysroot=", 10)) { wasiroot = a + 10; continue; }
        if (!strcmp(a, "--sysroot") && i + 1 < argc) { wasiroot = argv[++i]; continue; }
        if (!strcmp(a, "-dumpversion") || !strcmp(a, "-dumpfullversion")) { puts("14"); return 0; }
        if (!strcmp(a, "--version")) { puts("avcc (anvil) " AVCC_MAJOR "." AVCC_MINOR "\nC compiler: cparse front end, anvil back end"); return 0; }
        if (!strncmp(a, "-print-", 7)) return system(fmt("cc '%s'", a)) != 0;   // the system's paths
        if (!strcmp(a, "-c")) compileonly = 1;
        else if (!strcmp(a, "-S")) compileonly = asmout = 1;
        else if (!strcmp(a, "-E")) preprocess = 1;
        else if (!strcmp(a, "-run")) run = 1;
        else if (!strcmp(a, "-dump-ir")) dumpir = 1;
        else if (!strcmp(a, "-fno-c-lines")) cnolines = 1;
        else if (!strcmp(a, "-emit-llvm")) emitllvm = 1;
        else if (!strcmp(a, "-part") && i + 1 < argc) {
            partname = argv[++i];
            if (strcmp(partname, "server") && strcmp(partname, "client")) {
                fprintf(stderr, "avcc: -part %s: the parts are server and client\n", partname);
                return 1;
            }
        }
        else if (!strcmp(a, "-manifest") && i + 1 < argc) manifest = argv[++i];
        else if (!strcmp(a, "-g") || !strncmp(a, "-g", 2)) gdebug = 1;
        else if (!strcmp(a, "-o") && i + 1 < argc) out = argv[++i];
        else if (!strcmp(a, "-static")) isstatic = 1;
        else if (!strcmp(a, "-shared")) shared = pic = 1;
        else if (!strcmp(a, "-rdynamic")) rdynamic = 1;
        else if (!strcmp(a, "-fPIC") || !strcmp(a, "-fpic")) pic = 1;
        else if (!strcmp(a, "-fno-PIC") || !strcmp(a, "-fno-pic")) pic = 0;
        else if (!strcmp(a, "-r")) relocatable = 1;
        else if (!strcmp(a, "-nostdlib") || !strcmp(a, "-nostartfiles")) nostart = 1;
        else if (!strncmp(a, "-l", 2)) {
            // a static library in a -L directory is linked like an object
            char *l = a[2] ? a + 2 : argv[++i], *found = 0;
            for (int k = 0; k < ldirs.n && !found; k++) {
                char *so = fmt("%s/lib%s.so", ldirs.v[k], l), *ar = fmt("%s/lib%s.a", ldirs.v[k], l);
                FILE *t;
                if ((t = fopen(so, "rb"))) { fclose(t); found = so; }
                else if ((t = fopen(ar, "rb"))) { fclose(t); found = ar; push(&objs, ar); }
            }
            if (!found || endswith(found, ".so")) push(&libs, l);
        }
        else if (!strncmp(a, "-L", 2)) push(&ldirs, a[2] ? a + 2 : argv[++i]);
        else if (!strncmp(a, "-fuse-ld=", 9)) useld = a + 9;
        else if (!strncmp(a, "-Wl,", 4)) {   // the linker options avcc knows
            for (char *o = a + 4; *o;) {
                size_t n = strcspn(o, ",");
                if (n == 11 && !strncmp(o, "--as-needed", n)) asneeded = 1;
                if ((n == 2 && !strncmp(o, "-E", n)) || (n == 16 && !strncmp(o, "--export-dynamic", n))) rdynamic = 1;
                if (n == 14 && !strncmp(o, "--no-as-needed", n)) asneeded = 0;
                if (n == 16 && !strncmp(o, "--no-gc-sections", n)) keepall = 1;
                if (n == 10 && !strncmp(o, "-Bsymbolic", n)) symbolic = 1;
                if (n == 2 && !strncmp(o, "-z", n) && !strncmp(o + 3, "max-page-size=", 14)) {   // -z,max-page-size=N
                    o += n + 1;
                    n = strcspn(o, ",");
                    maxpage = (int)strtol(o + 14, 0, 0);
                }
                if ((n == 7 && !strncmp(o, "-soname", n)) || (n == 2 && !strncmp(o, "-h", n))) {
                    o += n + (o[n] == ',');
                    n = strcspn(o, ",");
                    sonm = xstrdup(o, n);
                } else if (n > 8 && !strncmp(o, "-soname=", 8)) {
                    sonm = xstrdup(o + 8, n - 8);
                }
                o += n + (o[n] == ',');
            }
        }
        else if (!strncmp(a, "-I", 2) || !strncmp(a, "-D", 2) || !strncmp(a, "-U", 2)) {
            push(&ppargs, a);
            if (!a[2] && i + 1 < argc) push(&ppargs, argv[++i]);
        } else if (!strcmp(a, "-include") || !strcmp(a, "-isystem") || !strcmp(a, "-iquote")) {
            push(&ppargs, a);
            if (i + 1 < argc) push(&ppargs, argv[++i]);
        } else if (!strncmp(a, "-std=", 5)) {
            push(&ppargs, a);
        } else if (!strncmp(a, "-x", 2)) {
            char const *l = a[2] ? a + 2 : i + 1 < argc ? argv[++i] : "none";
            lang = !strcmp(l, "c") || !strcmp(l, "cpp-output") ? 'c'
                 : !strncmp(l, "assembler", 9) ? 's' : 0;
        } else if (!strcmp(a, "-MD") || !strcmp(a, "-MMD")) {
            deps = a[2] == 'M' ? 2 : 1;
        } else if (!strncmp(a, "-Wp,-MD,", 8) || !strncmp(a, "-Wp,-MMD,", 9)) {
            deps = a[6] == 'M' ? 2 : 1;
            depfile = a + (deps == 2 ? 9 : 8);
        } else if (!strcmp(a, "-MF") && i + 1 < argc) {
            depfile = argv[++i];
        } else if ((!strcmp(a, "-MT") || !strcmp(a, "-MQ")) && i + 1 < argc) {
            deptarget = argv[++i];
        } else if (!strcmp(a, "-MP")) {
            depphony = 1;
        } else if (!strncmp(a, "-O", 2)) {
            optlevel = a[2] == '0' ? 0 : a[2] == '1' ? 1 : 2;
        } else if (!strncmp(a, "-march=", 7) || !strncmp(a, "-m", 2)) {
            // CPU features: for code generation, and the predefined macros
            // (__AVX2__ and the like, from cc as cparse asks it)
            push(&ppargs, a);
            enum { SSE41 = AV_SSE3|AV_SSSE3|AV_SSE41, V2 = AV_POPCNT|SSE41|AV_SSE42,
                   V3 = V2|AV_LZCNT|AV_BMI2|AV_AVX|AV_AVX2|AV_FMA };
            static struct { char const *name; int set; } const fl[] = {
                {"-march=native", -1},
                {"-march=x86-64-v2", V2},
                {"-march=x86-64-v3", V3},
                {"-march=x86-64-v4", V3},
                {"-march=haswell", V3},
                {"-march=skylake", V3},
                {"-march=znver2", V3},
                {"-march=x86-64", 0},
                {"-mpopcnt", AV_POPCNT}, {"-msse3", AV_SSE3}, {"-mssse3", AV_SSE3|AV_SSSE3},
                {"-msse4.1", SSE41}, {"-msse4.2", SSE41|AV_SSE42|AV_POPCNT}, {"-msse4", SSE41|AV_SSE42|AV_POPCNT},
                {"-mlzcnt", AV_LZCNT}, {"-mbmi", AV_LZCNT}, {"-mbmi2", AV_BMI2}, {"-mavx", AV_AVX|V2},
                {"-mavx2", AV_AVX|AV_AVX2|V2}, {"-mfma", AV_FMA|AV_AVX|V2},
            };
            for (int k = 0; k < (int)(sizeof fl / sizeof fl[0]); k++) {
                if (strcmp(a, fl[k].name)) continue;
                if (fl[k].set < 0) cpufeat = av_hostcpu();
                else if (!strncmp(a, "-march=", 7)) cpufeat = fl[k].set;
                else cpufeat |= fl[k].set;
            }
            if (!strncmp(a, "-mno-", 5)) {
                char b[64];
                snprintf(b, sizeof b, "-m%s", a + 5);
                for (int k = 0; k < (int)(sizeof fl / sizeof fl[0]); k++) if (!strcmp(b, fl[k].name)) cpufeat &= ~fl[k].set;
            }
        } else if (!strcmp(a, "-fno-strict-aliasing")) {
            strictalias = 0;
        } else if (!strcmp(a, "-fstrict-aliasing")) {
            strictalias = 1;
        } else if (!strncmp(a, "-fno-builtin", 12) || !strcmp(a, "-ffreestanding")) {
            nobuiltin = 1;
            if (a[2] == 'f') push(&ppargs, a);   // __STDC_HOSTED__ 0
        }
        // other flags (-W, -f, -m, -pipe, -M...) are ignored
    }
    if (target && settarget(target)) return 2;
    if (march64 && !win && !wasm && !cgen) a64 = 1;
    if (emitllvm) llvm = 1;
    if (dumpmachine) {
        puts(a64 ? "aarch64-unknown-linux-gnu" : win ? "x86_64-w64-mingw32" : jvm ? "jvm-unknown-none" : wasm ? "wasm32-unknown-wasip1" : "x86_64-pc-linux-gnu");
        return 0;
    }
    // assembly sources go to the system assembler (through cc)
    for (int i = 0; i < asms.n; i++) {
        char *o = compileonly && out && asms.n == 1 && !srcs.n ? out : objname(asms.v[i]);
        if (endswith(o, ".S") || endswith(o, ".s")) o = fmt("%.*s.o", (int)strlen(o) - 2, o);
        char *cmd = fmt("%s -c -o '%s' '%s'", targetcc(), o, asms.v[i]);
        for (int k = 0; k < ppargs.n && !endswith(asms.v[i], ".s"); k++) cmd = fmt("%s '%s'", cmd, ppargs.v[k]);   // .S is preprocessed
        if (deps) cmd = fmt("%s %s%s%s%s", cmd, deps == 2 ? "-MMD" : "-MD", depfile ? fmt(" -MF '%s'", depfile) : "",
                            deptarget ? fmt(" -MT '%s'", deptarget) : "", depphony ? " -MP" : "");
        if (system(cmd)) return 1;
        if (!compileonly) push(&objs, o);
    }
    if (compileonly && !srcs.n && asms.n) return 0;
    if (!srcs.n && !objs.n) {
        fprintf(stderr, "usage: avcc [-c] [-S] [-o out] [-g] [-run] [-I -D -U -std=] file.c...\n");
        return 2;
    }
    av_arena aa = av_newarena(1 << 24);
    av_str *objbytes = xalloc(sizeof(av_str) * (size_t)(2*srcs.n + objs.n + 2));
    int nob = 0;
    av_module *last = 0;
    // the host configuration (asks cc for its macros) once for all files
    cp_arena cfga = cp_newarena((ptrdiff_t)1 << 26);
    // no MMX macros (the __m64 builtins are not compiled); for Windows no
    // SSE ones either (vectors are aggregates there: no intrinsics)
    if (llvm && (win || wasm || cgen)) {
        fprintf(stderr, "avcc: LLVM IR is for x86-64 or AArch64 Linux (-target llvm, llvm-aarch64)\n");
        return 2;
    }
    if (llvm && (run || shared)) {
        fprintf(stderr, "avcc: -target llvm writes LLVM IR (-S), objects (-c) and executables through $AVCC_LLVMCC; no -run or -shared\n");
        return 2;
    }
    if (jvm) {
        // the JVM: glibc's headers and gcc's predefined macros for 32-bit
        // x86 (ILP32, SSE math), without x86's own macros; long double is
        // double, as on wasm32
        push(&ppargs, "--cc");
        push(&ppargs, getenv("AVCC_JVMCC") ? getenv("AVCC_JVMCC") : "gcc -m32 -msse2 -mfpmath=sse -mno-mmx");
        push(&ppargs, "--target");
        push(&ppargs, "wasm32");
        static char *jd[] = {
            "-U__i386__", "-U__i386", "-Ui386", "-U__i686__", "-U__i686", "-U__pentium4__", "-U__pentium4",
            "-U__SSE__", "-U__SSE2__", "-U__SSE_MATH__", "-U__SSE2_MATH__", "-U__MMX__", "-U__SEG_FS", "-U__SEG_GS",
            "-U__code_model_32__", "-U__GCC_ASM_FLAG_OUTPUTS__", "-D__jvm__=1", "-D__ANVIL_JVM__=1",
            "-U__SIZEOF_LONG_DOUBLE__", "-D__SIZEOF_LONG_DOUBLE__=8",
            "-U__LDBL_MANT_DIG__", "-D__LDBL_MANT_DIG__=53", "-U__LDBL_DIG__", "-D__LDBL_DIG__=15",
            "-U__LDBL_MIN_EXP__", "-D__LDBL_MIN_EXP__=(-1021)", "-U__LDBL_MAX_EXP__", "-D__LDBL_MAX_EXP__=1024",
            "-U__LDBL_MIN_10_EXP__", "-D__LDBL_MIN_10_EXP__=(-307)", "-U__LDBL_MAX_10_EXP__", "-D__LDBL_MAX_10_EXP__=308",
            "-U__LDBL_DECIMAL_DIG__", "-D__LDBL_DECIMAL_DIG__=17",
            "-U__LDBL_MAX__", "-D__LDBL_MAX__=1.79769313486231570815e+308L",
            "-U__LDBL_NORM_MAX__", "-D__LDBL_NORM_MAX__=1.79769313486231570815e+308L",
            "-U__LDBL_MIN__", "-D__LDBL_MIN__=2.22507385850720138309e-308L",
            "-U__LDBL_EPSILON__", "-D__LDBL_EPSILON__=2.22044604925031308085e-16L",
            "-U__LDBL_DENORM_MIN__", "-D__LDBL_DENORM_MIN__=4.94065645841246544177e-324L", 0,
        };
        for (int k = 0; jd[k]; k++) push(&ppargs, jd[k]);
        if (run) {
            fprintf(stderr, "avcc: -target jvm makes class files (-c) and jars (no -run: java -jar)\n");
            return 2;
        }
    } else if (wasm) {
        // clang's predefined macros and headers for wasm32-wasip1 with
        // wasi-libc's sysroot; long double is double (clang's is a
        // 16-byte IEEE quad: printf's %Lf and the l math functions differ)
        if (!wasiroot) wasiroot = getenv("AVCC_WASI_SYSROOT") ? getenv("AVCC_WASI_SYSROOT") : "/usr/share/wasi-sysroot";
        push(&ppargs, "--cc");
        push(&ppargs, getenv("AVCC_WASMCC") ? getenv("AVCC_WASMCC") : fmt("clang --target=wasm32-wasip1 --sysroot=%s", wasiroot));
        push(&ppargs, "--target");
        push(&ppargs, "wasm32");
        static char *ld[] = {
            "-U__SIZEOF_LONG_DOUBLE__", "-D__SIZEOF_LONG_DOUBLE__=8",
            "-U__LDBL_MANT_DIG__", "-D__LDBL_MANT_DIG__=53", "-U__LDBL_DIG__", "-D__LDBL_DIG__=15",
            "-U__LDBL_MIN_EXP__", "-D__LDBL_MIN_EXP__=(-1021)", "-U__LDBL_MAX_EXP__", "-D__LDBL_MAX_EXP__=1024",
            "-U__LDBL_MIN_10_EXP__", "-D__LDBL_MIN_10_EXP__=(-307)", "-U__LDBL_MAX_10_EXP__", "-D__LDBL_MAX_10_EXP__=308",
            "-U__LDBL_DECIMAL_DIG__", "-D__LDBL_DECIMAL_DIG__=17",
            "-U__LDBL_MAX__", "-D__LDBL_MAX__=1.79769313486231570815e+308L",
            "-U__LDBL_NORM_MAX__", "-D__LDBL_NORM_MAX__=1.79769313486231570815e+308L",
            "-U__LDBL_MIN__", "-D__LDBL_MIN__=2.22507385850720138309e-308L",
            "-U__LDBL_EPSILON__", "-D__LDBL_EPSILON__=2.22044604925031308085e-16L",
            "-U__LDBL_DENORM_MIN__", "-D__LDBL_DENORM_MIN__=4.94065645841246544177e-324L", 0,
        };
        for (int k = 0; ld[k]; k++) push(&ppargs, ld[k]);
        push(&ppargs, "-D__wasm_exception_handling__");   // setjmp: anvil throws as clang -mllvm -wasm-enable-sjlj does
        if (js) push(&ppargs, "-D__ANVIL_JS__=1");   // the JavaScript target (otherwise wasm32-wasi's)
        int std = 0;   // C23 unless asked otherwise, as gcc's default (clang's is gnu17)
        for (int k = 0; k < ppargs.n; k++) std |= !strncmp(ppargs.v[k], "-std=", 5);
        if (!std) push(&ppargs, "-std=gnu23");
        if (run) {
            fprintf(stderr, js ? "avcc: -target js makes JavaScript modules (no -run: use node)\n"
                            : "avcc: -target wasm32-wasi makes objects and modules (no -run: use node or wasmtime)\n");
            return 2;
        }
    } else if (win) {
        // mingw-w64's predefined macros and headers, from its gcc (or
        // AVCC_WINCC); LLP64 types
        push(&ppargs, "--cc");
        push(&ppargs, getenv("AVCC_WINCC") ? getenv("AVCC_WINCC") : "x86_64-w64-mingw32-gcc");
        push(&ppargs, "--target");
        push(&ppargs, "llp64");
        push(&ppargs, "-mno-mmx");
        push(&ppargs, "-mno-sse");
        push(&ppargs, "-mno-sse2");
        if (run) {
            fprintf(stderr, "avcc: -target x86_64-windows-gnu makes objects, executables and DLLs (no -run)\n");
            return 2;
        }
    } else if (cgen) {
        // C source: x86-64 Linux's headers, macros and layout (avcc
        // defines no SIMD macros: code takes its scalar paths)
        push(&ppargs, "-mno-mmx");
        if (run || shared || asmout) {
            fprintf(stderr, "avcc: -target c writes C (-c) or builds through the C compiler (AVCC_CCC); no -run, -S or -shared\n");
            return 2;
        }
    } else if (!a64) {
        push(&ppargs, "-mno-mmx");
    } else {
        // AArch64's predefined macros and headers: from clang for that
        // target (AVCC_A64CC: another compiler that reports them)
        push(&ppargs, "--cc");
        push(&ppargs, getenv("AVCC_A64CC") ? getenv("AVCC_A64CC") : "clang --target=aarch64-linux-gnu");
        push(&ppargs, "-U__ARM_NEON");   // no NEON intrinsics: code takes its scalar paths
        push(&ppargs, "-U__ARM_NEON_FP");
        if (run) {
            fprintf(stderr, "avcc: -target aarch64 makes objects, static executables and shared libraries (no -run)\n");
            return 2;
        }
    }
    cp_config *cfg = srcs.n ? cp_hostconfig(&cfga, ppargs.n, ppargs.v) : 0;
    if (cfg) cfg->hasbuiltin = hasbuiltin;
    ccfg = cfg;
    for (int i = 0; i < srcs.n; i++) {
        curfile = srcs.v[i];
        simderr = 0;
        CA = cp_newarena((ptrdiff_t)1 << 32);
        if (!CA.beg) CA = cp_newarena((ptrdiff_t)1 << 30);
        char *cabase = CA.beg;
        cp_str path = {srcs.v[i], (ptrdiff_t)strlen(srcs.v[i])};
        cp_str src = !cfg ? (cp_str){0, 0} : strcmp(srcs.v[i], "-") ? cp_readfile(0, path, &CA) : readstdin();
        if (!strcmp(srcs.v[i], "-")) path = (cp_str){"<stdin>", 7};
        double t0 = now();
        U = src.data ? cp_parse(&CA, src, path, cfg) : 0;
        if (timing) fprintf(stderr, "avcc: parse %.0f ms\n", now() - t0);
        if (!U) {
            fprintf(stderr, "avcc: cannot read %s\n", srcs.v[i]);
            return 1;
        }
        int bad = 0, noted = 0;
        for (cp_error *e = U->errors; e; e = e->next) {
            cp_str m = cp_errorstr(&CA, e);
            // cparse guesses at names it does not know (for code with
            // missing headers) and warns about semantic mistakes; a
            // compiler must reject those, as gcc does
            static char const *const fatal[] = {"unknown type name", "no member named ",
                "member access on incomplete type", "array size is negative", "conflicting types for ",
                "lvalue required as increment", "too many arguments to function", "too few arguments to function",
                "undeclared identifier "};   // the last: in sizeof and _Alignof (unevaluated) nothing else catches it
            int guess = 0;
            for (int f = 0; f < 9; f++) guess |= contains(m, fatal[f]);
            for (ptrdiff_t k = 0; k + 46 < m.len && !guess; k++) {
                guess = !memcmp(m.data + k, "unknown name taken for an attribute macro: ", 43)
                        && m.data[k + 43] != '_';   // reserved names: extensions (__block)
            }
            if (e->warning && !guess) continue;
            // -E only preprocesses: the text need not parse as C
            if (preprocess && !contains(m, "file not found") && !contains(m, "#error")) continue;
            if (e->warning) {   // fails the compile: an error, so labelled
                e->warning = 0;
                m = cp_errorstr(&CA, e);
            }
            fprintf(stderr, "%.*s\n", (int)m.len, m.data);
            if (!noted && (contains(m, "arm_neon.h") || contains(m, "arm_vector_types.h") || contains(m, "intrin.h:"))) {
                fprintf(stderr, "avcc: note: SIMD intrinsic headers are not supported (avcc defines no "
                                "__SSE2__ or __ARM_NEON); build the code's scalar path (stb_image: STBI_NO_SIMD)\n");
                noted = 1;
            }
            bad = 1;
        }
        if (bad) return 1;
        if (deps) writedeps(compileonly && out && srcs.n == 1 ? out : objname(srcs.v[i]));
        if (preprocess) {
            cp_str t = cp_print_tokens(&CA, U);
            fwrite(t.data, 1, (size_t)t.len, out ? fopen(out, "w") : stdout);
            continue;
        }
        if (getenv("AVCC_OPTSTOP")) av_optstop_ = atoi(getenv("AVCC_OPTSTOP"));
        if (getenv("AVCC_OPTBITS")) av_optbits_ = atoi(getenv("AVCC_OPTBITS"));
        if (getenv("AVCC_OPTFIRST")) av_optfirst_ = atoi(getenv("AVCC_OPTFIRST"));
        if (getenv("AVCC_OPTLAST")) av_optlast_ = atoi(getenv("AVCC_OPTLAST"));
        M = av_new(&aa);
        if (a64) av_target(M, llvm ? AV_LLVM_AARCH64 : AV_AARCH64);
        if (llvm && !a64) av_target(M, AV_LLVM);
        if (win) av_target(M, AV_X86_64_WIN);
        if (wasm) av_target(M, jvm ? AV_JVM : js ? AV_JS : AV_WASM32);
        if (cgen) av_target(M, AV_C);
        if (cgen && cnolines) av_clines(M, 0);
        av_optlevel(M, getenv("AVCC_OPT") ? atoi(getenv("AVCC_OPT")) : optlevel);
        if (!a64 && !wasm && !cgen) av_cpu(M, cpufeat);
        av_hostthreads(M, getenv("AVCC_THREADS") ? atoi(getenv("AVCC_THREADS")) : 0);
        av_pic(M, pic || shared);
        if (partname) av_part(M, avs(partname), strcmp(partname, "server") ? 0 : AV_PART_HOME);
        if (partname && !gdebug) av_debuginfo(M, 0);   // (loc: the files are for the errors)
        mapclear(&typemap);
        mapclear(&fieldmap);
        mapclear(&memsmap);
        mapclear(&dtmap);
        t0 = now();
        if (!compileunit() || av_printerrors(M)) return 1;
        if (manifest) {   // written when every file is compiled
            av_str j = av_partmanifest(&aa, M);
            if (!j.data) return av_printerrors(M) ? 1 : 1;
            if (!mergemanifest(j, srcs.v[i])) return 1;
        }
        if (timing) fprintf(stderr, "avcc: build IR %.0f ms\n", now() - t0);
        t0 = now();
        if (dumpir) {   // the IR as the code generator gets it
            av_object(&aa, M);
            av_str d = av_dump(&aa, M);
            fwrite(d.data, 1, (size_t)d.len, stdout);
            continue;
        }
        if (llvm) {   // LLVM IR (file-scope asm as module asm): written, or compiled
            av_str o = av_object(&aa, M);
            if (timing) fprintf(stderr, "avcc: compile %.0f ms\n", now() - t0);
            if (!o.data) return av_printerrors(M) ? 1 : 1;
            char *name = fmt("%s.%d.ll", out ? out : "a.out", i);
            char *obj = compileonly && out && srcs.n == 1 ? out : objname(srcs.v[i]);
            if (asmout) {
                name = out && srcs.n == 1 ? out : objname(srcs.v[i]);
                if (!(out && srcs.n == 1) && endswith(name, ".o")) name = fmt("%.*s.ll", (int)strlen(name) - 2, name);
            } else if (compileonly && emitllvm && !(out && srcs.n == 1) && endswith(obj, ".o")) {
                obj = fmt("%.*s.bc", (int)strlen(obj) - 2, obj);
            }
            FILE *f = strcmp(name, "-") ? fopen(name, "w") : stdout;
            size_t n;
            char *text = toplevelasmtext(&n);
            int ok = f && fwrite(o.data, 1, (size_t)o.len, f) == (size_t)o.len;
            for (size_t k = 0; k < n && ok;) {   // one module asm line per line
                size_t e = k;
                while (e < n && text[e] != '\n') e++;
                ok &= fputs("module asm \"", f) >= 0;
                for (size_t c = k; c < e && ok; c++) {
                    unsigned char ch = (unsigned char)text[c];
                    ok &= (ch >= 32 && ch < 127 && ch != '"' && ch != '\\' ? fputc(ch, f) : fprintf(f, "\\%02X", ch)) >= 0;
                }
                ok &= fputs("\"\n", f) >= 0;
                k = e + 1;
            }
            free(text);
            if (!ok || (f != stdout && fclose(f))) {
                fprintf(stderr, "avcc: cannot write %s\n", name);
                return 1;
            }
            if (asmout) continue;
            if (compileonly) {   // an object (bitcode with -emit-llvm) through LLVM
                int r = system(fmt("%s -O%d%s%s -c%s -o '%s' '%s'", llvmcc(), optlevel, gdebug ? " -g" : "", pic ? " -fPIC" : "",
                                   emitllvm ? " -emit-llvm" : "", obj, name));
                if (!getenv("AVCC_KEEPLL")) remove(name);
                if (r) return 1;
            } else {
                push(&llfiles, name);
            }
            mapclear(&typemap);
            mapclear(&fieldmap);
            mapclear(&memsmap);
            mapclear(&dtmap);
            free(cabase);
            continue;
        }
        if (asmout && js) {   // -S: this file alone as a JavaScript module (its global functions exported)
            char *name = out && srcs.n == 1 ? out : objname(srcs.v[i]);
            if (!(out && srcs.n == 1)) {   // foo.c: foo.js
                size_t k = strlen(name);
                name = endswith(name, ".o") ? fmt("%.*s.js", (int)k - 2, name) : fmt("%s.js", name);
            }
            av_linkopts lo = {0};
            lo.shared = 1;
            av_str map = {0, 0};
            if (gdebug) {
                char const *b = strrchr(name, '/');
                lo.jsmap = &map;
                lo.jsmapurl = avs(fmt("%s.map", b ? b + 1 : name));
            }
            av_str w = av_link(&aa, M, &lo);
            if (!w.data) return av_printerrors(M) ? 1 : 1;
            if (!av_writefile(name, w, 0) || (map.data && !av_writefile(fmt("%s.map", name), map, 0))) {
                fprintf(stderr, "avcc: cannot write %s\n", name);
                return 1;
            }
            continue;
        }
        if (asmout) {   // -S: the listing, then the file-scope asm
            av_str l = av_listing(&aa, M, (av_str){0, 0});
            if (!l.data) return av_printerrors(M) ? 1 : 1;
            char *name = out && srcs.n == 1 ? out : objname(srcs.v[i]);
            if (!(out && srcs.n == 1) && strcmp(name, "-")) {   // foo.c: foo.s
                size_t k = strlen(name);
                name = endswith(name, ".o") || endswith(name, ".i") ? fmt("%.*s.s", (int)k - 2, name) : fmt("%s.s", name);
            }
            FILE *f = strcmp(name, "-") ? fopen(name, "w") : stdout;
            size_t n;
            char *text = toplevelasmtext(&n);
            if (!f || fwrite(l.data, 1, (size_t)l.len, f) != (size_t)l.len
                    || (n && (fputs("\n\t.text\n", f) < 0 || fwrite(text, 1, n, f) != n)) || (f != stdout && fclose(f))) {
                fprintf(stderr, "avcc: cannot write %s\n", name);
                return 1;
            }
            free(text);
            continue;
        }
        if (cgen) {   // C source: written, or built by the C compiler below
            av_str o = av_object(&aa, M);
            if (timing) fprintf(stderr, "avcc: compile %.0f ms\n", now() - t0);
            if (!o.data) return av_printerrors(M) ? 1 : 1;
            char *name = fmt("%s.%d.avc.c", out ? out : "a.out", i);
            if (compileonly) {
                name = out && srcs.n == 1 ? out : objname(srcs.v[i]);
                if (!(out && srcs.n == 1) && endswith(name, ".o")) name = fmt("%.*s.avc.c", (int)strlen(name) - 2, name);
            }
            if (!av_writefile(name, o, 0)) {
                fprintf(stderr, "avcc: cannot write %s\n", name);
                return 1;
            }
            if (!compileonly) push(&cfiles, name);
            char *ao = fmt("%s.%d.asm.o", out ? out : "a.out", i);
            if (toplevelasm(ao)) {
                if (compileonly) {
                    remove(ao);
                    fprintf(stderr, "avcc: -target c -c: file-scope asm in %s has no place in C\n", srcs.v[i]);
                    return 1;
                }
                push(&objs, ao);
            }
            continue;
        }
        // file-scope asm goes to the system assembler, as .s files do
        char *asmobj = 0;
        int errs = nerrors;
        if (toplevelasm(fmt("%s.%d.asm.o", out ? out : "a.out", i))) {
            asmobj = fmt("%s.%d.asm.o", out ? out : "a.out", i);
            if (!compileonly) {
                objbytes[nob++] = av_readfile(&aa, asmobj);
                remove(asmobj);
            }
        }
        if (nerrors > errs) return 1;
        if (compileonly) {
            av_str o = av_object(&aa, M);
            if (timing) fprintf(stderr, "avcc: compile %.0f ms\n", now() - t0);
            if (!o.data) return av_printerrors(M) ? 1 : 1;
            char *name = out && srcs.n == 1 ? out : objname(srcs.v[i]);
            if (!av_writefile(name, o, 0)) {
                fprintf(stderr, "avcc: cannot write %s\n", name);
                return 1;
            }
            if (asmobj) {   // one object: merged with ld -r
                char *tmp = fmt("%s.tmp.o", name);
                int r = system(fmt("%s -r -o '%s' '%s' '%s'", targetld(), tmp, name, asmobj));
                remove(asmobj);
                if (r || rename(tmp, name)) {
                    fprintf(stderr, "avcc: cannot merge the file-scope asm of %s\n", srcs.v[i]);
                    return 1;
                }
            }
        } else if (i + 1 < srcs.n) {
            objbytes[nob] = av_object(&aa, M);
            if (!objbytes[nob++].data) return av_printerrors(M) ? 1 : 1;
        } else {
            last = M;
        }
        mapclear(&typemap);
        mapclear(&fieldmap);
        mapclear(&memsmap);
        mapclear(&dtmap);
        free(cabase);   // nothing anvil keeps points into cparse's arena
    }
    if (manifest && !writemanifest()) return 1;
    if (compileonly || preprocess) return 0;
    if (cgen) {   // the C files, objects and libraries through the C compiler
        char const *ccc = getenv("AVCC_CCC") ? getenv("AVCC_CCC") : "cc -O2";
        char *cmd = fmt("%s%s -o '%s'", ccc, gdebug ? " -g" : "", out ? out : "a.out");
        for (int k = 0; k < cfiles.n; k++) cmd = fmt("%s '%s'", cmd, cfiles.v[k]);
        for (int k = 0; k < objs.n; k++) cmd = fmt("%s '%s'", cmd, objs.v[k]);
        for (int k = 0; k < ldirs.n; k++) cmd = fmt("%s '-L%s'", cmd, ldirs.v[k]);
        for (int k = 0; k < libs.n; k++) cmd = fmt("%s '-l%s'", cmd, libs.v[k]);
        cmd = fmt("%s -lm", cmd);
        int r = system(cmd);
        if (!getenv("AVCC_KEEPC")) for (int k = 0; k < cfiles.n; k++) remove(cfiles.v[k]);
        return r != 0;
    }
    if (llvm) {   // the IR, objects and libraries through LLVM
        char *cmd = fmt("%s -O%d%s -o '%s'", llvmcc(), optlevel, gdebug ? " -g" : "", out ? out : "a.out");
        if (isstatic) cmd = fmt("%s -static", cmd);
        for (int k = 0; k < llfiles.n; k++) cmd = fmt("%s '%s'", cmd, llfiles.v[k]);
        for (int k = 0; k < objs.n; k++) cmd = fmt("%s '%s'", cmd, objs.v[k]);
        for (int k = 0; k < ldirs.n; k++) cmd = fmt("%s '-L%s'", cmd, ldirs.v[k]);
        for (int k = 0; k < libs.n; k++) cmd = fmt("%s '-l%s'", cmd, libs.v[k]);
        cmd = fmt("%s -lm", cmd);
        int r = system(cmd);
        if (!getenv("AVCC_KEEPLL")) for (int k = 0; k < llfiles.n; k++) remove(llfiles.v[k]);
        return r != 0;
    }
    if (relocatable) {   // ld -r of the objects
        if (srcs.n) {
            fprintf(stderr, "avcc: -r takes objects, not sources\n");
            return 1;
        }
        char *cmd = fmt("%s -r -o '%s'", targetld(), out ? out : "a.out");
        for (int k = 0; k < objs.n; k++) cmd = fmt("%s '%s'", cmd, objs.v[k]);
        return system(cmd) != 0;
    }
    int ncomp = nob;   // objects compiled here, before the given ones (wasm32)
    for (int i = 0; i < objs.n; i++) {
        objbytes[nob] = av_readfile(&aa, objs.v[i]);
        if (!objbytes[nob++].data) {
            fprintf(stderr, "avcc: cannot read %s\n", objs.v[i]);
            return 1;
        }
    }
    if (!last) {
        last = av_new(&aa);
        if (a64) av_target(last, AV_AARCH64);
        if (win) av_target(last, AV_X86_64_WIN);
        if (wasm) av_target(last, jvm ? AV_JVM : js ? AV_JS : AV_WASM32);
    }
    if (jvm) return jvmlink(&aa, last, objbytes, nob, out, nostart, shared, argv[0]);
    if (wasm) return wasmlink(&aa, last, objbytes, nob, &objs, ncomp, &libs, &ldirs, out, nostart, shared);
    if (win) return winlink(&aa, last, objbytes, nob, &libs, &ldirs, out, shared, sonm);
    if (a64) {   // no C library: the objects alone, anvil's _start unless -nostdlib
        av_linkopts lo = {0};
        lo.nodynamic = !shared;
        if (nostart) lo.entry = AV_S("_start");
        lo.objs = objbytes;
        lo.nobjs = nob;
        if (shared) {   // -shared: what is undefined is imported from the -l libraries
            av_str *nl = xalloc(sizeof(av_str) * (size_t)(libs.n + 1));   // (libNAME.so; none: libc.so.6)
            for (int i = 0; i < libs.n; i++) nl[i] = avs(fmt("lib%s.so", libs.v[i]));
            lo.shared = 1;
            lo.libs = nl;
            lo.nlibs = libs.n;
            if (sonm) lo.soname = avs(sonm);
            lo.symbolic = symbolic;
        }
        lo.maxpage = maxpage;
        av_str x = av_link(&aa, last, &lo);
        if (!x.data) return av_printerrors(last) ? 1 : 1;
        if (!av_writefile(out ? out : "a.out", x, 1)) {
            fprintf(stderr, "avcc: cannot write %s\n", out ? out : "a.out");
            return 1;
        }
        return 0;
    }
    // glibc keeps atexit in libc_nonshared.a; provide it (weak)
    {
        av_module *rt = av_new(&aa);
        av_fn *f = av_func(rt, AV_S("atexit"), AV_I32);
        av_val fn = av_param(f, AV_PTR);
        av_ret(f, av_call(f, av_sym(f, AV_S("__cxa_atexit")), AV_I32,
                          AV_ARGS(fn, av_int(f, AV_PTR, 0), av_int(f, AV_PTR, 0))));
        av_symflags(rt, AV_S("atexit"), AV_WEAK);
        objbytes[nob] = av_object(&aa, rt);
        if (objbytes[nob].data && !isstatic && !shared) nob++;
    }
    if (run) {
        dlopen_("libm.so.6", 0x102);
        dlopen_("libgcc_s.so.1", 0x102);   // __int128 helpers
        for (int i = 0; i < libs.n; i++) {
            char *n = fmt("lib%s.so", libs.v[i]);
            if (!dlopen_(n, 0x102)) dlopen_(fmt("lib%s.so.6", libs.v[i]), 0x102);
        }
        av_jit *j = av_jit_objs(&aa, last, objbytes, nob, 0, 0);
        if (!j) return av_printerrors(last) ? 1 : 1;
        jitimage = j;
        atexit(jitfini);
        av_jit_ctors(j, 0);
        int (*mainfn)(int, char **, char **) =
            (int (*)(int, char **, char **))av_jit_fn(j, AV_S("main"));
        if (!mainfn) {
            fprintf(stderr, "avcc: main is not defined\n");
            return 1;
        }
        char **av = xalloc(sizeof(char *) * (size_t)(runargs.n + 2));
        av[0] = srcs.v[srcs.n - 1];
        for (int i = 0; i < runargs.n; i++) av[i + 1] = runargs.v[i];
        extern char **environ;
        int r = mainfn(runargs.n + 1, av, environ);
        fflush(0);
        exit(r);
    }
    av_linkopts lo = {0};
    lo.nodynamic = isstatic;
    lo.asneeded = asneeded;
    lo.shared = shared;
    lo.exportdynamic = rdynamic;
    lo.symbolic = symbolic;
    lo.maxpage = maxpage;
    if (sonm) lo.soname = avs(sonm);
    if (nostart) lo.entry = AV_S("_start");   // the program's own start files
    lo.objs = objbytes;
    lo.nobjs = nob;
    // the system's C library, as gcc links it (static: its start files and
    // archives; dynamic: libc, libm and the -l libraries)
    if ((isstatic && !nostart && !run) || !isstatic) {
        if (!av_hostlibs(&aa, last, &lo, (char const *const *)libs.v, libs.n,
                         (char const *const *)ldirs.v, ldirs.n)) return av_printerrors(last) ? 1 : 1;
    }
    av_str x = av_link(&aa, last, &lo);
    if (!x.data) return av_printerrors(last) ? 1 : 1;
    char const *name = out ? out : "a.out";
    if (!av_writefile(name, x, 1)) {
        fprintf(stderr, "avcc: cannot write %s\n", name);
        return 1;
    }
    return 0;
}

void *dlopen(char const *, int);
static void *dlopen_(char const *n, int f) { return dlopen(n, f); }
