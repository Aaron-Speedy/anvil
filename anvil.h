// anvil.h: a compiler back end for x86-64 and AArch64 Linux, and Windows x64
//
// Build functions through a small API, then get machine code three ways:
// run it in process (JIT), write an ELF relocatable object for the system
// linker, or link a runnable executable with the built-in linker. There is
// no textual IR to generate and no SSA to construct: values are handles,
// variables are mutable, and control flow can be structured (if, loop,
// switch) or raw (labels and jumps). Code follows the System V ABI, so it
// calls and is called by C, structs and varargs included. Source locations
// given to the builder become DWARF line tables, so gdb can set
// breakpoints, step, and show backtraces and named variables.
//
// Version ANVIL_VERSION (below). Targets: x86-64 (System V ABI) and AArch64
// (AAPCS64, see av_target), Linux ELF; x86-64 Windows (the Win64 ABI, COFF
// objects, PE executables and DLLs).
//
// This is a single-file library. In exactly one translation unit:
//
//     #define ANVIL_IMPLEMENTATION
//     #include "anvil.h"
//
// The core performs no I/O and allocates only from arenas the caller
// provides. ANVIL_HOSTED adds a malloc-backed arena, file writing, and the
// JIT (mmap, dlsym).
//
// Example: factorial, compiled and called in process.
//
//     av_arena   a = av_newarena(1 << 20);
//     av_module *m = av_new(&a);
//     av_fn     *f = av_func(m, AV_S("fact"), AV_I64);
//     av_val     n = av_param(f, AV_I64);
//     av_val     r = av_var(f, AV_I64);
//     av_set(f, r, av_int(f, AV_I64, 1));
//     av_loop(f);
//         av_breakif(f, av_le(f, n, av_int(f, AV_I64, 1)));
//         av_set(f, r, av_mul(f, r, n));
//         av_set(f, n, av_sub(f, n, av_int(f, AV_I64, 1)));
//     av_end(f);
//     av_ret(f, r);
//
//     av_jit *j = av_jit_new(&a, m, 0, 0);
//     long (*fact)(long) = (long (*)(long))av_jit_fn(j, AV_S("fact"));
//
// Errors never crash or abort. Each API call checks its arguments; a bad
// call records an error (naming the function, block, instruction and
// source line) and returns a harmless value so building can continue.
// Output functions refuse to run while errors exist. See av_errors.
//
// This is free and unencumbered software released into the public domain.
#ifndef ANVIL_H
#define ANVIL_H

#define ANVIL_VERSION "0.1.0"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ----------------------------------------------------------------------
// Strings and arenas
// ----------------------------------------------------------------------

typedef struct { char *data; ptrdiff_t len; } av_str;
#define AV_S(s) (av_str){(char *)(s), (ptrdiff_t)sizeof(s)-1}

// Everything is allocated from an arena: [beg, end) is the free space.
// A plain arena is one fixed block; when it runs out, the operation that
// needed memory fails cleanly (see av_errors). Set grow to let it expand:
// grow(ctx, &size) returns a new block of at least size bytes and stores
// the block's real size back, or returns null. Blocks are chained, never
// moved, so pointers stay valid. drop(ctx, block, size) gives a block
// back; it is called by av_reset and av_freechain.
typedef struct av_arena av_arena;
struct av_arena {
    char  *beg;
    char  *end;
    void *(*grow)(void *ctx, ptrdiff_t *size);
    void  (*drop)(void *ctx, void *block, ptrdiff_t size);
    void  *ctx;
    void  *chain;   // grown blocks, newest first (managed by the library)
};

// A saved arena position. av_reset frees everything allocated since
// av_save, including whole blocks grown since then.
typedef struct { char *beg, *end; void *chain; } av_mark;
av_mark av_save(av_arena *);
void    av_reset(av_arena *, av_mark);

// Give every grown block back through drop. The arena is empty after.
void    av_freechain(av_arena *);

// Raw allocation, zeroed; null when out of memory.
void   *av_alloc(av_arena *, ptrdiff_t size, ptrdiff_t align);

// ----------------------------------------------------------------------
// Types
// ----------------------------------------------------------------------

// Types are small integers. Built-in scalar types are below; av_struct
// and friends make aggregate types, valid in the module that made them.
//
// I8, U8, I16 and U16 behave like C's small types: in registers they hold
// their value promoted to int (sign- or zero-extended by their own
// signedness), arithmetic is done on that, and results wrap back into the
// type. I32 and I64 are sign-agnostic; operations choose signedness
// (av_div or av_udiv, av_lt or av_ult). PTR is an untyped pointer; it
// mixes with I64 in arithmetic and comparisons, and either can be used as
// an address. AV_VALIST is C's va_list (24 bytes; 32 on AArch64, 8 on
// Windows), for use with av_local. AV_F80 is the x87 80-bit float, C's
// long double (16 bytes in memory; x86-64 only).
// AV_I128 is a 128-bit integer (C's __int128), sign-agnostic like I64;
// division and float conversions call libgcc's helpers (__divti3 and so
// on, in libgcc_s.so.1).
typedef int32_t av_type;
enum {
    AV_VOID, AV_I8, AV_U8, AV_I16, AV_U16, AV_I32, AV_I64, AV_PTR,
    AV_F32, AV_F64, AV_VALIST, AV_F80, AV_I128,
};

typedef struct av_module av_module;

// Aggregates with C layout. Fields are given by type; their offsets
// follow C's rules, as av_offsetof reports.
av_type av_struct(av_module *, int32_t nfields, av_type const *fields);
av_type av_union(av_module *, int32_t nfields, av_type const *fields);
av_type av_array(av_module *, av_type elem, int64_t count);
// An aggregate of a given size and alignment, with no fields: passed in
// integer registers when small, like a char array.
av_type av_opaque(av_module *, int64_t size, int32_t align);
// A copy of an aggregate type with at least the given alignment.
av_type av_aligned(av_module *, av_type, int32_t align);
// C's _Complex: a struct of two elem (real, imaginary). It differs from
// the plain struct only for AV_F80, which returns in st(0) and st(1).
av_type av_complex(av_module *, av_type elem);
// A vector of count elem (GNU vector_size, the SSE types). One of 16 or
// 32 bytes with lanes I8 to I64, F32 or F64 is a value like a scalar (see
// Vectors below), kept in an xmm register (32 bytes: a ymm register with
// AV_AVX, else memory) and passed and returned as C does (32 bytes in
// memory without AV_AVX); it is aligned to 16. Other vectors are
// aggregates: like an array in memory, passed and returned in one xmm
// register when 16 bytes or less, else in memory.
av_type av_vector(av_module *, av_type elem, int32_t count);

int64_t av_sizeof(av_module *, av_type);
int32_t av_alignof(av_module *, av_type);
int64_t av_offsetof(av_module *, av_type, int32_t field);

// ----------------------------------------------------------------------
// Modules and symbols
// ----------------------------------------------------------------------

// A module holds functions and data, and every error. Null only if the
// arena cannot hold the module itself.
av_module *av_new(av_arena *);

// Optimization: 0 (the default) compiles fastest; 1 and 2 optimize (SSA
// based constant propagation, value numbering, dead code, loop invariant
// code motion, inlining of AV_INLINE and tiny functions; 2 inlines more).
// Applies to the next output call.
void av_optlevel(av_module *, int32_t level);

// CPU features the code may use beyond x86-64's baseline (SSE2), as bits;
// none by default. Applies to the next output call. (The hosted layer's
// av_hostcpu gives this machine's.) Code for operations the CPU lacks is
// made of others, or of calls; with AV_AVX, vector code is VEX.
enum {
    AV_POPCNT = 1<<0,  // popcnt
    AV_SSE41  = 1<<1,  // SSE4.1: roundsd and friends
    AV_LZCNT  = 1<<2,  // lzcnt and tzcnt (ABM, BMI1)
    AV_BMI2   = 1<<3,
    AV_AVX    = 1<<4,
    AV_AVX2   = 1<<5,
    AV_FMA    = 1<<6,
    AV_SSE3   = 1<<7,
    AV_SSSE3  = 1<<8,  // pshufb and friends
    AV_SSE42  = 1<<9,  // pcmpgtq
};
void av_cpu(av_module *, int32_t features);

// Position-independent code for shared libraries, as gcc -fPIC: global
// symbols defined in the module are reached through the GOT (so they can
// be interposed) and thread-locals by initial exec. For av_object; a
// shared library from av_link is always position-independent.
void av_pic(av_module *, int32_t on);

// The machine to make code for: x86-64 (the default) or AArch64 (Linux,
// AAPCS64), for objects and executables; the JIT runs x86-64 only. Set
// it before building any function: types depend on it (va_list is 32
// bytes on AArch64). AArch64 has no x87 type (AV_F80 is an error) and no
// inline assembly; av_cpu's features are x86's and do not apply.
//
// AV_X86_64_WIN is x86-64 Windows, the Win64 ABI as mingw-w64's gcc has it
// (long double the x87 type, passed by reference; __int128 returned in
// xmm0; va_list a char *, 8 bytes): av_object writes a COFF object with
// .pdata/.xdata unwind information for every function, av_link a PE32+
// executable or DLL (see av_linkopts). Thread-locals go through the TEB
// and _tls_index; frames and alloca over a page touch each page. No JIT.
enum { AV_X86_64, AV_AARCH64, AV_X86_64_WIN };
void av_target(av_module *, int32_t target);

// Symbols are named by string. A name used (av_sym, av_daddr) but not
// defined in the module is external: resolved by the linker or, for the
// JIT, by a resolver callback.
enum {
    AV_STATIC = 1<<0,  // not visible outside the module
    AV_WEAK   = 1<<1,  // weak definition or reference
    AV_RDONLY = 1<<2,  // data: read-only
    AV_TLS    = 1<<3,  // data: thread-local
    AV_NOINLINE = 1<<4,  // function: never inlined (optimization level 2)
    AV_INLINE = 1<<5,  // function: inlined whenever possible
};
// Set a symbol's flags, replacing the ones it had (to add one, pass the
// old flags with it). Unknown bits are an error.
void av_symflags(av_module *, av_str name, int32_t flags);
// Put data in a named section (".init_array" and ".fini_array" entries,
// or any name; the linker defines __start_X and __stop_X for a section
// named X). Functions stay in .text.
void av_symsection(av_module *, av_str name, av_str section);
// Define name as another name for target (a function or data defined in
// this module), as GNU C's alias attribute.
void av_alias(av_module *, av_str name, av_str target);

typedef struct av_error av_error;
struct av_error {
    av_error *next;
    av_str    msg;   // the whole message, e.g. "fact: @2, #5 (f.c:3): ..."
    av_str    func;  // function the error is in, or empty
    int32_t   block; // block (label) number, -1 if none
    int32_t   inst;  // instruction number within the function, -1 if none
    int32_t   line;  // source line from av_loc, 0 if none
};
// All errors so far, oldest first; null when there are none.
av_error *av_errors(av_module *);

// ----------------------------------------------------------------------
// Data
// ----------------------------------------------------------------------

// Global data is built item by item, packed with no padding between
// items (use av_dzero for padding). Data that is all zeros goes to .bss.
typedef struct av_data av_data;
av_data *av_global(av_module *, av_str name, int32_t flags);
void av_dalign(av_data *, int32_t align);   // default 8
void av_dint(av_data *, av_type, int64_t);
void av_dfloat(av_data *, av_type, double);
void av_dfloat80(av_data *, uint64_t significand, uint16_t signexp);  // 16 bytes
void av_dbytes(av_data *, void const *, ptrdiff_t);
void av_dzero(av_data *, int64_t);
void av_daddr(av_data *, av_str sym, int64_t addend);  // 8-byte address

// ----------------------------------------------------------------------
// Functions and values
// ----------------------------------------------------------------------

typedef struct av_fn av_fn;

// Values and labels are handles into one function. Handle 0 is "none".
typedef struct { int32_t id; } av_val;
typedef struct { int32_t id; } av_label;
#define AV_NONE ((av_val){0})

// Start a function. Its body is built by the calls below, in order.
av_fn  *av_func(av_module *, av_str name, av_type ret);
// The next parameter. Parameters are variables (av_set works on them).
av_val  av_param(av_fn *, av_type);
// The function takes "..." after its parameters.
void    av_variadic(av_fn *);
// The function's static chain (GNU C nested functions): a PTR that
// callers pass with av_callc, in r10 as gcc does (x18 on AArch64).
av_val  av_chain(av_fn *);

av_val  av_int(av_fn *, av_type, int64_t);    // integer constant
av_val  av_float(av_fn *, av_type, double);   // F32, F64 or F80 constant
// An F80 constant from its bits: 64-bit significand, sign and exponent.
av_val  av_float80(av_fn *, uint64_t significand, uint16_t signexp);
av_val  av_sym(av_fn *, av_str name);         // address of a symbol (PTR)
av_val  av_string(av_fn *, av_str);           // address of a 0-terminated copy

// A variable: a value that can be assigned any number of times, from any
// block. Reading one before it is assigned gives an unspecified value.
// Every value except constants can be assigned with av_set.
av_val  av_var(av_fn *, av_type);
void    av_set(av_fn *, av_val var, av_val);
// From here on the variable's value is unspecified (as a C local is each
// time its declaration is reached): the optimizer need not keep the old one.
void    av_undef(av_fn *, av_val var);

// A stack object for the duration of the call; returns its address. Use
// it for aggregates and anything whose address is taken.
av_val  av_local(av_fn *, av_type);
// Stack memory allocated at run time, freed on return. size is I64.
av_val  av_alloca(av_fn *, av_val size, int32_t align);
// Save the stack position, and later free every av_alloca made since
// (for C's variable length arrays, which die at the end of their block).
av_val  av_stacksave(av_fn *);
// The frame address of this function (level 0) or of a caller up the
// rbp chain, and the return address of that frame.
av_val  av_frameaddr(av_fn *, int32_t level);
av_val  av_retaddr(av_fn *, int32_t level);
void    av_stackrestore(av_fn *, av_val saved);

// Name a value for av_dump and the debugger.
void    av_name(av_fn *, av_val, av_str);
av_type av_typeof(av_fn *, av_val);

// Arithmetic. Operands have the same type (PTR and I64 mix, giving PTR).
// Integer division by zero and overflow are undefined, as in C. Shift
// counts are reduced modulo the width (32 for types up to I32, else 64).
av_val av_add(av_fn *, av_val, av_val);
av_val av_sub(av_fn *, av_val, av_val);
av_val av_mul(av_fn *, av_val, av_val);
av_val av_div(av_fn *, av_val, av_val);   // signed or float
av_val av_udiv(av_fn *, av_val, av_val);
av_val av_rem(av_fn *, av_val, av_val);
av_val av_urem(av_fn *, av_val, av_val);
av_val av_and(av_fn *, av_val, av_val);
av_val av_or(av_fn *, av_val, av_val);
av_val av_xor(av_fn *, av_val, av_val);
av_val av_shl(av_fn *, av_val, av_val);
av_val av_shr(av_fn *, av_val, av_val);   // arithmetic
av_val av_ushr(av_fn *, av_val, av_val);  // logical
av_val av_neg(av_fn *, av_val);
av_val av_not(av_fn *, av_val);           // bitwise
// Bit counts on I32 and I64: trailing and leading zeros (the width for
// 0), set bits; and the bytes reversed.
av_val av_ctz(av_fn *, av_val);
av_val av_clz(av_fn *, av_val);
av_val av_popcount(av_fn *, av_val);
av_val av_bswap(av_fn *, av_val);
// Minimum and maximum: signed integers or floats (as C's fmin and fmax: a
// NaN operand gives the other one), and unsigned integers.
av_val av_min(av_fn *, av_val, av_val);
av_val av_max(av_fn *, av_val, av_val);
av_val av_umin(av_fn *, av_val, av_val);
av_val av_umax(av_fn *, av_val, av_val);
// Float operations, as C's functions of the same names: square root,
// absolute value, rounding to an integral value (round: halfway away from
// zero; rint: in the current rounding mode), copysign, and fma (a*b + c
// rounded once). Instructions where the CPU has them (see av_cpu), else
// calls to libm (floor and the like without SSE4.1, fma without FMA, and
// all of them on F80, as sqrtl and so on).
av_val av_sqrt(av_fn *, av_val);
av_val av_fabs(av_fn *, av_val);
av_val av_floor(av_fn *, av_val);
av_val av_ceil(av_fn *, av_val);
av_val av_trunc(av_fn *, av_val);
av_val av_round(av_fn *, av_val);
av_val av_rint(av_fn *, av_val);
av_val av_copysign(av_fn *, av_val, av_val);
av_val av_fma(av_fn *, av_val a, av_val b, av_val c);

// Overflow-checked arithmetic on integers: the result wraps as with
// av_add, av_sub and av_mul, and *ovf (when not null) is an I32 1 if the
// exact result does not fit the type, else 0: for I32, I64 and I128 as
// signed numbers, or as unsigned ones with the u forms; for the small types
// (both forms) their own range, so -1 + 1 overflows U8. A branch on the
// flag right after it is one jo or jc. av_mulo and av_umulo are not
// defined on I128.
av_val av_addo(av_fn *, av_val, av_val, av_val *ovf);
av_val av_subo(av_fn *, av_val, av_val, av_val *ovf);
av_val av_mulo(av_fn *, av_val, av_val, av_val *ovf);
av_val av_uaddo(av_fn *, av_val, av_val, av_val *ovf);
av_val av_usubo(av_fn *, av_val, av_val, av_val *ovf);
av_val av_umulo(av_fn *, av_val, av_val, av_val *ovf);

// Comparisons give I32 0 or 1. On floats the ordered ones (eq, lt, le,
// gt, ge) are false when either side is NaN, and ne is true, as in C.
enum {
    AV_EQ, AV_NE, AV_LT, AV_LE, AV_GT, AV_GE,  // signed or float
    AV_ULT, AV_ULE, AV_UGT, AV_UGE,            // unsigned
    AV_ORD, AV_UNO,                            // float: neither/either NaN
};
av_val av_cmp(av_fn *, int32_t op, av_val, av_val);
av_val av_eq(av_fn *, av_val, av_val);
av_val av_ne(av_fn *, av_val, av_val);
av_val av_lt(av_fn *, av_val, av_val);
av_val av_le(av_fn *, av_val, av_val);
av_val av_gt(av_fn *, av_val, av_val);
av_val av_ge(av_fn *, av_val, av_val);
av_val av_ult(av_fn *, av_val, av_val);
av_val av_ule(av_fn *, av_val, av_val);
av_val av_ugt(av_fn *, av_val, av_val);
av_val av_uge(av_fn *, av_val, av_val);

// Conversions between any two scalar types, as C does them. av_cast
// treats integers as signed, av_ucast as unsigned (the source when
// widening or converting to float, the result when converting from
// float). av_bitcast reinterprets the bits of a same-sized value.
av_val av_cast(av_fn *, av_type, av_val);
av_val av_ucast(av_fn *, av_type, av_val);
av_val av_bitcast(av_fn *, av_type, av_val);

// Vectors. The operations above work lane by lane on vector values of one
// type, each lane an integer of its type's width (I8, I16, I32 and I64
// lanes signed, U8 and U16 unsigned, but unsigned in the u forms) or a
// float:
// - av_add, av_sub, av_mul, av_and, av_or, av_xor (float lanes too),
//   av_neg, av_not, av_min, av_max, av_umin, av_umax; av_div, av_udiv,
//   av_rem and av_urem on integer lanes one lane at a time (no instruction
//   divides them);
// - av_sqrt, av_fabs, av_floor, av_ceil, av_trunc, av_round, av_rint,
//   av_copysign and av_fma on float lanes;
// - av_shl, av_shr and av_ushr by a vector of counts or by one integer for
//   every lane; a count of the lane width or more gives 0 (av_shr: the
//   sign, and on U8 and U16 lanes zeros);
// - comparisons give an integer vector with lanes as wide: all ones where
//   it holds, else 0 (GNU C's masks);
// - av_cast and av_ucast convert each lane as the scalar casts do, to a
//   vector type with as many lanes; av_bitcast between vector types of one
//   size.
// av_load and av_store of vectors take any alignment. Operations the CPU
// lacks are done a lane at a time.
av_val av_vconst(av_fn *, av_type, void const *bytes);   // the lanes as in memory
// Every lane x: an integer (its low bits) for integer lanes, else the
// lanes' float type.
av_val av_splat(av_fn *, av_type, av_val x);
av_val av_lane(av_fn *, av_val vec, int32_t i);                // lane i, of the lane type
av_val av_setlane(av_fn *, av_val vec, int32_t i, av_val x);   // vec with lane i set to x
// n lanes of a's lane type picked from a's lanes (then b's, numbered after
// a's; b may be AV_NONE) by constant indices, -1 for a lane of 0.
av_val av_shuffle(av_fn *, av_val a, av_val b, int32_t n, int32_t const *idx);
// The bits of a where mask's bits are set, else b's: a and b of one vector
// type, mask any vector of their size (a comparison's result, say).
av_val av_select(av_fn *, av_val mask, av_val a, av_val b);
// One SSE or AVX instruction, named as GNU as names it (without the v of
// a VEX form; 256 bits when an operand or t is 32 bytes): t = insn(args)
// with imm as its immediate byte (0 if it takes none), the result and the
// first source one register as with two-operand SSE. Vector operands may
// be any vector type of the right size. The instructions: min and max
// (ps pd ss sd), packsswb packssdw packuswb packusdw, pavgb pavgw,
// pmulhuw pmulhw pmuludq pmuldq pmaddwd pmaddubsw pmulhrsw psadbw
// mpsadbw, saturating padds/paddus/psubs/psubus (b w), addsub hadd hsub
// (ps pd), phadd phsub (w d sw), pshufb, psign (b w d), dpps dppd
// insertps, cmp (ps pd ss sd), roundss roundsd, rcpss rsqrtss, aesenc
// aesenclast aesdec aesdeclast pclmulqdq, vpermilps vpermilpd vpermps
// vpermd; with one source: rcpps rsqrtps pabs (b w d) phminposuw,
// pmovsx/pmovzx (bw bd bq wd wq dq), roundps roundpd, cvtps2dq cvtpd2dq
// cvttpd2dq cvtdq2pd cvtpd2ps cvtps2pd cvtdq2ps cvttps2dq, aesimc
// aeskeygenassist, vpermq vpermpd; with an integer result (t I32 or I64):
// movmskps movmskpd pmovmskb, cvtss2si cvtsd2si cvttss2si cvttsd2si,
// pextrb pextrw pextrd pextrq extractps; with an integer second source:
// pinsrb pinsrw pinsrd pinsrq cvtsi2ss cvtsi2sd; ptestz ptestc ptestnzc,
// vtestz/vtestc/vtestnzc (ps pd) and pcmpistria/c/o/s/z: 1 where the flag
// condition holds; pcmpistri (ecx) and pcmpistrm. The instruction is used
// whatever av_cpu says: the caller knows the CPU has it.
av_val av_x86(av_fn *, av_str insn, av_type t, int32_t n, av_val const *args, int32_t imm);

// Memory. Loading an aggregate type gives an aggregate value: a copy,
// which can be stored, passed, returned, or loaded from with av_field.
// The volatile forms are never removed, merged or moved by the optimizer.
av_val av_load(av_fn *, av_type, av_val addr);
void   av_store(av_fn *, av_val addr, av_val);
av_val av_vload(av_fn *, av_type, av_val addr);
void   av_vstore(av_fn *, av_val addr, av_val);
// With an alias class (1 to 255): the caller promises that accesses of
// two different nonzero classes never touch the same memory (C's
// effective type rule: an int and a float, say). Class 0 is what the
// plain forms use: it may overlap anything.
av_val av_loadc(av_fn *, av_type, av_val addr, int32_t cls);
void   av_storec(av_fn *, av_val addr, av_val, int32_t cls);

// Atomics, all sequentially consistent (x86 has no cheaper useful kind):
// av_atomic does a read-modify-write and returns the old value;
// av_cmpxchg stores desired if the value equals expected and returns the
// old value (compare it with expected for success). av_aload and
// av_astore are atomic loads and stores of integers and pointers up to 8
// bytes. Atomics are never removed or moved by the optimizer.
enum { AV_AXCHG, AV_AADD, AV_ASUB, AV_AAND, AV_AOR, AV_AXOR, AV_ANAND };
av_val av_atomic(av_fn *, int32_t op, av_val addr, av_val v);
av_val av_cmpxchg(av_fn *, av_val addr, av_val expected, av_val desired);
av_val av_aload(av_fn *, av_type, av_val addr);
void   av_astore(av_fn *, av_val addr, av_val);
void   av_fence(av_fn *);
// Address of field i of the aggregate of type t at addr.
av_val av_field(av_fn *, av_val addr, av_type t, int32_t i);
// Address of element i (any integer type) in an array of elem at addr.
av_val av_index(av_fn *, av_val addr, av_type elem, av_val i);
// Copy an object of type t from src to dst (both addresses).
void   av_copy(av_fn *, av_val dst, av_val src, av_type t);
// Address of an aggregate value's storage (of a vector value: of a copy).
av_val av_addrof(av_fn *, av_val agg);

// Calls. callee is any address: av_sym(f, name) or a pointer value. The
// argument types are the types of the values passed; aggregates are
// passed by value as C does. AV_ARGS(a, b, ...) expands to "n, array".
av_val av_call(av_fn *, av_val callee, av_type ret, int32_t n, av_val const *args);
// A call that also passes a static chain (see av_chain).
av_val av_callc(av_fn *, av_val callee, av_val chain, av_type ret, int32_t n, av_val const *args);
#define AV_ARGS(...) \
    (int32_t)(sizeof((av_val[]){__VA_ARGS__})/sizeof(av_val)), (av_val[]){__VA_ARGS__}

// Inline assembly, GNU style, in AT&T syntax, for a common subset of
// x86-64 instructions (moves, arithmetic, bit operations, atomics with
// lock, cpuid, rdtsc, fences, and the like; SSE and AVX instructions with
// xmm and ymm registers, x87 ones; .byte; local labels 1: with jumps and
// calls 1b and 1f). %0, %1, ... are the operands in order, outputs first;
// %k0 %w0 %b0 %q0 pick the register size, %x0 %t0 xmm or ymm, and %c0 a
// bare constant. Constraints: r q g (any register), a b c d S D (that
// register), x v (an xmm register, ymm for a 32-byte vector), Yz (xmm0),
// t u (st(0), st(1); f as t) for F80 values, m (memory: the value is the
// address), i n (constant), 0-9 (the same as that operand), with = or + on
// outputs. An output is a variable, or an address for "=m". x87 inputs
// are pushed (st(1) first); an input the asm pops is a clobber ("st",
// "st(1)") or matches an output. clobbers is GNU's list ("memory", "cc",
// register names); every register may be clobbered anyway. x86-64 only.
typedef struct { av_str constraint; av_val val; } av_asmop;
void av_inlineasm(av_fn *, av_str text, int32_t nout, av_asmop const *out,
                  int32_t nin, av_asmop const *in, av_str clobbers);
// asm goto: the text may also jump to the labels, as %l<N> where N counts
// from the first label after the operands (%l[name] is the front end's).
void av_inlineasmgoto(av_fn *, av_str text, int32_t nout, av_asmop const *out, int32_t nin,
                      av_asmop const *in, av_str clobbers, int32_t nlabels, av_label const *labels);

// Variadic functions: ap is the address of an AV_VALIST object. av_vaarg
// takes scalars and aggregates (passed by value as C does).
void   av_vastart(av_fn *, av_val ap);
av_val av_vaarg(av_fn *, av_type, av_val ap);

// Control flow, raw. A label marks a place in the code; av_place puts it
// at the current position (the code before falls through to it).
// Instructions after a jump or return and before the next label are
// unreachable and dropped.
av_label av_newlabel(av_fn *);
void     av_place(av_fn *, av_label);
void     av_jmp(av_fn *, av_label);
void     av_br(av_fn *, av_val cond, av_label iftrue, av_label iffalse);
void     av_jumptable(av_fn *, av_val, av_label dflt, int32_t n,
                      int64_t const *cases, av_label const *labels);
void     av_ret(av_fn *, av_val);  // AV_NONE for void
void     av_unreachable(av_fn *);

// Control flow, structured. Each construct ends with av_end.
//
//     av_if(f, c); ... av_else(f); ... av_end(f);
//     av_loop(f); ... av_next(f); ... av_end(f);
//     av_switch(f, v); av_case(f, 1); ... av_default(f); ... av_end(f);
//
// av_loop repeats until av_break. av_next, optional, starts the loop's
// step: av_continue jumps there (else to the top). Switch cases fall
// through as in C; av_break leaves the switch. Raw labels and jumps may
// be mixed in freely.
void av_if(av_fn *, av_val cond);
void av_else(av_fn *);
void av_loop(av_fn *);
void av_next(av_fn *);
void av_switch(av_fn *, av_val);
void av_case(av_fn *, int64_t);
void av_default(av_fn *);
void av_end(av_fn *);
void av_break(av_fn *);
void av_continue(av_fn *);
void av_breakif(av_fn *, av_val cond);
void av_continueif(av_fn *, av_val cond);

// Source locations for debug info. av_srcfile names the file for the
// locations that follow (any number of files per module); av_loc sets
// the line and column of the following instructions. The first av_loc in
// a function is its declaration line. A module with no av_srcfile gets
// no debug info.
void av_srcfile(av_module *, av_str path);
void av_loc(av_fn *, int32_t line, int32_t col);

// The code from here to the next label rarely runs (an error path, say):
// optimized code lays it out after the function's other code, with what
// only it leads to.
void av_cold(av_fn *);

// ----------------------------------------------------------------------
// Debug types (optional)
// ----------------------------------------------------------------------

// How the debugger shows values: named scalar types, typed pointers,
// arrays, records with named fields, typedefs. Values without one show as
// their anvil type. A record is created empty and its fields added after,
// so records can point to themselves.
typedef int32_t av_dtype;   // 0 is none
av_dtype av_dt_scalar(av_module *, av_str name, av_type);
av_dtype av_dt_pointer(av_module *, av_dtype target);   // target 0: void *
av_dtype av_dt_array(av_module *, av_dtype elem, int64_t count);  // count -1: unknown
av_dtype av_dt_record(av_module *, av_str name, int32_t isunion, int64_t size);
void     av_dt_field(av_module *, av_dtype rec, av_str name, av_dtype,
                     int64_t offset, int32_t bitoffset, int32_t bitwidth);
av_dtype av_dt_typedef(av_module *, av_str name, av_dtype);
void     av_dt_value(av_fn *, av_val, av_dtype);   // for a value given av_name
void     av_dt_return(av_fn *, av_dtype);
void     av_dt_global(av_module *, av_str sym, av_dtype);   // a global variable

// ----------------------------------------------------------------------
// Output
// ----------------------------------------------------------------------

// A readable listing of the module, for debugging.
av_str av_dump(av_arena *, av_module *);

// An ELF relocatable object (.o), or a null string on error.
av_str av_object(av_arena *, av_module *);

// GNU assembler source for an ELF relocatable object: obj (from anvil or
// gcc), or the module's own object when obj is a null string. Sections,
// symbols and data as directives; each instruction as its bytes (.byte)
// with its AT&T text in a comment, and relocations as .reloc directives,
// so "as" assembles it back to the same object. x86-64 only. A null
// string on error (a bad object: see av_errors).
av_str av_listing(av_arena *, av_module *, av_str obj);

// An executable. Inputs are the module plus any ELF relocatable objects
// given (from gcc, say). Symbols still undefined after that are imported
// from shared libraries: libc.so.6 unless libs are given. With no
// imports the result is a static executable. Unless entry is given, a
// built-in _start calls main(argc, argv, envp) and exits with its result
// (through __libc_start_main when linked dynamically). For AArch64 only
// static executables, with a _start that also sets up thread-local storage.
//
// Windows (AV_X86_64_WIN): objs are COFF objects, archives (static
// libraries and import libraries: mingw's libkernel32.a, libmsvcrt.a and
// the like) and DLLs (their exports are importable). A function from a
// DLL is called through a thunk the linker makes, its address read from
// __imp_NAME; data from a DLL only through __imp_NAME. What is still
// undefined is imported from libs[0] (a DLL name such as "msvcrt.dll"),
// else an error; libbytes, when given, are those DLLs or their import
// libraries. The built-in entry gets argc and argv from the C library's
// __getmainargs, calls __main (anvil's, which runs the constructors,
// unless an object defines it), main, the destructors, then exit.
// shared makes a DLL exporting the module's global symbols, named soname.
// The image is relocatable (base relocations), at 0x140000000 (DLLs
// 0x180000000), a console program.
typedef struct {
    av_str const *objs;     // extra .o files, as bytes
    int32_t       nobjs;
    av_str const *libs;     // DT_NEEDED names, e.g. AV_S("libm.so.6")
    int32_t       nlibs;
    av_str        entry;    // entry symbol, default: built-in _start
    av_str        interp;   // default /lib64/ld-linux-x86-64.so.2
    // The libraries' contents (ELF shared objects), one per libs entry,
    // optional: when given, every strong import must be defined by one of
    // them, else it is an "undefined reference" error, as with ld.
    av_str const *libbytes;
    av_str const *alsobytes;   // more libraries that define symbols (the
    int32_t       nalso;       // dynamic loader, libgcc_s), not DT_NEEDED
    int32_t       nodynamic;   // static only: anything undefined is an error
    int32_t       asneeded;    // with libbytes: leave out the libs that define
                               // no import (ld --as-needed)
    // A shared library instead (ld -shared): position-independent, at
    // base 0, exporting the global symbols it defines; no entry unless
    // given; undefined symbols are imports. soname is its DT_SONAME.
    int32_t       shared;
    av_str        soname;
} av_linkopts;
av_str av_link(av_arena *, av_module *, av_linkopts const *);

// Load the module (and extra objects) into memory that the caller maps,
// for running in process. av_image_new lays it out; then the caller maps
// size bytes at a page-aligned address and calls av_image_place, which
// fills the memory. The first textsize bytes are code (make them
// executable); the rest is data (keep it writable). resolve looks up
// names the image does not define; it returns null if unknown.
typedef void *(*av_resolver)(void *ctx, av_str name);
typedef struct av_image av_image;
av_image *av_image_new(av_arena *, av_module *, av_str const *objs,
                       int32_t nobjs, av_resolver, void *ctx);
ptrdiff_t av_image_size(av_image *);
ptrdiff_t av_image_textsize(av_image *);
int32_t   av_image_place(av_image *, void *mem);   // 0 on error
void     *av_image_sym(av_image *, void *mem, av_str name);

#ifdef ANVIL_HOSTED
// A growable arena backed by malloc, with blocks of at least blocksize.
// Free it with av_freechain.
av_arena av_newarena(ptrdiff_t blocksize);

// Write data to a file, executable if exec. Returns 0 on failure.
int32_t av_writefile(char const *path, av_str data, int32_t exec);
// Read a whole file into the arena; a null string on failure.
av_str  av_readfile(av_arena *, char const *path);

// Compile and load the module with mmap. resolve defaults to dlsym. Null
// on error (see av_errors).
typedef struct av_jit av_jit;
av_jit *av_jit_new(av_arena *, av_module *, av_resolver, void *ctx);
av_jit *av_jit_objs(av_arena *, av_module *, av_str const *objs,
                    int32_t nobjs, av_resolver, void *ctx);
void   *av_jit_sym(av_jit *, av_str name);           // data or code
void  (*av_jit_fn(av_jit *, av_str name))(void);     // code
void    av_jit_free(av_jit *);
// Run the image's constructors (.init_array), or with fini its
// destructors (.fini_array, in reverse); the JIT runs neither by itself.
void    av_jit_ctors(av_jit *, int32_t fini);
// Print every error to stderr; returns how many there were.
int32_t av_printerrors(av_module *);
// The av_cpu features this machine has.
int32_t av_hostcpu(void);
#endif

#ifdef __cplusplus
}
#endif
#endif  // ANVIL_H

// ======================================================================
//                            IMPLEMENTATION
// ======================================================================
#ifdef ANVIL_IMPLEMENTATION
#include <setjmp.h>
#include <stdarg.h>

// Out of memory unwinds with longjmp to the public entry point, which
// returns at once without touching its locals, so GCC's warning that they
// might be clobbered does not apply.
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic push
#  pragma GCC diagnostic ignored "-Wclobbered"
#endif

// Short names for the implementation only; undefined again at the end.
#define i8  int8_t
#define i16 int16_t
#define i32 int32_t
#define i64 int64_t
#define u8  uint8_t
#define u16 uint16_t
#define u32 uint32_t
#define u64 uint64_t
#define iz  ptrdiff_t
#define uz  size_t
#define b32 int32_t

#if defined(__GNUC__) || defined(__clang__)
#  define av_alignof_(t) __alignof__(t)
#  ifdef ANVIL_DEBUG
#    define av_assert(c) while (!(c)) __builtin_trap()
#  else
#    define av_assert(c) while (!(c)) __builtin_unreachable()
#  endif
#else
#  define av_alignof_(t) 16
#  define av_assert(c) (void)0
#endif

#define countof(a)  ((iz)(sizeof(a) / sizeof(*(a))))
#define S(s)        AV_S(s)

// ----------------------------------------------------------------------
// Memory
// ----------------------------------------------------------------------

typedef struct av_chunk av_chunk;
struct av_chunk {
    av_chunk *prev;
    iz        size;
};

static void av_zero_(void *p, iz n)
{
    u8 *d = (u8 *)p;
    for (iz i = 0; i < n; i++) d[i] = 0;
}

static void av_cpy_(void *dst, void const *src, iz n)
{
    u8 *d = (u8 *)dst;
    u8 const *s = (u8 const *)src;
    for (iz i = 0; i < n; i++) d[i] = s[i];
}

void *av_alloc(av_arena *a, iz size, iz align)
{
    if (size < 0 || align <= 0 || (align & (align-1))) return 0;
    for (;;) {
        if (a->beg) {
            iz pad = (iz)(-(uintptr_t)a->beg & (uintptr_t)(align - 1));
            if (size <= a->end - a->beg - pad) {
                char *r = a->beg + pad;
                a->beg = r + size;
                av_zero_(r, size);
                return r;
            }
        }
        if (!a->grow) return 0;
        iz hdr = (iz)sizeof(av_chunk);
        if (size > PTRDIFF_MAX/2 - hdr - align) return 0;
        iz want = size + hdr + align;
        iz got  = want;
        void *blk = a->grow(a->ctx, &got);
        if (!blk) return 0;
        if (got < want) {
            if (a->drop) a->drop(a->ctx, blk, got);
            return 0;
        }
        av_chunk *c = (av_chunk *)blk;
        c->prev  = (av_chunk *)a->chain;
        c->size  = got;
        a->chain = c;
        a->beg   = (char *)(c + 1);
        a->end   = (char *)blk + got;
    }
}

av_mark av_save(av_arena *a)
{
    av_mark m;
    m.beg   = a->beg;
    m.end   = a->end;
    m.chain = a->chain;
    return m;
}

void av_reset(av_arena *a, av_mark m)
{
    while (a->chain && a->chain != m.chain) {
        av_chunk *c = (av_chunk *)a->chain;
        a->chain = c->prev;
        if (a->drop) a->drop(a->ctx, c, c->size);
    }
    a->beg = m.beg;
    a->end = m.end;
}

void av_freechain(av_arena *a)
{
    av_mark m = {0, 0, 0};
    av_reset(a, m);
}

static b32 av_eq_(av_str a, av_str b)
{
    if (a.len != b.len) return 0;
    for (iz i = 0; i < a.len; i++) {
        if (a.data[i] != b.data[i]) return 0;
    }
    return 1;
}

static u64 av_hash_(av_str s)
{
    u64 h = 0x100;
    for (iz i = 0; i < s.len; i++) {
        h ^= (u8)s.data[i];
        h *= 1111111111111111111u;
    }
    return h;
}

static av_str av_cstr_(char const *s)
{
    av_str r = {(char *)s, 0};
    while (s && s[r.len]) r.len++;
    return r;
}

// ----------------------------------------------------------------------
// Module state
// ----------------------------------------------------------------------

typedef struct { u8 *data; iz len, cap; } av_buf;

typedef struct {
    u8      kind;     // TK_*
    i32     align;
    i64     size;
    i32     nfields;
    av_type *ftype;
    i64     *foff;
    av_type elem;
    i64     count;
    i32     dwarf;    // DIE offset during debug info output
    b32     cx87;     // complex long double: returned in st(0), st(1)
    b32     vec;      // a vector: one SSE register (16 bytes and less)
    av_type twin;     // a vector type: the aggregate of the same layout, once made
} av_tinfo;

enum { TK_SCALAR, TK_STRUCT, TK_UNION, TK_ARRAY, TK_OPAQUE };

enum { SK_UNDEF, SK_FUNC, SK_DATA, SK_ALIAS };

typedef struct av_symtrie av_symtrie;
struct av_symtrie {
    av_symtrie *child[4];
    av_str      name;
    i32         sym;
};

typedef struct {
    av_str   name;
    u8       kind;
    i32      flags;
    av_fn   *fn;
    av_data *data;
    i32      osym;    // symbol index in the object being produced
    b32      used;
    av_str   section; // data: a section of its own name
    i32      alias;   // SK_ALIAS: the symbol it names
} av_symbol;

typedef struct { i64 off; i32 sym; i64 add; } av_dreloc;

struct av_data {
    av_module *m;
    av_data   *next;
    i32        sym;
    i32        align;
    av_buf     bytes;
    av_dreloc *rels;
    i32        nrels, crels;
    b32        nonzero;
};

typedef struct {
    av_type type;
    u8      kind;     // V_*
    u8      flags;    // VF_*
    i32     ref;      // symbol (V_SYM) or slot (V_SLOT)
    i64     imm;      // V_INT value, V_FLT bits, V_SYM addend
    av_str  name;
    av_dtype dt;      // debug type
} av_value;

enum { V_NONE, V_REG, V_INT, V_FLT, V_SYM, V_SLOT, V_VEC };   // V_VEC: imm is the offset in m->vbytes
enum { VF_PARAM = 1, VF_NAMED = 2, VF_CHAIN = 4, VF_DBG = 8 };   // DBG: a renamed copy of a named value

typedef struct {
    u8      op;
    u8      sub;
    u8      scale;     // load/store: address a + idx << scale + imm
    u8      alias;     // load/store: alias class (av_loadc), 0 for any
    av_type type;
    i32     dst, a, b;
    i32     idx;
    i64     imm;
    i32     line;
    i16     col;
    i16     file;
} av_ins;

typedef struct {
    av_type type;
    i64  size;
    i32  align;
    i32  off;         // rbp-relative, set by the code generator
    i32  param;       // 1 + parameter index for aggregate parameters
    av_str name;
    b32  gone;        // promoted to a variable: no memory
} av_slot;

typedef struct {
    u8  kind;         // C_*
    i32 l1, l2, l3;   // labels; meaning depends on kind
    b32 hasnext;
    i32 swval;        // switch: the value being switched on
    i32 cases;        // switch: start in f->cases
    i32 dflt;         // switch: default label or 0
    i32 line;
} av_ctl;

enum { C_IF, C_ELSE, C_LOOP, C_SWITCH };

// One inline assembly statement. Operands: outputs then inputs. val is
// the value read (inputs, "+" outputs, "m" addresses), slot the stack slot
// a register output is written to.
typedef struct { av_str cons; i32 val, slot; } av_asmopnd;
struct av_asmrec {
    av_str      text, clobbers;
    av_asmopnd *op;
    i32         nout, nin;
    i32        *labels;   // asm goto: its targets
    i32         nlabels;
};

struct av_fn {
    av_module *m;
    av_fn     *next;
    i32        sym;
    av_type    ret;
    i32        tag;
    b32        variadic;
    b32        dead;       // current position is unreachable
    i32        block;      // current label, for errors
    i32        line, col, file, declline, declfile;

    av_value  *vals;   i32 nvals, cvals;
    av_ins    *ins;    i32 nins,  cins;
    i32       *params; i32 nparams, cparams;
    i32       *lbl;    i32 nlbls, clbls;     // label -> ins index or -1
    av_slot   *slots;  i32 nslots, cslots;
    i64       *pool;   i32 npool, cpool;     // call args, switch tables
    av_ctl    *ctl;    i32 nctl, cctl;
    i64       *cases;  i32 ncases, ccases;   // open switches: value, label
    struct av_asmrec *asms; i32 nasms, casms;  // inline assembly
    b32        hasasm;
    b32        hasasmgoto; // not optimized: the asm jumps to the labels itself
    b32        hasframe;   // frame or alloca addresses in use: no tail calls
    b32        has128;     // uses I128 (lowered before code generation)
    b32        hascpuops;  // uses operations a CPU may lack (lowered by av_cpu)
    b32        hasvec;     // has vector operations (O_VOP)
    u8        *cold;   i32 ncold;   // labels that start cold code (av_cold)
    b32        optimized;
    b32        rotated;    // loops rotated, after all inlining
    av_ins     scratch;                      // target for unreachable code
    av_dtype   retdt;
};

struct av_module {
    av_arena   *arena;
    jmp_buf     jb;
    b32         oom;
    av_error   *errors, *lasterr;
    i32         nerrors;
    av_error    oomerr;

    av_tinfo   *types;  i32 ntypes, ctypes;
    av_symbol  *syms;   i32 nsyms, csyms;
    av_symtrie *symtab;
    av_fn      *fns, *lastfn;
    av_data    *datas, *lastdata;
    av_str     *files;  i32 nfiles, cfiles;
    i32         curfile;     // 1 + index into files, 0 if none
    i32         nanon;
    i32         nfntags;
    i32         opt;         // optimization level
    b32         pic;         // position-independent code (av_pic)
    void     *(*jittlsfn)(void *);   // JIT: this thread's TLS block (hosted layer)
    void       *jittlsctx;
    u64         jittp;       // JIT: the thread pointer (for the host's thread-locals)
    i64         jittlsmax;   // and the size of static TLS below it, 0 if unknown
    struct av_dt *dts;  i32 ndts, cdts;      // debug types
    struct av_dglobal *dglobals; i32 ndglobals, cdglobals;
    u8         *once;        // optimizing: a static function called from one place only
    i32         noptfns;     // functions optimized so far (for bisecting)
    i32         cpu;         // av_cpu features
    av_buf      vbytes;      // the lanes of constant vectors (V_VEC), 32-byte aligned
    i32         target;      // AV_X86_64, AV_AARCH64, AV_X86_64_WIN
};

enum { DT_SCALAR = 1, DT_PTR, DT_ARRAY, DT_RECORD, DT_TYPEDEF };
typedef struct { av_str name; av_dtype dt; i64 off; i32 boff, bits; } av_dtfield;
struct av_dt {
    u8         kind;
    av_str     name;
    av_type    type;      // DT_SCALAR
    av_dtype   target;    // pointer, array element, typedef
    i64        count;     // array length, record size
    b32        isunion;
    av_dtfield *fields; i32 nfields, cfields;
    i32        die;
};
struct av_dglobal { i32 sym; av_dtype dt; };

// Out of memory: unwind to the public entry point.
static void av_oom_(av_module *m)
{
    if (!m->oom) {
        m->oom = 1;
        m->oomerr.msg   = S("out of memory");
        m->oomerr.block = -1;
        m->oomerr.inst  = -1;
        if (m->lasterr) m->lasterr->next = &m->oomerr;
        else m->errors = &m->oomerr;
        m->lasterr = &m->oomerr;
        m->nerrors++;
    }
    longjmp(m->jb, 1);
}

static void *av_new_(av_module *m, iz count, iz size, iz align)
{
    if (count < 0 || (size && count > PTRDIFF_MAX/size)) av_oom_(m);
    void *p = av_alloc(m->arena, count*size, align);
    if (!p) av_oom_(m);
    return p;
}
#define NEW(m, n, t) ((t *)av_new_(m, n, (iz)sizeof(t), (iz)av_alignof_(t)))

// Grow an array allocated in the arena to hold at least need elements.
static void *av_grow_(av_module *m, void *p, i32 *cap, i32 need, iz size, iz align)
{
    if (need <= *cap) return p;
    i32 c = *cap ? *cap : 8;
    while (c < need) {
        if (c > 0x3fffffff) av_oom_(m);
        c *= 2;
    }
    void *n = av_new_(m, c, size, align);
    if (p) av_cpy_(n, p, (iz)*cap*size);
    *cap = c;
    return n;
}
#define GROW(m, arr, n, cap, need) \
    ((arr) = av_grow_(m, arr, &(cap), need, (iz)sizeof(*(arr)), (iz)av_alignof_(*(arr))))
#define PUSH(m, arr, n, cap) (GROW(m, arr, n, cap, (n)+1), &(arr)[(n)++])

// Entry guard for public functions: catch out-of-memory unwinding.
#define GUARD(m, r) \
    if (!(m) || (m)->oom) return r; \
    if (setjmp((m)->jb)) return r

static av_str av_strdup_(av_module *m, av_str s)
{
    av_str r = {0, 0};
    if (s.len < 0) return r;
    r.data = NEW(m, s.len+1, char);
    av_cpy_(r.data, s.data, s.len);
    r.len = s.len;
    return r;
}

// Byte buffers, growing in the arena.
static void av_need_(av_module *m, av_buf *b, iz n)
{
    if (n < 0) av_oom_(m);
    if (n <= b->cap - b->len) return;
    iz c = b->cap ? b->cap : 64;
    while (c - b->len < n) {
        if (c > PTRDIFF_MAX/4) av_oom_(m);
        c *= 2;
    }
    u8 *d = NEW(m, c, u8);
    if (b->len) av_cpy_(d, b->data, b->len);
    b->data = d;
    b->cap  = c;
}

static void av_put_(av_module *m, av_buf *b, void const *p, iz n)
{
    av_need_(m, b, n);
    av_cpy_(b->data + b->len, p, n);
    b->len += n;
}

static void av_put1_(av_module *m, av_buf *b, i64 v)
{
    av_need_(m, b, 1);
    b->data[b->len++] = (u8)v;
}

static void av_putle_(av_module *m, av_buf *b, u64 v, i32 n)
{
    av_need_(m, b, n);
    for (i32 i = 0; i < n; i++) b->data[b->len++] = (u8)(v >> (8*i));
}

static void av_putstr_(av_module *m, av_buf *b, av_str s)
{
    av_put_(m, b, s.data, s.len);
}

static void av_putz_(av_module *m, av_buf *b, i64 n)
{
    av_need_(m, b, n);
    av_zero_(b->data + b->len, n);
    b->len += n;
}

static void av_putdec_(av_module *m, av_buf *b, i64 v)
{
    char tmp[24];
    i32 n = 0;
    u64 u = v < 0 ? -(u64)v : (u64)v;
    do tmp[n++] = (char)('0' + u%10); while (u /= 10);
    if (v < 0) tmp[n++] = '-';
    while (n) av_put1_(m, b, tmp[--n]);
}

static void av_puthex_(av_module *m, av_buf *b, u64 v)
{
    char tmp[16];
    i32 n = 0;
    do tmp[n++] = "0123456789abcdef"[v & 15]; while (v >>= 4);
    av_putstr_(m, b, S("0x"));
    while (n) av_put1_(m, b, tmp[--n]);
}

static void av_putuleb_(av_module *m, av_buf *b, u64 v)
{
    do {
        u8 c = v & 0x7f;
        v >>= 7;
        av_put1_(m, b, v ? c|0x80 : c);
    } while (v);
}

static void av_putsleb_(av_module *m, av_buf *b, i64 v)
{
    for (;;) {
        u8 c = v & 0x7f;
        v >>= 7;   // arithmetic shift on every supported compiler
        if ((v == 0 && !(c & 0x40)) || (v == -1 && (c & 0x40))) {
            av_put1_(m, b, c);
            return;
        }
        av_put1_(m, b, c | 0x80);
    }
}

static void av_tname_(av_module *, av_buf *, av_type);

// A tiny formatter: %d int, %D i64, %s char *, %S av_str, %T av_type.
static void av_vfmt_(av_module *m, av_buf *b, char const *fmt, va_list ap)
{
    for (char const *p = fmt; *p; p++) {
        if (*p != '%') {
            av_put1_(m, b, *p);
            continue;
        }
        switch (*++p) {
        case 'd': av_putdec_(m, b, va_arg(ap, int)); break;
        case 'D': av_putdec_(m, b, va_arg(ap, i64)); break;
        case 's': av_putstr_(m, b, av_cstr_(va_arg(ap, char const *))); break;
        case 'S': av_putstr_(m, b, va_arg(ap, av_str)); break;
        case 'T': av_tname_(m, b, va_arg(ap, av_type)); break;
        case '%': av_put1_(m, b, '%'); break;
        default:  return;
        }
    }
}

static void av_fmt_(av_module *m, av_buf *b, char const *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    av_vfmt_(m, b, fmt, ap);
    va_end(ap);
}

static av_str av_bufstr_(av_module *m, av_buf *b)
{
    av_put1_(m, b, 0);
    av_str r = {(char *)b->data, b->len - 1};
    return r;
}

// ----------------------------------------------------------------------
// Errors
// ----------------------------------------------------------------------

static void av_adderr_(av_module *m, av_str func, i32 block, i32 inst,
                       i32 line, i32 file, char const *fmt, va_list ap)
{
    av_buf b = {0};
    if (func.len) {
        av_putstr_(m, &b, func);
        av_putstr_(m, &b, S(": "));
    }
    if (block >= 0) {
        av_fmt_(m, &b, "@%d, #%d", block, inst);
        if (line) {
            av_put1_(m, &b, ' ');
            av_put1_(m, &b, '(');
            if (file) {
                av_putstr_(m, &b, m->files[file-1]);
                av_put1_(m, &b, ':');
            } else {
                av_putstr_(m, &b, S("line "));
            }
            av_putdec_(m, &b, line);
            av_put1_(m, &b, ')');
        }
        av_putstr_(m, &b, S(": "));
    }
    av_vfmt_(m, &b, fmt, ap);
    av_error *e = NEW(m, 1, av_error);
    e->msg   = av_bufstr_(m, &b);
    e->func  = func;
    e->block = block;
    e->inst  = inst;
    e->line  = line;
    if (m->lasterr) m->lasterr->next = e;
    else m->errors = e;
    m->lasterr = e;
    m->nerrors++;
}

static void av_merr_(av_module *m, char const *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    av_str none = {0, 0};
    av_adderr_(m, none, -1, -1, 0, 0, fmt, ap);
    va_end(ap);
}

static void av_ferr_(av_fn *f, char const *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    av_module *m = f->m;
    av_adderr_(m, m->syms[f->sym].name, f->block, f->nins, f->line,
               f->file, fmt, ap);
    va_end(ap);
}

av_error *av_errors(av_module *m)
{
    return m ? m->errors : 0;
}

// Output functions allocate from an arena of the caller's choosing. If
// that runs out, the module stays usable: errors added meanwhile are
// dropped and, if report, a single "out of memory" error is added.
typedef struct { av_error *errors, *last; i32 n; } av_errstate;

static av_errstate av_errsave_(av_module *m)
{
    av_errstate e = {m->errors, m->lasterr, m->nerrors};
    return e;
}

static void av_outfail_(av_module *m, av_errstate e, b32 report)
{
    m->oom = 0;
    m->errors  = e.errors;
    m->lasterr = e.last;
    m->nerrors = e.n;
    if (m->lasterr) m->lasterr->next = 0;
    if (report) {
        m->oomerr.msg   = S("out of memory");
        m->oomerr.block = -1;
        m->oomerr.inst  = -1;
        m->oomerr.next  = 0;
        if (m->lasterr) m->lasterr->next = &m->oomerr;
        else m->errors = &m->oomerr;
        m->lasterr = &m->oomerr;
        m->nerrors++;
    }
}

// ----------------------------------------------------------------------
// Types
// ----------------------------------------------------------------------

static av_tinfo *av_ti_(av_module *m, av_type t)
{
    return &m->types[t];
}

static b32 av_validtype_(av_module *m, av_type t)
{
    return t > AV_VOID && t < m->ntypes;
}

static b32 av_isint_(av_type t)   { return (t >= AV_I8 && t <= AV_PTR) || t == AV_I128; }
static b32 av_isflt_(av_type t)   { return t == AV_F32 || t == AV_F64; }   // in SSE
static b32 av_isfp_(av_type t)    { return av_isflt_(t) || t == AV_F80; }
// Vectors of 16 and 32 bytes with lanes I8 to I64, F32 or F64 are values
// like scalars: types 16 to 31, two per lane type (AV_VEC + 2*lane kind,
// plus 1 for 32 bytes). User types start at AV_USERT.
enum { AV_VEC = 16, AV_USERT = 32 };
static b32 av_isagg_(av_type t)   { return t == AV_VALIST || t >= AV_USERT; }
static b32 av_reserved_(av_type t) { return t == AV_VALIST || (t > AV_I128 && t < AV_VEC); }
static b32 av_isvec_(av_type t)   { return t >= AV_VEC && t < AV_USERT; }
// whether values of t live in the SSE registers
static b32 av_inxmm_(av_type t)   { return av_isflt_(t) || av_isvec_(t); }
static const av_type av_vlanes_[8] = {AV_I8, AV_U8, AV_I16, AV_U16, AV_I32, AV_I64, AV_F32, AV_F64};
static av_type av_vlane_(av_type t) { return av_vlanes_[(t - AV_VEC) >> 1]; }
static i32 av_vbytes_(av_type t)  { return t & 1 ? 32 : 16; }
static i32 av_lsize_(av_type e)   { return e <= AV_U8 ? 1 : e <= AV_U16 ? 2 : e == AV_I32 || e == AV_F32 ? 4 : 8; }
static i32 av_vcount_(av_type t)  { return av_vbytes_(t) / av_lsize_(av_vlane_(t)); }
// the vector type with lanes e and size bytes (16 or 32), or 0
static av_type av_vecof_(av_type e, i64 size)
{
    for (i32 k = 0; k < 8; k++) if (av_vlanes_[k] == e && (size == 16 || size == 32)) return AV_VEC + 2*k + (size == 32);
    return 0;
}
// the integer vector type with lanes as wide as t's: what comparisons give
static av_type av_vmask_(av_type t)
{
    i32 ls = av_lsize_(av_vlane_(t));
    return av_vecof_(ls == 1 ? AV_I8 : ls == 2 ? AV_I16 : ls == 4 ? AV_I32 : AV_I64, av_vbytes_(t));
}

// How values of vector type t are held: in an xmm register (16), a ymm
// register (32, with AVX; integer lanes need AVX2), or only in memory,
// worked on in 16-byte halves (0).
static i32 av_vregw_(av_module *m, av_type t)
{
    if (av_vbytes_(t) == 16) return 16;
    if (!(m->cpu & AV_AVX)) return 0;
    return av_isflt_(av_vlane_(t)) || (m->cpu & AV_AVX2) ? 32 : 0;
}
static b32 av_issmall_(av_type t) { return t >= AV_I8 && t <= AV_U16; }
static b32 av_is64_(av_type t)    { return t == AV_I64 || t == AV_PTR || t == AV_F64; }

static void av_tname_(av_module *m, av_buf *b, av_type t)
{
    static char const *names[] = {
        "void", "i8", "u8", "i16", "u16", "i32", "i64", "ptr", "f32",
        "f64", "valist", "f80", "i128",
    };
    if (t >= 0 && t < countof(names)) {
        av_putstr_(m, b, av_cstr_(names[t]));
    } else if (av_isvec_(t)) {
        av_fmt_(m, b, "%Tx%d", av_vlane_(t), av_vcount_(t));
    } else {
        av_fmt_(m, b, ":%d", t);
    }
}

static av_type av_addtype_(av_module *m, av_tinfo ti)
{
    *PUSH(m, m->types, m->ntypes, m->ctypes) = ti;
    return m->ntypes - 1;
}

static void av_inittypes_(av_module *m)
{
    static const struct { i32 size, align; } s[] = {
        {0, 1}, {1, 1}, {1, 1}, {2, 2}, {2, 2}, {4, 4}, {8, 8}, {8, 8},
        {4, 4}, {8, 8}, {24, 8}, {16, 16}, {16, 16},
    };
    for (i32 i = 0; i < countof(s); i++) {
        av_tinfo ti = {0};
        ti.kind  = i == AV_VALIST ? TK_OPAQUE : TK_SCALAR;
        ti.size  = s[i].size;
        ti.align = s[i].align;
        av_addtype_(m, ti);
    }
    while (m->ntypes < AV_VEC) {
        av_tinfo ti = {0};
        ti.kind = TK_OPAQUE;
        ti.align = 1;
        av_addtype_(m, ti);
    }
    // the vector types (32-byte ones aligned to 16, as gcc without AVX)
    for (av_type t = AV_VEC; t < AV_USERT; t++) {
        av_tinfo ti = {0};
        ti.kind  = TK_ARRAY;
        ti.elem  = av_vlane_(t);
        ti.count = av_vcount_(t);
        ti.size  = av_vbytes_(t);
        ti.align = 16;
        ti.vec   = 1;
        av_addtype_(m, ti);
    }
}

#define AV_MAXSIZE ((i64)1 << 40)

static av_type av_mkagg_(av_module *m, u8 kind, i32 n, av_type const *f)
{
    if (n < 0 || (n && !f)) {
        av_merr_(m, "aggregate with bad field count %d", n);
        return AV_I8;
    }
    av_tinfo ti = {0};
    ti.kind    = kind;
    ti.align   = 1;
    ti.nfields = n;
    ti.ftype   = NEW(m, n, av_type);
    ti.foff    = NEW(m, n, i64);
    i64 off = 0;
    for (i32 i = 0; i < n; i++) {
        av_type t = f[i];
        if (!av_validtype_(m, t) || av_reserved_(t)) {
            av_merr_(m, "aggregate field %d has invalid type %d", i, t);
            t = AV_I8;
        }
        av_tinfo *fi = av_ti_(m, t);
        ti.ftype[i] = t;
        if (fi->align > ti.align) ti.align = fi->align;
        if (kind == TK_STRUCT) {
            off = (off + fi->align - 1) & -(i64)fi->align;
            ti.foff[i] = off;
            off += fi->size;
        } else {
            ti.foff[i] = 0;
            if (fi->size > off) off = fi->size;
        }
        if (off > AV_MAXSIZE) {
            av_merr_(m, "aggregate too large");
            off = 0;
        }
    }
    ti.size = (off + ti.align - 1) & -(i64)ti.align;
    return av_addtype_(m, ti);
}

av_type av_struct(av_module *m, int32_t n, av_type const *f)
{
    GUARD(m, AV_I8);
    return av_mkagg_(m, TK_STRUCT, n, f);
}

av_type av_union(av_module *m, int32_t n, av_type const *f)
{
    GUARD(m, AV_I8);
    return av_mkagg_(m, TK_UNION, n, f);
}

av_type av_array(av_module *m, av_type elem, int64_t count)
{
    GUARD(m, AV_I8);
    if (!av_validtype_(m, elem) || av_reserved_(elem)) {
        av_merr_(m, "array of invalid type %d", elem);
        return AV_I8;
    }
    av_tinfo *e = av_ti_(m, elem);
    if (count < 0 || (e->size && count > AV_MAXSIZE/e->size)) {
        av_merr_(m, "bad array length %D", count);
        count = 0;
    }
    av_tinfo ti = {0};
    ti.kind  = TK_ARRAY;
    ti.elem  = elem;
    ti.count = count;
    ti.size  = e->size * count;
    ti.align = e->align;
    return av_addtype_(m, ti);
}

av_type av_opaque(av_module *m, int64_t size, int32_t align)
{
    GUARD(m, AV_I8);
    if (size < 0 || size > AV_MAXSIZE || align <= 0 || (align & (align-1))
            || align > 4096) {
        av_merr_(m, "bad opaque type: size %D, align %d", size, align);
        size = 0;
        align = 1;
    }
    av_tinfo ti = {0};
    ti.kind  = TK_OPAQUE;
    ti.align = align;
    ti.size  = (size + align - 1) & -(i64)align;
    return av_addtype_(m, ti);
}

av_type av_complex(av_module *m, av_type elem)
{
    GUARD(m, AV_I8);
    av_type f[2] = {elem, elem};
    av_type t = av_struct(m, 2, f);
    if (elem == AV_F80 && t >= AV_USERT) m->types[t].cx87 = 1;
    return t;
}

av_type av_vector(av_module *m, av_type elem, int32_t count)
{
    GUARD(m, AV_I8);
    if (av_validtype_(m, elem) && count > 0 && count <= 32 && m->target == AV_X86_64) {
        av_type v = av_vecof_(elem, (i64)count * m->types[elem].size);
        if (v && !av_isvec_(elem)) return v;
    }
    av_type t = av_array(m, elem, count);
    if (t < AV_USERT) return t;
    i64 size = m->types[t].size;
    i32 al = size >= 16 ? 16 : size >= 8 ? 8 : (i32)(size ? size : 1);
    if (size > 16 && size <= 64) al = (i32)size;   // like gcc: aligned to its size
    t = av_aligned(m, t, al);
    m->types[t].vec = 1;
    return t;
}

// the aggregate with the layout of vector type t (for va_arg)
static av_type av_vtwin_(av_module *m, av_type t)
{
    if (m->types[t].twin) return m->types[t].twin;
    av_type a = av_array(m, av_vlane_(t), av_vcount_(t));
    a = av_aligned(m, a, 16);
    m->types[a].vec = 1;
    m->types[t].twin = a;
    return a;
}

av_type av_aligned(av_module *m, av_type t, int32_t align)
{
    GUARD(m, AV_I8);
    if (!av_validtype_(m, t) || !av_isagg_(t) || align <= 0
            || (align & (align-1)) || align > 4096) {
        av_merr_(m, "bad av_aligned: type %d, align %d", t, align);
        return t;
    }
    av_tinfo ti = *av_ti_(m, t);
    if (align > ti.align) ti.align = align;
    ti.size = (ti.size + ti.align - 1) & -(i64)ti.align;
    return av_addtype_(m, ti);
}

int64_t av_sizeof(av_module *m, av_type t)
{
    if (!m || t < 0 || t >= m->ntypes) return 0;
    return m->types[t].size;
}

int32_t av_alignof(av_module *m, av_type t)
{
    if (!m || t < 0 || t >= m->ntypes) return 1;
    return m->types[t].align;
}

int64_t av_offsetof(av_module *m, av_type t, int32_t i)
{
    if (!m || t < 0 || t >= m->ntypes) return 0;
    av_tinfo *ti = &m->types[t];
    if (ti->kind == TK_ARRAY) {
        return i >= 0 ? (i64)i * m->types[ti->elem].size : 0;
    }
    if (i < 0 || i >= ti->nfields) return 0;
    return ti->foff[i];
}

// ----------------------------------------------------------------------
// Symbols
// ----------------------------------------------------------------------

static i32 av_intern_(av_module *m, av_str name)
{
    av_symtrie **t = &m->symtab;
    for (u64 h = av_hash_(name); *t; h <<= 2) {
        if (av_eq_((*t)->name, name)) return (*t)->sym;
        t = &(*t)->child[h >> 62];
    }
    *t = NEW(m, 1, av_symtrie);
    av_symbol *s = PUSH(m, m->syms, m->nsyms, m->csyms);
    s->name = av_strdup_(m, name);
    s->osym = -1;
    (*t)->name = s->name;
    (*t)->sym  = m->nsyms - 1;
    return m->nsyms - 1;
}

static b32 av_goodname_(av_str s)
{
    if (s.len <= 0 || !s.data) return 0;
    for (iz i = 0; i < s.len; i++) {
        if (!s.data[i]) return 0;
    }
    return 1;
}

void av_symflags(av_module *m, av_str name, int32_t flags)
{
    GUARD(m, );
    if (!av_goodname_(name)) {
        av_merr_(m, "av_symflags: bad symbol name");
        return;
    }
    if (flags & ~(AV_STATIC|AV_WEAK|AV_RDONLY|AV_TLS|AV_NOINLINE|AV_INLINE)) {
        av_merr_(m, "av_symflags: unknown flags %d for %S", flags, name);
        return;
    }
    i32 s = av_intern_(m, name);
    m->syms[s].flags = flags;
}

void av_symsection(av_module *m, av_str name, av_str section)
{
    GUARD(m, );
    if (!av_goodname_(name) || !section.len) {
        av_merr_(m, "av_symsection: bad name");
        return;
    }
    i32 s = av_intern_(m, name);
    m->syms[s].section = av_strdup_(m, section);
}

void av_alias(av_module *m, av_str name, av_str target)
{
    GUARD(m, );
    if (!av_goodname_(name) || !av_goodname_(target)) {
        av_merr_(m, "av_alias: bad symbol name");
        return;
    }
    i32 t = av_intern_(m, target), s = av_intern_(m, name);
    if (m->syms[s].kind != SK_UNDEF) {
        av_merr_(m, "av_alias: %S is already defined", name);
        return;
    }
    m->syms[s].kind = SK_ALIAS;
    m->syms[s].alias = t;
    m->syms[t].used = 1;
}

av_module *av_new(av_arena *a)
{
    if (!a) return 0;
    av_mark mk = av_save(a);
    av_module *m = (av_module *)av_alloc(a, (iz)sizeof(av_module),
                                         (iz)av_alignof_(av_module));
    if (!m) return 0;
    m->arena = a;
    if (setjmp(m->jb)) {
        av_reset(a, mk);
        return 0;
    }
    av_inittypes_(m);
    return m;
}

void av_srcfile(av_module *m, av_str path)
{
    GUARD(m, );
    for (i32 i = 0; i < m->nfiles; i++) {
        if (av_eq_(m->files[i], path)) {
            m->curfile = i + 1;
            return;
        }
    }
    *PUSH(m, m->files, m->nfiles, m->cfiles) = av_strdup_(m, path);
    m->curfile = m->nfiles;
}

// ----------------------------------------------------------------------
// Data
// ----------------------------------------------------------------------

// double to x87 extended: significand with its explicit integer bit
static void av_tof80_(double v, u64 *mant, u16 *se)
{
    u64 b;
    av_cpy_(&b, &v, 8);
    u16 sign = (u16)((b >> 63) << 15);
    i32 e = (i32)((b >> 52) & 0x7ff);
    u64 fr = b & (((u64)1 << 52) - 1);
    if (e == 0x7ff) {   // inf, nan
        *mant = (u64)1 << 63 | fr << 11;
        *se = sign | 0x7fff;
    } else if (e == 0) {
        if (!fr) {
            *mant = 0;
            *se = sign;
            return;
        }
        i32 sh = 0;   // denormal: normalize
        while (!(fr & ((u64)1 << 52))) { fr <<= 1; sh++; }
        *mant = fr << 11;
        *se = (u16)(sign | (u16)(16383 - 1022 - sh));
    } else {
        *mant = (u64)1 << 63 | fr << 11;
        *se = (u16)(sign | (u16)(e - 1023 + 16383));
    }
}

// Debug types

static av_dtype av_newdt_(av_module *m, u8 kind, av_str name)
{
    if (!m->ndts) PUSH(m, m->dts, m->ndts, m->cdts)->kind = 0;   // 0: none
    struct av_dt *d = PUSH(m, m->dts, m->ndts, m->cdts);
    av_zero_(d, (iz)sizeof(*d));
    d->kind = kind;
    d->name = av_strdup_(m, name);
    return m->ndts - 1;
}

static b32 av_gooddt_(av_module *m, av_dtype d) { return d > 0 && d < m->ndts; }

static av_str av_nostr_(void)
{
    av_str s = {0, 0};
    return s;
}

av_dtype av_dt_scalar(av_module *m, av_str name, av_type t)
{
    GUARD(m, 0);
    if (!av_validtype_(m, t) || av_isagg_(t) || av_isvec_(t)) {
        av_merr_(m, "av_dt_scalar: %T is not a scalar type", t);
        return 0;
    }
    av_dtype d = av_newdt_(m, DT_SCALAR, name);
    m->dts[d].type = t;
    return d;
}

av_dtype av_dt_pointer(av_module *m, av_dtype target)
{
    GUARD(m, 0);
    av_dtype d = av_newdt_(m, DT_PTR, av_nostr_());
    m->dts[d].target = av_gooddt_(m, target) ? target : 0;
    return d;
}

av_dtype av_dt_array(av_module *m, av_dtype elem, int64_t count)
{
    GUARD(m, 0);
    if (!av_gooddt_(m, elem)) {
        av_merr_(m, "av_dt_array: bad element type");
        return 0;
    }
    av_dtype d = av_newdt_(m, DT_ARRAY, av_nostr_());
    m->dts[d].target = elem;
    m->dts[d].count = count;
    return d;
}

av_dtype av_dt_record(av_module *m, av_str name, int32_t isunion, int64_t size)
{
    GUARD(m, 0);
    av_dtype d = av_newdt_(m, DT_RECORD, name);
    m->dts[d].isunion = isunion != 0;
    m->dts[d].count = size < 0 ? 0 : size;
    return d;
}

void av_dt_field(av_module *m, av_dtype rec, av_str name, av_dtype t, int64_t offset,
                 int32_t bitoffset, int32_t bitwidth)
{
    GUARD(m, );
    if (!av_gooddt_(m, rec) || m->dts[rec].kind != DT_RECORD || !av_gooddt_(m, t)) {
        av_merr_(m, "av_dt_field: bad record or field type");
        return;
    }
    struct av_dt *r = &m->dts[rec];
    av_dtfield *fl = PUSH(m, r->fields, r->nfields, r->cfields);
    fl->name = av_strdup_(m, name);
    fl->dt   = t;
    fl->off  = offset;
    fl->boff = bitoffset;
    fl->bits = bitwidth;
}

av_dtype av_dt_typedef(av_module *m, av_str name, av_dtype t)
{
    GUARD(m, 0);
    if (!av_gooddt_(m, t)) {
        av_merr_(m, "av_dt_typedef: bad type");
        return 0;
    }
    av_dtype d = av_newdt_(m, DT_TYPEDEF, name);
    m->dts[d].target = t;
    return d;
}

void av_dt_global(av_module *m, av_str sym, av_dtype t)
{
    GUARD(m, );
    if (!av_gooddt_(m, t) || !av_goodname_(sym)) {
        av_merr_(m, "av_dt_global: bad symbol or type");
        return;
    }
    struct av_dglobal *g = PUSH(m, m->dglobals, m->ndglobals, m->cdglobals);
    g->sym = av_intern_(m, sym);
    g->dt  = t;
}

static b32 av_define_(av_module *m, av_str name, u8 kind, i32 *sym)
{
    if (!av_goodname_(name)) {
        av_merr_(m, "bad symbol name");
        return 0;
    }
    i32 s = av_intern_(m, name);
    if (m->syms[s].kind != SK_UNDEF) {
        av_merr_(m, "symbol %S defined twice", name);
        return 0;
    }
    m->syms[s].kind = kind;
    *sym = s;
    return 1;
}

av_data *av_global(av_module *m, av_str name, int32_t flags)
{
    GUARD(m, 0);
    av_data *d = NEW(m, 1, av_data);
    d->m = m;
    d->align = 8;
    i32 s;
    if (!av_define_(m, name, SK_DATA, &s)) {
        // a detached object: writes go nowhere visible
        d->sym = av_intern_(m, av_goodname_(name) ? name : S("?"));
        return d;
    }
    d->sym = s;
    m->syms[s].data   = d;
    m->syms[s].flags |= flags;
    if (m->lastdata) m->lastdata->next = d;
    else m->datas = d;
    m->lastdata = d;
    return d;
}

void av_dalign(av_data *d, int32_t align)
{
    if (!d) return;
    GUARD(d->m, );
    if (align <= 0 || (align & (align-1)) || align > 4096) {
        av_merr_(d->m, "%S: bad alignment %d", d->m->syms[d->sym].name, align);
        return;
    }
    d->align = align;
}

void av_dint(av_data *d, av_type t, int64_t v)
{
    if (!d) return;
    GUARD(d->m, );
    if (!av_isint_(t)) {
        av_merr_(d->m, "%S: av_dint needs an integer type, not %T",
                 d->m->syms[d->sym].name, t);
        return;
    }
    if (v) d->nonzero = 1;
    if (t == AV_I128) {
        av_putle_(d->m, &d->bytes, (u64)v, 8);
        av_putle_(d->m, &d->bytes, v < 0 ? ~(u64)0 : 0, 8);
        return;
    }
    av_putle_(d->m, &d->bytes, (u64)v, (i32)d->m->types[t].size);
}

void av_dfloat(av_data *d, av_type t, double v)
{
    if (!d) return;
    GUARD(d->m, );
    if (t == AV_F32) {
        float f = (float)v;
        u32 u;
        av_cpy_(&u, &f, 4);
        if (u) d->nonzero = 1;
        av_putle_(d->m, &d->bytes, u, 4);
    } else if (t == AV_F64) {
        u64 u;
        av_cpy_(&u, &v, 8);
        if (u) d->nonzero = 1;
        av_putle_(d->m, &d->bytes, u, 8);
    } else if (t == AV_F80) {
        u64 mant;
        u16 se;
        av_tof80_(v, &mant, &se);
        if (mant || se) d->nonzero = 1;
        av_putle_(d->m, &d->bytes, mant, 8);
        av_putle_(d->m, &d->bytes, se, 2);
        av_putz_(d->m, &d->bytes, 6);
    } else {
        av_merr_(d->m, "%S: av_dfloat needs a float type, not %T",
                 d->m->syms[d->sym].name, t);
    }
}

void av_dfloat80(av_data *d, uint64_t mant, uint16_t se)
{
    if (!d) return;
    GUARD(d->m, );
    if (mant || se) d->nonzero = 1;
    av_putle_(d->m, &d->bytes, mant, 8);
    av_putle_(d->m, &d->bytes, se, 2);
    av_putz_(d->m, &d->bytes, 6);
}

void av_dbytes(av_data *d, void const *p, ptrdiff_t n)
{
    if (!d) return;
    GUARD(d->m, );
    if (n < 0 || (n && !p)) {
        av_merr_(d->m, "%S: bad av_dbytes", d->m->syms[d->sym].name);
        return;
    }
    for (iz i = 0; i < n; i++) {
        if (((u8 const *)p)[i]) d->nonzero = 1;
    }
    av_put_(d->m, &d->bytes, p, n);
}

void av_dzero(av_data *d, int64_t n)
{
    if (!d) return;
    GUARD(d->m, );
    if (n < 0 || n > AV_MAXSIZE) {
        av_merr_(d->m, "%S: bad av_dzero size %D", d->m->syms[d->sym].name, n);
        return;
    }
    av_putz_(d->m, &d->bytes, n);
}

void av_daddr(av_data *d, av_str sym, int64_t addend)
{
    if (!d) return;
    GUARD(d->m, );
    if (!av_goodname_(sym)) {
        av_merr_(d->m, "%S: bad symbol name in av_daddr",
                 d->m->syms[d->sym].name);
        return;
    }
    av_dreloc *r = PUSH(d->m, d->rels, d->nrels, d->crels);
    r->off = d->bytes.len;
    r->sym = av_intern_(d->m, sym);
    r->add = addend;
    d->m->syms[r->sym].used = 1;
    d->nonzero = 1;
    av_putz_(d->m, &d->bytes, 8);
}

// ----------------------------------------------------------------------
// Function builder
// ----------------------------------------------------------------------

enum {
    O_LABEL, O_COPY, O_BIN, O_UN, O_CMP, O_CAST, O_LOAD, O_STORE,
    O_COPYMEM, O_ALLOCA, O_CALL, O_VASTART, O_VAARG, O_SPSAVE, O_SPRESTORE, O_ASM,
    O_ATOMIC,
    O_SELECT,       // dst = idx ? a : b (integers; made by the optimizer)
    O_VOP,          // a vector operation (sub VO_*) of a, b, idx (0 when unused)
    O_PHI, O_NOP,   // only inside the optimizer
    // terminators
    O_JMP, O_BR, O_SWITCH, O_RET, O_UNREACH,
};
enum {
    B_ADD, B_SUB, B_MUL, B_DIV, B_UDIV, B_REM, B_UREM, B_AND, B_OR,
    B_XOR, B_SHL, B_SHR, B_USHR, U_NEG, U_NOT,
    B_UMULH,   // high half of an unsigned 64-bit product (internal)
    U_CTZ, U_CLZ, U_BSWAP,
    U_POPCNT,   // integers; floats below (F32, F64, F80)
    U_SQRT, U_FABS, U_FLOOR, U_CEIL, U_TRUNC, U_ROUND, U_RINT,
    B_MIN, B_MAX, B_COPYSIGN,   // floats (integer min and max are selects)
    B_FMA,      // a * b + idx
};
enum { K_SIGNED, K_UNSIGNED, K_BITS };
// Internal comparisons (O_CMP subs after AV_UNO), on I32 and I64 only: does
// a op b overflow? (Unsigned subtraction is AV_ULT.) Code: the operation,
// then jo or jc.
enum { CO_ADDO = AV_UNO + 1, CO_UADDO, CO_SUBO, CO_MULO, CO_UMULO };

// Vector operations (O_VOP). The binary ones up to VO_USHR have the B_*
// numbers. Shift counts are a vector of counts or an integer scalar for
// every lane; counts of the lane width or more give 0 (shr: the sign).
enum {
    VO_ADD, VO_SUB, VO_MUL, VO_DIV, VO_UDIV, VO_REM, VO_UREM, VO_AND, VO_OR, VO_XOR,
    VO_SHL, VO_SHR, VO_USHR, VO_NEG, VO_NOT,
    VO_MIN, VO_MAX, VO_UMIN, VO_UMAX,
    VO_SQRT, VO_FABS, VO_FLOOR, VO_CEIL, VO_TRUNC, VO_ROUND, VO_RINT,
    VO_FMA,      // a * b + idx
    VO_CMP,      // imm the comparison (AV_EQ...): lanes all ones or 0, of the mask type
    VO_CVT,      // a's lanes converted (imm K_SIGNED or K_UNSIGNED), the same count
    VO_BITS,     // a's bits as another vector type of its size
    VO_SPLAT,    // the scalar a in every lane
    VO_LANE,     // lane imm of a
    VO_SETLANE,  // a with lane imm replaced by the scalar b
    VO_SHUF,     // lanes of a (and b after them) chosen by the constant idx (-1: 0)
    VO_SEL,      // the bits of a where idx's are set, else b's
    VO_X86,      // instruction imm & 0xffff of av_x86tab_, imm8 imm >> 16; operands a, b, idx
};

// SSE and AVX instructions by name, for av_x86 (and the assembler): the
// encoding (prefix, map 1 = 0f, 2 = 0f38, 3 = 0f3a, opcode) and the form.
enum {
    XF_IMM = 1,     // takes an immediate byte
    XF_VEX = 2,     // only as VEX (AVX and later)
    XF_UN = 4,      // one vector source: r = op(a)
    XF_GPRD = 8,    // the result is an integer register (ModRM.reg), the source r/m
    XF_REV = 16,    // with XF_GPRD: the source in ModRM.reg, the result r/m
    XF_GPRS = 32,   // r = op(a, b) with b an integer
    XF_FLAGS = 64,  // only flags: the result is an integer, 1 where cc holds
    XF_ECX = 128,   // the result in ecx (pcmpistri)
    XF_XMM0 = 256,  // the result in xmm0 (pcmpistrm)
    XF_W = 512,     // VEX.W1
};
typedef struct { char const *name; u8 pfx, map, opc, cc; u16 fl; } av_x86ins;   // cc: x86 condition code
static const av_x86ins av_x86tab_[] = {
    {"minps", 0, 1, 0x5d, 0, 0}, {"maxps", 0, 1, 0x5f, 0, 0}, {"minpd", 0x66, 1, 0x5d, 0, 0},
    {"maxpd", 0x66, 1, 0x5f, 0, 0}, {"minss", 0xf3, 1, 0x5d, 0, 0}, {"maxss", 0xf3, 1, 0x5f, 0, 0},
    {"minsd", 0xf2, 1, 0x5d, 0, 0}, {"maxsd", 0xf2, 1, 0x5f, 0, 0},
    {"packsswb", 0x66, 1, 0x63, 0, 0}, {"packssdw", 0x66, 1, 0x6b, 0, 0}, {"packuswb", 0x66, 1, 0x67, 0, 0},
    {"packusdw", 0x66, 2, 0x2b, 0, 0}, {"pavgb", 0x66, 1, 0xe0, 0, 0}, {"pavgw", 0x66, 1, 0xe3, 0, 0},
    {"pmulhuw", 0x66, 1, 0xe4, 0, 0}, {"pmulhw", 0x66, 1, 0xe5, 0, 0}, {"pmuludq", 0x66, 1, 0xf4, 0, 0},
    {"pmuldq", 0x66, 2, 0x28, 0, 0}, {"pmaddwd", 0x66, 1, 0xf5, 0, 0}, {"pmaddubsw", 0x66, 2, 0x04, 0, 0},
    {"pmulhrsw", 0x66, 2, 0x0b, 0, 0}, {"psadbw", 0x66, 1, 0xf6, 0, 0}, {"mpsadbw", 0x66, 3, 0x42, 0, XF_IMM},
    {"paddsb", 0x66, 1, 0xec, 0, 0}, {"paddsw", 0x66, 1, 0xed, 0, 0}, {"paddusb", 0x66, 1, 0xdc, 0, 0},
    {"paddusw", 0x66, 1, 0xdd, 0, 0}, {"psubsb", 0x66, 1, 0xe8, 0, 0}, {"psubsw", 0x66, 1, 0xe9, 0, 0},
    {"psubusb", 0x66, 1, 0xd8, 0, 0}, {"psubusw", 0x66, 1, 0xd9, 0, 0},
    {"addsubps", 0xf2, 1, 0xd0, 0, 0}, {"addsubpd", 0x66, 1, 0xd0, 0, 0}, {"haddps", 0xf2, 1, 0x7c, 0, 0},
    {"haddpd", 0x66, 1, 0x7c, 0, 0}, {"hsubps", 0xf2, 1, 0x7d, 0, 0}, {"hsubpd", 0x66, 1, 0x7d, 0, 0},
    {"phaddw", 0x66, 2, 0x01, 0, 0}, {"phaddd", 0x66, 2, 0x02, 0, 0}, {"phaddsw", 0x66, 2, 0x03, 0, 0},
    {"phsubw", 0x66, 2, 0x05, 0, 0}, {"phsubd", 0x66, 2, 0x06, 0, 0}, {"phsubsw", 0x66, 2, 0x07, 0, 0},
    {"pshufb", 0x66, 2, 0x00, 0, 0}, {"psignb", 0x66, 2, 0x08, 0, 0}, {"psignw", 0x66, 2, 0x09, 0, 0},
    {"psignd", 0x66, 2, 0x0a, 0, 0}, {"dpps", 0x66, 3, 0x40, 0, XF_IMM}, {"dppd", 0x66, 3, 0x41, 0, XF_IMM},
    {"insertps", 0x66, 3, 0x21, 0, XF_IMM}, {"cmpps", 0, 1, 0xc2, 0, XF_IMM}, {"cmppd", 0x66, 1, 0xc2, 0, XF_IMM},
    {"cmpss", 0xf3, 1, 0xc2, 0, XF_IMM}, {"cmpsd", 0xf2, 1, 0xc2, 0, XF_IMM},
    {"roundss", 0x66, 3, 0x0a, 0, XF_IMM}, {"roundsd", 0x66, 3, 0x0b, 0, XF_IMM},
    {"rcpss", 0xf3, 1, 0x53, 0, 0}, {"rsqrtss", 0xf3, 1, 0x52, 0, 0},
    {"aesenc", 0x66, 2, 0xdc, 0, 0}, {"aesenclast", 0x66, 2, 0xdd, 0, 0}, {"aesdec", 0x66, 2, 0xde, 0, 0},
    {"aesdeclast", 0x66, 2, 0xdf, 0, 0}, {"pclmulqdq", 0x66, 3, 0x44, 0, XF_IMM},
    {"vpermilps", 0x66, 2, 0x0c, 0, XF_VEX}, {"vpermilpd", 0x66, 2, 0x0d, 0, XF_VEX},
    {"vpermps", 0x66, 2, 0x16, 0, XF_VEX}, {"vpermd", 0x66, 2, 0x36, 0, XF_VEX},
    // one source
    {"rcpps", 0, 1, 0x53, 0, XF_UN}, {"rsqrtps", 0, 1, 0x52, 0, XF_UN}, {"pabsb", 0x66, 2, 0x1c, 0, XF_UN},
    {"pabsw", 0x66, 2, 0x1d, 0, XF_UN}, {"pabsd", 0x66, 2, 0x1e, 0, XF_UN}, {"phminposuw", 0x66, 2, 0x41, 0, XF_UN},
    {"pmovsxbw", 0x66, 2, 0x20, 0, XF_UN}, {"pmovsxbd", 0x66, 2, 0x21, 0, XF_UN}, {"pmovsxbq", 0x66, 2, 0x22, 0, XF_UN},
    {"pmovsxwd", 0x66, 2, 0x23, 0, XF_UN}, {"pmovsxwq", 0x66, 2, 0x24, 0, XF_UN}, {"pmovsxdq", 0x66, 2, 0x25, 0, XF_UN},
    {"pmovzxbw", 0x66, 2, 0x30, 0, XF_UN}, {"pmovzxbd", 0x66, 2, 0x31, 0, XF_UN}, {"pmovzxbq", 0x66, 2, 0x32, 0, XF_UN},
    {"pmovzxwd", 0x66, 2, 0x33, 0, XF_UN}, {"pmovzxwq", 0x66, 2, 0x34, 0, XF_UN}, {"pmovzxdq", 0x66, 2, 0x35, 0, XF_UN},
    {"roundps", 0x66, 3, 0x08, 0, XF_UN | XF_IMM}, {"roundpd", 0x66, 3, 0x09, 0, XF_UN | XF_IMM},
    {"cvtps2dq", 0x66, 1, 0x5b, 0, XF_UN}, {"cvtpd2dq", 0xf2, 1, 0xe6, 0, XF_UN}, {"cvttpd2dq", 0x66, 1, 0xe6, 0, XF_UN},
    {"cvtdq2pd", 0xf3, 1, 0xe6, 0, XF_UN}, {"cvtpd2ps", 0x66, 1, 0x5a, 0, XF_UN}, {"cvtps2pd", 0, 1, 0x5a, 0, XF_UN},
    {"cvtdq2ps", 0, 1, 0x5b, 0, XF_UN}, {"cvttps2dq", 0xf3, 1, 0x5b, 0, XF_UN},
    {"aesimc", 0x66, 2, 0xdb, 0, XF_UN}, {"aeskeygenassist", 0x66, 3, 0xdf, 0, XF_UN | XF_IMM},
    {"vpermq", 0x66, 3, 0x00, 0, XF_UN | XF_IMM | XF_VEX | XF_W}, {"vpermpd", 0x66, 3, 0x01, 0, XF_UN | XF_IMM | XF_VEX | XF_W},
    // integer results
    {"movmskps", 0, 1, 0x50, 0, XF_GPRD}, {"movmskpd", 0x66, 1, 0x50, 0, XF_GPRD},
    {"pmovmskb", 0x66, 1, 0xd7, 0, XF_GPRD}, {"cvtss2si", 0xf3, 1, 0x2d, 0, XF_GPRD},
    {"cvtsd2si", 0xf2, 1, 0x2d, 0, XF_GPRD}, {"cvttss2si", 0xf3, 1, 0x2c, 0, XF_GPRD},
    {"cvttsd2si", 0xf2, 1, 0x2c, 0, XF_GPRD}, {"pextrw", 0x66, 1, 0xc5, 0, XF_GPRD | XF_IMM},
    {"pextrb", 0x66, 3, 0x14, 0, XF_GPRD | XF_REV | XF_IMM}, {"pextrd", 0x66, 3, 0x16, 0, XF_GPRD | XF_REV | XF_IMM},
    {"pextrq", 0x66, 3, 0x16, 0, XF_GPRD | XF_REV | XF_IMM}, {"extractps", 0x66, 3, 0x17, 0, XF_GPRD | XF_REV | XF_IMM},
    // an integer second source
    {"pinsrb", 0x66, 3, 0x20, 0, XF_GPRS | XF_IMM}, {"pinsrw", 0x66, 1, 0xc4, 0, XF_GPRS | XF_IMM},
    {"pinsrd", 0x66, 3, 0x22, 0, XF_GPRS | XF_IMM}, {"pinsrq", 0x66, 3, 0x22, 0, XF_GPRS | XF_IMM},
    {"cvtsi2ss", 0xf3, 1, 0x2a, 0, XF_GPRS}, {"cvtsi2sd", 0xf2, 1, 0x2a, 0, XF_GPRS},
    // flags: 1 where the condition holds
    {"ptestz", 0x66, 2, 0x17, 4, XF_FLAGS}, {"ptestc", 0x66, 2, 0x17, 2, XF_FLAGS},
    {"ptestnzc", 0x66, 2, 0x17, 7, XF_FLAGS},
    {"vtestzps", 0x66, 2, 0x0e, 4, XF_FLAGS | XF_VEX}, {"vtestcps", 0x66, 2, 0x0e, 2, XF_FLAGS | XF_VEX},
    {"vtestnzcps", 0x66, 2, 0x0e, 7, XF_FLAGS | XF_VEX},
    {"vtestzpd", 0x66, 2, 0x0f, 4, XF_FLAGS | XF_VEX}, {"vtestcpd", 0x66, 2, 0x0f, 2, XF_FLAGS | XF_VEX},
    {"vtestnzcpd", 0x66, 2, 0x0f, 7, XF_FLAGS | XF_VEX},
    {"pcmpistri", 0x66, 3, 0x63, 0, XF_IMM | XF_ECX}, {"pcmpistrm", 0x66, 3, 0x62, 0, XF_IMM | XF_XMM0},
    {"pcmpistria", 0x66, 3, 0x63, 7, XF_IMM | XF_FLAGS}, {"pcmpistric", 0x66, 3, 0x63, 2, XF_IMM | XF_FLAGS},
    {"pcmpistrio", 0x66, 3, 0x63, 0, XF_IMM | XF_FLAGS}, {"pcmpistris", 0x66, 3, 0x63, 8, XF_IMM | XF_FLAGS},
    {"pcmpistriz", 0x66, 3, 0x63, 4, XF_IMM | XF_FLAGS},
};

static b32 av_isterm_(u8 op) { return op >= O_JMP; }

// whether an instruction's b is a value (else a label, or unused)
static b32 av_bval_(u8 op)
{
    return op == O_BIN || op == O_CMP || op == O_STORE || op == O_COPYMEM || op == O_SELECT || op == O_VOP;
}

#define IDX(id) ((id) & 0xffffff)
#define TAG(id) ((i32)((u32)(id) >> 24))

static i32 av_newval_(av_fn *f, av_type t, u8 kind)
{
    if (f->nvals >= 0xffffff) {
        av_ferr_(f, "too many values in one function");
        return 0;
    }
    av_value *v = PUSH(f->m, f->vals, f->nvals, f->cvals);
    v->type = t;
    v->kind = kind;
    if (t == AV_I128) f->has128 = 1;
    return f->nvals - 1;
}

static av_val av_mkh_(av_fn *f, i32 idx)
{
    av_val v = {idx ? (f->tag << 24) | idx : 0};
    return v;
}

// Validate a handle; 0 (after reporting) if it is bad.
static i32 av_use_(av_fn *f, av_val v, char const *what)
{
    i32 i = IDX(v.id);
    if (!v.id) {
        av_ferr_(f, "%s: missing value", what);
        return 0;
    }
    if (TAG(v.id) != f->tag || i <= 0 || i >= f->nvals) {
        av_ferr_(f, "%s: value handle %d does not belong to this function",
                 what, v.id);
        return 0;
    }
    if (f->vals[i].kind == V_NONE) return 0;  // already reported
    return i;
}

static i32 av_uselabel_(av_fn *f, av_label l, char const *what)
{
    i32 i = IDX(l.id);
    if (TAG(l.id) != f->tag || i <= 0 || i >= f->nlbls) {
        av_ferr_(f, "%s: label handle %d does not belong to this function",
                 what, l.id);
        return 0;
    }
    return i;
}

static i32 av_dummy_(av_fn *f, av_type t)
{
    return av_newval_(f, t, V_NONE);
}

static av_ins *av_emit_(av_fn *f, u8 op)
{
    if (f->dead) {
        av_zero_(&f->scratch, (iz)sizeof(f->scratch));
        return &f->scratch;
    }
    av_ins *in = PUSH(f->m, f->ins, f->nins, f->cins);
    av_zero_(in, (iz)sizeof(*in));
    in->op   = op;
    in->line = f->line;
    in->col  = (i16)(f->col > 32767 ? 32767 : f->col < 0 ? 0 : f->col);
    in->file = (i16)f->file;
    if (av_isterm_(op)) f->dead = 1;
    return in;
}

static av_type av_vtype_(av_fn *f, i32 v)
{
    return f->vals[v].type;
}

#define FGUARD(f, r) \
    if (!(f)) return r; \
    GUARD((f)->m, r)

av_fn *av_func(av_module *m, av_str name, av_type ret)
{
    GUARD(m, 0);
    av_fn *f = NEW(m, 1, av_fn);
    f->m = m;
    f->tag = m->nfntags++ % 127 + 1;
    f->file = f->declfile = m->curfile;
    av_newval_(f, AV_VOID, V_NONE);       // value 0: none
    *PUSH(m, f->lbl, f->nlbls, f->clbls) = 0;   // label 0: entry
    i32 s;
    if (!av_define_(m, name, SK_FUNC, &s)) {
        s = av_intern_(m, av_goodname_(name) ? name : S("?"));
        f->sym = s;
        return f;   // detached
    }
    f->sym = s;
    m->syms[s].fn = f;
    if (ret != AV_VOID && !av_validtype_(m, ret)) {
        av_ferr_(f, "bad return type %d", ret);
        ret = AV_VOID;
    }
    f->ret = ret;
    if (m->lastfn) m->lastfn->next = f;
    else m->fns = f;
    m->lastfn = f;
    return f;
}

static i32 av_newslot_(av_fn *f, av_type t)
{
    av_slot *s = PUSH(f->m, f->slots, f->nslots, f->cslots);
    av_tinfo *ti = av_ti_(f->m, t);
    s->type  = t;
    s->size  = (ti->size + 7) & -8;
    s->align = ti->align < 8 ? 8 : ti->align;
    if (s->align > 16) {
        av_ferr_(f, "stack object alignment %d is above 16", ti->align);
        s->align = 16;
    }
    return f->nslots - 1;
}

av_val av_param(av_fn *f, av_type t)
{
    FGUARD(f, AV_NONE);
    if (!av_validtype_(f->m, t) || t == AV_VALIST) {
        av_ferr_(f, "bad parameter type %d", t);
        return av_mkh_(f, av_dummy_(f, AV_I32));
    }
    i32 v;
    if (av_isagg_(t)) {
        v = av_newval_(f, t, V_SLOT);
        f->vals[v].ref = av_newslot_(f, t);
        f->slots[f->vals[v].ref].param = f->nparams + 1;
    } else {
        v = av_newval_(f, t, V_REG);
    }
    f->vals[v].flags |= VF_PARAM;
    *PUSH(f->m, f->params, f->nparams, f->cparams) = v;
    return av_mkh_(f, v);
}

av_val av_chain(av_fn *f)
{
    FGUARD(f, AV_NONE);
    for (i32 p = 0; p < f->nparams; p++) {
        if (f->vals[f->params[p]].flags & VF_CHAIN) return av_mkh_(f, f->params[p]);
    }
    i32 v = av_newval_(f, AV_PTR, V_REG);
    f->vals[v].flags |= VF_PARAM | VF_CHAIN;
    *PUSH(f->m, f->params, f->nparams, f->cparams) = v;
    return av_mkh_(f, v);
}

void av_variadic(av_fn *f)
{
    if (f) f->variadic = 1;
}

static i64 av_canon_(av_type t, i64 v)
{
    switch (t) {
    case AV_I8:  return (i8)v;
    case AV_U8:  return (u8)v;
    case AV_I16: return (i16)v;
    case AV_U16: return (u16)v;
    case AV_I32: return (i32)v;
    default:     return v;
    }
}

static i32 av_intval_(av_fn *f, av_type t, i64 v)
{
    i32 r = av_newval_(f, t, V_INT);
    f->vals[r].imm = av_canon_(t, v);
    return r;
}

av_val av_int(av_fn *f, av_type t, int64_t v)
{
    FGUARD(f, AV_NONE);
    if (!av_isint_(t)) {
        av_ferr_(f, "av_int: %T is not an integer type", t);
        return av_mkh_(f, av_dummy_(f, AV_I32));
    }
    return av_mkh_(f, av_intval_(f, t, v));
}

av_val av_float80(av_fn *f, uint64_t mant, uint16_t se)
{
    FGUARD(f, AV_NONE);
    i32 r = av_newval_(f, AV_F80, V_FLT);
    f->vals[r].imm = (i64)mant;
    f->vals[r].ref = se;
    return av_mkh_(f, r);
}

av_val av_float(av_fn *f, av_type t, double v)
{
    FGUARD(f, AV_NONE);
    if (t == AV_F80) {
        u64 mant;
        u16 se;
        av_tof80_(v, &mant, &se);
        i32 r = av_newval_(f, AV_F80, V_FLT);
        f->vals[r].imm = (i64)mant;
        f->vals[r].ref = se;
        return av_mkh_(f, r);
    }
    if (!av_isflt_(t)) {
        av_ferr_(f, "av_float: %T is not a float type", t);
        return av_mkh_(f, av_dummy_(f, AV_F64));
    }
    i32 r = av_newval_(f, t, V_FLT);
    if (t == AV_F32) {
        float x = (float)v;
        u32 u;
        av_cpy_(&u, &x, 4);
        f->vals[r].imm = u;
    } else {
        u64 u;
        av_cpy_(&u, &v, 8);
        f->vals[r].imm = (i64)u;
    }
    return av_mkh_(f, r);
}

av_val av_sym(av_fn *f, av_str name)
{
    FGUARD(f, AV_NONE);
    if (!av_goodname_(name)) {
        av_ferr_(f, "av_sym: bad symbol name");
        return av_mkh_(f, av_dummy_(f, AV_PTR));
    }
    i32 r = av_newval_(f, AV_PTR, V_SYM);
    f->vals[r].ref = av_intern_(f->m, name);
    f->m->syms[f->vals[r].ref].used = 1;
    return av_mkh_(f, r);
}

av_val av_string(av_fn *f, av_str s)
{
    FGUARD(f, AV_NONE);
    av_module *m = f->m;
    if (s.len < 0 || (s.len && !s.data)) {
        av_ferr_(f, "av_string: bad string");
        return av_mkh_(f, av_dummy_(f, AV_PTR));
    }
    av_buf nb = {0};
    av_fmt_(m, &nb, ".Lstr.%d", m->nanon++);
    av_str name = {(char *)nb.data, nb.len};
    i32 sym;
    av_define_(m, name, SK_DATA, &sym);
    av_data *d = NEW(m, 1, av_data);
    d->m = m;
    d->sym = sym;
    d->align = 1;
    d->nonzero = 1;
    av_put_(m, &d->bytes, s.data, s.len);
    av_put1_(m, &d->bytes, 0);
    m->syms[sym].data  = d;
    m->syms[sym].flags = AV_STATIC | AV_RDONLY;
    m->syms[sym].used  = 1;
    if (m->lastdata) m->lastdata->next = d;
    else m->datas = d;
    m->lastdata = d;
    i32 r = av_newval_(f, AV_PTR, V_SYM);
    f->vals[r].ref = sym;
    return av_mkh_(f, r);
}

av_val av_var(av_fn *f, av_type t)
{
    FGUARD(f, AV_NONE);
    if (!av_validtype_(f->m, t) || av_isagg_(t)) {
        av_ferr_(f, "av_var: %T is not a scalar type (use av_local for aggregates)", t);
        return av_mkh_(f, av_dummy_(f, AV_I32));
    }
    return av_mkh_(f, av_newval_(f, t, V_REG));
}

static b32 av_compat_(av_type a, av_type b)
{
    return a == b || (a == AV_PTR && b == AV_I64) || (a == AV_I64 && b == AV_PTR);
}

void av_set(av_fn *f, av_val var, av_val v)
{
    FGUARD(f, );
    i32 d = av_use_(f, var, "av_set");
    i32 s = av_use_(f, v, "av_set");
    if (!d || !s) return;
    if (f->vals[d].kind != V_REG) {
        av_ferr_(f, "av_set: target is a constant or address, not a variable");
        return;
    }
    if (!av_compat_(av_vtype_(f, d), av_vtype_(f, s))) {
        av_ferr_(f, "av_set: assigning %T to a %T variable",
                 av_vtype_(f, s), av_vtype_(f, d));
        return;
    }
    av_ins *in = av_emit_(f, O_COPY);
    in->type = av_vtype_(f, d);
    in->dst  = d;
    in->a    = s;
}

void av_undef(av_fn *f, av_val var)   // a copy of value 0: nothing
{
    FGUARD(f, );
    i32 d = av_use_(f, var, "av_undef");
    if (!d || f->vals[d].kind != V_REG) return;
    av_type t = av_vtype_(f, d);
    if (t == AV_F80 || t == AV_I128 || av_isagg_(t)) return;
    av_ins *in = av_emit_(f, O_COPY);
    in->type = av_vtype_(f, d);
    in->dst  = d;
}

av_val av_local(av_fn *f, av_type t)
{
    FGUARD(f, AV_NONE);
    if (!av_validtype_(f->m, t)) {
        av_ferr_(f, "av_local: bad type %d", t);
        return av_mkh_(f, av_dummy_(f, AV_PTR));
    }
    i32 r = av_newval_(f, AV_PTR, V_SLOT);
    f->vals[r].ref = av_newslot_(f, t);
    return av_mkh_(f, r);
}

static b32 av_isaddr_(av_type t) { return t == AV_PTR || t == AV_I64; }

static i32 av_cast_(av_fn *f, u8 kind, av_type t, i32 v);
static i32 av_addrarg_(av_fn *f, av_val a, char const *what);

av_val av_alloca(av_fn *f, av_val size, int32_t align)
{
    FGUARD(f, AV_NONE);
    i32 s = av_use_(f, size, "av_alloca");
    if (!s) return av_mkh_(f, av_dummy_(f, AV_PTR));
    if (!av_isint_(av_vtype_(f, s))) {
        av_ferr_(f, "av_alloca: size must be an integer");
        return av_mkh_(f, av_dummy_(f, AV_PTR));
    }
    if (align <= 0 || (align & (align-1)) || align > 16) {
        av_ferr_(f, "av_alloca: alignment %d not a power of two up to 16", align);
    }
    if (!av_is64_(av_vtype_(f, s))) s = av_cast_(f, K_UNSIGNED, AV_I64, s);
    i32 r = av_newval_(f, AV_PTR, V_REG);
    f->hasframe = 1;   // what it allocates may be passed on: no tail calls
    av_ins *in = av_emit_(f, O_ALLOCA);
    in->type = AV_PTR;
    in->dst  = r;
    in->a    = s;
    in->imm  = align;
    return av_mkh_(f, r);
}

av_val av_stacksave(av_fn *f)
{
    FGUARD(f, AV_NONE);
    i32 r = av_newval_(f, AV_PTR, V_REG);
    av_ins *in = av_emit_(f, O_SPSAVE);
    in->type = AV_PTR;
    in->dst  = r;
    return av_mkh_(f, r);
}

static av_val av_frameop_(av_fn *f, u8 sub, int32_t level)
{
    FGUARD(f, AV_NONE);
    i32 r = av_newval_(f, AV_PTR, V_REG);
    av_ins *in = av_emit_(f, O_SPSAVE);
    in->type = AV_PTR;
    in->dst  = r;
    in->sub  = sub;
    in->imm  = level < 0 ? 0 : level;
    f->hasframe = 1;
    return av_mkh_(f, r);
}

av_val av_frameaddr(av_fn *f, int32_t level) { return av_frameop_(f, 1, level); }
av_val av_retaddr(av_fn *f, int32_t level) { return av_frameop_(f, 2, level); }

void av_stackrestore(av_fn *f, av_val saved)
{
    FGUARD(f, );
    i32 s = av_addrarg_(f, saved, "av_stackrestore");
    if (!s) return;
    av_ins *in = av_emit_(f, O_SPRESTORE);
    in->a = s;
}

void av_name(av_fn *f, av_val v, av_str name)
{
    FGUARD(f, );
    i32 i = av_use_(f, v, "av_name");
    if (!i) return;
    f->vals[i].name   = av_strdup_(f->m, name);
    f->vals[i].flags |= VF_NAMED;
    if (f->vals[i].kind == V_SLOT && !f->vals[i].imm) {
        f->slots[f->vals[i].ref].name = f->vals[i].name;
    }
}

void av_dt_value(av_fn *f, av_val v, av_dtype t)
{
    FGUARD(f, );
    i32 i = av_use_(f, v, "av_dt_value");
    if (i && av_gooddt_(f->m, t)) f->vals[i].dt = t;
}

void av_dt_return(av_fn *f, av_dtype t)
{
    if (f && av_gooddt_(f->m, t)) f->retdt = t;
}

av_type av_typeof(av_fn *f, av_val v)
{
    if (!f) return AV_VOID;
    i32 i = IDX(v.id);
    if (TAG(v.id) != f->tag || i <= 0 || i >= f->nvals) return AV_VOID;
    return f->vals[i].type;
}

// Arithmetic

static char const *av_binname_[] = {
    "add", "sub", "mul", "div", "udiv", "rem", "urem", "and", "or", "xor",
    "shl", "shr", "ushr", "neg", "not", "umulh", "ctz", "clz", "bswap",
    "popcount", "sqrt", "fabs", "floor", "ceil", "trunc", "round", "rint",
    "min", "max", "copysign", "fma",
};

static i32 av_bin_(av_fn *f, u8 op, i32 a, i32 b)
{
    char const *name = av_binname_[op];
    av_type ta = av_vtype_(f, a), tb = av_vtype_(f, b), t = ta;
    if (av_isagg_(ta) || av_isagg_(tb) || ta == AV_VOID || tb == AV_VOID || av_isvec_(ta) || av_isvec_(tb)) {
        av_ferr_(f, "%s: operands must be scalars, not %T and %T", name, ta, tb);
        return av_dummy_(f, AV_I32);
    }
    if (op == B_SHL || op == B_SHR || op == B_USHR) {
        if (!av_isint_(ta) || !av_isint_(tb)) {
            av_ferr_(f, "%s: operands must be integers", name);
            return av_dummy_(f, ta);
        }
    } else if (ta != tb) {
        if (av_compat_(ta, tb) && (op == B_ADD || op == B_SUB)) {
            t = AV_PTR;
        } else if (av_compat_(ta, tb)) {
            t = AV_I64;
        } else {
            av_ferr_(f, "%s: type mismatch, %T and %T", name, ta, tb);
            return av_dummy_(f, ta);
        }
    } else if (op == B_SUB && ta == AV_PTR) {
        t = AV_I64;
    }
    if (av_isfp_(t) && op != B_ADD && op != B_SUB && op != B_MUL && op != B_DIV
            && op != B_MIN && op != B_MAX && op != B_COPYSIGN) {
        av_ferr_(f, "%s: not defined on %T", name, t);
        return av_dummy_(f, t);
    }
    // fold addresses plus constants
    av_value *va = &f->vals[a], *vb = &f->vals[b];
    if (op == B_ADD || op == B_SUB) {
        if ((va->kind == V_SLOT || va->kind == V_SYM) && !av_isagg_(va->type)
                && vb->kind == V_INT) {
            i32 r = av_newval_(f, AV_PTR, va->kind);
            va = &f->vals[a];
            vb = &f->vals[b];
            f->vals[r].ref = va->ref;
            f->vals[r].imm = op == B_ADD ? va->imm + vb->imm : va->imm - vb->imm;
            return r;
        }
        if (op == B_ADD && (vb->kind == V_SLOT || vb->kind == V_SYM)
                && !av_isagg_(vb->type) && va->kind == V_INT) {
            i32 r = av_newval_(f, AV_PTR, vb->kind);
            va = &f->vals[a];
            vb = &f->vals[b];
            f->vals[r].ref = vb->ref;
            f->vals[r].imm = vb->imm + va->imm;
            return r;
        }
    }
    i32 r = av_newval_(f, t, V_REG);
    av_ins *in = av_emit_(f, O_BIN);
    in->sub  = op;
    in->type = t;
    in->dst  = r;
    in->a    = a;
    in->b    = b;
    return r;
}

static b32 av_isvecval_(av_fn *f, i32 v);
static i32 av_vbin_(av_fn *f, u8 op, i32 a, i32 b, char const *name);
static i32 av_vun_(av_fn *f, u8 op, i32 a, char const *name);
static i32 av_vop_(av_fn *f, u8 sub, av_type t, i32 a, i32 b, i32 c, i64 imm);
static i32 av_vcmp_(av_fn *f, i32 op, i32 a, i32 b);
static i32 av_vcast_(av_fn *f, u8 kind, av_type t, i32 a);
static i32 av_vconst_(av_fn *f, av_type t, void const *bytes);

static av_val av_binop_(av_fn *f, u8 op, av_val a, av_val b)
{
    FGUARD(f, AV_NONE);
    i32 x = av_use_(f, a, av_binname_[op]);
    i32 y = av_use_(f, b, av_binname_[op]);
    if (!x || !y) return av_mkh_(f, av_dummy_(f, x ? av_vtype_(f, x) : AV_I32));
    if (av_isvecval_(f, x) || av_isvecval_(f, y)) return av_mkh_(f, av_vbin_(f, op, x, y, av_binname_[op]));
    return av_mkh_(f, av_bin_(f, op, x, y));
}

av_val av_add(av_fn *f, av_val a, av_val b)  { return av_binop_(f, B_ADD, a, b); }
av_val av_sub(av_fn *f, av_val a, av_val b)  { return av_binop_(f, B_SUB, a, b); }
av_val av_mul(av_fn *f, av_val a, av_val b)  { return av_binop_(f, B_MUL, a, b); }
av_val av_div(av_fn *f, av_val a, av_val b)  { return av_binop_(f, B_DIV, a, b); }
av_val av_udiv(av_fn *f, av_val a, av_val b) { return av_binop_(f, B_UDIV, a, b); }
av_val av_rem(av_fn *f, av_val a, av_val b)  { return av_binop_(f, B_REM, a, b); }
av_val av_urem(av_fn *f, av_val a, av_val b) { return av_binop_(f, B_UREM, a, b); }
av_val av_and(av_fn *f, av_val a, av_val b)  { return av_binop_(f, B_AND, a, b); }
av_val av_or(av_fn *f, av_val a, av_val b)   { return av_binop_(f, B_OR, a, b); }
av_val av_xor(av_fn *f, av_val a, av_val b)  { return av_binop_(f, B_XOR, a, b); }
av_val av_shl(av_fn *f, av_val a, av_val b)  { return av_binop_(f, B_SHL, a, b); }
av_val av_shr(av_fn *f, av_val a, av_val b)  { return av_binop_(f, B_SHR, a, b); }
av_val av_ushr(av_fn *f, av_val a, av_val b) { return av_binop_(f, B_USHR, a, b); }

static av_val av_unop_(av_fn *f, u8 op, av_val a)
{
    FGUARD(f, AV_NONE);
    i32 x = av_use_(f, a, av_binname_[op]);
    if (!x) return av_mkh_(f, av_dummy_(f, AV_I32));
    av_type t = av_vtype_(f, x);
    if (av_isvecval_(f, x) && (op == U_NEG || op == U_NOT || op >= U_SQRT)) {
        return av_mkh_(f, av_vun_(f, op == U_NEG ? VO_NEG : op == U_NOT ? VO_NOT : (u8)(VO_SQRT + op - U_SQRT),
                                  x, av_binname_[op]));
    }
    if (op >= U_SQRT ? !av_isfp_(t) : op >= U_CTZ ? t != AV_I32 && t != AV_I64
            : !(av_isint_(t) || (op == U_NEG && av_isfp_(t)))) {
        av_ferr_(f, "%s: not defined on %T", av_binname_[op], t);
        return av_mkh_(f, av_dummy_(f, t));
    }
    if (op >= U_POPCNT) f->hascpuops = 1;
    i32 r = av_newval_(f, t, V_REG);
    av_ins *in = av_emit_(f, O_UN);
    in->sub  = op;
    in->type = t;
    in->dst  = r;
    in->a    = x;
    return av_mkh_(f, r);
}

av_val av_neg(av_fn *f, av_val a) { return av_unop_(f, U_NEG, a); }
av_val av_not(av_fn *f, av_val a) { return av_unop_(f, U_NOT, a); }
av_val av_ctz(av_fn *f, av_val a) { return av_unop_(f, U_CTZ, a); }
av_val av_clz(av_fn *f, av_val a) { return av_unop_(f, U_CLZ, a); }
av_val av_bswap(av_fn *f, av_val a) { return av_unop_(f, U_BSWAP, a); }

av_val av_popcount(av_fn *f, av_val a) { return av_unop_(f, U_POPCNT, a); }
av_val av_sqrt(av_fn *f, av_val a)     { return av_unop_(f, U_SQRT, a); }
av_val av_fabs(av_fn *f, av_val a)     { return av_unop_(f, U_FABS, a); }
av_val av_floor(av_fn *f, av_val a)    { return av_unop_(f, U_FLOOR, a); }
av_val av_ceil(av_fn *f, av_val a)     { return av_unop_(f, U_CEIL, a); }
av_val av_trunc(av_fn *f, av_val a)    { return av_unop_(f, U_TRUNC, a); }
av_val av_round(av_fn *f, av_val a)    { return av_unop_(f, U_ROUND, a); }
av_val av_rint(av_fn *f, av_val a)     { return av_unop_(f, U_RINT, a); }

static i32 av_cmp_(av_fn *f, i32 op, i32 a, i32 b);

// Float min, max and copysign are operations; integer min and max are a
// compare and a select.
static av_val av_minmax_(av_fn *f, u8 op, b32 uns, av_val a, av_val b)
{
    static char const *names[] = {"av_min", "av_max", "av_umin", "av_umax"};
    char const *name = names[(op == B_MAX) + 2*uns];
    FGUARD(f, AV_NONE);
    i32 x = av_use_(f, a, name), y = av_use_(f, b, name);
    if (!x || !y) return av_mkh_(f, av_dummy_(f, x ? av_vtype_(f, x) : AV_I32));
    av_type t = av_vtype_(f, x);
    if (av_isvecval_(f, x) || av_isvecval_(f, y)) {
        if (uns && av_isvec_(t) && av_isflt_(av_vlane_(t))) {
            av_ferr_(f, "%s: not defined on %T", name, t);
            return av_mkh_(f, av_dummy_(f, t));
        }
        return av_mkh_(f, av_vbin_(f, (u8)((op == B_MAX) + 2*uns + VO_MIN), x, y, name));
    }
    if (!av_compat_(t, av_vtype_(f, y)) || !(av_isint_(t) || (av_isfp_(t) && !uns)) || t == AV_I128) {
        av_ferr_(f, "%s: not defined on %T and %T", name, t, av_vtype_(f, y));
        return av_mkh_(f, av_dummy_(f, t));
    }
    if (av_isfp_(t)) {
        f->hascpuops = 1;
        return av_mkh_(f, av_bin_(f, op, x, y));
    }
    i32 c = av_cmp_(f, op == B_MIN ? (uns ? AV_ULT : AV_LT) : (uns ? AV_UGT : AV_GT), x, y);
    if (t == AV_PTR || av_vtype_(f, y) == AV_PTR) t = AV_PTR;
    i32 r = av_newval_(f, t, V_REG);
    av_ins *in = av_emit_(f, O_SELECT);
    in->type = t;
    in->dst  = r;
    in->idx  = c;
    in->a    = x;
    in->b    = y;
    return av_mkh_(f, r);
}

av_val av_min(av_fn *f, av_val a, av_val b)  { return av_minmax_(f, B_MIN, 0, a, b); }
av_val av_max(av_fn *f, av_val a, av_val b)  { return av_minmax_(f, B_MAX, 0, a, b); }
av_val av_umin(av_fn *f, av_val a, av_val b) { return av_minmax_(f, B_MIN, 1, a, b); }
av_val av_umax(av_fn *f, av_val a, av_val b) { return av_minmax_(f, B_MAX, 1, a, b); }

av_val av_copysign(av_fn *f, av_val a, av_val b)
{
    FGUARD(f, AV_NONE);
    i32 x = av_use_(f, a, "av_copysign"), y = av_use_(f, b, "av_copysign");
    if (!x || !y) return av_mkh_(f, av_dummy_(f, AV_F64));
    av_type t = av_vtype_(f, x);
    if (av_isvec_(t) && av_isflt_(av_vlane_(t)) && av_vtype_(f, y) == t) {   // (a & ~sign) | (b & sign)
        u8 sg[32], mg[32];
        i32 ls = av_lsize_(av_vlane_(t));
        for (i32 i = 0; i < 32; i++) {
            sg[i] = i % ls == ls - 1 ? 0x80 : 0;
            mg[i] = (u8)~sg[i];
        }
        i32 ma = av_vop_(f, VO_AND, t, x, av_vconst_(f, t, mg), 0, 0);
        i32 sb = av_vop_(f, VO_AND, t, y, av_vconst_(f, t, sg), 0, 0);
        return av_mkh_(f, av_vop_(f, VO_OR, t, ma, sb, 0, 0));
    }
    if (!av_isfp_(t) || av_vtype_(f, y) != t) {
        av_ferr_(f, "av_copysign: not defined on %T and %T", t, av_vtype_(f, y));
        return av_mkh_(f, av_dummy_(f, t));
    }
    f->hascpuops = 1;
    return av_mkh_(f, av_bin_(f, B_COPYSIGN, x, y));
}

av_val av_fma(av_fn *f, av_val a, av_val b, av_val c)
{
    FGUARD(f, AV_NONE);
    i32 x = av_use_(f, a, "av_fma"), y = av_use_(f, b, "av_fma"), z = av_use_(f, c, "av_fma");
    if (!x || !y || !z) return av_mkh_(f, av_dummy_(f, AV_F64));
    av_type t = av_vtype_(f, x);
    if (av_isvec_(t) && av_isflt_(av_vlane_(t)) && av_vtype_(f, y) == t && av_vtype_(f, z) == t) {
        return av_mkh_(f, av_vop_(f, VO_FMA, t, x, y, z, 0));
    }
    if (!av_isfp_(t) || av_vtype_(f, y) != t || av_vtype_(f, z) != t) {
        av_ferr_(f, "av_fma: not defined on %T, %T and %T", t, av_vtype_(f, y), av_vtype_(f, z));
        return av_mkh_(f, av_dummy_(f, t));
    }
    f->hascpuops = 1;
    i32 r = av_newval_(f, t, V_REG);
    av_ins *in = av_emit_(f, O_BIN);
    in->sub  = B_FMA;
    in->type = t;
    in->dst  = r;
    in->a    = x;
    in->b    = y;
    in->idx  = z;
    return av_mkh_(f, r);
}

static char const *av_cmpname_[] = {
    "eq", "ne", "lt", "le", "gt", "ge", "ult", "ule", "ugt", "uge", "ord", "uno",
    "addo", "uaddo", "subo", "mulo", "umulo",
};

static i32 av_cmp_(av_fn *f, i32 op, i32 a, i32 b)
{
    av_type ta = av_vtype_(f, a), tb = av_vtype_(f, b);
    if (!av_compat_(ta, tb) || av_isagg_(ta) || ta == AV_VOID || av_isvec_(ta)) {
        av_ferr_(f, "%s: cannot compare %T with %T", av_cmpname_[op], ta, tb);
        return av_dummy_(f, AV_I32);
    }
    if (av_isfp_(ta) ? (op >= AV_ULT && op <= AV_UGE) || op > AV_UNO : op == AV_ORD || op == AV_UNO) {
        av_ferr_(f, "%s: not defined on %T", av_cmpname_[op], ta);
        return av_dummy_(f, AV_I32);
    }
    i32 r = av_newval_(f, AV_I32, V_REG);
    av_ins *in = av_emit_(f, O_CMP);
    in->sub  = (u8)op;
    in->type = ta == AV_I64 ? tb : ta;
    in->dst  = r;
    in->a    = a;
    in->b    = b;
    return r;
}

av_val av_cmp(av_fn *f, int32_t op, av_val a, av_val b)
{
    FGUARD(f, AV_NONE);
    if (op < 0 || op > AV_UNO) {
        av_ferr_(f, "av_cmp: bad comparison %d", op);
        return av_mkh_(f, av_dummy_(f, AV_I32));
    }
    i32 x = av_use_(f, a, av_cmpname_[op]);
    i32 y = av_use_(f, b, av_cmpname_[op]);
    if (!x || !y) return av_mkh_(f, av_dummy_(f, AV_I32));
    if (av_isvecval_(f, x) || av_isvecval_(f, y)) return av_mkh_(f, av_vcmp_(f, op, x, y));
    return av_mkh_(f, av_cmp_(f, op, x, y));
}

av_val av_eq(av_fn *f, av_val a, av_val b)  { return av_cmp(f, AV_EQ, a, b); }
av_val av_ne(av_fn *f, av_val a, av_val b)  { return av_cmp(f, AV_NE, a, b); }
av_val av_lt(av_fn *f, av_val a, av_val b)  { return av_cmp(f, AV_LT, a, b); }
av_val av_le(av_fn *f, av_val a, av_val b)  { return av_cmp(f, AV_LE, a, b); }
av_val av_gt(av_fn *f, av_val a, av_val b)  { return av_cmp(f, AV_GT, a, b); }
av_val av_ge(av_fn *f, av_val a, av_val b)  { return av_cmp(f, AV_GE, a, b); }
av_val av_ult(av_fn *f, av_val a, av_val b) { return av_cmp(f, AV_ULT, a, b); }
av_val av_ule(av_fn *f, av_val a, av_val b) { return av_cmp(f, AV_ULE, a, b); }
av_val av_ugt(av_fn *f, av_val a, av_val b) { return av_cmp(f, AV_UGT, a, b); }
av_val av_uge(av_fn *f, av_val a, av_val b) { return av_cmp(f, AV_UGE, a, b); }

// Overflow checks: I32 and I64 compare with an internal comparison (the
// flag of the operation itself); small types compute exactly in I32 and
// check the range; I128 by the signs.
static av_val av_ovf_(av_fn *f, u8 op, b32 uns, av_val a, av_val b, av_val *ovf)
{
    static char const *names[] = {"av_addo", "av_subo", "av_mulo", "av_uaddo", "av_usubo", "av_umulo"};
    char const *name = names[(op == B_ADD ? 0 : op == B_SUB ? 1 : 2) + (uns ? 3 : 0)];
    if (ovf) *ovf = AV_NONE;
    FGUARD(f, AV_NONE);
    i32 x = av_use_(f, a, name), y = av_use_(f, b, name);
    if (!x || !y) {
        if (ovf) *ovf = av_mkh_(f, av_dummy_(f, AV_I32));
        return av_mkh_(f, av_dummy_(f, x ? av_vtype_(f, x) : AV_I32));
    }
    av_type t = av_vtype_(f, x);
    if (t == AV_PTR) t = AV_I64;
    if (!av_isint_(t) || !av_compat_(av_vtype_(f, x), av_vtype_(f, y))
            || (t == AV_I128 && op == B_MUL)) {
        av_ferr_(f, "%s: not defined on %T and %T", name, av_vtype_(f, x), av_vtype_(f, y));
        if (ovf) *ovf = av_mkh_(f, av_dummy_(f, AV_I32));
        return av_mkh_(f, av_dummy_(f, t));
    }
    i32 r, flag;
    if (t == AV_I32 || t == AV_I64) {
        r = av_bin_(f, op, x, y);
        u8 co = op == B_ADD ? (uns ? CO_UADDO : CO_ADDO) : op == B_SUB ? (uns ? AV_ULT : CO_SUBO)
              : uns ? CO_UMULO : CO_MULO;
        flag = av_cmp_(f, co, x, y);
    } else if (t != AV_I128) {   // exact in I32, then the range of t
        i32 wx = av_cast_(f, K_SIGNED, AV_I32, x), wy = av_cast_(f, K_SIGNED, AV_I32, y);
        i32 w = av_bin_(f, op, wx, wy);
        r = av_cast_(f, K_SIGNED, t, w);
        flag = av_cmp_(f, AV_NE, av_cast_(f, K_SIGNED, AV_I32, r), w);
    } else {
        r = av_bin_(f, op, x, y);
        i32 zero = av_intval_(f, t, 0);
        if (uns) {
            flag = av_cmp_(f, AV_ULT, op == B_ADD ? r : x, op == B_ADD ? x : y);
        } else {   // add: (x^r) & (y^r) < 0; sub: (x^y) & (x^r) < 0
            i32 xr = av_bin_(f, B_XOR, x, r);
            i32 k = op == B_ADD ? av_bin_(f, B_XOR, y, r) : av_bin_(f, B_XOR, x, y);
            flag = av_cmp_(f, AV_LT, av_bin_(f, B_AND, xr, k), zero);
        }
    }
    if (ovf) *ovf = av_mkh_(f, flag);
    return av_mkh_(f, r);
}

av_val av_addo(av_fn *f, av_val a, av_val b, av_val *o)  { return av_ovf_(f, B_ADD, 0, a, b, o); }
av_val av_subo(av_fn *f, av_val a, av_val b, av_val *o)  { return av_ovf_(f, B_SUB, 0, a, b, o); }
av_val av_mulo(av_fn *f, av_val a, av_val b, av_val *o)  { return av_ovf_(f, B_MUL, 0, a, b, o); }
av_val av_uaddo(av_fn *f, av_val a, av_val b, av_val *o) { return av_ovf_(f, B_ADD, 1, a, b, o); }
av_val av_usubo(av_fn *f, av_val a, av_val b, av_val *o) { return av_ovf_(f, B_SUB, 1, a, b, o); }
av_val av_umulo(av_fn *f, av_val a, av_val b, av_val *o) { return av_ovf_(f, B_MUL, 1, a, b, o); }

static i32 av_cast_(av_fn *f, u8 kind, av_type t, i32 v)
{
    av_type from = av_vtype_(f, v);
    static char const *names[] = {"av_cast", "av_ucast", "av_bitcast"};
    if (from == AV_VOID || av_isagg_(from) || t == AV_VOID || !av_validtype_(f->m, t)
            || av_isagg_(t) || av_isvec_(from) || av_isvec_(t)) {
        av_ferr_(f, "%s: cannot convert %T to %T", names[kind], from, t);
        return av_dummy_(f, av_validtype_(f->m, t) ? t : AV_I32);
    }
    if (kind == K_BITS && f->m->types[from].size != f->m->types[t].size) {
        av_ferr_(f, "av_bitcast: %T and %T differ in size", from, t);
        return av_dummy_(f, t);
    }
    i32 r = av_newval_(f, t, V_REG);
    av_ins *in = av_emit_(f, O_CAST);
    in->sub  = kind;
    in->type = t;
    in->dst  = r;
    in->a    = v;
    return r;
}

static av_val av_castop_(av_fn *f, u8 kind, av_type t, av_val v)
{
    FGUARD(f, AV_NONE);
    i32 x = av_use_(f, v, "cast");
    if (!x) return av_mkh_(f, av_dummy_(f, av_validtype_(f->m, t) ? t : AV_I32));
    if (av_isvecval_(f, x) || av_isvec_(t)) return av_mkh_(f, av_vcast_(f, kind, t, x));
    return av_mkh_(f, av_cast_(f, kind, t, x));
}

av_val av_cast(av_fn *f, av_type t, av_val v)    { return av_castop_(f, K_SIGNED, t, v); }
av_val av_ucast(av_fn *f, av_type t, av_val v)   { return av_castop_(f, K_UNSIGNED, t, v); }
av_val av_bitcast(av_fn *f, av_type t, av_val v) { return av_castop_(f, K_BITS, t, v); }

// Vectors

static i32 av_vop_(av_fn *f, u8 sub, av_type t, i32 a, i32 b, i32 c, i64 imm)
{
    i32 r = t ? av_newval_(f, t, V_REG) : 0;
    f->hasvec = 1;
    av_ins *in = av_emit_(f, O_VOP);
    in->sub  = sub;
    in->type = t;
    in->dst  = r;
    in->a    = a;
    in->b    = b;
    in->idx  = c;
    in->imm  = imm;
    return r;
}

// A constant vector of type t with these bytes (its lanes as in memory).
static i32 av_vconst_(av_fn *f, av_type t, void const *bytes)
{
    av_module *m = f->m;
    av_buf *vb = &m->vbytes;
    i32 n = av_vbytes_(t);
    if (vb->len > 0x7fffffff - 64) av_oom_(m);
    av_put_(m, vb, bytes, n);
    if (n == 16) av_putz_(m, vb, 16);   // every constant at a multiple of 32
    i32 r = av_newval_(f, t, V_VEC);
    f->vals[r].imm = vb->len - 32;
    return r;
}

static u8 const *av_vdata_(av_fn *f, i32 v) { return f->m->vbytes.data + f->vals[v].imm; }

static b32 av_isvecval_(av_fn *f, i32 v) { return av_isvec_(av_vtype_(f, v)); }

// whether scalar x can fill a lane of type e: an integer for an integer
// lane (its low bits), the same float type for a float lane
static b32 av_lanefits_(av_type e, av_type x)
{
    return av_isflt_(e) ? x == e : av_isint_(x) && x != AV_I128;
}

static b32 av_vcheck_(av_fn *f, i32 x, char const *what)
{
    if (av_isvecval_(f, x)) return 1;
    av_ferr_(f, "%s: %T is not a vector", what, av_vtype_(f, x));
    return 0;
}

// lane-wise binary operations (B_*), min and max (VO_MIN...)
static i32 av_vbin_(av_fn *f, u8 op, i32 a, i32 b, char const *name)
{
    av_type t = av_vtype_(f, a), tb = av_vtype_(f, b);
    if (!av_vcheck_(f, a, name)) return av_dummy_(f, AV_I32);
    av_type e = av_vlane_(t);
    b32 shift = op == VO_SHL || op == VO_SHR || op == VO_USHR;
    if (shift ? !(tb == t || (av_isint_(tb) && tb != AV_I128)) : tb != t) {
        av_ferr_(f, "%s: type mismatch, %T and %T", name, t, tb);
        return av_dummy_(f, t);
    }
    b32 ok = !av_isflt_(e) || op <= VO_DIV || op == VO_AND || op == VO_OR || op == VO_XOR
          || op == VO_MIN || op == VO_MAX;
    if (!ok) {
        av_ferr_(f, "%s: not defined on %T", name, t);
        return av_dummy_(f, t);
    }
    if (op == VO_SHR && (e == AV_U8 || e == AV_U16)) op = VO_USHR;   // unsigned lanes shift in zeros
    return av_vop_(f, op, t, a, b, 0, 0);
}

static i32 av_vun_(av_fn *f, u8 op, i32 a, char const *name)
{
    if (!av_vcheck_(f, a, name)) return av_dummy_(f, AV_I32);
    av_type t = av_vtype_(f, a), e = av_vlane_(t);
    if (av_isflt_(e) ? op == VO_NOT : op >= VO_SQRT) {
        av_ferr_(f, "%s: not defined on %T", name, t);
        return av_dummy_(f, t);
    }
    return av_vop_(f, op, t, a, 0, 0, 0);
}

static i32 av_vcmp_(av_fn *f, i32 op, i32 a, i32 b)
{
    av_type t = av_vtype_(f, a);
    char const *name = av_cmpname_[op];
    if (!av_vcheck_(f, a, name)) return av_dummy_(f, AV_I32);
    if (av_vtype_(f, b) != t) {
        av_ferr_(f, "%s: cannot compare %T with %T", name, t, av_vtype_(f, b));
        return av_dummy_(f, av_vmask_(t));
    }
    if (av_isflt_(av_vlane_(t)) ? op >= AV_ULT && op <= AV_UGE : op == AV_ORD || op == AV_UNO) {
        av_ferr_(f, "%s: not defined on %T", name, t);
        return av_dummy_(f, av_vmask_(t));
    }
    av_type e = av_vlane_(t);
    if ((e == AV_U8 || e == AV_U16) && op >= AV_LT && op <= AV_GE) op += AV_ULT - AV_LT;   // as C: unsigned
    return av_vop_(f, VO_CMP, av_vmask_(t), a, b, 0, op);
}

static i32 av_vcast_(av_fn *f, u8 kind, av_type t, i32 a)
{
    static char const *names[] = {"av_cast", "av_ucast", "av_bitcast"};
    av_type from = av_vtype_(f, a);
    b32 ok = av_isvec_(from) && av_isvec_(t);
    if (ok && kind == K_BITS) ok = av_vbytes_(from) == av_vbytes_(t);
    else if (ok) ok = av_vcount_(from) == av_vcount_(t);
    if (!ok) {
        av_ferr_(f, "%s: cannot convert %T to %T", names[kind], from, t);
        return av_dummy_(f, av_validtype_(f->m, t) ? t : AV_I32);
    }
    if (from == t) return a;
    return av_vop_(f, kind == K_BITS ? VO_BITS : VO_CVT, t, a, 0, 0, kind);
}

static i32 av_vsplat_(av_fn *f, av_type t, i32 x)
{
    av_type e = av_vlane_(t);
    av_value *v = &f->vals[x];
    if (v->kind == V_INT || v->kind == V_FLT) {
        u8 buf[32];
        i32 ls = av_lsize_(e);
        for (i32 i = 0; i < av_vbytes_(t); i++) buf[i] = (u8)((u64)v->imm >> 8*(i % ls));
        return av_vconst_(f, t, buf);
    }
    return av_vop_(f, VO_SPLAT, t, x, 0, 0, 0);
}

av_val av_vconst(av_fn *f, av_type t, void const *bytes)
{
    FGUARD(f, AV_NONE);
    if (!av_isvec_(t) || !bytes) {
        av_ferr_(f, "av_vconst: %T is not a vector type", t);
        return av_mkh_(f, av_dummy_(f, av_validtype_(f->m, t) ? t : AV_I32));
    }
    return av_mkh_(f, av_vconst_(f, t, bytes));
}

av_val av_splat(av_fn *f, av_type t, av_val x)
{
    FGUARD(f, AV_NONE);
    i32 v = av_use_(f, x, "av_splat");
    if (!av_isvec_(t)) {
        av_ferr_(f, "av_splat: %T is not a vector type", t);
        return av_mkh_(f, av_dummy_(f, av_validtype_(f->m, t) ? t : AV_I32));
    }
    if (!v) return av_mkh_(f, av_dummy_(f, t));
    if (!av_lanefits_(av_vlane_(t), av_vtype_(f, v))) {
        av_ferr_(f, "av_splat: a %T cannot fill lanes of %T", av_vtype_(f, v), t);
        return av_mkh_(f, av_dummy_(f, t));
    }
    return av_mkh_(f, av_vsplat_(f, t, v));
}

av_val av_lane(av_fn *f, av_val vec, int32_t i)
{
    FGUARD(f, AV_NONE);
    i32 v = av_use_(f, vec, "av_lane");
    if (!v || !av_vcheck_(f, v, "av_lane")) return av_mkh_(f, av_dummy_(f, AV_I32));
    av_type t = av_vtype_(f, v);
    if (i < 0 || i >= av_vcount_(t)) {
        av_ferr_(f, "av_lane: no lane %d in %T", i, t);
        return av_mkh_(f, av_dummy_(f, av_vlane_(t)));
    }
    return av_mkh_(f, av_vop_(f, VO_LANE, av_vlane_(t), v, 0, 0, i));
}

av_val av_setlane(av_fn *f, av_val vec, int32_t i, av_val x)
{
    FGUARD(f, AV_NONE);
    i32 v = av_use_(f, vec, "av_setlane"), y = av_use_(f, x, "av_setlane");
    if (!v || !y || !av_vcheck_(f, v, "av_setlane")) return av_mkh_(f, av_dummy_(f, v ? av_vtype_(f, v) : AV_I32));
    av_type t = av_vtype_(f, v);
    if (i < 0 || i >= av_vcount_(t) || !av_lanefits_(av_vlane_(t), av_vtype_(f, y))) {
        av_ferr_(f, "av_setlane: cannot set lane %d of %T to a %T", i, t, av_vtype_(f, y));
        return av_mkh_(f, av_dummy_(f, t));
    }
    return av_mkh_(f, av_vop_(f, VO_SETLANE, t, v, y, 0, i));
}

av_val av_shuffle(av_fn *f, av_val a, av_val b, int32_t n, int32_t const *idx)
{
    FGUARD(f, AV_NONE);
    i32 x = av_use_(f, a, "av_shuffle"), y = b.id ? av_use_(f, b, "av_shuffle") : 0;
    if (!x || (b.id && !y) || !av_vcheck_(f, x, "av_shuffle")) return av_mkh_(f, av_dummy_(f, AV_I32));
    av_type t = av_vtype_(f, x), e = av_vlane_(t);
    av_type rt = n > 0 && n <= 32 ? av_vecof_(e, (i64)n * av_lsize_(e)) : 0;
    if ((y && av_vtype_(f, y) != t) || !rt || !idx) {
        av_ferr_(f, "av_shuffle: no %d-lane shuffle of %T", n, t);
        return av_mkh_(f, av_dummy_(f, t));
    }
    i32 lim = av_vcount_(t) * (y ? 2 : 1);
    u8 lanes[32] = {0};
    for (i32 i = 0; i < n; i++) {
        if (idx[i] < -1 || idx[i] >= lim) {
            av_ferr_(f, "av_shuffle: lane index %d out of range", idx[i]);
            return av_mkh_(f, av_dummy_(f, rt));
        }
        lanes[i] = (u8)(idx[i] < 0 ? 255 : idx[i]);
    }
    i32 mask = av_vconst_(f, av_vecof_(AV_U8, 32), lanes);   // the indices, a byte each
    return av_mkh_(f, av_vop_(f, VO_SHUF, rt, x, y, mask, 0));
}

static i32 av_x86find_(av_str name);

av_val av_x86(av_fn *f, av_str name, av_type t, int32_t n, av_val const *args, int32_t imm)
{
    FGUARD(f, AV_NONE);
    i32 k = av_x86find_(name);
    if (k < 0) {
        av_ferr_(f, "av_x86: unknown instruction %S", name);
        return av_mkh_(f, av_dummy_(f, av_validtype_(f->m, t) ? t : AV_I32));
    }
    av_x86ins const *e = &av_x86tab_[k];
    i32 want = e->fl & (XF_UN | XF_GPRD) ? 1 : 2;
    b32 intres = (e->fl & (XF_GPRD | XF_FLAGS | XF_ECX)) != 0;
    i32 v[2] = {0, 0};
    b32 ok = n == want && args && (intres ? t == AV_I32 || t == AV_I64 : av_isvec_(t))
          && ((e->fl & XF_IMM) ? imm >= 0 && imm <= 255 : imm == 0);
    for (i32 i = 0; i < n && ok; i++) {
        v[i] = av_use_(f, args[i], "av_x86");
        if (!v[i]) return av_mkh_(f, av_dummy_(f, t));
        av_type at = av_vtype_(f, v[i]);
        ok = i == 1 && (e->fl & XF_GPRS) ? av_isint_(at) && at != AV_I128 : av_isvec_(at);
    }
    if (!ok) {
        av_ferr_(f, "av_x86: bad operands for %S", name);
        return av_mkh_(f, av_dummy_(f, av_validtype_(f->m, t) ? t : AV_I32));
    }
    return av_mkh_(f, av_vop_(f, VO_X86, t, v[0], v[1], 0, k | (i64)imm << 16));
}

av_val av_select(av_fn *f, av_val mask, av_val a, av_val b)
{
    FGUARD(f, AV_NONE);
    i32 c = av_use_(f, mask, "av_select"), x = av_use_(f, a, "av_select"), y = av_use_(f, b, "av_select");
    if (!c || !x || !y) return av_mkh_(f, av_dummy_(f, x ? av_vtype_(f, x) : AV_I32));
    av_type t = av_vtype_(f, x);
    if (!av_isvec_(t) || av_vtype_(f, y) != t || !av_isvecval_(f, c)
            || av_vbytes_(av_vtype_(f, c)) != av_vbytes_(t)) {
        av_ferr_(f, "av_select: needs a mask and two values of one vector type, not %T, %T and %T",
                 av_vtype_(f, c), t, av_vtype_(f, y));
        return av_mkh_(f, av_dummy_(f, t));
    }
    return av_mkh_(f, av_vop_(f, VO_SEL, t, x, y, c, 0));
}

// Memory

static i32 av_addrarg_(av_fn *f, av_val a, char const *what)
{
    i32 x = av_use_(f, a, what);
    if (x && !av_isaddr_(av_vtype_(f, x))) {
        av_ferr_(f, "%s: address must be PTR or I64, not %T", what, av_vtype_(f, x));
        return 0;
    }
    return x;
}

av_val av_load(av_fn *f, av_type t, av_val addr)
{
    FGUARD(f, AV_NONE);
    if (!av_validtype_(f->m, t) || t == AV_VALIST) {
        av_ferr_(f, "av_load: bad type %d", t);
        return av_mkh_(f, av_dummy_(f, AV_I32));
    }
    i32 a = av_addrarg_(f, addr, "av_load");
    if (!a) return av_mkh_(f, av_dummy_(f, t));
    i32 r;
    if (av_isagg_(t)) {
        r = av_newval_(f, t, V_SLOT);
        f->vals[r].ref = av_newslot_(f, t);
    } else {
        r = av_newval_(f, t, V_REG);
    }
    av_ins *in = av_emit_(f, O_LOAD);
    in->type = t;
    in->dst  = r;
    in->a    = a;
    return av_mkh_(f, r);
}

av_val av_loadc(av_fn *f, av_type t, av_val addr, int32_t cls)
{
    av_val r = av_load(f, t, addr);
    if (f && r.id && f->nins && f->ins[f->nins - 1].op == O_LOAD) f->ins[f->nins - 1].alias = (u8)(cls & 255);
    return r;
}

void av_storec(av_fn *f, av_val addr, av_val v, int32_t cls)
{
    i32 n = f ? f->nins : 0;
    av_store(f, addr, v);
    if (f && f->nins > n && f->ins[f->nins - 1].op == O_STORE) f->ins[f->nins - 1].alias = (u8)(cls & 255);
}

av_val av_vload(av_fn *f, av_type t, av_val addr)
{
    av_val r = av_load(f, t, addr);
    if (f && r.id && f->nins && f->ins[f->nins - 1].op == O_LOAD) f->ins[f->nins - 1].sub = 1;
    return r;
}

void av_vstore(av_fn *f, av_val addr, av_val v)
{
    i32 n = f ? f->nins : 0;
    av_store(f, addr, v);
    if (f && f->nins > n && f->ins[f->nins - 1].op == O_STORE) f->ins[f->nins - 1].sub = 1;
}

// O_ATOMIC: sub is the operation (AV_AXCHG..AV_ANAND), or one of these
enum { AT_CAS = 7, AT_STORE, AT_FENCE };

static i32 av_atomic_(av_fn *f, u8 sub, i32 a, i32 b, i32 c, char const *what)
{
    av_type t = b ? av_vtype_(f, b) : AV_VOID;
    if (b && !(av_isint_(t) && t != AV_I128)) {
        av_ferr_(f, "%s: needs an integer or pointer value, not %T", what, t);
        return av_dummy_(f, AV_I32);
    }
    if (c && !av_compat_(av_vtype_(f, c), t)) {
        av_ferr_(f, "%s: type mismatch, %T and %T", what, t, av_vtype_(f, c));
        return av_dummy_(f, t);
    }
    i32 r = sub < AT_STORE ? av_newval_(f, t, V_REG) : 0;
    av_ins *in = av_emit_(f, O_ATOMIC);
    in->sub  = sub;
    in->type = t;
    in->dst  = r;
    in->a    = a;
    in->b    = b;
    in->imm  = c;
    return r;
}

av_val av_atomic(av_fn *f, int32_t op, av_val addr, av_val v)
{
    FGUARD(f, AV_NONE);
    i32 a = av_addrarg_(f, addr, "av_atomic");
    i32 x = av_use_(f, v, "av_atomic");
    if (!a || !x) return av_mkh_(f, av_dummy_(f, AV_I32));
    if (op < AV_AXCHG || op > AV_ANAND) {
        av_ferr_(f, "av_atomic: bad operation %d", op);
        return av_mkh_(f, av_dummy_(f, AV_I32));
    }
    return av_mkh_(f, av_atomic_(f, (u8)op, a, x, 0, "av_atomic"));
}

av_val av_cmpxchg(av_fn *f, av_val addr, av_val expected, av_val desired)
{
    FGUARD(f, AV_NONE);
    i32 a = av_addrarg_(f, addr, "av_cmpxchg");
    i32 x = av_use_(f, expected, "av_cmpxchg");
    i32 y = av_use_(f, desired, "av_cmpxchg");
    if (!a || !x || !y) return av_mkh_(f, av_dummy_(f, AV_I32));
    return av_mkh_(f, av_atomic_(f, AT_CAS, a, x, y, "av_cmpxchg"));
}

av_val av_aload(av_fn *f, av_type t, av_val addr)
{
    if (f && (av_isagg_(t) || t == AV_I128 || t == AV_F80 || av_isvec_(t))) {
        av_ferr_(f, "av_aload: %T is not atomic", t);
    }
    av_val r = av_vload(f, t, addr);   // x86 loads are acquire, and mfence-free
    if (f && r.id && f->nins && f->ins[f->nins - 1].op == O_LOAD) f->ins[f->nins - 1].sub = 3;   // AArch64: ldar
    return r;
}

void av_astore(av_fn *f, av_val addr, av_val v)
{
    FGUARD(f, );
    i32 a = av_addrarg_(f, addr, "av_astore");
    i32 x = av_use_(f, v, "av_astore");
    if (!a || !x) return;
    av_atomic_(f, AT_STORE, a, x, 0, "av_astore");
}

void av_fence(av_fn *f)
{
    FGUARD(f, );
    av_atomic_(f, AT_FENCE, 0, 0, 0, "av_fence");
}

void av_optlevel(av_module *m, int32_t level)
{
    if (m) m->opt = level < 0 ? 0 : level > 2 ? 2 : level;
}

void av_cpu(av_module *m, int32_t features)
{
    GUARD(m, );
    if (features & ~(AV_POPCNT|AV_SSE41|AV_LZCNT|AV_BMI2|AV_AVX|AV_AVX2|AV_FMA|AV_SSE3|AV_SSSE3|AV_SSE42)) {
        av_merr_(m, "av_cpu: unknown features %d", features);
        return;
    }
    m->cpu = features;
}

void av_pic(av_module *m, int32_t on)
{
    if (m) m->pic = on != 0;
}

void av_target(av_module *m, int32_t target)
{
    GUARD(m, );
    if (target != AV_X86_64 && target != AV_AARCH64 && target != AV_X86_64_WIN) {
        av_merr_(m, "av_target: unknown target %d", target);
        return;
    }
    if (m->fns) {
        av_merr_(m, "av_target: set the target before building functions");
        return;
    }
    m->target = target;
    m->types[AV_VALIST].size = target == AV_AARCH64 ? 32 : target == AV_X86_64_WIN ? 8 : 24;
}

void av_store(av_fn *f, av_val addr, av_val v)
{
    FGUARD(f, );
    i32 a = av_addrarg_(f, addr, "av_store");
    i32 x = av_use_(f, v, "av_store");
    if (!a || !x) return;
    av_type t = av_vtype_(f, x);
    if (t == AV_VOID) {
        av_ferr_(f, "av_store: storing a void value");
        return;
    }
    av_ins *in = av_emit_(f, O_STORE);
    in->type = t;
    in->a    = a;
    in->b    = x;
}

av_val av_field(av_fn *f, av_val addr, av_type t, int32_t i)
{
    FGUARD(f, AV_NONE);
    i32 a = av_addrarg_(f, addr, "av_field");
    if (!a) return av_mkh_(f, av_dummy_(f, AV_PTR));
    av_module *m = f->m;
    if (!av_validtype_(m, t) || t < AV_VEC || m->types[t].kind == TK_OPAQUE) {
        av_ferr_(f, "av_field: %T has no fields", t);
        return av_mkh_(f, av_dummy_(f, AV_PTR));
    }
    av_tinfo *ti = &m->types[t];
    i32 n = ti->kind == TK_ARRAY ? (ti->count > 0x7fffffff ? 0x7fffffff : (i32)ti->count)
                                 : ti->nfields;
    if (i < 0 || i >= n) {
        av_ferr_(f, "av_field: no field %d in %T", i, t);
        return av_mkh_(f, av_dummy_(f, AV_PTR));
    }
    i32 off = av_intval_(f, AV_I64, av_offsetof(m, t, i));
    return av_mkh_(f, av_bin_(f, B_ADD, a, off));
}

av_val av_index(av_fn *f, av_val addr, av_type elem, av_val idx)
{
    FGUARD(f, AV_NONE);
    i32 a = av_addrarg_(f, addr, "av_index");
    i32 i = av_use_(f, idx, "av_index");
    if (!a || !i) return av_mkh_(f, av_dummy_(f, AV_PTR));
    if (!av_validtype_(f->m, elem)) {
        av_ferr_(f, "av_index: bad element type %d", elem);
        return av_mkh_(f, av_dummy_(f, AV_PTR));
    }
    if (!av_isint_(av_vtype_(f, i))) {
        av_ferr_(f, "av_index: index must be an integer");
        return av_mkh_(f, av_dummy_(f, AV_PTR));
    }
    i64 size = f->m->types[elem].size;
    if (f->vals[i].kind == V_INT) {
        i32 off = av_intval_(f, AV_I64, (i64)((u64)f->vals[i].imm * (u64)size));
        return av_mkh_(f, av_bin_(f, B_ADD, a, off));
    }
    if (!av_is64_(av_vtype_(f, i))) i = av_cast_(f, K_SIGNED, AV_I64, i);
    else if (av_vtype_(f, i) == AV_PTR) i = av_cast_(f, K_SIGNED, AV_I64, i);
    if (size != 1) i = av_bin_(f, B_MUL, i, av_intval_(f, AV_I64, size));
    return av_mkh_(f, av_bin_(f, B_ADD, a, i));
}

void av_copy(av_fn *f, av_val dst, av_val src, av_type t)
{
    FGUARD(f, );
    i32 d = av_addrarg_(f, dst, "av_copy");
    i32 s = av_addrarg_(f, src, "av_copy");
    if (!d || !s) return;
    if (!av_validtype_(f->m, t)) {
        av_ferr_(f, "av_copy: bad type %d", t);
        return;
    }
    if (av_isvec_(t)) {   // a vector: loaded and stored (a register in between)
        i32 r = av_newval_(f, t, V_REG);
        av_ins *in = av_emit_(f, O_LOAD);
        in->type = t;
        in->dst  = r;
        in->a    = s;
        in = av_emit_(f, O_STORE);
        in->type = t;
        in->a    = d;
        in->b    = r;
        return;
    }
    av_ins *in = av_emit_(f, O_COPYMEM);
    in->type = t;
    in->a    = d;
    in->b    = s;
}

av_val av_addrof(av_fn *f, av_val agg)
{
    FGUARD(f, AV_NONE);
    i32 a = av_use_(f, agg, "av_addrof");
    if (!a) return av_mkh_(f, av_dummy_(f, AV_PTR));
    if (av_isvecval_(f, a)) {   // a vector: a copy in memory
        i32 r = av_newval_(f, AV_PTR, V_SLOT);
        f->vals[r].ref = av_newslot_(f, av_vtype_(f, a));
        av_ins *in = av_emit_(f, O_STORE);
        in->type = av_vtype_(f, a);
        in->a    = r;
        in->b    = a;
        return av_mkh_(f, r);
    }
    if (!av_isagg_(av_vtype_(f, a)) || f->vals[a].kind != V_SLOT) {
        av_ferr_(f, "av_addrof: not an aggregate value");
        return av_mkh_(f, av_dummy_(f, AV_PTR));
    }
    i32 r = av_newval_(f, AV_PTR, V_SLOT);
    f->vals[r].ref = f->vals[a].ref;
    f->vals[r].imm = f->vals[a].imm;
    return av_mkh_(f, r);
}

// Calls

av_val av_callc(av_fn *f, av_val callee, av_val chain, av_type ret, int32_t n, av_val const *args)
{
    FGUARD(f, AV_NONE);
    i32 c = av_use_(f, chain, "av_callc");
    if (!c) return AV_NONE;
    i32 nins = f->nins;
    av_val r = av_call(f, callee, ret, n, args);
    if (f->nins > nins && f->ins[f->nins - 1].op == O_CALL) f->ins[f->nins - 1].idx = c;
    return r;
}

av_val av_call(av_fn *f, av_val callee, av_type ret, int32_t n, av_val const *args)
{
    FGUARD(f, AV_NONE);
    i32 c = av_addrarg_(f, callee, "av_call");
    if (ret != AV_VOID && (!av_validtype_(f->m, ret) || ret == AV_VALIST)) {
        av_ferr_(f, "av_call: bad return type %d", ret);
        return AV_NONE;
    }
    if (n < 0 || (n && !args) || n > 0xffff) {
        av_ferr_(f, "av_call: bad argument count %d", n);
        return av_mkh_(f, av_dummy_(f, ret ? ret : AV_I32));
    }
    b32 ok = c != 0;
    GROW(f->m, f->pool, f->npool, f->cpool, f->npool + n);
    i32 start = f->npool;
    for (i32 i = 0; i < n; i++) {
        i32 a = av_use_(f, args[i], "av_call argument");
        if (a && (av_vtype_(f, a) == AV_VOID || av_vtype_(f, a) == AV_VALIST)) {
            av_ferr_(f, "av_call: argument %d has type %T", i, av_vtype_(f, a));
            a = 0;
        }
        if (!a) ok = 0;
        f->pool[start + i] = a;
    }
    i32 r = 0;
    if (ret != AV_VOID) {
        if (av_isagg_(ret)) {
            r = av_newval_(f, ret, V_SLOT);
            f->vals[r].ref = av_newslot_(f, ret);
        } else {
            r = av_newval_(f, ret, V_REG);
        }
    }
    if (!ok) return av_mkh_(f, r);
    f->npool += n;
    av_ins *in = av_emit_(f, O_CALL);
    in->type = ret;
    in->dst  = r;
    in->a    = c;
    in->b    = start;
    in->imm  = n;
    return av_mkh_(f, r);
}

void av_inlineasm(av_fn *f, av_str text, int32_t nout, av_asmop const *out,
                  int32_t nin, av_asmop const *in, av_str clobbers)
{
    FGUARD(f, );
    if (nout < 0 || nin < 0 || nout + nin > 30 || (nout && !out) || (nin && !in)) {
        av_ferr_(f, "av_inlineasm: bad operand counts");
        return;
    }
    av_module *m = f->m;
    struct av_asmrec *r = PUSH(m, f->asms, f->nasms, f->casms);
    r->text = av_strdup_(m, text);
    r->clobbers = av_strdup_(m, clobbers);
    r->nout = nout;
    r->nin = nin;
    r->op = NEW(m, nout + nin, av_asmopnd);
    i32 *vars = NEW(m, nout + 1, i32);
    for (i32 i = 0; i < nout + nin; i++) {
        av_asmop const *o = i < nout ? &out[i] : &in[i - nout];
        av_asmopnd *d = &r->op[i];
        d->cons = av_strdup_(m, o->constraint);
        i32 v = av_use_(f, o->val, "av_inlineasm");
        if (!v) return;
        b32 mem = 0, reg = 0, xr = 0, st = 0;   // memory only when no register is allowed
        for (iz k = 0; k < d->cons.len; k++) {
            char ch = d->cons.data[k];
            mem |= ch == 'm' || ch == 'o' || ch == 'V';
            reg |= ch == 'r' || ch == 'q' || ch == 'g' || ch == 'a' || ch == 'b' || ch == 'c'
                || ch == 'd' || ch == 'S' || ch == 'D' || ch == 'R' || ch == 'Q' || ch == 'x'
                || ch == 'v' || ch == 'Y' || ch == 't' || ch == 'u' || ch == 'f'
                || (ch >= '0' && ch <= '9');
            xr |= ch == 'x' || ch == 'v' || ch == 'Y';
            st |= ch == 't' || ch == 'u' || ch == 'f';
        }
        mem &= !reg;
        av_type vt = f->vals[v].type;
        iz c0 = 0;
        while (c0 < d->cons.len && (d->cons.data[c0] == '=' || d->cons.data[c0] == '+' || d->cons.data[c0] == '&'
                                    || d->cons.data[c0] == '%')) c0++;
        b32 tied = c0 < d->cons.len && d->cons.data[c0] >= '0' && d->cons.data[c0] <= '9';
        if (!mem && ((av_isvec_(vt) && !xr && !tied) || (vt == AV_F80 && !st && !tied)
                     || (av_isflt_(vt) && !xr && !st && !tied && i < nout))) {
            av_ferr_(f, "av_inlineasm: operand %d of type %T needs %s", i, vt, vt == AV_F80 ? "t, u or f" : "x");
            return;
        }
        if (i < nout && !mem) {
            if (f->vals[v].kind != V_REG || av_isagg_(vt) || (vt == AV_F80 && !st) || (st && vt != AV_F80)
                    || ((av_isflt_(vt) || av_isvec_(vt)) && !xr)) {
                av_ferr_(f, "av_inlineasm: output %d must be a variable its constraint allows", i);
                return;
            }
            d->slot = av_newval_(f, AV_PTR, V_SLOT);
            f->vals[d->slot].ref = av_newslot_(f, av_isint_(vt) ? AV_I64 : vt);
            vars[i] = v;
            d->val = d->cons.len && d->cons.data[0] == '+' ? v : 0;
        } else {
            if (mem && !av_isaddr_(f->vals[v].type)) {
                av_ferr_(f, "av_inlineasm: operand %d is memory: give its address", i);
                return;
            }
            d->val = v;
        }
    }
    f->hasasm = 1;
    av_ins *in2 = av_emit_(f, O_ASM);
    in2->imm = f->nasms - 1;
    // outputs come back through their slots
    for (i32 i = 0; i < nout; i++) {
        av_asmopnd *d = &r->op[i];
        if (!d->slot) continue;
        av_type t = f->vals[vars[i]].type;
        i32 x = av_newval_(f, t, V_REG);
        av_ins *ld = av_emit_(f, O_LOAD);
        ld->type = t;
        ld->dst = x;
        ld->a = d->slot;
        av_ins *cp = av_emit_(f, O_COPY);
        cp->type = t;
        cp->dst = vars[i];
        cp->a = x;
    }
}

static i32 av_newlbl_(av_fn *f);
static void av_place_(av_fn *f, i32 l);

void av_inlineasmgoto(av_fn *f, av_str text, int32_t nout, av_asmop const *out, int32_t nin,
                      av_asmop const *in, av_str clobbers, int32_t nlabels, av_label const *labels)
{
    FGUARD(f, );
    if (nlabels < 0 || nlabels > 64 || (nlabels && !labels)) {
        av_ferr_(f, "av_inlineasmgoto: bad label count");
        return;
    }
    i32 ids[64];
    for (i32 i = 0; i < nlabels; i++) {
        ids[i] = av_uselabel_(f, labels[i], "av_inlineasmgoto");
        if (!ids[i]) return;
    }
    i32 nasm = f->nasms;
    av_inlineasm(f, text, nout, out, nin, in, clobbers);
    if (f->nasms == nasm) return;
    struct av_asmrec *r = &f->asms[f->nasms - 1];
    r->labels = NEW(f->m, nlabels + 1, i32);
    r->nlabels = nlabels;
    for (i32 i = 0; i < nlabels; i++) r->labels[i] = ids[i];
    f->hasasmgoto = 1;
    // the asm's edges: a switch that emits no code (sub 1), on to the
    // fallthrough or any label
    i32 fall = av_newlbl_(f);
    GROW(f->m, f->pool, f->npool, f->cpool, f->npool + 1 + 2*nlabels);
    i32 at = f->npool;
    f->pool[f->npool++] = nlabels;
    for (i32 i = 0; i < nlabels; i++) {
        f->pool[f->npool++] = i + 1;
        f->pool[f->npool++] = ids[i];
    }
    av_ins *sw = av_emit_(f, O_SWITCH);
    sw->sub  = 1;
    sw->type = AV_I32;
    sw->a    = av_intval_(f, AV_I32, 0);
    sw->b    = fall;
    sw->imm  = at;
    av_place_(f, fall);
}

void av_vastart(av_fn *f, av_val ap)
{
    FGUARD(f, );
    i32 a = av_addrarg_(f, ap, "av_vastart");
    if (!a) return;
    if (!f->variadic) {
        av_ferr_(f, "av_vastart: function is not variadic");
        return;
    }
    av_ins *in = av_emit_(f, O_VASTART);
    in->a = a;
}

av_val av_vaarg(av_fn *f, av_type t, av_val ap)
{
    FGUARD(f, AV_NONE);
    i32 a = av_addrarg_(f, ap, "av_vaarg");
    if (!av_validtype_(f->m, t) || t == AV_VALIST) {
        av_ferr_(f, "av_vaarg: bad type %d", t);
        return av_mkh_(f, av_dummy_(f, AV_I32));
    }
    if (!a) return av_mkh_(f, av_dummy_(f, t));
    i32 r;
    if (av_isvec_(t)) {   // as the aggregate of its layout, then loaded
        av_type at = av_vtwin_(f->m, t);
        i32 x = av_newval_(f, at, V_SLOT);
        f->vals[x].ref = av_newslot_(f, at);
        av_ins *in = av_emit_(f, O_VAARG);
        in->type = at;
        in->dst  = x;
        in->a    = a;
        i32 p = av_newval_(f, AV_PTR, V_SLOT);
        f->vals[p].ref = f->vals[x].ref;
        r = av_newval_(f, t, V_REG);
        in = av_emit_(f, O_LOAD);
        in->type = t;
        in->dst  = r;
        in->a    = p;
        return av_mkh_(f, r);
    }
    if (av_isagg_(t)) {
        r = av_newval_(f, t, V_SLOT);
        f->vals[r].ref = av_newslot_(f, t);
    } else {
        r = av_newval_(f, t, V_REG);
    }
    av_ins *in = av_emit_(f, O_VAARG);
    in->type = t;
    in->dst  = r;
    in->a    = a;
    return av_mkh_(f, r);
}

// Control flow, raw

static i32 av_newlbl_(av_fn *f)
{
    if (f->nlbls >= 0xffffff) {
        av_ferr_(f, "too many labels");
        return 0;
    }
    *PUSH(f->m, f->lbl, f->nlbls, f->clbls) = -1;
    return f->nlbls - 1;
}

static void av_place_(av_fn *f, i32 l)
{
    if (f->lbl[l] >= 0) {
        av_ferr_(f, "label @%d placed twice", l);
        return;
    }
    f->dead = 0;
    av_ins *in = av_emit_(f, O_LABEL);
    in->imm = l;
    f->lbl[l] = f->nins - 1;
    f->block = l;
}

static b32 av_iscold_(av_fn *f, i32 l) { return l >= 0 && l < f->ncold && f->cold[l]; }

static void av_setcold_(av_fn *f, i32 l)
{
    if (l >= f->ncold) {
        i32 n = f->nlbls > l + 1 ? f->nlbls : l + 1;
        u8 *c = NEW(f->m, n, u8);
        if (f->ncold) av_cpy_(c, f->cold, f->ncold);
        f->cold = c;
        f->ncold = n;
    }
    f->cold[l] = 1;
}

void av_cold(av_fn *f)
{
    FGUARD(f, );
    if (!f->dead && f->block) av_setcold_(f, f->block);
}

static void av_jmp_(av_fn *f, i32 l)
{
    av_ins *in = av_emit_(f, O_JMP);
    in->imm = l;
}

static void av_br_(av_fn *f, i32 c, i32 t, i32 e)
{
    av_ins *in = av_emit_(f, O_BR);
    in->a   = c;
    in->b   = t;
    in->imm = e;
}

av_label av_newlabel(av_fn *f)
{
    av_label l = {0};
    FGUARD(f, l);
    i32 i = av_newlbl_(f);
    l.id = i ? (f->tag << 24) | i : 0;
    return l;
}

void av_place(av_fn *f, av_label l)
{
    FGUARD(f, );
    i32 i = av_uselabel_(f, l, "av_place");
    if (i) av_place_(f, i);
}

void av_jmp(av_fn *f, av_label l)
{
    FGUARD(f, );
    i32 i = av_uselabel_(f, l, "av_jmp");
    if (i) av_jmp_(f, i);
}

static i32 av_cond_(av_fn *f, av_val c, char const *what)
{
    i32 x = av_use_(f, c, what);
    if (x && !av_isint_(av_vtype_(f, x))) {
        av_ferr_(f, "%s: condition must be an integer, not %T", what, av_vtype_(f, x));
        return 0;
    }
    return x;
}

void av_br(av_fn *f, av_val c, av_label t, av_label e)
{
    FGUARD(f, );
    i32 x = av_cond_(f, c, "av_br");
    i32 lt = av_uselabel_(f, t, "av_br");
    i32 le = av_uselabel_(f, e, "av_br");
    if (x && lt && le) av_br_(f, x, lt, le);
    else f->dead = 1;
}

static void av_switch_(av_fn *f, i32 v, i32 dflt, i32 n, i64 const *cases,
                       i32 const *labels)
{
    GROW(f->m, f->pool, f->npool, f->cpool, f->npool + 1 + 2*n);
    i32 start = f->npool;
    f->pool[f->npool++] = n;
    i64 *sorted = NEW(f->m, n + 1, i64);
    for (i32 i = 0; i < n; i++) {
        sorted[i] = av_canon_(av_vtype_(f, v), cases[i]);
        f->pool[f->npool++] = sorted[i];
        f->pool[f->npool++] = labels[i];
    }
    for (i32 gap = n / 2; gap > 0; gap /= 2) {   // shell sort, for duplicates
        for (i32 i = gap; i < n; i++) {
            i64 x = sorted[i];
            i32 j = i;
            for (; j >= gap && sorted[j - gap] > x; j -= gap) sorted[j] = sorted[j - gap];
            sorted[j] = x;
        }
    }
    for (i32 i = 1; i < n; i++) {
        if (sorted[i] == sorted[i - 1]) av_ferr_(f, "switch: duplicate case %D", sorted[i]);
    }
    av_ins *in = av_emit_(f, O_SWITCH);
    in->type = av_vtype_(f, v);
    in->a    = v;
    in->b    = dflt;
    in->imm  = start;
}

void av_jumptable(av_fn *f, av_val v, av_label dflt, int32_t n,
                  int64_t const *cases, av_label const *labels)
{
    FGUARD(f, );
    i32 x = av_cond_(f, v, "av_jumptable");
    i32 d = av_uselabel_(f, dflt, "av_jumptable");
    if (n < 0 || (n && (!cases || !labels))) {
        av_ferr_(f, "av_jumptable: bad case count %d", n);
        x = 0;
    }
    i32 *ls = NEW(f->m, n > 0 ? n : 0, i32);
    for (i32 i = 0; x && i < n; i++) {
        ls[i] = av_uselabel_(f, labels[i], "av_jumptable");
        if (!ls[i]) x = 0;
    }
    if (!x || !d) {
        f->dead = 1;
        return;
    }
    av_switch_(f, x, d, n, cases, ls);
}

void av_ret(av_fn *f, av_val v)
{
    FGUARD(f, );
    i32 x = 0;
    if (v.id) {
        x = av_use_(f, v, "av_ret");
        if (!x) {
            f->dead = 1;
            return;
        }
    }
    av_type t = x ? av_vtype_(f, x) : AV_VOID;
    if (!(t == f->ret || (av_compat_(t, f->ret) && !av_isagg_(t)))) {
        av_ferr_(f, "av_ret: returning %T from a function returning %T", t, f->ret);
        f->dead = 1;
        return;
    }
    av_ins *in = av_emit_(f, O_RET);
    in->type = t;
    in->a    = x;
}

void av_unreachable(av_fn *f)
{
    FGUARD(f, );
    av_emit_(f, O_UNREACH);
}

// Control flow, structured

static av_ctl *av_pushctl_(av_fn *f, u8 kind)
{
    av_ctl *c = PUSH(f->m, f->ctl, f->nctl, f->cctl);
    av_zero_(c, (iz)sizeof(*c));
    c->kind = kind;
    c->line = f->line;
    return c;
}

void av_if(av_fn *f, av_val cond)
{
    FGUARD(f, );
    i32 c = av_cond_(f, cond, "av_if");
    av_ctl *k = av_pushctl_(f, C_IF);
    i32 then = av_newlbl_(f);
    k->l1 = av_newlbl_(f);
    k->l2 = av_newlbl_(f);
    if (c) av_br_(f, c, then, k->l1);
    else av_jmp_(f, k->l1);
    av_place_(f, then);
}

void av_else(av_fn *f)
{
    FGUARD(f, );
    if (!f->nctl || f->ctl[f->nctl-1].kind != C_IF) {
        av_ferr_(f, "av_else without av_if");
        return;
    }
    av_ctl *k = &f->ctl[f->nctl-1];
    k->kind = C_ELSE;
    av_jmp_(f, k->l2);
    av_place_(f, k->l1);
}

void av_loop(av_fn *f)
{
    FGUARD(f, );
    av_ctl *k = av_pushctl_(f, C_LOOP);
    k->l1 = av_newlbl_(f);
    k->l2 = av_newlbl_(f);
    k->l3 = av_newlbl_(f);
    av_place_(f, k->l1);
}

void av_next(av_fn *f)
{
    FGUARD(f, );
    if (!f->nctl || f->ctl[f->nctl-1].kind != C_LOOP || f->ctl[f->nctl-1].hasnext) {
        av_ferr_(f, "av_next outside a loop body");
        return;
    }
    av_ctl *k = &f->ctl[f->nctl-1];
    k->hasnext = 1;
    av_place_(f, k->l3);
}

void av_switch(av_fn *f, av_val v)
{
    FGUARD(f, );
    i32 x = av_cond_(f, v, "av_switch");
    av_ctl *k = av_pushctl_(f, C_SWITCH);
    k->l1 = av_newlbl_(f);
    k->l2 = av_newlbl_(f);
    k->cases = f->ncases;
    if (x) {
        i32 t = av_newval_(f, av_vtype_(f, x), V_REG);
        av_ins *in = av_emit_(f, O_COPY);
        in->type = av_vtype_(f, x);
        in->dst  = t;
        in->a    = x;
        k = &f->ctl[f->nctl-1];
        k->swval = t;
    }
    av_jmp_(f, k->l1);
}

static av_ctl *av_curswitch_(av_fn *f, char const *what)
{
    if (!f->nctl || f->ctl[f->nctl-1].kind != C_SWITCH) {
        av_ferr_(f, "%s outside av_switch", what);
        return 0;
    }
    return &f->ctl[f->nctl-1];
}

void av_case(av_fn *f, int64_t v)
{
    FGUARD(f, );
    if (!av_curswitch_(f, "av_case")) return;
    i32 l = av_newlbl_(f);
    GROW(f->m, f->cases, f->ncases, f->ccases, f->ncases + 2);
    f->cases[f->ncases++] = v;
    f->cases[f->ncases++] = l;
    av_place_(f, l);
}

void av_default(av_fn *f)
{
    FGUARD(f, );
    av_ctl *k = av_curswitch_(f, "av_default");
    if (!k) return;
    if (k->dflt) {
        av_ferr_(f, "av_default twice in one switch");
        return;
    }
    k->dflt = av_newlbl_(f);
    av_place_(f, f->ctl[f->nctl-1].dflt);
}

void av_end(av_fn *f)
{
    FGUARD(f, );
    if (!f->nctl) {
        av_ferr_(f, "av_end without an open construct");
        return;
    }
    av_ctl k = f->ctl[--f->nctl];
    switch (k.kind) {
    case C_IF:
        av_place_(f, k.l1);
        av_place_(f, k.l2);
        break;
    case C_ELSE:
        av_place_(f, k.l2);
        break;
    case C_LOOP:
        if (!k.hasnext) av_place_(f, k.l3);
        av_jmp_(f, k.l1);
        av_place_(f, k.l2);
        break;
    case C_SWITCH: {
        av_jmp_(f, k.l2);
        av_place_(f, k.l1);
        i32 n = (f->ncases - k.cases) / 2;
        i64 *vals = NEW(f->m, n, i64);
        i32 *lbls = NEW(f->m, n, i32);
        for (i32 i = 0; i < n; i++) {
            vals[i] = f->cases[k.cases + 2*i];
            lbls[i] = (i32)f->cases[k.cases + 2*i + 1];
        }
        f->ncases = k.cases;
        if (k.swval) av_switch_(f, k.swval, k.dflt ? k.dflt : k.l2, n, vals, lbls);
        else av_jmp_(f, k.l2);
        av_place_(f, k.l2);
    } break;
    }
}

static av_ctl *av_findctl_(av_fn *f, b32 loop)
{
    for (i32 i = f->nctl - 1; i >= 0; i--) {
        if (f->ctl[i].kind == C_LOOP || (!loop && f->ctl[i].kind == C_SWITCH)) {
            return &f->ctl[i];
        }
    }
    return 0;
}

void av_break(av_fn *f)
{
    FGUARD(f, );
    av_ctl *k = av_findctl_(f, 0);
    if (!k) {
        av_ferr_(f, "av_break outside a loop or switch");
        return;
    }
    av_jmp_(f, k->l2);
}

void av_continue(av_fn *f)
{
    FGUARD(f, );
    av_ctl *k = av_findctl_(f, 1);
    if (!k) {
        av_ferr_(f, "av_continue outside a loop");
        return;
    }
    av_jmp_(f, k->l3);
}

static void av_condjump_(av_fn *f, av_val cond, b32 loop, char const *what)
{
    i32 c = av_cond_(f, cond, what);
    av_ctl *k = av_findctl_(f, loop);
    if (!k) {
        av_ferr_(f, "%s outside a loop", what);
        return;
    }
    if (!c) return;
    i32 target = loop ? k->l3 : k->l2;
    i32 next = av_newlbl_(f);
    av_br_(f, c, target, next);
    av_place_(f, next);
}

void av_breakif(av_fn *f, av_val cond)
{
    FGUARD(f, );
    av_condjump_(f, cond, 0, "av_breakif");
}

void av_continueif(av_fn *f, av_val cond)
{
    FGUARD(f, );
    av_condjump_(f, cond, 1, "av_continueif");
}

void av_loc(av_fn *f, int32_t line, int32_t col)
{
    if (!f) return;
    f->line = line < 0 ? 0 : line;
    f->col  = col < 0 ? 0 : col;
    f->file = f->m->curfile;
    if (!f->declline) {
        f->declline = f->line;
        f->declfile = f->file;
    }
}

// ----------------------------------------------------------------------
// Dump
// ----------------------------------------------------------------------

static void av_dumpval_(av_module *m, av_buf *b, av_fn *f, i32 v)
{
    av_value *x = &f->vals[v];
    switch (x->kind) {
    case V_NONE: av_putstr_(m, b, S("?")); break;
    case V_REG:
        av_put1_(m, b, '%');
        if (x->name.len) av_fmt_(m, b, "%S.", x->name);
        av_putdec_(m, b, v);
        break;
    case V_INT: av_putdec_(m, b, x->imm); break;
    case V_FLT: av_fmt_(m, b, "%T:", x->type); av_puthex_(m, b, (u64)x->imm); break;
    case V_VEC: {
        av_fmt_(m, b, "%T{", x->type);
        u8 const *d = m->vbytes.data + x->imm;
        for (i32 i = 0; i < av_vbytes_(x->type); i++) {
            av_put1_(m, b, "0123456789abcdef"[d[i] >> 4]);
            av_put1_(m, b, "0123456789abcdef"[d[i] & 15]);
        }
        av_put1_(m, b, '}');
    } break;
    case V_SYM:
        av_fmt_(m, b, "$%S", m->syms[x->ref].name);
        if (x->imm) av_fmt_(m, b, "%s%D", x->imm > 0 ? "+" : "", x->imm);
        break;
    case V_SLOT:
        av_fmt_(m, b, "&s%d", x->ref);
        if (f->slots[x->ref].name.len) av_fmt_(m, b, ".%S", f->slots[x->ref].name);
        if (x->imm) av_fmt_(m, b, "%s%D", x->imm > 0 ? "+" : "", x->imm);
        if (av_isagg_(x->type)) av_fmt_(m, b, " (%T)", x->type);
        break;
    }
}

// the folded part of a load or store address
static void av_dumpaddr_(av_module *m, av_buf *b, av_fn *f, av_ins *in)
{
    if (in->idx) {
        av_putstr_(m, b, S(" + "));
        av_dumpval_(m, b, f, in->idx);
        if (in->scale) av_fmt_(m, b, "*%d", 1 << in->scale);
    }
    if (in->imm) av_fmt_(m, b, " %s %D", in->imm < 0 ? "-" : "+", in->imm < 0 ? -in->imm : in->imm);
}

static void av_dumpfn_(av_module *m, av_buf *b, av_fn *f)
{
    av_fmt_(m, b, "function %T $%S(", f->ret, m->syms[f->sym].name);
    for (i32 i = 0; i < f->nparams; i++) {
        if (i) av_putstr_(m, b, S(", "));
        av_fmt_(m, b, "%T ", f->vals[f->params[i]].type);
        av_dumpval_(m, b, f, f->params[i]);
    }
    if (f->variadic) av_putstr_(m, b, f->nparams ? S(", ...") : S("..."));
    av_putstr_(m, b, S(")\n"));
    for (i32 i = 0; i < f->nslots; i++) {
        av_fmt_(m, b, "    s%d: %D bytes, align %d", i, f->slots[i].size, f->slots[i].align);
        if (f->slots[i].name.len) av_fmt_(m, b, " (%S)", f->slots[i].name);
        av_put1_(m, b, '\n');
    }
    av_putstr_(m, b, S("@0:\n"));
    i32 line = 0;
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_LABEL) {
            av_fmt_(m, b, "@%D:\n", in->imm);
            continue;
        }
        av_fmt_(m, b, "  #%d  ", i);
        if (in->dst) {
            av_dumpval_(m, b, f, in->dst);
            av_fmt_(m, b, " =%T ", f->vals[in->dst].type);
        }
        switch (in->op) {
        case O_COPY: av_putstr_(m, b, S("copy ")); av_dumpval_(m, b, f, in->a); break;
        case O_BIN:
            av_fmt_(m, b, "%s ", av_binname_[in->sub]);
            av_dumpval_(m, b, f, in->a);
            av_putstr_(m, b, S(", "));
            av_dumpval_(m, b, f, in->b);
            break;
        case O_UN:
            av_fmt_(m, b, "%s ", av_binname_[in->sub]);
            av_dumpval_(m, b, f, in->a);
            break;
        case O_VOP: {
            static char const *vn[] = {
                "vadd", "vsub", "vmul", "vdiv", "vudiv", "vrem", "vurem", "vand", "vor", "vxor",
                "vshl", "vshr", "vushr", "vneg", "vnot", "vmin", "vmax", "vumin", "vumax",
                "vsqrt", "vfabs", "vfloor", "vceil", "vtrunc", "vround", "vrint", "vfma", "vcmp",
                "vcvt", "vbits", "splat", "lane", "setlane", "shuffle", "vselect", "x86",
            };
            av_putstr_(m, b, av_cstr_(in->sub < countof(vn) ? vn[in->sub] : "v?"));
            if (in->sub == VO_CMP) av_fmt_(m, b, ".%s", av_cmpname_[in->imm]);
            if (in->sub == VO_LANE || in->sub == VO_SETLANE || in->sub == VO_X86) av_fmt_(m, b, " #%D", in->imm);
            i32 ops[3] = {in->a, in->b, in->idx};
            for (i32 k = 0, n = 0; k < 3; k++) {
                if (!ops[k]) continue;
                av_putstr_(m, b, n++ ? S(", ") : S(" "));
                av_dumpval_(m, b, f, ops[k]);
            }
        } break;
        case O_SELECT:
            av_putstr_(m, b, S("select "));
            av_dumpval_(m, b, f, in->idx);
            av_putstr_(m, b, S(", "));
            av_dumpval_(m, b, f, in->a);
            av_putstr_(m, b, S(", "));
            av_dumpval_(m, b, f, in->b);
            break;
        case O_CMP:
            av_fmt_(m, b, "%s %T ", av_cmpname_[in->sub], in->type);
            av_dumpval_(m, b, f, in->a);
            av_putstr_(m, b, S(", "));
            av_dumpval_(m, b, f, in->b);
            break;
        case O_CAST:
            av_fmt_(m, b, "%s %T ", in->sub == K_SIGNED ? "cast" : in->sub == K_UNSIGNED
                    ? "ucast" : "bitcast", f->vals[in->a].type);
            av_dumpval_(m, b, f, in->a);
            break;
        case O_LOAD:
            av_putstr_(m, b, S("load "));
            av_dumpval_(m, b, f, in->a);
            av_dumpaddr_(m, b, f, in);
            break;
        case O_STORE:
            av_fmt_(m, b, "store %T ", in->type);
            av_dumpval_(m, b, f, in->b);
            av_putstr_(m, b, S(", "));
            av_dumpval_(m, b, f, in->a);
            av_dumpaddr_(m, b, f, in);
            break;
        case O_COPYMEM:
            av_fmt_(m, b, "copy %T ", in->type);
            av_dumpval_(m, b, f, in->b);
            av_putstr_(m, b, S(" to "));
            av_dumpval_(m, b, f, in->a);
            break;
        case O_ALLOCA:
            av_putstr_(m, b, S("alloca "));
            av_dumpval_(m, b, f, in->a);
            av_fmt_(m, b, ", align %D", in->imm);
            break;
        case O_CALL:
            av_putstr_(m, b, S("call "));
            av_dumpval_(m, b, f, in->a);
            av_put1_(m, b, '(');
            for (i64 k = 0; k < in->imm; k++) {
                i32 a = (i32)f->pool[in->b + k];
                if (k) av_putstr_(m, b, S(", "));
                av_fmt_(m, b, "%T ", f->vals[a].type);
                av_dumpval_(m, b, f, a);
            }
            av_put1_(m, b, ')');
            break;
        case O_VASTART: av_putstr_(m, b, S("vastart ")); av_dumpval_(m, b, f, in->a); break;
        case O_SPSAVE:
            av_putstr_(m, b, in->sub == 1 ? S("frameaddr ") : in->sub == 2 ? S("retaddr ") : S("stacksave"));
            if (in->sub) av_putdec_(m, b, in->imm);
            break;
        case O_SPRESTORE: av_putstr_(m, b, S("stackrestore ")); av_dumpval_(m, b, f, in->a); break;
        case O_ATOMIC: {
            static char const *an[] = {"xchg", "add", "sub", "and", "or", "xor", "nand",
                                       "cmpxchg", "store", "fence"};
            av_putstr_(m, b, S("atomic "));
            av_putstr_(m, b, av_cstr_(an[in->sub]));
            if (in->a) { av_putstr_(m, b, S(" ")); av_dumpval_(m, b, f, in->a); }
            if (in->b) { av_putstr_(m, b, S(", ")); av_dumpval_(m, b, f, in->b); }
            if (in->imm) { av_putstr_(m, b, S(", ")); av_dumpval_(m, b, f, (i32)in->imm); }
        } break;
        case O_VAARG: av_putstr_(m, b, S("vaarg ")); av_dumpval_(m, b, f, in->a); break;
        case O_JMP: av_fmt_(m, b, "jmp @%D", in->imm); break;
        case O_BR:
            av_putstr_(m, b, S("br "));
            av_dumpval_(m, b, f, in->a);
            av_fmt_(m, b, ", @%d, @%D", in->b, in->imm);
            break;
        case O_SWITCH: {
            av_putstr_(m, b, S("switch "));
            av_dumpval_(m, b, f, in->a);
            i64 n = f->pool[in->imm];
            for (i64 k = 0; k < n; k++) {
                av_fmt_(m, b, ", %D @%D", f->pool[in->imm + 1 + 2*k],
                        f->pool[in->imm + 2 + 2*k]);
            }
            av_fmt_(m, b, ", default @%d", in->b);
        } break;
        case O_RET:
            av_putstr_(m, b, S("ret"));
            if (in->a) {
                av_put1_(m, b, ' ');
                av_dumpval_(m, b, f, in->a);
            }
            break;
        case O_UNREACH: av_putstr_(m, b, S("unreachable")); break;
        }
        if (in->line && in->line != line) {
            av_fmt_(m, b, "    ; line %d", in->line);
            line = in->line;
        }
        av_put1_(m, b, '\n');
    }
    av_put1_(m, b, '\n');
}

static av_str av_dump_(av_module *m)
{
    av_buf b = {0};
    for (i32 t = AV_USERT; t < m->ntypes; t++) {
        av_tinfo *ti = &m->types[t];
        av_fmt_(m, &b, "type :%d = ", t);
        switch (ti->kind) {
        case TK_STRUCT: case TK_UNION:
            av_putstr_(m, &b, ti->kind == TK_STRUCT ? S("struct {") : S("union {"));
            for (i32 i = 0; i < ti->nfields; i++) {
                av_fmt_(m, &b, "%s%T", i ? ", " : "", ti->ftype[i]);
            }
            av_put1_(m, &b, '}');
            break;
        case TK_ARRAY:  av_fmt_(m, &b, "[%D]%T", ti->count, ti->elem); break;
        default:        av_putstr_(m, &b, S("opaque")); break;
        }
        av_fmt_(m, &b, "  size %D, align %d\n", ti->size, ti->align);
    }
    if (m->ntypes > AV_USERT) av_put1_(m, &b, '\n');
    for (av_data *d = m->datas; d; d = d->next) {
        av_symbol *s = &m->syms[d->sym];
        av_fmt_(m, &b, "data $%S, align %d", s->name, d->align);
        if (s->flags & AV_STATIC) av_putstr_(m, &b, S(", static"));
        if (s->flags & AV_RDONLY) av_putstr_(m, &b, S(", rdonly"));
        if (s->flags & AV_TLS)    av_putstr_(m, &b, S(", tls"));
        av_fmt_(m, &b, ", %D bytes:", (i64)d->bytes.len);
        i32 r = 0;
        for (iz i = 0; i < d->bytes.len; i++) {
            if (r < d->nrels && d->rels[r].off == i) {
                av_fmt_(m, &b, " $%S", m->syms[d->rels[r].sym].name);
                if (d->rels[r].add) av_fmt_(m, &b, "%s%D", d->rels[r].add > 0 ? "+" : "",
                                            d->rels[r].add);
                i += 7;
                r++;
                continue;
            }
            if (i >= 64) {
                av_putstr_(m, &b, S(" ..."));
                break;
            }
            av_put1_(m, &b, ' ');
            av_put1_(m, &b, "0123456789abcdef"[d->bytes.data[i] >> 4]);
            av_put1_(m, &b, "0123456789abcdef"[d->bytes.data[i] & 15]);
        }
        av_put1_(m, &b, '\n');
    }
    if (m->datas) av_put1_(m, &b, '\n');
    for (av_fn *f = m->fns; f; f = f->next) av_dumpfn_(m, &b, f);
    return av_bufstr_(m, &b);
}

av_str av_dump(av_arena *a, av_module *m)
{
    av_str none = {0, 0};
    if (!m || m->oom || !a) return none;
    av_errstate es = av_errsave_(m);
    av_arena *save = m->arena;
    m->arena = a;
    if (setjmp(m->jb)) {
        m->arena = save;
        av_outfail_(m, es, 0);
        return none;
    }
    av_str r = av_dump_(m);
    m->arena = save;
    return r;
}

// ----------------------------------------------------------------------
// Object files (in memory)
// ----------------------------------------------------------------------

enum {
    R_X86_64_NONE = 0, R_X86_64_64 = 1, R_X86_64_PC32 = 2, R_X86_64_PLT32 = 4,
    R_X86_64_COPY = 5, R_X86_64_GLOB_DAT = 6, R_X86_64_JUMP_SLOT = 7,
    R_X86_64_RELATIVE = 8, R_X86_64_GOTPCREL = 9, R_X86_64_32 = 10,
    R_X86_64_32S = 11, R_X86_64_16 = 12, R_X86_64_PC16 = 13, R_X86_64_8 = 14,
    R_X86_64_PC8 = 15, R_X86_64_DTPMOD64 = 16, R_X86_64_DTPOFF64 = 17,
    R_X86_64_TPOFF64 = 18, R_X86_64_DTPOFF32 = 21, R_X86_64_GOTTPOFF = 22,
    R_X86_64_TPOFF32 = 23, R_X86_64_PC64 = 24, R_X86_64_GOTPC32 = 26,
    R_X86_64_TLSGD = 19, R_X86_64_TLSLD = 20,
    R_X86_64_SIZE32 = 32, R_X86_64_SIZE64 = 33, R_X86_64_IRELATIVE = 37,
    R_X86_64_GOTPCRELX = 41, R_X86_64_REX_GOTPCRELX = 42,
    // COFF's own, as anvil keeps them: an offset in the target's section,
    // an address relative to the image base (32 bits), a section number
    R_W_SECREL = 250, R_W_ADDR32NB = 251, R_W_SECTION = 252,
};

enum {  // ELF constants
    SHT_NULL = 0, SHT_PROGBITS = 1, SHT_SYMTAB = 2, SHT_STRTAB = 3,
    SHT_RELA = 4, SHT_HASH = 5, SHT_DYNAMIC = 6, SHT_NOTE = 7,
    SHT_NOBITS = 8, SHT_DYNSYM = 11, SHT_INIT_ARRAY = 14,
    SHT_FINI_ARRAY = 15, SHT_PREINIT_ARRAY = 16, SHT_GROUP = 17,
    SHT_X86_64_UNWIND = 0x70000001,
    SHF_WRITE = 1, SHF_ALLOC = 2, SHF_EXECINSTR = 4, SHF_MERGE = 0x10,
    SHF_STRINGS = 0x20, SHF_INFO_LINK = 0x40, SHF_GROUP = 0x200, SHF_TLS = 0x400,
    STB_LOCAL = 0, STB_GLOBAL = 1, STB_WEAK = 2,
    STT_NOTYPE = 0, STT_OBJECT = 1, STT_FUNC = 2, STT_SECTION = 3,
    STT_FILE = 4, STT_COMMON = 5, STT_TLS = 6, STT_GNU_IFUNC = 10,
    SHN_UNDEF = 0, SHN_ABS = 0xfff1, SHN_COMMON = 0xfff2,
};

typedef struct { i64 off; u32 type; i32 sym; i64 add; } av_orel;

typedef struct {
    av_str   name;
    u32      type;
    u64      flags;
    i64      align;
    i64      entsize;
    av_buf   b;
    i64      size;      // for SHT_NOBITS
    av_orel *rels;
    i32      nrels, crels;
    i32      sym;       // section symbol, -1 if none
    i32      link, info;
    // linker state
    i32      out;       // output section, -1 if dropped
    i64      outoff;
    // COFF: a COMDAT section's selection and key symbol (associative:
    // the section it goes with)
    u8       comdat;
    i32      comkey, assoc;
} av_osec;

enum { SEC_UNDEF = 0, SEC_ABS = -1, SEC_COMMON = -2 };

typedef struct {
    av_str name;
    u8     bind, type, vis;
    i32    sec;         // index into secs, or SEC_*
    i64    value, size;
    i32    glob;        // linker: global symbol slot
    i32    alias;       // COFF weak external: 1 + the symbol it defaults to
} av_osym;

typedef struct {
    av_osec *secs;  i32 nsecs, csecs;
    av_osym *syms;  i32 nsyms, csyms;
    av_str   name;
    // a Windows import object: name in dll (from import library member
    // head, when dll is still unknown), by ordinal (hint) when noname
    b32      imp, impdata, impnoname;
    av_str   impname, impdll, imphead;
    i32      imphint;
} av_obj;

static i32 av_addsec_(av_module *m, av_obj *o, char const *name, u32 type,
                      u64 flags, i64 align)
{
    av_osec *s = PUSH(m, o->secs, o->nsecs, o->csecs);
    av_zero_(s, (iz)sizeof(*s));
    s->name  = av_cstr_(name);
    s->type  = type;
    s->flags = flags;
    s->align = align;
    s->sym   = -1;
    return o->nsecs - 1;
}

static i32 av_addsym_(av_module *m, av_obj *o, av_str name, u8 bind, u8 type,
                      i32 sec, i64 value, i64 size)
{
    av_osym *s = PUSH(m, o->syms, o->nsyms, o->csyms);
    av_zero_(s, (iz)sizeof(*s));
    s->name  = name;
    s->bind  = bind;
    s->type  = type;
    s->sec   = sec;
    s->value = value;
    s->size  = size;
    return o->nsyms - 1;
}

static void av_addrel_(av_module *m, av_osec *s, i64 off, u32 type, i32 sym, i64 add)
{
    av_orel *r = PUSH(m, s->rels, s->nrels, s->crels);
    r->off  = off;
    r->type = type;
    r->sym  = sym;
    r->add  = add;
}

static void av_secalign_(av_module *m, av_osec *s, i64 align)
{
    if (align > s->align) s->align = align;
    if (s->type == SHT_NOBITS) {
        s->size = (s->size + align - 1) & -align;
    } else {
        while (s->b.len & (align - 1)) av_put1_(m, &s->b, s->flags & SHF_EXECINSTR ? 0x90 : 0);
    }
}

// ----------------------------------------------------------------------
// x86-64 encoder
// ----------------------------------------------------------------------

enum {
    RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15,
    XMM0, XMM1, XMM2, XMM3, XMM4, XMM5, XMM6, XMM7, XMM8, XMM9, XMM10,
    XMM11, XMM12, XMM13, XMM14, XMM15,
    RIP = 64, NOREG = -1,
};

enum {  // condition codes
    CC_O, CC_NO, CC_B, CC_AE, CC_E, CC_NE, CC_BE, CC_A, CC_S, CC_NS, CC_P,
    CC_NP, CC_L, CC_GE, CC_LE, CC_G,
};

// An r/m operand: a register, or memory [base + index*scale + disp], or
// [rip + sym + disp] (sym is an object symbol, rtype its relocation).
typedef struct {
    i8  isreg;
    i8  reg;
    i8  base;    // NOREG: no base (absolute); RIP
    i8  index;   // NOREG: none
    u8  scale;   // 1, 2, 4, 8
    i32 disp;
    i32 sym;
    u32 rtype;
    i8  seg;     // 0x64 for fs:
} av_rm;

typedef struct {
    av_module *m;
    av_buf    *b;        // the code
    av_osec   *sec;      // for relocations
} av_asm;

static av_rm av_R_(i32 r)
{
    av_rm x = {0};
    x.isreg = 1;
    x.reg   = (i8)r;
    x.index = NOREG;
    x.sym   = -1;
    return x;
}

static av_rm av_M_(i32 base, i32 disp)
{
    av_rm x = {0};
    x.base  = (i8)base;
    x.index = NOREG;
    x.scale = 1;
    x.disp  = disp;
    x.sym   = -1;
    return x;
}

static av_rm av_RIP_(i32 sym, i32 disp, u32 rtype)
{
    av_rm x = av_M_(RIP, disp);
    x.sym   = sym;
    x.rtype = rtype;
    return x;
}

static void av_e1_(av_asm *a, i64 v) { av_put1_(a->m, a->b, v); }
static void av_e4_(av_asm *a, i64 v) { av_putle_(a->m, a->b, (u64)v, 4); }
static void av_e8_(av_asm *a, i64 v) { av_putle_(a->m, a->b, (u64)v, 8); }

static b32 av_fits8_(i64 v)  { return v >= -128 && v <= 127; }
static b32 av_fits32_(i64 v) { return v >= INT32_MIN && v <= INT32_MAX; }

// Encode one instruction: [seg] [pfx] [REX] opcode modrm [sib] [disp].
// opc is 1-3 bytes, high first. r is the ModRM reg field (a register or
// an opcode extension). byteregs: bit 0 if r is an 8-bit register, bit 1
// if x is one (to force REX for sil, dil, spl, bpl). immlen is the size of
// the immediate the caller emits next (for RIP-relative addends).
static void av_modrm_(av_asm *a, i32 r, av_rm x, i32 immlen);

static void av_enc_(av_asm *a, u8 pfx, b32 w, i32 byteregs, u32 opc, i32 r,
                    av_rm x, i32 immlen)
{
    if (x.seg) av_e1_(a, x.seg);
    if (pfx) av_e1_(a, pfx);
    u8 rex = 0;
    if (w) rex |= 8;
    if (r & 8) rex |= 4;
    if (x.isreg) {
        if (x.reg & 8) rex |= 1;
    } else {
        if (x.index != NOREG && (x.index & 8)) rex |= 2;
        if (x.base != NOREG && x.base != RIP && (x.base & 8)) rex |= 1;
    }
    b32 force = ((byteregs & 1) && (r & 15) >= 4 && (r & 15) < 8)
             || ((byteregs & 2) && x.isreg && x.reg >= 4 && x.reg < 8);
    if (rex || force) av_e1_(a, 0x40 | rex);
    if (opc > 0xffff) av_e1_(a, opc >> 16);
    if (opc > 0xff)   av_e1_(a, (opc >> 8) & 0xff);
    av_e1_(a, opc & 0xff);
    av_modrm_(a, r, x, immlen);
}

// ModRM, SIB, displacement (and its relocation) for register r and x.
static void av_modrm_(av_asm *a, i32 r, av_rm x, i32 immlen)
{
    i32 rr = (r & 7) << 3;
    if (x.isreg) {
        av_e1_(a, 0xc0 | rr | (x.reg & 7));
    } else if (x.base == RIP) {
        av_e1_(a, 0x05 | rr);
        if (x.sym >= 0) {
            av_addrel_(a->m, a->sec, a->b->len, x.rtype, x.sym, (i64)x.disp - 4 - immlen);
            av_e4_(a, 0);
        } else {
            av_e4_(a, x.disp);
        }
    } else if (x.sym >= 0) {
        // [base + sym]: always disp32, with an absolute relocation
        i32 b = x.base & 7;
        if (b == 4) {
            av_e1_(a, 0x80 | rr | 4);
            av_e1_(a, 0x24);
        } else {
            av_e1_(a, 0x80 | rr | b);
        }
        av_addrel_(a->m, a->sec, a->b->len, x.rtype, x.sym, x.disp);
        av_e4_(a, 0);
    } else if (x.base == NOREG) {
        av_e1_(a, 0x04 | rr);
        i32 sc = x.scale == 8 ? 3 : x.scale == 4 ? 2 : x.scale == 2 ? 1 : 0;
        i32 ix = x.index == NOREG ? 4 : x.index & 7;
        av_e1_(a, sc << 6 | ix << 3 | 5);
        av_e4_(a, x.disp);
    } else {
        i32 b = x.base & 7;
        i32 mod = (x.disp == 0 && b != 5) ? 0 : av_fits8_(x.disp) ? 1 : 2;
        if (x.index != NOREG || b == 4) {
            i32 sc = x.scale == 8 ? 3 : x.scale == 4 ? 2 : x.scale == 2 ? 1 : 0;
            i32 ix = x.index == NOREG ? 4 : x.index & 7;
            av_e1_(a, mod << 6 | rr | 4);
            av_e1_(a, sc << 6 | ix << 3 | b);
        } else {
            av_e1_(a, mod << 6 | rr | b);
        }
        if (mod == 1) av_e1_(a, x.disp);
        if (mod == 2) av_e4_(a, x.disp);
    }
}

// A VEX instruction: pp the implied prefix (0, 0x66, 0xf3, 0xf2), map 1
// (0f), 2 (0f38) or 3 (0f3a), l for 256 bits, v the extra source register
// (vvvv), r the ModRM register and x the r/m operand.
static void av_vex_(av_asm *a, u8 pp, i32 map, b32 w, b32 l, u8 opc, i32 r, i32 v, av_rm x, i32 immlen)
{
    if (x.seg) av_e1_(a, x.seg);
    if (x.isreg) x.reg &= 15;
    b32 rb = (r & 8) != 0, xb = 0, bb = 0;
    if (x.isreg) bb = (x.reg & 8) != 0;
    else {
        xb = x.index != NOREG && (x.index & 8);
        bb = x.base != NOREG && x.base != RIP && (x.base & 8);
    }
    u8 p = pp == 0x66 ? 1 : pp == 0xf3 ? 2 : pp == 0xf2 ? 3 : 0;
    u8 tail = (u8)((w ? 0x80 : 0) | (~v & 15) << 3 | (l ? 4 : 0) | p);
    if (map == 1 && !xb && !bb && !w) {
        av_e1_(a, 0xc5);
        av_e1_(a, (rb ? 0 : 0x80) | (tail & 0x7f));
    } else {
        av_e1_(a, 0xc4);
        av_e1_(a, (rb ? 0 : 0x80) | (xb ? 0 : 0x40) | (bb ? 0 : 0x20) | map);
        av_e1_(a, tail);
    }
    av_e1_(a, opc);
    av_modrm_(a, r & 15, x, immlen);
}

// Integer instructions; sz is the operand size in bytes.
static void av_xop_(av_asm *a, i32 sz, u32 opc8, u32 opc, i32 r, av_rm x, i32 immlen)
{
    if (sz == 1) av_enc_(a, 0, 0, 3, opc8, r, x, immlen);
    else av_enc_(a, sz == 2 ? 0x66 : 0, sz == 8, 0, opc, r, x, immlen);
}

static void av_mov_rr_(av_asm *a, i32 sz, i32 d, i32 s)
{
    if (d == s && sz == 8) return;
    av_xop_(a, sz, 0x88, 0x89, s, av_R_(d), 0);
}

static void av_load_(av_asm *a, i32 sz, i32 d, av_rm x)   { av_xop_(a, sz, 0x8a, 0x8b, d, x, 0); }
static void av_store_(av_asm *a, i32 sz, av_rm x, i32 s)  { av_xop_(a, sz, 0x88, 0x89, s, x, 0); }
static void av_lea_(av_asm *a, i32 d, av_rm x)            { av_enc_(a, 0, 1, 0, 0x8d, d, x, 0); }

static void av_movi_(av_asm *a, i32 sz, i32 d, i64 v)
{
    if (sz == 8 && v < 0 && av_fits32_(v)) {
        av_enc_(a, 0, 1, 0, 0xc7, 0, av_R_(d), 4);   // mov r64, simm32
        av_e4_(a, v);
    } else if (sz != 8 || (v >= 0 && v <= UINT32_MAX)) {
        if (d & 8) av_e1_(a, 0x41);                  // mov r32, imm32
        av_e1_(a, 0xb8 + (d & 7));
        av_e4_(a, v);
    } else {
        av_e1_(a, 0x48 | ((d & 8) ? 1 : 0));         // movabs r64, imm64
        av_e1_(a, 0xb8 + (d & 7));
        av_e8_(a, v);
    }
}

// ALU group: 0 add, 1 or, 4 and, 5 sub, 6 xor, 7 cmp.
static void av_alu_(av_asm *a, i32 op, i32 sz, i32 d, av_rm x)
{
    av_xop_(a, sz, (u32)op*8 + 2, (u32)op*8 + 3, d, x, 0);
}

static void av_alui_(av_asm *a, i32 op, i32 sz, av_rm x, i64 v)
{
    if (op == 7 && !v && x.isreg) {   // cmp r, 0: test r, r (the same flags)
        av_xop_(a, sz, 0x84, 0x85, x.reg, x, 0);
        return;
    }
    if (sz == 1) {
        av_xop_(a, 1, 0x80, 0x80, op, x, 1);
        av_e1_(a, v);
    } else if (av_fits8_(v)) {
        av_xop_(a, sz, 0x83, 0x83, op, x, 1);
        av_e1_(a, v);
    } else if (x.isreg && x.reg == RAX) {   // the short accumulator form
        if (sz == 2) av_e1_(a, 0x66);
        if (sz == 8) av_e1_(a, 0x48);
        av_e1_(a, op*8 + 5);
        if (sz == 2) av_putle_(a->m, a->b, (u64)v, 2);
        else av_e4_(a, v);
    } else {
        av_xop_(a, sz, 0x81, 0x81, op, x, sz == 2 ? 2 : 4);
        if (sz == 2) av_putle_(a->m, a->b, (u64)v, 2);
        else av_e4_(a, v);
    }
}

static void av_movmi_(av_asm *a, i32 sz, av_rm x, i64 v)
{
    av_xop_(a, sz, 0xc6, 0xc7, 0, x, sz == 1 ? 1 : sz == 2 ? 2 : 4);
    av_putle_(a->m, a->b, (u64)v, sz == 1 ? 1 : sz == 2 ? 2 : 4);
}

static void av_test_(av_asm *a, i32 sz, av_rm x, i32 r) { av_xop_(a, sz, 0x84, 0x85, r, x, 0); }
static void av_imul_(av_asm *a, i32 sz, i32 d, av_rm x)  { av_enc_(a, 0, sz == 8, 0, 0x0faf, d, x, 0); }
// F7 group: 2 not, 3 neg, 4 mul, 5 imul, 6 div, 7 idiv
static void av_f7_(av_asm *a, i32 op, i32 sz, av_rm x)   { av_xop_(a, sz, 0xf6, 0xf7, op, x, 0); }
// shift group: 4 shl, 5 shr, 7 sar
static void av_shcl_(av_asm *a, i32 op, i32 sz, av_rm x) { av_xop_(a, sz, 0xd2, 0xd3, op, x, 0); }
static void av_shi_(av_asm *a, i32 op, i32 sz, av_rm x, i32 n)
{
    if (n == 1) {
        av_xop_(a, sz, 0xd0, 0xd1, op, x, 0);
        return;
    }
    av_xop_(a, sz, 0xc0, 0xc1, op, x, 1);
    av_e1_(a, n);
}
static void av_setcc_(av_asm *a, i32 cc, i32 r) { av_enc_(a, 0, 0, 2, 0x0f90 + (u32)cc, 0, av_R_(r), 0); }

// Extend into a 32-bit (or with w, 64-bit) register: from 1 or 2 bytes.
static void av_movx_(av_asm *a, b32 sign, i32 from, b32 w, i32 d, av_rm x)
{
    u32 opc = from == 1 ? (sign ? 0x0fbe : 0x0fb6) : (sign ? 0x0fbf : 0x0fb7);
    av_enc_(a, 0, w, from == 1 ? 2 : 0, opc, d, x, 0);
}
static void av_movsxd_(av_asm *a, i32 d, av_rm x) { av_enc_(a, 0, 1, 0, 0x63, d, x, 0); }

static void av_push_(av_asm *a, i32 r)
{
    if (r & 8) av_e1_(a, 0x41);
    av_e1_(a, 0x50 + (r & 7));
}

static void av_pop_(av_asm *a, i32 r)
{
    if (r & 8) av_e1_(a, 0x41);
    av_e1_(a, 0x58 + (r & 7));
}

// SSE: pfx is 0xf3 (ss), 0xf2 (sd), 0x66 or 0.
static void av_sse_(av_asm *a, u8 pfx, b32 w, u32 opc, i32 r, av_rm x)
{
    if (x.isreg) x.reg &= 15;
    av_enc_(a, pfx, w, 0, opc, r & 15, x, 0);
}

static void av_movf_(av_asm *a, b32 dbl, i32 d, av_rm x)  { av_sse_(a, dbl ? 0xf2 : 0xf3, 0, 0x0f10, d, x); }
static void av_stf_(av_asm *a, b32 dbl, av_rm x, i32 s)   { av_sse_(a, dbl ? 0xf2 : 0xf3, 0, 0x0f11, s, x); }
static void av_movaps_(av_asm *a, i32 d, i32 s)
{
    if (d != s) av_sse_(a, 0, 0, 0x0f28, d, av_R_(s));
}
// movd/movq xmm <- r/m and r/m <- xmm
static void av_movqx_(av_asm *a, b32 w, i32 x, av_rm r) { av_sse_(a, 0x66, w, 0x0f6e, x, r); }
static void av_movqr_(av_asm *a, b32 w, av_rm r, i32 x) { av_sse_(a, 0x66, w, 0x0f7e, x, r); }

// Jumps with 32-bit displacement; returns where the displacement is.
static iz av_jmp32_(av_asm *a)
{
    av_e1_(a, 0xe9);
    av_e4_(a, 0);
    return a->b->len - 4;
}

static iz av_jcc32_(av_asm *a, i32 cc)
{
    av_e1_(a, 0x0f);
    av_e1_(a, 0x80 + cc);
    av_e4_(a, 0);
    return a->b->len - 4;
}

static void av_putat32_(av_asm *a, iz at, i64 v)
{
    for (i32 i = 0; i < 4; i++) a->b->data[at + i] = (u8)((u64)v >> (8*i));
}

static void av_patch32_(av_asm *a, iz at, iz target) { av_putat32_(a, at, target - (at + 4)); }

// ----------------------------------------------------------------------
// Calling convention (System V x86-64)
// ----------------------------------------------------------------------

enum { CL_NONE, CL_INT, CL_SSE, CL_X87, CL_X87UP, CL_MEM };

// the ABI's merge of two classes of one eightbyte
static u8 av_clsmerge_(u8 a, u8 b)
{
    if (a == b || b == CL_NONE) return a;
    if (a == CL_NONE) return b;
    if (a == CL_MEM || b == CL_MEM) return CL_MEM;
    if (a == CL_INT || b == CL_INT) return CL_INT;
    if (a >= CL_X87 || b >= CL_X87) return CL_MEM;
    return CL_SSE;
}

typedef struct {
    i32 n;        // eightbytes passed in registers (0 if mem)
    u8  cls[2];
    b32 mem;      // passed in memory
    b32 wide;     // a 16-byte vector: one piece in one xmm register
} av_abi;

static void av_clswalk_(av_module *m, av_type t, i64 off, u8 *cls, b32 *mem);

// A member: an aggregate member is classified on its own first (as gcc
// does), so a nested union with long double can make the whole MEMORY.
static void av_clsfield_(av_module *m, av_type t, i64 off, u8 *cls, b32 *mem)
{
    if (!av_isagg_(t)) {
        av_clswalk_(m, t, off, cls, mem);
        return;
    }
    u8 sub[3] = {0, 0, 0};
    b32 smem = 0;
    av_clswalk_(m, t, off % 8, sub, &smem);
    for (i32 k = 0; k < 3; k++) {
        if (sub[k] == CL_MEM || (sub[k] == CL_X87UP && (!k || sub[k - 1] != CL_X87))) smem = 1;
    }
    if (smem) {
        *mem = 1;
        return;
    }
    for (i32 k = 0; k < 3; k++) {
        if (sub[k] == CL_NONE) continue;
        i64 at = off / 8 + k;
        if (at > 1) { *mem = 1; return; }
        cls[at] = av_clsmerge_(cls[at], sub[k]);
    }
}

static void av_clswalk_(av_module *m, av_type t, i64 off, u8 *cls, b32 *mem)
{
    av_tinfo *ti = av_ti_(m, t);
    switch (ti->kind) {
    case TK_SCALAR: {
        if (ti->size && off % ti->size) *mem = 1;
        if (t == AV_I128 || t == AV_F80) {   // two eightbytes
            if (off) { *mem = 1; return; }
            cls[0] = av_clsmerge_(cls[0], t == AV_F80 ? CL_X87 : CL_INT);
            cls[1] = av_clsmerge_(cls[1], t == AV_F80 ? CL_X87UP : CL_INT);
            return;
        }
        i64 k = off / 8;
        if (k > 1) { *mem = 1; return; }
        cls[k] = av_clsmerge_(cls[k], av_isflt_(t) ? CL_SSE : CL_INT);
    } break;
    case TK_STRUCT: case TK_UNION:
        for (i32 i = 0; i < ti->nfields; i++) {
            av_clsfield_(m, ti->ftype[i], off + ti->foff[i], cls, mem);
        }
        break;
    case TK_ARRAY: {
        if (ti->vec) {   // a vector member: SSE throughout (as gcc)
            if (off % (ti->size < 8 ? ti->size : 8)) *mem = 1;
            for (i64 k = off/8; k <= (off + ti->size - 1)/8; k++) {
                if (k > 1) { *mem = 1; return; }
                cls[k] = av_clsmerge_(cls[k], CL_SSE);
            }
            break;
        }
        i64 es = av_ti_(m, ti->elem)->size;
        for (i64 i = 0; i < ti->count && i*es < 16; i++) {
            av_clsfield_(m, ti->elem, off + i*es, cls, mem);
        }
    } break;
    case TK_OPAQUE:
        for (i64 k = off/8; k <= (off + ti->size - 1)/8 && k < 2; k++) cls[k] = CL_INT;
        break;
    }
}

// Whether aggregate t is a single long double (class X87, X87UP): such
// a value is returned in st(0) rather than in memory.
static b32 av_x87rec_(av_module *m, av_type t)
{
    av_tinfo *ti = av_ti_(m, t);
    if (!av_isagg_(t) || ti->size != 16) return 0;
    while (ti->kind == TK_STRUCT || ti->kind == TK_UNION || ti->kind == TK_ARRAY) {
        av_type e;
        if (ti->kind == TK_ARRAY) {
            if (ti->count != 1) return 0;
            e = ti->elem;
        } else {
            if (ti->nfields != 1 || ti->foff[0]) return 0;
            e = ti->ftype[0];
        }
        if (e == AV_F80) return 1;
        ti = av_ti_(m, e);
        if (ti->size != 16) return 0;
    }
    return 0;
}

static av_abi av_classify_(av_module *m, av_type t)
{
    av_abi r = {0, {0, 0}, 0, 0};
    if (t == AV_F80) {
        r.mem = 1;
        return r;
    }
    if (av_isvec_(t)) {   // one xmm (ymm with AVX) register; 32 bytes without AVX: memory
        if (av_vbytes_(t) == 32 && !(m->cpu & AV_AVX)) r.mem = 1;
        else {
            r.n = 1;
            r.cls[0] = CL_SSE;
            r.wide = 1;
        }
        return r;
    }
    if (!av_isagg_(t)) {
        r.n = 1;
        r.cls[0] = av_isflt_(t) ? CL_SSE : CL_INT;
        return r;
    }
    av_tinfo *ti = av_ti_(m, t);
    if (ti->size == 0) return r;
    if (ti->size > 16 || t == AV_VALIST) {
        r.mem = 1;
        return r;
    }
    // a vector, or records that only wrap one: SSE (and SSEUP), one xmm
    av_tinfo *vi = ti;
    while ((vi->kind == TK_STRUCT || vi->kind == TK_UNION) && vi->nfields == 1 && !vi->foff[0]
           && av_ti_(m, vi->ftype[0])->size == ti->size) {
        vi = av_ti_(m, vi->ftype[0]);
    }
    if (vi->vec) {
        r.n = 1;
        r.cls[0] = CL_SSE;
        r.wide = ti->size > 8;
        return r;
    }
    b32 mem = 0;
    av_clswalk_(m, t, 0, r.cls, &mem);
    // what is left of x87 classes goes in memory (av_x87rec_ handles the
    // single long double that returns in st(0))
    for (i32 k = 0; k < 2; k++) mem |= r.cls[k] >= CL_X87;
    if (mem) {
        r.mem = 1;
        r.cls[0] = r.cls[1] = 0;
        return r;
    }
    r.n = (i32)((ti->size + 7) / 8);
    for (i32 k = 0; k < r.n; k++) {
        if (r.cls[k] == CL_NONE) r.cls[k] = CL_SSE;
    }
    return r;
}

static const u8 av_gpargs_[6] = {RDI, RSI, RDX, RCX, R8, R9};

// Calling convention (Win64, as mingw-w64 gcc)
//
// Argument k (the hidden result pointer first) goes in the k-th of rcx,
// rdx, r8, r9 or of xmm0-3, the rest on the stack above 32 bytes of shadow
// space the caller always leaves. Aggregates of 1, 2, 4 or 8 bytes travel
// as integers; others (long double, __int128 and vectors too) by
// reference to a copy the caller makes. Results: integers and such small
// aggregates in rax, floats and 16-byte vectors (and __int128) in xmm0,
// the rest in memory the caller points to. Variadic callees get floats in
// both kinds of registers; va_list is a pointer into the argument slots.

enum { WA_NONE, WA_INT, WA_FLT, WA_REF, WA_XMM };

static b32 av_win_(av_module *m) { return m->target == AV_X86_64_WIN; }

// How a t is passed (or, with ret, returned: WA_REF is then in memory)
static i32 av_wabi_(av_module *m, av_type t, b32 ret)
{
    if (t == AV_VOID) return WA_NONE;
    if (t == AV_F80) return WA_REF;
    if (!av_isagg_(t)) return av_isflt_(t) ? WA_FLT : WA_INT;
    av_tinfo *ti = av_ti_(m, t);
    i64 n = ti->size;
    if (n == 1 || n == 2 || n == 4 || n == 8) return WA_INT;
    if (!n) return ret ? WA_NONE : WA_INT;   // an empty argument still takes its slot
    if (ret && ti->vec && n == 16) return WA_XMM;
    return WA_REF;
}

static const u8 av_wgpargs_[4] = {RCX, RDX, R8, R9};

// ----------------------------------------------------------------------
// Code generation
// ----------------------------------------------------------------------

typedef struct { iz off; i32 file, line, col; b32 pe; } av_row;

// DWARF's numbers of the integer registers
static const u8 av_dwreg_[16] = {0, 2, 1, 3, 7, 6, 4, 5, 8, 9, 10, 11, 12, 13, 14, 15};
typedef struct { iz lo, hi; i32 reg, fboff; } av_dloc;   // reg: DWARF number, or -1 for fboff
typedef struct {
    av_str  name;
    av_type type;
    av_dtype dt;
    i32     fboff;    // offset from the CFA
    b32     param;
    av_dloc *locs;    // optimized code: where it is when (a location list)
    i32     nlocs;
} av_dvar;

typedef struct {
    i32      sym;       // object symbol
    av_str   name;
    iz       start, end;
    i32      line, file;
    av_type  ret;
    av_dtype retdt;
    b32      global;
    av_dvar *vars;  i32 nvars, cvars;
    iz       cfi_push, cfi_mov, cfi_saves, cfi_ret;
    b32      leaf;      // no frame: the CFA stays rsp + 8
    b32      fpo;       // no frame pointer: the CFA is rsp-based throughout
    i32      cfabase;   // fpo: the CFA's offset from rsp in the body
    i32      ncs;
    u8       csreg[24];
    i32      csoff[24];
    iz      *cfapc; i32 *cfaoff; i32 ncfa, ccfa;   // fpo: where rsp moves, and the CFA offset after
    // Win64 unwind codes, in prologue order: where each ends, UWOP_*,
    // its info and extra value; the prologue's size and frame offset
    struct { u8 off, op, info; u32 extra; } uw[24];
    i32      nuw;
    u8       uwprolog, uwfo;
} av_dfn;

typedef struct {
    av_module *m;
    av_obj     o;
    i32       *symmap;    // module symbol -> object symbol
    i32        stext, sdata, srodata, sbss, stdata, stbss, sehframe;
    av_row    *rows;  i32 nrows, crows;
    av_dfn    *fns;   i32 nfns, cfns;
    b32        debug;
    b32        jit;
    i32        tlsstub[16];   // JIT: thread-local address stubs (object symbol + 1)
    struct av_vcent *vce; i32 nvc, cvce;   // vector constants in .rodata
    i32       *vct;  i32 cvct;            // and a hash table of them (entry + 1)
    i32        tlsindex;      // Win64: object symbol + 1 of _tls_index
} av_out;

typedef struct av_vcent { u64 h; iz off; i32 n; } av_vcent;

typedef struct {
    i32  first, last;
    i32 *succ;  i32 nsucc;
    b32  reach;
    b32  falls;     // no terminator: continues into the next block
    i32  next;      // next reachable block in layout order, or -1
    i32  bstart, bend;
    u64 *use, *def, *in, *out;
    iz   off;
} av_blk;

// stk: the stack offset above the return address (Win64: of the slot,
// also for a register argument); ref: Win64, passed by reference
typedef struct { i8 reg[2]; i64 stk; b32 mem, ref; } av_pabi;

typedef struct { iz at; i32 blk; iz base; } av_cgfix;   // see av_fixto_

typedef struct {
    av_module *m;
    av_fn     *f;
    av_out    *out;
    av_asm     a;
    av_blk    *blk;   i32 nblk;
    i32       *lblk;
    i32       *dense;           // value -> dense index or -1
    i32        nvals0;          // values when dense was made
    i32       *ro, *rs, *re;    // live ranges of dense value d: [rs, re) at ro[d] .. ro[d+1]
    iz        *ioff;            // code offset of each instruction (debug info)
    i32       *rv;    i32 nrv;  // dense -> value
    i32       *reg;             // value -> register or -1
    i32       *spill;           // value -> rbp offset, 0 if none
    i32       *nuse, *ndef;
    i32       *beg, *end;
    i32       *calls; i32 ncalls;
    i32       *asmpos; i32 nasmpos;
    u64        usedcs;
    i32        frame, rsa, sretoff, x87tmp, vtmp;
    av_pabi   *pabi;
    b32        retmem;
    i32        vgp, vfp;
    i64        vstk;
    av_cgfix  *fix; i32 nfix, cfix;
    b32        fused;
    b32        fusedsel;   // the flags of a compare, for the select that follows
    struct { i64 pool, lo; i32 n; iz base; } *swtab;   // jump tables made, for copies
    i32        nswtab, cswtab;
    i64        swpool;     // the pool index of the switch being lowered
    i32        fop;
    b32        ffloat;
    i32        lastline, lastfile;
    i32        cur;             // block being emitted
    i32       *tmp;  i32 ntmp, ctmp;
    av_dfn    *dfn;
    i32       *foldld;   // instruction -> 1 + the load folded into it as a memory operand
    u8        *folded;   // loads folded into the next instruction
    u8        *dead;     // optimized code: instructions whose result nothing reads
    i32       *extld;    // a widening cast -> 1 + the load it does as one extending load
    b32        fpo;      // no frame pointer: rbp is a register, the frame rsp-based
    b32        ymm;      // 256-bit registers in use: vzeroupper before calls and returns
    b32        yret;     // returns a 32-byte vector in ymm0
    u8        *xsave;    // value in a caller-saved register across calls: saved around them
    i32       *xslot;    // its save slot
    i32       *xcs, *xcv;   // calls: xcv[xcs[k] .. xcs[k+1]) are the values saved around call k
    i32        spdelta;  // fpo: how far rsp is below its place (arguments being pushed)
    i32        wsave;    // Win64: the bytes of saved registers below rbp (a multiple of 16)
    struct av_regset const *regs;   // the target's registers, for the allocator
    struct av_acg *A;    // AArch64 state
} av_cg;

// R11 is also the code generator's scratch, but only in calls, atomics
// and the parameter moves at entry: values living there do not get it
#define AV_NINTREGS 12
#define AV_NCALLER 7
#define AV_NFLTREGS 13   // xmm0-12; xmm13-15 are scratch

static int av_optbits_;   // for bisecting: passes to leave out (bits, see av_optimize_)

// The registers the allocator hands out, per target: in order of
// preference, the caller-saved ones first; argument registers (for hints);
// and the registers a call preserves (bits).
typedef struct av_regset {
    b32 a64;
    u8  nint, nintcaller, intregs[32];
    u8  nflt, nfltcaller, fltregs[32];
    u8  ngparg, nfparg, gparg[8], fparg[8];
    u8  sretarg;   // the hidden result pointer takes an argument register
    u64 kept;      // preserved across calls
    i8  retgp, retfp;   // results, as hints (-1: none)
    u8  positional;     // Win64: argument k takes the k-th register of either kind
} av_regset;

static const av_regset av_x86regs_ = {
    0, AV_NINTREGS, AV_NCALLER, {RSI, RDI, R8, R9, R10, R11, RDX, RBX, R12, R13, R14, R15},
    AV_NFLTREGS, AV_NFLTREGS, {XMM0, XMM1, XMM2, XMM3, XMM4, XMM5, XMM6, XMM7, XMM8, XMM9, XMM10, XMM11, XMM12},
    6, 8, {RDI, RSI, RDX, RCX, R8, R9}, {XMM0, XMM1, XMM2, XMM3, XMM4, XMM5, XMM6, XMM7},
    1, 1u << RBX | 1u << RBP | 1u << R12 | 1u << R13 | 1u << R14 | 1u << R15, -1, -1, 0,
};

// Win64: rax, rcx, rdx, r8-r11 and xmm0-5 caller-saved; rbx, rbp, rsi,
// rdi, r12-r15 and xmm6-15 callee-saved (xmm13-15, the code generator's
// scratch, are saved by functions that use floats)
#define AV_WKEPT ((u64)1 << RBX | (u64)1 << RBP | (u64)1 << RSI | (u64)1 << RDI | (u64)0xf << R12 \
                  | (u64)0x3ff << XMM6)
static const av_regset av_w64regs_ = {
    0, AV_NINTREGS, 5, {R8, R9, R10, R11, RDX, RSI, RDI, RBX, R12, R13, R14, R15},
    AV_NFLTREGS, 6, {XMM0, XMM1, XMM2, XMM3, XMM4, XMM5, XMM6, XMM7, XMM8, XMM9, XMM10, XMM11, XMM12},
    4, 4, {RCX, RDX, R8, R9}, {XMM0, XMM1, XMM2, XMM3},
    1, AV_WKEPT, -1, -1, 1,
};

// AArch64: x0-x13 and v0-v7, v16-v28 caller-saved; x19-x28 and v8-v15
// (their low halves) callee-saved
static const av_regset av_a64regs_ = {
    1, 24, 14, {9, 10, 11, 12, 13, 0, 1, 2, 3, 4, 5, 6, 7, 8, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28},
    29, 21, {48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 32, 33, 34, 35, 36, 37, 38, 39,
             40, 41, 42, 43, 44, 45, 46, 47},
    8, 8, {0, 1, 2, 3, 4, 5, 6, 7}, {32, 33, 34, 35, 36, 37, 38, 39},
    0, (u64)0x1ff80000 | (u64)0xff << 40, 0, 32, 0,
};

static void av_cgerr_(av_cg *g, i32 ins, char const *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    av_fn *f = g->f;
    i32 block = 0, line = 0, file = 0;
    if (ins >= 0 && ins < f->nins) {
        line = f->ins[ins].line;
        file = f->ins[ins].file;
        for (i32 i = ins; i >= 0; i--) {
            if (f->ins[i].op == O_LABEL) {
                block = (i32)f->ins[i].imm;
                break;
            }
        }
    }
    av_adderr_(g->m, g->m->syms[f->sym].name, block, ins, line, file, fmt, ap);
    va_end(ap);
}

// Collect the values an instruction reads into g->tmp.
static i32 av_uses_(av_cg *g, av_ins *in)
{
    g->ntmp = 0;
    av_module *m = g->m;
    switch (in->op) {
    case O_ASM: {
        struct av_asmrec *r = &g->f->asms[in->imm];
        GROW(m, g->tmp, g->ntmp, g->ctmp, r->nout + r->nin + 1);
        for (i32 i = 0; i < r->nout + r->nin; i++) if (r->op[i].val) g->tmp[g->ntmp++] = r->op[i].val;
        return g->ntmp;
    }
    case O_CALL:
        GROW(m, g->tmp, g->ntmp, g->ctmp, (i32)in->imm + 2);
        g->tmp[g->ntmp++] = in->a;
        if (in->idx) g->tmp[g->ntmp++] = in->idx;
        for (i64 k = 0; k < in->imm; k++) g->tmp[g->ntmp++] = (i32)g->f->pool[in->b + k];
        return g->ntmp;
    case O_LABEL: case O_JMP: case O_UNREACH:
        return 0;
    case O_ATOMIC:
        GROW(m, g->tmp, g->ntmp, g->ctmp, 3);
        if (in->a) g->tmp[g->ntmp++] = in->a;
        if (in->b) g->tmp[g->ntmp++] = in->b;
        if (in->imm) g->tmp[g->ntmp++] = (i32)in->imm;
        return g->ntmp;
    default: {
        GROW(m, g->tmp, g->ntmp, g->ctmp, 5);
        i32 fl = g->foldld ? g->foldld[in - g->f->ins] : 0;
        av_ins *ld = fl ? &g->f->ins[fl - 1] : 0;
        if (in->a && (!ld || in->a != ld->dst)) g->tmp[g->ntmp++] = in->a;
        if (in->b && av_bval_(in->op) && (!ld || in->b != ld->dst)) g->tmp[g->ntmp++] = in->b;
        if (in->idx) g->tmp[g->ntmp++] = in->idx;
        if (ld) {   // the folded load's address is read here
            g->tmp[g->ntmp++] = ld->a;
            if (ld->idx) g->tmp[g->ntmp++] = ld->idx;
        }
        return g->ntmp;
    }
    }
}

static i32 av_def_(av_cg *g, av_ins *in)
{
    if (in->dst && g->f->vals[in->dst].kind == V_REG) return in->dst;
    return 0;
}

static b32 av_bitget_(u64 *s, i32 i) { return (s[i >> 6] >> (i & 63)) & 1; }
static void av_bitset_(u64 *s, i32 i) { s[i >> 6] |= (u64)1 << (i & 63); }

// Sort idx[0..n) by key[idx[i]], stably.
static void av_sort_(av_module *m, i32 *idx, i32 n, i32 *key)
{
    i32 *tmp = NEW(m, n, i32);
    for (i32 w = 1; w < n; w *= 2) {
        for (i32 lo = 0; lo < n; lo += 2*w) {
            i32 mid = lo + w < n ? lo + w : n;
            i32 hi  = lo + 2*w < n ? lo + 2*w : n;
            i32 i = lo, j = mid, k = lo;
            while (i < mid && j < hi) tmp[k++] = key[idx[j]] < key[idx[i]] ? idx[j++] : idx[i++];
            while (i < mid) tmp[k++] = idx[i++];
            while (j < hi)  tmp[k++] = idx[j++];
        }
        av_cpy_(idx, tmp, (iz)n * (iz)sizeof(i32));
    }
}

// Split into blocks, find successors and reachable code.
static b32 av_blocks_(av_cg *g)
{
    av_fn *f = g->f;
    av_module *m = g->m;
    i32 nb = 1;
    for (i32 i = 0; i < f->nins; i++) nb += f->ins[i].op == O_LABEL;
    g->blk  = NEW(m, nb, av_blk);
    g->lblk = NEW(m, f->nlbls, i32);
    for (i32 l = 0; l < f->nlbls; l++) g->lblk[l] = -1;
    g->lblk[0] = 0;
    i32 b = 0;
    g->blk[0].first = 0;
    for (i32 i = 0; i < f->nins; i++) {
        if (f->ins[i].op == O_LABEL) {
            g->blk[b].last = i - 1;
            b++;
            g->blk[b].first = i;
            g->lblk[f->ins[i].imm] = b;
        }
    }
    g->blk[b].last = f->nins - 1;
    g->nblk = nb;

    b32 ok = 1;
    for (i32 k = 0; k < nb; k++) {
        av_blk *bk = &g->blk[k];
        av_ins *t = bk->last >= bk->first ? &f->ins[bk->last] : 0;
        if (t && t->op == O_LABEL) t = 0;
        i32 targets[2], nt = 0;
        i64 *tab = 0;
        i64 ntab = 0;
        if (!t || !av_isterm_(t->op)) {
            bk->falls = 1;
            if (k + 1 < nb) targets[nt++] = -(k + 3);   // block k+1, not a label
        } else if (t->op == O_JMP) {
            targets[nt++] = (i32)t->imm;
        } else if (t->op == O_BR) {
            targets[nt++] = t->b;
            targets[nt++] = (i32)t->imm;
        } else if (t->op == O_SWITCH) {
            targets[nt++] = t->b;
            tab  = f->pool + t->imm + 1;
            ntab = f->pool[t->imm];
        }
        bk->succ = NEW(m, nt + ntab, i32);
        for (i64 j = 0; j < nt + ntab; j++) {
            i32 l = j < nt ? targets[j] : (i32)tab[2*(j - nt) + 1];
            i32 s = l < 0 ? -l - 2 : g->lblk[l];
            if (s < 0) {
                av_cgerr_(g, bk->last, "jump to label @%d, which is never placed", l);
                ok = 0;
                continue;
            }
            bk->succ[bk->nsucc++] = s;
        }
    }
    if (!ok) return 0;

    // reachability
    i32 *stack = NEW(m, nb, i32), sp = 0;
    stack[sp++] = 0;
    g->blk[0].reach = 1;
    while (sp) {
        av_blk *bk = &g->blk[stack[--sp]];
        for (i32 j = 0; j < bk->nsucc; j++) {
            if (!g->blk[bk->succ[j]].reach) {
                g->blk[bk->succ[j]].reach = 1;
                stack[sp++] = bk->succ[j];
            }
        }
    }
    av_blk *last = &g->blk[nb - 1];
    if (last->reach && last->falls && f->ret != AV_VOID) {
        av_cgerr_(g, last->last >= 0 ? last->last : 0,
                  "control reaches the end of a function returning %T", f->ret);
        return 0;
    }
    i32 nxt = -1;
    for (i32 k = nb - 1; k >= 0; k--) {
        g->blk[k].next = nxt;
        if (g->blk[k].reach) nxt = k;
    }
    return 1;
}

static void av_liveness_(av_cg *g)
{
    av_fn *f = g->f;
    av_module *m = g->m;
    g->dense = NEW(m, f->nvals, i32);
    g->nvals0 = f->nvals;
    g->rv    = NEW(m, f->nvals, i32);
    g->nuse  = NEW(m, f->nvals, i32);
    g->ndef  = NEW(m, f->nvals, i32);
    g->nrv = 0;
    for (i32 v = 0; v < f->nvals; v++) {
        g->dense[v] = -1;
        if (f->vals[v].kind == V_REG) {
            g->dense[v] = g->nrv;
            g->rv[g->nrv++] = v;
        }
    }
    i32 W = (g->nrv + 63) / 64;
    for (i32 k = 0; k < g->nblk; k++) {
        av_blk *b = &g->blk[k];
        b->use = NEW(m, 4*(iz)W, u64);
        b->def = b->use + W;
        b->in  = b->use + 2*W;
        b->out = b->use + 3*W;
        b->bstart = 2*b->first + 1;
        b->bend   = 2*b->last + 3;
        if (!b->reach) continue;
        if (k == 0) {
            for (i32 p = 0; p < f->nparams; p++) {
                i32 v = f->params[p];
                if (g->dense[v] >= 0) {
                    av_bitset_(b->def, g->dense[v]);
                    g->ndef[v]++;
                }
            }
        }
        for (i32 i = b->first; i <= b->last; i++) {
            av_ins *in = &f->ins[i];
            i32 n = av_uses_(g, in);
            for (i32 j = 0; j < n; j++) {
                i32 d = g->dense[g->tmp[j]];
                if (d < 0) continue;
                g->nuse[g->tmp[j]]++;
                if (!av_bitget_(b->def, d)) av_bitset_(b->use, d);
            }
            i32 dv = av_def_(g, in);
            if (dv) {
                av_bitset_(b->def, g->dense[dv]);
                g->ndef[dv]++;
            }
        }
    }
    for (b32 changed = 1; changed;) {
        changed = 0;
        for (i32 k = g->nblk - 1; k >= 0; k--) {
            av_blk *b = &g->blk[k];
            if (!b->reach) continue;
            for (i32 w = 0; w < W; w++) {
                u64 o = 0;
                for (i32 j = 0; j < b->nsucc; j++) o |= g->blk[b->succ[j]].in[w];
                u64 in = b->use[w] | (o & ~b->def[w]);
                if (o != b->out[w] || in != b->in[w]) changed = 1;
                b->out[w] = o;
                b->in[w]  = in;
            }
        }
    }
}

// move e's cursor past its ranges ended by position p
static void av_rcursor_(i32 *cur, i32 *ro, i32 *re, i32 e, i32 p)
{
    while (cur[e] < ro[e + 1] && re[cur[e]] <= p) cur[e]++;
}

// whether intervals e (from its cursor on) and d overlap anywhere
static b32 av_rmeet_(i32 *cur, i32 *ro, i32 *rs, i32 *re, i32 e, i32 d)
{
    i32 i = cur[e], j = ro[d];
    while (i < ro[e + 1] && j < ro[d + 1]) {
        if (rs[i] < re[j] && rs[j] < re[i]) return 1;
        if (re[i] < re[j]) i++;
        else j++;
    }
    return 0;
}

// Register allocation: linear scan over live ranges with holes. A value's
// positions (2i+2 for instruction i, block edges odd) are a sorted list of
// ranges, one per stretch of blocks in layout order where it is live; two
// values conflict only where ranges overlap (touching ends do not: an
// operand's last use and a result share an instruction). Values that do
// not fit stay in memory whole; the one spilled is the lightest by uses,
// weighted by loop depth.
// Whether the code for an instruction may use RDX: calls and returns
// (arguments, results), atomics, va_list work, inline asm, block copies,
// division, x87 values, symbols too far for a 32-bit displacement.
static b32 av_usesrdx_(av_cg *g, av_ins *in)
{
    av_fn *f = g->f;
    switch (in->op) {
    case O_CALL: case O_RET: case O_ATOMIC: case O_VAARG: case O_VASTART: case O_ASM: case O_COPYMEM:
        return 1;
    case O_BIN:
        if (in->sub == B_DIV || in->sub == B_UDIV || in->sub == B_REM || in->sub == B_UREM || in->sub == B_UMULH) return 1;
        break;
    case O_CMP:
        if (in->sub == CO_UMULO) return 1;   // mul: rdx:rax
        break;
    case O_LOAD: case O_STORE:
        if (av_isagg_(in->type)) return 1;
        break;
    }
    if (in->type == AV_F80 || (in->dst && f->vals[in->dst].type == AV_F80)) return 1;
    i32 nu = av_uses_(g, in);
    for (i32 q = 0; q < nu; q++) {
        av_value *x = &f->vals[g->tmp[q]];
        if (x->type == AV_F80 || (x->kind == V_SYM && !av_fits32_(x->imm))) return 1;
    }
    return 0;
}

// An instruction with no effect but its result.
static b32 av_pure_(av_ins *in)
{
    switch (in->op) {
    case O_COPY: case O_UN: case O_CMP: case O_CAST: case O_SELECT: return in->type != AV_F80;
    case O_BIN: return in->type != AV_F80 && in->sub != B_DIV && in->sub != B_UDIV
                    && in->sub != B_REM && in->sub != B_UREM;
    default: return 0;
    }
}

static void av_regalloc_(av_cg *g)
{
    av_fn *f = g->f;
    av_module *m = g->m;
    i32 n = g->nrv;
    g->beg   = NEW(m, n, i32);
    g->end   = NEW(m, n, i32);
    g->reg   = NEW(m, f->nvals, i32);
    g->spill = NEW(m, f->nvals, i32);
    g->calls = NEW(m, f->nins, i32);
    for (i32 v = 0; v < f->nvals; v++) g->reg[v] = -1;
    // loop depth of each instruction (a jump back to an earlier block
    // closes a loop over the layout between)
    // (one loop per header, however many jumps lead back to it)
    i32 *depth = NEW(m, f->nins + 1, i32), *backto = NEW(m, g->nblk + 1, i32);
    for (i32 k = 0; k < g->nblk; k++) backto[k] = -1;
    for (i32 k = 0; k < g->nblk; k++) {
        av_blk *b = &g->blk[k];
        if (!b->reach || b->first > b->last) continue;
        av_ins *lb = &f->ins[b->first];
        if (lb->op == O_LABEL && av_iscold_(f, (i32)lb->imm)) continue;   // laid out last: not a loop
        for (i32 j = 0; j < b->nsucc; j++) {
            i32 t = b->succ[j];
            if (g->blk[t].first > b->first) continue;
            if (b->last > backto[t]) backto[t] = b->last;
        }
    }
    for (i32 t = 0; t < g->nblk; t++) {
        if (backto[t] < 0) continue;
        depth[g->blk[t].first]++;
        depth[backto[t] + 1]--;
    }
    for (i32 i = 1; i <= f->nins; i++) depth[i] += depth[i - 1];
    // ranges, block by block: from the block's start (live in) or the
    // first mention, to its end (live out) or the last; and weights: uses
    // and definitions, 8 times more per loop level
    struct { i32 s, e, next; } *rp = 0;
    i32 nrp = 0, crp = 0;
    i32 *head = NEW(m, n, i32), *tail = NEW(m, n, i32), *open = NEW(m, n, i32), *opened = NEW(m, n, i32);
    i64 *wt = NEW(m, n, i64);
    i32 *r11use = NEW(m, f->nins + 1, i32), nr11 = 0;   // where R11 is scratch
    i32 *rdxuse = NEW(m, f->nins + 1, i32), nrdx = 0;   // where RDX is
    struct { i32 d, s, e; } *br = 0;   // one block's ranges, latest first
    i32 nbr = 0, cbr = 0;
    for (i32 d = 0; d < n; d++) head[d] = tail[d] = open[d] = -1;
    for (i32 k = 0; k < g->nblk; k++) {
        av_blk *b = &g->blk[k];
        if (!b->reach) continue;
        for (i32 i = b->first; i <= b->last; i++) {
            av_ins *in = &f->ins[i];
            i32 pos = 2*i + 2;
            if (in->op == O_CALL) g->calls[g->ncalls++] = pos;
            if (in->op == O_CALL || in->op == O_ATOMIC) r11use[nr11++] = pos;
            if (!g->regs->a64 && av_usesrdx_(g, in)) rdxuse[nrdx++] = pos;
            if (in->op == O_ASM) {
                if (!g->asmpos) g->asmpos = NEW(m, f->nins, i32);
                g->asmpos[g->nasmpos++] = pos;
            }
            i64 w = (i64)1 << 3*(depth[i] < 6 ? depth[i] : 6);
            i32 nu = av_uses_(g, in);
            for (i32 j = 0; j < nu; j++) {
                i32 d = g->dense[g->tmp[j]];
                if (d >= 0) wt[d] += w;
            }
            i32 dv = av_def_(g, in);
            if (dv && g->dense[dv] >= 0) wt[g->dense[dv]] += w;
        }
        // backwards from the live-out set: a value is live from its
        // definition (or the block's start) to its last use (or the end)
        i32 no = 0;
        nbr = 0;
        for (i32 d = 0; d < n; d++) {
            if (!b->out[d >> 6]) { d |= 63; continue; }
            if (av_bitget_(b->out, d)) { open[d] = b->bend; opened[no++] = d; }
        }
        for (i32 i = b->last; i >= b->first; i--) {
            av_ins *in = &f->ins[i];
            i32 pos = 2*i + 2;
            i32 dv = av_def_(g, in);
            i32 dd = dv ? g->dense[dv] : -1;
            if (dd >= 0 && open[dd] < 0 && f->optimized && av_pure_(in)) {
                // a result nothing reads (a copy jump threading left, say)
                if (!g->dead) g->dead = NEW(m, f->nins, u8);
                g->dead[i] = 1;
            }
            if (dd >= 0) {
                GROW(m, br, nbr, cbr, nbr + 1);
                br[nbr].d = dd;
                br[nbr].s = pos;
                br[nbr].e = open[dd] >= 0 ? open[dd] : pos;
                nbr++;
                open[dd] = -1;
            }
            i32 nu = av_uses_(g, in);
            for (i32 j = 0; j < nu; j++) {
                i32 d = g->dense[g->tmp[j]];
                if (d >= 0 && open[d] < 0) { open[d] = pos; opened[no++] = d; }
            }
        }
        for (i32 j = 0; j < no; j++) {
            i32 d = opened[j];
            if (open[d] < 0) continue;
            b32 param = 0;
            for (i32 p = 0; p < f->nparams && k == 0 && !param; p++) param = g->dense[f->params[p]] == d;
            GROW(m, br, nbr, cbr, nbr + 1);
            br[nbr].d = d;
            br[nbr].s = param ? 0 : b->bstart;
            br[nbr].e = open[d];
            nbr++;
            open[d] = -1;
        }
        // into each value's list, in order; touching ranges merge
        for (i32 j = nbr - 1; j >= 0; j--) {
            i32 d = br[j].d, s0 = br[j].s, e0 = br[j].e;
            if (tail[d] >= 0 && rp[tail[d]].e >= s0) {
                if (e0 > rp[tail[d]].e) rp[tail[d]].e = e0;
                continue;
            }
            PUSH(m, rp, nrp, crp);
            rp[nrp - 1].s = s0;
            rp[nrp - 1].e = e0;
            rp[nrp - 1].next = -1;
            if (tail[d] >= 0) rp[tail[d]].next = nrp - 1;
            else head[d] = nrp - 1;
            tail[d] = nrp - 1;
        }
    }
    // flattened: interval d's ranges are rs/re[ro[d] .. ro[d+1])
    i32 *ro = NEW(m, n + 1, i32), *rs = NEW(m, nrp + 1, i32), *re = NEW(m, nrp + 1, i32);
    g->ro = ro;
    g->rs = rs;
    g->re = re;
    for (i32 d = 0, at = 0; d < n; d++) {
        ro[d] = at;
        for (i32 x = head[d]; x >= 0; x = rp[x].next) { rs[at] = rp[x].s; re[at] = rp[x].e; at++; }
        ro[d + 1] = at;
        g->beg[d] = ro[d] < at ? rs[ro[d]] : INT32_MAX;
        g->end[d] = ro[d] < at ? re[at - 1] : INT32_MIN;
        // weight per length: spilling a short interval frees little, a
        // long one with few uses much
        i64 len = 0;
        for (i32 x = ro[d]; x < at; x++) len += re[x] - rs[x];
        wt[d] = wt[d] * 256 / (len + 16);
        // a value used within a few instructions of where it is made frees
        // little in memory: its reload needs a register about as long
        if (len <= 6) wt[d] = (i64)1 << 50;
    }

    i32 *order = NEW(m, n, i32), no = 0;
    for (i32 d = 0; d < n; d++) {
        i32 v = g->rv[d];
        if (g->beg[d] > g->end[d] || !g->nuse[v]) continue;   // never live
        b32 atasm = 0;   // live at an inline asm: in memory, so the asm has every register
        for (i32 k = 0; k < g->nasmpos && !atasm; k++) {
            for (i32 x = ro[d]; x < ro[d + 1] && !atasm; x++) {
                atasm = rs[x] <= g->asmpos[k] && g->asmpos[k] <= re[x];
            }
        }
        av_type vt = f->vals[v].type;
        if ((g->out->debug && !g->m->opt && (f->vals[v].flags & VF_NAMED)) || vt == AV_F80 || atasm
                || (av_isvec_(vt) && !av_vregw_(m, vt))) {
            g->spill[v] = 1;   // forced into memory; offset set later
            continue;
        }
        order[no++] = d;
    }
    av_sort_(m, order, no, g->beg);
    // hints: a parameter wants its argument register, a call argument the
    // register it is passed in, and the two sides of a copy each other
    i32 *hreg = NEW(m, n, i32), *hval = NEW(m, n, i32), *hop = NEW(m, n, i32);
    for (i32 d = 0; d < n; d++) hreg[d] = hval[d] = hop[d] = -1;
    for (i32 p = 0; p < f->nparams && g->pabi; p++) {
        i32 d = g->dense[f->params[p]];
        if (d >= 0 && !g->pabi[p].mem) hreg[d] = g->pabi[p].reg[0];
    }
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_COPY && f->vals[in->a].kind == V_REG && in->dst) {
            i32 x = g->dense[in->dst], y = g->dense[in->a];
            if (x >= 0 && y >= 0) {
                if (hval[x] < 0) hval[x] = y;
                if (hval[y] < 0) hval[y] = x;
            }
        } else if ((in->op == O_BIN || in->op == O_UN || in->op == O_CAST) && in->dst
                   && f->vals[in->dst].kind == V_REG) {
            // the result where an operand was (two-address code): the first, or
            // either of a commutative operation
            i32 x = g->dense[in->dst];
            b32 comm = in->op == O_BIN && (in->sub == B_ADD || in->sub == B_MUL || in->sub == B_AND
                                           || in->sub == B_OR || in->sub == B_XOR);
            i32 y = f->vals[in->a].kind == V_REG ? g->dense[in->a] : -1;
            if (y < 0 && comm && f->vals[in->b].kind == V_REG) y = g->dense[in->b];
            if (x >= 0 && y >= 0 && av_inxmm_(f->vals[in->dst].type) == av_inxmm_(f->vals[g->rv[y]].type)) hop[x] = y;
        } else if ((in->op == O_RET && in->a) || (in->op == O_CALL && in->dst)) {
            // a result where it is returned (AArch64: x0 or v0)
            i32 v = in->op == O_RET ? in->a : in->dst;
            i32 d = f->vals[v].kind == V_REG ? g->dense[v] : -1;
            i32 r = av_isflt_(f->vals[v].type) ? g->regs->retfp : av_isagg_(f->vals[v].type) || av_isvec_(f->vals[v].type) ? -1 : g->regs->retgp;
            if (d >= 0 && hreg[d] < 0 && r >= 0) hreg[d] = r;
        }
        if (in->op == O_CALL) {
            av_regset const *rs = g->regs;
            i32 ngp = in->type != AV_VOID && av_isagg_(in->type) ? rs->sretarg : 0, nsse = 0;
            for (i64 k = 0; k < in->imm; k++) {
                i32 v = (i32)f->pool[in->b + k];
                av_type t = f->vals[v].type;
                if (av_isagg_(t) || t == AV_F80 || av_isvec_(t)) break;
                if (rs->positional) nsse = ngp;   // Win64: one count for both kinds
                i32 r = av_isflt_(t) ? (nsse < rs->nfparg ? rs->fparg[nsse++] : -1)
                                     : (ngp < rs->ngparg ? rs->gparg[ngp++] : -1);
                if (rs->positional) ngp = nsse > ngp ? nsse : ngp;
                i32 d = g->dense[v];
                if (r >= 0 && d >= 0 && hreg[d] < 0) hreg[d] = r;
            }
        }
    }
    // the scan: active intervals cover the current position, inactive ones
    // are in a hole there; cur[e] is e's first range not ended before it
    i32 *cur = NEW(m, n, i32);
    for (i32 d = 0; d < n; d++) cur[d] = ro[d];
    #define COVERS(E, P) (av_rcursor_(cur, ro, re, E, P), cur[E] < ro[(E) + 1] && rs[cur[E]] <= (P))
    i32 *act = NEW(m, n + 1, i32), *ina = NEW(m, n + 1, i32), *tmp = NEW(m, n + 1, i32), na = 0, ni = 0;
    for (i32 oi = 0; oi < no; oi++) {
        i32 d = order[oi], v = g->rv[d], p = g->beg[d], nt = 0, k = 0;
        for (i32 j = 0; j < ni; j++) {
            i32 e = ina[j];
            if (g->end[e] <= p) continue;
            if (COVERS(e, p)) tmp[nt++] = e;
            else ina[k++] = e;
        }
        ni = k;
        k = 0;
        for (i32 j = 0; j < na; j++) {
            i32 e = act[j];
            if (g->end[e] <= p) continue;
            if (COVERS(e, p)) act[k++] = e;
            else ina[ni++] = e;
        }
        na = k;
        for (i32 j = 0; j < nt; j++) act[na++] = tmp[j];
        b32 flt = av_inxmm_(f->vals[v].type), cross = 0;
        i64 xcost = 0;   // saving it around the calls it crosses (weighted like wt)
        i64 dlen = 0;
        for (i32 x = ro[d]; x < ro[d + 1] && g->ncalls; x++) {
            dlen += re[x] - rs[x];
            i32 lo = 0, hi = g->ncalls;   // first call after the range's start
            while (lo < hi) {
                i32 mid = (lo + hi) / 2;
                if (g->calls[mid] <= rs[x]) lo = mid + 1;
                else hi = mid;
            }
            for (; lo < g->ncalls && g->calls[lo] < re[x]; lo++) {
                cross = 1;
                i32 ci = g->calls[lo] / 2 - 1;
                xcost += (i64)2 << 3*(depth[ci] < 6 ? depth[ci] : 6);
            }
        }
        xcost = xcost * 256 / (dlen + 16);
        b32 xok = cross && xcost < wt[d] && (!flt || f->vals[v].type == AV_F32 || f->vals[v].type == AV_F64)
                  && !(av_optbits_ & 32768);
        // the registers it may have, and which are taken where it lives
        // (across calls without saving: only those calls keep)
        av_regset const *rset = g->regs;
        u8 ok[64] = {0}, busy[64] = {0};
        i32 nr = flt ? rset->nflt : rset->nint, ncr = flt ? rset->nfltcaller : rset->nintcaller;
        u8 const *regs = flt ? rset->fltregs : rset->intregs;
        for (i32 j = cross && !xok ? ncr : 0; j < nr; j++) ok[regs[j]] = 1;
        if (!flt && g->fpo) ok[RBP] = 1;
        if (!flt && !rset->a64) {   // R11: not at entry, nor where a call or atomic uses it
            b32 bad = p <= 1;
            for (i32 x = ro[d]; x < ro[d + 1] && !bad; x++) {
                i32 lo = 0, hi = nr11;   // first use at or after the range's start
                while (lo < hi) {
                    i32 mid = (lo + hi) / 2;
                    if (r11use[mid] < rs[x]) lo = mid + 1;
                    else hi = mid;
                }
                bad = lo < nr11 && r11use[lo] <= re[x];
            }
            if (bad) ok[R11] = 0;
            // RDX: not at entry (but for the parameter arriving there, whose
            // move is then none), nor where an instruction needs it
            bad = p <= 1 && !(hreg[d] == RDX && (f->vals[v].flags & VF_PARAM) && !f->variadic);
            for (i32 x = ro[d]; x < ro[d + 1] && !bad; x++) {
                i32 lo = 0, hi = nrdx;
                while (lo < hi) {
                    i32 mid = (lo + hi) / 2;
                    if (rdxuse[mid] < rs[x]) lo = mid + 1;
                    else hi = mid;
                }
                bad = lo < nrdx && rdxuse[lo] <= re[x];
            }
            if (bad) ok[RDX] = 0;
        }
        for (i32 j = 0; j < na; j++) busy[g->reg[g->rv[act[j]]]] = 1;
        for (i32 j = 0; j < ni; j++) {
            i32 e = ina[j], r = g->reg[g->rv[e]];
            if (ok[r] && !busy[r] && av_rmeet_(cur, ro, rs, re, e, d)) busy[r] = 1;
        }
        i32 pick = -1;
        i32 want[3] = {hval[d] >= 0 ? g->reg[g->rv[hval[d]]] : -1, hop[d] >= 0 ? g->reg[g->rv[hop[d]]] : -1, hreg[d]};
        for (i32 h = 0; h < 3 && pick < 0; h++) {
            if (want[h] >= 0 && ok[want[h]] && !busy[want[h]]) pick = want[h];
        }
        for (i32 r = 0; r <= nr && pick < 0; r++) {
            // in preference order; across calls the callee-saved ones first
            i32 j = cross && r < nr - ncr ? r + ncr : cross && r < nr ? r - (nr - ncr) : r;
            i32 rr = j < nr ? regs[j] : !flt && g->fpo ? RBP : -1;
            if (rr >= 0 && ok[rr] && !busy[rr]) pick = rr;
        }
        if (pick < 0) {
            // take the register whose conflicting intervals weigh least,
            // if less than this one (or as much, but ending later)
            i64 cost[64] = {0};
            i32 last[64] = {0};
            for (i32 j = 0; j < na + ni; j++) {
                i32 e = j < na ? act[j] : ina[j - na], r = g->reg[g->rv[e]];
                if (!ok[r] || (j >= na && !av_rmeet_(cur, ro, rs, re, e, d))) continue;
                cost[r] += wt[e];
                if (g->end[e] > last[r]) last[r] = g->end[e];
            }
            i32 best = -1;
            for (i32 r = 0; r < 64; r++) {
                if (!ok[r]) continue;
                if (best < 0 || cost[r] < cost[best] || (cost[r] == cost[best] && last[r] > last[best])) best = r;
            }
            if (best >= 0 && (cost[best] < wt[d] || (cost[best] == wt[d] && last[best] > g->end[d]))) {
                pick = best;
                k = 0;
                for (i32 j = 0; j < na; j++) {
                    i32 e = act[j], ev = g->rv[e];
                    if (g->reg[ev] == pick) { g->reg[ev] = -1; g->spill[ev] = 1; }
                    else act[k++] = e;
                }
                na = k;
                k = 0;
                for (i32 j = 0; j < ni; j++) {
                    i32 e = ina[j], ev = g->rv[e];
                    if (g->reg[ev] == pick && av_rmeet_(cur, ro, rs, re, e, d)) { g->reg[ev] = -1; g->spill[ev] = 1; }
                    else ina[k++] = e;
                }
                ni = k;
            }
        }
        if (pick < 0) {
            g->spill[v] = 1;
            continue;
        }
        g->reg[v] = pick;
        act[na++] = d;
        if (rset->kept >> pick & 1) g->usedcs |= (u64)1 << pick;
    }
    #undef COVERS
    // values left in caller-saved registers across calls: which calls
    if (g->ncalls) {
        i32 *cnt = NEW(m, g->ncalls + 1, i32);
        for (i32 pass = 0; pass < 2; pass++) {
            for (i32 d = 0; d < n; d++) {
                i32 v = g->rv[d], r = g->reg[v];
                if (r < 0 || (g->regs->kept >> r & 1)) continue;
                for (i32 x = ro[d]; x < ro[d + 1]; x++) {
                    i32 lo = 0, hi = g->ncalls;
                    while (lo < hi) {
                        i32 mid = (lo + hi) / 2;
                        if (g->calls[mid] <= rs[x]) lo = mid + 1;
                        else hi = mid;
                    }
                    for (; lo < g->ncalls && g->calls[lo] < re[x]; lo++) {
                        if (f->ins[g->calls[lo] / 2 - 1].dst == v) continue;   // the call sets it: not live across
                        if (!pass) { cnt[lo]++; continue; }
                        g->xcv[g->xcs[lo] + cnt[lo]++] = v;
                        if (!g->xsave) {
                            g->xsave = NEW(m, f->nvals, u8);
                            g->xslot = NEW(m, f->nvals, i32);
                        }
                        g->xsave[v] = 1;
                    }
                }
            }
            if (!pass) {
                g->xcs = NEW(m, g->ncalls + 1, i32);
                for (i32 k = 0; k < g->ncalls; k++) g->xcs[k + 1] = g->xcs[k] + cnt[k];
                g->xcv = NEW(m, g->xcs[g->ncalls] + 1, i32);
                for (i32 k = 0; k < g->ncalls; k++) cnt[k] = 0;
            }
        }
    }
}

// Lay out the frame below rbp: saved registers, the register save area
// for varargs, the hidden return pointer, spills and stack objects.
static void av_frame_(av_cg *g)
{
    av_fn *f = g->f;
    i64 off = 0;
    av_dfn *df = g->dfn;
    df->ncs = 0;
    for (i32 r = 0; r < 16; r++) {
        if (g->usedcs & (1u << r)) {
            off += 8;
            df->csreg[df->ncs] = (u8)r;
            df->csoff[df->ncs++] = (i32)-off;
        }
    }
    if (av_win_(g->m)) {   // xmm6-15 (all 16 bytes), right below; no register save area
        for (i32 r = XMM6; r <= XMM15; r++) {
            if (!(g->usedcs >> r & 1)) continue;
            off = (off + 16 + 15) & -16;
            df->csreg[df->ncs] = (u8)r;
            df->csoff[df->ncs++] = (i32)-off;
        }
        off = (off + 15) & -16;
        g->wsave = (i32)off;
    } else if (f->variadic) {
        off = (off + 176 + 15) & -16;
        g->rsa = (i32)-off;
    }
    if (g->retmem) {
        off += 8;
        g->sretoff = (i32)-off;
    }
    b32 x87 = 0;
    for (i32 v = 0; v < f->nvals; v++) {
        if (f->vals[v].type == AV_F80) x87 = 1;
        if (g->xsave && g->xsave[v]) {
            off += 8;
            g->xslot[v] = (i32)-off;
        }
        if (g->spill[v]) {
            av_type vt = f->vals[v].type;
            if (vt == AV_F80) off = (off + 16 + 15) & -16;
            else if (av_isvec_(vt)) off = (off + av_vbytes_(vt) + 15) & -16;
            else off += 8;
            g->spill[v] = (i32)-off;
        }
    }
    if (x87) {
        off = (off + 16 + 15) & -16;
        g->x87tmp = (i32)-off;
    }
    b32 vec = 0;   // vector scratch: values taken apart in memory
    for (i32 i = 0; i < f->nins && !vec; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_VOP) {
            av_type t = in->type;
            i32 ls = in->sub == VO_SETLANE ? av_lsize_(av_vlane_(t)) : 0;
            b32 fastset = av_vbytes_(t) == 16 && (ls == 2 || ls == 8 || (ls == 4 && !in->imm)
                                                  || ((g->m->cpu & AV_SSE41) && !av_isflt_(av_vlane_(t))));
            vec = (in->sub == VO_SETLANE && !fastset) || in->sub == VO_SHUF || in->sub == VO_X86
               || ((in->sub == VO_SHL || in->sub == VO_SHR || in->sub == VO_USHR) && !av_isvec_(f->vals[in->b].type)
                   && f->vals[in->b].kind != V_INT);
        } else if (in->op == O_CALL && av_isvec_(in->type)) {
            vec = av_classify_(g->m, in->type).mem;
        }
    }
    if (vec) {
        off = (off + 96 + 15) & -16;
        g->vtmp = (i32)-off;
    }
    for (i32 s = 0; s < f->nslots; s++) {
        av_slot *sl = &f->slots[s];
        if ((sl->param && g->pabi[sl->param - 1].mem) || sl->gone) continue;
        off = (off + sl->size + sl->align - 1) & -(i64)sl->align;
        if (off > 0x7fff0000) {
            av_cgerr_(g, -1, "stack frame too large");
            off = 0;
        }
        sl->off = (i32)-off;
    }
    g->frame = (i32)((off + 15) & -16);
}

// Win64: argument k in the k-th register or stack slot (see av_wabi_)
static void av_wparamabi_(av_cg *g)
{
    av_fn *f = g->f;
    g->retmem = av_wabi_(g->m, f->ret, 1) == WA_REF;
    i32 k = g->retmem;
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        av_type t = f->vals[v].type;
        av_pabi *pa = &g->pabi[p];
        pa->reg[0] = pa->reg[1] = -1;
        if (f->vals[v].flags & VF_CHAIN) {   // the static chain
            pa->reg[0] = R10;
            continue;
        }
        i32 how = av_wabi_(g->m, t, 0);
        pa->ref = how == WA_REF;
        pa->stk = 8*k;
        if (k < 4) pa->reg[0] = (i8)(how == WA_FLT ? XMM0 + k : av_wgpargs_[k]);
        else if (!pa->ref) pa->mem = 1;
        if (pa->mem && av_isagg_(t)) f->slots[f->vals[v].ref].off = (i32)(16 + pa->stk);
        k++;
    }
    g->vgp = k;
    g->vfp = 0;
    g->vstk = 8*k;
}

static void av_paramabi_(av_cg *g)
{
    av_fn *f = g->f;
    g->pabi = NEW(g->m, f->nparams, av_pabi);
    if (av_win_(g->m)) {
        av_wparamabi_(g);
        return;
    }
    av_abi ra = f->ret != AV_VOID ? av_classify_(g->m, f->ret) : (av_abi){0, {0, 0}, 0, 0};
    g->retmem = f->ret != AV_VOID && (av_isagg_(f->ret) || av_isvec_(f->ret)) && ra.mem && !av_x87rec_(g->m, f->ret)
             && !av_ti_(g->m, f->ret)->cx87;
    i32 ngp = g->retmem, nsse = 0;
    i64 stk = 0;
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        av_type t = f->vals[v].type;
        av_pabi *pa = &g->pabi[p];
        pa->reg[0] = pa->reg[1] = -1;
        if (f->vals[v].flags & VF_CHAIN) {   // the static chain
            pa->reg[0] = R10;
            continue;
        }
        av_abi ab = av_classify_(g->m, t);
        i32 ni = 0, ns = 0;
        for (i32 k = 0; k < ab.n; k++) ab.cls[k] == CL_INT ? ni++ : ns++;
        if (av_isagg_(t) && !ab.n && !ab.mem) {
            // empty: nothing is passed; its address is where it would be
            pa->mem = 1;
            pa->stk = stk;
            f->slots[f->vals[v].ref].off = (i32)(16 + stk);
            continue;
        }
        if (ab.mem || ngp + ni > 6 || nsse + ns > 8) {
            i64 al = av_ti_(g->m, t)->align > 8 ? 16 : 8;
            stk = (stk + al - 1) & -al;
            pa->mem = 1;
            pa->stk = stk;
            stk += (av_ti_(g->m, t)->size + 7) & -8;
            if (av_isagg_(t)) {
                f->slots[f->vals[v].ref].off = (i32)(16 + pa->stk);
            }
            continue;
        }
        for (i32 k = 0; k < ab.n; k++) {
            pa->reg[k] = (i8)(ab.cls[k] == CL_INT ? av_gpargs_[ngp++] : XMM0 + nsse++);
        }
    }
    g->vgp = ngp;
    g->vfp = nsse;
    g->vstk = stk;
}

// Code emission helpers

// A place in the frame, given as an offset from where rbp points (the
// saved rbp; with no frame pointer, from rsp plus the frame's size)
static av_rm av_fb_(av_cg *g, i64 off)
{
    if (!g->fpo) return av_M_(RBP, (i32)off);
    return av_M_(RSP, (i32)(off + g->frame + g->spdelta));
}

// fpo: rsp moved by delta here; the unwinder's CFA moves with it
static void av_cfamove_(av_cg *g, i32 delta)
{
    g->spdelta += delta;
    if (!g->fpo || !g->dfn) return;
    av_dfn *df = g->dfn;
    if (df->ncfa == df->ccfa) {
        i32 nc = df->ccfa ? 2*df->ccfa : 8;
        iz *pc = NEW(g->m, nc, iz);
        i32 *off = NEW(g->m, nc, i32);
        for (i32 k = 0; k < df->ncfa; k++) { pc[k] = df->cfapc[k]; off[k] = df->cfaoff[k]; }
        df->cfapc = pc;
        df->cfaoff = off;
        df->ccfa = nc;
    }
    df->cfapc[df->ncfa] = g->a.b->len - df->start;
    df->cfaoff[df->ncfa++] = g->frame + 16 + g->spdelta;
}

static av_rm av_slotrm_(av_cg *g, i32 v, i64 extra)
{
    av_value *x = &g->f->vals[v];
    return av_fb_(g, g->f->slots[x->ref].off + x->imm + extra);
}

static av_rm av_spillrm_(av_cg *g, i32 v)
{
    return av_fb_(g, g->spill[v]);
}

static b32 av_hasloc_(av_cg *g, i32 v)
{
    return g->f->vals[v].kind != V_REG || g->reg[v] >= 0 || g->spill[v];
}

static b32 av_symdefined_(av_module *m, i32 s)
{
    return m->syms[s].kind != SK_UNDEF;
}

// Whether code reaches symbol s PC-relative: defined here, not weak, and
// for position-independent code not global (others go through the GOT).
static b32 av_symnear_(av_cg *g, i32 s)
{
    av_symbol *y = &g->m->syms[s];
    if (av_win_(g->m)) return !(y->flags & AV_WEAK);   // imports are the linker's (thunks)
    if (!av_symdefined_(g->m, s) || (y->flags & AV_WEAK)) return 0;
    return !g->m->pic || g->out->jit || (y->flags & AV_STATIC);
}

// Address of symbol s plus add into register r.
static void av_symaddr_(av_cg *g, i32 r, i32 s, i64 add)
{
    av_module *m = g->m;
    av_asm *a = &g->a;
    i32 os = g->out->symmap[s];
    if ((m->syms[s].flags & AV_TLS) && g->out->jit && m->jittlsfn && av_symdefined_(m, s)) {
        // a stub puts this thread's TLS block in r; the offset comes from
        // the image's TLS template
        av_out *out = g->out;
        if (!out->tlsstub[r]) {
            char nm[24] = ".Ltlsstub";
            nm[9] = (char)('a' + r);
            nm[10] = 0;
            out->tlsstub[r] = av_addsym_(m, &out->o, av_strdup_(m, av_cstr_(nm)), STB_LOCAL,
                                         STT_FUNC, out->stext, 0, 0) + 1;
        }
        av_e1_(a, 0xe8);
        av_addrel_(m, a->sec, a->b->len, R_X86_64_PC32, out->tlsstub[r] - 1, -4);
        av_e4_(a, 0);
        av_rm x = av_M_(r, 0);
        x.sym = os;
        x.disp = (i32)add;
        x.rtype = R_X86_64_DTPOFF32;
        av_lea_(a, r, x);
        return;
    }
    if ((m->syms[s].flags & AV_TLS) && av_win_(m)) {
        // Win64: this thread's block for the module (_tls_index) in the
        // array at gs:0x58, plus the offset in the image's .tls
        if (!g->out->tlsindex) {
            g->out->tlsindex = 1 + av_addsym_(m, &g->out->o, S("_tls_index"), STB_GLOBAL, STT_NOTYPE, SEC_UNDEF, 0, 0);
        }
        av_load_(a, 4, r, av_RIP_(g->out->tlsindex - 1, 0, R_X86_64_PC32));
        av_rm x = av_M_(NOREG, 0);
        x.index = (i8)r;
        x.scale = 8;
        av_lea_(a, r, x);
        av_rm tp = av_M_(NOREG, 0x58);
        tp.seg = 0x65;
        av_alu_(a, 0, 8, r, tp);
        av_load_(a, 8, r, av_M_(r, 0));
        x = av_M_(r, (i32)add);
        x.sym = os;
        x.rtype = R_W_SECREL;
        av_lea_(a, r, x);
        return;
    }
    if (m->syms[s].flags & AV_TLS) {
        // extern thread-locals in the JIT are the host's, in static TLS:
        // their offset from the thread pointer goes in a GOT slot
        if (g->out->jit && av_symdefined_(m, s))
            av_cgerr_(g, -1, "thread-local %S is not supported by the JIT", m->syms[s].name);
        av_rm fs0 = av_M_(NOREG, 0);
        fs0.seg = 0x64;
        if (av_symdefined_(m, s) && !m->pic) {   // local exec; else initial exec
            av_load_(a, 8, r, fs0);
            av_rm x = av_M_(r, (i32)add);
            x.sym = os;
            x.rtype = R_X86_64_TPOFF32;
            av_lea_(a, r, x);
            return;
        }
        av_load_(a, 8, r, av_RIP_(os, 0, R_X86_64_GOTTPOFF));
        av_alu_(a, 0, 8, r, fs0);
    } else if (av_symnear_(g, s)) {
        if (av_fits32_(add)) {
            av_lea_(a, r, av_RIP_(os, (i32)add, R_X86_64_PC32));
            return;
        }
        av_lea_(a, r, av_RIP_(os, 0, R_X86_64_PC32));
    } else {
        av_load_(a, 8, r, av_RIP_(os, 0, R_X86_64_REX_GOTPCRELX));
    }
    if (add && av_fits32_(add)) {
        av_lea_(a, r, av_M_(r, (i32)add));
    } else if (add) {
        av_movi_(a, 8, RCX == r ? RDX : RCX, add);
        av_alu_(a, 0, 8, r, av_R_(RCX == r ? RDX : RCX));
    }
}

// Load integer (or pointer, or address) value v into register r.
static void av_ldi_(av_cg *g, i32 r, i32 v)
{
    av_value *x = &g->f->vals[v];
    av_asm *a = &g->a;
    i32 sz = av_is64_(x->type) ? 8 : 4;
    switch (x->kind) {
    case V_REG:
        if (g->reg[v] >= XMM0) av_movqr_(a, 1, av_R_(r), g->reg[v]);
        else if (g->reg[v] >= 0) av_mov_rr_(a, 8, r, g->reg[v]);
        else if (g->spill[v]) av_load_(a, 8, r, av_spillrm_(g, v));
        break;
    case V_INT: case V_FLT:
        av_movi_(a, sz, r, x->imm);
        break;
    case V_SYM:
        av_symaddr_(g, r, x->ref, x->imm);
        break;
    case V_SLOT:
        av_lea_(a, r, av_slotrm_(g, v, 0));
        break;
    }
}

// An operand for reading integer value v: register, memory, or immediate.
typedef struct { av_rm x; b32 isimm; i64 imm; } av_src;

static av_src av_isrc_(av_cg *g, i32 v, i32 scratch, b32 allowimm)
{
    av_src s = {{0}, 0, 0};
    av_value *x = &g->f->vals[v];
    if (x->kind == V_INT && allowimm && av_fits32_(x->imm)) {
        s.isimm = 1;
        s.imm = x->imm;
    } else if (x->kind == V_REG && g->reg[v] >= 0 && g->reg[v] < XMM0) {
        s.x = av_R_(g->reg[v]);
    } else if (x->kind == V_REG && g->spill[v]) {
        s.x = av_spillrm_(g, v);
    } else {
        av_ldi_(g, scratch, v);
        s.x = av_R_(scratch);
    }
    return s;
}

static void av_sti_(av_cg *g, i32 v, i32 r)
{
    if (!v || g->f->vals[v].kind != V_REG) return;
    if (g->reg[v] >= XMM0) av_movqx_(&g->a, 1, g->reg[v], av_R_(r));
    else if (g->reg[v] >= 0) av_mov_rr_(&g->a, 8, g->reg[v], r);
    else if (g->spill[v]) av_store_(&g->a, 8, av_spillrm_(g, v), r);
}

// Load float value v into xmm register x.
static void av_ldf_(av_cg *g, i32 xr, i32 v)
{
    av_value *x = &g->f->vals[v];
    av_asm *a = &g->a;
    b32 dbl = x->type == AV_F64;
    if (x->kind == V_REG) {
        if (g->reg[v] >= XMM0) av_movaps_(a, xr, g->reg[v]);
        else if (g->reg[v] >= 0) av_movqx_(a, 1, xr, av_R_(g->reg[v]));
        else if (g->spill[v]) av_movf_(a, dbl, xr, av_spillrm_(g, v));
    } else if (x->kind == V_FLT && x->imm == 0) {
        av_sse_(a, 0, 0, 0x0f57, xr, av_R_(xr));   // xorps
    } else {
        av_ldi_(g, RAX, v);
        av_movqx_(a, 1, xr, av_R_(RAX));
    }
}

static av_rm av_fsrc_(av_cg *g, i32 v, i32 scratch)
{
    av_value *x = &g->f->vals[v];
    if (x->kind == V_REG && g->reg[v] >= XMM0) return av_R_(g->reg[v]);
    if (x->kind == V_REG && g->reg[v] < 0 && g->spill[v]) return av_spillrm_(g, v);
    av_ldf_(g, scratch, v);
    return av_R_(scratch);
}

static void av_stfv_(av_cg *g, i32 v, i32 xr)
{
    if (!v || g->f->vals[v].kind != V_REG) return;
    b32 dbl = g->f->vals[v].type == AV_F64;
    if (g->reg[v] >= XMM0) av_movaps_(&g->a, g->reg[v], xr);
    else if (g->reg[v] >= 0) av_movqr_(&g->a, 1, av_R_(g->reg[v]), xr);
    else if (g->spill[v]) av_stf_(&g->a, dbl, av_spillrm_(g, v), xr);
}

// Bring a small-typed value in r back to its canonical promoted form.
static void av_canonr_(av_cg *g, i32 r, av_type t)
{
    switch (t) {
    case AV_I8:  av_movx_(&g->a, 1, 1, 0, r, av_R_(r)); break;
    case AV_U8:  av_movx_(&g->a, 0, 1, 0, r, av_R_(r)); break;
    case AV_I16: av_movx_(&g->a, 1, 2, 0, r, av_R_(r)); break;
    case AV_U16: av_movx_(&g->a, 0, 2, 0, r, av_R_(r)); break;
    default: break;
    }
}

// The register to compute a result in: dst's own register when that
// cannot clobber a later operand, else the scratch.
static i32 av_dreg_(av_cg *g, i32 dst, i32 later, i32 scratch)
{
    if (!dst || g->f->vals[dst].kind != V_REG) return scratch;
    i32 r = g->reg[dst];
    if (r < 0 || (scratch < XMM0) != (r < XMM0)) return scratch;
    if (later && g->f->vals[later].kind == V_REG && g->reg[later] == r) return scratch;
    return r;
}

// A memory operand for the address held in value v (uses RDX if needed).
static av_rm av_addr_(av_cg *g, i32 v, i32 scratch, i64 extra)
{
    av_value *x = &g->f->vals[v];
    av_module *m = g->m;
    if (x->kind == V_SLOT && av_fits32_(x->imm + extra)) return av_slotrm_(g, v, extra);
    if (x->kind == V_SYM && av_symnear_(g, x->ref) && !(m->syms[x->ref].flags & AV_TLS)
            && av_fits32_(x->imm + extra)) {
        return av_RIP_(g->out->symmap[x->ref], (i32)(x->imm + extra), R_X86_64_PC32);
    }
    if (x->kind == V_INT && av_fits32_(x->imm + extra)) return av_M_(NOREG, (i32)(x->imm + extra));
    if (x->kind == V_REG && g->reg[v] >= 0 && g->reg[v] < XMM0 && av_fits32_(extra)) {
        return av_M_(g->reg[v], (i32)extra);
    }
    av_ldi_(g, scratch, v);
    if (!av_fits32_(extra)) {
        av_movi_(&g->a, 8, RAX, extra);
        av_alu_(&g->a, 0, 8, scratch, av_R_(RAX));
        extra = 0;
    }
    return av_M_(scratch, (i32)extra);
}

static av_rm av_rmoff_(av_rm x, i32 k)
{
    x.disp += k;
    return x;
}

// Copy size bytes between memory operands (bases must not be RAX).
static void av_memcpy_(av_cg *g, av_rm dst, av_rm src, i64 size)
{
    av_asm *a = &g->a;
    if (size <= 256) {
        i64 k = 0;
        for (; k + 8 <= size; k += 8) {
            av_load_(a, 8, RAX, av_rmoff_(src, (i32)k));
            av_store_(a, 8, av_rmoff_(dst, (i32)k), RAX);
        }
        for (i32 sz = 4; sz; sz >>= 1) {
            if (k + sz <= size) {
                av_load_(a, sz, RAX, av_rmoff_(src, (i32)k));
                av_store_(a, sz, av_rmoff_(dst, (i32)k), RAX);
                k += sz;
            }
        }
        return;
    }
    if (src.base == RSP) src.disp += 16;
    if (dst.base == RSP) dst.disp += 16;
    av_push_(a, RSI);
    av_push_(a, RDI);
    av_lea_(a, RAX, src);   // either address may be in RSI or RDI
    av_lea_(a, RDI, dst);
    av_mov_rr_(a, 8, RSI, RAX);
    av_movi_(a, 8, RCX, size);
    av_e1_(a, 0xf3);   // rep movsb
    av_e1_(a, 0xa4);
    av_pop_(a, RDI);
    av_pop_(a, RSI);
}

// Load the 1, 2, 4 or 8 bytes at x into r, zero-extended
static void av_ldsmall_(av_asm *a, i32 r, av_rm x, i64 size)
{
    if (size == 8 || size == 4) av_load_(a, (i32)size, r, x);
    else av_movx_(a, 0, (i32)size, 0, r, x);
}

// a 32-bit field at `at` to hold block blk's offset relative to base (0:
// to the field's end, as in a jump)
static void av_fixto_(av_cg *g, iz at, i32 blk, iz base)
{
    av_cgfix *fx = PUSH(g->m, g->fix, g->nfix, g->cfix);
    fx->at   = at;
    fx->blk  = blk;
    fx->base = base;
}

static void av_jumpto_(av_cg *g, i32 blk)
{
    if (g->blk[g->cur].next == blk && blk != g->nblk) return;
    if (blk == g->nblk && g->blk[g->cur].next < 0) return;   // epilogue follows
    av_fixto_(g, av_jmp32_(&g->a), blk, 0);
}

static void av_jccto_(av_cg *g, i32 cc, i32 blk)
{
    av_fixto_(g, av_jcc32_(&g->a, cc), blk, 0);
}

static i32 av_icc_(i32 op)
{
    static const i32 cc[] = {CC_E, CC_NE, CC_L, CC_LE, CC_G, CC_GE, CC_B, CC_BE, CC_A, CC_AE,
                             CC_P, CC_P, CC_O, CC_B, CC_O, CC_O, CC_O};   // ord, uno: unused; CO_*
    return cc[op];
}

static i32 av_ccinv_(i32 cc) { return cc ^ 1; }

// x87 (F80): values live in 16-byte stack slots; operations go through
// the x87 stack.

static void av_x87op_(av_cg *g, u32 opc, i32 digit, av_rm x)   // e.g. fld tbyte: DB /5
{
    av_enc_(&g->a, 0, 0, 0, opc, digit, x, 0);
}

static void av_x87raw_(av_cg *g, u8 b0, u8 b1)
{
    av_e1_(&g->a, b0);
    av_e1_(&g->a, b1);
}

// push value v (F80) onto the x87 stack
static void av_x87ld_(av_cg *g, i32 v)
{
    av_value *x = &g->f->vals[v];
    if (x->kind == V_FLT) {
        av_rm t = av_fb_(g, g->x87tmp);
        av_movi_(&g->a, 8, RAX, x->imm);
        av_store_(&g->a, 8, t, RAX);
        av_movmi_(&g->a, 2, av_rmoff_(t, 8), x->ref);
        av_x87op_(g, 0xdb, 5, t);
    } else if (g->spill[v]) {
        av_x87op_(g, 0xdb, 5, av_spillrm_(g, v));
    } else {
        av_x87raw_(g, 0xd9, 0xee);   // fldz: an undefined value
    }
}

// pop st(0) into value v
static void av_x87st_(av_cg *g, i32 v)
{
    if (v && g->f->vals[v].kind == V_REG && g->spill[v]) av_x87op_(g, 0xdb, 7, av_spillrm_(g, v));
    else av_x87raw_(g, 0xdd, 0xd8);   // fstp st(0)
}

// Compare for O_CMP and set flags. Returns 1 for float.
static av_rm av_maddr_(av_cg *g, av_ins *in);

static b32 av_gencmp_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_type t = g->f->vals[in->a].type;
    if (t == AV_F80) {
        i32 x = in->a, y = in->b;
        if (in->sub == AV_LT || in->sub == AV_LE) {
            x = in->b;
            y = in->a;
        }
        av_x87ld_(g, y);
        av_x87ld_(g, x);
        av_x87raw_(g, 0xdf, 0xe9);   // fucomip st0, st1
        av_x87raw_(g, 0xdd, 0xd8);   // fstp st(0)
        return 1;
    }
    if (av_isflt_(t)) {
        b32 dbl = t == AV_F64;
        i32 x = in->a, y = in->b;
        if (in->sub == AV_LT || in->sub == AV_LE) {
            x = in->b;
            y = in->a;
        }
        i32 xr;
        av_value *xv = &g->f->vals[x];
        if (xv->kind == V_REG && g->reg[x] >= XMM0) xr = g->reg[x];
        else {
            av_ldf_(g, XMM15, x);
            xr = XMM15;
        }
        av_rm ys = av_fsrc_(g, y, XMM14);
        av_sse_(a, dbl ? 0x66 : 0, 0, 0x0f2e, xr, ys);   // ucomis
        return 1;
    }
    i32 sz = av_is64_(t) || av_is64_(g->f->vals[in->b].type) ? 8 : 4;
    if (in->sub > AV_UNO) {   // overflow checks: the operation sets the flag
        av_ldi_(g, RAX, in->a);
        if (in->sub == CO_UMULO || in->sub == CO_MULO) {
            av_src s = av_isrc_(g, in->b, RCX, 0);
            if (in->sub == CO_MULO) av_imul_(a, sz, RAX, s.x);
            else av_enc_(a, 0, sz == 8, 0, 0xf7, 4, s.x, 0);   // mul: rdx:rax
        } else {
            av_src s = av_isrc_(g, in->b, RCX, 1);
            i32 op = in->sub == CO_SUBO ? 7 : 0;   // cmp or add
            if (s.isimm) av_alui_(a, op, sz, av_R_(RAX), s.imm);
            else av_alu_(a, op, sz, RAX, s.x);
        }
        return 0;
    }
    i32 fl = g->foldld ? g->foldld[in - g->f->ins] : 0;
    if (fl) {   // one side is a load folded in: compare with its memory
        av_ins *ld = &g->f->ins[fl - 1];
        b32 left = ld->dst == in->a;
        av_rm mx = av_maddr_(g, ld);   // first: it may use rax
        av_src s = av_isrc_(g, left ? in->b : in->a, RAX, left);
        if (!s.isimm && !s.x.isreg) {
            av_ldi_(g, RAX, left ? in->b : in->a);
            s.x = av_R_(RAX);
        }
        if (!left) av_alu_(a, 7, sz, s.x.reg, mx);        // cmp reg, mem
        else if (s.isimm) av_alui_(a, 7, sz, mx, s.imm);   // cmp mem, imm
        else av_xop_(a, sz, 0x38, 0x39, s.x.reg, mx, 0);   // cmp mem, reg
        return 0;
    }
    av_value *xa = &g->f->vals[in->a];
    i32 ra;
    if (xa->kind == V_REG && g->reg[in->a] >= 0 && g->reg[in->a] < XMM0) ra = g->reg[in->a];
    else {
        av_ldi_(g, RAX, in->a);
        ra = RAX;
    }
    av_src s = av_isrc_(g, in->b, RCX, 1);
    if (s.isimm) av_alui_(a, 7, sz, av_R_(ra), s.imm);
    else av_alu_(a, 7, sz, ra, s.x);
    return 0;
}

// Materialize the flags of a float comparison into al (0/1).
static void av_fsetcc_(av_cg *g, i32 op)
{
    av_asm *a = &g->a;
    switch (op) {
    case AV_EQ:
        av_setcc_(a, CC_E, RAX);
        av_setcc_(a, CC_NP, RCX);
        av_xop_(a, 1, 0x20, 0x20, RCX, av_R_(RAX), 0);   // and al, cl
        break;
    case AV_NE:
        av_setcc_(a, CC_NE, RAX);
        av_setcc_(a, CC_P, RCX);
        av_xop_(a, 1, 0x08, 0x08, RCX, av_R_(RAX), 0);   // or al, cl
        break;
    case AV_LT: case AV_GT: av_setcc_(a, CC_A, RAX); break;
    case AV_LE: case AV_GE: av_setcc_(a, CC_AE, RAX); break;
    case AV_ORD: av_setcc_(a, CC_NP, RAX); break;
    case AV_UNO: av_setcc_(a, CC_P, RAX); break;
    }
}

// Branch on the flags of a fused comparison.
static void av_fbranch_(av_cg *g, i32 op, b32 flt, i32 tb, i32 fb)
{
    if (!flt) {
        i32 cc = av_icc_(op);
        if (g->blk[g->cur].next == tb) {
            av_jccto_(g, av_ccinv_(cc), fb);
        } else {
            av_jccto_(g, cc, tb);
            av_jumpto_(g, fb);
        }
        return;
    }
    switch (op) {
    case AV_EQ:
        av_jccto_(g, CC_P, fb);
        av_jccto_(g, CC_E, tb);
        av_jumpto_(g, fb);
        break;
    case AV_NE:
        av_jccto_(g, CC_P, tb);
        av_jccto_(g, CC_NE, tb);
        av_jumpto_(g, fb);
        break;
    default: {
        i32 cc = op == AV_LT || op == AV_GT ? CC_A : op == AV_LE || op == AV_GE ? CC_AE
               : op == AV_ORD ? CC_NP : CC_P;
        if (g->blk[g->cur].next == tb) {
            av_jccto_(g, av_ccinv_(cc), fb);
        } else {
            av_jccto_(g, cc, tb);
            av_jumpto_(g, fb);
        }
    }
    }
}

static void av_genx87_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_rm tmp = av_fb_(g, g->x87tmp);
    switch (in->op) {
    case O_COPY:
        av_x87ld_(g, in->a);
        av_x87st_(g, in->dst);
        return;
    case O_BIN: {
        static const u8 opp[] = {0xc1, 0xe9, 0xc9, 0xf9};   // faddp fsubp fmulp fdivp
        av_x87ld_(g, in->a);
        av_x87ld_(g, in->b);
        av_x87raw_(g, 0xde, opp[in->sub]);
        av_x87st_(g, in->dst);
        return;
    }
    case O_UN:
        av_x87ld_(g, in->a);
        av_x87raw_(g, 0xd9, 0xe0);   // fchs
        av_x87st_(g, in->dst);
        return;
    case O_LOAD:
        av_x87op_(g, 0xdb, 5, av_addr_(g, in->a, RDX, 0));
        av_x87st_(g, in->dst);
        return;
    case O_STORE: {
        av_rm x = av_addr_(g, in->a, RDX, 0);
        av_x87ld_(g, in->b);
        av_x87op_(g, 0xdb, 7, x);
        return;
    }
    }
    // conversions
    av_type from = g->f->vals[in->a].type, to = in->type;
    b32 uns = in->sub == K_UNSIGNED;
    if (to == AV_F80) {
        if (from == AV_F80) {
            av_x87ld_(g, in->a);
        } else if (av_isflt_(from)) {
            av_rm s = av_fsrc_(g, in->a, XMM15);
            if (s.isreg) {
                av_stf_(a, from == AV_F64, tmp, s.reg);
                s = tmp;
            }
            av_x87op_(g, from == AV_F64 ? 0xdd : 0xd9, 0, s);   // fld qword/dword
        } else {
            av_ldi_(g, RAX, in->a);
            if (!av_is64_(from)) {
                if (uns) av_mov_rr_(a, 4, RAX, RAX);
                else av_movsxd_(a, RAX, av_R_(RAX));
            }
            av_store_(a, 8, tmp, RAX);
            av_x87op_(g, 0xdf, 5, tmp);   // fild qword
            if (uns && av_is64_(from)) {
                av_test_(a, 8, av_R_(RAX), RAX);
                iz pos = av_jcc32_(a, CC_NS);
                av_movmi_(a, 4, av_rmoff_(tmp, 8), 0x5f800000);   // 2^64
                av_x87op_(g, 0xd8, 0, av_rmoff_(tmp, 8));          // fadd dword
                av_patch32_(a, pos, a->b->len);
            }
        }
        av_x87st_(g, in->dst);
        return;
    }
    av_x87ld_(g, in->a);
    if (av_isflt_(to)) {
        av_x87op_(g, to == AV_F64 ? 0xdd : 0xd9, 3, tmp);   // fstp qword/dword
        i32 xr = av_dreg_(g, in->dst, 0, XMM15);
        av_movf_(a, to == AV_F64, xr, tmp);
        av_stfv_(g, in->dst, xr);
        return;
    }
    i32 r = av_dreg_(g, in->dst, 0, RAX);
    if (uns && av_is64_(to)) {
        // from 2^63 up: subtract 2^63 first, then set the top bit
        av_movmi_(a, 4, av_rmoff_(tmp, 8), 0x5f000000);   // 2^63
        av_x87op_(g, 0xd9, 0, av_rmoff_(tmp, 8));          // fld dword
        av_x87raw_(g, 0xdf, 0xe9);                         // fucomip: 2^63 vs x
        iz big = av_jcc32_(a, CC_BE);
        av_x87op_(g, 0xdd, 1, tmp);                        // fisttp qword
        av_load_(a, 8, r, tmp);
        iz done = av_jmp32_(a);
        av_patch32_(a, big, a->b->len);
        av_x87op_(g, 0xd8, 4, av_rmoff_(tmp, 8));          // fsub dword
        av_x87op_(g, 0xdd, 1, tmp);
        av_load_(a, 8, r, tmp);
        av_movi_(a, 8, RCX, (i64)((u64)1 << 63));
        av_alu_(a, 6, 8, r, av_R_(RCX));
        av_patch32_(a, done, a->b->len);
    } else {
        av_x87op_(g, 0xdd, 1, tmp);                        // fisttp qword
        av_load_(a, 8, r, tmp);
        av_canonr_(g, r, to);
    }
    av_sti_(g, in->dst, r);
}

static void av_genatomic_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    if (in->sub == AT_FENCE) {
        av_e1_(a, 0x0f); av_e1_(a, 0xae); av_e1_(a, 0xf0);   // mfence
        return;
    }
    av_type t = in->type;
    i32 sz = (i32)av_ti_(g->m, t)->size;
    av_ldi_(g, RDX, in->b);             // the value (or expected)
    av_rm x = av_addr_(g, in->a, RCX, 0);
    switch (in->sub) {
    case AV_AXCHG: case AT_STORE:
        av_xop_(a, sz, 0x86, 0x87, RDX, x, 0);   // xchg locks by itself
        av_mov_rr_(a, 8, RAX, RDX);
        break;
    case AV_AADD: case AV_ASUB:
        if (in->sub == AV_ASUB) av_f7_(a, 3, sz < 4 ? 4 : sz, av_R_(RDX));   // neg
        av_e1_(a, 0xf0);
        av_xop_(a, sz, 0x0fc0, 0x0fc1, RDX, x, 0);   // lock xadd
        av_mov_rr_(a, 8, RAX, RDX);
        break;
    case AT_CAS:
        av_mov_rr_(a, 8, RAX, RDX);
        av_ldi_(g, R11, (i32)in->imm);
        av_e1_(a, 0xf0);
        av_xop_(a, sz, 0x0fb0, 0x0fb1, R11, x, 0);   // lock cmpxchg
        break;
    default: {   // and, or, xor, nand: a compare-and-swap loop
        if (sz < 4) av_movx_(a, 0, sz, 0, RAX, x);
        else av_load_(a, sz, RAX, x);
        iz top = a->b->len;
        av_mov_rr_(a, 8, R11, RAX);
        static const i32 aop[] = {0, 0, 0, 4, 1, 6, 4};
        av_alu_(a, aop[in->sub], 8, R11, av_R_(RDX));
        if (in->sub == AV_ANAND) av_f7_(a, 2, 8, av_R_(R11));   // not
        av_e1_(a, 0xf0);
        av_xop_(a, sz, 0x0fb0, 0x0fb1, R11, x, 0);
        iz j = av_jcc32_(a, 5);   // jne: rax has the new old value
        av_patch32_(a, j, top);
    }
    }
    if (in->dst) {
        av_canonr_(g, RAX, t);
        av_sti_(g, in->dst, RAX);
    }
}

// Division by a constant as a multiplication (Hacker's Delight 10): the
// magic number and shift for signed 64-bit division by d (|d| >= 2)...
static void av_magics_(i64 d, i64 *mag, i32 *sh)
{
    const u64 two63 = (u64)1 << 63;
    u64 ad = d < 0 ? 0 - (u64)d : (u64)d, t = two63 + ((u64)d >> 63);
    u64 anc = t - 1 - t % ad, q1 = two63 / anc, r1 = two63 - q1 * anc;
    u64 q2 = two63 / ad, r2 = two63 - q2 * ad, delta;
    i32 p = 63;
    do {
        p++;
        q1 *= 2; r1 *= 2;
        if (r1 >= anc) { q1++; r1 -= anc; }
        q2 *= 2; r2 *= 2;
        if (r2 >= ad) { q2++; r2 -= ad; }
        delta = ad - r2;
    } while (q1 < delta || (q1 == delta && r1 == 0));
    *mag = (i64)(q2 + 1);
    if (d < 0) *mag = (i64)(0 - (q2 + 1));
    *sh = p - 64;
}

// ...and for unsigned (with add when the magic needs 65 bits)
static void av_magicu_(u64 d, u64 *mag, i32 *sh, b32 *add)
{
    const u64 two63 = (u64)1 << 63;
    u64 nc = ~(u64)0 - (0 - d) % d, q1 = two63 / nc, r1 = two63 - q1 * nc;
    u64 q2 = (two63 - 1) / d, r2 = (two63 - 1) - q2 * d, delta;
    i32 p = 63;
    *add = 0;
    do {
        p++;
        if (r1 >= nc - r1) { q1 = 2*q1 + 1; r1 = 2*r1 - nc; }
        else { q1 = 2*q1; r1 = 2*r1; }
        if (r2 + 1 >= d - r2) {
            if (q2 >= two63 - 1) *add = 1;
            q2 = 2*q2 + 1; r2 = 2*r2 + 1 - d;
        } else {
            if (q2 >= two63) *add = 1;
            q2 = 2*q2; r2 = 2*r2 + 1;
        }
        delta = d - 1 - r2;
    } while (p < 128 && (q1 < delta || (q1 == delta && r1 == 0)));
    *mag = q2 + 1;
    *sh = p - 64;
}

// x / d and x % d for a constant d, in rax, rcx, rdx only: the quotient by
// multiplying (32-bit operands extended to 64 bits first). False when d
// is one the division instruction is left for.
static b32 av_gendivk_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_type t = in->type;
    i64 d = g->f->vals[in->b].imm;
    b32 sign = in->sub == B_DIV || in->sub == B_REM, rem = in->sub == B_REM || in->sub == B_UREM;
    b32 w64 = av_is64_(t);
    if (av_isflt_(t) || t == AV_I128 || d == 0 || d == 1 || d == -1 || (sign && d == INT64_MIN)) return 0;
    if (!w64 && sign && (d > 0x7fffffff || d < -0x7fffffff)) return 0;
    u64 ud = sign ? (u64)(d < 0 ? -d : d) : w64 ? (u64)d : (u64)(u32)d;
    if (!w64 && !sign && ud < 2) return 0;
    av_ldi_(g, RCX, in->a);   // the dividend, as 64 bits
    if (!w64) {
        if (sign) av_movsxd_(a, RCX, av_R_(RCX));
        else av_mov_rr_(a, 4, RCX, RCX);
    }
    i32 k = 0;
    while (k < 64 && ((u64)1 << k) < ud) k++;
    b32 pow2 = ((u64)1 << k) == ud;
    if (pow2 && !sign) {   // a shift or a mask
        av_mov_rr_(a, 8, RDX, RCX);
        if (!rem) av_shi_(a, 5, 8, av_R_(RDX), k);
        else if (k < 32) av_alui_(a, 4, 8, av_R_(RDX), (i64)(ud - 1));
        else { av_movi_(a, 8, RAX, (i64)(ud - 1)); av_alu_(a, 4, 8, RDX, av_R_(RAX)); }
    } else if (pow2) {   // round toward zero: add 2^k - 1 to a negative dividend
        av_mov_rr_(a, 8, RDX, RCX);
        av_shi_(a, 7, 8, av_R_(RDX), 63);
        av_shi_(a, 5, 8, av_R_(RDX), 64 - k);
        av_alu_(a, 0, 8, RDX, av_R_(RCX));
        av_shi_(a, 7, 8, av_R_(RDX), k);
        if (d < 0 && !rem) av_f7_(a, 3, 8, av_R_(RDX));   // neg
    } else if (sign) {
        i64 mg;
        i32 sh;
        av_magics_(d, &mg, &sh);
        av_movi_(a, 8, RAX, mg);
        av_f7_(a, 5, 8, av_R_(RCX));   // imul rcx: rdx:rax = rax * rcx
        if (d > 0 && mg < 0) av_alu_(a, 0, 8, RDX, av_R_(RCX));
        if (d < 0 && mg > 0) av_alu_(a, 5, 8, RDX, av_R_(RCX));
        if (sh) av_shi_(a, 7, 8, av_R_(RDX), sh);
        av_mov_rr_(a, 8, RAX, RDX);
        av_shi_(a, 5, 8, av_R_(RAX), 63);
        av_alu_(a, 0, 8, RDX, av_R_(RAX));
    } else {
        u64 mg;
        i32 sh;
        b32 add;
        av_magicu_(ud, &mg, &sh, &add);
        av_movi_(a, 8, RAX, (i64)mg);
        av_f7_(a, 4, 8, av_R_(RCX));   // mul rcx: rdx:rax = rax * rcx
        if (!add) {
            if (sh) av_shi_(a, 5, 8, av_R_(RDX), sh);
        } else {
            av_mov_rr_(a, 8, RAX, RCX);
            av_alu_(a, 5, 8, RAX, av_R_(RDX));
            av_shi_(a, 5, 8, av_R_(RAX), 1);
            av_alu_(a, 0, 8, RAX, av_R_(RDX));
            if (sh > 1) av_shi_(a, 5, 8, av_R_(RAX), sh - 1);
            av_mov_rr_(a, 8, RDX, RAX);
        }
    }
    if (rem && !(pow2 && !sign)) {   // x - q * d (by |d| for a power of two: q was taken for |d|)
        i64 m = sign && !pow2 ? d : (i64)ud;
        if (av_fits32_(m)) {
            av_enc_(a, 0, 1, 0, 0x69, RDX, av_R_(RDX), 4);   // imul rdx, rdx, imm32
            av_e4_(a, m);
        } else {
            av_movi_(a, 8, RAX, m);
            av_imul_(a, 8, RDX, av_R_(RAX));
        }
        av_alu_(a, 5, 8, RCX, av_R_(RDX));
        av_mov_rr_(a, 8, RDX, RCX);
    }
    if (!w64) av_mov_rr_(a, 4, RDX, RDX);   // 32-bit values keep their upper half clear
    av_canonr_(g, RDX, t);
    av_sti_(g, in->dst, RDX);
    return 1;
}

// Vectors. A vector value is in an xmm register, a ymm register (32 bytes
// with AVX), or memory (spilled, a constant, or 32 bytes kept in memory
// and worked on in 16-byte halves: av_vregw_). Code is VEX (three
// operands) when the module has AVX, else legacy SSE (two operands).
// xmm13-15 are scratch; the frame's vector scratch area (vtmp, 96 bytes)
// holds values taken apart lane by lane.

static b32 av_vexon_(av_cg *g) { return (g->m->cpu & AV_AVX) != 0; }

static void av_vzeroupper_(av_cg *g)
{
    av_e1_(&g->a, 0xc5);
    av_e1_(&g->a, 0xf8);
    av_e1_(&g->a, 0x77);
}

// SSE instruction d = x op y: pfx 0, 0x66, 0xf3 or 0xf2; map 1 (0f), 2
// (0f38) or 3 (0f3a). x is 0 for an instruction with one source. imm >= 0
// is an immediate byte. Legacy: d gets x first, so y must not be d unless
// x is. l: 256 bits (VEX only).
static void av_vi_(av_cg *g, u8 pfx, i32 map, u8 opc, b32 w, b32 l, i32 d, i32 x, av_rm y, i32 imm)
{
    av_asm *a = &g->a;
    if (y.isreg) y.reg = (i8)(y.reg & 15);
    if (av_vexon_(g) || l) {
        av_vex_(a, pfx, map, w, l, opc, d & 15, x ? x : XMM0, y, imm >= 0);
    } else {
        if (x && x != d) av_movaps_(a, d, x);
        u32 op = (map == 1 ? 0x0f00u : map == 2 ? 0x0f3800u : 0x0f3a00u) | opc;
        av_enc_(a, pfx, w, 0, op, d & 15, y, imm >= 0);
    }
    if (imm >= 0) av_e1_(a, imm);
}

// shift by an immediate (opcodes 71-73 with an extension in ModRM.reg):
// VEX puts the destination in vvvv
static void av_vshi_(av_cg *g, u8 opc, i32 ext, b32 l, i32 d, i32 x, i32 n)
{
    av_asm *a = &g->a;
    if (av_vexon_(g) || l) {
        av_vex_(a, 0x66, 1, 0, l, opc, ext, d, av_R_(x & 15), 1);
    } else {
        if (x != d) av_movaps_(a, d, x);
        av_enc_(a, 0x66, 0, 0, 0x0f00u | opc, ext, av_R_(d & 15), 1);
    }
    av_e1_(a, n);
}

static void av_vmovrr_(av_cg *g, i32 d, i32 s, b32 l)
{
    if (d == s) return;
    if (av_vexon_(g) || l) av_vex_(&g->a, 0, 1, 0, l, 0x28, d & 15, XMM0, av_R_(s & 15), 0);
    else av_movaps_(&g->a, d, s);
}

static void av_vldm_(av_cg *g, i32 d, av_rm x, b32 l)   // movups load
{
    if (av_vexon_(g) || l) av_vex_(&g->a, 0, 1, 0, l, 0x10, d & 15, XMM0, x, 0);
    else av_sse_(&g->a, 0, 0, 0x0f10, d, x);
}

static void av_vstm_(av_cg *g, av_rm x, i32 s, b32 l)   // movups store
{
    if (av_vexon_(g) || l) av_vex_(&g->a, 0, 1, 0, l, 0x11, s & 15, XMM0, x, 0);
    else av_sse_(&g->a, 0, 0, 0x0f11, s, x);
}

// constant bytes in .rodata (aligned to 16 or 32), shared by equal ones
static av_rm av_rodata_(av_cg *g, u8 const *bytes, i32 n)
{
    av_out *out = g->out;
    av_module *m = g->m;
    av_osec *ro = &out->o.secs[out->srodata];
    u64 h = 0x100 + (u64)n;
    for (i32 i = 0; i < n; i++) h = (h ^ bytes[i]) * 1111111111111111111u;
    if (2*(out->nvc + 1) > out->cvct) {   // a bigger table: insert every entry again
        i32 nc = out->cvct ? 2*out->cvct : 64;
        out->vct = NEW(m, nc, i32);
        out->cvct = nc;
        for (i32 k = 0; k < out->nvc; k++) {
            u32 at = (u32)out->vce[k].h & (u32)(nc - 1);
            while (out->vct[at]) at = (at + 1) & (u32)(nc - 1);
            out->vct[at] = k + 1;
        }
    }
    u32 at = (u32)h & (u32)(out->cvct - 1);
    for (; out->vct[at]; at = (at + 1) & (u32)(out->cvct - 1)) {
        av_vcent *e = &out->vce[out->vct[at] - 1];
        if (e->h != h || e->n != n) continue;
        b32 same = 1;
        for (i32 i = 0; i < n && same; i++) same = ro->b.data[e->off + i] == bytes[i];
        if (same) return av_RIP_(ro->sym, (i32)e->off, R_X86_64_PC32);
    }
    av_secalign_(m, ro, n >= 32 ? 32 : 16);
    av_vcent *e = PUSH(m, out->vce, out->nvc, out->cvce);
    e->h = h;
    e->n = n;
    e->off = ro->b.len;
    av_put_(m, &ro->b, bytes, n);
    out->vct[at] = out->nvc;
    return av_RIP_(ro->sym, (i32)e->off, R_X86_64_PC32);
}

// all bits of constant v the same: 0 or -1, else 1
static i32 av_vkind_(av_cg *g, i32 v)
{
    u8 const *d = av_vdata_(g->f, v);
    i32 n = av_vbytes_(g->f->vals[v].type);
    for (i32 i = 1; i < n; i++) if (d[i] != d[0]) return 1;
    return d[0] == 0 ? 0 : d[0] == 0xff ? -1 : 1;
}

static b32 av_vreg_in_(av_cg *g, i32 v)
{
    return g->f->vals[v].kind == V_REG && g->reg[v] >= XMM0;
}

// memory holding v (its half h): a spill slot or a constant; the scratch
// area when v has no place (never assigned)
static av_rm av_vmem_(av_cg *g, i32 v, i32 h)
{
    av_value *x = &g->f->vals[v];
    if (x->kind == V_VEC) return av_rodata_(g, av_vdata_(g->f, v) + 16*h, av_vbytes_(x->type) - 16*h);
    if (x->kind == V_REG && g->spill[v]) return av_rmoff_(av_spillrm_(g, v), 16*h);
    return av_fb_(g, g->vtmp);
}

// v (half h; l: all 32 bytes) into register r
static void av_vld_(av_cg *g, i32 r, i32 v, i32 h, b32 l)
{
    av_value *x = &g->f->vals[v];
    if (av_vreg_in_(g, v)) {
        if (h) av_vex_(&g->a, 0x66, 3, 0, 1, 0x19, g->reg[v] & 15, XMM0, av_R_(r & 15), 1), av_e1_(&g->a, 1);   // vextractf128
        else av_vmovrr_(g, r, g->reg[v], l);
        return;
    }
    if (x->kind == V_VEC && av_vkind_(g, v) <= 0) {
        if (av_vkind_(g, v)) av_vi_(g, 0x66, 1, 0x76, 0, l && (g->m->cpu & AV_AVX2), r, r, av_R_(r), -1);   // pcmpeqd
        else av_vi_(g, 0, 1, 0x57, 0, l, r, r, av_R_(r), -1);   // xorps
        if (l && !(g->m->cpu & AV_AVX2) && av_vkind_(g, v)) {   // all ones in 256 bits without AVX2
            av_vex_(&g->a, 0x66, 3, 0, 1, 0x18, r & 15, r, av_R_(r & 15), 1);   // vinsertf128
            av_e1_(&g->a, 1);
        }
        return;
    }
    if (x->kind != V_VEC && !(x->kind == V_REG && g->spill[v])) return;   // no value: whatever r holds
    av_vldm_(g, r, av_vmem_(g, v, h), l);
}

// v as an operand: its register, or memory an instruction can take (VEX,
// or the aligned memory of a spill slot or constant), else loaded into s
static av_rm av_vsrc_(av_cg *g, i32 v, i32 h, i32 s, b32 l)
{
    av_value *x = &g->f->vals[v];
    if (av_vreg_in_(g, v) && !h) return av_R_(g->reg[v]);
    if ((x->kind == V_VEC && av_vkind_(g, v) > 0) || (x->kind == V_REG && g->spill[v] && !av_vreg_in_(g, v))) {
        return av_vmem_(g, v, h);
    }
    av_vld_(g, s, v, h, l);
    return av_R_(s);
}

// v in a register (its own, or loaded into s)
static i32 av_vrin_(av_cg *g, i32 v, i32 h, i32 s, b32 l)
{
    if (av_vreg_in_(g, v) && !h) return g->reg[v];
    av_vld_(g, s, v, h, l);
    return s;
}

// register r into v (half h)
static void av_vst_(av_cg *g, i32 v, i32 h, i32 r, b32 l)
{
    if (!v || g->f->vals[v].kind != V_REG) return;
    if (g->reg[v] >= XMM0) av_vmovrr_(g, g->reg[v], r, l);
    else if (g->spill[v]) av_vstm_(g, av_rmoff_(av_spillrm_(g, v), 16*h), r, l);
}

// the register for v's result: its own when that cannot clobber the
// operand still to be read (y), else scratch s
static i32 av_vdst_(av_cg *g, i32 v, i32 y, i32 s)
{
    if (!v || !av_vreg_in_(g, v)) return s;
    if (y && av_vreg_in_(g, y) && g->reg[y] == g->reg[v] && !av_vexon_(g)) return s;
    return g->reg[v];
}

// how an operation on t is done: nh halves of 16 bytes, or one (l: ymm)
static void av_vshape_(av_cg *g, av_type t, i32 *nh, b32 *l)
{
    i32 w = av_vregw_(g->m, t);
    *nh = w ? 1 : 2;
    *l = w == 32;
}

// copy vector v into dst (any of their places)
static void av_vmove_(av_cg *g, i32 dst, i32 v)
{
    av_type t = g->f->vals[dst].type;
    if (!dst || g->f->vals[dst].kind != V_REG || (!av_vreg_in_(g, dst) && !g->spill[dst])) return;
    i32 w = av_vregw_(g->m, t), ws = av_vregw_(g->m, g->f->vals[v].type);
    if (w && ws) {   // register sized both ways
        i32 r = av_vrin_(g, v, 0, av_vreg_in_(g, dst) ? g->reg[dst] : XMM15, w == 32);
        av_vst_(g, dst, 0, r, w == 32);
        return;
    }
    if (av_vexon_(g) && av_vbytes_(t) == 32) {   // through ymm15
        av_rm s = av_vreg_in_(g, v) ? av_R_(g->reg[v]) : av_vmem_(g, v, 0);
        if (s.isreg) av_vmovrr_(g, XMM15, s.reg, 1);
        else av_vldm_(g, XMM15, s, 1);
        if (av_vreg_in_(g, dst)) av_vmovrr_(g, g->reg[dst], XMM15, 1);
        else av_vstm_(g, av_spillrm_(g, dst), XMM15, 1);
        return;
    }
    for (i32 h = 0; h < 2; h++) {
        av_vld_(g, XMM15, v, h, 0);
        av_vst_(g, dst, h, XMM15, 0);
    }
}

// a vector load or store at the address of in
static void av_vload_(av_cg *g, av_ins *in)
{
    av_type t = in->type;
    av_rm x = av_maddr_(g, in);
    i32 w = av_vregw_(g->m, t);
    if (av_vreg_in_(g, in->dst)) {
        av_vldm_(g, g->reg[in->dst], x, w == 32);
        return;
    }
    if (!g->spill[in->dst]) return;
    if (av_vexon_(g) || w) {
        av_vldm_(g, XMM15, x, av_vbytes_(t) == 32);
        av_vstm_(g, av_spillrm_(g, in->dst), XMM15, av_vbytes_(t) == 32);
        return;
    }
    for (i32 h = 0; h < 2; h++) {
        av_vldm_(g, XMM15, av_rmoff_(x, 16*h), 0);
        av_vst_(g, in->dst, h, XMM15, 0);
    }
}

static void av_vstore_(av_cg *g, av_ins *in)
{
    av_type t = in->type;
    av_rm x = av_maddr_(g, in);
    i32 w = av_vregw_(g->m, g->f->vals[in->b].type);
    if (w || av_vexon_(g)) {
        b32 l = av_vbytes_(t) == 32;
        i32 r = av_vreg_in_(g, in->b) ? g->reg[in->b] : XMM15;
        if (!av_vreg_in_(g, in->b)) av_vld_(g, XMM15, in->b, 0, l);
        av_vstm_(g, x, r, l);
        return;
    }
    for (i32 h = 0; h < 2; h++) {
        av_vld_(g, XMM15, in->b, h, 0);
        av_vstm_(g, av_rmoff_(x, 16*h), XMM15, 0);
    }
}

// whether constant vector v has all its lanes equal
static b32 av_vsame_(av_fn *f, i32 v)
{
    u8 const *d = av_vdata_(f, v);
    av_type t = f->vals[v].type;
    i32 ls = av_lsize_(av_vlane_(t)), n = av_vbytes_(t);
    for (i32 i = ls; i < n; i++) if (d[i] != d[i % ls]) return 0;
    return 1;
}

// the low 64 bits of lane 0 of constant v, as an unsigned number
static u64 av_vlane0_(av_fn *f, i32 v)
{
    u8 const *d = av_vdata_(f, v);
    i32 ls = av_lsize_(av_vlane_(f->vals[v].type));
    u64 x = 0;
    for (i32 i = ls - 1; i >= 0; i--) x = x << 8 | d[i];
    return x;
}

// Whether the code generator does operation in itself; else it is taken
// apart lane by lane first (av_lowervec_). VO_X86 always is.
static b32 av_vnative_(av_module *m, av_ins *in, av_fn *f)
{
    av_type t = in->type, e = av_vlane_(t);
    i32 ls = av_lsize_(e);
    b32 flt = av_isflt_(e), s41 = (m->cpu & AV_SSE41) != 0, avx2 = (m->cpu & AV_AVX2) != 0;
    switch (in->sub) {
    case VO_ADD: case VO_SUB: case VO_AND: case VO_OR: case VO_XOR: case VO_NEG: case VO_NOT:
    case VO_SQRT: case VO_FABS: case VO_BITS: case VO_SPLAT: case VO_LANE: case VO_SETLANE:
    case VO_SHUF: case VO_SEL: case VO_X86:
        return 1;
    case VO_MUL: return flt || ls == 2 || ls == 4;
    case VO_DIV: return flt;
    case VO_UDIV: case VO_REM: case VO_UREM: return 0;
    case VO_SHL: case VO_SHR: case VO_USHR: {
        av_value *c = &f->vals[in->b];
        b32 uniform = !av_isvec_(c->type) || (c->kind == V_VEC && av_vsame_(f, in->b));
        if (uniform) return 1;
        return avx2 && (ls == 4 || (ls == 8 && in->sub != VO_SHR));
    }
    case VO_MIN: case VO_MAX: case VO_UMIN: case VO_UMAX:
        if (flt || ls == 1 || ls == 2 || ls == 4) return 1;
        return (m->cpu & AV_SSE42) != 0;   // 64-bit lanes: pcmpgtq and a select
    case VO_FLOOR: case VO_CEIL: case VO_TRUNC: case VO_ROUND: case VO_RINT:
        return s41;
    case VO_FMA: return (m->cpu & AV_FMA) != 0;
    case VO_CMP:
        if (flt || ls < 8) return 1;
        return in->imm == AV_EQ || in->imm == AV_NE || (m->cpu & AV_SSE42);
    case VO_CVT: {
        av_type from = f->vals[in->a].type, fe = av_vlane_(from);
        if (!flt && !av_isflt_(fe) && av_lsize_(fe) == ls) return 1;   // the same bits
        if (in->imm == K_SIGNED && ((fe == AV_I32 && e == AV_F32) || (fe == AV_F32 && e == AV_I32))) return 1;
        if ((fe == AV_F32 && e == AV_F64) || (fe == AV_F64 && e == AV_F32)) return 1;
        if (in->imm == K_SIGNED && ((fe == AV_I32 && e == AV_F64) || (fe == AV_F64 && e == AV_I32))) return 1;
        return 0;
    }
    }
    return 0;
}

#define VX(pfx, map, opc) ((u32)(pfx) << 16 | (u32)(map) << 8 | (u32)(opc))

static u32 av_pick4_(i32 k, u32 a, u32 b, u32 c, u32 d) { return k == 0 ? a : k == 1 ? b : k == 2 ? c : d; }

static void av_vic_(av_cg *g, u32 code, b32 w, b32 l, i32 d, i32 x, av_rm y, i32 imm)
{
    av_vi_(g, (u8)(code >> 16), (i32)(code >> 8 & 255), (u8)code, w, l, d, x, y, imm);
}

// constant c (bytes, repeated to fill) as memory
static av_rm av_vk_(av_cg *g, u64 c, i32 ls, b32 l)
{
    u8 b[32];
    for (i32 i = 0; i < 32; i++) b[i] = (u8)(c >> 8*(i % ls));
    return av_rodata_(g, b, l ? 32 : 16);
}

// the instruction of a lane-wise operation, 0 if there is none
static u32 av_vopc_(av_module *m, u8 op, av_type e)
{
    i32 ls = av_lsize_(e);
    b32 flt = av_isflt_(e), pd = e == AV_F64, s41 = (m->cpu & AV_SSE41) != 0;
    u8 fp = pd ? 0x66 : 0;
    i32 k = ls == 1 ? 0 : ls == 2 ? 1 : ls == 4 ? 2 : 3;
    b32 sg = e != AV_U8 && e != AV_U16;
    switch (op) {
    case VO_ADD: return flt ? VX(fp, 1, 0x58) : VX(0x66, 1, av_pick4_(k, 0xfc, 0xfd, 0xfe, 0xd4));
    case VO_SUB: return flt ? VX(fp, 1, 0x5c) : VX(0x66, 1, av_pick4_(k, 0xf8, 0xf9, 0xfa, 0xfb));
    case VO_MUL: return flt ? VX(fp, 1, 0x59) : ls == 2 ? VX(0x66, 1, 0xd5) : ls == 4 && s41 ? VX(0x66, 2, 0x40) : 0;
    case VO_DIV: return flt ? VX(fp, 1, 0x5e) : 0;
    case VO_AND: return flt ? VX(fp, 1, 0x54) : VX(0x66, 1, 0xdb);
    case VO_OR:  return flt ? VX(fp, 1, 0x56) : VX(0x66, 1, 0xeb);
    case VO_XOR: return flt ? VX(fp, 1, 0x57) : VX(0x66, 1, 0xef);
    case VO_MIN: case VO_MAX: case VO_UMIN: case VO_UMAX: {
        b32 mx = op == VO_MAX || op == VO_UMAX, uns = op >= VO_UMIN || !sg;
        if (flt) return VX(fp, 1, mx ? 0x5f : 0x5d);
        if (ls == 1 && uns) return VX(0x66, 1, mx ? 0xde : 0xda);
        if (ls == 2 && !uns) return VX(0x66, 1, mx ? 0xee : 0xea);
        if (!s41 || ls == 8) return 0;
        return VX(0x66, 2, (ls == 1 ? 0x38 : ls == 2 ? 0x3a : uns ? 0x3b : 0x39) + (mx ? 4 : 0));
    }
    }
    return 0;
}

// a lane-wise operation with one instruction: d = x op y, half by half
static void av_vbin2_(av_cg *g, av_ins *in, u32 code, b32 w, i32 x, i32 y, i32 imm)
{
    i32 nh;
    b32 l;
    av_vshape_(g, in->type, &nh, &l);
    for (i32 h = 0; h < nh; h++) {
        i32 d = av_vdst_(g, in->dst, y, XMM13);
        i32 xr = av_vrin_(g, x, h, XMM15, l);
        av_rm ys = av_vsrc_(g, y, h, XMM14, l);
        av_vic_(g, code, w, l, d, xr, ys, imm);
        av_vst_(g, in->dst, h, d, l);
    }
}

// signed compare of integer lanes: d = x > y (pcmpgt), x, y registers; for
// unsigned lanes both flipped by the sign first (in scratch registers)
static u32 av_vgt_(i32 ls)
{
    return ls == 8 ? VX(0x66, 2, 0x37) : VX(0x66, 1, av_pick4_(ls - 1, 0x64, 0x65, 0, 0x66));
}

// compare integer lanes of t, x op y, into r (half h): r gets all ones
// where it holds. Uses xmm13-15; r is one of them.
static void av_vicmp_(av_cg *g, av_type t, i32 op, i32 x, i32 y, i32 h, b32 l, i32 r)
{
    av_type e = av_vlane_(t);
    i32 ls = av_lsize_(e);
    b32 uns = op >= AV_ULT && op <= AV_UGE;
    i32 base = uns ? op - AV_ULT + AV_LT : op;
    if (base == AV_EQ || base == AV_NE) {
        av_vld_(g, r, x, h, l);
        av_rm ys = av_vsrc_(g, y, h, r == XMM14 ? XMM15 : XMM14, l);
        if (ls < 8) av_vic_(g, VX(0x66, 1, av_pick4_(ls - 1, 0x74, 0x75, 0, 0x76)), 0, l, r, r, ys, -1);
        else if (g->m->cpu & AV_SSE41) av_vic_(g, VX(0x66, 2, 0x29), 0, l, r, r, ys, -1);
        else {   // pcmpeqd, then both halves of each quadword
            i32 s = r == XMM13 ? XMM14 : XMM13;
            av_vic_(g, VX(0x66, 1, 0x76), 0, l, r, r, ys, -1);
            av_vic_(g, VX(0x66, 1, 0x70), 0, l, s, 0, av_R_(r), 0xb1);   // pshufd: swap the dwords
            av_vic_(g, VX(0x66, 1, 0xdb), 0, l, r, r, av_R_(s), -1);
        }
        if (base == AV_NE) {
            i32 s = r == XMM13 ? XMM14 : XMM13;
            av_vic_(g, VX(0x66, 1, 0x76), 0, l, s, s, av_R_(s), -1);
            av_vic_(g, VX(0x66, 1, 0xef), 0, l, r, r, av_R_(s), -1);
        }
        return;
    }
    // gt: x > y; lt: y > x; ge: not lt; le: not gt
    b32 swap = base == AV_LT || base == AV_GE, inv = base == AV_GE || base == AV_LE;
    i32 p = swap ? y : x, q = swap ? x : y;
    i32 s = r == XMM14 ? XMM15 : XMM14;   // q's register
    av_vld_(g, r, p, h, l);
    if (uns) {
        av_vld_(g, s, q, h, l);
        av_rm sb = av_vk_(g, (u64)1 << (8*ls - 1), ls, l);
        av_vic_(g, VX(0x66, 1, 0xef), 0, l, r, r, sb, -1);
        av_vic_(g, VX(0x66, 1, 0xef), 0, l, s, s, sb, -1);
        av_vic_(g, av_vgt_(ls), 0, l, r, r, av_R_(s), -1);
    } else {
        av_rm qs = av_vsrc_(g, q, h, s, l);
        av_vic_(g, av_vgt_(ls), 0, l, r, r, qs, -1);
    }
    if (inv) {
        i32 o = r == XMM13 ? XMM14 : XMM13;
        av_vic_(g, VX(0x66, 1, 0x76), 0, l, o, o, av_R_(o), -1);
        av_vic_(g, VX(0x66, 1, 0xef), 0, l, r, r, av_R_(o), -1);
    }
}

// shifts: by an immediate n, or by the count in memory c (the low 64
// bits of 16 bytes)
static void av_vshift_(av_cg *g, av_ins *in, i32 h, b32 l, b32 isimm, i64 n, av_rm c)
{
    av_type e = av_vlane_(in->type);
    i32 ls = av_lsize_(e), bits = 8*ls;
    u8 op = in->sub;
    i32 d = av_vdst_(g, in->dst, 0, XMM13);
    if (isimm && (u64)n >= (u64)bits) {
        if (op != VO_SHR) {   // all zero
            av_vic_(g, VX(0x66, 1, 0xef), 0, l, d, d, av_R_(d), -1);
            av_vst_(g, in->dst, h, d, l);
            return;
        }
        n = bits - 1;
    }
    static const u8 ext[] = {6, 4, 2};   // shl, shr, ushr
    static const u8 rop[3][3] = {{0xf1, 0xf2, 0xf3}, {0xe1, 0xe2, 0}, {0xd1, 0xd2, 0xd3}};
    i32 which = op - VO_SHL;
    if (ls == 1) {   // as words: the bytes unpacked, shifted, packed again
        av_vld_(g, XMM15, in->a, h, l);
        av_vic_(g, VX(0x66, 1, 0xef), 0, l, XMM13, XMM13, av_R_(XMM13), -1);   // zero
        i32 lo, hi;
        if (op == VO_USHR) {   // zero-extended words
            av_vic_(g, VX(0x66, 1, 0x68), 0, l, XMM14, XMM15, av_R_(XMM13), -1);   // punpckhbw
            av_vic_(g, VX(0x66, 1, 0x60), 0, l, XMM15, XMM15, av_R_(XMM13), -1);   // punpcklbw
            lo = XMM15;
            hi = XMM14;
        } else {   // each byte in the high half of a word
            av_vic_(g, VX(0x66, 1, 0xef), 0, l, XMM14, XMM14, av_R_(XMM14), -1);
            av_vic_(g, VX(0x66, 1, 0x60), 0, l, XMM13, XMM13, av_R_(XMM15), -1);
            av_vic_(g, VX(0x66, 1, 0x68), 0, l, XMM14, XMM14, av_R_(XMM15), -1);
            lo = XMM13;
            hi = XMM14;
        }
        for (i32 j = 0; j < 2; j++) {
            i32 r = j ? hi : lo;
            if (isimm) av_vshi_(g, 0x71, ext[which], l, r, r, (i32)n);
            else av_vic_(g, VX(0x66, 1, rop[which][0]), 0, l, r, r, c, -1);
            if (op == VO_SHL) av_vshi_(g, 0x71, 2, l, r, r, 8);        // psrlw 8
            else if (op == VO_SHR) av_vshi_(g, 0x71, 4, l, r, r, 8);   // psraw 8
        }
        av_vic_(g, VX(0x66, 1, op == VO_SHR ? 0x63 : 0x67), 0, l, lo, lo, av_R_(hi), -1);   // pack
        av_vst_(g, in->dst, h, lo, l);
        return;
    }
    if (ls == 8 && op == VO_SHR) {   // ((x >>> n) ^ m) - m, m = sign >>> n
        if (!isimm) {   // a count of 64 or more as 63
            av_load_(&g->a, 8, RAX, c);
            av_movi_(&g->a, 4, RCX, 63);
            av_alui_(&g->a, 7, 8, av_R_(RAX), 63);
            av_enc_(&g->a, 0, 1, 0, 0x0f47, RAX, av_R_(RCX), 0);   // cmova rax, rcx
            av_store_(&g->a, 8, c, RAX);
        }
        av_vld_(g, XMM15, in->a, h, l);
        av_vldm_(g, XMM14, av_vk_(g, (u64)1 << 63, 8, l), l);
        for (i32 r = XMM15; r >= XMM14; r--) {
            if (isimm) av_vshi_(g, 0x73, 2, l, r, r, (i32)n);
            else av_vic_(g, VX(0x66, 1, 0xd3), 0, l, r, r, c, -1);
        }
        av_vic_(g, VX(0x66, 1, 0xef), 0, l, XMM15, XMM15, av_R_(XMM14), -1);
        av_vic_(g, VX(0x66, 1, 0xfb), 0, l, XMM15, XMM15, av_R_(XMM14), -1);   // psubq
        av_vst_(g, in->dst, h, XMM15, l);
        return;
    }
    i32 k = ls == 2 ? 0 : ls == 4 ? 1 : 2;
    i32 x = av_vrin_(g, in->a, h, XMM15, l);
    if (isimm) av_vshi_(g, (u8)(0x71 + k), ext[which], l, d, x, (i32)n);
    else av_vic_(g, VX(0x66, 1, rop[which][k]), 0, l, d, x, c, -1);
    av_vst_(g, in->dst, h, d, l);
}

// the scalar x into the low lane of xmm register r (other lanes: junk)
static void av_vscalar_(av_cg *g, i32 r, i32 x)
{
    av_type t = g->f->vals[x].type;
    if (av_isflt_(t)) {
        av_ldf_(g, r, x);
        return;
    }
    av_ldi_(g, RAX, x);
    av_movqx_(&g->a, av_is64_(t), r, av_R_(RAX));
}

// every lane of r (an xmm register holding the value in lane 0) the same
static void av_vbcast_(av_cg *g, i32 r, i32 ls, b32 l)
{
    if (g->m->cpu & AV_AVX2) {   // vpbroadcast b/w/d/q
        av_vex_(&g->a, 0x66, 2, 0, l, (u8)(ls == 1 ? 0x78 : ls == 2 ? 0x79 : ls == 4 ? 0x58 : 0x59),
                r & 15, XMM0, av_R_(r & 15), 0);
        return;
    }
    if (ls == 1) av_vic_(g, VX(0x66, 1, 0x60), 0, 0, r, r, av_R_(r), -1);   // punpcklbw: a word
    if (ls <= 2) av_vic_(g, VX(0xf2, 1, 0x70), 0, 0, r, 0, av_R_(r), 0);    // pshuflw: four words
    av_vic_(g, VX(0x66, 1, 0x70), 0, 0, r, 0, av_R_(r), ls == 8 ? 0x44 : 0);   // pshufd
    if (l) {   // the upper half too (AVX: vinsertf128)
        av_vex_(&g->a, 0x66, 3, 0, 1, 0x18, r & 15, r, av_R_(r & 15), 1);
        av_e1_(&g->a, 1);
    }
}

// the address in vtmp of lane i of a vector stored there
static av_rm av_vtmp_(av_cg *g, i32 off) { return av_fb_(g, g->vtmp + off); }

// scalar load or store of a lane at memory x: integer lanes through rax
static void av_vlaneld_(av_cg *g, av_type e, i32 dst, av_rm x)
{
    if (av_isflt_(e)) {
        i32 xr = av_dreg_(g, dst, 0, XMM15);
        av_movf_(&g->a, e == AV_F64, xr, x);
        av_stfv_(g, dst, xr);
        return;
    }
    i32 r = av_dreg_(g, dst, 0, RAX);
    switch (e) {
    case AV_I8:  av_movx_(&g->a, 1, 1, 0, r, x); break;
    case AV_U8:  av_movx_(&g->a, 0, 1, 0, r, x); break;
    case AV_I16: av_movx_(&g->a, 1, 2, 0, r, x); break;
    case AV_U16: av_movx_(&g->a, 0, 2, 0, r, x); break;
    case AV_I32: av_load_(&g->a, 4, r, x); break;
    default:     av_load_(&g->a, 8, r, x); break;
    }
    av_sti_(g, dst, r);
}

static void av_vlanest_(av_cg *g, av_type e, av_rm x, i32 v)
{
    i32 ls = av_lsize_(e);
    if (av_isflt_(g->f->vals[v].type)) {
        av_rm s = av_fsrc_(g, v, XMM15);
        if (!s.isreg) { av_movf_(&g->a, ls == 8, XMM15, s); s = av_R_(XMM15); }
        av_stf_(&g->a, ls == 8, x, s.reg);
        return;
    }
    av_ldi_(g, RAX, v);
    av_store_(&g->a, ls, x, RAX);
}

// all of vector v into vtmp at off
static void av_vtotmp_(av_cg *g, i32 v, i32 off)
{
    av_type t = g->f->vals[v].type;
    if (av_vreg_in_(g, v)) {
        av_vstm_(g, av_vtmp_(g, off), g->reg[v], av_vbytes_(t) == 32);
        return;
    }
    for (i32 h = 0; h < av_vbytes_(t) / 16; h++) {
        av_vld_(g, XMM15, v, h, 0);
        av_vstm_(g, av_vtmp_(g, off + 16*h), XMM15, 0);
    }
}

// vtmp at off into vector dst
static void av_vfromtmp_(av_cg *g, i32 dst, i32 off)
{
    av_type t = g->f->vals[dst].type;
    if (av_vreg_in_(g, dst)) {
        av_vldm_(g, g->reg[dst], av_vtmp_(g, off), av_vbytes_(t) == 32);
        return;
    }
    for (i32 h = 0; h < av_vbytes_(t) / 16; h++) {
        av_vldm_(g, XMM15, av_vtmp_(g, off + 16*h), 0);
        av_vst_(g, dst, h, XMM15, 0);
    }
}

// a shuffle within 16 bytes with one instruction: pshufd, shufps,
// shufpd, unpck; 0 if none fits
static b32 av_vshuf1_(av_cg *g, av_ins *in, u8 const *ix)
{
    av_type t = in->type, st = g->f->vals[in->a].type;
    if (av_vbytes_(t) != 16 || av_vbytes_(st) != 16) return 0;
    i32 ls = av_lsize_(av_vlane_(t)), n = 16 / ls;
    for (i32 i = 0; i < n; i++) if (ix[i] == 255) return 0;
    i32 y = in->b ? in->b : in->a;
    if (ls == 4) {
        i32 src[4];
        for (i32 i = 0; i < 4; i++) src[i] = ix[i] < 4 || in->b == in->a ? in->a : in->b;
        if (src[0] == src[1] && src[1] == src[2] && src[2] == src[3]) {   // pshufd
            i32 imm = 0;
            for (i32 i = 0; i < 4; i++) imm |= (ix[i] & 3) << 2*i;
            i32 d = av_vdst_(g, in->dst, 0, XMM13);
            av_vic_(g, VX(0x66, 1, 0x70), 0, 0, d, 0, av_vsrc_(g, src[0], 0, XMM15, 0), imm);
            av_vst_(g, in->dst, 0, d, 0);
            return 1;
        }
        if (src[0] == src[1] && src[2] == src[3]) {   // shufps: two lanes of each
            i32 imm = (ix[0] & 3) | (ix[1] & 3) << 2 | (ix[2] & 3) << 4 | (ix[3] & 3) << 6;
            i32 d = av_vdst_(g, in->dst, src[2], XMM13);
            i32 xr = av_vrin_(g, src[0], 0, XMM15, 0);
            av_rm ys = av_vsrc_(g, src[2], 0, XMM14, 0);
            av_vic_(g, VX(0, 1, 0xc6), 0, 0, d, xr, ys, imm);
            av_vst_(g, in->dst, 0, d, 0);
            return 1;
        }
        return 0;
    }
    if (ls == 8) {   // shufpd x, y: lane 0 from x, lane 1 from y
        i32 xs = ix[0] < 2 ? in->a : y, ys2 = ix[1] < 2 ? in->a : y;
        i32 imm = (ix[0] & 1) | (ix[1] & 1) << 1;
        i32 d = av_vdst_(g, in->dst, ys2, XMM13);
        i32 xr = av_vrin_(g, xs, 0, XMM15, 0);
        av_rm s = av_vsrc_(g, ys2, 0, XMM14, 0);
        av_vic_(g, VX(0x66, 1, 0xc6), 0, 0, d, xr, s, imm);
        av_vst_(g, in->dst, 0, d, 0);
        return 1;
    }
    return 0;
}

static void av_vshuffle_(av_cg *g, av_ins *in)
{
    av_fn *f = g->f;
    u8 const *ix = av_vdata_(f, in->idx);
    av_type t = in->type, st = f->vals[in->a].type, e = av_vlane_(t);
    i32 ls = av_lsize_(e), n = av_vbytes_(t) / ls, ns = av_vbytes_(st) / ls;
    if (av_vshuf1_(g, in, ix)) return;
    if ((g->m->cpu & AV_SSSE3) && av_vbytes_(t) == 16 && av_vbytes_(st) == 16) {   // pshufb, one per source
        u8 mk[2][16];
        for (i32 i = 0; i < 16; i++) {
            i32 k = ix[i / ls];
            for (i32 s = 0; s < 2; s++) mk[s][i] = k != 255 && k / ns == s ? (u8)((k % ns) * ls + i % ls) : 0x80;
        }
        i32 d = XMM13;
        av_vld_(g, d, in->a, 0, 0);
        av_vic_(g, VX(0x66, 2, 0x00), 0, 0, d, d, av_rodata_(g, mk[0], 16), -1);
        if (in->b) {
            av_vld_(g, XMM14, in->b, 0, 0);
            av_vic_(g, VX(0x66, 2, 0x00), 0, 0, XMM14, XMM14, av_rodata_(g, mk[1], 16), -1);
            av_vic_(g, VX(0x66, 1, 0xeb), 0, 0, d, d, av_R_(XMM14), -1);
        }
        av_vst_(g, in->dst, 0, d, 0);
        return;
    }
    // through memory: the sources at vtmp, the result built after them
    av_vtotmp_(g, in->a, 0);
    if (in->b) av_vtotmp_(g, in->b, av_vbytes_(st));
    i32 out = 64;
    for (i32 i = 0; i < n; i++) {
        av_rm d = av_vtmp_(g, out + i*ls);
        if (ix[i] == 255) {
            av_movmi_(&g->a, ls == 8 ? 8 : ls, d, 0);
            continue;
        }
        av_load_(&g->a, ls == 8 ? 8 : ls == 4 ? 4 : ls == 2 ? 2 : 1, RAX, av_vtmp_(g, ix[i] * ls));
        av_store_(&g->a, ls, d, RAX);
    }
    av_vfromtmp_(g, in->dst, out);
}

static i32 av_x86find_(av_str name)
{
    for (i32 i = 0; i < countof(av_x86tab_); i++) if (av_eq_(name, av_cstr_(av_x86tab_[i].name))) return i;
    return -1;
}

// an instruction of the table: VEX when it exists only so, for 256 bits,
// or with AVX; r the ModRM.reg field, v the extra source (0: none)
static void av_xenc_(av_cg *g, av_x86ins const *e, b32 w, b32 l, i32 r, i32 v, av_rm x, i32 imm)
{
    av_asm *a = &g->a;
    if (x.isreg) x.reg = (i8)(x.reg & 15);
    if ((e->fl & XF_VEX) || l || av_vexon_(g)) {
        av_vex_(a, e->pfx, e->map, w, l, e->opc, r & 15, v ? v : XMM0, x, imm >= 0);
    } else {
        if (v && v != r) av_movaps_(a, r, v);
        u32 op = (e->map == 1 ? 0x0f00u : e->map == 2 ? 0x0f3800u : 0x0f3a00u) | e->opc;
        av_enc_(a, e->pfx, w, 0, op, r & 15, x, imm >= 0);
    }
    if (imm >= 0) av_e1_(a, imm);
}

static void av_genx86_(av_cg *g, av_ins *in)
{
    av_fn *f = g->f;
    av_x86ins const *e = &av_x86tab_[in->imm & 0xffff];
    i32 imm = e->fl & XF_IMM ? (i32)(in->imm >> 16 & 255) : -1;
    av_type ta = f->vals[in->a].type, tb = in->b ? f->vals[in->b].type : AV_VOID;
    b32 l = (av_isvec_(in->type) && av_vbytes_(in->type) == 32) || (av_isvec_(ta) && av_vbytes_(ta) == 32)
         || (av_isvec_(tb) && av_vbytes_(tb) == 32);
    b32 w = (e->fl & XF_W) != 0;
    if (e->fl & XF_GPRD) {   // an integer result
        av_rm s = av_R_(av_vrin_(g, in->a, 0, XMM15, l));   // movmsk and pextr take registers
        w = av_is64_(in->type);
        if (e->fl & XF_REV) av_xenc_(g, e, w, l, s.reg, 0, av_R_(RAX), imm);
        else av_xenc_(g, e, w, l, RAX, 0, s, imm);
        if (!w && (e->opc == 0x14 || e->opc == 0xc5)) {}   // pextrb, pextrw: zero-extended already
        av_sti_(g, in->dst, RAX);
        return;
    }
    if (e->fl & (XF_FLAGS | XF_ECX)) {
        i32 x = av_vrin_(g, in->a, 0, XMM15, l);
        av_rm s = av_vsrc_(g, in->b, 0, XMM14, l);
        av_xenc_(g, e, w, l, x, 0, s, imm);
        if (e->fl & XF_ECX) {
            av_sti_(g, in->dst, RCX);
            return;
        }
        av_setcc_(&g->a, e->cc, RAX);
        av_movx_(&g->a, 0, 1, 0, RAX, av_R_(RAX));
        av_sti_(g, in->dst, RAX);
        return;
    }
    if (e->fl & XF_XMM0) {   // the result in xmm0: saved around it
        av_vstm_(g, av_vtmp_(g, 64), XMM0, 0);
        i32 x = av_vrin_(g, in->a, 0, XMM15, 0);
        av_rm s = av_vsrc_(g, in->b, 0, XMM14, 0);
        av_xenc_(g, e, 0, 0, x, 0, s, imm);
        av_vmovrr_(g, XMM13, XMM0, 0);
        av_vldm_(g, XMM0, av_vtmp_(g, 64), 0);
        av_vst_(g, in->dst, 0, XMM13, 0);
        return;
    }
    i32 d = av_vdst_(g, in->dst, in->b, XMM13);
    if (e->fl & XF_UN) {
        av_rm s = av_vsrc_(g, in->a, 0, XMM15, av_isvec_(ta) && av_vbytes_(ta) == 32);
        av_xenc_(g, e, w, l, d, 0, s, imm);
    } else if (e->fl & XF_GPRS) {
        i32 x = av_vrin_(g, in->a, 0, XMM15, l);
        av_ldi_(g, RAX, in->b);
        av_xenc_(g, e, av_is64_(tb), l, d, x, av_R_(RAX), imm);
    } else {
        i32 x = av_vrin_(g, in->a, 0, XMM15, l);
        av_rm s = av_vsrc_(g, in->b, 0, XMM14, l);
        av_xenc_(g, e, w, l, d, x, s, imm);
    }
    if (av_isvec_(in->type)) av_vst_(g, in->dst, 0, d, av_vbytes_(in->type) == 32);
}

static void av_genvop_(av_cg *g, av_ins *in)
{
    av_fn *f = g->f;
    av_module *m = g->m;
    av_asm *a = &g->a;
    av_type t = in->type;
    if (in->sub != VO_LANE && !av_vnative_(m, in, f)) {
        av_cgerr_(g, (i32)(in - f->ins), "vector operation %d not lowered", in->sub);
        return;
    }
    if (in->sub == VO_X86) {
        av_genx86_(g, in);
        return;
    }
    if (in->sub == VO_LANE) {   // a scalar from memory, or from the register
        av_type st = f->vals[in->a].type, e = t;
        i32 ls = av_lsize_(e), off = (i32)in->imm * ls;
        if (!av_vreg_in_(g, in->a)) {
            if (f->vals[in->a].kind == V_REG && !g->spill[in->a]) return;   // undefined
            av_vlaneld_(g, e, in->dst, av_rmoff_(av_vmem_(g, in->a, off / 16), off % 16));
            return;
        }
        i32 r = g->reg[in->a], fr = av_isflt_(e) ? av_dreg_(g, in->dst, 0, XMM15) : XMM15;
        if (off >= 16) {   // vextractf128 the upper half
            av_vex_(a, 0x66, 3, 0, 1, 0x19, r & 15, XMM0, av_R_(fr & 15), 1);
            av_e1_(a, 1);
            r = fr;
            off -= 16;
        }
        if (off) {   // psrldq: the lane to the bottom
            av_vshi_(g, 0x73, 3, 0, fr, r, off);
            r = fr;
        }
        if (av_isflt_(e)) {
            av_vmovrr_(g, fr, r, 0);
            av_stfv_(g, in->dst, fr);
        } else {
            i32 d = av_dreg_(g, in->dst, 0, RAX);
            av_movqr_(a, ls == 8, av_R_(d), r);
            av_canonr_(g, d, e);
            av_sti_(g, in->dst, d);
        }
        (void)st;
        return;
    }
    av_type e = av_vlane_(t);
    i32 ls = av_lsize_(e), nh;
    b32 l, flt = av_isflt_(e), pd = e == AV_F64;
    u8 fp = pd ? 0x66 : 0;
    av_vshape_(g, t, &nh, &l);
    switch (in->sub) {
    case VO_ADD: case VO_SUB: case VO_AND: case VO_OR: case VO_XOR: case VO_DIV:
        av_vbin2_(g, in, av_vopc_(m, in->sub, e), 0, in->a, in->b, -1);
        return;
    case VO_MUL:
        if (av_vopc_(m, VO_MUL, e)) {
            av_vbin2_(g, in, av_vopc_(m, VO_MUL, e), 0, in->a, in->b, -1);
            return;
        }
        for (i32 h = 0; h < nh; h++) {   // 32-bit lanes without pmulld: pmuludq of the even and odd ones
            av_vld_(g, XMM15, in->a, h, l);
            av_vld_(g, XMM14, in->b, h, l);
            av_vic_(g, VX(0x66, 1, 0xf4), 0, l, XMM13, XMM15, av_R_(XMM14), -1);
            av_vshi_(g, 0x73, 2, l, XMM15, XMM15, 32);
            av_vshi_(g, 0x73, 2, l, XMM14, XMM14, 32);
            av_vic_(g, VX(0x66, 1, 0xf4), 0, l, XMM15, XMM15, av_R_(XMM14), -1);
            av_vic_(g, VX(0x66, 1, 0x70), 0, l, XMM13, 0, av_R_(XMM13), 0x08);
            av_vic_(g, VX(0x66, 1, 0x70), 0, l, XMM15, 0, av_R_(XMM15), 0x08);
            av_vic_(g, VX(0x66, 1, 0x62), 0, l, XMM13, XMM13, av_R_(XMM15), -1);   // punpckldq
            av_vst_(g, in->dst, h, XMM13, l);
        }
        return;
    case VO_NEG:
        for (i32 h = 0; h < nh; h++) {
            i32 d = av_vdst_(g, in->dst, in->a, XMM13);
            if (flt) {
                i32 x = av_vrin_(g, in->a, h, XMM15, l);
                av_vic_(g, VX(fp, 1, 0x57), 0, l, d, x, av_vk_(g, (u64)1 << (8*ls - 1), ls, l), -1);
            } else {
                av_rm s = av_vsrc_(g, in->a, h, XMM15, l);
                av_vic_(g, VX(0x66, 1, 0xef), 0, l, XMM14, XMM14, av_R_(XMM14), -1);
                av_vic_(g, av_vopc_(m, VO_SUB, e), 0, l, d, XMM14, s, -1);
            }
            av_vst_(g, in->dst, h, d, l);
        }
        return;
    case VO_NOT:
        for (i32 h = 0; h < nh; h++) {
            i32 d = av_vdst_(g, in->dst, 0, XMM13);
            i32 x = av_vrin_(g, in->a, h, XMM15, l);
            av_vic_(g, VX(0x66, 1, 0xef), 0, l, d, x, av_vk_(g, ~(u64)0, 8, l), -1);
            av_vst_(g, in->dst, h, d, l);
        }
        return;
    case VO_FABS:
        for (i32 h = 0; h < nh; h++) {
            i32 d = av_vdst_(g, in->dst, 0, XMM13);
            i32 x = av_vrin_(g, in->a, h, XMM15, l);
            av_vic_(g, VX(fp, 1, 0x54), 0, l, d, x, av_vk_(g, ~((u64)1 << (8*ls - 1)), ls, l), -1);
            av_vst_(g, in->dst, h, d, l);
        }
        return;
    case VO_SQRT:
        for (i32 h = 0; h < nh; h++) {
            i32 d = av_vdst_(g, in->dst, 0, XMM13);
            av_vic_(g, VX(fp, 1, 0x51), 0, l, d, 0, av_vsrc_(g, in->a, h, XMM15, l), -1);
            av_vst_(g, in->dst, h, d, l);
        }
        return;
    case VO_FLOOR: case VO_CEIL: case VO_TRUNC: case VO_ROUND: case VO_RINT: {
        static const u8 mode[] = {9, 10, 11, 11, 4};
        for (i32 h = 0; h < nh; h++) {
            i32 d = av_vdst_(g, in->dst, 0, XMM13);
            av_rm s = av_vsrc_(g, in->a, h, XMM15, l);
            if (in->sub == VO_ROUND) {   // trunc(a + copysign(just below 0.5, a))
                av_vld_(g, XMM15, in->a, h, l);
                av_vic_(g, VX(fp, 1, 0x54), 0, l, XMM14, XMM15, av_vk_(g, (u64)1 << (8*ls - 1), ls, l), -1);
                av_vic_(g, VX(fp, 1, 0x56), 0, l, XMM14, XMM14,
                        av_vk_(g, pd ? 0x3fdfffffffffffffull : 0x3effffff, ls, l), -1);
                av_vic_(g, VX(fp, 1, 0x58), 0, l, XMM14, XMM14, av_R_(XMM15), -1);
                s = av_R_(XMM14);
            }
            av_vic_(g, VX(0x66, 3, pd ? 0x09 : 0x08), 0, l, d, 0, s, mode[in->sub - VO_FLOOR]);
            av_vst_(g, in->dst, h, d, l);
        }
        return;
    }
    case VO_FMA:   // vfmadd231: c += a * b
        for (i32 h = 0; h < nh; h++) {
            av_vld_(g, XMM13, in->idx, h, l);
            i32 x = av_vrin_(g, in->a, h, XMM15, l);
            av_rm s = av_vsrc_(g, in->b, h, XMM14, l);
            av_vex_(a, 0x66, 2, pd, l, 0xb8, XMM13 & 15, x, s, 0);
            av_vst_(g, in->dst, h, XMM13, l);
        }
        return;
    case VO_MIN: case VO_MAX: case VO_UMIN: case VO_UMAX: {
        b32 mx = in->sub == VO_MAX || in->sub == VO_UMAX;
        if (flt) {   // as C's fmin and fmax (see the scalar code)
            for (i32 h = 0; h < nh; h++) {
                av_vld_(g, XMM15, in->a, h, l);
                av_vld_(g, XMM14, in->b, h, l);
                av_vic_(g, VX(fp, 1, mx ? 0x5f : 0x5d), 0, l, XMM13, XMM15, av_R_(XMM14), -1);
                av_vic_(g, VX(fp, 1, 0xc2), 0, l, XMM14, XMM14, av_R_(XMM14), 7);   // cmpord b, b
                av_vic_(g, VX(fp, 1, 0x54), 0, l, XMM13, XMM13, av_R_(XMM14), -1);
                av_vic_(g, VX(fp, 1, 0x55), 0, l, XMM14, XMM14, av_R_(XMM15), -1);
                av_vic_(g, VX(fp, 1, 0x56), 0, l, XMM13, XMM13, av_R_(XMM14), -1);
                av_vld_(g, XMM14, in->b, h, l);
                av_vic_(g, VX(fp, 1, 0xc2), 0, l, XMM14, XMM14, av_R_(XMM15), mx ? 4 : 0);   // cmpneq / cmpeq
                if (!mx) {
                    av_vic_(g, VX(fp, 1, 0x54), 0, l, XMM14, XMM14, av_R_(XMM15), -1);
                    av_vic_(g, VX(fp, 1, 0x56), 0, l, XMM13, XMM13, av_R_(XMM14), -1);
                } else {
                    av_vic_(g, VX(fp, 1, 0x56), 0, l, XMM14, XMM14, av_R_(XMM15), -1);
                    av_vic_(g, VX(fp, 1, 0x54), 0, l, XMM13, XMM13, av_R_(XMM14), -1);
                }
                av_vst_(g, in->dst, h, XMM13, l);
            }
            return;
        }
        u32 op = av_vopc_(m, in->sub, e);
        if (op) {
            av_vbin2_(g, in, op, 0, in->a, in->b, -1);
            return;
        }
        // a compare and a select: m = a > b (signed or unsigned)
        b32 uns = in->sub >= VO_UMIN || e == AV_U8 || e == AV_U16;
        for (i32 h = 0; h < nh; h++) {
            av_vicmp_(g, t, uns ? AV_UGT : AV_GT, in->a, in->b, h, l, XMM13);
            av_vld_(g, XMM15, mx ? in->a : in->b, h, l);
            av_vic_(g, VX(0x66, 1, 0xdb), 0, l, XMM15, XMM15, av_R_(XMM13), -1);   // pand: where a > b
            av_vld_(g, XMM14, mx ? in->b : in->a, h, l);
            av_vic_(g, VX(0x66, 1, 0xdf), 0, l, XMM13, XMM13, av_R_(XMM14), -1);   // pandn: elsewhere
            av_vic_(g, VX(0x66, 1, 0xeb), 0, l, XMM13, XMM13, av_R_(XMM15), -1);
            av_vst_(g, in->dst, h, XMM13, l);
        }
        return;
    }
    case VO_SHL: case VO_SHR: case VO_USHR: {
        av_value *c = &f->vals[in->b];
        av_type ct = c->type;
        if (av_isvec_(ct) && !(c->kind == V_VEC && av_vsame_(f, in->b))) {   // AVX2: a count per lane
            u8 op = in->sub == VO_SHL ? 0x47 : in->sub == VO_SHR ? 0x46 : 0x45;
            av_vbin2_(g, in, VX(0x66, 2, op), ls == 8, in->a, in->b, -1);
            return;
        }
        b32 isimm = c->kind == V_INT || c->kind == V_VEC;
        i64 n = c->kind == V_INT ? (av_issmall_(ct) ? c->imm & ((1 << 8*(i32)m->types[ct].size) - 1)
                                    : ct == AV_I32 ? (i64)(u32)c->imm : c->imm)
              : c->kind == V_VEC ? (i64)av_vlane0_(f, in->b) : 0;
        if (isimm && (n < 0 || n > 255)) n = 255;
        av_rm cm = av_vtmp_(g, 0);
        if (!isimm) {   // the count, zero-extended, in vtmp's first 16 bytes
            av_ldi_(g, RAX, in->b);
            if (av_is64_(ct)) {}
            else if (ct == AV_U8 || ct == AV_I8) av_movx_(a, 0, 1, 0, RAX, av_R_(RAX));
            else if (ct == AV_U16 || ct == AV_I16) av_movx_(a, 0, 2, 0, RAX, av_R_(RAX));
            else av_mov_rr_(a, 4, RAX, RAX);
            av_store_(a, 8, cm, RAX);
            av_movmi_(a, 8, av_rmoff_(cm, 8), 0);
        }
        for (i32 h = 0; h < nh; h++) av_vshift_(g, in, h, l, isimm, n, cm);
        return;
    }
    case VO_CMP: {
        i32 op = (i32)in->imm;
        av_type st = f->vals[in->a].type;
        av_type se = av_vlane_(st);
        if (av_isflt_(se)) {
            static const u8 pred[] = {0, 4, 1, 2, 1, 2, 0, 0, 0, 0, 7, 3};   // eq ne lt le gt ge .. ord uno
            b32 swap = op == AV_GT || op == AV_GE;
            u8 sp = se == AV_F64 ? 0x66 : 0;
            av_vbin2_(g, in, VX(sp, 1, 0xc2), 0, swap ? in->b : in->a, swap ? in->a : in->b, pred[op]);
            return;
        }
        for (i32 h = 0; h < nh; h++) {
            av_vicmp_(g, st, op, in->a, in->b, h, l, XMM13);
            av_vst_(g, in->dst, h, XMM13, l);
        }
        return;
    }
    case VO_SEL:   // (a & m) | (b & ~m)
        for (i32 h = 0; h < nh; h++) {
            u8 lp = l && !(m->cpu & AV_AVX2) ? 0 : 0x66;   // the ps forms in ymm without AVX2
            u8 o1 = lp ? 0xdb : 0x54, o2 = lp ? 0xdf : 0x55, o3 = lp ? 0xeb : 0x56;
            av_vld_(g, XMM15, in->idx, h, l);
            av_vld_(g, XMM14, in->a, h, l);
            av_vic_(g, VX(lp, 1, o1), 0, l, XMM14, XMM14, av_R_(XMM15), -1);
            av_vic_(g, VX(lp, 1, o2), 0, l, XMM15, XMM15, av_vsrc_(g, in->b, h, XMM13, l), -1);
            av_vic_(g, VX(lp, 1, o3), 0, l, XMM15, XMM15, av_R_(XMM14), -1);
            av_vst_(g, in->dst, h, XMM15, l);
        }
        return;
    case VO_BITS:
        av_vmove_(g, in->dst, in->a);
        return;
    case VO_SPLAT:
        av_vscalar_(g, XMM13, in->a);
        av_vbcast_(g, XMM13, ls, l);
        for (i32 h = 0; h < nh; h++) av_vst_(g, in->dst, h, XMM13, l);
        return;
    case VO_SETLANE: {
        i32 off = (i32)in->imm * ls;
        b32 s41 = (m->cpu & AV_SSE41) != 0;
        if (av_vbytes_(t) == 16 && (ls == 2 || (s41 && !flt))) {   // pinsrw, pinsrb/d/q
            i32 d = av_vdst_(g, in->dst, 0, XMM13);
            i32 x = av_vrin_(g, in->a, 0, XMM15, 0);
            av_ldi_(g, RAX, in->b);
            if (ls == 2) av_vic_(g, VX(0x66, 1, 0xc4), 0, 0, d, x, av_R_(RAX), (i32)in->imm);
            else av_vic_(g, VX(0x66, 3, ls == 1 ? 0x20 : 0x22), ls == 8, 0, d, x, av_R_(RAX), (i32)in->imm);
            av_vst_(g, in->dst, 0, d, 0);
            return;
        }
        if (av_vbytes_(t) == 16 && (ls == 8 || (ls == 4 && !in->imm))) {   // movq + movsd/movss or punpcklqdq
            i32 d = av_vdst_(g, in->dst, 0, XMM13);
            i32 x = av_vrin_(g, in->a, 0, XMM15, 0);
            if (flt) av_ldf_(g, XMM14, in->b);
            else {
                av_ldi_(g, RAX, in->b);
                av_movqx_(a, ls == 8, XMM14, av_R_(RAX));
            }
            if (in->imm) av_vic_(g, VX(0x66, 1, 0x6c), 0, 0, d, x, av_R_(XMM14), -1);   // punpcklqdq
            else av_vic_(g, VX(ls == 8 ? 0xf2 : 0xf3, 1, 0x10), 0, 0, d, x, av_R_(XMM14), -1);   // movsd/movss merge
            av_vst_(g, in->dst, 0, d, 0);
            return;
        }
        // through memory: the vector, then the lane over it
        if (!av_vreg_in_(g, in->dst) && g->spill[in->dst]) {
            if (in->dst != in->a) av_vmove_(g, in->dst, in->a);
            av_vlanest_(g, e, av_rmoff_(av_spillrm_(g, in->dst), off), in->b);
            return;
        }
        av_vtotmp_(g, in->a, 0);
        av_vlanest_(g, e, av_vtmp_(g, off), in->b);
        av_vfromtmp_(g, in->dst, 0);
        return;
    }
    case VO_SHUF:
        av_vshuffle_(g, in);
        return;
    case VO_CVT: {
        av_type st = f->vals[in->a].type, se = av_vlane_(st);
        if (!flt && !av_isflt_(se)) {   // the same bits
            av_vmove_(g, in->dst, in->a);
            return;
        }
        i32 ws = av_vregw_(m, st), wd = av_vregw_(m, t);
        if (av_vbytes_(st) == av_vbytes_(t)) {   // i32 <-> f32, lane for lane
            u32 op = e == AV_F32 ? VX(0, 1, 0x5b) : VX(0xf3, 1, 0x5b);   // cvtdq2ps, cvttps2dq
            for (i32 h = 0; h < nh; h++) {
                i32 d = av_vdst_(g, in->dst, 0, XMM13);
                av_vic_(g, op, 0, l, d, 0, av_vsrc_(g, in->a, h, XMM15, l), -1);
                av_vst_(g, in->dst, h, d, l);
            }
            return;
        }
        if (av_vbytes_(t) == 32) {   // 4 lanes to 4 wider ones: f32 -> f64, i32 -> f64
            u32 op = se == AV_F32 ? VX(0, 1, 0x5a) : VX(0xf3, 1, 0xe6);   // cvtps2pd, cvtdq2pd
            i32 x = av_vrin_(g, in->a, 0, XMM15, 0);
            if (wd == 32) {
                i32 d = av_vdst_(g, in->dst, 0, XMM13);
                av_vic_(g, op, 0, 1, d, 0, av_R_(x), -1);
                av_vst_(g, in->dst, 0, d, 1);
                return;
            }
            av_vic_(g, op, 0, 0, XMM13, 0, av_R_(x), -1);
            av_vst_(g, in->dst, 0, XMM13, 0);
            av_vic_(g, VX(0x66, 1, 0x70), 0, 0, XMM14, 0, av_R_(x), 0xee);   // the upper two
            av_vic_(g, op, 0, 0, XMM13, 0, av_R_(XMM14), -1);
            av_vst_(g, in->dst, 1, XMM13, 0);
            return;
        }
        // 4 f64 lanes to 4 narrower: f32 or i32 (truncating)
        u32 op = e == AV_F32 ? VX(0x66, 1, 0x5a) : VX(0x66, 1, 0xe6);   // cvtpd2ps, cvttpd2dq
        i32 d = av_vdst_(g, in->dst, 0, XMM13);
        if (ws == 32) {
            av_vic_(g, op, 0, 1, d, 0, av_vsrc_(g, in->a, 0, XMM15, 1), -1);
        } else {
            av_vic_(g, op, 0, 0, XMM13, 0, av_vsrc_(g, in->a, 0, XMM15, 0), -1);
            av_vic_(g, op, 0, 0, XMM14, 0, av_vsrc_(g, in->a, 1, XMM15, 0), -1);
            av_vic_(g, VX(0x66, 1, 0x6c), 0, 0, d, XMM13, av_R_(XMM14), -1);   // punpcklqdq
        }
        av_vst_(g, in->dst, 0, d, 0);
        return;
    }
    }
}

static void av_genbin_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_type t = in->type;
    if (av_isflt_(t) && in->sub >= B_MIN) {
        b32 dbl = t == AV_F64;
        if (in->sub == B_FMA) {   // AV_FMA: vfmadd231sd acc, a, b (acc = c first)
            i32 xr = av_dreg_(g, in->dst, in->a, XMM15);
            if (g->f->vals[in->b].kind == V_REG && g->reg[in->b] == xr) xr = XMM15;
            av_ldf_(g, xr, in->idx);
            av_rm sa = av_fsrc_(g, in->a, XMM14);
            if (!sa.isreg) { av_movf_(a, dbl, XMM14, sa); sa = av_R_(XMM14); }
            av_rm sb = av_fsrc_(g, in->b, XMM13);
            av_vex_(a, 0x66, 2, dbl, 0, 0xb9, xr, sa.reg, sb, 0);
            av_stfv_(g, in->dst, xr);
            return;
        }
        // a in xmm15, b in xmm14 (or memory)
        av_ldf_(g, XMM15, in->a);
        av_rm sb = av_fsrc_(g, in->b, XMM14);
        if (in->sub == B_COPYSIGN) {   // (a & ~sign) | (b & sign)
            if (!sb.isreg || sb.reg != XMM14) av_movf_(a, dbl, XMM14, sb);
            av_sse_(a, 0x66, 0, 0x0f76, XMM13, av_R_(XMM13));   // all ones
            av_sse_(a, 0x66, 0, dbl ? 0x0f73 : 0x0f72, 6, av_R_(XMM13));   // psllq/pslld: the sign
            av_e1_(a, dbl ? 63 : 31);
            av_sse_(a, 0, 0, 0x0f54, XMM14, av_R_(XMM13));    // andps: b's sign
            av_sse_(a, 0, 0, 0x0f55, XMM13, av_R_(XMM15));    // andnps: a's magnitude
            av_sse_(a, 0, 0, 0x0f56, XMM13, av_R_(XMM14));    // orps
        } else {   // minsd gives b when either is NaN: a where b is
            if (!sb.isreg || sb.reg != XMM14) av_movf_(a, dbl, XMM14, sb);
            av_movaps_(a, XMM13, XMM15);
            av_sse_(a, dbl ? 0xf2 : 0xf3, 0, in->sub == B_MIN ? 0x0f5d : 0x0f5f, XMM13, av_R_(XMM14));
            av_enc_(a, dbl ? 0xf2 : 0xf3, 0, 0, 0x0fc2, XMM14 & 15, av_R_(XMM14 & 15), 1);   // cmpordsd
            av_e1_(a, 7);
            av_sse_(a, 0, 0, 0x0f54, XMM13, av_R_(XMM14));    // andps: the min where b is ordered
            av_sse_(a, 0, 0, 0x0f55, XMM14, av_R_(XMM15));    // andnps: a where not
            av_sse_(a, 0, 0, 0x0f56, XMM13, av_R_(XMM14));    // orps
            // equal (zeros of both signs): min -0, max +0, as libm
            av_ldf_(g, XMM14, in->b);
            av_enc_(a, dbl ? 0xf2 : 0xf3, 0, 0, 0x0fc2, XMM14 & 15, av_R_(XMM15 & 15), 1);
            av_e1_(a, in->sub == B_MIN ? 0 : 4);              // cmpeqsd, cmpneqsd
            if (in->sub == B_MIN) {
                av_sse_(a, 0, 0, 0x0f54, XMM14, av_R_(XMM15));   // andps: a where equal
                av_sse_(a, 0, 0, 0x0f56, XMM13, av_R_(XMM14));   // orps
            } else {
                av_sse_(a, 0, 0, 0x0f56, XMM14, av_R_(XMM15));   // orps: a, or all where unequal
                av_sse_(a, 0, 0, 0x0f54, XMM13, av_R_(XMM14));   // andps
            }
        }
        av_stfv_(g, in->dst, XMM13);
        return;
    }
    if (av_isflt_(t)) {
        b32 dbl = t == AV_F64;
        i32 x = in->a, y = in->b;
        i32 fl = g->foldld ? g->foldld[in - g->f->ins] : 0;
        // commutative, and the result goes where y already is: swap
        if (!fl && (in->sub == B_ADD || in->sub == B_MUL) && in->dst && g->f->vals[in->dst].kind == V_REG
                && g->reg[in->dst] >= XMM0 && g->f->vals[y].kind == V_REG && g->reg[y] == g->reg[in->dst]) {
            x = in->b;
            y = in->a;
        }
        i32 xr = av_dreg_(g, in->dst, y, XMM15);
        av_ldf_(g, xr, x);
        // y a load folded in: its memory as the operand
        av_rm s = fl ? av_maddr_(g, &g->f->ins[fl - 1]) : av_fsrc_(g, y, XMM14);
        static const u32 opc[] = {0x0f58, 0x0f5c, 0x0f59, 0x0f5e};
        av_sse_(a, dbl ? 0xf2 : 0xf3, 0, opc[in->sub], xr, s);
        av_stfv_(g, in->dst, xr);
        return;
    }
    i32 sz = av_is64_(t) ? 8 : 4;
    // three registers, or a register and a constant: lea, no copy first
    if ((in->sub == B_ADD || in->sub == B_SUB) && t != AV_I8 && t != AV_U8 && t != AV_I16 && t != AV_U16
            && in->dst && g->f->vals[in->dst].kind == V_REG && g->reg[in->dst] >= 0 && g->reg[in->dst] < 16) {
        av_value *xa = &g->f->vals[in->a], *yb = &g->f->vals[in->b];
        i32 r = g->reg[in->dst];
        i32 rx = xa->kind == V_REG ? g->reg[in->a] : -1, ry = yb->kind == V_REG ? g->reg[in->b] : -1;
        b32 ok = 0;
        av_rm m = av_M_(0, 0);
        if (rx >= 0 && rx < 16 && rx != r && yb->kind == V_INT) {
            i64 k = in->sub == B_ADD ? yb->imm : -yb->imm;
            if (av_fits32_(k) && (in->sub == B_ADD || yb->imm != INT64_MIN)) { m = av_M_(rx, (i32)k); ok = 1; }
        } else if (in->sub == B_ADD && rx >= 0 && rx < 16 && ry >= 0 && ry < 16 && rx != r && ry != r && ry != RSP) {
            m = av_M_(rx, 0);
            m.index = (i8)ry;
            m.scale = 1;
            ok = 1;
        }
        if (ok) {
            av_enc_(a, 0, sz == 8, 0, 0x8d, r, m, 0);
            return;
        }
    }
    switch (in->sub) {
    case B_ADD: case B_SUB: case B_AND: case B_OR: case B_XOR: case B_MUL: {
        i32 x = in->a, y = in->b;
        // commutative, and the result goes where y already is: swap
        if (in->sub != B_SUB && in->dst && g->f->vals[in->dst].kind == V_REG
                && g->reg[in->dst] >= 0 && g->f->vals[y].kind == V_REG
                && g->reg[y] == g->reg[in->dst]) {
            x = in->b;
            y = in->a;
        }
        av_value *yv = &g->f->vals[y];
        if (in->sub == B_MUL && yv->kind == V_INT && av_fits32_(yv->imm)) {
            i32 r = av_dreg_(g, in->dst, 0, RAX);
            av_src s = av_isrc_(g, x, RCX, 0);
            av_enc_(a, 0, sz == 8, 0, av_fits8_(yv->imm) ? 0x6b : 0x69, r, s.x,
                    av_fits8_(yv->imm) ? 1 : 4);   // imul r, r/m, imm
            if (av_fits8_(yv->imm)) av_e1_(a, yv->imm);
            else av_e4_(a, yv->imm);
            av_canonr_(g, r, t);
            av_sti_(g, in->dst, r);
            break;
        }
        i32 fl = g->foldld ? g->foldld[in - g->f->ins] : 0;
        if (fl) {   // y is a load folded in: its memory first (it may use the result's register)
            av_rm mx = av_maddr_(g, &g->f->ins[fl - 1]);
            i32 r = av_dreg_(g, in->dst, 0, RAX);
            if (r == mx.base || r == mx.index) r = RAX;
            av_ldi_(g, r, x);
            if (in->sub == B_MUL) av_imul_(a, sz, r, mx);
            else {
                static const i32 aop[] = {0, 5, 0, 0, 0, 0, 0, 4, 1, 6};
                av_alu_(a, aop[in->sub], sz, r, mx);
            }
            av_sti_(g, in->dst, r);
            break;
        }
        i32 r = av_dreg_(g, in->dst, y, RAX);
        av_ldi_(g, r, x);
        if (in->sub == B_MUL) {
            av_src s = av_isrc_(g, y, RCX, 0);
            av_imul_(a, sz, r, s.x);
        } else {
            static const i32 aop[] = {0, 5, 0, 0, 0, 0, 0, 4, 1, 6};
            av_src s = av_isrc_(g, y, RCX, 1);
            if (s.isimm) av_alui_(a, aop[in->sub], sz, av_R_(r), s.imm);
            else av_alu_(a, aop[in->sub], sz, r, s.x);
        }
        // and, or, xor of values already in canonical form stay in it
        if (in->sub != B_AND && in->sub != B_OR && in->sub != B_XOR) av_canonr_(g, r, t);
        av_sti_(g, in->dst, r);
    } break;
    case B_DIV: case B_UDIV: case B_REM: case B_UREM: {
        if (g->f->vals[in->b].kind == V_INT && !(av_optbits_ & 65536) && av_gendivk_(g, in)) break;
        b32 sign = in->sub == B_DIV || in->sub == B_REM;
        av_ldi_(g, RAX, in->a);
        av_src s = av_isrc_(g, in->b, RCX, 0);
        if (sign) {
            if (sz == 8) av_e1_(a, 0x48);
            av_e1_(a, 0x99);   // cdq / cqo
        } else {
            av_alu_(a, 6, 4, RDX, av_R_(RDX));
        }
        av_f7_(a, sign ? 7 : 6, sz, s.x);
        i32 r = in->sub == B_DIV || in->sub == B_UDIV ? RAX : RDX;
        av_canonr_(g, r, t);
        av_sti_(g, in->dst, r);
    } break;
    case B_UMULH: {
        av_ldi_(g, RAX, in->a);
        av_src s = av_isrc_(g, in->b, RCX, 0);
        av_f7_(a, 4, 8, s.x);   // mul: rdx:rax = rax * src
        av_sti_(g, in->dst, RDX);
    } break;
    case B_SHL: case B_SHR: case B_USHR: {
        i32 r = av_dreg_(g, in->dst, in->b, RAX);
        i32 op = in->sub == B_SHL ? 4 : in->sub == B_SHR ? 7 : 5;
        av_value *cb = &g->f->vals[in->b];
        if (cb->kind == V_INT) {
            av_ldi_(g, r, in->a);
            av_shi_(a, op, sz, av_R_(r), (i32)(cb->imm & (sz == 8 ? 63 : 31)));
        } else {
            av_ldi_(g, RCX, in->b);
            av_ldi_(g, r, in->a);
            av_shcl_(a, op, sz, av_R_(r));
        }
        av_canonr_(g, r, t);
        av_sti_(g, in->dst, r);
    } break;
    }
}

static void av_genun_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_type t = in->type;
    if (av_isflt_(t)) {
        b32 dbl = t == AV_F64;
        i32 xr = av_dreg_(g, in->dst, 0, XMM15);
        switch (in->sub) {
        case U_SQRT: {
            av_rm s = av_fsrc_(g, in->a, XMM14);
            if (!s.isreg || s.reg != xr) av_sse_(a, 0, 0, 0x0f57, xr, av_R_(xr));   // no false dependence
            av_sse_(a, dbl ? 0xf2 : 0xf3, 0, 0x0f51, xr, s);   // sqrtsd
        } break;
        case U_FABS:
            av_ldf_(g, xr, in->a);
            av_sse_(a, 0x66, 0, 0x0f76, XMM14, av_R_(XMM14));   // pcmpeqd: all ones
            av_sse_(a, 0x66, 0, dbl ? 0x0f73 : 0x0f72, 2, av_R_(XMM14));   // psrlq/psrld 1
            av_e1_(a, 1);
            av_sse_(a, 0, 0, 0x0f54, xr, av_R_(XMM14));   // andps
            break;
        case U_FLOOR: case U_CEIL: case U_TRUNC: case U_RINT: case U_ROUND: {   // SSE4.1
            av_rm s = av_fsrc_(g, in->a, XMM14);
            if (in->sub == U_ROUND) {   // trunc(a + copysign(0.4999..., a))
                if (!s.isreg) { av_movf_(a, dbl, XMM14, s); s = av_R_(XMM14); }
                av_movqr_(a, dbl, av_R_(RAX), s.reg);
                av_movi_(a, 8, RCX, dbl ? 0x3fdfffffffffffffll : 0x3effffff);   // just below 0.5
                av_enc_(a, 0, dbl, 0, 0xc1, 5, av_R_(RAX), 1);   // shr: the sign
                av_e1_(a, dbl ? 63 : 31);
                av_enc_(a, 0, dbl, 0, 0xc1, 4, av_R_(RAX), 1);   // shl
                av_e1_(a, dbl ? 63 : 31);
                av_alu_(a, 1, dbl ? 8 : 4, RCX, av_R_(RAX));     // or
                av_movqx_(a, dbl, XMM15 == xr ? XMM14 : XMM15, av_R_(RCX));
                i32 k = XMM15 == xr ? XMM14 : XMM15;
                av_sse_(a, dbl ? 0xf2 : 0xf3, 0, 0x0f58, k, s);   // addsd
                s = av_R_(k);
            }
            static const u8 mode[] = {9, 10, 11, 11, 4};   // floor ceil trunc (round) rint; 8: no inexact
            av_enc_(a, 0x66, 0, 0, dbl ? 0x0f3a0b : 0x0f3a0a, xr & 15, s, 1);   // roundsd
            av_e1_(a, mode[in->sub - U_FLOOR]);
        } break;
        default:   // neg
            av_ldf_(g, xr, in->a);
            av_movi_(a, 8, RAX, dbl ? (i64)((u64)1 << 63) : 0x80000000);
            av_movqx_(a, 1, XMM14, av_R_(RAX));
            av_sse_(a, 0, 0, 0x0f57, xr, av_R_(XMM14));   // xorps
        }
        av_stfv_(g, in->dst, xr);
        return;
    }
    if (in->sub == U_POPCNT) {   // AV_POPCNT (lowered without it)
        i32 r = av_dreg_(g, in->dst, 0, RAX);
        av_src s = av_isrc_(g, in->a, RCX, 0);
        av_enc_(a, 0xf3, av_is64_(t), 0, 0x0fb8, r, s.x, 0);
        av_sti_(g, in->dst, r);
        return;
    }
    i32 sz = av_is64_(t) ? 8 : 4;
    i32 r = av_dreg_(g, in->dst, 0, RAX);
    if (in->sub == U_CTZ || in->sub == U_CLZ) {
        // tzcnt (bsf where there is none), bsr: both keep r for a zero source
        av_src s = av_isrc_(g, in->a, RCX, 0);
        if (g->m->cpu & AV_LZCNT) {   // tzcnt, lzcnt: the width for 0
            av_enc_(a, 0xf3, sz == 8, 0, in->sub == U_CTZ ? 0x0fbc : 0x0fbd, r, s.x, 0);
            av_sti_(g, in->dst, r);
            return;
        }
        if (s.x.isreg && s.x.reg == r) r = RAX;
        av_movi_(a, in->sub == U_CTZ ? 4 : sz, r, in->sub == U_CTZ ? sz * 8 : -1);
        if (in->sub == U_CTZ) av_enc_(a, 0xf3, sz == 8, 0, 0x0fbc, r, s.x, 0);
        else {
            av_enc_(a, 0, sz == 8, 0, 0x0fbd, r, s.x, 0);
            av_f7_(a, 3, sz, av_R_(r));   // neg: bits-1 - index
            av_alui_(a, 0, sz, av_R_(r), sz * 8 - 1);
        }
        av_sti_(g, in->dst, r);
        return;
    }
    av_ldi_(g, r, in->a);
    if (in->sub == U_BSWAP) {
        av_e1_(a, (sz == 8 ? 0x48 : 0x40) | (r >= 8));
        av_e1_(a, 0x0f);
        av_e1_(a, 0xc8 + (r & 7));
    } else {
        av_f7_(a, in->sub == U_NEG ? 3 : 2, sz, av_R_(r));
        av_canonr_(g, r, t);
    }
    av_sti_(g, in->dst, r);
}

// dst = idx ? a : b: b, then a 64-bit cmov (a 32-bit one would clear the
// upper half of a sign-extended small value even when it does not move)
static void av_genselect_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_fn *f = g->f;
    // the flags: the compare just made them, or a test of the condition
    i32 cc;
    if (g->fusedsel) {
        g->fusedsel = 0;
        i32 op = g->fop;
        cc = !g->ffloat ? av_icc_(op) : op == AV_LT || op == AV_GT ? CC_A
           : op == AV_LE || op == AV_GE ? CC_AE : op == AV_ORD ? CC_NP : CC_P;
    } else {
        av_src sc = av_isrc_(g, in->idx, RCX, 0);
        av_alui_(a, 7, av_is64_(f->vals[in->idx].type) ? 8 : 4, sc.x, 0);
        cc = CC_NE;
    }
    // then moves, which keep them, and a cmov: 64 bits (a 32-bit one would
    // clear the upper half of a sign-extended small value even when it
    // does not move); the result's register may already hold an operand
    i32 r = in->dst && f->vals[in->dst].kind == V_REG && g->reg[in->dst] >= 0 && g->reg[in->dst] < XMM0
          ? g->reg[in->dst] : RAX;
    i32 ra = f->vals[in->a].kind == V_REG ? g->reg[in->a] : -1;
    i32 rb = f->vals[in->b].kind == V_REG ? g->reg[in->b] : -1;
    i32 x = in->a;
    if (r == rb) {
        // b is there
    } else if (r == ra) {
        cc = av_ccinv_(cc);
        x = in->b;
    } else {
        av_ldi_(g, r, in->b);
    }
    av_src sx = av_isrc_(g, x, RCX, 0);
    av_enc_(a, 0, 1, 0, 0x0f40 + (u32)cc, r, sx.x, 0);   // cmovcc
    av_sti_(g, in->dst, r);
}

static void av_gencast_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_type from = g->f->vals[in->a].type, to = in->type;
    b32 uns = in->sub == K_UNSIGNED;
    if (in->sub == K_BITS || (av_isint_(from) && av_isint_(to) && av_is64_(from) && av_is64_(to))
            || from == to) {
        if (av_isflt_(to)) {
            i32 xr = av_dreg_(g, in->dst, 0, XMM15);
            if (av_isflt_(from)) av_ldf_(g, xr, in->a);
            else {
                av_ldi_(g, RAX, in->a);
                av_movqx_(a, to == AV_F64, xr, av_R_(RAX));
            }
            av_stfv_(g, in->dst, xr);
        } else {
            i32 r = av_dreg_(g, in->dst, 0, RAX);
            if (av_isflt_(from)) {
                i32 xr;
                if (g->f->vals[in->a].kind == V_REG && g->reg[in->a] >= XMM0) xr = g->reg[in->a];
                else {
                    av_ldf_(g, XMM15, in->a);
                    xr = XMM15;
                }
                av_movqr_(a, from == AV_F64, av_R_(r), xr);
            } else {
                av_ldi_(g, r, in->a);
            }
            av_canonr_(g, r, to);
            av_sti_(g, in->dst, r);
        }
        return;
    }
    if (av_isint_(from) && av_isint_(to)) {
        i32 r = av_dreg_(g, in->dst, 0, RAX);
        if (av_is64_(to)) {   // straight from where the value is
            av_src sx = av_isrc_(g, in->a, r, 0);
            if (uns) {
                if (sx.x.isreg) {
                    av_mov_rr_(a, 4, r, sx.x.reg);   // zero-extends
                } else {
                    av_load_(a, 4, r, sx.x);
                }
            } else {
                av_movsxd_(a, r, sx.x);
            }
        } else {
            av_ldi_(g, r, in->a);
            av_canonr_(g, r, to);
        }
        av_sti_(g, in->dst, r);
        return;
    }
    if (av_isint_(from) && av_isflt_(to)) {
        u8 pfx = to == AV_F64 ? 0xf2 : 0xf3;
        i32 xr = av_dreg_(g, in->dst, 0, XMM15);
        av_ldi_(g, RAX, in->a);
        av_sse_(a, 0, 0, 0x0f57, xr, av_R_(xr));   // break the dependency
        if (!av_is64_(from)) {
            if (uns) av_mov_rr_(a, 4, RAX, RAX);
            else av_movsxd_(a, RAX, av_R_(RAX));
            av_sse_(a, pfx, 1, 0x0f2a, xr, av_R_(RAX));
        } else if (!uns) {
            av_sse_(a, pfx, 1, 0x0f2a, xr, av_R_(RAX));
        } else {
            av_test_(a, 8, av_R_(RAX), RAX);
            iz neg = av_jcc32_(a, CC_S);
            av_sse_(a, pfx, 1, 0x0f2a, xr, av_R_(RAX));
            iz done = av_jmp32_(a);
            av_patch32_(a, neg, a->b->len);
            av_mov_rr_(a, 8, RCX, RAX);
            av_shi_(a, 5, 8, av_R_(RCX), 1);
            av_alui_(a, 4, 4, av_R_(RAX), 1);
            av_alu_(a, 1, 8, RCX, av_R_(RAX));
            av_sse_(a, pfx, 1, 0x0f2a, xr, av_R_(RCX));
            av_sse_(a, pfx, 0, 0x0f58, xr, av_R_(xr));
            av_patch32_(a, done, a->b->len);
        }
        av_stfv_(g, in->dst, xr);
        return;
    }
    if (av_isflt_(from) && av_isint_(to)) {
        u8 pfx = from == AV_F64 ? 0xf2 : 0xf3;
        i32 xr;
        if (g->f->vals[in->a].kind == V_REG && g->reg[in->a] >= XMM0) xr = g->reg[in->a];
        else {
            av_ldf_(g, XMM15, in->a);
            xr = XMM15;
        }
        i32 r = av_dreg_(g, in->dst, 0, RAX);
        if (av_is64_(to) && uns) {
            // values from 2^63 up: subtract 2^63, convert, flip the top bit
            av_movi_(a, 8, RCX, from == AV_F64 ? 0x43e0000000000000 : 0x5f000000);
            av_movqx_(a, 1, XMM14, av_R_(RCX));
            av_sse_(a, from == AV_F64 ? 0x66 : 0, 0, 0x0f2e, xr, av_R_(XMM14));
            iz big = av_jcc32_(a, CC_AE);
            av_sse_(a, pfx, 1, 0x0f2c, r, av_R_(xr));
            iz done = av_jmp32_(a);
            av_patch32_(a, big, a->b->len);
            av_movaps_(a, XMM15, xr);
            av_sse_(a, pfx, 0, 0x0f5c, XMM15, av_R_(XMM14));   // subtract 2^63
            av_sse_(a, pfx, 1, 0x0f2c, r, av_R_(XMM15));
            av_movi_(a, 8, RCX, (i64)((u64)1 << 63));
            av_alu_(a, 6, 8, r, av_R_(RCX));
            av_patch32_(a, done, a->b->len);
        } else {
            b32 w = av_is64_(to) || uns;
            av_sse_(a, pfx, w, 0x0f2c, r, av_R_(xr));
            av_canonr_(g, r, to);
        }
        av_sti_(g, in->dst, r);
        return;
    }
    // float to float
    i32 xr = av_dreg_(g, in->dst, 0, XMM15);
    av_rm s = av_fsrc_(g, in->a, XMM14);
    av_sse_(a, from == AV_F64 ? 0xf2 : 0xf3, 0, 0x0f5a, xr, s);
    av_stfv_(g, in->dst, xr);
}

// The address of a scalar load or store: a + idx << scale + imm, with
// rdx and rcx for whatever is not in a register.
// The memory operand of a load or store: needs at most RCX (and RAX for a
// moment), so callers work it out before they put anything in RAX.
static av_rm av_maddr_(av_cg *g, av_ins *in)
{
    if (!in->idx) return av_addr_(g, in->a, RCX, in->imm);
    av_fn *f = g->f;
    i32 b = f->vals[in->a].kind == V_REG && g->reg[in->a] >= 0 ? g->reg[in->a] : -1;
    i32 x = f->vals[in->idx].kind == V_REG && g->reg[in->idx] >= 0 ? g->reg[in->idx] : -1;
    if (b < 0) {
        av_ldi_(g, RCX, in->a);
        b = RCX;
    }
    if (x < 0 && b == RCX) {   // both in rcx: the sum there
        av_ldi_(g, RAX, in->idx);
        av_rm s = av_M_(RCX, 0);
        s.index = RAX;
        s.scale = (u8)(1 << in->scale);
        av_lea_(&g->a, RCX, s);
        return av_M_(RCX, (i32)in->imm);
    }
    if (x < 0) {
        av_ldi_(g, RCX, in->idx);
        x = RCX;
    }
    av_rm r = av_M_(b, (i32)in->imm);
    r.index = (i8)x;
    r.scale = (u8)(1 << in->scale);
    return r;
}

static void av_genload_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_type t = in->type;
    if (av_isvec_(t)) {
        av_vload_(g, in);
        return;
    }
    if (av_isagg_(t)) {
        av_rm src = av_addr_(g, in->a, RDX, 0);
        av_memcpy_(g, av_slotrm_(g, in->dst, 0), src, av_ti_(g->m, t)->size);
        return;
    }
    av_rm x = av_maddr_(g, in);
    if (av_isflt_(t)) {
        i32 xr = av_dreg_(g, in->dst, 0, XMM15);
        av_movf_(a, t == AV_F64, xr, x);
        av_stfv_(g, in->dst, xr);
        return;
    }
    i32 r = av_dreg_(g, in->dst, 0, RAX);
    switch (t) {
    case AV_I8:  av_movx_(a, 1, 1, 0, r, x); break;
    case AV_U8:  av_movx_(a, 0, 1, 0, r, x); break;
    case AV_I16: av_movx_(a, 1, 2, 0, r, x); break;
    case AV_U16: av_movx_(a, 0, 2, 0, r, x); break;
    case AV_I32: av_load_(a, 4, r, x); break;
    default:     av_load_(a, 8, r, x); break;
    }
    av_sti_(g, in->dst, r);
}

static void av_genstore_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_type t = in->type;
    if (av_isvec_(t)) {
        av_vstore_(g, in);
        return;
    }
    if (av_isagg_(t)) {
        av_rm x = av_addr_(g, in->a, RDX, 0);
        av_memcpy_(g, x, av_addr_(g, in->b, RCX, 0), av_ti_(g->m, t)->size);
        return;
    }
    av_rm x = av_maddr_(g, in);
    if (av_isflt_(t)) {
        av_value *v = &g->f->vals[in->b];
        i32 xr;
        if (v->kind == V_REG && g->reg[in->b] >= XMM0) xr = g->reg[in->b];
        else {
            av_ldf_(g, XMM15, in->b);
            xr = XMM15;
        }
        av_stf_(a, t == AV_F64, x, xr);
        return;
    }
    i32 sz = (i32)av_ti_(g->m, t)->size;
    av_src s = av_isrc_(g, in->b, RAX, 1);
    if (s.isimm) {
        av_movmi_(a, sz, x, s.imm);
    } else if (s.x.isreg) {
        av_store_(a, sz, x, s.x.reg);
    } else {
        av_load_(a, 8, RAX, s.x);
        av_store_(a, sz, x, RAX);
    }
}

// va_arg of an aggregate: from the register save area if all its
// eightbytes still fit there, else from the overflow area
static void av_genvaargagg_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_type t = in->type;
    av_tinfo *ti = av_ti_(g->m, t);
    i64 size8 = (ti->size + 7) & -8;
    av_abi ab = av_classify_(g->m, t);
    av_rm d = av_slotrm_(g, in->dst, 0);
    av_ldi_(g, RDX, in->a);
    iz tomem = -1, tomem2 = -1, done = -1;
    if (!ab.mem && ab.n) {
        i32 ni = 0, ns = 0;
        for (i32 k = 0; k < ab.n; k++) ab.cls[k] == CL_INT ? ni++ : ns++;
        if (ni) {
            av_load_(a, 4, RAX, av_M_(RDX, 0));
            av_alui_(a, 7, 4, av_R_(RAX), 48 - 8*ni);
            tomem = av_jcc32_(a, CC_A);
        }
        if (ns) {
            av_load_(a, 4, RAX, av_M_(RDX, 4));
            av_alui_(a, 7, 4, av_R_(RAX), 176 - 16*ns);
            tomem2 = av_jcc32_(a, CC_A);
        }
        for (i32 k = 0; k < ab.n; k++) {
            i32 field = ab.cls[k] == CL_INT ? 0 : 4;
            av_load_(a, 4, RAX, av_M_(RDX, field));
            av_alu_(a, 0, 8, RAX, av_M_(RDX, 16));
            av_load_(a, 8, RAX, av_M_(RAX, 0));
            av_store_(a, 8, av_rmoff_(d, 8*k), RAX);
            av_alui_(a, 0, 4, av_M_(RDX, field), ab.cls[k] == CL_INT ? 8 : 16);
        }
        done = av_jmp32_(a);
    }
    if (tomem >= 0) av_patch32_(a, tomem, a->b->len);
    if (tomem2 >= 0) av_patch32_(a, tomem2, a->b->len);
    av_load_(a, 8, RCX, av_M_(RDX, 8));
    if (ti->align > 8) {
        av_alui_(a, 0, 8, av_R_(RCX), 15);
        av_alui_(a, 4, 8, av_R_(RCX), -16);
    }
    av_lea_(a, RAX, av_M_(RCX, (i32)size8));
    av_store_(a, 8, av_M_(RDX, 8), RAX);
    av_memcpy_(g, d, av_M_(RCX, 0), ti->size);
    if (done >= 0) av_patch32_(a, done, a->b->len);
}

// Win64: the next 8-byte slot (a value, or a pointer to it)
static void av_wgenvaarg_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_type t = in->type;
    av_ldi_(g, RDX, in->a);
    av_load_(a, 8, RCX, av_M_(RDX, 0));
    av_alui_(a, 0, 8, av_M_(RDX, 0), 8);
    i32 how = av_wabi_(g->m, t, 0);
    if (how == WA_REF) av_load_(a, 8, RCX, av_M_(RCX, 0));
    av_rm x = av_M_(RCX, 0);
    if (t == AV_F80) {
        av_x87op_(g, 0xdb, 5, x);
        av_x87st_(g, in->dst);
    } else if (av_isagg_(t)) {
        av_memcpy_(g, av_slotrm_(g, in->dst, 0), x, av_ti_(g->m, t)->size);
    } else if (av_isflt_(t)) {
        i32 xr = av_dreg_(g, in->dst, 0, XMM15);
        av_movf_(a, t == AV_F64, xr, x);
        av_stfv_(g, in->dst, xr);
    } else {
        i32 r = av_dreg_(g, in->dst, 0, RAX);
        switch (t) {
        case AV_I8:  av_movx_(a, 1, 1, 0, r, x); break;
        case AV_U8:  av_movx_(a, 0, 1, 0, r, x); break;
        case AV_I16: av_movx_(a, 1, 2, 0, r, x); break;
        case AV_U16: av_movx_(a, 0, 2, 0, r, x); break;
        case AV_I32: av_load_(a, 4, r, x); break;
        default:     av_load_(a, 8, r, x); break;
        }
        av_sti_(g, in->dst, r);
    }
}

static void av_genvaarg_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_type t = in->type;
    if (av_win_(g->m)) {
        av_wgenvaarg_(g, in);
        return;
    }
    if (av_isagg_(t)) {
        av_genvaargagg_(g, in);
        return;
    }
    if (t == AV_F80) {   // always in the overflow area, 16-aligned
        av_ldi_(g, RDX, in->a);
        av_load_(a, 8, RCX, av_M_(RDX, 8));
        av_alui_(a, 0, 8, av_R_(RCX), 15);
        av_alui_(a, 4, 8, av_R_(RCX), -16);
        av_lea_(a, RAX, av_M_(RCX, 16));
        av_store_(a, 8, av_M_(RDX, 8), RAX);
        av_x87op_(g, 0xdb, 5, av_M_(RCX, 0));
        av_x87st_(g, in->dst);
        return;
    }
    b32 flt = av_isflt_(t);
    av_ldi_(g, RDX, in->a);
    av_load_(a, 4, RAX, av_M_(RDX, flt ? 4 : 0));
    av_alui_(a, 7, 4, av_R_(RAX), flt ? 176 : 48);
    iz mem = av_jcc32_(a, CC_AE);
    av_lea_(a, RCX, av_M_(RAX, flt ? 16 : 8));
    av_store_(a, 4, av_M_(RDX, flt ? 4 : 0), RCX);
    av_alu_(a, 0, 8, RAX, av_M_(RDX, 16));
    iz done = av_jmp32_(a);
    av_patch32_(a, mem, a->b->len);
    av_load_(a, 8, RAX, av_M_(RDX, 8));
    av_lea_(a, RCX, av_M_(RAX, 8));
    av_store_(a, 8, av_M_(RDX, 8), RCX);
    av_patch32_(a, done, a->b->len);
    av_rm x = av_M_(RAX, 0);
    if (flt) {
        i32 xr = av_dreg_(g, in->dst, 0, XMM15);
        av_movf_(a, t == AV_F64, xr, x);
        av_stfv_(g, in->dst, xr);
        return;
    }
    i32 r = av_dreg_(g, in->dst, 0, RAX);
    switch (t) {
    case AV_I8:  av_movx_(a, 1, 1, 0, r, x); break;
    case AV_U8:  av_movx_(a, 0, 1, 0, r, x); break;
    case AV_I16: av_movx_(a, 1, 2, 0, r, x); break;
    case AV_U16: av_movx_(a, 0, 2, 0, r, x); break;
    case AV_I32: av_load_(a, 4, r, x); break;
    default:     av_load_(a, 8, r, x); break;
    }
    av_sti_(g, in->dst, r);
}

typedef struct {
    i32 val;
    i32 part;     // eightbyte of an aggregate, -1 for a scalar
    i32 reg;      // destination register, -1 for stack
    i64 off;      // stack offset, or staging offset
    b32 staged;
    b32 wide;     // 16 bytes in one xmm
} av_piece;

static void av_gencall0_(av_cg *g, av_ins *in, i32 at);
static void av_epilogue_(av_cg *g);

// a call, with the values in caller-saved registers that live across it
// saved before and loaded again after
static void av_gencall_(av_cg *g, av_ins *in, i32 at)
{
    i32 k = -1;
    if (g->xcs) {
        i32 lo = 0, hi = g->ncalls, pos = 2*at + 2;
        while (lo < hi) {
            i32 mid = (lo + hi) / 2;
            if (g->calls[mid] < pos) lo = mid + 1;
            else hi = mid;
        }
        if (lo < g->ncalls && g->calls[lo] == pos) k = lo;
    }
    if (k >= 0) {
        for (i32 j = g->xcs[k]; j < g->xcs[k + 1]; j++) {
            i32 v = g->xcv[j], r = g->reg[v];
            if (r >= XMM0) av_stf_(&g->a, 1, av_fb_(g, g->xslot[v]), r);
            else av_store_(&g->a, 8, av_fb_(g, g->xslot[v]), r);
        }
    }
    av_gencall0_(g, in, at);
    if (k >= 0) {
        for (i32 j = g->xcs[k]; j < g->xcs[k + 1]; j++) {
            i32 v = g->xcv[j], r = g->reg[v];
            if (r >= XMM0) av_movf_(&g->a, 1, r, av_fb_(g, g->xslot[v]));
            else av_load_(&g->a, 8, r, av_fb_(g, g->xslot[v]));
        }
    }
}

// Registers ms[k] to md[k] all at once (a cycle is broken through rax
// or xmm15)
static void av_vmovrr_(av_cg *g, i32 d, i32 s, b32 l);

// a parallel move between registers (yl: xmm ones as ymm, 256 bits)
static void av_parmove_(av_cg *g, i32 *md, i32 *ms, i32 nm, b32 yl)
{
    av_asm *a = &g->a;
    while (nm) {
        i32 pick = -1;
        for (i32 i = 0; i < nm && pick < 0; i++) {
            b32 busy = 0;
            for (i32 j = 0; j < nm; j++) busy |= j != i && ms[j] == md[i];
            if (!busy) pick = i;
        }
        if (pick < 0) {   // a cycle: free md[0] by saving it
            i32 d = md[0], tmp = d >= XMM0 ? XMM15 : RAX;
            if (d >= XMM0) av_vmovrr_(g, tmp, d, yl);
            else av_mov_rr_(a, 8, tmp, d);
            for (i32 j = 0; j < nm; j++) if (ms[j] == d) ms[j] = tmp;
            continue;
        }
        if (md[pick] >= XMM0) av_vmovrr_(g, md[pick], ms[pick], yl);
        else av_mov_rr_(a, 8, md[pick], ms[pick]);
        md[pick] = md[nm - 1];
        ms[pick] = ms[--nm];
    }
}

// Touch each page of the size bytes below rsp, from the top (Windows
// grows the stack one guard page at a time); rax and r11 are free
static void av_wprobe_(av_asm *a, i64 size)
{
    if (size < 4096) return;
    av_mov_rr_(a, 8, RAX, RSP);
    av_lea_(a, R11, av_M_(RSP, (i32)-size));
    iz top = a->b->len;
    av_alui_(a, 5, 8, av_R_(RAX), 4096);
    av_test_(a, 4, av_M_(RAX, 0), RAX);
    av_alu_(a, 7, 8, RAX, av_R_(R11));
    av_patch32_(a, av_jcc32_(a, CC_A), top);
}

// A Win64 call (see av_wabi_): stack slots and copies of what goes by
// reference first, then the registers (moves between them at once)
static void av_wgencall_(av_cg *g, av_ins *in, i32 at)
{
    av_fn *f = g->f;
    av_asm *a = &g->a;
    av_module *m = g->m;
    i32 n = (i32)in->imm;
    i32 rk = av_wabi_(m, in->type, 1);
    b32 retmem = rk == WA_REF;
    av_value *cv = &f->vals[in->a];
    b32 knownfixed = cv->kind == V_SYM && m->syms[cv->ref].kind == SK_FUNC && m->syms[cv->ref].fn
                     && !m->syms[cv->ref].fn->variadic;
    // the area: shadow space, stack slots (8*k for argument k >= 4), copies
    i32 nk = n + retmem;
    i64 stk = 8*(nk > 4 ? nk : 4), retbuf = -1;
    i64 *copy = NEW(m, n + 1, i64);
    for (i32 i = 0; i < n; i++) {
        av_type t = f->vals[f->pool[in->b + i]].type;
        copy[i] = -1;
        if (av_wabi_(m, t, 0) != WA_REF) continue;
        stk = (stk + 15) & -16;
        copy[i] = stk;
        stk += av_ti_(m, t)->size;
    }
    if (retmem && in->type == AV_F80) {   // a long double comes back here
        retbuf = (stk + 15) & -16;
        stk = retbuf + 16;
    }
    i64 total = (stk + 15) & -16;
    if (total > 0x7fff0000) {
        av_cgerr_(g, at, "call arguments too large");
        return;
    }
    av_wprobe_(a, total);
    av_alui_(a, 5, 8, av_R_(RSP), total);
    for (i32 i = 0; i < n; i++) {
        i32 v = (i32)f->pool[in->b + i], k = i + retmem;
        av_type t = f->vals[v].type;
        i32 how = av_wabi_(m, t, 0);
        av_rm d = av_M_(RSP, 8*k);
        if (how == WA_REF) {
            av_rm c = av_M_(RSP, (i32)copy[i]);
            if (t == AV_F80) {
                av_x87ld_(g, v);
                av_x87op_(g, 0xdb, 7, c);   // fstp tbyte
            } else {
                av_memcpy_(g, c, av_addr_(g, v, RDX, 0), av_ti_(m, t)->size);
            }
            if (k >= 4) {
                av_lea_(a, RAX, c);
                av_store_(a, 8, d, RAX);
            }
        } else if (k < 4) {
        } else if (av_isagg_(t)) {
            av_memcpy_(g, d, av_addr_(g, v, RDX, 0), av_ti_(m, t)->size);
        } else if (av_isflt_(t)) {
            i32 xr = XMM15;
            if (f->vals[v].kind == V_REG && g->reg[v] >= XMM0) xr = g->reg[v];
            else av_ldf_(g, XMM15, v);
            av_stf_(a, 1, d, xr);
        } else {
            av_src sv = av_isrc_(g, v, RAX, 1);
            if (sv.isimm) av_movmi_(a, 8, d, sv.imm);
            else if (sv.x.isreg) av_store_(a, 8, d, sv.x.reg);
            else {
                av_load_(a, 8, RAX, sv.x);
                av_store_(a, 8, d, RAX);
            }
        }
    }
    b32 direct = cv->kind == V_SYM && !(m->syms[cv->ref].flags & AV_TLS) && av_fits32_(cv->imm);
    if (!direct) av_ldi_(g, R11, in->a);
    // scalars in registers move at once; the rest read no registers
    i32 md[8], ms[8], nm = 0;
    u8 *staged = NEW(m, n + 1, u8);
    b32 chainreg = 0;
    if (in->idx) {   // the static chain goes in r10
        if (f->vals[in->idx].kind == V_REG && g->reg[in->idx] >= 0) {
            if (g->reg[in->idx] != R10) {
                md[nm] = R10;
                ms[nm++] = g->reg[in->idx];
            }
        } else {
            chainreg = 1;
        }
    }
    for (i32 i = 0; i < n && i + retmem < 4; i++) {
        i32 v = (i32)f->pool[in->b + i], k = i + retmem;
        av_type t = f->vals[v].type;
        if (av_isagg_(t) || t == AV_F80 || f->vals[v].kind != V_REG || g->reg[v] < 0) continue;
        i32 r = av_isflt_(t) ? XMM0 + k : av_wgpargs_[k];
        staged[i] = 1;
        if (g->reg[v] == r) continue;
        md[nm] = r;
        ms[nm++] = g->reg[v];
    }
    av_parmove_(g, md, ms, nm, 0);
    if (chainreg) av_ldi_(g, R10, in->idx);
    for (i32 i = 0; i < n && i + retmem < 4; i++) {
        i32 v = (i32)f->pool[in->b + i], k = i + retmem;
        av_type t = f->vals[v].type;
        i32 how = av_wabi_(m, t, 0);
        if (how == WA_REF) av_lea_(a, av_wgpargs_[k], av_M_(RSP, (i32)copy[i]));
        else if (staged[i]) {
        } else if (av_isagg_(t)) {
            i64 size = av_ti_(m, t)->size;
            if (size) av_ldsmall_(a, av_wgpargs_[k], av_addr_(g, v, RAX, 0), size);
        } else if (how == WA_FLT) {
            av_ldf_(g, XMM0 + k, v);
        } else {
            av_ldi_(g, av_wgpargs_[k], v);
        }
        if (how == WA_FLT && !knownfixed) av_movqr_(a, 1, av_R_(av_wgpargs_[k]), XMM0 + k);   // for varargs
    }
    if (retmem) av_lea_(a, RCX, retbuf >= 0 ? av_M_(RSP, (i32)retbuf) : av_slotrm_(g, in->dst, 0));
    if (direct) {
        av_e1_(a, 0xe8);
        av_addrel_(m, a->sec, a->b->len, R_X86_64_PLT32, g->out->symmap[cv->ref], cv->imm - 4);
        av_e4_(a, 0);
    } else {
        av_enc_(a, 0, 0, 0, 0xff, 2, av_R_(R11), 0);
    }
    if (retbuf >= 0) {
        av_x87op_(g, 0xdb, 5, av_M_(RSP, (i32)retbuf));
        av_x87st_(g, in->dst);
    }
    av_alui_(a, 0, 8, av_R_(RSP), total);
    if (!in->dst) return;
    av_type rt = in->type;
    switch (rk) {
    case WA_INT:
        if (!av_isagg_(rt)) {
            av_canonr_(g, RAX, rt);
            av_sti_(g, in->dst, RAX);
        } else {
            av_store_(a, (i32)av_ti_(m, rt)->size, av_slotrm_(g, in->dst, 0), RAX);
        }
        break;
    case WA_FLT: av_stfv_(g, in->dst, XMM0); break;
    case WA_XMM: av_sse_(a, 0, 0, 0x0f11, XMM0, av_slotrm_(g, in->dst, 0)); break;   // movups
    }
}

static void av_gencall0_(av_cg *g, av_ins *in, i32 at)
{
    if (av_win_(g->m)) {
        av_wgencall_(g, in, at);
        return;
    }
    av_fn *f = g->f;
    av_asm *a = &g->a;
    av_module *m = g->m;
    i32 n = (i32)in->imm;
    av_piece *pc = NEW(m, 2*n + 1, av_piece);
    i32 np = 0, ngp = 0, nsse = 0;
    i64 stk = 0;
    av_abi ra = in->type != AV_VOID ? av_classify_(m, in->type) : (av_abi){0, {0, 0}, 0, 0};
    b32 x87ret = in->type != AV_VOID && av_x87rec_(m, in->type);
    b32 cx87 = in->type != AV_VOID && av_ti_(m, in->type)->cx87;
    b32 retmem = in->type != AV_VOID && (av_isagg_(in->type) || av_isvec_(in->type)) && ra.mem && !x87ret && !cx87;
    if (retmem) ngp = 1;
    for (i32 i = 0; i < n; i++) {
        i32 v = (i32)f->pool[in->b + i];
        av_type t = f->vals[v].type;
        av_abi ab = av_classify_(m, t);
        i32 ni = 0, ns = 0;
        for (i32 k = 0; k < ab.n; k++) ab.cls[k] == CL_INT ? ni++ : ns++;
        if (ab.mem || ngp + ni > 6 || nsse + ns > 8) {
            if (av_isagg_(t) && !ab.mem && !ab.n) continue;
            i64 al = av_ti_(m, t)->align > 8 ? 16 : 8;
            stk = (stk + al - 1) & -al;
            av_piece *p = &pc[np++];
            p->val = v;
            p->part = -1;
            p->reg = -1;
            p->off = stk;
            stk += (av_ti_(m, t)->size + 7) & -8;
            continue;
        }
        for (i32 k = 0; k < ab.n; k++) {
            av_piece *p = &pc[np++];
            p->val  = v;
            p->part = av_isagg_(t) ? k : -1;
            p->reg  = ab.cls[k] == CL_INT ? av_gpargs_[ngp++] : XMM0 + nsse++;
            p->wide = ab.wide;
        }
    }
    i64 total = (stk + 15) & -16;
    if (total > 0x7fff0000) {
        av_cgerr_(g, at, "call arguments too large");
        return;
    }
    if (total) {
        av_alui_(a, 5, 8, av_R_(RSP), total);
        av_cfamove_(g, (i32)total);
    }
    for (i32 i = 0; i < np; i++) {
        av_piece *p = &pc[i];
        if (p->reg >= 0) continue;
        av_rm d = av_M_(RSP, (i32)p->off);
        av_type t = f->vals[p->val].type;
        if (t == AV_F80) {
            av_x87ld_(g, p->val);
            av_x87op_(g, 0xdb, 7, d);   // fstp tbyte
        } else if (av_isvec_(t)) {
            for (i32 h = 0; h < av_vbytes_(t) / 16; h++) {
                av_vld_(g, XMM15, p->val, h, 0);
                av_vstm_(g, av_rmoff_(d, 16*h), XMM15, 0);
            }
        } else if (av_isagg_(t)) {
            av_memcpy_(g, d, av_addr_(g, p->val, RDX, 0), av_ti_(m, t)->size);
        } else if (av_isflt_(t)) {
            i32 xr;
            if (f->vals[p->val].kind == V_REG && g->reg[p->val] >= XMM0) xr = g->reg[p->val];
            else {
                av_ldf_(g, XMM15, p->val);
                xr = XMM15;
            }
            av_stf_(a, 1, d, xr);
        } else {
            av_src s = av_isrc_(g, p->val, RAX, 1);
            if (s.isimm) av_movmi_(a, 8, d, s.imm);
            else if (s.x.isreg) av_store_(a, 8, d, s.x.reg);
            else {
                av_load_(a, 8, RAX, s.x);
                av_store_(a, 8, d, RAX);
            }
        }
    }
    av_value *cv = &f->vals[in->a];
    b32 direct = cv->kind == V_SYM && !(m->syms[cv->ref].flags & AV_TLS) && av_fits32_(cv->imm);
    if (!direct) av_ldi_(g, R11, in->a);
    // register to register moves first, as one parallel move (a cycle is
    // broken through rax or xmm15); then the rest, which read no registers
    i32 md[24], ms[24], nm = 0;
    b32 chainreg = 0, yl = 0;   // yl: a 32-byte vector in a ymm register: moves of 256 bits
    for (i32 i = 0; i < np; i++) {
        av_type pt = f->vals[pc[i].val].type;
        if (pc[i].reg >= XMM0 && av_isvec_(pt) && av_vbytes_(pt) == 32) yl = 1;
    }
    if (in->idx) {   // the static chain goes in r10
        if (f->vals[in->idx].kind == V_REG && g->reg[in->idx] >= 0) {
            if (g->reg[in->idx] != R10) {
                md[nm] = R10;
                ms[nm++] = g->reg[in->idx];
            }
        } else {
            chainreg = 1;
        }
    }
    for (i32 i = 0; i < np; i++) {
        av_piece *p = &pc[i];
        p->staged = 0;
        if (p->reg < 0 || p->part >= 0 || f->vals[p->val].kind != V_REG) continue;
        i32 r = g->reg[p->val];
        if (r < 0) continue;
        p->staged = 1;   // done here
        if (r != p->reg && nm < 24) {
            md[nm] = p->reg;
            ms[nm++] = r;
        }
    }
    av_parmove_(g, md, ms, nm, yl);
    if (retmem && av_isvec_(in->type)) av_lea_(a, RDI, av_vmem_(g, in->dst, 0));   // its spill slot
    else if (retmem) av_lea_(a, RDI, av_slotrm_(g, in->dst, 0));
    if (chainreg) av_ldi_(g, R10, in->idx);
    for (i32 i = 0; i < np; i++) {
        av_piece *p = &pc[i];
        if (p->reg < 0 || p->staged) continue;
        b32 x = p->reg >= XMM0;
        if (p->part >= 0) {
            av_rm s = av_addr_(g, p->val, RAX, 8*p->part);
            if (p->wide) av_sse_(a, 0, 0, 0x0f10, p->reg, s);   // movups
            else if (x) av_movf_(a, 1, p->reg, s);
            else av_load_(a, 8, p->reg, s);
        } else if (x && av_isvec_(f->vals[p->val].type)) {
            av_vld_(g, p->reg, p->val, 0, av_vbytes_(f->vals[p->val].type) == 32);
        } else if (x) {
            av_ldf_(g, p->reg, p->val);
        } else {
            av_ldi_(g, p->reg, p->val);
        }
    }
    if (g->ymm && !yl) av_vzeroupper_(g);
    // al: the vector registers used, for a variadic callee (one defined
    // here and not variadic needs none)
    av_value *cfv = &f->vals[in->a];
    b32 knownfixed = cfv->kind == V_SYM && m->syms[cfv->ref].kind == SK_FUNC && m->syms[cfv->ref].fn
                     && !m->syms[cfv->ref].fn->variadic;
    if (!knownfixed && nsse) av_movi_(a, 4, RAX, nsse);
    else if (!knownfixed) av_alu_(a, 6, 4, RAX, av_R_(RAX));   // xor eax, eax
    // a tail call (level 2): the call returns straight to our caller. Only
    // when nothing of this frame can be in use: no stack objects at all.
    av_ins *nx = at + 1 < f->nins ? &f->ins[at + 1] : 0;
    if (m->opt >= 2 && !total && !f->nslots && !retmem && !x87ret && !cx87 && in->type != AV_F80
            && nx && nx->op == O_RET && nx->a == in->dst && in->type == f->ret && !f->hasasm
            && !f->hasframe) {
        av_epilogue_(g);
        if (g->fpo) av_cfamove_(g, -(g->frame + 8));
        if (direct) {
            av_e1_(a, 0xe9);
            av_addrel_(m, a->sec, a->b->len, R_X86_64_PLT32, g->out->symmap[cv->ref], cv->imm - 4);
            av_e4_(a, 0);
        } else {
            av_enc_(a, 0, 0, 0, 0xff, 4, av_R_(R11), 0);   // jmp r11
        }
        if (g->fpo) av_cfamove_(g, g->frame + 8);   // the frame again, for what follows
        return;
    }
    if (direct) {
        av_e1_(a, 0xe8);
        av_addrel_(m, a->sec, a->b->len, R_X86_64_PLT32, g->out->symmap[cv->ref], cv->imm - 4);
        av_e4_(a, 0);
    } else {
        av_enc_(a, 0, 0, 0, 0xff, 2, av_R_(R11), 0);
    }
    if (total) {
        av_alui_(a, 0, 8, av_R_(RSP), total);
        av_cfamove_(g, -(i32)total);
    }
    if (in->type == AV_F80) {   // returned in st(0)
        av_x87st_(g, in->dst);
        return;
    }
    if (x87ret) {
        if (in->dst) av_x87op_(g, 0xdb, 7, av_slotrm_(g, in->dst, 0));
        else av_x87raw_(g, 0xdd, 0xd8);
        return;
    }
    if (cx87) {   // st(0) real, st(1) imaginary
        for (i32 k = 0; k < 2; k++) {
            if (in->dst) av_x87op_(g, 0xdb, 7, av_slotrm_(g, in->dst, 16*k));
            else av_x87raw_(g, 0xdd, 0xd8);
        }
        return;
    }
    if (!in->dst) return;
    av_type rt = in->type;
    if (av_isvec_(rt)) {
        if (!retmem) av_vst_(g, in->dst, 0, XMM0, av_vbytes_(rt) == 32);
    } else if (av_isagg_(rt)) {
        if (retmem) return;
        i32 ni = 0, ns = 0;
        for (i32 k = 0; k < ra.n; k++) {
            av_rm d = av_slotrm_(g, in->dst, 8*k);
            if (ra.wide) av_sse_(a, 0, 0, 0x0f11, XMM0, d);   // movups
            else if (ra.cls[k] == CL_INT) av_store_(a, 8, d, ni++ ? RDX : RAX);
            else av_stf_(a, 1, d, ns++ ? XMM1 : XMM0);
        }
    } else if (av_isflt_(rt)) {
        av_stfv_(g, in->dst, XMM0);
    } else {
        av_canonr_(g, RAX, rt);
        av_sti_(g, in->dst, RAX);
    }
}

static void av_wgenret_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_module *m = g->m;
    av_type t = g->f->vals[in->a].type;
    switch (av_wabi_(m, t, 1)) {
    case WA_INT:
        if (av_isagg_(t)) av_ldsmall_(a, RAX, av_addr_(g, in->a, RCX, 0), av_ti_(m, t)->size);
        else av_ldi_(g, RAX, in->a);
        break;
    case WA_FLT: av_ldf_(g, XMM0, in->a); break;
    case WA_XMM: av_sse_(a, 0, 0, 0x0f10, XMM0, av_addr_(g, in->a, RCX, 0)); break;   // movups
    case WA_REF:
        av_load_(a, 8, RDX, av_fb_(g, g->sretoff));
        if (t == AV_F80) {
            av_x87ld_(g, in->a);
            av_x87op_(g, 0xdb, 7, av_M_(RDX, 0));   // fstp tbyte
        } else {
            av_memcpy_(g, av_M_(RDX, 0), av_addr_(g, in->a, RCX, 0), av_ti_(m, t)->size);
        }
        av_mov_rr_(a, 8, RAX, RDX);
        break;
    }
}

static void av_genret_(av_cg *g, av_ins *in)
{
    av_asm *a = &g->a;
    av_module *m = g->m;
    if (in->a && av_win_(m)) {
        av_wgenret_(g, in);
    } else if (in->a) {
        av_type t = g->f->vals[in->a].type;
        if (t == AV_F80) {
            av_x87ld_(g, in->a);
        } else if (av_x87rec_(m, t)) {
            av_x87op_(g, 0xdb, 5, av_addr_(g, in->a, RCX, 0));
        } else if (av_ti_(m, t)->cx87) {
            av_x87op_(g, 0xdb, 5, av_addr_(g, in->a, RCX, 16));   // imaginary below
            av_x87op_(g, 0xdb, 5, av_addr_(g, in->a, RCX, 0));
        } else if (av_isvec_(t)) {
            if (g->retmem) {
                av_load_(a, 8, RDX, av_fb_(g, g->sretoff));
                for (i32 h = 0; h < 2; h++) {
                    av_vld_(g, XMM15, in->a, h, 0);
                    av_vstm_(g, av_M_(RDX, 16*h), XMM15, 0);
                }
                av_mov_rr_(a, 8, RAX, RDX);
            } else {
                av_vld_(g, XMM0, in->a, 0, av_vbytes_(t) == 32);
            }
        } else if (av_isagg_(t)) {
            av_abi ab = av_classify_(m, t);
            if (ab.mem) {
                av_load_(a, 8, RDX, av_fb_(g, g->sretoff));
                av_memcpy_(g, av_M_(RDX, 0), av_addr_(g, in->a, RCX, 0), av_ti_(m, t)->size);
                av_mov_rr_(a, 8, RAX, RDX);
            } else {
                i32 ni = 0, ns = 0;
                for (i32 k = 0; k < ab.n; k++) {
                    av_rm s = av_addr_(g, in->a, RCX, 8*k);
                    if (ab.wide) av_sse_(a, 0, 0, 0x0f10, XMM0, s);
                    else if (ab.cls[k] == CL_INT) av_load_(a, 8, ni++ ? RDX : RAX, s);
                    else av_movf_(a, 1, ns++ ? XMM1 : XMM0, s);
                }
            }
        } else if (av_isflt_(t)) {
            av_ldf_(g, XMM0, in->a);
        } else {
            av_ldi_(g, RAX, in->a);
        }
    }
    if (g->dfn->leaf && !g->dfn->ncs && !g->frame && g->blk[g->cur].next >= 0) {
        if (g->ymm && !g->yret) av_vzeroupper_(g);
        av_e1_(a, 0xc3);   // nothing to undo: return here
        return;
    }
    av_jumpto_(g, g->nblk);
}

// Switch: dense runs of cases go through a jump table, the rest through
// a binary search ending in short compare chains. The value is in RAX.
typedef struct { i64 v; i32 l; } av_swcase;

static void av_swcmp_(av_cg *g, i32 sz, i64 v)
{
    if (av_fits32_(v)) av_alui_(&g->a, 7, sz, av_R_(RAX), v);
    else {
        av_movi_(&g->a, 8, RCX, v);
        av_alu_(&g->a, 7, 8, RAX, av_R_(RCX));
    }
}

static void av_swtree_(av_cg *g, i32 sz, av_swcase *c, i32 n, i32 dflt)
{
    av_asm *a = &g->a;
    i64 range = n ? c[n-1].v - c[0].v : 0;
    if (n >= 4 && range >= 0 && range < 3*(i64)n && av_fits32_(c[0].v)) {
        // index = value - min, unsigned in range, else the default
        if (c[0].v) av_alui_(a, 5, sz, av_R_(RAX), c[0].v);
        av_alui_(a, 7, sz, av_R_(RAX), range);
        av_jccto_(g, CC_A, dflt);
        if (sz == 4) av_mov_rr_(a, 4, RAX, RAX);
        av_lea_(a, RCX, av_M_(RIP, 0));
        iz disp = a->b->len - 4;
        av_rm e = av_M_(RCX, 0);
        e.index = RAX;
        e.scale = 4;
        av_movsxd_(a, RAX, e);
        av_alu_(a, 0, 8, RAX, av_R_(RCX));
        av_enc_(a, 0, 0, 0, 0xff, 4, av_R_(RAX), 0);   // jmp rax
        for (i32 t = 0; t < g->nswtab; t++) {   // a copy of a switch lowered before: its table
            if (g->swtab[t].pool == g->swpool && g->swtab[t].lo == c[0].v && g->swtab[t].n == n) {
                av_patch32_(a, disp, g->swtab[t].base);
                return;
            }
        }
        iz base = a->b->len;
        av_patch32_(a, disp, base);
        if (g->swpool >= 0) {
            PUSH(g->m, g->swtab, g->nswtab, g->cswtab);
            g->swtab[g->nswtab - 1].pool = g->swpool;
            g->swtab[g->nswtab - 1].lo = c[0].v;
            g->swtab[g->nswtab - 1].n = n;
            g->swtab[g->nswtab - 1].base = base;
        }
        for (i64 k = 0, j = 0; k <= range; k++) {
            i32 l = c[j].v == c[0].v + k ? c[j++].l : dflt;
            av_fixto_(g, a->b->len, l, base);
            av_e4_(a, 0);
        }
        return;
    }
    if (n <= 4) {
        for (i32 k = 0; k < n; k++) {
            av_swcmp_(g, sz, c[k].v);
            av_jccto_(g, CC_E, c[k].l);
        }
        av_jumpto_(g, dflt);
        return;
    }
    i32 h = n / 2;
    av_swcmp_(g, sz, c[h].v);
    av_jccto_(g, CC_E, c[h].l);
    iz hi = av_jcc32_(a, CC_G);
    av_swtree_(g, sz, c, h, dflt);
    av_patch32_(a, hi, a->b->len);
    av_swtree_(g, sz, c + h + 1, n - h - 1, dflt);
}

static void av_genswitch_(av_cg *g, av_ins *in)
{
    av_fn *f = g->f;
    if (in->sub == 1) {   // asm goto's edges: the asm did the jumping
        av_jumpto_(g, g->lblk[in->b]);
        return;
    }
    i32 sz = av_is64_(in->type) ? 8 : 4;
    av_ldi_(g, RAX, in->a);
    i32 n = (i32)f->pool[in->imm];
    av_swcase *c = NEW(g->m, n + 1, av_swcase);
    for (i32 k = 0; k < n; k++) {
        i64 v = f->pool[in->imm + 1 + 2*k];
        c[k].v = sz == 4 ? (i32)v : v;
        c[k].l = g->lblk[f->pool[in->imm + 2 + 2*k]];
    }
    for (i32 k = 1; k < n; k++) {   // insertion sort by value
        av_swcase x = c[k];
        i32 j = k;
        for (; j > 0 && c[j-1].v > x.v; j--) c[j] = c[j-1];
        c[j] = x;
    }
    g->swpool = in->imm;
    av_swtree_(g, sz, c, n, g->lblk[in->b]);
}

// ----------------------------------------------------------------------
// Inline assembly: a small AT&T assembler
// ----------------------------------------------------------------------

static char const *const av_r64_[16] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
    "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
static char const *const av_r32_[16] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
    "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
static char const *const av_r16_[16] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
    "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"};
static char const *const av_r8_[16] = {"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
    "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"};

// A register name: number and size; -1 if not one.
static i32 av_regname_(av_str n, i32 *size)
{
    if (n.len >= 4 && n.len <= 5 && (n.data[0] == 'x' || n.data[0] == 'y') && n.data[1] == 'm' && n.data[2] == 'm') {
        i32 k = 0;
        for (iz i = 3; i < n.len; i++) {
            if (n.data[i] < '0' || n.data[i] > '9') return -1;
            k = k*10 + n.data[i] - '0';
        }
        if (k > 15 || (n.len == 5 && n.data[3] == '0')) return -1;
        *size = n.data[0] == 'y' ? 32 : 16;
        return XMM0 + k;
    }
    for (i32 r = 0; r < 16; r++) {
        if (av_eq_(n, av_cstr_(av_r64_[r]))) { *size = 8; return r; }
        if (av_eq_(n, av_cstr_(av_r32_[r]))) { *size = 4; return r; }
        if (av_eq_(n, av_cstr_(av_r16_[r]))) { *size = 2; return r; }
        if (av_eq_(n, av_cstr_(av_r8_[r]))) { *size = 1; return r; }
    }
    return -1;
}

enum { AO_NONE, AO_REG, AO_IMM, AO_MEM, AO_LBL };
typedef struct { i32 kind, reg, size; i64 imm; av_rm m; i32 lbl; b32 back; } av_aop;

typedef struct {
    av_cg *g;
    i32    at;
    char const *p, *end;
    b32    bad;
    iz     lbloff[10];          // last definition of each local label
    struct { iz at; i32 lbl; } fwd[64];
    i32    nfwd;
} av_asmp;

static void av_asmskip_(av_asmp *A)
{
    while (A->p < A->end && (*A->p == ' ' || *A->p == '\t')) A->p++;
}

static b32 av_asmnum_(av_asmp *A, i64 *v);

// a number, -atom, or (expression); not a "(%reg" address
static b32 av_asmatom_(av_asmp *A, i64 *v)
{
    av_asmskip_(A);
    b32 neg = 0;
    if (A->p < A->end && (*A->p == '-' || *A->p == '+')) neg = *A->p++ == '-';
    av_asmskip_(A);
    if (A->p < A->end && *A->p == '(') {
        char const *save = A->p++;
        av_asmskip_(A);
        if (A->p < A->end && *A->p == '%') { A->p = save; return 0; }
        if (!av_asmnum_(A, v)) { A->p = save; return 0; }
        av_asmskip_(A);
        if (A->p >= A->end || *A->p != ')') { A->p = save; return 0; }
        A->p++;
        if (neg) *v = -*v;
        return 1;
    }
    if (A->p >= A->end || *A->p < '0' || *A->p > '9') return 0;
    u64 x = 0;
    if (A->end - A->p > 1 && A->p[0] == '0' && (A->p[1] | 32) == 'x') {
        A->p += 2;
        for (; A->p < A->end; A->p++) {
            char c = *A->p;
            i32 d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
            if (d < 0) break;
            x = x*16 + (u64)d;
        }
    } else {
        for (; A->p < A->end && *A->p >= '0' && *A->p <= '9'; A->p++) x = x*10 + (u64)(*A->p - '0');
    }
    *v = neg ? -(i64)x : (i64)x;
    return 1;
}

// a constant expression of atoms with *, + and - (1*8, 4*8+2)
static b32 av_asmnum_(av_asmp *A, i64 *v)
{
    i64 sum = 0, prod;
    if (!av_asmatom_(A, &prod)) return 0;
    for (;;) {
        av_asmskip_(A);
        char const *at = A->p;
        if (A->p < A->end && *A->p == '*') {
            A->p++;
            i64 x;
            if (!av_asmatom_(A, &x)) { A->p = at; break; }
            prod = (i64)((u64)prod * (u64)x);
            continue;
        }
        if (A->p < A->end && (*A->p == '+' || *A->p == '-')) {
            b32 minus = *A->p++ == '-';
            i64 x;
            if (!av_asmatom_(A, &x)) { A->p = at; break; }
            sum = (i64)((u64)sum + (u64)prod);
            prod = minus ? -x : x;
            continue;
        }
        break;
    }
    *v = (i64)((u64)sum + (u64)prod);
    return 1;
}

static i32 av_asmreg_(av_asmp *A, i32 *size)
{
    av_asmskip_(A);
    if (A->p >= A->end || *A->p != '%') return -1;
    char const *b = ++A->p;
    while (A->p < A->end && ((*A->p >= 'a' && *A->p <= 'z') || (*A->p >= '0' && *A->p <= '9'))) A->p++;
    av_str n = {(char *)b, A->p - b};
    if (av_eq_(n, S("st"))) {   // x87: %st, %st(i)
        *size = 10;
        if (A->end - A->p >= 3 && A->p[0] == '(' && A->p[1] >= '0' && A->p[1] <= '7' && A->p[2] == ')') {
            A->p += 3;
            return 100 + A->p[-2] - '0';
        }
        return 100;
    }
    return av_regname_(n, size);
}

static b32 av_asmop_(av_asmp *A, av_aop *o)
{
    av_zero_(o, (iz)sizeof(*o));
    av_asmskip_(A);
    if (A->p >= A->end) return 0;
    i8 seg = 0;
    if (A->end - A->p > 4 && A->p[0] == '%' && (A->p[1] == 'f' || A->p[1] == 'g') && A->p[2] == 's'
            && A->p[3] == ':') {
        seg = A->p[1] == 'f' ? 0x64 : 0x65;
        A->p += 4;
    }
    if (*A->p == '$') {
        A->p++;
        o->kind = AO_IMM;
        return av_asmnum_(A, &o->imm);
    }
    if (*A->p == '%') {
        o->kind = AO_REG;
        o->reg = av_asmreg_(A, &o->size);
        return o->reg >= 0;
    }
    if (*A->p == '*') A->p++;   // indirect jump operand
    if (*A->p == '@') {   // an asm goto label
        A->p++;
        i64 k = 0;
        av_asmnum_(A, &k);
        o->kind = AO_LBL;
        o->lbl = 100 + (i32)k;
        return 1;
    }
    // a numeric label reference: 1b or 1f
    if (A->end - A->p >= 2 && *A->p >= '0' && *A->p <= '9' && (A->p[1] == 'b' || A->p[1] == 'f')) {
        o->kind = AO_LBL;
        o->lbl = *A->p - '0';
        o->back = A->p[1] == 'b';
        A->p += 2;
        return 1;
    }
    // memory: disp(base, index, scale)
    i64 disp = 0;
    av_asmnum_(A, &disp);
    av_asmskip_(A);
    o->kind = AO_MEM;
    o->m = av_M_(NOREG, (i32)disp);
    o->m.seg = seg;
    if (A->p < A->end && *A->p == '(') {
        A->p++;
        i32 sz;
        av_asmskip_(A);
        if (A->p < A->end && *A->p == '%') {
            i32 b = av_asmreg_(A, &sz);
            if (b < 0) return 0;
            o->m.base = (i8)b;
        }
        av_asmskip_(A);
        if (A->p < A->end && *A->p == ',') {
            A->p++;
            i32 x = av_asmreg_(A, &sz);
            if (x < 0) return 0;
            o->m.index = (i8)x;
            i64 sc = 1;
            av_asmskip_(A);
            if (A->p < A->end && *A->p == ',') {
                A->p++;
                if (!av_asmnum_(A, &sc)) return 0;
            }
            o->m.scale = (u8)sc;
        }
        av_asmskip_(A);
        if (A->p >= A->end || *A->p != ')') return 0;
        A->p++;
    }
    return 1;
}

static i32 av_ccname_(av_str s)
{
    static char const *n[] = {"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np",
                              "l", "ge", "le", "g"};
    for (i32 i = 0; i < 16; i++) if (av_eq_(s, av_cstr_(n[i]))) return i;
    static const struct { char const *n; i32 cc; } alias[] = {
        {"c", 2}, {"nae", 2}, {"nb", 3}, {"nc", 3}, {"z", 4}, {"nz", 5}, {"na", 6},
        {"nbe", 7}, {"pe", 10}, {"po", 11}, {"nge", 12}, {"nl", 13}, {"ng", 14}, {"nle", 15},
    };
    for (i32 i = 0; i < countof(alias); i++) if (av_eq_(s, av_cstr_(alias[i].n))) return alias[i].cc;
    return -1;
}

static av_rm av_aoprm_(av_aop *o) { return o->kind == AO_REG ? av_R_(o->reg) : o->m; }

// One instruction (mnemonic with operands, AT&T order: source first).
// SSE and AVX instructions with xmm and ymm operands: the names of
// av_x86tab_ and these, legacy or VEX (a "v" first), AT&T order (sources
// first). Plain ones take xmm/m then xmm (VEX: then another xmm).
static const av_x86ins av_ssetab_[] = {
    {"paddb", 0x66, 1, 0xfc, 0, 0}, {"paddw", 0x66, 1, 0xfd, 0, 0}, {"paddd", 0x66, 1, 0xfe, 0, 0},
    {"paddq", 0x66, 1, 0xd4, 0, 0}, {"psubb", 0x66, 1, 0xf8, 0, 0}, {"psubw", 0x66, 1, 0xf9, 0, 0},
    {"psubd", 0x66, 1, 0xfa, 0, 0}, {"psubq", 0x66, 1, 0xfb, 0, 0}, {"pand", 0x66, 1, 0xdb, 0, 0},
    {"pandn", 0x66, 1, 0xdf, 0, 0}, {"por", 0x66, 1, 0xeb, 0, 0}, {"pxor", 0x66, 1, 0xef, 0, 0},
    {"pcmpeqb", 0x66, 1, 0x74, 0, 0}, {"pcmpeqw", 0x66, 1, 0x75, 0, 0}, {"pcmpeqd", 0x66, 1, 0x76, 0, 0},
    {"pcmpgtb", 0x66, 1, 0x64, 0, 0}, {"pcmpgtw", 0x66, 1, 0x65, 0, 0}, {"pcmpgtd", 0x66, 1, 0x66, 0, 0},
    {"pcmpeqq", 0x66, 2, 0x29, 0, 0}, {"pcmpgtq", 0x66, 2, 0x37, 0, 0}, {"pmullw", 0x66, 1, 0xd5, 0, 0},
    {"pmulld", 0x66, 2, 0x40, 0, 0}, {"pmaxub", 0x66, 1, 0xde, 0, 0}, {"pminub", 0x66, 1, 0xda, 0, 0},
    {"pmaxsw", 0x66, 1, 0xee, 0, 0}, {"pminsw", 0x66, 1, 0xea, 0, 0}, {"pminsb", 0x66, 2, 0x38, 0, 0},
    {"pminsd", 0x66, 2, 0x39, 0, 0}, {"pminuw", 0x66, 2, 0x3a, 0, 0}, {"pminud", 0x66, 2, 0x3b, 0, 0},
    {"pmaxsb", 0x66, 2, 0x3c, 0, 0}, {"pmaxsd", 0x66, 2, 0x3d, 0, 0}, {"pmaxuw", 0x66, 2, 0x3e, 0, 0},
    {"pmaxud", 0x66, 2, 0x3f, 0, 0},
    {"punpcklbw", 0x66, 1, 0x60, 0, 0}, {"punpcklwd", 0x66, 1, 0x61, 0, 0}, {"punpckldq", 0x66, 1, 0x62, 0, 0},
    {"punpcklqdq", 0x66, 1, 0x6c, 0, 0}, {"punpckhbw", 0x66, 1, 0x68, 0, 0}, {"punpckhwd", 0x66, 1, 0x69, 0, 0},
    {"punpckhdq", 0x66, 1, 0x6a, 0, 0}, {"punpckhqdq", 0x66, 1, 0x6d, 0, 0},
    {"addps", 0, 1, 0x58, 0, 0}, {"addpd", 0x66, 1, 0x58, 0, 0}, {"addss", 0xf3, 1, 0x58, 0, 0},
    {"addsd", 0xf2, 1, 0x58, 0, 0}, {"subps", 0, 1, 0x5c, 0, 0}, {"subpd", 0x66, 1, 0x5c, 0, 0},
    {"subss", 0xf3, 1, 0x5c, 0, 0}, {"subsd", 0xf2, 1, 0x5c, 0, 0}, {"mulps", 0, 1, 0x59, 0, 0},
    {"mulpd", 0x66, 1, 0x59, 0, 0}, {"mulss", 0xf3, 1, 0x59, 0, 0}, {"mulsd", 0xf2, 1, 0x59, 0, 0},
    {"divps", 0, 1, 0x5e, 0, 0}, {"divpd", 0x66, 1, 0x5e, 0, 0}, {"divss", 0xf3, 1, 0x5e, 0, 0},
    {"divsd", 0xf2, 1, 0x5e, 0, 0}, {"andps", 0, 1, 0x54, 0, 0}, {"andpd", 0x66, 1, 0x54, 0, 0},
    {"andnps", 0, 1, 0x55, 0, 0}, {"andnpd", 0x66, 1, 0x55, 0, 0}, {"orps", 0, 1, 0x56, 0, 0},
    {"orpd", 0x66, 1, 0x56, 0, 0}, {"xorps", 0, 1, 0x57, 0, 0}, {"xorpd", 0x66, 1, 0x57, 0, 0},
    {"unpcklps", 0, 1, 0x14, 0, 0}, {"unpckhps", 0, 1, 0x15, 0, 0}, {"unpcklpd", 0x66, 1, 0x14, 0, 0},
    {"unpckhpd", 0x66, 1, 0x15, 0, 0}, {"shufps", 0, 1, 0xc6, 0, XF_IMM}, {"shufpd", 0x66, 1, 0xc6, 0, XF_IMM},
    {"palignr", 0x66, 3, 0x0f, 0, XF_IMM}, {"pblendw", 0x66, 3, 0x0e, 0, XF_IMM},
    {"blendps", 0x66, 3, 0x0c, 0, XF_IMM}, {"blendpd", 0x66, 3, 0x0d, 0, XF_IMM},
    {"sqrtps", 0, 1, 0x51, 0, XF_UN}, {"sqrtpd", 0x66, 1, 0x51, 0, XF_UN}, {"sqrtss", 0xf3, 1, 0x51, 0, 0},
    {"sqrtsd", 0xf2, 1, 0x51, 0, 0}, {"pshufd", 0x66, 1, 0x70, 0, XF_UN | XF_IMM},
    {"pshuflw", 0xf2, 1, 0x70, 0, XF_UN | XF_IMM}, {"pshufhw", 0xf3, 1, 0x70, 0, XF_UN | XF_IMM},
    {"ptest", 0x66, 2, 0x17, 0, XF_UN}, {"ucomiss", 0, 1, 0x2e, 0, XF_UN}, {"ucomisd", 0x66, 1, 0x2e, 0, XF_UN},
    {"comiss", 0, 1, 0x2f, 0, XF_UN}, {"comisd", 0x66, 1, 0x2f, 0, XF_UN},
    {"cvtss2sd", 0xf3, 1, 0x5a, 0, 0}, {"cvtsd2ss", 0xf2, 1, 0x5a, 0, 0},
    {"movhlps", 0, 1, 0x12, 0, 0}, {"movlhps", 0, 1, 0x16, 0, 0},
    {"pcmpestri", 0x66, 3, 0x61, 0, XF_IMM | XF_UN}, {"pcmpestrm", 0x66, 3, 0x60, 0, XF_IMM | XF_UN},
    {"vbroadcastss", 0x66, 2, 0x18, 0, XF_UN | XF_VEX}, {"vbroadcastsd", 0x66, 2, 0x19, 0, XF_UN | XF_VEX},
    {"vpbroadcastb", 0x66, 2, 0x78, 0, XF_UN | XF_VEX}, {"vpbroadcastw", 0x66, 2, 0x79, 0, XF_UN | XF_VEX},
    {"vpbroadcastd", 0x66, 2, 0x58, 0, XF_UN | XF_VEX}, {"vpbroadcastq", 0x66, 2, 0x59, 0, XF_UN | XF_VEX},
    {"vperm2f128", 0x66, 3, 0x06, 0, XF_IMM | XF_VEX}, {"vperm2i128", 0x66, 3, 0x46, 0, XF_IMM | XF_VEX},
    {"vpsllvd", 0x66, 2, 0x47, 0, XF_VEX}, {"vpsllvq", 0x66, 2, 0x47, 0, XF_VEX | XF_W},
    {"vpsrlvd", 0x66, 2, 0x45, 0, XF_VEX}, {"vpsrlvq", 0x66, 2, 0x45, 0, XF_VEX | XF_W},
    {"vpsravd", 0x66, 2, 0x46, 0, XF_VEX}, {"vpblendd", 0x66, 3, 0x02, 0, XF_IMM | XF_VEX},
    {"vfmadd231ps", 0x66, 2, 0xb8, 0, XF_VEX}, {"vfmadd231pd", 0x66, 2, 0xb8, 0, XF_VEX | XF_W},
    {"vfmadd213ps", 0x66, 2, 0xa8, 0, XF_VEX}, {"vfmadd213pd", 0x66, 2, 0xa8, 0, XF_VEX | XF_W},
    {"vfmadd132ps", 0x66, 2, 0x98, 0, XF_VEX}, {"vfmadd132pd", 0x66, 2, 0x98, 0, XF_VEX | XF_W},
};

// the register name of xmm or ymm register r (XMM0 + n)
static char const *av_xname_(i32 r, i32 size)
{
    static char const *const xn[16] = {"xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
        "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"};
    static char const *const yn[16] = {"ymm0", "ymm1", "ymm2", "ymm3", "ymm4", "ymm5", "ymm6", "ymm7",
        "ymm8", "ymm9", "ymm10", "ymm11", "ymm12", "ymm13", "ymm14", "ymm15"};
    return size == 32 ? yn[(r - XMM0) & 15] : xn[(r - XMM0) & 15];
}

static b32 av_isx_(av_aop *o) { return o->kind == AO_REG && o->reg >= XMM0 && o->reg <= XMM15; }

// an instruction with xmm or ymm operands, or one of the tables'; 0 if unknown
static b32 av_asmsse_(av_asmp *A, av_str mn, av_aop *op, i32 nop)
{
    av_asm *a = &A->g->a;
    b32 vex = 0;
    av_x86ins const *e = 0;
    av_str base = mn;
    if (mn.len > 8 && mn.data[mn.len - 4] == '2' && (mn.data[mn.len - 1] == 'l' || mn.data[mn.len - 1] == 'q')) {
        mn.len--;   // cvtsi2sdq: the size is the register's
    }
    for (i32 pass = 0; pass < 2 && !e; pass++) {
        if (pass) {   // the VEX form of a legacy name
            if (mn.len < 2 || mn.data[0] != 'v') break;
            base = (av_str){mn.data + 1, mn.len - 1};
            vex = 1;
        } else base = mn;
        for (i32 i = 0; i < countof(av_ssetab_) && !e; i++) {
            if (av_eq_(base, av_cstr_(av_ssetab_[i].name))) e = &av_ssetab_[i];
        }
        for (i32 i = 0; i < countof(av_x86tab_) && !e; i++) {
            av_x86ins const *t = &av_x86tab_[i];
            if (t->fl & XF_FLAGS) continue;   // pseudo names
            if (av_eq_(base, av_cstr_(t->name))) e = t;
        }
    }
    if (e && (e->fl & XF_VEX)) vex = 1;
    // the register size: 32 for a ymm operand
    i32 l = 0;
    for (i32 i = 0; i < nop; i++) if (op[i].kind == AO_REG && op[i].reg >= XMM0 && op[i].size == 32) l = 1;
    if (l) vex = 1;
    i32 k = 0;   // operands after the immediate
    i32 imm = -1;
    if (nop && op[0].kind == AO_IMM) { imm = (i32)(op[0].imm & 255); k = 1; }
    i32 n = nop - k;
    av_aop *dst = nop ? &op[nop - 1] : 0, *src = n >= 2 ? &op[k] : 0;
    // shifts by an immediate: the 71-73 groups
    static const struct { char const *n; u8 opc, ext, xop; } sh[] = {
        {"psrlw", 0x71, 2, 0xd1}, {"psraw", 0x71, 4, 0xe1}, {"psllw", 0x71, 6, 0xf1},
        {"psrld", 0x72, 2, 0xd2}, {"psrad", 0x72, 4, 0xe2}, {"pslld", 0x72, 6, 0xf2},
        {"psrlq", 0x73, 2, 0xd3}, {"psllq", 0x73, 6, 0xf3}, {"psrldq", 0x73, 3, 0}, {"pslldq", 0x73, 7, 0},
    };
    for (i32 i = 0; i < 10 && !e; i++) {   // shifts
        av_str b = mn.len && mn.data[0] == 'v' ? (av_str){mn.data + 1, mn.len - 1} : mn;
        if (!av_eq_(b, av_cstr_(sh[i].n))) continue;
        vex |= b.data != mn.data;
        if (!av_isx_(dst)) return 0;
        if (imm >= 0) {   // by an immediate: the destination in VEX.vvvv
            if (nop != (vex ? 3 : 2)) return 0;
            av_aop *s2 = vex ? &op[1] : dst;
            if (!av_isx_(s2)) return 0;
            if (vex) av_vex_(a, 0x66, 1, 0, l, sh[i].opc, sh[i].ext, dst->reg, av_R_(s2->reg & 15), 1);
            else av_enc_(a, 0x66, 0, 0, 0x0f00u | sh[i].opc, sh[i].ext, av_R_(dst->reg & 15), 1);
            av_e1_(a, imm);
            return 1;
        }
        if (!sh[i].xop || (!av_isx_(&op[0]) && op[0].kind != AO_MEM)) return 0;
        av_rm x = op[0].kind == AO_REG ? av_R_(op[0].reg & 15) : op[0].m;
        if (vex) {
            if (nop != 3 || !av_isx_(&op[1])) return 0;
            av_vex_(a, 0x66, 1, 0, l, sh[i].xop, dst->reg & 15, op[1].reg, x, 0);
        } else {
            if (nop != 2) return 0;
            av_enc_(a, 0x66, 0, 0, 0x0f00u | sh[i].xop, dst->reg & 15, x, 0);
        }
        return 1;
    }
    if (!e) {   // moves
        static const struct { char const *n; u8 pfx, ld, st; } mv[] = {
            {"movdqa", 0x66, 0x6f, 0x7f}, {"movdqu", 0xf3, 0x6f, 0x7f}, {"movaps", 0, 0x28, 0x29},
            {"movups", 0, 0x10, 0x11}, {"movapd", 0x66, 0x28, 0x29}, {"movupd", 0x66, 0x10, 0x11},
            {"lddqu", 0xf2, 0xf0, 0}, {"movntdq", 0x66, 0, 0xe7}, {"movntps", 0, 0, 0x2b},
        };
        i32 w = -1;
        b32 v = 0;
        for (i32 pass = 0; pass < 2 && w < 0; pass++) {
            av_str b = mn;
            if (pass) {
                if (mn.len < 2 || mn.data[0] != 'v') break;
                b = (av_str){mn.data + 1, mn.len - 1};
                v = 1;
            }
            for (i32 i = 0; i < countof(mv); i++) if (av_eq_(b, av_cstr_(mv[i].n))) w = i;
            if (w < 0 && (av_eq_(b, S("movd")) || av_eq_(b, S("movq")) || av_eq_(b, S("movss")) || av_eq_(b, S("movsd"))
                          || av_eq_(b, S("vzeroupper")))) {
                if (av_eq_(b, S("vzeroupper"))) w = 100;
                else w = b.data[3] == 'd' && b.len == 4 ? 101 : b.data[3] == 'q' ? 102 : b.data[4] == 's' ? 103 : 104;
            }
        }
        if (w < 0) return 0;
        vex |= v;
        if (w == 100) {
            if (nop) return 0;
            av_e1_(a, 0xc5); av_e1_(a, 0xf8); av_e1_(a, 0x77);
            return 1;
        }
        if (nop != 2 || imm >= 0) return 0;
        if (w < countof(mv)) {
            if (av_isx_(dst) && mv[w].ld) {
                if (!av_isx_(src) && src->kind != AO_MEM) return 0;
                if (vex && av_isx_(src) && ((src->reg - XMM0) & 8) && !((dst->reg - XMM0) & 8) && mv[w].st) {
                    // as GNU as: the store form, for the two-byte VEX prefix
                    av_vex_(a, mv[w].pfx, 1, 0, l, mv[w].st, src->reg & 15, XMM0, av_R_(dst->reg & 15), 0);
                    return 1;
                }
                if (vex) av_vex_(a, mv[w].pfx, w == 6 ? 1 : 1, 0, l, mv[w].ld, dst->reg & 15, XMM0, av_aoprm_(src), 0);
                else av_enc_(a, mv[w].pfx, 0, 0, 0x0f00u | mv[w].ld, dst->reg & 15,
                             src->kind == AO_REG ? av_R_(src->reg & 15) : src->m, 0);
                return 1;
            }
            if (dst->kind == AO_MEM && av_isx_(src) && mv[w].st) {
                if (vex) av_vex_(a, mv[w].pfx, 1, 0, l, mv[w].st, src->reg & 15, XMM0, dst->m, 0);
                else av_enc_(a, mv[w].pfx, 0, 0, 0x0f00u | mv[w].st, src->reg & 15, dst->m, 0);
                return 1;
            }
            return 0;
        }
        if (w == 101 || w == 102) {   // movd, movq: with an integer register or memory, or xmm to xmm
            b32 q = w == 102;
            if (av_isx_(dst) && src->kind == AO_REG && !av_isx_(src)) q = src->size == 8;
            if (av_isx_(src) && dst->kind == AO_REG && !av_isx_(dst)) q = dst->size == 8;
            if (av_isx_(dst) && (av_isx_(src) || (src->kind == AO_MEM && q))) {   // movq xmm/m64, xmm
                if (vex) av_vex_(a, 0xf3, 1, 0, 0, 0x7e, dst->reg & 15, XMM0, av_aoprm_(src), 0);
                else av_enc_(a, 0xf3, 0, 0, 0x0f7e, dst->reg & 15, src->kind == AO_REG ? av_R_(src->reg & 15) : src->m, 0);
                return 1;
            }
            if (dst->kind == AO_MEM && av_isx_(src) && q) {
                if (vex) av_vex_(a, 0x66, 1, 0, 0, 0xd6, src->reg & 15, XMM0, dst->m, 0);
                else av_enc_(a, 0x66, 0, 0, 0x0fd6, src->reg & 15, dst->m, 0);
                return 1;
            }
            if (av_isx_(dst)) {
                if (vex) av_vex_(a, 0x66, 1, q, 0, 0x6e, dst->reg & 15, XMM0, av_aoprm_(src), 0);
                else av_enc_(a, 0x66, q, 0, 0x0f6e, dst->reg & 15, av_aoprm_(src), 0);
                return 1;
            }
            if (av_isx_(src)) {
                if (vex) av_vex_(a, 0x66, 1, q, 0, 0x7e, src->reg & 15, XMM0, av_aoprm_(dst), 0);
                else av_enc_(a, 0x66, q, 0, 0x0f7e, src->reg & 15, av_aoprm_(dst), 0);
                return 1;
            }
            return 0;
        }
        // movss, movsd: loads and stores (register to register: merges)
        u8 pfx = w == 103 ? 0xf3 : 0xf2;
        if (av_isx_(dst) && src->kind == AO_MEM) {
            if (vex) av_vex_(a, pfx, 1, 0, 0, 0x10, dst->reg & 15, XMM0, src->m, 0);
            else av_enc_(a, pfx, 0, 0, 0x0f10, dst->reg & 15, src->m, 0);
            return 1;
        }
        if (dst->kind == AO_MEM && av_isx_(src)) {
            if (vex) av_vex_(a, pfx, 1, 0, 0, 0x11, src->reg & 15, XMM0, dst->m, 0);
            else av_enc_(a, pfx, 0, 0, 0x0f11, src->reg & 15, dst->m, 0);
            return 1;
        }
        if (av_isx_(dst) && av_isx_(src) && !vex) {
            av_enc_(a, pfx, 0, 0, 0x0f10, dst->reg & 15, av_R_(src->reg & 15), 0);
            return 1;
        }
        return 0;
    }
    i32 w = e->fl & XF_W ? 1 : 0;
    u32 lop = (e->map == 1 ? 0x0f00u : e->map == 2 ? 0x0f3800u : 0x0f3a00u) | e->opc;
    if ((e->fl & XF_IMM) != (imm >= 0)) return 0;
    if (e->fl & XF_GPRD) {   // an integer register result (pextr: also memory)
        if (n != 2 || !av_isx_(src)) return 0;
        b32 q = dst->kind == AO_REG ? dst->size == 8 : e->opc == 0x16 && mn.data[mn.len - 1] == 'q';
        if (dst->kind == AO_REG && av_isx_(dst)) return 0;
        if (e->fl & XF_REV) {
            if (vex) av_vex_(a, e->pfx, e->map, q, l, e->opc, src->reg & 15, XMM0, av_aoprm_(dst), imm >= 0);
            else av_enc_(a, e->pfx, q, 0, lop, src->reg & 15, av_aoprm_(dst), imm >= 0);
        } else {
            if (dst->kind != AO_REG) return 0;
            if (vex) av_vex_(a, e->pfx, e->map, q, l, e->opc, dst->reg, XMM0, av_R_(src->reg & 15), imm >= 0);
            else av_enc_(a, e->pfx, q, 0, lop, dst->reg, av_R_(src->reg & 15), imm >= 0);
        }
        if (imm >= 0) av_e1_(a, imm);
        return 1;
    }
    if (!dst || !av_isx_(dst)) return 0;
    b32 un = (e->fl & XF_UN) != 0;
    i32 want = vex && !un ? 3 : 2;
    if (n != want) return 0;
    av_aop *rm = &op[k], *vv = vex && !un ? &op[k + 1] : 0;
    if (vv && !av_isx_(vv)) return 0;
    b32 gprs = (e->fl & XF_GPRS) != 0;
    if (!gprs && !av_isx_(rm) && rm->kind != AO_MEM) return 0;
    if (gprs && rm->kind == AO_REG && av_isx_(rm)) return 0;
    if (gprs && rm->kind == AO_REG) w = rm->size == 8;
    if (gprs && rm->kind == AO_MEM && mn.data[mn.len - 1] == 'q') w = 1;
    av_rm x = rm->kind == AO_REG ? av_R_(rm->reg & 15) : rm->m;
    if (rm->kind == AO_REG && !av_isx_(rm)) x = av_R_(rm->reg);
    if (vex) av_vex_(a, e->pfx, e->map, w, l, e->opc, dst->reg & 15, vv ? vv->reg : XMM0, x, imm >= 0);
    else av_enc_(a, e->pfx, w, 0, lop, dst->reg & 15, x, imm >= 0);
    if (imm >= 0) av_e1_(a, imm);
    return 1;
}

// x87 instructions: without operands, with %st(i), or with memory
static b32 av_asmx87_(av_asmp *A, av_str mn, av_aop *op, i32 nop)
{
    av_asm *a = &A->g->a;
    static const struct { char const *n; u8 b1; } z[] = {
        {"fsqrt", 0xfa}, {"fabs", 0xe1}, {"fchs", 0xe0}, {"fsin", 0xfe}, {"fcos", 0xff}, {"fsincos", 0xfb},
        {"fptan", 0xf2}, {"fpatan", 0xf3}, {"fyl2x", 0xf1}, {"fyl2xp1", 0xf9}, {"f2xm1", 0xf0},
        {"fscale", 0xfd}, {"frndint", 0xfc}, {"fprem", 0xf8}, {"fprem1", 0xf5}, {"fxtract", 0xf4},
        {"fld1", 0xe8}, {"fldz", 0xee}, {"fldpi", 0xeb}, {"fldl2e", 0xea}, {"fldl2t", 0xe9},
        {"fldlg2", 0xec}, {"fldln2", 0xed}, {"fxam", 0xe5}, {"ftst", 0xe4},
    };
    if (!nop) {
        for (i32 i = 0; i < countof(z); i++) {
            if (!av_eq_(mn, av_cstr_(z[i].n))) continue;
            av_e1_(a, 0xd9);
            av_e1_(a, z[i].b1);
            return 1;
        }
        if (av_eq_(mn, S("fninit"))) { av_e1_(a, 0xdb); av_e1_(a, 0xe3); return 1; }
        if (av_eq_(mn, S("fwait")) || av_eq_(mn, S("wait"))) { av_e1_(a, 0x9b); return 1; }
        if (av_eq_(mn, S("fucompp"))) { av_e1_(a, 0xda); av_e1_(a, 0xe9); return 1; }
        if (av_eq_(mn, S("fcompp"))) { av_e1_(a, 0xde); av_e1_(a, 0xd9); return 1; }
        if (av_eq_(mn, S("fxch"))) { av_e1_(a, 0xd9); av_e1_(a, 0xc9); return 1; }
        return 0;
    }
    av_aop *d = &op[nop - 1];
    if (nop == 1 && d->kind == AO_REG && d->reg >= 100) {   // with %st(i)
        static const struct { char const *n; u8 b0, b1; } r1[] = {
            {"fld", 0xd9, 0xc0}, {"fxch", 0xd9, 0xc8}, {"fstp", 0xdd, 0xd8}, {"fst", 0xdd, 0xd0},
            {"fucomi", 0xdb, 0xe8}, {"fucomip", 0xdf, 0xe8}, {"fcomi", 0xdb, 0xf0}, {"fcomip", 0xdf, 0xf0},
            {"ffree", 0xdd, 0xc0},
        };
        for (i32 i = 0; i < countof(r1); i++) {
            if (!av_eq_(mn, av_cstr_(r1[i].n))) continue;
            av_e1_(a, r1[i].b0);
            av_e1_(a, r1[i].b1 + d->reg - 100);
            return 1;
        }
        return 0;
    }
    if (nop == 2 && op[0].kind == AO_REG && op[0].reg >= 100 && d->kind == AO_REG && d->reg >= 100) {
        // faddp %st, %st(i) and the like (AT&T's fsub to st(i) is Intel's fsubr), fadd %st(i), %st
        static const struct { char const *n; u8 pop, top; } r2[] = {
            {"fadd", 0xc0, 0xc0}, {"fmul", 0xc8, 0xc8}, {"fsub", 0xe0, 0xe0}, {"fsubr", 0xe8, 0xe8},
            {"fdiv", 0xf0, 0xf0}, {"fdivr", 0xf8, 0xf8},
        };
        b32 popf = mn.len && mn.data[mn.len - 1] == 'p';
        av_str b = popf ? (av_str){mn.data, mn.len - 1} : mn;
        for (i32 i = 0; i < countof(r2); i++) {
            if (!av_eq_(b, av_cstr_(r2[i].n))) continue;
            if (popf || d->reg != 100) {   // to st(i): DC (DE popping), %st first
                if (op[0].reg != 100) return 0;
                av_e1_(a, popf ? 0xde : 0xdc);
                av_e1_(a, r2[i].pop + d->reg - 100);
            } else {   // to st: D8
                av_e1_(a, 0xd8);
                av_e1_(a, r2[i].top + op[0].reg - 100);
            }
            return 1;
        }
        return 0;
    }
    if (nop == 1 && d->kind == AO_MEM) {
        static const struct { char const *n; u8 op, digit; } m1[] = {
            {"flds", 0xd9, 0}, {"fldl", 0xdd, 0}, {"fldt", 0xdb, 5}, {"fstps", 0xd9, 3}, {"fstpl", 0xdd, 3},
            {"fstpt", 0xdb, 7}, {"fsts", 0xd9, 2}, {"fstl", 0xdd, 2}, {"filds", 0xdf, 0}, {"fildl", 0xdb, 0},
            {"fildll", 0xdf, 5}, {"fildq", 0xdf, 5}, {"fistps", 0xdf, 3}, {"fistpl", 0xdb, 3},
            {"fistpll", 0xdf, 7}, {"fistpq", 0xdf, 7}, {"fisttps", 0xdf, 1}, {"fisttpl", 0xdb, 1},
            {"fisttpll", 0xdd, 1}, {"fisttpq", 0xdd, 1}, {"fadds", 0xd8, 0}, {"faddl", 0xdc, 0},
            {"fmuls", 0xd8, 1}, {"fmull", 0xdc, 1}, {"fsubs", 0xd8, 4}, {"fsubl", 0xdc, 4},
            {"fdivs", 0xd8, 6}, {"fdivl", 0xdc, 6},
        };
        for (i32 i = 0; i < countof(m1); i++) {
            if (!av_eq_(mn, av_cstr_(m1[i].n))) continue;
            av_enc_(a, 0, 0, 0, m1[i].op, m1[i].digit, d->m, 0);
            return 1;
        }
    }
    return 0;
}

static b32 av_asminsn_(av_asmp *A, av_str mn, av_aop *op, i32 nop)
{
    av_asm *a = &A->g->a;
    for (i32 i = 0; i < nop; i++) if (op[i].kind == AO_REG && op[i].reg >= XMM0 && op[i].reg < 100) return av_asmsse_(A, mn, op, nop);
    // BMI2's pdep and pext (VEX, three integer registers), crc32
    if ((av_eq_(mn, S("pdep")) || av_eq_(mn, S("pext"))) && nop == 3 && op[1].kind == AO_REG && op[2].kind == AO_REG
            && op[0].kind != AO_IMM && op[2].size >= 4) {
        av_vex_(a, mn.data[1] == 'd' ? 0xf2 : 0xf3, 2, op[2].size == 8, 0, 0xf5, op[2].reg, op[1].reg & 15,
                av_aoprm_(&op[0]), 0);
        return 1;
    }
    if (mn.len == 6 && av_eq_((av_str){mn.data, 5}, S("crc32")) && nop == 2 && op[1].kind == AO_REG) {
        char c = mn.data[5];
        i32 sz = c == 'b' ? 1 : c == 'w' ? 2 : c == 'l' ? 4 : c == 'q' ? 8 : 0;
        if (!sz || (op[0].kind == AO_REG && op[0].size != sz) || op[0].kind == AO_IMM) return 0;
        if (sz == 2) av_e1_(a, 0x66);
        av_e1_(a, 0xf2);
        av_enc_(a, 0, sz == 8, sz == 1 ? 2 : 0, sz == 1 ? 0x0f38f0 : 0x0f38f1, op[1].reg,
                av_aoprm_(&op[0]), 0);
        return 1;
    }
    if (mn.len > 1 && mn.data[0] == 'f' && av_asmx87_(A, mn, op, nop)) return 1;
    if (nop > 3) return 0;
    av_aop *src = nop > 1 ? &op[0] : 0, *dst = nop ? &op[nop - 1] : 0;
    static const struct { char const *n; u8 b[3]; i32 len; } zero[] = {
        {"cpuid", {0x0f, 0xa2}, 2}, {"rdtsc", {0x0f, 0x31}, 2}, {"rdtscp", {0x0f, 0x01, 0xf9}, 3},
        {"pause", {0xf3, 0x90}, 2}, {"mfence", {0x0f, 0xae, 0xf0}, 3},
        {"lfence", {0x0f, 0xae, 0xe8}, 3}, {"sfence", {0x0f, 0xae, 0xf8}, 3}, {"nop", {0x90}, 1},
        {"syscall", {0x0f, 0x05}, 2}, {"ud2", {0x0f, 0x0b}, 2}, {"int3", {0xcc}, 1},
        {"hlt", {0xf4}, 1}, {"cld", {0xfc}, 1}, {"std", {0xfd}, 1}, {"fninit", {0xdb, 0xe3}, 2},
        {"xgetbv", {0x0f, 0x01, 0xd0}, 3}, {"cltq", {0x48, 0x98}, 2}, {"cqto", {0x48, 0x99}, 2},
        {"cqo", {0x48, 0x99}, 2}, {"cltd", {0x99}, 1}, {"cdq", {0x99}, 1}, {"leave", {0xc9}, 1},
        {"ret", {0xc3}, 1}, {"clc", {0xf8}, 1}, {"stc", {0xf9}, 1}, {"cmc", {0xf5}, 1}, {"rdpid", {0}, 0},
        {"movsb", {0xa4}, 1}, {"movsq", {0x48, 0xa5}, 2}, {"movsl", {0xa5}, 1},
        {"stosb", {0xaa}, 1}, {"stosq", {0x48, 0xab}, 2}, {"stosl", {0xab}, 1},
        {"pushfq", {0x9c}, 1}, {"popfq", {0x9d}, 1}, {"rdpmc", {0x0f, 0x33}, 2},
    };
    if (!nop) {
        for (i32 i = 0; i < countof(zero); i++) {
            if (zero[i].len && av_eq_(mn, av_cstr_(zero[i].n))) {
                for (i32 k = 0; k < zero[i].len; k++) av_e1_(a, zero[i].b[k]);
                return 1;
            }
        }
    }
    if (nop == 1 && av_eq_(mn, S("int")) && op[0].kind == AO_IMM && op[0].imm >= 0 && op[0].imm < 256) {
        if (op[0].imm == 3) av_e1_(a, 0xcc);   // int $3: int3, as assemblers make it
        else { av_e1_(a, 0xcd); av_e1_(a, op[0].imm); }
        return 1;
    }
    // size: from a register operand, else from the suffix
    i32 sz = 0;
    for (i32 i = 0; i < nop; i++) if (op[i].kind == AO_REG && !sz) sz = op[i].size;
    static char const *const names[] = {
        "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp", "mov", "lea", "test", "xchg",
        "cmpxchg", "xadd", "bswap", "bsf", "bsr", "popcnt", "lzcnt", "tzcnt", "inc", "dec",
        "neg", "not", "mul", "imul", "div", "idiv", "shl", "sal", "shr", "sar", "rol", "ror",
        "push", "pop", "jmp", "call", "bt", "bts", "btr", "btc",
    };
    i32 which = -1;
    av_str base = mn;
    for (i32 pass = 0; pass < 2 && which < 0; pass++) {
        if (pass) {
            char c = mn.data[mn.len - 1];
            if (mn.len < 2 || (c != 'b' && c != 'w' && c != 'l' && c != 'q')) break;
            base.len = mn.len - 1;
            i32 ssz = c == 'b' ? 1 : c == 'w' ? 2 : c == 'l' ? 4 : 8;
            if (!sz) sz = ssz;
        }
        for (i32 i = 0; i < countof(names); i++) if (av_eq_(base, av_cstr_(names[i]))) which = i;
    }
    // movzbl & co
    if (which < 0 && mn.len >= 5 && (av_eq_((av_str){mn.data, 4}, S("movz"))
                                      || av_eq_((av_str){mn.data, 4}, S("movs"))) && nop == 2) {
        b32 sign = mn.data[3] == 's';
        char f = mn.data[4], t = mn.len > 5 ? mn.data[5] : 'l';
        if (f == 'l' && t == 'q' && sign) { av_movsxd_(a, dst->reg, av_aoprm_(src)); return 1; }
        if (f != 'b' && f != 'w') return 0;
        av_movx_(a, sign, f == 'b' ? 1 : 2, t == 'q', dst->reg, av_aoprm_(src));
        return 1;
    }
    // x87 control and status words, in memory
    if (which < 0 && nop == 1 && dst->kind == AO_MEM) {
        static const struct { char const *n; u8 wait; u16 op; u8 digit; } x87[] = {
            {"fnstcw", 0, 0xd9, 7}, {"fstcw", 1, 0xd9, 7}, {"fldcw", 0, 0xd9, 5},
            {"fnstsw", 0, 0xdd, 7}, {"fstsw", 1, 0xdd, 7},
            {"ldmxcsr", 0, 0x0fae, 2}, {"stmxcsr", 0, 0x0fae, 3}, {"clflush", 0, 0x0fae, 7},
        };
        for (i32 k = 0; k < countof(x87); k++) {
            if (!av_eq_(mn, av_cstr_(x87[k].n))) continue;
            if (x87[k].wait) av_e1_(a, 0x9b);
            av_enc_(a, 0, 0, 0, x87[k].op, x87[k].digit, av_aoprm_(dst), 0);
            return 1;
        }
    }
    if (which < 0 && mn.len > 4 && av_eq_((av_str){mn.data, 4}, S("cmov")) && nop == 2) {
        av_str c = {mn.data + 4, mn.len - 4};
        i32 cc = av_ccname_(c);
        if (cc < 0 && (c.data[c.len - 1] == 'l' || c.data[c.len - 1] == 'q')) {
            if (!sz) sz = c.data[c.len - 1] == 'q' ? 8 : 4;
            c.len--;
            cc = av_ccname_(c);
        }
        if (cc < 0) return 0;
        av_enc_(a, 0, sz == 8, 0, 0x0f40 + (u32)cc, dst->reg, av_aoprm_(src), 0);
        return 1;
    }
    if (which < 0 && mn.len > 3 && mn.data[0] == 's' && mn.data[1] == 'e' && mn.data[2] == 't' && nop == 1) {
        i32 cc = av_ccname_((av_str){mn.data + 3, mn.len - 3});
        if (cc < 0) return 0;
        av_enc_(a, 0, 0, 2, 0x0f90 + (u32)cc, 0, av_aoprm_(dst), 0);
        return 1;
    }
    if (which < 0 && mn.len > 1 && mn.data[0] == 'j' && nop == 1 && dst->kind == AO_LBL) {
        i32 cc = av_ccname_((av_str){mn.data + 1, mn.len - 1});
        if (cc < 0) return 0;
        which = 1000 + cc;
    }
    if (which < 0) return av_asmsse_(A, mn, op, nop);
    if (!sz) sz = 8;
    if (which >= 1000 || ((which == 36 || which == 37) && dst->kind == AO_LBL)) {   // jumps and calls to local labels
        iz at;
        if (which == 37) {
            if (dst->lbl >= 100) return 0;
            av_e1_(a, 0xe8);
            av_e4_(a, 0);
            at = a->b->len - 4;
        } else at = which >= 1000 ? av_jcc32_(a, which - 1000) : av_jmp32_(a);
        if (dst->lbl >= 100) {   // to a label of the function
            struct av_asmrec *rec = &A->g->f->asms[A->g->f->ins[A->at].imm];
            av_fixto_(A->g, at, A->g->lblk[rec->labels[dst->lbl - 100]], 0);
            return 1;
        }
        if (dst->back) {
            if (A->lbloff[dst->lbl] < 0) return 0;
            av_patch32_(a, at, A->lbloff[dst->lbl]);
        } else if (A->nfwd < 64) {
            A->fwd[A->nfwd].at = at;
            A->fwd[A->nfwd++].lbl = dst->lbl;
        } else return 0;
        return 1;
    }
    switch (which) {
    case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7:   // ALU
        if (nop != 2) return 0;
        if (src->kind == AO_IMM) av_alui_(a, which, sz, av_aoprm_(dst), src->imm);
        else if (src->kind == AO_REG) av_xop_(a, sz, (u32)which*8, (u32)which*8 + 1, src->reg, av_aoprm_(dst), 0);
        else if (dst->kind == AO_REG) av_xop_(a, sz, (u32)which*8 + 2, (u32)which*8 + 3, dst->reg, src->m, 0);
        else return 0;
        return 1;
    case 8:   // mov
        if (nop != 2) return 0;
        if (src->kind == AO_IMM && dst->kind == AO_REG) av_movi_(a, sz < 4 ? 4 : sz, dst->reg, src->imm);
        else if (src->kind == AO_IMM) av_movmi_(a, sz, dst->m, src->imm);
        else if (src->kind == AO_REG) av_store_(a, sz, av_aoprm_(dst), src->reg);
        else if (dst->kind == AO_REG) av_load_(a, sz, dst->reg, src->m);
        else return 0;
        return 1;
    case 9:   // lea
        if (nop != 2 || src->kind != AO_MEM || dst->kind != AO_REG) return 0;
        av_enc_(a, sz == 2 ? 0x66 : 0, sz == 8, 0, 0x8d, dst->reg, src->m, 0);
        return 1;
    case 10:  // test
        if (nop != 2) return 0;
        if (src->kind == AO_IMM) {
            av_xop_(a, sz, 0xf6, 0xf7, 0, av_aoprm_(dst), sz == 1 ? 1 : sz == 2 ? 2 : 4);
            av_putle_(a->m, a->b, (u64)src->imm, sz == 1 ? 1 : sz == 2 ? 2 : 4);
        } else if (src->kind == AO_REG) {
            av_test_(a, sz, av_aoprm_(dst), src->reg);
        } else return 0;
        return 1;
    case 11: case 12: case 13: {   // xchg, cmpxchg, xadd
        if (nop != 2 || src->kind != AO_REG) return 0;
        static const u32 o8[] = {0x86, 0x0fb0, 0x0fc0}, o[] = {0x87, 0x0fb1, 0x0fc1};
        av_xop_(a, sz, o8[which - 11], o[which - 11], src->reg, av_aoprm_(dst), 0);
        return 1;
    }
    case 14:  // bswap
        if (nop != 1 || dst->kind != AO_REG) return 0;
        if (sz == 8 || (dst->reg & 8)) av_e1_(a, 0x40 | (sz == 8 ? 8 : 0) | (dst->reg >> 3));
        av_e1_(a, 0x0f);
        av_e1_(a, 0xc8 + (dst->reg & 7));
        return 1;
    case 15: case 16: case 17: case 18: case 19: {   // bsf bsr popcnt lzcnt tzcnt
        if (nop != 2 || dst->kind != AO_REG) return 0;
        static const u32 o[] = {0x0fbc, 0x0fbd, 0x0fb8, 0x0fbd, 0x0fbc};
        av_enc_(a, which >= 17 ? 0xf3 : 0, sz == 8, 0, o[which - 15], dst->reg, av_aoprm_(src), 0);
        return 1;
    }
    case 20: case 21:   // inc dec
        if (nop != 1) return 0;
        av_xop_(a, sz, 0xfe, 0xff, which - 20, av_aoprm_(dst), 0);
        return 1;
    case 22: case 23: case 24: case 26: case 27:   // neg not mul div idiv
        if (nop != 1) return 0;
        av_f7_(a, which == 22 ? 3 : which == 23 ? 2 : which == 24 ? 4 : which == 26 ? 6 : 7, sz, av_aoprm_(dst));
        return 1;
    case 25:  // imul
        if (nop == 1) av_f7_(a, 5, sz, av_aoprm_(dst));
        else if (nop == 2 && dst->kind == AO_REG && src->kind != AO_IMM) av_imul_(a, sz, dst->reg, av_aoprm_(src));
        else if ((nop == 2 || nop == 3) && dst->kind == AO_REG && op[0].kind == AO_IMM) {
            // imul $k, [r/m,] reg
            av_rm x = nop == 3 ? av_aoprm_(&op[1]) : av_R_(dst->reg);
            b32 small = av_fits8_(op[0].imm);
            av_enc_(a, sz == 2 ? 0x66 : 0, sz == 8, 0, small ? 0x6b : 0x69, dst->reg, x, small ? 1 : sz == 2 ? 2 : 4);
            if (small) av_e1_(a, op[0].imm);
            else if (sz == 2) { av_e1_(a, op[0].imm); av_e1_(a, op[0].imm >> 8); }
            else av_e4_(a, op[0].imm);
        }
        else return 0;
        return 1;
    case 28: case 29: case 30: case 31: case 32: case 33: {   // shifts and rotates
        static const i32 d[] = {4, 4, 5, 7, 0, 1};
        i32 dg = d[which - 28];
        if (nop == 1) av_shi_(a, dg, sz, av_aoprm_(dst), 1);
        else if (nop == 2 && src->kind == AO_IMM) av_shi_(a, dg, sz, av_aoprm_(dst), (i32)src->imm);
        else if (nop == 2 && src->kind == AO_REG && src->reg == RCX) av_shcl_(a, dg, sz, av_aoprm_(dst));
        else return 0;
        return 1;
    }
    case 34: case 35:   // push pop
        if (nop != 1 || dst->kind != AO_REG) return 0;
        if (which == 34) av_push_(a, dst->reg);
        else av_pop_(a, dst->reg);
        return 1;
    case 36: case 37:   // jmp/call *reg
        if (nop != 1 || dst->kind == AO_IMM || dst->kind == AO_LBL) return 0;
        av_enc_(a, 0, 0, 0, 0xff, which == 36 ? 4 : 2, av_aoprm_(dst), 0);
        return 1;
    case 38: case 39: case 40: case 41: {   // bt bts btr btc
        if (nop != 2) return 0;
        static const u32 o[] = {0x0fa3, 0x0fab, 0x0fb3, 0x0fbb};
        if (src->kind == AO_IMM) {
            av_enc_(a, sz == 2 ? 0x66 : 0, sz == 8, 0, 0x0fba, 4 + which - 38, av_aoprm_(dst), 1);
            av_e1_(a, src->imm);
        } else if (src->kind == AO_REG) {
            av_enc_(a, sz == 2 ? 0x66 : 0, sz == 8, 0, o[which - 38], src->reg, av_aoprm_(dst), 0);
        } else return 0;
        return 1;
    }
    }
    return 0;
}

static i32 av_cmpn_(char const *p, char const *q, iz n)
{
    for (iz i = 0; i < n; i++) if (p[i] != q[i]) return 1;
    return 0;
}

static b32 av_assemble_(av_cg *g, av_str text, i32 at)
{
    av_asmp A = {0};
    A.g = g;
    A.at = at;
    for (i32 i = 0; i < 10; i++) A.lbloff[i] = -1;
    char const *p = text.data, *end = text.data + text.len;
    while (p < end) {
        char const *e = p;
        while (e < end && *e != '\n' && *e != ';') e++;
        char const *c = p;   // comments
        while (c < e && *c != '#') c++;
        A.p = p;
        A.end = c;
        p = e < end ? e + 1 : e;
        av_asmskip_(&A);
        if (A.p >= A.end) continue;
        // local label definition "1:"
        if (A.end - A.p >= 2 && *A.p >= '0' && *A.p <= '9' && A.p[1] == ':') {
            i32 l = *A.p - '0';
            iz here = g->a.b->len;
            A.lbloff[l] = here;
            for (i32 k = 0; k < A.nfwd; k++) {
                if (A.fwd[k].lbl == l) {
                    av_patch32_(&g->a, A.fwd[k].at, here);
                    A.fwd[k--] = A.fwd[--A.nfwd];
                }
            }
            A.p += 2;
            av_asmskip_(&A);
            if (A.p >= A.end) continue;
        }
        if (A.end - A.p > 5 && !av_cmpn_(A.p, ".byte", 5) && (A.p[5] == ' ' || A.p[5] == '\t')) {   // bytes
            A.p += 5;
            for (;;) {
                i64 v;
                if (!av_asmnum_(&A, &v)) {
                    av_cgerr_(g, at, "inline asm: bad .byte");
                    return 0;
                }
                av_e1_(&g->a, v);
                av_asmskip_(&A);
                if (A.p < A.end && *A.p == ',') A.p++;
                else break;
            }
            continue;
        }
        if (*A.p == '.') continue;   // other directives (alignment and the like) are dropped
        char const *mb = A.p;
        while (A.p < A.end && *A.p != ' ' && *A.p != '\t') A.p++;
        av_str mn = {(char *)mb, A.p - mb};
        // prefixes
        while (av_eq_(mn, S("lock")) || av_eq_(mn, S("rep")) || av_eq_(mn, S("repe"))
               || av_eq_(mn, S("repz")) || av_eq_(mn, S("repne")) || av_eq_(mn, S("repnz"))) {
            av_e1_(&g->a, mn.data[0] == 'l' ? 0xf0 : mn.len > 3 && mn.data[3] == 'n' ? 0xf2 : 0xf3);
            av_asmskip_(&A);
            mb = A.p;
            while (A.p < A.end && *A.p != ' ' && *A.p != '\t') A.p++;
            mn = (av_str){(char *)mb, A.p - mb};
            if (!mn.len) break;
        }
        if (!mn.len) continue;
        av_aop ops[4];
        i32 nop = 0;
        av_asmskip_(&A);
        while (A.p < A.end && nop < 4) {
            if (!av_asmop_(&A, &ops[nop])) {
                av_cgerr_(g, at, "inline asm: bad operand in '%S'", (av_str){(char *)mb, c - mb});
                return 0;
            }
            nop++;
            av_asmskip_(&A);
            if (A.p < A.end && *A.p == ',') A.p++;
            else break;
        }
        if (!av_asminsn_(&A, mn, ops, nop)) {
            av_cgerr_(g, at, "inline asm: unsupported instruction '%S'", (av_str){(char *)mb, c - mb});
            return 0;
        }
    }
    if (A.nfwd) {
        av_cgerr_(g, at, "inline asm: undefined local label");
        return 0;
    }
    return 1;
}

static b32 av_hasclobber_(av_str clob, char const *reg)
{
    av_str r = av_cstr_(reg);
    for (iz i = 0; i + r.len <= clob.len; i++) {
        if (av_eq_((av_str){clob.data + i, r.len}, r)
                && (i == 0 || clob.data[i - 1] == '"' || clob.data[i - 1] == ',' || clob.data[i - 1] == ' '
                    || clob.data[i - 1] == '%')
                && (i + r.len == clob.len || clob.data[i + r.len] == ','
                    || clob.data[i + r.len] == ' ' || clob.data[i + r.len] == '"')) return 1;
    }
    return 0;
}

static void av_genasm_(av_cg *g, av_ins *in, i32 at)
{
    av_fn *f = g->f;
    av_module *m = g->m;
    struct av_asmrec *r = &f->asms[in->imm];
    i32 n = r->nout + r->nin;
    i32 reg[32], kind[32];   // kind: 0 register, 1 memory, 2 immediate, 4 xmm, 5 x87
    u32 taken = 1u << RSP | 1u << RBP;
    for (i32 r16 = 0; r16 < 16; r16++) {
        if (av_hasclobber_(r->clobbers, av_r64_[r16]) || av_hasclobber_(r->clobbers, av_r32_[r16])) {
            taken |= 1u << r16;
        }
        if (av_hasclobber_(r->clobbers, av_xname_(XMM0 + r16, 16)) || av_hasclobber_(r->clobbers, av_xname_(XMM0 + r16, 32))) {
            taken |= 1u << (XMM0 + r16);
        }
    }
    // fixed registers, then free ones, then matching operands take theirs
    static const i32 passes[] = {0, 2, 1};
    for (i32 pi = 0; pi < 3; pi++) {
        i32 pass = passes[pi];
        for (i32 i = 0; i < n; i++) {
            av_str c = r->op[i].cons;
            i32 fixed = -1, k = 0, tie = -1;
            b32 isreg = 0, ismem = 0, isimm = 0, isx = 0;
            for (iz j = 0; j < c.len; j++) {
                char ch = c.data[j];
                switch (ch) {
                case 'x': case 'v': isx = 1; break;
                case 'Y': if (j + 1 < c.len && c.data[j + 1] == 'z') fixed = XMM0; j++; break;
                case 't': case 'f': fixed = 100; break;
                case 'u': fixed = 101; break;
                case 'a': fixed = RAX; break;
                case 'b': fixed = RBX; break;
                case 'c': fixed = RCX; break;
                case 'd': fixed = RDX; break;
                case 'S': fixed = RSI; break;
                case 'D': fixed = RDI; break;
                case 'r': case 'q': case 'R': case 'Q': case 'g': isreg = 1; break;
                case 'm': case 'o': case 'V': ismem = 1; break;
                case 'i': case 'n': case 'e': case 'I': case 'J': case 'K': case 'L': case 'M':
                case 'N': case 'Z': isimm = 1; break;
                default: if (ch >= '0' && ch <= '9') tie = ch - '0'; break;
                }
            }
            (void)k;
            if (pass == 0) {
                if (fixed >= 100) {
                    kind[i] = 5;
                    reg[i] = fixed;
                } else if (fixed >= 0) {
                    kind[i] = fixed >= XMM0 ? 4 : 0;
                    reg[i] = fixed;
                    taken |= 1u << fixed;
                } else if (isx && !isreg) {
                    kind[i] = 4;
                    reg[i] = -1;
                } else if (ismem && !isreg && !isx) {
                    kind[i] = 1;
                    reg[i] = -1;
                } else if (isimm && !isreg && f->vals[r->op[i].val].kind == V_INT) {
                    kind[i] = 2;
                    reg[i] = -1;
                } else if (isimm && f->vals[r->op[i].val].kind == V_INT && !isreg) {
                    kind[i] = 2;
                    reg[i] = -1;
                } else {
                    kind[i] = tie >= 0 ? 3 : 0;   // 3: tied to an earlier operand
                    reg[i] = tie >= 0 ? -tie - 2 : -1;
                }
            } else if (pass == 1 && kind[i] == 3) {
                i32 t = -reg[i] - 2;
                if (t >= n || t == i) {
                    av_cgerr_(g, at, "inline asm: bad matching constraint");
                    return;
                }
                reg[i] = reg[t];
                kind[i] = kind[t] == 1 ? 1 : kind[t] == 4 ? 4 : kind[t] == 5 ? 5 : 0;
            } else if (pass == 2 && reg[i] == -1 && kind[i] == 4) {
                for (i32 x = XMM0; x <= XMM15 && reg[i] < 0; x++) {
                    if (!(taken & (1u << x))) {
                        reg[i] = x;
                        taken |= 1u << x;
                    }
                }
                if (reg[i] < 0) {
                    av_cgerr_(g, at, "inline asm: out of registers");
                    return;
                }
            } else if (pass == 2 && reg[i] == -1 && kind[i] != 2) {
                static const u8 pool[] = {R10, R11, RSI, RDI, R8, R9, RAX, RCX, RDX, RBX, R12, R13, R14, R15};
                for (i32 k2 = 0; k2 < countof(pool); k2++) {
                    if (!(taken & (1u << pool[k2]))) {
                        reg[i] = pool[k2];
                        taken |= 1u << pool[k2];
                        break;
                    }
                }
                if (reg[i] < 0) {
                    av_cgerr_(g, at, "inline asm: out of registers");
                    return;
                }
            }
        }
    }
    av_asm *a = &g->a;
    // load: inputs, "+" outputs and memory addresses (x87 ones after)
    for (i32 i = 0; i < n; i++) {
        i32 v = r->op[i].val;
        if (!v || kind[i] == 2 || kind[i] == 5) continue;
        if (i < r->nout && kind[i] == 0 && !r->op[i].val) continue;
        if (kind[i] == 4) {
            av_type vt = f->vals[v].type;
            if (av_isvec_(vt)) av_vld_(g, reg[i], v, 0, av_vbytes_(vt) == 32);
            else if (av_isflt_(vt)) av_ldf_(g, reg[i], v);
            else {
                av_ldi_(g, RAX, v);
                av_movqx_(a, 1, reg[i], av_R_(RAX));
            }
            continue;
        }
        av_ldi_(g, reg[i], v);
    }
    // the x87 stack: st(1) then st(0) pushed; how deep it is after
    i32 nst = 0, npop = 0, nstout = 0;
    for (i32 u = 101; u >= 100; u--) {
        for (i32 i = 0; i < n; i++) {
            if (kind[i] != 5 || reg[i] != u || !r->op[i].val) continue;
            av_x87ld_(g, r->op[i].val);
            nst++;
            av_str c = r->op[i].cons;
            b32 tied = i < r->nout || (c.len && c.data[0] >= '0' && c.data[0] <= '9');   // "+t", "0": replaced
            if (tied || av_hasclobber_(r->clobbers, u == 100 ? "st" : "st(1)")) npop++;
            break;
        }
    }
    for (i32 i = 0; i < r->nout; i++) nstout += kind[i] == 5;
    // the template with operands substituted
    av_buf t = {0};
    av_str tx = r->text;
    i32 alt = 0;   // in {att|intel}: 1 in the first alternative, 2 in the others
    for (iz i = 0; i < tx.len; i++) {
        char ch = tx.data[i];
        if (ch == '{' || (alt && (ch == '|' || ch == '}'))) {   // dialect alternatives: AT&T's
            alt = ch == '{' ? 1 : ch == '|' ? 2 : 0;
            continue;
        }
        if (alt == 2) continue;
        if (ch != '%') {
            av_put1_(m, &t, ch);
            continue;
        }
        if (i + 1 < tx.len && (tx.data[i + 1] == '%' || tx.data[i + 1] == '=' || tx.data[i + 1] == '{'
                               || tx.data[i + 1] == '|' || tx.data[i + 1] == '}')) {
            av_put1_(m, &t, tx.data[i + 1] == '=' ? '%' : tx.data[i + 1]);
            i++;
            continue;
        }
        if (i + 2 < tx.len && tx.data[i + 1] == 'l' && tx.data[i + 2] >= '0' && tx.data[i + 2] <= '9') {
            i += 2;   // a label: numbered after the operands
            i32 k = tx.data[i] - '0';
            if (i + 1 < tx.len && tx.data[i + 1] >= '0' && tx.data[i + 1] <= '9') k = k*10 + tx.data[++i] - '0';
            k -= n;
            if (k < 0 || k >= r->nlabels) {
                av_cgerr_(g, at, "inline asm: no label %%l%d", k + n);
                return;
            }
            av_fmt_(m, &t, "@%d", k);
            continue;
        }
        char mod = 0;
        if (i + 1 < tx.len && (tx.data[i + 1] == 'k' || tx.data[i + 1] == 'w' || tx.data[i + 1] == 'b'
                               || tx.data[i + 1] == 'q' || tx.data[i + 1] == 'c' || tx.data[i + 1] == 'P'
                               || tx.data[i + 1] == 'a' || tx.data[i + 1] == 'h' || tx.data[i + 1] == 'x'
                               || tx.data[i + 1] == 't')) {
            if (i + 2 < tx.len && tx.data[i + 2] >= '0' && tx.data[i + 2] <= '9') mod = tx.data[++i];
        }
        if (i + 1 >= tx.len || tx.data[i + 1] < '0' || tx.data[i + 1] > '9') {
            av_put1_(m, &t, '%');   // a register name like %eax
            continue;
        }
        i32 k = tx.data[++i] - '0';
        if (i + 1 < tx.len && tx.data[i + 1] >= '0' && tx.data[i + 1] <= '9') k = k*10 + tx.data[++i] - '0';
        if (k >= n) {
            av_cgerr_(g, at, "inline asm: no operand %%%d", k);
            return;
        }
        if (kind[k] == 2) {
            if (mod != 'c' && mod != 'P') av_put1_(m, &t, '$');
            av_putdec_(m, &t, f->vals[r->op[k].val].imm);
        } else if (kind[k] == 4) {   // %x0: xmm, %t0: ymm; else by the value's size
            i32 v = k < r->nout && r->op[k].slot ? r->op[k].slot : r->op[k].val;
            av_type vt = f->vals[v].kind == V_SLOT ? f->slots[f->vals[v].ref].type : f->vals[v].type;
            i32 sz = av_isvec_(vt) && av_vbytes_(vt) == 32 ? 32 : 16;
            if (mod == 'x') sz = 16;
            if (mod == 't') sz = 32;
            av_fmt_(m, &t, "%%%s", av_xname_(reg[k], sz));
        } else if (kind[k] == 5) {
            av_putstr_(m, &t, reg[k] == 100 ? S("%st") : S("%st(1)"));
        } else if (kind[k] == 1) {
            av_fmt_(m, &t, "(%%%s)", av_r64_[reg[k]]);
        } else {
            i32 sz = 8;
            i32 v = k < r->nout && r->op[k].slot ? 0 : r->op[k].val;
            av_type vt = v ? f->vals[v].type : AV_I64;
            if (k < r->nout && r->op[k].slot) {
                // the output variable's type decides the size
                for (i32 x = (i32)(in - f->ins) + 1; x < f->nins; x++) {
                    av_ins *ld = &f->ins[x];
                    if (ld->op == O_LOAD && ld->a == r->op[k].slot) { vt = ld->type; break; }
                }
            }
            i64 ts = m->types[vt].size;
            sz = ts >= 8 ? 8 : ts == 4 ? 4 : ts == 2 ? 2 : ts == 1 ? 1 : 8;
            if (mod == 'k') sz = 4;
            if (mod == 'w') sz = 2;
            if (mod == 'b') sz = 1;
            if (mod == 'q') sz = 8;
            char const *nm = sz == 8 ? av_r64_[reg[k]] : sz == 4 ? av_r32_[reg[k]]
                           : sz == 2 ? av_r16_[reg[k]] : av_r8_[reg[k]];
            av_fmt_(m, &t, "%%%s", nm);
        }
    }
    if (!av_assemble_(g, (av_str){(char *)t.data, t.len}, at)) return;
    // outputs to their slots: registers, then the x87 stack from the top
    for (i32 i = 0; i < r->nout; i++) {
        if (!r->op[i].slot || (kind[i] != 0 && kind[i] != 4)) continue;
        av_rm d = av_slotrm_(g, r->op[i].slot, 0);
        av_type st = f->slots[f->vals[r->op[i].slot].ref].type;
        if (kind[i] == 0) av_store_(a, 8, d, reg[i]);
        else if (av_isvec_(st)) av_vstm_(g, d, reg[i], av_vbytes_(st) == 32);
        else av_stf_(a, st == AV_F64, d, reg[i]);
    }
    i32 depth = nst - npop + nstout;
    for (i32 u = 100; u <= 101 && depth > 0; u++) {
        for (i32 i = 0; i < r->nout; i++) {
            if (kind[i] != 5 || reg[i] != u) continue;
            av_x87op_(g, 0xdb, 7, av_slotrm_(g, r->op[i].slot, 0));   // fstp tbyte
            depth--;
            break;
        }
    }
    for (; depth > 0; depth--) av_x87raw_(g, 0xdd, 0xd8);   // fstp st(0)
}

static void av_genins_(av_cg *g, i32 i)
{
    av_fn *f = g->f;
    av_asm *a = &g->a;
    av_ins *in = &f->ins[i];
    av_module *m = g->m;
    if (g->out->debug && in->line && in->op != O_LABEL
            && (in->line != g->lastline || in->file != g->lastfile)) {
        av_row *r = PUSH(m, g->out->rows, g->out->nrows, g->out->crows);
        r->off  = a->b->len;
        r->file = in->file;
        r->line = in->line;
        r->col  = in->col;
        g->lastline = in->line;
        g->lastfile = in->file;
    }
    if (g->dead && g->dead[i]) return;
    b32 x87 = in->type == AV_F80;
    if (in->op == O_CAST && in->a && f->vals[in->a].type == AV_F80) x87 = 1;
    if (x87 && (in->op == O_COPY || in->op == O_BIN || in->op == O_UN || in->op == O_LOAD
                || in->op == O_STORE || in->op == O_CAST)) {
        av_genx87_(g, in);
        return;
    }
    switch (in->op) {
    case O_LABEL:
        break;
    case O_COPY: {
        av_type t = in->type;
        if (!in->a) break;   // av_undef
        if (av_isvec_(t)) {
            av_vmove_(g, in->dst, in->a);
        } else if (av_isflt_(t)) {
            i32 xr = av_dreg_(g, in->dst, 0, XMM15);
            av_ldf_(g, xr, in->a);
            av_stfv_(g, in->dst, xr);
        } else if (g->reg[in->dst] >= 0) {
            av_ldi_(g, g->reg[in->dst], in->a);
        } else if (g->spill[in->dst]) {
            av_src s = av_isrc_(g, in->a, RAX, 1);
            if (s.isimm) av_movmi_(a, 8, av_spillrm_(g, in->dst), s.imm);
            else if (s.x.isreg) av_store_(a, 8, av_spillrm_(g, in->dst), s.x.reg);
            else {
                av_load_(a, 8, RAX, s.x);
                av_store_(a, 8, av_spillrm_(g, in->dst), RAX);
            }
        }
    } break;
    case O_BIN: av_genbin_(g, in); break;
    case O_UN:  av_genun_(g, in); break;
    case O_SELECT: av_genselect_(g, in); break;
    case O_VOP: av_genvop_(g, in); break;
    case O_CMP: {
        b32 flt = av_gencmp_(g, in);
        av_ins *nx = i + 1 < f->nins ? &f->ins[i + 1] : 0;
        if (nx && nx->op == O_BR && nx->a == in->dst && g->nuse[in->dst] == 1
                && g->ndef[in->dst] == 1) {
            g->fused  = 1;
            g->fop    = in->sub;
            g->ffloat = flt;
            break;
        }
        // a select on it next: cmov on these flags (its moves keep them)
        if (nx && nx->op == O_SELECT && nx->idx == in->dst && g->nuse[in->dst] == 1
                && g->ndef[in->dst] == 1 && (!flt || (in->sub != AV_EQ && in->sub != AV_NE))
                && f->vals[nx->a].kind != V_SYM && f->vals[nx->b].kind != V_SYM
                && !(g->dead && g->dead[i + 1])) {
            g->fusedsel = 1;
            g->fop = in->sub;
            g->ffloat = flt;
            break;
        }
        if (flt) av_fsetcc_(g, in->sub);
        else av_setcc_(a, av_icc_(in->sub), RAX);
        av_movx_(a, 0, 1, 0, RAX, av_R_(RAX));
        av_sti_(g, in->dst, RAX);
    } break;
    case O_CAST:
        if (g->extld && g->extld[i]) {   // the load before it, extended as it is read
            av_ins *ld = &f->ins[g->extld[i] - 1];
            av_rm x = av_maddr_(g, ld);
            i32 r = av_dreg_(g, in->dst, 0, RAX);
            switch (ld->type) {
            case AV_I32: if (in->sub == K_SIGNED) av_movsxd_(a, r, x); else av_load_(a, 4, r, x); break;
            case AV_U8:  av_movx_(a, 0, 1, 0, r, x); break;
            case AV_U16: av_movx_(a, 0, 2, 0, r, x); break;
            case AV_I8:  av_movx_(a, 1, 1, 1, r, x); break;
            default:     av_movx_(a, 1, 2, 1, r, x); break;
            }
            av_sti_(g, in->dst, r);
            break;
        }
        av_gencast_(g, in);
        break;
    case O_LOAD:    if (!g->folded || !g->folded[i]) av_genload_(g, in); break;
    case O_STORE:   av_genstore_(g, in); break;
    case O_COPYMEM:
        av_memcpy_(g, av_addr_(g, in->a, RCX, 0), av_addr_(g, in->b, RDX, 0),
                   av_ti_(m, in->type)->size);
        break;
    case O_ALLOCA:
        av_ldi_(g, RAX, in->a);
        av_alui_(a, 0, 8, av_R_(RAX), 15);
        av_alui_(a, 4, 8, av_R_(RAX), -16);
        if (av_win_(m)) {   // a page at a time, each touched (see av_wprobe_)
            iz top = a->b->len;
            av_alui_(a, 7, 8, av_R_(RAX), 4096);
            iz done = av_jcc32_(a, CC_B);
            av_alui_(a, 5, 8, av_R_(RSP), 4096);
            av_test_(a, 4, av_M_(RSP, 0), RAX);
            av_alui_(a, 5, 8, av_R_(RAX), 4096);
            av_patch32_(a, av_jmp32_(a), top);
            av_patch32_(a, done, a->b->len);
        }
        av_alu_(a, 5, 8, RSP, av_R_(RAX));
        av_sti_(g, in->dst, RSP);
        break;
    case O_CALL:    av_gencall_(g, in, i); break;
    case O_SPSAVE:
        if (!in->sub) {
            av_sti_(g, in->dst, RSP);
            break;
        }
        av_mov_rr_(a, 8, RAX, RBP);
        for (i64 k = 0; k < in->imm; k++) av_load_(a, 8, RAX, av_M_(RAX, 0));
        if (in->sub == 2) av_load_(a, 8, RAX, av_M_(RAX, 8));
        av_sti_(g, in->dst, RAX);
        break;
    case O_ASM:     av_genasm_(g, in, i); break;
    case O_SPRESTORE:
        av_ldi_(g, RAX, in->a);
        av_mov_rr_(a, 8, RSP, RAX);
        break;
    case O_ATOMIC: av_genatomic_(g, in); break;
    case O_VASTART: {
        av_rm x = av_addr_(g, in->a, RDX, 0);
        if (av_win_(m)) {   // a pointer to the first unnamed argument's slot
            av_lea_(a, RAX, av_M_(RBP, (i32)(16 + g->vstk)));
            av_store_(a, 8, x, RAX);
            break;
        }
        av_movmi_(a, 4, x, 8*g->vgp);
        av_movmi_(a, 4, av_rmoff_(x, 4), 48 + 16*g->vfp);
        av_lea_(a, RAX, av_M_(RBP, (i32)(16 + g->vstk)));
        av_store_(a, 8, av_rmoff_(x, 8), RAX);
        av_lea_(a, RAX, av_M_(RBP, g->rsa));
        av_store_(a, 8, av_rmoff_(x, 16), RAX);
    } break;
    case O_VAARG:   av_genvaarg_(g, in); break;
    case O_JMP:     av_jumpto_(g, g->lblk[in->imm]); break;
    case O_BR: {
        i32 tb = g->lblk[in->b], fb = g->lblk[in->imm];
        if (g->fused) {
            g->fused = 0;
            av_fbranch_(g, g->fop, g->ffloat, tb, fb);
            break;
        }
        av_value *c = &f->vals[in->a];
        b32 weak = c->kind == V_SYM && ((g->m->syms[c->ref].flags & AV_WEAK)
                                         && g->m->syms[c->ref].kind == SK_UNDEF);
        if (c->kind == V_INT || (c->kind == V_SYM && !weak) || c->kind == V_SLOT) {
            av_jumpto_(g, c->kind != V_INT || c->imm ? tb : fb);
            break;
        }
        i32 sz = av_is64_(c->type) ? 8 : 4;
        av_src s = av_isrc_(g, in->a, RAX, 0);
        if (s.x.isreg) av_test_(a, sz, s.x, s.x.reg);
        else av_alui_(a, 7, sz, s.x, 0);
        if (g->blk[g->cur].next == tb) {
            av_jccto_(g, CC_E, fb);
        } else {
            av_jccto_(g, CC_NE, tb);
            av_jumpto_(g, fb);
        }
    } break;
    case O_SWITCH:  av_genswitch_(g, in); break;
    case O_RET:     av_genret_(g, in); break;
    case O_UNREACH:
        av_e1_(a, 0x0f);
        av_e1_(a, 0x0b);
        break;
    }
}

// Move incoming parameters to where the allocator put them.
static void av_genparams_(av_cg *g)
{
    av_fn *f = g->f;
    av_asm *a = &g->a;
    av_module *m = g->m;
    b32 win = av_win_(m);
    if (f->variadic && win) {   // the registers to their slots, where va_arg reads them
        for (i32 k = 0; k < 4; k++) av_store_(a, 8, av_M_(RBP, 16 + 8*k), av_wgpargs_[k]);
    } else if (f->variadic) {
        for (i32 k = 0; k < 6; k++) av_store_(a, 8, av_M_(RBP, g->rsa + 8*k), av_gpargs_[k]);
        for (i32 k = 0; k < 8; k++) av_sse_(a, 0, 0, 0x0f11, XMM0 + k, av_M_(RBP, g->rsa + 48 + 16*k));   // movups: vectors too
    }
    if (g->retmem) av_store_(a, 8, av_fb_(g, g->sretoff), win ? RCX : RDI);
    struct { i32 dst, src; } mv[16];   // 6 integer + 8 float registers + the chain
    i32 nmv = 0;
    for (i32 p = 0; p < f->nparams && win; p++) {   // Win64: pointers to copies, kept for later
        av_pabi *pa = &g->pabi[p];
        if (pa->ref && pa->reg[0] >= 0 && !f->variadic) av_store_(a, 8, av_M_(RBP, (i32)(16 + pa->stk)), pa->reg[0]);
    }
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        av_pabi *pa = &g->pabi[p];
        av_type t = f->vals[v].type;
        if (pa->ref) continue;
        if (av_isagg_(t) && win) {   // Win64: 1, 2, 4 or 8 bytes in an integer register
            i32 size = (i32)av_ti_(m, t)->size;
            if (!pa->mem && size) av_store_(a, size, av_slotrm_(g, v, 0), pa->reg[0]);
            continue;
        }
        if (av_isagg_(t)) {
            if (pa->mem) continue;
            b32 wide = av_classify_(g->m, t).wide;
            for (i32 k = 0; k < 2 && pa->reg[k] >= 0; k++) {
                av_rm d = av_slotrm_(g, v, 8*k);
                if (wide) av_sse_(a, 0, 0, 0x0f11, pa->reg[k], d);
                else if (pa->reg[k] >= XMM0) av_stf_(a, 1, d, pa->reg[k]);
                else av_store_(a, 8, d, pa->reg[k]);
            }
            continue;
        }
        if (!av_hasloc_(g, v) || pa->mem) continue;
        if (g->reg[v] < 0) {
            if (av_isvec_(t)) av_vstm_(g, av_spillrm_(g, v), pa->reg[0], av_vbytes_(t) == 32);
            else if (pa->reg[0] >= XMM0) av_stf_(a, t == AV_F64, av_spillrm_(g, v), pa->reg[0]);
            else av_store_(a, 8, av_spillrm_(g, v), pa->reg[0]);
            continue;
        }
        mv[nmv].dst = g->reg[v];
        mv[nmv].src = pa->reg[0];
        nmv++;
    }
    // parallel move between registers
    while (nmv) {
        b32 done = 0;
        for (i32 i = 0; i < nmv && !done; i++) {
            b32 blocked = 0;
            for (i32 j = 0; j < nmv; j++) {
                if (j != i && mv[j].src == mv[i].dst) blocked = 1;
            }
            if (blocked) continue;
            if (mv[i].dst != mv[i].src) {
                if (mv[i].dst >= XMM0 && mv[i].src >= XMM0) av_vmovrr_(g, mv[i].dst, mv[i].src, g->ymm);
                else if (mv[i].dst >= XMM0) av_movqx_(a, 1, mv[i].dst, av_R_(mv[i].src));
                else if (mv[i].src >= XMM0) av_movqr_(a, 1, av_R_(mv[i].dst), mv[i].src);
                else av_mov_rr_(a, 8, mv[i].dst, mv[i].src);
            }
            mv[i] = mv[--nmv];
            done = 1;
        }
        if (!done) {
            i32 tmp = mv[0].src >= XMM0 ? XMM15 : R11;
            if (tmp == XMM15) av_vmovrr_(g, XMM15, mv[0].src, g->ymm);
            else av_mov_rr_(a, 8, R11, mv[0].src);
            mv[0].src = tmp;
        }
    }
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        av_pabi *pa = &g->pabi[p];
        av_type t = f->vals[v].type;
        if (av_isagg_(t) || !pa->mem || pa->ref || !av_hasloc_(g, v)) continue;
        av_rm s = av_fb_(g, 16 + pa->stk);
        if (t == AV_F80) {   // (System V: in memory)
            av_x87op_(g, 0xdb, 5, s);
            av_x87st_(g, v);
        } else if (av_isvec_(t)) {
            if (av_vreg_in_(g, v)) av_vldm_(g, g->reg[v], s, av_vbytes_(t) == 32);
            else for (i32 h = 0; h < av_vbytes_(t) / 16; h++) {
                av_vldm_(g, XMM15, av_rmoff_(s, 16*h), 0);
                av_vst_(g, v, h, XMM15, 0);
            }
        } else if (av_isflt_(t)) {
            if (g->reg[v] >= 0) av_movf_(a, t == AV_F64, g->reg[v], s);
            else {
                av_movf_(a, t == AV_F64, XMM15, s);
                av_stf_(a, t == AV_F64, av_spillrm_(g, v), XMM15);
            }
        } else if (g->reg[v] >= 0) {
            av_load_(a, 8, g->reg[v], s);
        } else {
            av_load_(a, 8, RAX, s);
            av_store_(a, 8, av_spillrm_(g, v), RAX);
        }
    }
    for (i32 p = 0; p < f->nparams && win; p++) {   // Win64: copies of what came by reference
        i32 v = f->params[p];
        av_pabi *pa = &g->pabi[p];
        av_type t = f->vals[v].type;
        if (!pa->ref) continue;
        av_load_(a, 8, R11, av_M_(RBP, (i32)(16 + pa->stk)));
        if (t == AV_F80) {
            if (!av_hasloc_(g, v)) continue;
            av_x87op_(g, 0xdb, 5, av_M_(R11, 0));
            av_x87st_(g, v);
        } else {
            av_memcpy_(g, av_slotrm_(g, v, 0), av_M_(R11, 0), av_ti_(m, t)->size);
        }
    }
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        av_type t = f->vals[v].type;
        if (!av_issmall_(t) || !av_hasloc_(g, v)) continue;
        if (g->reg[v] >= 0) av_canonr_(g, g->reg[v], t);
        else {
            av_load_(a, 8, RAX, av_spillrm_(g, v));
            av_canonr_(g, RAX, t);
            av_store_(a, 8, av_spillrm_(g, v), RAX);
        }
    }
    (void)m;
}

// ----------------------------------------------------------------------
// 128-bit integers
// ----------------------------------------------------------------------
//
// I128 values are split into two I64 halves before anything else sees
// the function. Addition, logic, shifts and comparisons expand inline
// (mul uses the high half of a 64-bit multiply); division and float
// conversions call the libgcc helpers (__divti3 and friends, found in
// libgcc_s). Parameters, returns and call arguments travel as a 16-byte
// aligned pair of eightbytes, which is how the ABI passes __int128.

typedef struct {
    av_fn  *f;
    av_ins *ni; i32 n, c;
    i32    *lo, *hi;   // halves of the original I128 values
    u8     *was;       // I128 parameters (now pairs in memory)
    i32     nv0;
    av_type t128;
    av_ins  cur;       // the instruction being lowered (for its location)
} av_l128;

static i32 av_lemit_(av_l128 *L, u8 op, u8 sub, av_type t, i32 a, i32 b)
{
    av_fn *f = L->f;
    i32 d = 0;
    if (op != O_STORE && op != O_RET && op != O_BR && t != AV_VOID) d = av_newval_(f, t, V_REG);
    GROW(f->m, L->ni, L->n, L->c, L->n + 1);
    av_ins *in = &L->ni[L->n++];
    *in = L->cur;
    in->op = op;
    in->sub = sub;
    in->type = t;
    in->dst = d;
    in->a = a;
    in->b = b;
    in->imm = 0;
    in->idx = 0;
    in->scale = 0;
    return d;
}

static i32 av_lbin_(av_l128 *L, u8 op, i32 a, i32 b) { return av_lemit_(L, O_BIN, op, AV_I64, a, b); }
static i32 av_lk_(av_l128 *L, i64 v) { return av_intval_(L->f, AV_I64, v); }

static void av_lcopy_(av_l128 *L, i32 d, i32 s)
{
    i32 r = av_lemit_(L, O_COPY, 0, AV_VOID, s, 0);
    (void)r;
    av_ins *in = &L->ni[L->n - 1];
    in->type = L->f->vals[d].type;
    in->dst = d;
}

// the halves of a value: constants sign-extend
static void av_lhalves_(av_l128 *L, i32 v, i32 *lo, i32 *hi)
{
    av_fn *f = L->f;
    av_value *x = &f->vals[v];
    if (x->kind == V_INT) {
        i64 k = x->imm;
        *lo = av_lk_(L, k);
        *hi = av_lk_(L, k < 0 ? -1 : 0);
        return;
    }
    if (v < L->nv0 && !L->lo[v]) {
        L->lo[v] = av_newval_(f, AV_I64, V_REG);
        L->hi[v] = av_newval_(f, AV_I64, V_REG);
    }
    *lo = L->lo[v];
    *hi = L->hi[v];
}

static void av_lset_(av_l128 *L, i32 d, i32 lo, i32 hi)
{
    i32 dl, dh;
    av_lhalves_(L, d, &dl, &dh);
    av_lcopy_(L, dl, lo);
    av_lcopy_(L, dh, hi);
}

static i32 av_lslot_(av_l128 *L)
{
    av_fn *f = L->f;
    i32 s = av_newval_(f, L->t128, V_SLOT);
    f->vals[s].ref = av_newslot_(f, L->t128);
    return s;
}

static i32 av_lplus8_(av_l128 *L, i32 addr)
{
    av_fn *f = L->f;
    av_value *x = &f->vals[addr];
    if (x->kind == V_SLOT || x->kind == V_SYM) {
        i32 r = av_newval_(f, AV_PTR, f->vals[addr].kind);
        f->vals[r].ref = f->vals[addr].ref;
        f->vals[r].imm = f->vals[addr].imm + 8;
        return r;
    }
    return av_lemit_(L, O_BIN, B_ADD, AV_PTR, addr, av_lk_(L, 8));
}

// a pair packed into a new 16-byte stack value, for calls and returns
static i32 av_lpack_(av_l128 *L, i32 lo, i32 hi)
{
    i32 s = av_lslot_(L);
    av_lemit_(L, O_STORE, 0, AV_I64, s, lo);
    av_lemit_(L, O_STORE, 0, AV_I64, av_lplus8_(L, s), hi);
    return s;
}

static void av_lunpack_(av_l128 *L, i32 addr, i32 *lo, i32 *hi)
{
    *lo = av_lemit_(L, O_LOAD, 0, AV_I64, addr, 0);
    *hi = av_lemit_(L, O_LOAD, 0, AV_I64, av_lplus8_(L, addr), 0);
}

static i32 av_lcall_(av_l128 *L, char const *name, av_type ret, i32 n, i32 const *args)
{
    av_fn *f = L->f;
    i32 c = av_newval_(f, AV_PTR, V_SYM);
    f->vals[c].ref = av_intern_(f->m, av_cstr_(name));
    f->m->syms[f->vals[c].ref].used = 1;
    GROW(f->m, f->pool, f->npool, f->cpool, f->npool + n);
    i32 start = f->npool;
    for (i32 i = 0; i < n; i++) f->pool[f->npool++] = args[i];
    i32 r = 0;
    if (av_isagg_(ret)) {
        r = av_lslot_(L);
    } else if (ret != AV_VOID) {
        r = av_newval_(f, ret, V_REG);
    }
    GROW(f->m, L->ni, L->n, L->c, L->n + 1);
    av_ins *in = &L->ni[L->n++];
    *in = L->cur;
    in->op = O_CALL;
    in->sub = 0;
    in->type = ret;
    in->dst = r;
    in->a = c;
    in->b = start;
    in->imm = n;
    in->idx = 0;   // no static chain
    in->scale = in->alias = 0;
    return r;
}

// select by a mask that is all ones or all zeros: m ? x : y
static i32 av_lsel_(av_l128 *L, i32 m, i32 x, i32 y)
{
    i32 nm = av_lemit_(L, O_UN, U_NOT, AV_I64, m, 0);
    return av_lbin_(L, B_OR, av_lbin_(L, B_AND, m, x), av_lbin_(L, B_AND, nm, y));
}

static void av_lshift_(av_l128 *L, u8 op, i32 alo, i32 ahi, i32 cnt, i32 *rlo, i32 *rhi)
{
    // count mod 128; within a half by count mod 64, then the halves move
    // when bit 6 is set. (x >> 1) >> (63 - s) is x >> (64 - s), and 0 for
    // s = 0, without a 64-bit shift.
    i32 s = av_lbin_(L, B_AND, cnt, av_lk_(L, 63));
    i32 rs = av_lbin_(L, B_SUB, av_lk_(L, 63), s);
    i32 big = av_lemit_(L, O_UN, U_NEG, AV_I64,
                        av_lbin_(L, B_AND, av_lbin_(L, B_USHR, cnt, av_lk_(L, 6)), av_lk_(L, 1)), 0);
    if (op == B_SHL) {
        i32 h = av_lbin_(L, B_OR, av_lbin_(L, B_SHL, ahi, s),
                         av_lbin_(L, B_USHR, av_lbin_(L, B_USHR, alo, av_lk_(L, 1)), rs));
        i32 l = av_lbin_(L, B_SHL, alo, s);
        *rhi = av_lsel_(L, big, l, h);
        *rlo = av_lsel_(L, big, av_lk_(L, 0), l);
    } else {
        i32 l = av_lbin_(L, B_OR, av_lbin_(L, B_USHR, alo, s),
                         av_lbin_(L, B_SHL, av_lbin_(L, B_SHL, ahi, av_lk_(L, 1)), rs));
        i32 h = av_lbin_(L, op, ahi, s);
        i32 fill = op == B_SHR ? av_lbin_(L, B_SHR, ahi, av_lk_(L, 63)) : av_lk_(L, 0);
        *rlo = av_lsel_(L, big, h, l);
        *rhi = av_lsel_(L, big, fill, h);
    }
}

// convert an I128 operand of an instruction to the cast's target
static b32 av_l128ins_(av_l128 *L, av_ins *in)
{
    av_fn *f = L->f;
    av_module *m = f->m;
    av_type I = AV_I128;
    #define TY(v) ((v) < L->nv0 && L->was[v] ? AV_I128 : f->vals[v].type)
    switch (in->op) {
    case O_COPY:
        if (TY(in->dst) != I) return 0;
        {
            i32 l, h;
            av_lhalves_(L, in->a, &l, &h);
            av_lset_(L, in->dst, l, h);
        }
        return 1;
    case O_BIN: {
        if (in->type != I) {
            if (TY(in->b) == I && (in->sub == B_SHL || in->sub == B_SHR || in->sub == B_USHR)) {
                i32 l, h;
                av_lhalves_(L, in->b, &l, &h);
                av_ins c = *in;
                c.b = l;
                GROW(m, L->ni, L->n, L->c, L->n + 1);
                L->ni[L->n++] = c;
                return 1;
            }
            return 0;
        }
        i32 al, ah, bl = 0, bh = 0, rl, rh;
        av_lhalves_(L, in->a, &al, &ah);
        b32 shift = in->sub == B_SHL || in->sub == B_SHR || in->sub == B_USHR;
        if (shift) {
            i32 c = in->b;
            if (TY(c) == I) av_lhalves_(L, c, &bl, &bh);
            else bl = TY(c) == AV_I64 || TY(c) == AV_PTR ? c : av_lemit_(L, O_CAST, K_UNSIGNED, AV_I64, c, 0);
        } else {
            av_lhalves_(L, in->b, &bl, &bh);
        }
        switch (in->sub) {
        case B_ADD:
            rl = av_lbin_(L, B_ADD, al, bl);
            rh = av_lbin_(L, B_ADD, av_lbin_(L, B_ADD, ah, bh),
                          av_lemit_(L, O_CAST, K_UNSIGNED, AV_I64, av_lemit_(L, O_CMP, AV_ULT, AV_I32, rl, al), 0));
            break;
        case B_SUB:
            rl = av_lbin_(L, B_SUB, al, bl);
            rh = av_lbin_(L, B_SUB, av_lbin_(L, B_SUB, ah, bh),
                          av_lemit_(L, O_CAST, K_UNSIGNED, AV_I64, av_lemit_(L, O_CMP, AV_ULT, AV_I32, al, bl), 0));
            break;
        case B_AND: case B_OR: case B_XOR:
            rl = av_lbin_(L, in->sub, al, bl);
            rh = av_lbin_(L, in->sub, ah, bh);
            break;
        case B_MUL:
            rl = av_lbin_(L, B_MUL, al, bl);
            rh = av_lbin_(L, B_ADD, av_lbin_(L, B_UMULH, al, bl),
                          av_lbin_(L, B_ADD, av_lbin_(L, B_MUL, al, bh), av_lbin_(L, B_MUL, ah, bl)));
            break;
        case B_SHL: case B_SHR: case B_USHR:
            av_lshift_(L, in->sub, al, ah, bl, &rl, &rh);
            break;
        default: {
            static char const *fn[] = {"__divti3", "__udivti3", "__modti3", "__umodti3"};
            i32 k = in->sub == B_DIV ? 0 : in->sub == B_UDIV ? 1 : in->sub == B_REM ? 2 : 3;
            i32 args[2] = {av_lpack_(L, al, ah), av_lpack_(L, bl, bh)};
            i32 r = av_lcall_(L, fn[k], L->t128, 2, args);
            av_lunpack_(L, r, &rl, &rh);
        }
        }
        av_lset_(L, in->dst, rl, rh);
        return 1;
    }
    case O_UN: {
        if (in->type != I) return 0;
        i32 al, ah, rl, rh;
        av_lhalves_(L, in->a, &al, &ah);
        if (in->sub == U_NOT) {
            rl = av_lemit_(L, O_UN, U_NOT, AV_I64, al, 0);
            rh = av_lemit_(L, O_UN, U_NOT, AV_I64, ah, 0);
        } else {
            rl = av_lemit_(L, O_UN, U_NEG, AV_I64, al, 0);
            i32 nz = av_lemit_(L, O_CAST, K_UNSIGNED, AV_I64, av_lemit_(L, O_CMP, AV_NE, AV_I32, al, av_lk_(L, 0)), 0);
            rh = av_lbin_(L, B_SUB, av_lemit_(L, O_UN, U_NEG, AV_I64, ah, 0), nz);
        }
        av_lset_(L, in->dst, rl, rh);
        return 1;
    }
    case O_CMP: {
        if (TY(in->a) != I) return 0;
        i32 al, ah, bl, bh, r;
        av_lhalves_(L, in->a, &al, &ah);
        av_lhalves_(L, in->b, &bl, &bh);
        if (in->sub == AV_EQ || in->sub == AV_NE) {
            i32 x = av_lbin_(L, B_OR, av_lbin_(L, B_XOR, al, bl), av_lbin_(L, B_XOR, ah, bh));
            r = av_lemit_(L, O_CMP, in->sub, AV_I32, x, av_lk_(L, 0));
        } else {
            // the high halves decide unless equal; then the low ones, unsigned
            static const u8 lowop[] = {0, 0, AV_ULT, AV_ULE, AV_UGT, AV_UGE, AV_ULT, AV_ULE, AV_UGT, AV_UGE};
            static const u8 strict[] = {0, 0, AV_LT, AV_LT, AV_GT, AV_GT, AV_ULT, AV_ULT, AV_UGT, AV_UGT};
            i32 hs = av_lemit_(L, O_CMP, strict[in->sub], AV_I32, ah, bh);
            i32 he = av_lemit_(L, O_CMP, AV_EQ, AV_I32, ah, bh);
            i32 lc = av_lemit_(L, O_CMP, lowop[in->sub], AV_I32, al, bl);
            r = av_lemit_(L, O_BIN, B_OR, AV_I32, hs, av_lemit_(L, O_BIN, B_AND, AV_I32, he, lc));
        }
        av_lcopy_(L, in->dst, r);
        return 1;
    }
    case O_CAST: {
        av_type from = TY(in->a), to = in->type;
        if (from != I && to != I) return 0;
        b32 uns = in->sub == K_UNSIGNED;
        if (from == I && to == I) {
            i32 l, h;
            av_lhalves_(L, in->a, &l, &h);
            av_lset_(L, in->dst, l, h);
            return 1;
        }
        if (to == I) {
            i32 l, h;
            if (av_isfp_(from)) {
                char const *fn = from == AV_F32 ? (uns ? "__fixunssfti" : "__fixsfti")
                               : from == AV_F64 ? (uns ? "__fixunsdfti" : "__fixdfti")
                               : (uns ? "__fixunsxfti" : "__fixxfti");
                i32 r = av_lcall_(L, fn, L->t128, 1, &in->a);
                av_lunpack_(L, r, &l, &h);
            } else {
                l = from == AV_I64 || from == AV_PTR ? in->a : av_lemit_(L, O_CAST, in->sub, AV_I64, in->a, 0);
                if (uns) h = av_lk_(L, 0);
                else h = av_lbin_(L, B_SHR, l, av_lk_(L, 63));
            }
            av_lset_(L, in->dst, l, h);
            return 1;
        }
        i32 l, h, r;
        av_lhalves_(L, in->a, &l, &h);
        if (av_isfp_(to)) {
            char const *fn = to == AV_F32 ? (uns ? "__floatuntisf" : "__floattisf")
                           : to == AV_F64 ? (uns ? "__floatuntidf" : "__floattidf")
                           : (uns ? "__floatuntixf" : "__floattixf");
            i32 arg = av_lpack_(L, l, h);
            r = av_lcall_(L, fn, to, 1, &arg);
        } else {
            r = to == AV_I64 || to == AV_PTR ? l : av_lemit_(L, O_CAST, K_SIGNED, to, l, 0);
        }
        av_lcopy_(L, in->dst, r);
        return 1;
    }
    case O_LOAD: {
        if (in->type != I) return 0;
        i32 l, h;
        av_lunpack_(L, in->a, &l, &h);
        if (in->sub) {
            L->ni[L->n - 1].sub = 1;
            L->ni[L->n - 2].sub = 1;
        }
        av_lset_(L, in->dst, l, h);
        return 1;
    }
    case O_STORE: {
        if (TY(in->b) != I) return 0;
        i32 l, h;
        av_lhalves_(L, in->b, &l, &h);
        av_lemit_(L, O_STORE, in->sub, AV_I64, in->a, l);
        av_lemit_(L, O_STORE, in->sub, AV_I64, av_lplus8_(L, in->a), h);
        return 1;
    }
    case O_RET: {
        if (!in->a || TY(in->a) != I) return 0;
        i32 l, h;
        av_lhalves_(L, in->a, &l, &h);
        i32 s = av_lpack_(L, l, h);
        GROW(m, L->ni, L->n, L->c, L->n + 1);
        av_ins *r = &L->ni[L->n++];
        *r = *in;
        r->type = L->t128;
        r->a = s;
        return 1;
    }
    case O_BR: {
        if (TY(in->a) != I) return 0;
        i32 l, h;
        av_lhalves_(L, in->a, &l, &h);
        i32 x = av_lbin_(L, B_OR, l, h);
        GROW(m, L->ni, L->n, L->c, L->n + 1);
        av_ins *r = &L->ni[L->n++];
        *r = *in;
        r->a = x;
        return 1;
    }
    case O_CALL: {
        b32 any = in->dst && TY(in->dst) == I;
        for (i64 k = 0; k < in->imm; k++) any |= TY(f->pool[in->b + k]) == I;
        if (!any) return 0;
        GROW(m, f->pool, f->npool, f->cpool, f->npool + (i32)in->imm);
        i32 start = f->npool;
        for (i64 k = 0; k < in->imm; k++) {
            i32 v = (i32)f->pool[in->b + k];
            if (TY(v) == I) {
                i32 l, h;
                av_lhalves_(L, v, &l, &h);
                v = av_lpack_(L, l, h);
            }
            f->pool[f->npool++] = v;
        }
        av_ins c = *in;
        c.b = start;
        i32 d = in->dst;
        if (d && TY(d) == I) {
            c.dst = av_lslot_(L);
            c.type = L->t128;
        }
        GROW(m, L->ni, L->n, L->c, L->n + 1);
        L->ni[L->n++] = c;
        if (d && TY(d) == I) {
            i32 l, h;
            av_lunpack_(L, c.dst, &l, &h);
            av_lset_(L, d, l, h);
        }
        return 1;
    }
    case O_SWITCH: case O_VAARG: case O_ASM:
        if ((in->op == O_SWITCH && TY(in->a) == I) || (in->op == O_VAARG && in->type == I)) {
            av_ferr_(f, "128-bit values are not supported in %s",
                     in->op == O_SWITCH ? "switch" : "av_vaarg");
            return 1;
        }
        return 0;
    }
    #undef TY
    return 0;
}

// Vector operations the code generator does not do itself (av_vnative_)
// become the same operation on each lane: the lanes taken out, the scalar
// operation, the lanes put back. Shifts give 0 (shr: the sign) for counts
// of the lane width or more, and treat lanes as unsigned where asked.
static i32 av_lvop_(av_l128 *L, u8 sub, av_type t, i32 a, i32 b, i64 imm)
{
    i32 r = av_lemit_(L, O_VOP, sub, t, a, b);
    L->ni[L->n - 1].imm = imm;
    return r;
}

static void av_lowervec_(av_fn *f)
{
    av_module *m = f->m;
    b32 any = 0;
    for (i32 i = 0; i < f->nins && !any; i++) any = f->ins[i].op == O_VOP && !av_vnative_(m, &f->ins[i], f);
    if (!any) return;
    av_l128 L = {0};
    L.f = f;
    L.c = f->nins + 16;
    L.ni = NEW(m, L.c, av_ins);
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        L.cur = *in;
        if (in->op == O_LABEL) f->lbl[in->imm] = L.n;
        if (in->op != O_VOP || av_vnative_(m, in, f)) {
            GROW(m, L.ni, L.n, L.c, L.n + 1);
            L.ni[L.n++] = *in;
            continue;
        }
        av_ins c = *in;
        av_type t = c.type, e = av_vlane_(t);
        av_type st = f->vals[c.a].type, se = av_vlane_(st);
        i32 n = av_vcount_(t), ls = av_lsize_(e);
        u8 zero[32] = {0};
        i32 acc = av_vconst_(f, t, zero);
        av_type ct = c.b ? f->vals[c.b].type : AV_VOID;
        b32 scount = c.b && !av_isvec_(ct);   // a shift count for every lane
        for (i32 k = 0; k < n; k++) {
            i32 x = av_lvop_(&L, VO_LANE, se, c.a, 0, k), y = 0, r;
            if (c.b && !scount) y = av_lvop_(&L, VO_LANE, av_vlane_(ct), c.b, 0, k);
            if (scount) y = c.b;
            switch (c.sub) {
            case VO_SHL: case VO_SHR: case VO_USHR: {
                av_type w = ls == 8 ? AV_I64 : AV_I32;
                // the count as unsigned, compared with the width
                i32 cnt = av_lemit_(&L, O_CAST, K_UNSIGNED, AV_I64, y, 0);
                i32 wide = av_lemit_(&L, O_CAST, c.sub == VO_SHR ? K_SIGNED : K_UNSIGNED, w,
                                     ls < 4 && c.sub == VO_USHR ? av_lemit_(&L, O_CAST, K_BITS, ls == 1 ? AV_U8 : AV_U16, x, 0) : x, 0);
                i32 wk = av_intval_(f, AV_I64, 8*ls);
                i32 inr = av_lemit_(&L, O_CMP, AV_ULT, AV_I64, cnt, wk);
                L.ni[L.n - 1].type = AV_I64;
                i32 c1 = av_lemit_(&L, O_CAST, K_UNSIGNED, w, cnt, 0);
                if (c.sub == VO_SHR) {   // a count of the width or more: width - 1
                    i32 wm = av_intval_(f, w, 8*ls - 1);
                    i32 sel = av_lemit_(&L, O_SELECT, 0, w, c1, wm);
                    L.ni[L.n - 1].idx = inr;
                    r = av_lemit_(&L, O_BIN, B_SHR, w, wide, sel);
                } else {
                    i32 sh = av_lemit_(&L, O_BIN, c.sub == VO_SHL ? B_SHL : B_USHR, w, wide, c1);
                    r = av_lemit_(&L, O_SELECT, 0, w, sh, av_intval_(f, w, 0));
                    L.ni[L.n - 1].idx = inr;
                }
            } break;
            case VO_UDIV: case VO_UREM:
                if (e == AV_I8 || e == AV_I16) {   // unsigned in the lane's width
                    av_type ue = e == AV_I8 ? AV_U8 : AV_U16;
                    x = av_lemit_(&L, O_CAST, K_BITS, ue, x, 0);
                    y = av_lemit_(&L, O_CAST, K_BITS, ue, y, 0);
                    r = av_lemit_(&L, O_BIN, c.sub == VO_UDIV ? B_DIV : B_REM, ue, x, y);
                    break;
                }
                r = av_lemit_(&L, O_BIN, c.sub, e, x, y);
                break;
            case VO_ADD: case VO_SUB: case VO_MUL: case VO_DIV: case VO_REM:
            case VO_AND: case VO_OR: case VO_XOR:
                r = av_lemit_(&L, O_BIN, c.sub, e, x, y);
                break;
            case VO_MIN: case VO_MAX: case VO_UMIN: case VO_UMAX: {
                b32 mx = c.sub == VO_MAX || c.sub == VO_UMAX, uns = c.sub >= VO_UMIN;
                i32 cc = av_lemit_(&L, O_CMP, (u8)(mx ? (uns ? AV_UGT : AV_GT) : (uns ? AV_ULT : AV_LT)), AV_I32, x, y);
                L.ni[L.n - 1].type = e;
                r = av_lemit_(&L, O_SELECT, 0, e, x, y);
                L.ni[L.n - 1].idx = cc;
            } break;
            case VO_FLOOR: case VO_CEIL: case VO_TRUNC: case VO_ROUND: case VO_RINT:
                r = av_lemit_(&L, O_UN, (u8)(U_FLOOR + c.sub - VO_FLOOR), e, x, 0);
                f->hascpuops = 1;
                break;
            case VO_FMA: {
                i32 z = av_lvop_(&L, VO_LANE, e, c.idx, 0, k);
                r = av_lemit_(&L, O_BIN, B_FMA, e, x, y);
                L.ni[L.n - 1].idx = z;
                f->hascpuops = 1;
            } break;
            case VO_CMP: {
                i32 cc = av_lemit_(&L, O_CMP, (u8)c.imm, AV_I32, x, y);
                L.ni[L.n - 1].type = se;
                r = av_lemit_(&L, O_UN, U_NEG, e, av_lemit_(&L, O_CAST, K_SIGNED, e, cc, 0), 0);
            } break;
            case VO_CVT:
                r = av_lemit_(&L, O_CAST, (u8)c.imm, e, x, 0);
                break;
            default:
                r = x;
                break;
            }
            acc = av_lvop_(&L, VO_SETLANE, t, acc, r, k);
        }
        av_lcopy_(&L, c.dst, acc);
    }
    f->ins = L.ni;
    f->nins = L.n;
    f->cins = L.c;
}

// Operations the CPU lacks (av_cpu) become code it has, or calls to
// libm: popcount in parallel bit sums, floor and the like without SSE4.1,
// fma without FMA, and every float operation on F80.
static void av_lowercpu_(av_fn *f)
{
    av_module *m = f->m;
    i32 cpu = m->target == AV_AARCH64 ? ~0 : m->cpu;   // AArch64 has them all
    b32 any = 0;
    for (i32 i = 0; i < f->nins && !any; i++) {
        av_ins *in = &f->ins[i];
        if (in->op != O_UN && in->op != O_BIN) continue;
        if (in->sub == U_POPCNT) any = !(cpu & AV_POPCNT);
        else if (in->sub >= U_SQRT && in->type == AV_F80) any = 1;
        else if (in->sub >= U_FLOOR && in->sub <= U_RINT) any = !(cpu & AV_SSE41);
        else if (in->sub == B_FMA) any = !(cpu & AV_FMA);
    }
    if (!any) return;
    av_l128 L = {0};
    L.f = f;
    L.c = f->nins + 16;
    L.ni = NEW(m, L.c, av_ins);
    static char const *const libm[] = {
        "sqrt", "fabs", "floor", "ceil", "trunc", "round", "rint", "fmin", "fmax", "copysign", "fma",
    };
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        L.cur = *in;
        if (in->op == O_LABEL) f->lbl[in->imm] = L.n;
        b32 done = 0;
        if (in->op == O_UN && in->sub == U_POPCNT && !(cpu & AV_POPCNT)) {
            av_type t = in->type;   // in parallel: 2, 4, 8 bits, then a multiply
            u64 m1 = 0x5555555555555555u, m2 = 0x3333333333333333u, m4 = 0x0f0f0f0f0f0f0f0fu, h = 0x0101010101010101u;
            if (t == AV_I32) { m1 &= 0xffffffffu; m2 &= 0xffffffffu; m4 &= 0xffffffffu; h &= 0xffffffffu; }
            #define K(c) av_intval_(f, t, (i64)(c))
            i32 v = in->a;
            v = av_lemit_(&L, O_BIN, B_SUB, t, v, av_lemit_(&L, O_BIN, B_AND, t, av_lemit_(&L, O_BIN, B_USHR, t, v, K(1)), K(m1)));
            v = av_lemit_(&L, O_BIN, B_ADD, t, av_lemit_(&L, O_BIN, B_AND, t, v, K(m2)),
                          av_lemit_(&L, O_BIN, B_AND, t, av_lemit_(&L, O_BIN, B_USHR, t, v, K(2)), K(m2)));
            v = av_lemit_(&L, O_BIN, B_AND, t, av_lemit_(&L, O_BIN, B_ADD, t, v, av_lemit_(&L, O_BIN, B_USHR, t, v, K(4))), K(m4));
            v = av_lemit_(&L, O_BIN, B_USHR, t, av_lemit_(&L, O_BIN, B_MUL, t, v, K(h)), K(t == AV_I64 ? 56 : 24));
            #undef K
            av_lcopy_(&L, in->dst, v);
            done = 1;
        } else if ((in->op == O_UN || in->op == O_BIN) && in->sub >= U_SQRT && av_isfp_(in->type)) {
            b32 call = in->type == AV_F80 || (in->sub >= U_FLOOR && in->sub <= U_RINT && !(cpu & AV_SSE41))
                    || (in->sub == B_FMA && !(cpu & AV_FMA));
            if (call) {
                char nm[16];
                av_str base = av_cstr_(libm[in->sub - U_SQRT]);
                av_cpy_(nm, base.data, base.len);
                nm[base.len] = in->type == AV_F32 ? 'f' : in->type == AV_F80 ? 'l' : 0;
                nm[base.len + 1] = 0;
                i32 args[3] = {in->a, in->b, in->idx};
                i32 n = in->op == O_UN ? 1 : in->sub == B_FMA ? 3 : 2;
                av_ins keep = *in;
                i32 r = av_lcall_(&L, nm, keep.type, n, args);
                av_lcopy_(&L, keep.dst, r);
                done = 1;
            }
        }
        if (!done) {
            GROW(m, L.ni, L.n, L.c, L.n + 1);
            L.ni[L.n++] = f->ins[i];
        }
    }
    f->ins = L.ni;
    f->nins = L.n;
}

static void av_lower128_(av_fn *f)
{
    av_module *m = f->m;
    av_l128 L = {0};
    L.f = f;
    L.nv0 = f->nvals;
    L.lo = NEW(m, f->nvals, i32);
    L.hi = NEW(m, f->nvals, i32);
    L.was = NEW(m, f->nvals, u8);
    av_type i64x2[2] = {AV_I64, AV_I64};
    // (Win64 returns __int128 in xmm0, as a vector)
    L.t128 = av_win_(m) ? av_vector(m, AV_I64, 2) : av_aligned(m, av_struct(m, 2, i64x2), 16);
    L.c = f->nins * 2 + 16;
    L.ni = NEW(m, L.c, av_ins);
    // parameters arrive as a 16-byte pair in memory or two registers
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        if (f->vals[v].type != AV_I128) continue;
        i32 l, h;
        av_lhalves_(&L, v, &l, &h);
        L.was[v] = 1;
        f->vals[v].kind = V_SLOT;
        f->vals[v].type = L.t128;
        f->vals[v].ref = av_newslot_(f, L.t128);
        f->slots[f->vals[v].ref].param = p + 1;
        i32 rl, rh;
        av_lunpack_(&L, v, &rl, &rh);
        av_lcopy_(&L, l, rl);
        av_lcopy_(&L, h, rh);
    }
    if (f->ret == AV_I128) f->ret = L.t128;
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        L.cur = *in;
        if (in->op == O_LABEL) f->lbl[in->imm] = L.n;
        if (!av_l128ins_(&L, in)) {
            GROW(m, L.ni, L.n, L.c, L.n + 1);
            L.ni[L.n++] = f->ins[i];
        }
    }
    f->ins = L.ni;
    f->nins = L.n;
    f->cins = L.c;
}

// ----------------------------------------------------------------------
// Inlining
// ----------------------------------------------------------------------
//
// Calls to small functions of the module are replaced by a copy of the
// callee: its values and stack slots renumbered into the caller,
// parameters assigned from the arguments, returns turned into a copy of
// the result and a jump past the call. Only callees with scalar
// parameters and results and none of varargs, alloca, inline assembly,
// a static chain or 128-bit lowering are copied; the copy is not inlined
// into again (no recursion). Functions are done callees first, so what is
// copied is already inlined into and optimized.

static b32 av_inlinable_(av_module *m, av_fn *g, i32 force)   // force: 1 called once, 2 AV_INLINE
{
    if (g->variadic || g->hasasm || g->hasasmgoto || g->has128) return 0;
    if (g->ret == AV_F80 || g->ret == AV_VALIST) return 0;
    for (i32 p = 0; p < g->nparams; p++) {   // aggregates arrive in stack slots: copies
        av_value *v = &g->vals[g->params[p]];
        b32 agg = v->kind == V_SLOT && av_isagg_(v->type) && v->type != AV_VALIST;
        if ((v->kind != V_REG && !agg) || (v->flags & VF_CHAIN) || v->type == AV_F80) return 0;
    }
    i32 n = 0;
    for (i32 i = 0; i < g->nins; i++) {
        av_ins *in = &g->ins[i];
        switch (in->op) {
        case O_ALLOCA: case O_VASTART: case O_VAARG: case O_SPSAVE: case O_SPRESTORE: case O_ASM:
            return 0;
        case O_CALL:
            if (in->idx) return 0;   // a static chain
            break;
        }
        n += in->op != O_LABEL;
    }
    return n <= (force > 1 ? 20000 : force ? 2000 : m->opt >= 2 ? 40 : 12);
}

// The address (PTR) of the stack slot holding aggregate value v.
static i32 av_slotaddr_(av_fn *f, i32 v)
{
    i32 r = av_newval_(f, AV_PTR, V_SLOT);
    f->vals[r].ref = f->vals[v].ref;
    f->vals[r].imm = f->vals[v].imm;
    return r;
}

static void av_inline_(av_module *m, av_fn *f)
{
    i32 nins0 = f->nins;
    av_ins *old = f->ins;
    i32 cnew = nins0 + 64;
    av_ins *ni = NEW(m, cnew, av_ins);
    i32 nn = 0, grown = 0;
    for (i32 i = 0; i < nins0; i++) {
        av_ins call = old[i];
        av_fn *g = 0;
        if (call.op == O_CALL && f->vals[call.a].kind == V_SYM && !f->vals[call.a].imm && !call.idx) {
            av_symbol *s = &m->syms[f->vals[call.a].ref];
            b32 always = (s->flags & AV_INLINE) != 0;   // always_inline: large too
            b32 force = always || (m->once && m->once[f->vals[call.a].ref]);
            if (s->kind == SK_FUNC && s->fn && s->fn != f && !(s->flags & AV_NOINLINE)
                    && s->fn->nparams == call.imm && av_inlinable_(m, s->fn, force + always)
                    && (grown < 4000 || (always && grown < 60000))) {
                g = s->fn;
                for (i32 p = 0; p < g->nparams; p++) {
                    av_value *x = &f->vals[(i32)f->pool[call.b + p]];
                    if (x->type != g->vals[g->params[p]].type || (av_isagg_(x->type) && x->kind != V_SLOT)) g = 0;
                    if (!g) break;
                }
                if (g && call.dst && (f->vals[call.dst].type != g->ret
                        || (av_isagg_(g->ret) && f->vals[call.dst].kind != V_SLOT))) g = 0;
            }
        }
        if (!g) {
            GROW(m, ni, nn, cnew, nn + 1);
            ni[nn++] = call;
            continue;
        }
        // renumber the callee's values, slots and labels
        i32 *vmap = NEW(m, g->nvals, i32), *lmap = NEW(m, g->nlbls + 1, i32), *smap = NEW(m, g->nslots + 1, i32);
        for (i32 s2 = 0; s2 < g->nslots; s2++) {
            av_slot *sl = PUSH(m, f->slots, f->nslots, f->cslots);
            *sl = g->slots[s2];
            sl->param = 0;
            smap[s2] = f->nslots - 1;
        }
        for (i32 v = 1; v < g->nvals; v++) {
            av_value x = g->vals[v];
            i32 nv = av_newval_(f, x.type, x.kind);
            f->vals[nv] = x;
            f->vals[nv].flags &= (u8)~(VF_PARAM | VF_NAMED | VF_DBG);
            if (x.kind == V_SLOT) f->vals[nv].ref = smap[x.ref];
            vmap[v] = nv;
        }
        for (i32 l = 0; l < g->nlbls; l++) lmap[l] = av_newlbl_(f);
        for (i32 l = 0; l < g->nlbls; l++) if (av_iscold_(g, l)) av_setcold_(f, lmap[l]);
        i32 cont = av_newlbl_(f);
        av_ins base = call;   // location of the call
        // parameters from the arguments
        for (i32 p = 0; p < g->nparams; p++) {
            GROW(m, ni, nn, cnew, nn + 1);
            av_ins *c = &ni[nn++];
            av_zero_(c, (iz)sizeof(*c));
            c->op = O_COPY;
            c->dst = vmap[g->params[p]];
            c->a = (i32)f->pool[call.b + p];
            c->type = f->vals[c->dst].type;
            c->line = base.line;
            c->file = base.file;
            if (av_isagg_(c->type)) {   // an aggregate: its bytes into the callee's slot
                i32 da = av_slotaddr_(f, c->dst), sa = av_slotaddr_(f, (i32)f->pool[call.b + p]);
                c = &ni[nn - 1];
                c->op = O_COPYMEM;
                c->a = da;
                c->b = sa;
                c->dst = 0;
            }
        }
        // the entry block of the callee has no label: it follows directly
        for (i32 k = 0; k < g->nins; k++) {
            av_ins in = g->ins[k];
            if (in.dst) in.dst = vmap[in.dst];
            if (in.a && in.op != O_LABEL && in.op != O_JMP) in.a = vmap[in.a];
            if (in.idx) in.idx = vmap[in.idx];
            switch (in.op) {
            case O_LABEL: case O_JMP:
                in.imm = lmap[in.imm];
                break;
            case O_BR:
                in.b = lmap[in.b];
                in.imm = lmap[in.imm];
                break;
            case O_BIN: case O_CMP: case O_STORE: case O_COPYMEM: case O_SELECT:
                in.b = vmap[in.b];
                break;
            case O_VOP:
                if (in.b) in.b = vmap[in.b];
                break;
            case O_ATOMIC:
                if (in.b) in.b = vmap[in.b];
                if (in.imm) in.imm = vmap[in.imm];
                break;
            case O_CALL: {
                GROW(m, f->pool, f->npool, f->cpool, f->npool + (i32)in.imm);
                i32 at = f->npool;
                for (i64 q = 0; q < in.imm; q++) f->pool[f->npool++] = vmap[(i32)g->pool[in.b + q]];
                in.b = at;
                break;
            }
            case O_SWITCH: {
                i64 nc = g->pool[in.imm];
                GROW(m, f->pool, f->npool, f->cpool, f->npool + 1 + 2*(i32)nc);
                i32 at = f->npool;
                f->pool[f->npool++] = nc;
                for (i64 q = 0; q < nc; q++) {
                    f->pool[f->npool++] = g->pool[in.imm + 1 + 2*q];
                    f->pool[f->npool++] = lmap[g->pool[in.imm + 2 + 2*q]];
                }
                in.imm = at;
                in.b = lmap[in.b];
                break;
            }
            case O_RET: {   // the result, then on past the call
                if (call.dst && in.a) {
                    GROW(m, ni, nn, cnew, nn + 1);
                    av_ins *c = &ni[nn++];
                    av_zero_(c, (iz)sizeof(*c));
                    c->op = O_COPY;
                    c->dst = call.dst;
                    c->a = in.a;
                    c->type = f->vals[call.dst].type;
                    c->line = in.line;
                    c->file = in.file;
                    if (av_isagg_(c->type)) {   // an aggregate result: its bytes
                        i32 da = av_slotaddr_(f, call.dst), sa = av_slotaddr_(f, in.a);
                        c = &ni[nn - 1];
                        c->op = O_COPYMEM;
                        c->a = da;
                        c->b = sa;
                        c->dst = 0;
                    }
                }
                av_zero_(&in, (iz)sizeof(in));
                in.op = O_JMP;
                in.imm = cont;
                break;
            }
            }
            if (in.op == O_LABEL) {
                // the callee's labels need placing in the caller
                f->lbl[in.imm] = nn;
            }
            GROW(m, ni, nn, cnew, nn + 1);
            ni[nn++] = in;
        }
        // fall through into the continuation
        GROW(m, ni, nn, cnew, nn + 2);
        av_ins *j = &ni[nn++];
        av_zero_(j, (iz)sizeof(*j));
        j->op = O_LABEL;
        j->imm = cont;
        f->lbl[cont] = nn - 1;
        grown += g->nins;
    }
    f->ins = ni;
    f->nins = nn;
    f->cins = cnew;
    // label positions
    for (i32 i = 0; i < f->nins; i++) if (f->ins[i].op == O_LABEL) f->lbl[f->ins[i].imm] = i;
}

// ----------------------------------------------------------------------
// Optimizer
// ----------------------------------------------------------------------
//
// At level 1 and up each function goes through SSA: the instruction list
// is cut into blocks, variables are renamed with phis placed on dominance
// frontiers, then sparse conditional constant propagation (with folding
// that matches the code generator bit for bit), copy propagation,
// if-conversion, algebra and known bits, value numbering over the
// dominator tree, loop invariant code motion, address folding and dead
// code elimination. Phis then become copies on the incoming edges and the
// blocks are laid out again as one instruction list for the code
// generator, which never sees SSA. av_optbits_ leaves passes out, for
// bisecting: 1 copies, 2 trivial phis, 4 inlining, 8 code motion, 16
// value numbering, 32 algebra, 64 if-conversion, 128 known bits, 256
// address folding, 512 promotion of stack slots, 1024 loop rotation and
// jump chains, 2048 jump threading, 4096 promotion of memory in loops,
// 65536 division by constants as multiplication (code generator).

static int av_optbits_;   // for bisecting: passes to leave out (bits, see av_optimize_)

typedef struct {
    i32 *ins;  i32 n, c;    // instruction indices; phis first, a terminator last
    i32 *pred; i32 np, cp;  // one entry per incoming edge
    i32 *succ; i32 ns, cs;
    i32 *df;   i32 ndf, cdf;
    i32 *kid;  i32 nk, ck;  // dominator tree
    i32  lbl;
    i32  idom, rpo;         // rpo -1: unreachable
    b32  inloop;
} av_ob;

typedef struct {
    av_module *m;
    av_fn     *f;
    av_ob     *b;  i32 nb, cb;
    i32       *lblk;        // label -> block
    i32       *rpo; i32 nrpo;
    u8        *multi;       // values with several definitions (not SSA)
    i32        nmulti;      // size of multi
} av_opt;

static i32 av_odef_(av_fn *f, av_ins *in);

// whether v is assigned more than once (variables kept out of SSA)
static b32 av_omulti_(av_opt *o, i32 v) { return v < o->nmulti && o->multi[v]; }

static void av_ofindmulti_(av_opt *o)
{
    av_fn *f = o->f;
    o->nmulti = f->nvals;
    o->multi = NEW(o->m, f->nvals, u8);
    u8 *seen = NEW(o->m, f->nvals, u8);
    for (i32 p = 0; p < f->nparams; p++) seen[f->params[p]] = 1;
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            i32 d = av_odef_(f, &f->ins[b->ins[j]]);
            if (!d) continue;
            if (seen[d]) o->multi[d] = 1;
            seen[d] = 1;
        }
    }
}

static void av_obpush_(av_module *m, i32 **a, i32 *n, i32 *c, i32 v)
{
    GROW(m, *a, *n, *c, *n + 1);
    (*a)[(*n)++] = v;
}

// a new instruction (appended to the function's array; placed by index)
static i32 av_onew_(av_opt *o, u8 op)
{
    av_fn *f = o->f;
    av_ins *in = PUSH(o->m, f->ins, f->nins, f->cins);
    av_zero_(in, (iz)sizeof(*in));
    in->op = op;
    return f->nins - 1;
}


static b32 av_opure_(av_fn *f, av_ins *in)
{
    switch (in->op) {
    case O_COPY: case O_UN: case O_CMP: case O_CAST: case O_PHI: case O_SELECT: return 1;
    case O_VOP: return 1;
    case O_BIN:
        if (in->sub == B_DIV || in->sub == B_UDIV || in->sub == B_REM || in->sub == B_UREM) {
            if (av_isfp_(in->type)) return 1;
            av_value *d = &f->vals[in->b];
            return d->kind == V_INT && d->imm != 0 && d->imm != -1;
        }
        return 1;
    }
    return 0;
}

// Visit the value operands of an instruction (call fn on each slot).
typedef struct { i32 *v[64]; i64 *pp; i32 n, np; } av_uslots;   // pp: np values in a row

static void av_uslots_(av_fn *f, av_ins *in, av_uslots *u)
{
    u->n = u->np = 0;
    switch (in->op) {
    case O_LABEL: case O_JMP: case O_UNREACH: case O_NOP: case O_SPSAVE: return;
    case O_CALL:
        u->v[u->n++] = &in->a;
        if (in->idx) u->v[u->n++] = &in->idx;
        u->pp = &f->pool[in->b];
        u->np = (i32)in->imm;
        return;
    case O_PHI: {
        i64 n = f->pool[in->imm];
        u->pp = &f->pool[in->imm + 1];
        u->np = (i32)n;
        return;
    }
    case O_ASM: {
        struct av_asmrec *r = &f->asms[in->imm];
        for (i32 k = 0; k < r->nout + r->nin && u->n < 64; k++) if (r->op[k].val) u->v[u->n++] = &r->op[k].val;
        return;
    }
    case O_BIN: case O_CMP: case O_STORE: case O_COPYMEM: case O_SELECT:
        u->v[u->n++] = &in->a;
        u->v[u->n++] = &in->b;
        if (in->idx) u->v[u->n++] = &in->idx;
        return;
    case O_VOP:
        if (in->a) u->v[u->n++] = &in->a;
        if (in->b) u->v[u->n++] = &in->b;
        if (in->idx) u->v[u->n++] = &in->idx;
        return;
    case O_ATOMIC:
        if (in->a) u->v[u->n++] = &in->a;
        if (in->b) u->v[u->n++] = &in->b;
        if (in->imm) { u->pp = &in->imm; u->np = 1; }
        return;
    case O_RET:
        if (in->a) u->v[u->n++] = &in->a;
        return;
    default:
        if (in->a) u->v[u->n++] = &in->a;
        if (in->idx) u->v[u->n++] = &in->idx;
        return;
    }
}

static i32 av_odef_(av_fn *f, av_ins *in)
{
    if (in->op == O_NOP || in->op == O_STORE || in->op == O_LABEL || av_isterm_(in->op)) return 0;
    if (in->dst && f->vals[in->dst].kind == V_REG) return in->dst;
    return 0;
}

// Cut the instruction list into blocks, each ending in a terminator.
static b32 av_oblocks_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 nlab = 1;
    for (i32 i = 0; i < f->nins; i++) nlab += f->ins[i].op == O_LABEL;
    o->cb = nlab + 16;
    o->b = NEW(m, o->cb, av_ob);
    o->nb = 1;
    o->lblk = NEW(m, f->nlbls, i32);
    for (i32 l = 0; l < f->nlbls; l++) o->lblk[l] = -1;
    o->lblk[0] = 0;
    i32 nins = f->nins;
    for (i32 i = 0; i < nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_LABEL) {
            av_ob *nb = &o->b[o->nb];
            nb->lbl = (i32)in->imm;
            o->lblk[in->imm] = o->nb++;
            continue;
        }
        av_ob *b = &o->b[o->nb - 1];
        av_obpush_(m, &b->ins, &b->n, &b->c, i);
    }
    // fall-through becomes an explicit jump
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        if (b->n && av_isterm_(f->ins[b->ins[b->n - 1]].op)) continue;
        if (k + 1 == o->nb) {
            if (f->ret != AV_VOID) return 0;   // the code generator reports it
            i32 r = av_onew_(o, O_RET);
            av_obpush_(m, &o->b[k].ins, &o->b[k].n, &o->b[k].c, r);
            continue;
        }
        i32 j = av_onew_(o, O_JMP);
        f->ins[j].imm = o->b[k + 1].lbl;
        av_obpush_(m, &o->b[k].ins, &o->b[k].n, &o->b[k].c, j);
    }
    return 1;
}

static void av_oedges_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    for (i32 k = 0; k < o->nb; k++) o->b[k].np = o->b[k].ns = 0;
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        if (!b->n) continue;
        av_ins *t = &f->ins[b->ins[b->n - 1]];
        i32 tg[2], nt = 0;
        i64 *tab = 0, ntab = 0;
        if (t->op == O_JMP) tg[nt++] = (i32)t->imm;
        else if (t->op == O_BR) { tg[nt++] = t->b; tg[nt++] = (i32)t->imm; }
        else if (t->op == O_SWITCH) { tg[nt++] = t->b; tab = f->pool + t->imm + 1; ntab = f->pool[t->imm]; }
        for (i64 j = 0; j < nt + ntab; j++) {
            i32 l = j < nt ? tg[j] : (i32)tab[2*(j - nt) + 1];
            i32 s = o->lblk[l];
            av_obpush_(m, &b->succ, &b->ns, &b->cs, s);
            av_obpush_(m, &o->b[s].pred, &o->b[s].np, &o->b[s].cp, k);
        }
    }
}

static void av_odom_(av_opt *o)
{
    av_module *m = o->m;
    i32 nb = o->nb;
    o->rpo = NEW(m, nb, i32);
    o->nrpo = 0;
    for (i32 k = 0; k < nb; k++) { o->b[k].rpo = -1; o->b[k].idom = -1; o->b[k].nk = o->b[k].ndf = 0; }
    // iterative DFS for postorder
    i32 *stk = NEW(m, nb + 1, i32), *it = NEW(m, nb, i32), sp = 0;
    u8 *seen = NEW(m, nb, u8);
    i32 *post = NEW(m, nb, i32), np = 0;
    stk[sp++] = 0;
    seen[0] = 1;
    while (sp) {
        i32 k = stk[sp - 1];
        av_ob *b = &o->b[k];
        if (it[k] < b->ns) {
            i32 s = b->succ[it[k]++];
            if (!seen[s]) { seen[s] = 1; stk[sp++] = s; }
        } else {
            post[np++] = k;
            sp--;
        }
    }
    for (i32 i = np - 1; i >= 0; i--) {
        o->b[post[i]].rpo = o->nrpo;
        o->rpo[o->nrpo++] = post[i];
    }
    o->b[0].idom = 0;
    for (b32 ch = 1; ch;) {
        ch = 0;
        for (i32 i = 1; i < o->nrpo; i++) {
            i32 k = o->rpo[i], nd = -1;
            av_ob *b = &o->b[k];
            for (i32 j = 0; j < b->np; j++) {
                i32 p = b->pred[j];
                if (o->b[p].rpo < 0 || o->b[p].idom < 0) continue;
                if (nd < 0) { nd = p; continue; }
                i32 x = p, y = nd;
                while (x != y) {
                    while (o->b[x].rpo > o->b[y].rpo) x = o->b[x].idom;
                    while (o->b[y].rpo > o->b[x].rpo) y = o->b[y].idom;
                }
                nd = x;
            }
            if (nd >= 0 && b->idom != nd) { b->idom = nd; ch = 1; }
        }
    }
    for (i32 i = 1; i < o->nrpo; i++) {
        i32 k = o->rpo[i];
        av_ob *d = &o->b[o->b[k].idom];
        av_obpush_(m, &d->kid, &d->nk, &d->ck, k);
    }
    for (i32 i = 0; i < o->nrpo; i++) {
        i32 k = o->rpo[i];
        av_ob *b = &o->b[k];
        if (b->np < 2) continue;
        for (i32 j = 0; j < b->np; j++) {
            i32 r = b->pred[j];
            if (o->b[r].rpo < 0) continue;
            while (r != b->idom) {
                av_ob *rb = &o->b[r];
                b32 have = 0;
                for (i32 x = 0; x < rb->ndf; x++) have |= rb->df[x] == k;
                if (!have) av_obpush_(m, &rb->df, &rb->ndf, &rb->cdf, k);
                r = rb->idom;
            }
        }
    }
}

static b32 av_odominates_(av_opt *o, i32 a, i32 b)
{
    while (b != a && b != 0) b = o->b[b].idom;
    return b == a;
}

// Rename variables into SSA form.
static void av_ossa_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 nv = f->nvals;
    // candidates: registers
    u8 *cand = NEW(m, nv, u8), *global = NEW(m, nv, u8);
    i32 *ndef = NEW(m, nv, i32);
    for (i32 v = 1; v < nv; v++) {
        av_value *x = &f->vals[v];
        cand[v] = x->kind == V_REG && x->type != AV_F80;
    }
    for (i32 p = 0; p < f->nparams; p++) ndef[f->params[p]]++;
    u8 *killed = NEW(m, nv, u8);
    i32 *klist = NEW(m, nv, i32), nk = 0;
    av_uslots u;
    for (i32 i = 0; i < o->nrpo; i++) {
        av_ob *b = &o->b[o->rpo[i]];
        nk = 0;
        if (o->rpo[i] == 0) {
            for (i32 p = 0; p < f->nparams; p++) {
                killed[f->params[p]] = 1;
                klist[nk++] = f->params[p];
            }
        }
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            av_uslots_(f, in, &u);
            for (i32 k = 0; k < u.n; k++) if (cand[*u.v[k]] && !killed[*u.v[k]]) global[*u.v[k]] = 1;
            for (i32 k = 0; k < u.np; k++) if (cand[u.pp[k]] && !killed[u.pp[k]]) global[u.pp[k]] = 1;
            i32 d = av_odef_(f, in);
            if (d && cand[d]) {
                ndef[d]++;
                if (!killed[d]) { killed[d] = 1; klist[nk++] = d; }
            }
        }
        for (i32 k = 0; k < nk; k++) killed[klist[k]] = 0;
    }
    // phis for global variables on the iterated dominance frontier
    i32 *wl = NEW(m, o->nb + 1, i32);
    i32 *hasphi = NEW(m, o->nb, i32), *inwl = NEW(m, o->nb, i32);
    for (i32 k = 0; k < o->nb; k++) hasphi[k] = inwl[k] = -1;
    // def blocks per variable: gather in one pass
    i32 *dbs = NEW(m, f->nins + f->nparams + 1, i32), *dbv = NEW(m, f->nins + f->nparams + 1, i32), ndb = 0;
    for (i32 i = 0; i < o->nrpo; i++) {
        i32 k = o->rpo[i];
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            i32 d = av_odef_(f, &f->ins[b->ins[j]]);
            if (d && cand[d] && global[d]) { dbs[ndb] = k; dbv[ndb++] = d; }
        }
    }
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        if (cand[v] && global[v]) { dbs[ndb] = 0; dbv[ndb++] = v; }
    }
    // group by variable (counting sort)
    i32 *start = NEW(m, nv + 1, i32), *ord = NEW(m, ndb + 1, i32);
    for (i32 i = 0; i < ndb; i++) start[dbv[i] + 1]++;
    for (i32 v = 0; v < nv; v++) start[v + 1] += start[v];
    i32 *fill = NEW(m, nv + 1, i32);
    for (i32 i = 0; i < ndb; i++) ord[start[dbv[i]] + fill[dbv[i]]++] = dbs[i];
    for (i32 v = 1; v < nv; v++) {
        if (!cand[v] || !global[v] || start[v] == start[v + 1]) continue;
        i32 n = 0;
        for (i32 i = start[v]; i < start[v + 1]; i++) {
            i32 k = ord[i];
            if (inwl[k] != v) { inwl[k] = v; wl[n++] = k; }
        }
        while (n) {
            av_ob *b = &o->b[wl[--n]];
            for (i32 x = 0; x < b->ndf; x++) {
                i32 y = b->df[x];
                if (hasphi[y] == v) continue;
                hasphi[y] = v;
                av_ob *yb = &o->b[y];
                i32 phi = av_onew_(o, O_PHI);
                av_ins *pi = &f->ins[phi];
                pi->type = f->vals[v].type;
                pi->dst = v;
                pi->b = v;   // the variable, until renamed
                GROW(m, f->pool, f->npool, f->cpool, f->npool + 1 + yb->np);
                pi = &f->ins[phi];
                pi->imm = f->npool;
                f->pool[f->npool++] = yb->np;
                for (i32 j = 0; j < yb->np; j++) f->pool[f->npool++] = 0;
                // phis go first
                GROW(m, yb->ins, yb->n, yb->c, yb->n + 1);
                for (i32 j = yb->n; j > 0; j--) yb->ins[j] = yb->ins[j - 1];
                yb->ins[0] = phi;
                yb->n++;
                if (inwl[y] != v) { inwl[y] = v; wl[n++] = y; }
            }
        }
    }
    // rename: walk the dominator tree with a stack of definitions per variable
    i32 *top = NEW(m, nv, i32);    // index into stack entries, 0 none
    i32 cst = f->nins * 2 + nv + 16, nst = 1;
    i32 *stv = NEW(m, cst, i32), *stprev = NEW(m, cst, i32), *stvar = NEW(m, cst, i32);
    i32 *undef = NEW(m, nv, i32);
    #define PUSHDEF(var, val) do { \
        if (nst == cst) { \
            i32 nc = cst * 2; \
            i32 *a1 = NEW(m, nc, i32), *a2 = NEW(m, nc, i32), *a3 = NEW(m, nc, i32); \
            av_cpy_(a1, stv, (iz)cst*4); av_cpy_(a2, stprev, (iz)cst*4); av_cpy_(a3, stvar, (iz)cst*4); \
            stv = a1; stprev = a2; stvar = a3; cst = nc; \
        } \
        stv[nst] = (val); stprev[nst] = top[var]; stvar[nst] = (var); top[var] = nst++; } while (0)
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        if (cand[v]) PUSHDEF(v, v);
    }
    i32 *wstk = NEW(m, 2*(o->nb + 1), i32), wsp = 0;
    i32 *mark = NEW(m, o->nb, i32);
    wstk[wsp++] = 0;
    wstk[wsp++] = 0;   // (block, phase)
    while (wsp) {
        i32 phase = wstk[--wsp], k = wstk[--wsp];
        av_ob *b = &o->b[k];
        if (phase == 1) {   // leaving: pop this block's definitions
            while (nst > mark[k]) {
                nst--;
                top[stvar[nst]] = stprev[nst];
            }
            continue;
        }
        mark[k] = nst;
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            if (in->op == O_COPY && !in->a && cand[in->dst] && (global[in->dst] || ndef[in->dst] > 1)) {
                PUSHDEF(in->dst, 0);   // av_undef: no value from here
                in->op = O_NOP;
                continue;
            }
            if (in->op != O_PHI) {
                av_uslots_(f, in, &u);
                for (i32 q = 0; q < u.n + u.np; q++) {
                    i32 x = q < u.n ? *u.v[q] : (i32)u.pp[q - u.n];
                    if (!cand[x] || (!global[x] && ndef[x] <= 1)) continue;
                    i32 r = top[x] ? stv[top[x]] : 0;
                    if (!r) {
                        if (!undef[x]) {
                            av_type t = f->vals[x].type;
                            undef[x] = av_isflt_(t) ? av_newval_(f, t, V_FLT) : av_intval_(f, t, 0);
                        }
                        r = undef[x];
                    }
                    if (q < u.n) *u.v[q] = r;
                    else u.pp[q - u.n] = r;
                }
            }
            in = &f->ins[b->ins[j]];
            i32 d = in->op == O_PHI ? (i32)in->b : av_odef_(f, in);
            if (d && cand[d] && (global[d] || ndef[d] > 1)) {
                i32 nvv = av_newval_(f, f->vals[d].type, V_REG);
                if (f->vals[d].flags & (VF_NAMED | VF_DBG)) {   // still the variable, for the debugger
                    f->vals[nvv].name = f->vals[d].name;
                    f->vals[nvv].dt = f->vals[d].dt;
                    f->vals[nvv].flags |= VF_DBG;
                }
                in = &f->ins[b->ins[j]];
                in->dst = nvv;
                PUSHDEF(d, nvv);
            }
        }
        for (i32 si = 0; si < b->ns; si++) {
            av_ob *s = &o->b[b->succ[si]];
            for (i32 pj = 0; pj < s->np; pj++) {
                if (s->pred[pj] != k) continue;
                for (i32 j = 0; j < s->n; j++) {
                    av_ins *pi = &f->ins[s->ins[j]];
                    if (pi->op != O_PHI) break;
                    i32 var = pi->b;   // 0: undefined on this edge
                    f->pool[pi->imm + 1 + pj] = top[var] ? stv[top[var]] : 0;
                }
            }
        }
        wstk[wsp++] = k;
        wstk[wsp++] = 1;
        for (i32 x = b->nk - 1; x >= 0; x--) {
            wstk[wsp++] = b->kid[x];
            wstk[wsp++] = 0;
        }
    }
    #undef PUSHDEF
    for (i32 k = 0; k < o->nb; k++) {   // phis no longer need their variable
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n && f->ins[b->ins[j]].op == O_PHI; j++) f->ins[b->ins[j]].b = 0;
    }
}

// Rounding to an integral value as roundsd does it (floor, ceil, trunc;
// round as a + copysign(0.49999999999999994, a), truncated): 0 for a NaN.
static b32 av_fneg_(double a)
{
    u64 u;
    av_cpy_(&u, &a, 8);
    return (b32)(u >> 63);
}

static b32 av_frnd_(double a, u8 op, b32 dbl, double *out)
{
    if (a != a) return 0;
    if (op == U_ROUND) {
        double k = dbl ? 0.49999999999999994 : (double)0.49999997f;
        if (dbl) a = a + (av_fneg_(a) ? -k : k);
        else a = (double)((float)a + (float)(av_fneg_(a) ? -k : k));
        op = U_TRUNC;
    }
    if (a >= 4503599627370496.0 || a <= -4503599627370496.0) { *out = a; return 1; }
    double t = (double)(i64)a;
    if (op == U_FLOOR && t > a) t -= 1;
    if (op == U_CEIL && t < a) t += 1;
    if (t == 0 && av_fneg_(a)) t = -0.0;
    *out = t;
    return 1;
}

static double av_posnan_(void)
{
    u64 u = 0x7ff8000000000000u;
    double d;
    av_cpy_(&d, &u, 8);
    return d;
}

// Constant folding, exactly as the code generator computes. Returns 0
// when the result is not a known constant (or folding could differ from
// the machine: division by zero, float to int out of range, F80).
static b32 av_fold_(av_fn *f, av_ins *in, i64 *out)
{
    av_value *va = in->a ? &f->vals[in->a] : 0, *vb = 0;
    b32 two = in->op == O_BIN || in->op == O_CMP;
    if (two) vb = &f->vals[in->b];
    if (!va || (va->kind != V_INT && va->kind != V_FLT)) return 0;
    if (two && vb->kind != V_INT && vb->kind != V_FLT) return 0;
    av_type t = in->type, at = va->type;
    if (t == AV_F80 || at == AV_F80) return 0;
    i64 x = va->imm, y = two ? vb->imm : 0;
    switch (in->op) {
    case O_COPY:
        *out = x;
        return 1;
    case O_BIN: case O_UN:
        if (av_isflt_(t)) {
            if (t == AV_F64) {
                double a, b, r;
                av_cpy_(&a, &x, 8);
                av_cpy_(&b, &y, 8);
                switch (in->sub) {
                case B_ADD: r = a + b; break;
                case B_SUB: r = a - b; break;
                case B_MUL: r = a * b; break;
                case B_DIV: r = a / b; break;
                case U_NEG: r = -a; break;
                case U_FABS: *out = (i64)((u64)x & ~((u64)1 << 63)); return 1;
                case B_COPYSIGN: *out = (i64)(((u64)x & ~((u64)1 << 63)) | ((u64)y & (u64)1 << 63)); return 1;
                case B_MIN: case B_MAX:   // minsd, then b's NaN, then equal zeros
                    r = b != b ? a : (in->sub == B_MIN ? a < b : a > b) ? a : b;
                    if (a == b) {
                        u64 ur = in->sub == B_MIN ? (u64)x | (u64)y : (u64)x & (u64)y;
                        av_cpy_(&r, &ur, 8);
                    }
                    break;
                case U_FLOOR: case U_CEIL: case U_TRUNC: case U_ROUND:
                    if (!av_frnd_(a, in->sub, 1, &r)) return 0;
                    break;
                default: return 0;
                }
                // an invalid operation (no NaN in): AArch64's default NaN is positive
                if (r != r && a == a && b == b && f->m->target == AV_AARCH64) r = av_posnan_();
                av_cpy_(out, &r, 8);
            } else {
                float a, b, r;
                u32 ux = (u32)x, uy = (u32)y, ur;
                av_cpy_(&a, &ux, 4);
                av_cpy_(&b, &uy, 4);
                switch (in->sub) {
                case B_ADD: r = a + b; break;
                case B_SUB: r = a - b; break;
                case B_MUL: r = a * b; break;
                case B_DIV: r = a / b; break;
                case U_NEG: r = -a; break;
                case U_FABS: *out = ux & 0x7fffffffu; return 1;
                case B_COPYSIGN: *out = (ux & 0x7fffffffu) | (uy & 0x80000000u); return 1;
                case B_MIN: case B_MAX:
                    r = b != b ? a : (in->sub == B_MIN ? a < b : a > b) ? a : b;
                    if (a == b) {
                        u32 ur2 = in->sub == B_MIN ? ux | uy : ux & uy;
                        av_cpy_(&r, &ur2, 4);
                    }
                    break;
                case U_FLOOR: case U_CEIL: case U_TRUNC: case U_ROUND: {
                    double d;
                    if (!av_frnd_((double)a, in->sub, 0, &d)) return 0;
                    r = (float)d;
                } break;
                default: return 0;
                }
                av_cpy_(&ur, &r, 4);
                if (r != r && a == a && b == b && f->m->target == AV_AARCH64) ur = 0x7fc00000u;
                *out = ur;
            }
            return 1;
        }
        {
            b32 w64 = av_is64_(t);
            u64 ux = (u64)x, uy = (u64)y, r;
            u32 sh = (u32)(uy & (w64 ? 63 : 31));
            switch (in->sub) {
            case B_ADD: r = ux + uy; break;
            case B_SUB: r = ux - uy; break;
            case B_MUL: r = ux * uy; break;
            case B_AND: r = ux & uy; break;
            case B_OR:  r = ux | uy; break;
            case B_XOR: r = ux ^ uy; break;
            case B_SHL: r = w64 ? ux << sh : (u64)((u32)ux << sh); break;
            case B_SHR: r = w64 ? (u64)(x >> sh) : (u64)(i64)((i32)ux >> sh); break;
            case B_USHR: r = w64 ? ux >> sh : (u64)((u32)ux >> sh); break;
            case U_NEG: r = 0 - ux; break;
            case U_NOT: r = ~ux; break;
            case U_POPCNT:
                if (!w64) ux = (u32)ux;
                for (r = 0; ux; ux &= ux - 1) r++;
                break;
            case U_CTZ: case U_CLZ: case U_BSWAP: {
                u32 n = w64 ? 64 : 32;
                if (!w64) ux = (u32)ux;
                if (in->sub == U_BSWAP) {
                    r = 0;
                    for (u32 k = 0; k < n; k += 8) r |= ((ux >> k) & 0xff) << (n - 8 - k);
                    break;
                }
                for (r = 0; r < n; r++) {
                    if ((ux >> (in->sub == U_CTZ ? r : n - 1 - r)) & 1) break;
                }
            } break;
            case B_DIV: case B_REM:
                if (w64) {
                    if (!y || (x == INT64_MIN && y == -1)) return 0;
                    r = (u64)(in->sub == B_DIV ? x / y : x % y);
                } else {
                    i32 a = (i32)ux, b = (i32)uy;
                    if (!b || (a == INT32_MIN && b == -1)) return 0;
                    r = (u64)(i64)(in->sub == B_DIV ? a / b : a % b);
                }
                break;
            case B_UDIV: case B_UREM:
                if (w64) {
                    if (!uy) return 0;
                    r = in->sub == B_UDIV ? ux / uy : ux % uy;
                } else {
                    u32 a = (u32)ux, b = (u32)uy;
                    if (!b) return 0;
                    r = in->sub == B_UDIV ? a / b : a % b;
                }
                break;
            default: return 0;
            }
            *out = av_canon_(t, (i64)r);
            return 1;
        }
    case O_CMP: {
        b32 res;
        if (av_isflt_(at)) {
            double a, b;
            if (at == AV_F64) { av_cpy_(&a, &x, 8); av_cpy_(&b, &y, 8); }
            else {
                float fa, fb;
                u32 ux = (u32)x, uy = (u32)y;
                av_cpy_(&fa, &ux, 4);
                av_cpy_(&fb, &uy, 4);
                a = fa;
                b = fb;
            }
            switch (in->sub) {
            case AV_EQ: res = a == b; break;
            case AV_NE: res = !(a == b); break;
            case AV_LT: res = a < b; break;
            case AV_LE: res = a <= b; break;
            case AV_GT: res = a > b; break;
            case AV_GE: res = a >= b; break;
            case AV_ORD: res = a == a && b == b; break;
            case AV_UNO: res = !(a == a && b == b); break;
            default: return 0;
            }
        } else {
            b32 w64 = av_is64_(at) || av_is64_(vb->type);
            i64 sa = w64 ? x : (i32)x, sb = w64 ? y : (i32)y;
            u64 ua = w64 ? (u64)x : (u32)x, ub = w64 ? (u64)y : (u32)y;
            switch (in->sub) {
            case AV_EQ: res = ua == ub; break;
            case AV_NE: res = ua != ub; break;
            case AV_LT: res = sa < sb; break;
            case AV_LE: res = sa <= sb; break;
            case AV_GT: res = sa > sb; break;
            case AV_GE: res = sa >= sb; break;
            case AV_ULT: res = ua < ub; break;
            case AV_ULE: res = ua <= ub; break;
            case AV_UGT: res = ua > ub; break;
            case AV_UGE: res = ua >= ub; break;
            case CO_ADDO: res = w64 ? (b32)((((ua + ub) ^ ua) & ((ua + ub) ^ ub)) >> 63) : sa + sb != (i32)(sa + sb); break;
            case CO_UADDO: res = w64 ? ua + ub < ua : ua + ub > 0xffffffffu; break;
            case CO_SUBO: res = w64 ? (b32)(((ua ^ ub) & (ua ^ (ua - ub))) >> 63) : sa - sb != (i32)(sa - sb); break;
            case CO_MULO:
                if (!w64) { res = sa * sb != (i32)(sa * sb); break; }
                {
                    u64 ma = sa < 0 ? -ua : ua, mb = sb < 0 ? -ub : ub;
                    u64 lim = (sa < 0) != (sb < 0) ? (u64)1 << 63 : ((u64)1 << 63) - 1;
                    res = ma && mb && (ma > UINT64_MAX / mb || ma * mb > lim);
                }
                break;
            case CO_UMULO: res = w64 ? ua && (ua * ub) / ua != ub : ua * ub > 0xffffffffu; break;
            default: return 0;
            }
        }
        *out = res;
        return 1;
    }
    case O_CAST: {
        b32 uns = in->sub == K_UNSIGNED;
        if (in->sub == K_BITS) {
            if (av_isflt_(t) || av_isflt_(at)) { *out = t == AV_F32 || at == AV_F32 ? (i64)(u32)x : x; return 1; }
            *out = av_canon_(t, x);
            return 1;
        }
        if (av_isint_(at) && av_isint_(t)) {
            i64 v = x;
            if (!av_is64_(at)) v = uns ? (i64)(u32)x : (i64)(i32)x;
            *out = av_canon_(t, v);
            return 1;
        }
        if (av_isint_(at) && av_isflt_(t)) {
            i64 v = av_is64_(at) ? x : uns ? (i64)(u32)x : (i64)(i32)x;
            if (t == AV_F64) {
                double d = uns && av_is64_(at) ? (double)(u64)v : (double)v;
                av_cpy_(out, &d, 8);
            } else {
                float fl = uns && av_is64_(at) ? (float)(u64)v : (float)v;
                u32 b;
                av_cpy_(&b, &fl, 4);
                *out = b;
            }
            return 1;
        }
        if (av_isflt_(at) && av_isflt_(t)) {
            if (at == t) { *out = x; return 1; }
            if (at == AV_F32) {
                float fl;
                u32 b = (u32)x;
                av_cpy_(&fl, &b, 4);
                double d = fl;
                av_cpy_(out, &d, 8);
            } else {
                double d;
                av_cpy_(&d, &x, 8);
                float fl = (float)d;
                u32 b;
                av_cpy_(&b, &fl, 4);
                *out = b;
            }
            return 1;
        }
        // float to int: only safely in range
        double d;
        if (at == AV_F32) { float fl; u32 b = (u32)x; av_cpy_(&fl, &b, 4); d = fl; }
        else av_cpy_(&d, &x, 8);
        if (!(d > -2147483648.0 && d < 2147483648.0)) return 0;
        i64 v = (i64)d;
        if (uns && v < 0) return 0;
        *out = av_canon_(t, v);
        return 1;
    }
    }
    return 0;
}

enum { LAT_TOP, LAT_CONST, LAT_BOT };

// Sparse conditional constant propagation.
static void av_osccp_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 nv = f->nvals;
    u8 *lat = NEW(m, nv, u8);
    i64 *cv = NEW(m, nv, i64);
    for (i32 v = 1; v < nv; v++) {
        av_value *x = &f->vals[v];
        if (x->kind == V_INT || (x->kind == V_FLT && x->type != AV_F80)) { lat[v] = LAT_CONST; cv[v] = x->imm; }
        else if (x->kind != V_REG && v) lat[v] = LAT_BOT;   // value 0: undefined, top
    }
    for (i32 p = 0; p < f->nparams; p++) lat[f->params[p]] = LAT_BOT;
    // uses of each value: instruction lists
    i32 *ucnt = NEW(m, nv + 1, i32);
    av_uslots u;
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            av_uslots_(f, &f->ins[b->ins[j]], &u);
            for (i32 q = 0; q < u.n; q++) ucnt[*u.v[q] + 1]++;
            for (i32 q = 0; q < u.np; q++) ucnt[u.pp[q] + 1]++;
        }
    }
    for (i32 v = 0; v < nv; v++) ucnt[v + 1] += ucnt[v];
    i32 *ulist = NEW(m, ucnt[nv] + 1, i32), *ufill = NEW(m, nv, i32);
    i32 *insblk = NEW(m, f->nins, i32);
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            i32 ii = b->ins[j];
            insblk[ii] = k;
            av_uslots_(f, &f->ins[ii], &u);
            for (i32 q = 0; q < u.n + u.np; q++) {
                i32 x = q < u.n ? *u.v[q] : (i32)u.pp[q - u.n];
                ulist[ucnt[x] + ufill[x]++] = ii;
            }
        }
    }
    u8 *bexec = NEW(m, o->nb, u8);
    // executable edges: per block, per pred index
    u8 **eexec = NEW(m, o->nb, u8 *);
    for (i32 k = 0; k < o->nb; k++) eexec[k] = NEW(m, o->b[k].np + 1, u8);
    i32 cw = 4*(f->nins + o->nb) + 64;
    i32 *bw = NEW(m, cw, i32), nbw = 0;   // block worklist (edges: from, to)
    i32 *iw = NEW(m, cw, i32), niw = 0;   // instruction worklist
    u8 *inw = NEW(m, f->nins, u8);
    bw[nbw++] = -1;
    bw[nbw++] = 0;
    #define LOWER(v, l, c) do { \
        if ((l) > lat[v] || ((l) == LAT_CONST && lat[v] == LAT_CONST && cv[v] != (c))) { \
            lat[v] = (u8)((l) == LAT_CONST && lat[v] == LAT_CONST ? LAT_BOT : (l)); cv[v] = (c); \
            for (i32 z = ucnt[v]; z < ucnt[v + 1]; z++) { \
                i32 ui = ulist[z]; \
                if (!inw[ui] && bexec[insblk[ui]]) { \
                    if (niw == cw) { i32 *n2 = NEW(m, cw*2, i32); av_cpy_(n2, iw, (iz)cw*4); iw = n2; \
                        i32 *b2 = NEW(m, cw*2, i32); av_cpy_(b2, bw, (iz)cw*4); bw = b2; cw *= 2; } \
                    inw[ui] = 1; iw[niw++] = ui; } } } } while (0)
    while (nbw || niw) {
        if (nbw) {
            i32 to = bw[--nbw], from = bw[--nbw];
            av_ob *b = &o->b[to];
            if (from >= 0) {
                b32 any = 0;
                for (i32 j = 0; j < b->np; j++) {
                    if (b->pred[j] == from && !eexec[to][j]) { eexec[to][j] = 1; any = 1; }
                }
                if (!any) continue;
            }
            b32 first = !bexec[to];
            bexec[to] = 1;
            for (i32 j = 0; j < b->n; j++) {
                i32 ii = b->ins[j];
                if (!first && f->ins[ii].op != O_PHI) break;
                if (!inw[ii]) { inw[ii] = 1; iw[niw++] = ii; }
                if (niw + 4 >= cw) {
                    i32 *n2 = NEW(m, cw*2, i32); av_cpy_(n2, iw, (iz)cw*4); iw = n2;
                    i32 *b2 = NEW(m, cw*2, i32); av_cpy_(b2, bw, (iz)cw*4); bw = b2; cw *= 2;
                }
            }
            continue;
        }
        i32 ii = iw[--niw];
        inw[ii] = 0;
        av_ins *in = &f->ins[ii];
        i32 k = insblk[ii];
        av_ob *b = &o->b[k];
        if (in->op == O_PHI) {
            u8 l = LAT_TOP;
            i64 c = 0;
            for (i32 j = 0; j < b->np; j++) {
                if (!eexec[k][j]) continue;
                i32 a = (i32)f->pool[in->imm + 1 + j];
                if (lat[a] == LAT_TOP) continue;
                if (lat[a] == LAT_BOT || (l == LAT_CONST && cv[a] != c)) { l = LAT_BOT; break; }
                l = LAT_CONST;
                c = cv[a];
            }
            LOWER(in->dst, l, c);
            continue;
        }
        if (av_isterm_(in->op)) {
            i32 add[2];
            i32 na = 0;
            if (in->op == O_BR && lat[in->a] != LAT_BOT) {
                if (lat[in->a] == LAT_TOP) continue;
                add[na++] = o->lblk[cv[in->a] ? in->b : in->imm];
            } else if (in->op == O_SWITCH && lat[in->a] != LAT_BOT) {
                if (lat[in->a] == LAT_TOP) continue;
                i64 n = f->pool[in->imm];
                i32 target = in->b;
                for (i64 q = 0; q < n; q++) {
                    if (f->pool[in->imm + 1 + 2*q] == av_canon_(in->type, cv[in->a])) {
                        target = (i32)f->pool[in->imm + 2 + 2*q];
                        break;
                    }
                }
                add[na++] = o->lblk[target];
            } else {
                for (i32 s2 = 0; s2 < b->ns; s2++) {
                    if (nbw + 2 >= cw) {
                        i32 *n2 = NEW(m, cw*2, i32); av_cpy_(n2, iw, (iz)cw*4); iw = n2;
                        i32 *b2 = NEW(m, cw*2, i32); av_cpy_(b2, bw, (iz)cw*4); bw = b2; cw *= 2;
                    }
                    bw[nbw++] = k;
                    bw[nbw++] = b->succ[s2];
                }
                continue;
            }
            for (i32 q = 0; q < na; q++) { bw[nbw++] = k; bw[nbw++] = add[q]; }
            continue;
        }
        i32 d = av_odef_(f, in);
        if (!d) continue;
        if (in->op == O_COPY && !in->a) { LOWER(d, LAT_BOT, 0); continue; }   // av_undef left
        b32 anytop = 0, anybot = 0;
        av_uslots_(f, in, &u);
        for (i32 q = 0; q < u.n; q++) {
            if (lat[*u.v[q]] == LAT_TOP) anytop = 1;
            if (lat[*u.v[q]] == LAT_BOT) anybot = 1;
        }
        if (in->op != O_COPY && in->op != O_BIN && in->op != O_UN && in->op != O_CMP && in->op != O_CAST) {
            LOWER(d, LAT_BOT, 0);
            continue;
        }
        if (anybot) { LOWER(d, LAT_BOT, 0); continue; }
        if (anytop) continue;
        // fold with the operands' constants
        av_value sa = f->vals[in->a], sb = in->op == O_BIN || in->op == O_CMP ? f->vals[in->b] : sa;
        av_value *pa = &f->vals[in->a];
        i32 ob = in->b;
        av_value ta = *pa;
        ta.kind = av_isflt_(ta.type) ? V_FLT : V_INT;
        ta.imm = cv[in->a];
        f->vals[in->a] = ta;
        av_value tb = f->vals[ob];
        if (in->op == O_BIN || in->op == O_CMP) {
            tb.kind = av_isflt_(tb.type) ? V_FLT : V_INT;
            tb.imm = cv[ob];
            av_value keep = f->vals[ob];
            f->vals[ob] = tb;
            i64 r;
            b32 ok = av_fold_(f, in, &r);
            f->vals[ob] = keep;
            f->vals[in->a] = sa;
            if (ok) LOWER(d, LAT_CONST, r);
            else LOWER(d, LAT_BOT, 0);
        } else {
            i64 r;
            b32 ok = av_fold_(f, in, &r);
            f->vals[in->a] = sa;
            if (ok) LOWER(d, LAT_CONST, r);
            else LOWER(d, LAT_BOT, 0);
        }
        (void)sb;
    }
    #undef LOWER
    // rewrite: constant values replace their uses; unreachable code goes
    i32 *repl = NEW(m, nv, i32);
    for (i32 v = 1; v < nv; v++) {
        if (lat[v] != LAT_CONST || f->vals[v].kind != V_REG) continue;
        av_type t = f->vals[v].type;
        i32 c = av_isflt_(t) ? av_newval_(f, t, V_FLT) : av_newval_(f, t, V_INT);
        f->vals[c].imm = cv[v];
        repl[v] = c;
    }
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        if (!bexec[k]) {   // unreachable: keep only a terminator nobody reaches
            b->n = 0;
            i32 t = av_onew_(o, O_UNREACH);
            av_obpush_(m, &b->ins, &b->n, &b->c, t);
            continue;
        }
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            i32 d = av_odef_(f, in);
            if (d && repl[d] && in->op != O_CALL && in->op != O_LOAD && in->op != O_VAARG) {
                in->op = O_NOP;   // its value is a constant now
                continue;
            }
            if (in->op == O_PHI) {
                for (i32 q = 0; q < b->np; q++) {
                    if (!eexec[k][q]) { f->pool[in->imm + 1 + q] = 0; continue; }
                    i32 a = (i32)f->pool[in->imm + 1 + q];
                    if (repl[a]) f->pool[in->imm + 1 + q] = repl[a];
                }
                continue;
            }
            av_uslots_(f, in, &u);
            for (i32 q = 0; q < u.n; q++) if (repl[*u.v[q]]) *u.v[q] = repl[*u.v[q]];
            for (i32 q = 0; q < u.np; q++) if (repl[u.pp[q]]) u.pp[q] = repl[u.pp[q]];
            if (in->op == O_BR && f->vals[in->a].kind == V_INT) {
                i32 l = f->vals[in->a].imm ? in->b : (i32)in->imm;
                in->op = O_JMP;
                in->imm = l;
                in->a = in->b = 0;
            } else if (in->op == O_SWITCH && f->vals[in->a].kind == V_INT) {
                i64 n = f->pool[in->imm];
                i32 target = in->b;
                for (i64 q = 0; q < n; q++) {
                    if (f->pool[in->imm + 1 + 2*q] == av_canon_(in->type, f->vals[in->a].imm)) {
                        target = (i32)f->pool[in->imm + 2 + 2*q];
                        break;
                    }
                }
                in->op = O_JMP;
                in->imm = target;
                in->a = in->b = 0;
            }
        }
    }
}

// Recompute edges after terminators changed, keeping phi arguments with
// their predecessors; then dominators again.
static void av_orecfg_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 **oldp = NEW(m, o->nb, i32 *), *oldn = NEW(m, o->nb, i32);
    for (i32 k = 0; k < o->nb; k++) {
        oldn[k] = o->b[k].np;
        oldp[k] = NEW(m, o->b[k].np + 1, i32);
        av_cpy_(oldp[k], o->b[k].pred, (iz)o->b[k].np * 4);
    }
    av_oedges_(o);
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            if (in->op != O_PHI) break;
            i64 *old = f->pool + in->imm + 1;
            GROW(m, f->pool, f->npool, f->cpool, f->npool + 1 + b->np);
            in = &f->ins[b->ins[j]];
            old = f->pool + in->imm + 1;
            i32 at = f->npool;
            f->pool[f->npool++] = b->np;
            for (i32 q = 0; q < b->np; q++) {
                i64 v = 0;
                for (i32 r = 0; r < oldn[k]; r++) if (oldp[k][r] == b->pred[q]) { v = old[r]; break; }
                f->pool[f->npool++] = v;
            }
            in->imm = at;
        }
    }
    av_odom_(o);
}

static i32 av_oresolve_(i32 *map, i32 v)
{
    while (map[v] && map[v] != v) v = map[v];
    return v;
}

// Copies and trivial phis: uses take the copied value directly.
static void av_ocopies_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 *map = NEW(m, f->nvals, i32);
    for (b32 ch = 1; ch;) {
        ch = 0;
        for (i32 i = 0; i < o->nrpo; i++) {
            av_ob *b = &o->b[o->rpo[i]];
            for (i32 j = 0; j < b->n; j++) {
                av_ins *in = &f->ins[b->ins[j]];
                if (in->op == O_CAST && in->type == f->vals[in->a].type && in->type != AV_F80) {
                    in->op = O_COPY;   // a cast to the same type
                }
                // a copy between integer types of one width class (as known
                // bits makes them) holds the same register: uses take the source
                av_type td = f->vals[in->dst].type, ts = in->op == O_COPY ? f->vals[in->a].type : 0;
                b32 same = td == ts || (av_isint_(td) && av_isint_(ts) && td != AV_I128 && ts != AV_I128
                                        && av_is64_(td) == av_is64_(ts));
                if (in->op == O_COPY && !(av_optbits_ & 1) && f->vals[in->dst].kind == V_REG && !map[in->dst]
                        && !av_omulti_(o, in->dst) && !av_omulti_(o, in->a) && same && ts != AV_F80) {
                    i32 src = av_oresolve_(map, in->a);
                    if (src != in->dst) { map[in->dst] = src; in->op = O_NOP; ch = 1; }
                } else if (in->op == O_PHI && !(av_optbits_ & 2) && !map[in->dst] && !av_omulti_(o, in->dst)) {
                    i64 n = f->pool[in->imm];
                    i32 same = 0;
                    b32 ok = 1;
                    for (i64 q = 0; q < n; q++) {
                        i32 a = (i32)f->pool[in->imm + 1 + q];
                        if (!a) continue;
                        a = av_oresolve_(map, a);
                        if (a == in->dst) continue;
                        if (same && a != same) { ok = 0; break; }
                        same = a;
                    }
                    if (ok && same) { map[in->dst] = same; in->op = O_NOP; ch = 1; }
                }
            }
        }
    }
    av_uslots u;
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            av_uslots_(f, in, &u);
            for (i32 q = 0; q < u.n; q++) if (map[*u.v[q]]) *u.v[q] = av_oresolve_(map, *u.v[q]);
            for (i32 q = 0; q < u.np; q++) if (u.pp[q] && map[u.pp[q]]) u.pp[q] = av_oresolve_(map, (i32)u.pp[q]);
        }
    }
}


// Algebra on SSA form: identities (x+0, x*1, x>>0, x&-1, ...), multiply
// and unsigned divide by powers of two as shifts, and branches on a
// widened value or a comparison with zero tested directly.
// Each SSA value's defining instruction (-1 for none, or several), and how
// many times every value is used, if nuse is wanted.
static i32 *av_odefs_(av_opt *o, i32 **nuse)
{
    av_fn *f = o->f;
    i32 nv = f->nvals;
    i32 *def = NEW(o->m, nv, i32);
    if (nuse) *nuse = NEW(o->m, nv, i32);
    for (i32 v = 0; v < nv; v++) def[v] = -1;
    av_uslots u;
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            i32 d = av_odef_(f, in);
            if (d && !av_omulti_(o, d) && (b->rpo >= 0 || !k)) def[d] = b->ins[j];
            if (!nuse) continue;
            av_uslots_(f, in, &u);
            for (i32 q = 0; q < u.n; q++) (*nuse)[*u.v[q]]++;
            for (i32 q = 0; q < u.np; q++) (*nuse)[u.pp[q]]++;
        }
    }
    return def;
}

// x in a constant range, from x >= lo & x <= hi (or > and <, signed or
// unsigned alike): t = x - lo, t <=u hi - lo. pos is where in block b the
// and is; def and nuse cover values below nv; 1 if done.
static b32 av_orange_(av_opt *o, av_ob *b, i32 pos, i32 *def, i32 *nuse, i32 nv)
{
    av_fn *f = o->f;
    av_ins *in = &f->ins[b->ins[pos]];
    i32 x = 0, nlo = 0, nhi = 0;
    i64 lo = 0, hi = 0;
    b32 uns = 0;
    for (i32 side = 0; side < 2; side++) {
        i32 c = side ? in->b : in->a;
        if (c >= nv || def[c] < 0 || nuse[c] != 1) return 0;
        av_ins *ci = &f->ins[def[c]];
        if (ci->op != O_CMP || f->vals[ci->b].kind != V_INT) return 0;
        av_type t = f->vals[ci->a].type;   // small types compare as I32
        if (!av_isint_(t) || t == AV_I128 || av_omulti_(o, ci->a) || (x && ci->a != x)) return 0;
        t = av_is64_(t) ? AV_I64 : AV_I32;
        x = ci->a;
        i64 k = f->vals[ci->b].imm;
        if (t == AV_I32) k = ci->sub >= AV_ULT ? (i64)(u32)k : (i64)(i32)k;
        u8 op = ci->sub;
        b32 u = op >= AV_ULT;
        if (op >= AV_ULT) op = (u8)(op - AV_ULT + AV_LT);
        if (side && u != uns) return 0;
        uns = u;
        i64 mx = t == AV_I32 ? (u ? 0xffffffffll : INT32_MAX) : (u ? -1 : INT64_MAX);
        i64 mn = t == AV_I32 ? (u ? 0 : INT32_MIN) : (u ? 0 : INT64_MIN);
        switch (op) {
        case AV_GE: lo = k; nlo++; break;
        case AV_GT: if (k == mx) return 0; lo = k + 1; nlo++; break;
        case AV_LE: hi = k; nhi++; break;
        case AV_LT: if (k == mn) return 0; hi = k - 1; nhi++; break;
        default: return 0;
        }
    }
    if (nlo != 1 || nhi != 1) return 0;
    if (uns ? (u64)lo > (u64)hi : lo > hi) return 0;
    av_type t = av_is64_(f->vals[x].type) ? AV_I64 : AV_I32;
    i32 d = av_onew_(o, O_BIN);
    in = &f->ins[b->ins[pos]];
    av_ins *si = &f->ins[d];
    si->sub = B_SUB;
    si->type = t;
    si->dst = av_newval_(f, t, V_REG);
    si->a = x;
    si->b = av_intval_(f, t, lo);
    si->line = in->line;
    si->file = in->file;
    in = &f->ins[b->ins[pos]];
    in->op = O_CMP;
    in->sub = AV_ULE;
    in->a = si->dst;
    in->b = av_intval_(f, t, (i64)((u64)hi - (u64)lo));
    GROW(o->m, b->ins, b->n, b->c, b->n + 1);
    for (i32 j = b->n; j > pos; j--) b->ins[j] = b->ins[j - 1];
    b->ins[pos] = d;
    b->n++;
    return 1;
}

static void av_opeep_(av_opt *o)
{
    av_fn *f = o->f;
    i32 nv = f->nvals, *nuse;
    i32 *def = av_odefs_(o, &nuse);
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            if (in->op == O_BIN && in->sub == B_AND && in->type == AV_I32 && !av_omulti_(o, in->dst)
                    && av_orange_(o, b, j, def, nuse, nv)) {
                j++;   // past the new subtraction
                continue;
            }
            if (in->op == O_BIN && av_isint_(in->type) && in->type != AV_I128 && !av_omulti_(o, in->dst)) {
                av_value *vb = &f->vals[in->b];
                if (vb->kind != V_INT) continue;
                i64 c = vb->imm;
                b32 w64 = av_is64_(in->type);
                u64 ones = w64 ? ~(u64)0 : 0xffffffffu;
                i32 sh = -1;
                if (c > 0 && !(c & (c - 1))) for (sh = 0; ((u64)1 << sh) != (u64)c; sh++) ;
                u8 op = in->sub;
                b32 small = av_issmall_(in->type);
                if (op == B_SUB) {   // x - c as x + -c, so that sums gather
                    op = in->sub = B_ADD;
                    c = (i64)(0 - (u64)c);
                    if (!w64) c = (i32)c;
                    in->b = av_intval_(f, in->type == AV_PTR ? AV_I64 : in->type, c);   // the op's type: a u8 26 has no -26
                }
                // (u8) y & c, c within the small type: y & c (the cast only
                // clears bits the mask clears too)
                if (op == B_AND && c >= 0 && in->a < nv && def[in->a] >= 0) {
                    av_ins *ci = &f->ins[def[in->a]];
                    av_type ct = ci->type, yt = ci->op == O_CAST ? f->vals[ci->a].type : 0;
                    if (ci->op == O_CAST && ci->sub != K_BITS && (ct == AV_U8 || ct == AV_U16)
                            && c <= (ct == AV_U8 ? 0xff : 0xffff) && av_isint_(yt) && yt != AV_I128
                            && !av_is64_(yt) && !w64 && !av_omulti_(o, ci->a)) {
                        in->a = ci->a;
                    }
                }
                // (x + c1) + c2: x + (c1 + c2), as all integer adds wrap
                for (i32 guard = 0; op == B_ADD && guard < 8; guard++) {
                    i32 x = in->a;
                    if (x >= nv || def[x] < 0) break;
                    av_ins *xi = &f->ins[def[x]];
                    if (xi->op != O_BIN || (xi->sub != B_ADD && xi->sub != B_SUB) || xi->type != in->type
                            || f->vals[xi->b].kind != V_INT || av_omulti_(o, xi->a)) break;
                    i64 c2 = f->vals[xi->b].imm;
                    c = (i64)((u64)c + (xi->sub == B_ADD ? (u64)c2 : 0 - (u64)c2));
                    if (!w64) c = (i32)c;
                    in->b = av_intval_(f, in->type == AV_PTR ? AV_I64 : in->type, c);
                    in->a = xi->a;
                }
                if (((op == B_ADD || op == B_SUB || op == B_OR || op == B_XOR || op == B_SHL
                      || op == B_SHR || op == B_USHR) && c == 0)
                        || ((op == B_MUL || op == B_DIV || op == B_UDIV) && c == 1)
                        || (op == B_AND && ((u64)c & ones) == ones && !small)) {
                    if (f->vals[in->a].type == in->type) {   // just the operand
                        in->op = O_COPY;
                        in->b = 0;
                        in->sub = 0;
                    }
                } else if (op == B_MUL && sh > 0 && !small) {
                    in->sub = B_SHL;
                    in->b = av_intval_(f, w64 ? AV_I64 : AV_I32, sh);
                } else if (op == B_UDIV && sh > 0 && !small) {
                    in->sub = B_USHR;
                    in->b = av_intval_(f, w64 ? AV_I64 : AV_I32, sh);
                } else if (op == B_UREM && sh >= 0 && !small) {
                    in->sub = B_AND;
                    in->b = av_intval_(f, in->type == AV_PTR ? AV_I64 : in->type, c - 1);
                }
                continue;
            }
            if (in->op != O_BR) continue;
            // branch on x itself, not on its widening or on x != 0
            for (i32 guard = 0; guard < 4; guard++) {
                i32 c = in->a;
                if (c >= nv || def[c] < 0 || nuse[c] != 1) break;
                av_ins *d = &f->ins[def[c]];
                if (d->op == O_CAST && d->sub != K_BITS && av_isint_(d->type) && d->type != AV_I128
                        && av_isint_(f->vals[d->a].type) && f->vals[d->a].type != AV_I128
                        && o->m->types[d->type].size >= o->m->types[f->vals[d->a].type].size) {
                    in->a = d->a;
                    continue;
                }
                if (d->op == O_CMP && d->sub == AV_NE && av_isint_(f->vals[d->a].type)
                        && f->vals[d->a].type != AV_I128 && f->vals[d->b].kind == V_INT && !f->vals[d->b].imm) {
                    in->a = d->a;
                    continue;
                }
                // on x == 0: on x, the other way (!x, !!x)
                if (d->op == O_CMP && d->sub == AV_EQ && av_isint_(f->vals[d->a].type)
                        && f->vals[d->a].type != AV_I128 && f->vals[d->b].kind == V_INT && !f->vals[d->b].imm) {
                    in->a = d->a;
                    i32 t = in->b;
                    in->b = (i32)in->imm;
                    in->imm = t;
                    continue;
                }
                break;
            }
        }
    }
}

// Known bits: how many low bits of each value's register can be nonzero
// (small types are kept extended in the whole register; an i32's upper half
// may hold anything, so 64 unless an instruction is known to clear it).
// Casts that would not change the register become copies, as do masks that
// clear nothing and x == 1, x != 0 on values that are 0 or 1.
static i32 av_obitw_(av_fn *f, i32 *w, i32 v)
{
    av_value *x = &f->vals[v];
    if (x->kind == V_INT) {
        u64 c = (u64)x->imm;
        // a narrow negative constant: mov r32 clears the upper half, but
        // a store to a spill slot extends the sign (either may happen)
        if (!av_is64_(x->type) && ((c >> 31) & 1)) return 64;
        if (!av_is64_(x->type)) c &= 0xffffffffu;
        i32 n = 0;
        while (n < 64 && c >> n) n++;
        return n;
    }
    if (x->kind == V_REG && w[v] >= 0) return w[v];
    return x->type == AV_U8 ? 8 : x->type == AV_U16 ? 16 : 64;
}

static i32 av_obitins_(av_fn *f, i32 *w, av_ins *in)
{
    av_type t = in->type;
    i32 tb = t == AV_U8 ? 8 : t == AV_U16 ? 16 : 64;
    i32 sz = av_is64_(t) ? 64 : 32;
    i32 wa = in->a ? av_obitw_(f, w, in->a) : 64, r = 64;
    switch (in->op) {
    case O_COPY: r = wa; break;
    case O_CMP:  r = av_isint_(t) ? 1 : 64; break;
    case O_UN:   r = in->sub == U_CTZ || in->sub == U_CLZ || in->sub == U_POPCNT ? 7 : 64; break;
    case O_SELECT: {
        i32 wb = av_obitw_(f, w, in->b);
        r = wa > wb ? wa : wb;
    } break;
    case O_LOAD: r = t == AV_U8 ? 8 : t == AV_U16 ? 16 : t == AV_I32 ? 32 : 64; break;
    case O_PHI: {
        r = 0;
        i64 n = f->pool[in->imm];
        for (i64 k = 0; k < n; k++) {
            i32 x = (i32)f->pool[in->imm + 1 + k];
            i32 wx = x ? av_obitw_(f, w, x) : 64;
            if (wx > r) r = wx;
        }
    } break;
    case O_CAST: {
        av_type from = f->vals[in->a].type;
        if (!av_isint_(from) || !av_isint_(t) || t == AV_I128 || from == AV_I128 || in->sub == K_BITS) break;
        if (av_is64_(from) && av_is64_(t)) r = wa;
        else if (av_is64_(t)) r = in->sub == K_UNSIGNED ? (wa < 32 ? wa : 32) : (wa < 32 ? wa : 64);
        else if (t == AV_U8) r = wa < 8 ? wa : 8;
        else if (t == AV_U16) r = wa < 16 ? wa : 16;
        else if (t == AV_I8) r = wa < 8 ? wa : 64;
        else if (t == AV_I16) r = wa < 16 ? wa : 64;
        else r = wa;   // to i32: nothing done
    } break;
    case O_BIN: {
        if (!av_isint_(t) || t == AV_I128) break;
        i32 wb = av_obitw_(f, w, in->b);
        av_value *vb = &f->vals[in->b];
        i64 c = vb->kind == V_INT ? vb->imm & (sz - 1) : -1;
        if (sz == 32) { if (wa > 32) wa = 32; if (wb > 32) wb = 32; }
        switch (in->sub) {
        case B_AND:  r = wa < wb ? wa : wb; break;
        case B_OR: case B_XOR: r = wa > wb ? wa : wb; break;
        case B_ADD:  r = (wa > wb ? wa : wb) + 1; break;
        case B_MUL:  r = wa + wb; break;
        case B_UDIV: r = wa; break;
        case B_UREM: r = wa < wb ? wa : wb; break;
        case B_SHL:  r = c >= 0 ? wa + (i32)c : sz; break;
        case B_USHR: r = c >= 0 ? (wa > c ? wa - (i32)c : 0) : wa; break;
        case B_SHR:  r = wa < sz ? (c >= 0 ? (wa > c ? wa - (i32)c : 0) : wa) : sz; break;
        default:     r = sz; break;
        }
        if (r > sz) r = sz;
        // small types are brought back to their extended form (and, or,
        // xor keep it); a signed one is extended from its sign bit
        if ((t == AV_I8 && r > 7) || (t == AV_I16 && r > 15)) r = 64;
    } break;
    default: break;
    }
    return r < tb ? r : tb;
}

static void av_obits_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 nv = f->nvals;
    i32 *w = NEW(m, nv, i32);
    for (i32 v = 0; v < nv; v++) w[v] = -1;
    // optimistic start for single definitions; widths only grow
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            i32 d = in->op == O_CALL || in->op == O_ASM ? 0 : av_odef_(f, in);
            if (d && f->vals[d].kind == V_REG && !av_omulti_(o, d) && av_isint_(f->vals[d].type)) w[d] = 0;
        }
    }
    for (b32 changed = 1; changed; ) {
        changed = 0;
        for (i32 k = 0; k < o->nb; k++) {
            av_ob *b = &o->b[k];
            for (i32 j = 0; j < b->n; j++) {
                av_ins *in = &f->ins[b->ins[j]];
                i32 d = in->dst;
                if (!d || d >= nv || w[d] < 0 || av_odef_(f, in) != d) continue;
                i32 r = av_obitins_(f, w, in);
                if (r > w[d]) { w[d] = r; changed = 1; }
            }
        }
    }
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            if (!in->dst || in->dst >= nv || w[in->dst] < 0) continue;
            av_type t = in->type;
            i32 wa = in->a ? av_obitw_(f, w, in->a) : 64;
            b32 tocopy = 0;
            if (in->op == O_CAST && in->sub != K_BITS && av_isint_(t) && t != AV_I128) {
                av_type from = f->vals[in->a].type;
                if (av_isint_(from) && from != AV_I128) {
                    i32 keep = t == AV_U8 ? 8 : t == AV_U16 ? 16 : t == AV_I8 ? 7 : t == AV_I16 ? 15
                             : av_is64_(t) && !av_is64_(from) ? (in->sub == K_UNSIGNED ? 32 : 31) : 64;
                    tocopy = wa <= keep;
                }
            } else if (in->op == O_BIN && in->sub == B_AND && av_isint_(t) && t != AV_I128
                       && f->vals[in->b].kind == V_INT && f->vals[in->a].type == t) {
                u64 mask = wa >= 64 ? ~(u64)0 : ((u64)1 << wa) - 1;
                tocopy = ((u64)f->vals[in->b].imm & mask) == mask;
            } else if (in->op == O_CMP && av_isint_(f->vals[in->a].type) && f->vals[in->a].type != AV_I128
                       && f->vals[in->b].kind == V_INT && wa <= 1) {
                i64 c = f->vals[in->b].imm;
                tocopy = (in->sub == AV_EQ && c == 1) || (in->sub == AV_NE && c == 0);
            } else if (in->op == O_SELECT) {   // c ? 1 : 0 on a c of 0 or 1; c ? x : x
                av_value *x = &f->vals[in->a], *y = &f->vals[in->b];
                if (x->kind == V_INT && x->imm == 1 && y->kind == V_INT && !y->imm
                        && av_obitw_(f, w, in->idx) <= 1) {
                    in->a = in->idx;
                    tocopy = 1;
                } else {
                    tocopy = in->a == in->b;
                }
            }
            if (tocopy) {
                in->op = O_COPY;
                in->sub = 0;
                in->b = in->idx = 0;
            }
        }
    }
}

// If-conversion: a branch around a few cheap instructions whose only effect
// is the values of phis becomes those instructions done unconditionally and
// selects (cmov) for the phis: a diamond (H -> T, F -> J) or a triangle
// (H -> T -> J, H -> J).
// all speculatable; n counts operations (copies and casts are mostly free)
static b32 av_ospec_(av_opt *o, av_ob *b, i32 *n)
{
    av_fn *f = o->f;
    if (b->n > 10) return 0;
    for (i32 j = 0; j < b->n - 1; j++) {
        av_ins *in = &f->ins[b->ins[j]];
        if (in->op == O_NOP) continue;
        *n += in->op != O_COPY && in->op != O_CAST;
        if (*n > 4 || !in->dst || av_omulti_(o, in->dst) || !av_isint_(in->type) || in->type == AV_I128) return 0;
        if (in->op == O_BIN && in->sub != B_DIV && in->sub != B_UDIV && in->sub != B_REM && in->sub != B_UREM) continue;
        if (in->op == O_COPY || in->op == O_UN || in->op == O_CMP) continue;
        if (in->op == O_CAST && av_isint_(f->vals[in->a].type) && f->vals[in->a].type != AV_I128) continue;
        return 0;
    }
    return f->ins[b->ins[b->n - 1]].op == O_JMP;
}

// one round: each block takes part in one conversion, as edges change
static b32 av_oifround_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    u8 *done = NEW(m, o->nb, u8);
    b32 changed = 0;
    for (i32 h = 0; h < o->nb; h++) {
        av_ob *hb = &o->b[h];
        if (hb->rpo < 0 || !hb->n || done[h]) continue;
        av_ins *br = &f->ins[hb->ins[hb->n - 1]];
        if (br->op != O_BR || f->vals[br->a].kind != V_REG) continue;
        i32 t = o->lblk[br->b], e = o->lblk[(i32)br->imm];
        if (t == e || t == h || e == h) continue;
        av_ob *tb = &o->b[t], *eb = &o->b[e];
        // the join, and which arms are blocks of their own
        i32 j = -1;
        b32 armt = tb->np == 1 && tb->ns == 1, arme = eb->np == 1 && eb->ns == 1;
        if (armt && arme && tb->succ[0] == eb->succ[0]) j = tb->succ[0];
        else if (armt && tb->succ[0] == e) { j = e; arme = 0; }
        else if (arme && eb->succ[0] == t) { j = t; armt = 0; }
        if (j <= 0 || j == h || o->b[j].np != 2 || done[t] || done[e] || done[j]) continue;
        av_ob *jb = &o->b[j];
        i32 n = 0;
        if ((armt && !av_ospec_(o, tb, &n)) || (arme && !av_ospec_(o, eb, &n))) continue;
        // the edges into j: from the true side and from the false side
        i32 pt = armt ? t : h, pe = arme ? e : h, qt = -1, qe = -1;
        for (i32 q = 0; q < 2; q++) {
            if (jb->pred[q] == pt && qt < 0) qt = q;
            else if (jb->pred[q] == pe && qe < 0) qe = q;
        }
        if (qt < 0 || qe < 0) continue;
        b32 ok = 1;
        i32 nphi = 0;
        for (i32 k = 0; k < jb->n && ok; k++) {
            av_ins *in = &f->ins[jb->ins[k]];
            if (in->op != O_PHI) break;
            i32 vt = (i32)f->pool[in->imm + 1 + qt], ve = (i32)f->pool[in->imm + 1 + qe];
            ok = ++nphi <= 4 && av_isint_(in->type) && in->type != AV_I128 && vt && ve
              && (f->vals[vt].kind == V_REG || f->vals[vt].kind == V_INT)
              && (f->vals[ve].kind == V_REG || f->vals[ve].kind == V_INT);
        }
        if (!ok) continue;
        // the arms' instructions, then the selects, go before h's branch
        i32 cond = br->a, term = hb->ins[--hb->n];
        av_ob *arms[2] = {armt ? tb : 0, arme ? eb : 0};
        for (i32 a = 0; a < 2; a++) {
            if (!arms[a]) continue;
            for (i32 k = 0; k < arms[a]->n - 1; k++) {
                av_obpush_(m, &hb->ins, &hb->n, &hb->c, arms[a]->ins[k]);
                hb = &o->b[h];
            }
            arms[a]->n = 0;
            arms[a]->rpo = -1;
        }
        for (i32 k = 0; k < jb->n; k++) {
            av_ins *in = &f->ins[jb->ins[k]];
            if (in->op != O_PHI) break;
            i32 vt = (i32)f->pool[in->imm + 1 + qt], ve = (i32)f->pool[in->imm + 1 + qe];
            in->op = O_SELECT;
            in->idx = cond;
            in->a = vt;
            in->b = ve;
            in->imm = 0;
            av_obpush_(m, &hb->ins, &hb->n, &hb->c, jb->ins[k]);
            hb = &o->b[h];
            jb->ins[k] = -1;
        }
        i32 w = 0;
        for (i32 k = 0; k < jb->n; k++) if (jb->ins[k] >= 0) jb->ins[w++] = jb->ins[k];
        jb->n = w;
        av_ins *tm = &f->ins[term];
        tm->op = O_JMP;
        tm->imm = jb->lbl;
        tm->a = tm->b = 0;
        av_obpush_(m, &hb->ins, &hb->n, &hb->c, term);
        done[h] = done[t] = done[e] = done[j] = 1;
        changed = 1;
    }
    return changed;
}

static void av_oifconv_(av_opt *o)   // rounds for ifs nested in ifs
{
    for (i32 round = 0; round < 4 && av_oifround_(o); round++) av_orecfg_(o);
}

// Address arithmetic into loads and stores, in SSA form (values do not
// change, so any number of uses fold): base + constant, base + index,
// base + index << k. Dead code removal then drops the adds.
static void av_oaddr_(av_opt *o)
{
    av_fn *f = o->f;
    i32 *def = av_odefs_(o, 0);
    #define SSAREG(v) (f->vals[v].kind == V_REG && !av_omulti_(o, v))
    #define DEFOF(v) (SSAREG(v) && def[v] >= 0 ? &f->ins[def[v]] : 0)
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        if (b->rpo < 0) continue;
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            if ((in->op != O_LOAD && in->op != O_STORE) || av_isagg_(in->type) || in->type == AV_F80) continue;
            for (;;) {
                av_ins *di = DEFOF(in->a);
                if (!di || di->op != O_BIN || di->sub != B_ADD || !av_is64_(di->type)) break;
                i32 x = di->a, y = di->b;
                if (f->vals[x].kind == V_INT) { x = di->b; y = di->a; }
                av_value *vx = &f->vals[x], *vy = &f->vals[y];
                if (vy->kind == V_INT) {
                    if (!av_fits32_(in->imm + vy->imm)) break;
                    if (!SSAREG(x) && vx->kind != V_SLOT && vx->kind != V_SYM) break;
                    if (in->idx && vx->kind != V_REG) break;
                    in->a = x;
                    in->imm += vy->imm;
                    continue;
                }
                // a symbol or a stack object as the base: its address goes in a register
                if (in->idx || !(SSAREG(x) || vx->kind == V_SYM || vx->kind == V_SLOT)
                        || !SSAREG(y) || !av_is64_(vy->type)) break;
                av_ins *si = DEFOF(y);
                i32 sc = -1;
                if (si && si->op == O_BIN && f->vals[si->b].kind == V_INT && SSAREG(si->a)
                        && av_is64_(si->type) && av_is64_(f->vals[si->a].type)) {
                    i64 c = f->vals[si->b].imm;
                    if (si->sub == B_MUL) sc = c == 1 ? 0 : c == 2 ? 1 : c == 4 ? 2 : c == 8 ? 3 : -1;
                    if (si->sub == B_SHL && c >= 0 && c <= 3) sc = (i32)c;
                }
                in->a = x;
                in->idx = sc >= 0 ? si->a : y;
                in->scale = (u8)(sc >= 0 ? sc : 0);
                break;
            }
        }
    }
    #undef DEFOF
    #undef SSAREG
}

// Value numbering of pure instructions over the dominator tree, and of
// loads: memory has a generation, new after anything that may write it
// (and at a block with several predecessors); a load in the same
// generation as an earlier load or store of the same address and type
// takes its value.
typedef struct { u64 h; i32 ins; i32 next; i32 gen; } av_gvne;

static u64 av_memhash_(av_ins *in, i32 gen)
{
    u64 h = ((u64)in->a * 0x9e3779b97f4a7c15u) ^ ((u64)in->idx * 0xff51afd7ed558ccdu)
          ^ ((u64)in->imm * 0xc4ceb9fe1a85ec53u) ^ ((u64)gen << 20) ^ ((u64)in->scale << 8) ^ (u64)in->type;
    h *= 0x100000001b3u;
    return h ^ (h >> 31) ^ 0x5bd1e995u;
}

static b32 av_writesmem_(av_ins *in)
{
    switch (in->op) {
    case O_STORE: case O_CALL: case O_COPYMEM: case O_ATOMIC: case O_ASM: case O_VASTART:
    case O_VAARG: case O_SPRESTORE: case O_ALLOCA:
        return 1;
    case O_LOAD:
        return in->sub;   // volatile: an ordering point
    }
    return 0;
}

static u64 av_gvnhash_(av_ins *in, i32 a, i32 b)
{
    u64 h = (u64)in->op * 0x9e3779b97f4a7c15u ^ (u64)in->sub * 0x100000001b3u ^ (u64)in->type;
    h = (h ^ (u64)a) * 0xff51afd7ed558ccdu;
    h = (h ^ (u64)b) * 0xc4ceb9fe1a85ec53u;
    return h ^ (h >> 29);
}

// The memory generations at the start of join block k: those at the end of
// its immediate dominator, renewed by every write in the blocks on paths
// between them (k itself included, through a loop). 0 when the paths are
// too many to look at.
static b32 av_ojoingen_(av_opt *o, i32 k, u8 const *cmap, i32 nc, i32 *cur, i32 const *genend,
                        i32 *ngen, i32 *seen, i32 *stamp, i32 *dfs)
{
    av_fn *f = o->f;
    av_ob *b = &o->b[k];
    i32 d = b->idom, n = 0, sp = 0, st = ++*stamp;
    for (i32 c = 0; c <= nc; c++) cur[c] = genend[(iz)d * (nc + 1) + c];
    seen[d] = st;
    for (i32 q = 0; q < b->np; q++) {
        i32 p = b->pred[q];
        if (seen[p] != st) { seen[p] = st; dfs[sp++] = p; }
    }
    while (sp) {
        i32 x = dfs[--sp];
        av_ob *xb = &o->b[x];
        if (++n > 64 || xb->rpo < 0) return 0;
        for (i32 j = 0; j < xb->n; j++) {
            av_ins *in = &f->ins[xb->ins[j]];
            if (!av_writesmem_(in)) continue;
            if (in->op == O_STORE && in->alias) {
                cur[cmap[in->alias]] = ++*ngen;
                cur[0] = ++*ngen;
            } else {
                ++*ngen;
                for (i32 c = 0; c <= nc; c++) cur[c] = *ngen;
            }
        }
        for (i32 q = 0; q < xb->np; q++) {
            i32 p = xb->pred[q];
            if (seen[p] != st) { seen[p] = st; dfs[sp++] = p; }
        }
    }
    return 1;
}

static void av_ognn_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 cap = 1;
    while (cap < 2*f->nins + 16) cap *= 2;
    i32 *head = NEW(m, cap, i32);   // bucket -> entry index + 1
    av_gvne *e = NEW(m, f->nins + 1, av_gvne);
    i32 ne = 0;
    i32 *map = NEW(m, f->nvals, i32);
    i32 *wstk = NEW(m, 2*(o->nb + 1), i32), wsp = 0;
    // equal constants as one value, so operations on them compare equal
    {
        i32 ccap = 64;
        while (ccap < 2*f->nvals) ccap *= 2;
        i32 *ct = NEW(m, ccap, i32);
        for (i32 v = 1; v < f->nvals; v++) {
            av_value *x = &f->vals[v];
            if (x->kind != V_INT) continue;
            u64 h = ((u64)x->imm * 0x9e3779b97f4a7c15u) ^ ((u64)x->type * 0xff51afd7ed558ccdu);
            for (u64 at = h >> 7;; at++) {
                i32 *slot = &ct[at & (u64)(ccap - 1)];
                if (!*slot) { *slot = v; break; }
                av_value *y = &f->vals[*slot];
                if (y->imm == x->imm && y->type == x->type) { map[v] = *slot; break; }
            }
        }
    }
    // memory generations: cur[0] for loads of class 0 (new after any
    // write), cur[x] for a class (new after a store of the class, or a
    // write of unknown class); a block's are its only predecessor's
    u8 cmap[256] = {0};
    i32 nc = 0;
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if ((in->op == O_LOAD || in->op == O_STORE) && in->alias && !cmap[in->alias] && nc < 254) cmap[in->alias] = (u8)++nc;
    }
    i32 *mark = NEW(m, o->nb, i32), *genend = NEW(m, (iz)o->nb * (nc + 1), i32), ngen = 0;
    i32 *cur = NEW(m, nc + 1, i32);
    i32 *seen = NEW(m, o->nb, i32), stamp = 0, *dfs = NEW(m, o->nb + 1, i32);
    wstk[wsp++] = 0;
    wstk[wsp++] = 0;
    while (wsp) {
        i32 phase = wstk[--wsp], k = wstk[--wsp];
        av_ob *b = &o->b[k];
        if (phase) {   // leaving: drop entries made in this block
            while (ne > mark[k]) {
                ne--;
                u64 bk = e[ne].h & (u64)(cap - 1);
                head[bk] = e[ne].next;
            }
            continue;
        }
        mark[k] = ne;
        if (k && b->np == 1 && b->pred[0] == b->idom) {
            for (i32 c = 0; c <= nc; c++) cur[c] = genend[(iz)b->pred[0] * (nc + 1) + c];
        } else if (k && b->idom >= 0 && av_ojoingen_(o, k, cmap, nc, cur, genend, &ngen, seen, &stamp, dfs)) {
            // a join: its dominator's memory, after what the paths between write
        } else {
            ++ngen;
            for (i32 c = 0; c <= nc; c++) cur[c] = ngen;
        }
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            av_uslots u;
            av_uslots_(f, in, &u);
            for (i32 q = 0; q < u.n; q++) if (map[*u.v[q]]) *u.v[q] = map[*u.v[q]];
            for (i32 q = 0; q < u.np; q++) if (u.pp[q] && map[u.pp[q]]) u.pp[q] = map[u.pp[q]];
            b32 isload = in->op == O_LOAD && !in->sub && f->vals[in->dst].kind == V_REG
                         && in->type != AV_F80 && !av_omulti_(o, in->dst) && !av_omulti_(o, in->a)
                         && !(in->idx && av_omulti_(o, in->idx));
            if (av_writesmem_(in)) {
                if (in->op == O_STORE && in->alias) {
                    cur[cmap[in->alias]] = ++ngen;
                    cur[0] = ++ngen;
                } else {
                    ++ngen;
                    for (i32 c = 0; c <= nc; c++) cur[c] = ngen;
                }
                // a store: a later load of the same place reads the value stored
                if (in->op != O_STORE || in->sub || av_omulti_(o, in->a) || av_omulti_(o, in->b)
                        || (in->idx && av_omulti_(o, in->idx)) || in->type == AV_F80
                        || av_isagg_(in->type) || f->vals[in->b].kind == V_SLOT) continue;
                isload = 1;
            }
            if (isload) {
                i32 gen = cur[cmap[in->alias]];
                u64 h = av_memhash_(in, gen);
                i32 found = 0;
                for (i32 x = head[h & (u64)(cap - 1)]; x && in->op == O_LOAD; x = e[x - 1].next) {
                    av_ins *c = &f->ins[e[x - 1].ins];
                    if (e[x - 1].h != h || e[x - 1].gen != gen || c->a != in->a || c->idx != in->idx
                            || c->scale != in->scale || c->imm != in->imm || c->type != in->type) continue;
                    found = c->op == O_STORE ? c->b : c->dst;
                    break;
                }
                if (found) {
                    map[in->dst] = found;
                    in->op = O_NOP;
                    continue;
                }
                u64 bk = h & (u64)(cap - 1);
                e[ne].h = h;
                e[ne].gen = gen;
                e[ne].ins = b->ins[j];
                e[ne].next = head[bk];
                head[bk] = ++ne;
                continue;
            }
            b32 vop = in->op == O_VOP && av_opure_(f, in);
            if (in->op != O_BIN && in->op != O_UN && in->op != O_CMP && in->op != O_CAST && !vop
                    && !(in->op == O_COPY && f->vals[in->a].kind == V_REG)) continue;
            if (!in->dst || f->vals[in->dst].kind != V_REG) continue;
            if (av_omulti_(o, in->dst) || av_omulti_(o, in->a)
                    || ((in->op == O_BIN || in->op == O_CMP || vop) && av_omulti_(o, in->b))
                    || (vop && av_omulti_(o, in->idx))) continue;
            if (in->type == AV_F80) continue;
            i32 a = in->a, bb = in->op == O_BIN || in->op == O_CMP || vop ? in->b : 0;
            b32 comm = (in->op == O_BIN && (in->sub == B_ADD || in->sub == B_MUL || in->sub == B_AND
                                            || in->sub == B_OR || in->sub == B_XOR))
                    || (in->op == O_CMP && (in->sub == AV_EQ || in->sub == AV_NE));
            if (comm && bb < a) { i32 t = a; a = bb; bb = t; }
            u64 h = av_gvnhash_(in, a, bb);
            i32 found = 0;
            for (i32 x = head[h & (u64)(cap - 1)]; x; x = e[x - 1].next) {
                av_ins *c = &f->ins[e[x - 1].ins];
                if (e[x - 1].h != h || c->op != in->op || c->sub != in->sub || c->type != in->type) continue;
                if (vop && (c->idx != in->idx || c->imm != in->imm)) continue;
                i32 ca = c->a, cb = c->op == O_BIN || c->op == O_CMP || vop ? c->b : 0;
                if (comm && cb < ca) { i32 t = ca; ca = cb; cb = t; }
                if (ca == a && cb == bb && f->vals[c->dst].type == f->vals[in->dst].type) { found = c->dst; break; }
            }
            if (found) {
                map[in->dst] = found;
                in->op = O_NOP;
                continue;
            }
            u64 bk = h & (u64)(cap - 1);
            e[ne].h = h;
            e[ne].gen = 0;
            e[ne].ins = b->ins[j];
            e[ne].next = head[bk];
            head[bk] = ++ne;
        }
        for (i32 c = 0; c <= nc; c++) genend[(iz)k * (nc + 1) + c] = cur[c];
        // phi arguments in successors
        for (i32 si = 0; si < b->ns; si++) {
            av_ob *s = &o->b[b->succ[si]];
            for (i32 j = 0; j < s->n; j++) {
                av_ins *pi = &f->ins[s->ins[j]];
                if (pi->op != O_PHI) break;
                for (i32 q = 0; q < s->np; q++) {
                    i32 a = (i32)f->pool[pi->imm + 1 + q];
                    if (s->pred[q] == k && a && map[a]) f->pool[pi->imm + 1 + q] = map[a];
                }
            }
        }
        wstk[wsp++] = k;
        wstk[wsp++] = 1;
        for (i32 x = b->nk - 1; x >= 0; x--) {
            wstk[wsp++] = b->kid[x];
            wstk[wsp++] = 0;
        }
    }
}

// Remove instructions whose results are unused and that have no effects.
static void av_odce_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 nv = f->nvals;
    u8 *live = NEW(m, nv, u8);
    // every definition of each value (variables kept out of SSA have several)
    i32 *defi = NEW(m, nv, i32), *dnext = NEW(m, f->nins + 1, i32);
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            i32 d = av_odef_(f, in);
            if (!d) continue;
            dnext[b->ins[j]] = defi[d];
            defi[d] = b->ins[j] + 1;
        }
    }
    i32 *wl = NEW(m, f->nins + nv + 1, i32), n = 0;
    av_uslots u;
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            b32 pure = in->op == O_NOP || av_opure_(f, in)
                    || (in->op == O_LOAD && !in->sub && f->vals[in->dst].kind == V_REG)
                    || in->op == O_SPSAVE;
            i32 d = av_odef_(f, in);
            if (pure && d) continue;
            if (in->op == O_NOP) continue;
            av_uslots_(f, in, &u);
            for (i32 q = 0; q < u.n + u.np; q++) {
                i32 x = q < u.n ? *u.v[q] : (i32)u.pp[q - u.n];
                if (x && !live[x]) { live[x] = 1; wl[n++] = x; }
            }
            if (d && !live[d]) { live[d] = 1; wl[n++] = d; }
        }
    }
    while (n) {
        i32 v = wl[--n];
        for (i32 di = defi[v]; di; di = dnext[di - 1]) {
            av_ins *in = &f->ins[di - 1];
            av_uslots_(f, in, &u);
            for (i32 q = 0; q < u.n + u.np; q++) {
                i32 x = q < u.n ? *u.v[q] : (i32)u.pp[q - u.n];
                if (x && !live[x]) { live[x] = 1; wl[n++] = x; }
            }
        }
    }
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        i32 w = 0;
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            i32 d = av_odef_(f, in);
            if (in->op == O_NOP) continue;
            if (d && !live[d] && (av_opure_(f, in) || (in->op == O_LOAD && !in->sub) || in->op == O_SPSAVE)) {
                in->op = O_NOP;
                continue;
            }
            b->ins[w++] = b->ins[j];
        }
        b->n = w;
    }
}

// Loop invariant code motion: pure instructions whose operands come from
// outside a loop move to its preheader.
// whether a load may run before its loop: it is in the header (run on
// every entry), or its address was dereferenced already, in a block
// that dominates the preheader
static b32 av_olicmload_(av_opt *o, av_ins *in, b32 inheader, i32 pre)
{
    av_fn *f = o->f;
    if (in->sub || f->vals[in->dst].kind != V_REG) return 0;
    if (inheader) return 1;
    i32 steps = 0;
    for (i32 k = pre; k >= 0 && steps < 16; k = k ? o->b[k].idom : -1, steps++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            av_ins *x = &f->ins[b->ins[j]];
            if ((x->op == O_LOAD || x->op == O_STORE) && x->a == in->a && !x->idx && !in->idx
                    && x->imm - in->imm < 4096 && in->imm - x->imm < 4096) return 1;
        }
        if (!k) break;
    }
    return 0;
}

static void av_olicm_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 nb0 = o->nb;
    u8 *inl = NEW(m, nb0 + 1, u8);
    i32 *stk = NEW(m, nb0 + 1, i32);
    i32 *defb = NEW(m, f->nvals, i32);
    for (i32 v = 0; v < f->nvals; v++) defb[v] = -1;
    for (i32 k = 0; k < nb0; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            i32 d = av_odef_(f, &f->ins[b->ins[j]]);
            if (d) defb[d] = k;
        }
    }
    for (i32 p = 0; p < f->nparams; p++) defb[f->params[p]] = 0;
    // headers in reverse postorder, so outer loops come first
    for (i32 ri = 0; ri < o->nrpo; ri++) {
        i32 h = o->rpo[ri];
        av_ob *hb = &o->b[h];
        // back edges into h
        i32 nlatch = 0;
        for (i32 j = 0; j < hb->np; j++) {
            i32 p = hb->pred[j];
            if (o->b[p].rpo >= 0 && av_odominates_(o, h, p)) nlatch++;
        }
        if (!nlatch) continue;
        // the loop body
        for (i32 k = 0; k < o->nb; k++) inl[k] = 0;
        i32 sp = 0;
        inl[h] = 1;
        for (i32 j = 0; j < hb->np; j++) {
            i32 p = hb->pred[j];
            if (o->b[p].rpo >= 0 && av_odominates_(o, h, p) && !inl[p]) { inl[p] = 1; stk[sp++] = p; }
        }
        while (sp) {
            av_ob *x = &o->b[stk[--sp]];
            for (i32 j = 0; j < x->np; j++) {
                i32 p = x->pred[j];
                if (o->b[p].rpo >= 0 && !inl[p]) { inl[p] = 1; stk[sp++] = p; }
            }
        }
        // a preheader: the only predecessor from outside, jumping only here
        i32 outside = -1, nout = 0;
        for (i32 j = 0; j < hb->np; j++) {
            if (!inl[hb->pred[j]] && o->b[hb->pred[j]].rpo >= 0) {
                if (outside != hb->pred[j]) nout++;
                outside = hb->pred[j];
            }
        }
        if (nout != 1 || o->b[outside].ns != 1) continue;
        // a big loop (an interpreter's dispatch, say) already wants every
        // register: values hoisted out of it would only be spilled
        i32 nblk = 0;
        for (i32 k = 0; k < o->nb; k++) nblk += inl[k];
        if (nblk > 48) continue;
        av_ob *pre = &o->b[outside];
        // loads move too when nothing in the loop writes their memory:
        // anyw, a write of unknown class; wcls, the classes stored
        b32 anyw = 0, anyst = 0;
        u8 wcls[256] = {0};
        for (i32 k = 0; k < o->nb && !anyw; k++) {
            if (!inl[k]) continue;
            for (i32 j = 0; j < o->b[k].n && !anyw; j++) {
                av_ins *x = &f->ins[o->b[k].ins[j]];
                if (!av_writesmem_(x)) continue;
                if (x->op == O_STORE && x->alias) { wcls[x->alias] = 1; anyst = 1; }
                else anyw = 1;
            }
        }
        // hoist, in dominance order within the loop
        for (b32 ch = 1; ch;) {
            ch = 0;
            for (i32 ri2 = ri; ri2 < o->nrpo; ri2++) {
                i32 k = o->rpo[ri2];
                if (!inl[k]) continue;
                av_ob *b = &o->b[k];
                for (i32 j = 0; j < b->n; j++) {
                    av_ins *in = &f->ins[b->ins[j]];
                    if (in->op == O_PHI || in->op == O_NOP) continue;
                    b32 lfree = in->op == O_LOAD && !anyw && (in->alias ? !wcls[in->alias] : !anyst);
                    if (!av_opure_(f, in) && !(lfree && av_olicmload_(o, in, k == h, outside))) continue;
                    if (in->type == AV_F80) continue;
                    if (av_omulti_(o, in->dst)) continue;
                    av_uslots u;
                    av_uslots_(f, in, &u);
                    b32 inv = 1;
                    for (i32 q = 0; q < u.n && inv; q++) {
                        i32 x = *u.v[q];
                        if (f->vals[x].kind == V_REG && (defb[x] < 0 || inl[defb[x]] || av_omulti_(o, x))) inv = 0;
                    }
                    if (!inv) continue;
                    // move before the preheader's terminator
                    i32 ii = b->ins[j];
                    for (i32 q = j; q + 1 < b->n; q++) b->ins[q] = b->ins[q + 1];
                    b->n--;
                    j--;
                    GROW(m, pre->ins, pre->n, pre->c, pre->n + 1);
                    pre->ins[pre->n] = pre->ins[pre->n - 1];
                    pre->ins[pre->n - 1] = ii;
                    pre->n++;
                    defb[f->ins[ii].dst] = outside;
                    ch = 1;
                }
            }
        }
    }
}

static void av_oinsert_(av_opt *o, av_ob *b, i32 at, i32 ins)
{
    GROW(o->m, b->ins, b->n, b->c, b->n + 1);
    for (i32 j = b->n; j > at; j--) b->ins[j] = b->ins[j - 1];
    b->ins[at] = ins;
    b->n++;
}

// Promotion of memory in loops: a location (an invariant address, an
// offset, an alias class) that is the only memory of its class the loop
// touches, in a loop with no other writes it cannot rule out and no loads
// of class 0, is loaded once before the loop, kept in a variable, and
// stored at each exit. Its address must have been accessed before the
// loop already (so the load cannot fault), and the exits must be reached
// from the loop only.
static void av_opromem_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 nb0 = o->nb, nv0 = f->nvals;
    u8 *inl = NEW(m, nb0 + 1, u8);
    i32 *stk = NEW(m, nb0 + 1, i32), *defb = NEW(m, nv0, i32), *rep = NEW(m, nv0, i32);
    i32 *endv = NEW(m, nb0 + 1, i32), *phiat = NEW(m, nb0 + 1, i32);
    for (i32 v = 0; v < nv0; v++) defb[v] = -1;
    for (i32 k = 0; k < nb0; k++) {
        av_ob *b = &o->b[k];
        for (i32 j = 0; j < b->n; j++) {
            i32 d = av_odef_(f, &f->ins[b->ins[j]]);
            if (d) defb[d] = k;
        }
    }
    for (i32 p = 0; p < f->nparams; p++) defb[f->params[p]] = 0;
    b32 any = 0;
    for (i32 ri = 0; ri < o->nrpo; ri++) {
        i32 h = o->rpo[ri];
        av_ob *hb = &o->b[h];
        i32 pre = -1, nout = 0, nlatch = 0;
        for (i32 j = 0; j < hb->np; j++) {
            i32 p = hb->pred[j];
            if (o->b[p].rpo < 0) continue;
            if (av_odominates_(o, h, p)) nlatch++;
            else { nout++; pre = p; }
        }
        if (!nlatch || nout != 1 || o->b[pre].ns != 1) continue;
        for (i32 k = 0; k < nb0; k++) inl[k] = 0;
        i32 sp = 0;
        inl[h] = 1;
        for (i32 j = 0; j < hb->np; j++) {
            i32 p = hb->pred[j];
            if (o->b[p].rpo >= 0 && av_odominates_(o, h, p) && !inl[p]) { inl[p] = 1; stk[sp++] = p; }
        }
        while (sp) {
            av_ob *x = &o->b[stk[--sp]];
            for (i32 j = 0; j < x->np; j++) {
                i32 p = x->pred[j];
                if (o->b[p].rpo >= 0 && !inl[p]) { inl[p] = 1; stk[sp++] = p; }
            }
        }
        // the loop's memory traffic
        b32 bad = 0;
        i32 key[256];   // per class: the one address, or -1 when several
        i64 kimm[256];
        av_type kty[256];
        u8 stored[256] = {0};
        for (i32 c = 0; c < 256; c++) key[c] = 0;
        for (i32 k = 0; k < nb0 && !bad; k++) {
            if (!inl[k]) continue;
            av_ob *b = &o->b[k];
            for (i32 s2 = 0; s2 < b->ns && !bad; s2++) if (!inl[b->succ[s2]] && o->b[b->succ[s2]].np != 1) bad = 1;
            for (i32 j = 0; j < b->n && !bad; j++) {
                av_ins *x = &f->ins[b->ins[j]];
                if (x->op == O_NOP) continue;
                b32 ld = x->op == O_LOAD, st = x->op == O_STORE;
                if ((ld || st) && !x->alias) { bad = 1; break; }
                if (!ld && !st) { if (av_writesmem_(x)) bad = 1; continue; }
                i32 c = x->alias;
                b32 inv = f->vals[x->a].kind != V_REG || (x->a < nv0 && defb[x->a] >= 0 && !inl[defb[x->a]] && !av_omulti_(o, x->a));
                if (x->sub || x->idx || !inv || (ld && f->vals[x->dst].kind != V_REG) || av_isagg_(x->type)
                        || x->type == AV_F80 || x->type == AV_I128 || (st && f->vals[x->b].kind == V_SLOT)) { key[c] = -1; continue; }
                if (!key[c]) { key[c] = x->a; kimm[c] = x->imm; kty[c] = x->type; }
                else if (key[c] != x->a || kimm[c] != x->imm || kty[c] != x->type) key[c] = -1;
                if (st) stored[c] = 1;
            }
        }
        if (bad) continue;
        for (i32 c = 1; c < 256; c++) {
            if (key[c] <= 0 || !stored[c]) continue;
            // the address was used before the loop
            b32 seen = 0;
            for (i32 kk = pre, steps = 0; kk >= 0 && steps < 16 && !seen; steps++) {
                av_ob *b = &o->b[kk];
                for (i32 j = 0; j < b->n && !seen; j++) {
                    av_ins *x = &f->ins[b->ins[j]];
                    seen = (x->op == O_LOAD || x->op == O_STORE) && x->a == key[c] && x->imm == kimm[c] && !x->idx;
                }
                if (!kk) break;
                kk = b->idom;
            }
            if (!seen) continue;
            av_type t = kty[c];
            // the first value, at the end of the preheader
            av_ob *pb = &o->b[pre];
            i32 v0 = 0;
            for (i32 j = pb->n - 2; j >= 0; j--) {   // just stored there: that value
                av_ins *x = &f->ins[pb->ins[j]];
                if (x->op == O_STORE && x->a == key[c] && x->imm == kimm[c] && !x->idx && x->type == t
                        && !x->sub && !av_omulti_(o, x->b)) { v0 = x->b; break; }
                if (av_writesmem_(x)) break;
            }
            if (!v0) {
                i32 li = av_onew_(o, O_LOAD);
                v0 = av_newval_(f, t, V_REG);
                f->ins[li].type = t;
                f->ins[li].dst = v0;
                f->ins[li].a = key[c];
                f->ins[li].imm = kimm[c];
                f->ins[li].alias = (u8)c;
                av_oinsert_(o, pb, pb->n - 1, li);
            }
            // a phi where several ways meet in the loop
            for (i32 k = 0; k < nb0; k++) {
                phiat[k] = 0;
                endv[k] = 0;
                if (!inl[k] || o->b[k].np < 2) continue;
                av_ob *b = &o->b[k];
                i32 ip = av_onew_(o, O_PHI);
                i32 pv = av_newval_(f, t, V_REG);
                GROW(m, f->pool, f->npool, f->cpool, f->npool + 1 + b->np);
                f->ins[ip].type = t;
                f->ins[ip].dst = pv;
                f->ins[ip].imm = f->npool;
                f->pool[f->npool++] = b->np;
                for (i32 q = 0; q < b->np; q++) f->pool[f->npool++] = 0;
                av_oinsert_(o, b, 0, ip);
                phiat[k] = ip;
            }
            // the value through the loop, in reverse postorder
            for (i32 r2 = 0; r2 < o->nrpo; r2++) {
                i32 k = o->rpo[r2];
                if (!inl[k]) continue;
                av_ob *b = &o->b[k];
                i32 cv = phiat[k] ? f->ins[phiat[k]].dst : endv[b->pred[0]];
                for (i32 j = 0; j < b->n; j++) {
                    av_ins *x = &f->ins[b->ins[j]];
                    if ((x->op != O_LOAD && x->op != O_STORE) || x->alias != c) continue;
                    if (x->op == O_LOAD) { if (x->dst < nv0) rep[x->dst] = cv; }
                    else cv = x->b;
                    x->op = O_NOP;
                }
                endv[k] = cv;
            }
            for (i32 k = 0; k < nb0; k++) {
                if (!phiat[k]) continue;
                av_ob *b = &o->b[k];
                for (i32 q = 0; q < b->np; q++) {
                    i32 p = b->pred[q];
                    f->pool[f->ins[phiat[k]].imm + 1 + q] = p != pre && inl[p] && o->b[p].rpo >= 0 && endv[p] ? endv[p] : v0;
                }
            }
            // stored back on the way out
            for (i32 k = 0; k < nb0; k++) {
                if (!inl[k]) continue;
                av_ob *b = &o->b[k];
                for (i32 s2 = 0; s2 < b->ns; s2++) {
                    i32 e = b->succ[s2];
                    if (inl[e]) continue;
                    av_ob *eb = &o->b[e];
                    i32 at = 0;
                    while (at < eb->n && f->ins[eb->ins[at]].op == O_PHI) at++;
                    i32 si = av_onew_(o, O_STORE);
                    f->ins[si].type = t;
                    f->ins[si].a = key[c];
                    f->ins[si].imm = kimm[c];
                    f->ins[si].b = endv[k];
                    f->ins[si].alias = (u8)c;
                    av_oinsert_(o, eb, at, si);
                }
            }
            any = 1;
        }
    }
    if (!any) return;
    for (i32 i = 0; i < f->nins; i++) {   // the loads' values: the variable
        av_uslots u;
        av_uslots_(f, &f->ins[i], &u);
        for (i32 q = 0; q < u.n; q++) {
            i32 v = *u.v[q];
            for (i32 g = 0; g < 8 && v < nv0 && rep[v]; g++) v = rep[v];
            *u.v[q] = v;
        }
        for (i32 q = 0; q < u.np; q++) {
            i32 v = (i32)u.pp[q];
            for (i32 g = 0; g < 8 && v && v < nv0 && rep[v]; g++) v = rep[v];
            u.pp[q] = v;
        }
    }
}

// Out of SSA: phis become copies at the end of each predecessor (on a
// new block when the edge is critical), in parallel-copy order.
static void av_ophicopies_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 nb0 = o->nb;
    i32 nv0 = f->nvals;
    i32 *readers = NEW(m, nv0, i32), *dstof = NEW(m, nv0, i32);
    for (i32 k = 0; k < nb0; k++) {
        av_ob *b = &o->b[k];
        i32 nphi = 0;
        while (nphi < b->n && f->ins[b->ins[nphi]].op == O_PHI) nphi++;
        if (!nphi) continue;
        for (i32 q = 0; q < b->np; q++) {
            i32 p = b->pred[q];
            if (o->b[p].rpo < 0) continue;
            b32 dup = 0;   // one set of copies per distinct predecessor
            for (i32 r = 0; r < q; r++) dup |= b->pred[r] == p;
            if (dup) continue;
            // the copies, as a parallel move
            i32 *dst = NEW(m, nphi, i32), *src = NEW(m, nphi, i32), n = 0;
            for (i32 j = 0; j < nphi; j++) {
                av_ins *pi = &f->ins[o->b[k].ins[j]];
                i32 a = (i32)f->pool[pi->imm + 1 + q];
                if (!a || a == pi->dst) continue;
                dst[n] = pi->dst;
                src[n++] = a;
            }
            if (!n) continue;
            i32 at = p;
            if (o->b[p].ns > 1) {   // critical edge: a new block on it
                if (o->nb == o->cb) {
                    av_ob *nbs = NEW(m, o->cb * 2, av_ob);
                    av_cpy_(nbs, o->b, (iz)o->nb * (iz)sizeof(av_ob));
                    o->b = nbs;
                    o->cb *= 2;
                    b = &o->b[k];
                }
                at = o->nb++;
                av_ob *e = &o->b[at];
                av_zero_(e, (iz)sizeof(*e));
                e->lbl = av_newlbl_(f);
                if (f->nlbls > 0) {
                    i32 *nl = NEW(m, f->nlbls, i32);
                    for (i32 l = 0; l < f->nlbls - 1 && l < 0x7fffffff; l++) nl[l] = o->lblk[l];
                    nl[f->nlbls - 1] = at;
                    o->lblk = nl;
                }
                e->rpo = 0;
                i32 j2 = av_onew_(o, O_JMP);
                f->ins[j2].imm = o->b[k].lbl;
                av_obpush_(m, &e->ins, &e->n, &e->c, j2);
                // retarget the predecessor's terminator
                av_ob *pb = &o->b[p];
                av_ins *t = &f->ins[pb->ins[pb->n - 1]];
                i32 old = o->b[k].lbl;
                if (t->op == O_JMP && t->imm == old) t->imm = e->lbl;
                if (t->op == O_BR) {
                    if (t->b == old) t->b = e->lbl;
                    if (t->imm == old) t->imm = e->lbl;
                }
                if (t->op == O_SWITCH) {
                    if (t->b == old) t->b = e->lbl;
                    i64 nc = f->pool[t->imm];
                    for (i64 c = 0; c < nc; c++) if (f->pool[t->imm + 2 + 2*c] == old) f->pool[t->imm + 2 + 2*c] = e->lbl;
                }
            }
            av_ob *ab = &o->b[at];
            // sequentialize
            i32 *seq = NEW(m, 4*n + 2, i32), nseq = 0;   // pairs dst, src
            // sequentialize: a copy can go once nothing pending reads its
            // destination; a cycle is broken by saving one destination
            u8 *done = NEW(m, n, u8);
            i32 *ready = NEW(m, n, i32), nready = 0;
            for (i32 i = 0; i < n; i++) { dstof[dst[i]] = i + 1; }
            for (i32 i = 0; i < n; i++) if (src[i] < nv0) readers[src[i]]++;
            for (i32 i = 0; i < n; i++) if (!readers[dst[i]]) ready[nready++] = i;
            for (i32 left = n; left;) {
                while (nready) {
                    i32 i = ready[--nready];
                    seq[nseq++] = dst[i];
                    seq[nseq++] = src[i];
                    done[i] = 1;
                    left--;
                    if (src[i] < nv0 && --readers[src[i]] == 0 && dstof[src[i]]) {
                        i32 k = dstof[src[i]] - 1;
                        if (!done[k]) ready[nready++] = k;
                    }
                }
                if (!left) break;
                for (i32 i = 0; i < n; i++) {   // a cycle
                    if (done[i]) continue;
                    i32 d = dst[i];
                    i32 t = av_newval_(f, f->vals[d].type, V_REG);
                    seq[nseq++] = t;
                    seq[nseq++] = d;
                    for (i32 j = 0; j < n; j++) if (!done[j] && src[j] == d) src[j] = t;
                    readers[d] = 0;
                    ready[nready++] = i;
                    break;
                }
            }
            for (i32 i = 0; i < n; i++) { dstof[dst[i]] = 0; if (src[i] < nv0) readers[src[i]] = 0; }
            for (i32 i = 0; i < nseq; i += 2) {
                i32 c = av_onew_(o, O_COPY);
                f->ins[c].dst = seq[i];
                f->ins[c].a = seq[i + 1];
                f->ins[c].type = f->vals[seq[i]].type;
                GROW(m, ab->ins, ab->n, ab->c, ab->n + 1);
                ab->ins[ab->n] = ab->ins[ab->n - 1];
                ab->ins[ab->n - 1] = c;
                ab->n++;
            }
        }
        b = &o->b[k];
        for (i32 j = 0; j < nphi; j++) f->ins[b->ins[j]].op = O_NOP;
    }
}


// the label a jump to label l ends at, through blocks that only jump
static i32 av_ofinal_(av_opt *o, i32 *fwd, i32 l)
{
    i32 k = o->lblk[l];
    for (i32 hops = 0; hops < 64 && fwd[k] >= 0 && fwd[k] != k; hops++) k = fwd[k];
    return o->b[k].lbl;
}

// After phis are gone: jumps to blocks that only jump go straight to the
// final target, and a block whose only predecessor jumps to it joins
// that predecessor.
static void av_osimplify_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 nb = o->nb;
    // a block's sole jump target, or -1
    i32 *fwd = NEW(m, nb, i32);
    for (i32 k = 0; k < nb; k++) {
        av_ob *b = &o->b[k];
        fwd[k] = -1;
        if (!k || (b->rpo < 0 && k)) continue;
        i32 n = 0, last = -1;
        for (i32 j = 0; j < b->n; j++) if (f->ins[b->ins[j]].op != O_NOP) { n++; last = b->ins[j]; }
        if (n == 1 && f->ins[last].op == O_JMP) fwd[k] = o->lblk[f->ins[last].imm];
        if (fwd[k] == 0) fwd[k] = -1;
    }
    #define FINAL(l) av_ofinal_(o, fwd, l)
    for (i32 k = 0; k < nb; k++) {
        av_ob *b = &o->b[k];
        if (b->rpo < 0 && k) continue;
        av_ins *t = &f->ins[b->ins[b->n - 1]];
        if (t->op == O_JMP) t->imm = FINAL((i32)t->imm);
        else if (t->op == O_BR) {
            t->b = FINAL(t->b);
            t->imm = FINAL((i32)t->imm);
            if (t->b == t->imm) { t->op = O_JMP; t->imm = t->b; t->a = t->b = 0; }
        } else if (t->op == O_SWITCH) {
            t->b = FINAL(t->b);
            i64 nc = f->pool[t->imm];
            for (i64 c = 0; c < nc; c++) f->pool[t->imm + 2 + 2*c] = FINAL((i32)f->pool[t->imm + 2 + 2*c]);
        }
    }
    #undef FINAL
    // predecessor counts, and merging
    i32 *npred = NEW(m, nb, i32);
    for (i32 k = 0; k < nb; k++) {
        av_ob *b = &o->b[k];
        if (b->rpo < 0 && k) continue;
        av_ins *t = &f->ins[b->ins[b->n - 1]];
        if (t->op == O_JMP) npred[o->lblk[t->imm]]++;
        else if (t->op == O_BR) { npred[o->lblk[t->b]]++; npred[o->lblk[t->imm]]++; }
        else if (t->op == O_SWITCH) {
            npred[o->lblk[t->b]] += 2;   // never merged
            i64 nc = f->pool[t->imm];
            for (i64 c = 0; c < nc; c++) npred[o->lblk[f->pool[t->imm + 2 + 2*c]]] += 2;
        }
    }
    for (i32 k = 0; k < nb; k++) npred[k] += k == 0;
    // address-taken labels (computed goto) keep their blocks
    for (i32 k = 0; k < nb; k++) {
        av_ob *b = &o->b[k];
        if (b->rpo < 0 && k) continue;
        for (;;) {
            av_ins *t = &f->ins[b->ins[b->n - 1]];
            if (t->op != O_JMP) break;
            i32 s = o->lblk[t->imm];
            if (s == k || s == 0 || npred[s] != 1 || (o->b[s].rpo < 0)) break;
            av_ob *sb = &o->b[s];
            b->n--;   // drop the jump
            GROW(m, b->ins, b->n, b->c, b->n + sb->n);
            for (i32 j = 0; j < sb->n; j++) b->ins[b->n++] = sb->ins[j];
            sb->n = 0;
            sb->rpo = -1;
            npred[s] = 0;
        }
    }
    // blocks that only jumped and now have no predecessors
    for (i32 k = 1; k < nb; k++) {
        if (fwd[k] >= 0 && npred[k] == 0) o->b[k].rpo = -1;
    }
}

// Lay the blocks out again as one instruction list.
static void av_olayout_(av_opt *o)
{
    av_fn *f = o->f;
    av_module *m = o->m;
    i32 total = 0;
    for (i32 k = 0; k < o->nb; k++) total += o->b[k].n + 1;
    av_ins *ni = NEW(m, total + 1, av_ins);
    i32 n = 0;
    // cold code (av_cold) goes last, with the blocks only it leads to
    u8 *cold = NEW(m, o->nb, u8);
    b32 anycold = 0;
    for (i32 k = 1; k < o->nb; k++) anycold |= cold[k] = (u8)av_iscold_(f, o->b[k].lbl);
    if (anycold) av_oedges_(o);   // merging left the edges stale
    for (b32 more = anycold; more;) {
        more = 0;
        for (i32 k = 1; k < o->nb; k++) {
            av_ob *b = &o->b[k];
            if (cold[k] || !b->np) continue;
            b32 all = 1;
            for (i32 q = 0; q < b->np && all; q++) all = cold[b->pred[q]] || o->b[b->pred[q]].rpo < 0;
            if (all) {
                cold[k] = 1;
                av_setcold_(f, b->lbl);
                more = 1;
            }
        }
    }
    for (i32 pass = 0; pass < 2; pass++)
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        if (b->rpo < 0 && k) continue;
        if (cold[k] != pass) continue;
        if (k) {
            av_zero_(&ni[n], (iz)sizeof(av_ins));
            ni[n].op = O_LABEL;
            ni[n].imm = b->lbl;
            f->lbl[b->lbl] = n;
            n++;
        }
        for (i32 j = 0; j < b->n; j++) {
            av_ins *in = &f->ins[b->ins[j]];
            if (in->op == O_NOP) continue;
            ni[n++] = *in;
        }
    }
    f->ins = ni;
    f->nins = n;
    f->cins = total + 1;
}


// After layout: fold copies into the instructions that compute their
// source (t = x + y; v = t: v = x + y).
static void av_ofold_(av_module *m, av_fn *f)
{
    i32 nv = f->nvals;
    i32 *nuse = NEW(m, nv, i32), *ndef = NEW(m, nv, i32), *defat = NEW(m, nv, i32);
    av_uslots u;
    for (i32 p = 0; p < f->nparams; p++) ndef[f->params[p]]++;
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        av_uslots_(f, in, &u);
        for (i32 q = 0; q < u.n; q++) nuse[*u.v[q]]++;
        for (i32 q = 0; q < u.np; q++) nuse[u.pp[q]]++;
        i32 d = av_odef_(f, in);
        if (d) { ndef[d]++; defat[d] = i; }
    }
    // whether v is used or defined in ins (lo, hi)
    #define TOUCHED(VV, lo, hi, res) do { \
        res = 0; \
        for (i32 z = (lo) + 1; z < (hi) && !res; z++) { \
            av_ins *w = &f->ins[z]; \
            if (w->op == O_LABEL || w->op == O_ASM) { res = 1; break; } \
            if (av_odef_(f, w) == (VV)) res = 1; \
            av_uslots_(f, w, &u); \
            for (i32 q = 0; q < u.n && !res; q++) res = *u.v[q] == (VV); \
            for (i32 q = 0; q < u.np && !res; q++) res = u.pp[q] == (VV); \
        } } while (0)
    for (i32 j = 0; j < f->nins; j++) {
        av_ins *in = &f->ins[j];
        if (in->op != O_COPY) continue;
        i32 x = in->dst, t = in->a;
        av_value *vx = &f->vals[x], *vt = &f->vals[t];
        if (vx->kind != V_REG || vt->kind != V_REG || vx->type != vt->type) continue;
        if (ndef[t] != 1 || nuse[t] != 1 || (vt->flags & VF_PARAM)) continue;
        i32 i = defat[t];
        if (i >= j || j - i > 64) continue;
        av_ins *di = &f->ins[i];
        if (di->op == O_PHI || di->op == O_NOP || di->dst != t) continue;
        b32 hit;
        TOUCHED(x, i, j, hit);
        if (hit) continue;
        di->dst = x;
        in->op = O_NOP;
        defat[x] = i;
        ndef[t] = 0;
    }
    #undef TOUCHED
    i32 w = 0;
    for (i32 i = 0; i < f->nins; i++) {
        if (f->ins[i].op == O_NOP) continue;
        if (f->ins[i].op == O_LABEL) f->lbl[f->ins[i].imm] = w;
        f->ins[w++] = f->ins[i];
    }
    f->nins = w;
}

// Drop removed instructions from the blocks, so phis stay at the front.
// After layout: jumps to jumps go straight to the end of the chain, and
// a loop whose header only tests (a few instructions and a conditional
// branch) is rotated: the jump back to the header becomes a copy of the
// test, so each iteration takes one branch instead of two.
static i32 av_ochase_(av_fn *f, i32 l)
{
    for (i32 hops = 0; hops < 8; hops++) {
        i32 at = f->lbl[l] + 1;
        while (at < f->nins && f->ins[at].op == O_LABEL) at++;
        if (at >= f->nins || f->ins[at].op != O_JMP || f->ins[at].imm == l) break;
        l = (i32)f->ins[at].imm;
    }
    return l;
}

// Jump threading: where a block ends in a jump with variables just set to
// constants (a state machine's next state, a flag), the blocks it leads
// to are copied after it while the way on is known, so a branch or
// switch on those variables becomes a direct jump. A branch the values do
// not decide forks the copy; an arm is copied only if something on it
// is decided. Values used only in their own block are renamed in copies.
typedef struct { i32 v, c; } av_tk;   // variable v holds the constant value c
typedef struct {
    av_fn *f;
    av_ins *out; i32 n, cap;
    u8 *local;
    i32 *ren, nv0, budget;
} av_thr;

static i32 av_tkof_(av_fn *f, av_tk *k, i32 nk, i32 v)
{
    if (f->vals[v].kind == V_INT) return v;
    for (i32 i = 0; i < nk; i++) if (k[i].v == v) return k[i].c;
    return 0;
}

static void av_tkset_(av_tk *k, i32 *nk, i32 v, i32 c)
{
    for (i32 i = 0; i < *nk; i++) {
        if (k[i].v == v) { k[i] = k[--*nk]; break; }
    }
    if (c && *nk < 8) { k[*nk].v = v; k[(*nk)++].c = c; }
}

// what an instruction leaves known, given what was known before it
static void av_tkstep_(av_fn *f, av_ins *in, av_tk *k, i32 *nk)
{
    i32 d = in->dst;
    if (!d || in->op == O_STORE || in->op == O_LABEL || av_isterm_(in->op) || f->vals[d].kind != V_REG) return;
    i32 c = 0;
    av_ins t = *in;
    b32 two = in->op == O_BIN || in->op == O_CMP;
    if (in->op == O_COPY || in->op == O_BIN || in->op == O_UN || in->op == O_CMP || in->op == O_CAST) {
        t.a = av_tkof_(f, k, *nk, in->a);
        if (two) t.b = av_tkof_(f, k, *nk, in->b);
        i64 r;
        if (t.a && (!two || t.b) && f->vals[d].type != AV_F80 && av_isint_(f->vals[d].type)) {
            if (in->op == O_COPY) c = f->vals[t.a].type == f->vals[d].type ? t.a : 0;   // a copy may change width
            else if (av_fold_(f, &t, &r)) c = av_intval_(f, f->vals[d].type, r);
        }
    }
    av_tkset_(k, nk, d, c);
}

static void av_thremit_(av_thr *T, av_ins in)
{
    if (T->n == T->cap) {
        i32 nc = T->cap ? 2*T->cap : 64;
        av_ins *x = NEW(T->f->m, nc, av_ins);
        if (T->n) av_cpy_(x, T->out, (iz)T->n * (iz)sizeof(av_ins));
        T->out = x;
        T->cap = nc;
    }
    T->out[T->n++] = in;
}

static void av_thrjmp_(av_thr *T, u8 op, i32 l)
{
    av_ins j;
    av_zero_(&j, (iz)sizeof(j));
    j.op = op;
    j.imm = l;
    av_thremit_(T, j);
}

static i32 av_thread_(av_thr *T, i32 l, av_tk *k0, i32 nk0, i32 depth, b32 emit)
{
    av_fn *f = T->f;
    av_tk k[8];
    i32 nk = nk0, resolved = 0;
    for (i32 i = 0; i < nk; i++) k[i] = k0[i];
    for (i32 hops = 0;; hops++) {
        i32 at = f->lbl[l] + 1, e = at;
        b32 hasasm = 0;   // an asm's operands are shared by its copies: never copied
        while (e < f->nins && f->ins[e].op != O_LABEL && !av_isterm_(f->ins[e].op)) hasasm |= f->ins[e++].op == O_ASM;
        if (hops > 8 || T->budget < e - at || e - at > 16 || e >= f->nins || hasasm) break;
        av_tk kk[8];
        i32 nkk = nk;
        for (i32 i = 0; i < nk; i++) kk[i] = k[i];
        for (i32 i = at; i < e; i++) av_tkstep_(f, &f->ins[i], kk, &nkk);
        av_ins *t = &f->ins[e];
        i32 next = -1, fork = 0;
        if (t->op == O_LABEL || t->op == O_JMP) next = (i32)t->imm;
        else if (t->op == O_BR) {
            i32 c = av_tkof_(f, kk, nkk, t->a);
            if (c) { next = f->vals[c].imm ? t->b : (i32)t->imm; resolved++; }
            else fork = 1;
        } else if (t->op == O_SWITCH) {
            i32 c = av_tkof_(f, kk, nkk, t->a);
            if (!c) break;
            next = t->b;
            i64 nc = f->pool[t->imm];
            for (i64 q = 0; q < nc; q++) {
                if (f->pool[t->imm + 1 + 2*q] == av_canon_(f->vals[t->a].type, f->vals[c].imm)) {
                    next = (i32)f->pool[t->imm + 2 + 2*q];
                    break;
                }
            }
            resolved++;
        } else break;
        i32 r1 = 0, r2 = 0;
        if (fork) {   // both ways, each only if it decides something
            if (depth >= 3) break;
            i32 save = T->budget;
            T->budget -= e - at;
            r1 = av_thread_(T, t->b, kk, nkk, depth + 1, 0);
            r2 = av_thread_(T, (i32)t->imm, kk, nkk, depth + 1, 0);
            T->budget = save;
            if (!r1 && !r2) break;
        }
        T->budget -= e - at;
        if (emit) {   // the block, renamed, with results now known as constants
            av_tk ke[8];
            i32 nke = nk;
            for (i32 i = 0; i < nk; i++) ke[i] = k[i];
            for (i32 i = at; i <= e; i++) {
                av_ins in = f->ins[i];
                if (i == e && !fork) break;
                if (i < e) {
                    av_tkstep_(f, &in, ke, &nke);
                    i32 c = in.dst ? av_tkof_(f, ke, nke, in.dst) : 0;
                    if (c && in.op != O_COPY && av_opure_(f, &in)) {
                        in.op = O_COPY;
                        in.a = c;
                        in.b = in.idx = 0;
                        in.sub = 0;
                        in.type = f->vals[in.dst].type;
                    }
                }
                av_uslots u;
                av_uslots_(f, &in, &u);
                for (i32 q = 0; q < u.n; q++) if (*u.v[q] < T->nv0 && T->ren[*u.v[q]]) *u.v[q] = T->ren[*u.v[q]];
                if (i < e && in.dst && in.dst < T->nv0 && T->local[in.dst]) {
                    T->ren[in.dst] = av_newval_(f, f->vals[in.dst].type, V_REG);
                    in.dst = T->ren[in.dst];
                }
                if (in.op == O_CALL) {   // its arguments of its own: later passes rename them in place
                    GROW(f->m, f->pool, f->npool, f->cpool, f->npool + (i32)in.imm);
                    for (i64 q = 0; q < in.imm; q++) f->pool[f->npool + q] = f->pool[in.b + q];
                    in.b = f->npool;
                    f->npool += (i32)in.imm;
                }
                if (i == e) {   // the fork
                    i32 x1 = r1 ? av_newlbl_(f) : in.b, x2 = r2 ? av_newlbl_(f) : (i32)in.imm;
                    in.b = x1;
                    in.imm = x2;
                    for (i32 j = at; j < e; j++) if (f->ins[j].dst && f->ins[j].dst < T->nv0) T->ren[f->ins[j].dst] = 0;
                    av_thremit_(T, in);
                    if (r1) { av_thrjmp_(T, O_LABEL, x1); av_thread_(T, t->b, kk, nkk, depth + 1, 1); }
                    if (r2) { av_thrjmp_(T, O_LABEL, x2); av_thread_(T, (i32)t->imm, kk, nkk, depth + 1, 1); }
                    break;
                }
                av_thremit_(T, in);
            }
            for (i32 j = at; j < e; j++) if (f->ins[j].dst && f->ins[j].dst < T->nv0) T->ren[f->ins[j].dst] = 0;
        }
        if (fork) return resolved + r1 + r2;
        nk = nkk;
        for (i32 i = 0; i < nk; i++) k[i] = kk[i];
        l = next;
    }
    if (emit) av_thrjmp_(T, O_JMP, l);
    return resolved;
}

static void av_othread_(av_module *m, av_fn *f)
{
    i32 nv0 = f->nvals;
    av_thr T = {0};
    T.f = f;
    T.nv0 = nv0;
    T.local = NEW(m, nv0, u8);
    T.ren = NEW(m, nv0, i32);
    // values defined once and used only after it in the same block
    i32 *ndef = NEW(m, nv0, i32), *dblk = NEW(m, nv0, i32), blk = 0;
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_LABEL) blk++;
        av_uslots u;
        av_uslots_(f, in, &u);
        for (i32 q = 0; q < u.n; q++) if (dblk[*u.v[q]] != blk || !ndef[*u.v[q]]) T.local[*u.v[q]] = 2;
        for (i32 q = 0; q < u.np; q++) T.local[u.pp[q]] = 2;
        i32 d = in->dst;
        if (d && in->op != O_STORE && f->vals[d].kind == V_REG && !av_isterm_(in->op) && in->op != O_LABEL) {
            ndef[d]++;
            dblk[d] = blk;
        }
        if (av_isterm_(in->op)) blk++;
    }
    for (i32 p = 0; p < f->nparams; p++) T.local[f->params[p]] = 2;
    for (i32 v = 1; v < nv0; v++) {
        T.local[v] = T.local[v] != 2 && ndef[v] == 1 && f->vals[v].kind == V_REG
                     && !(f->vals[v].flags & (VF_NAMED | VF_PARAM));
    }
    // what is known on entering a block from its only predecessor: a
    // switch case, or the side of a branch on an equality where it holds
    i32 *nref = NEW(m, f->nlbls + 1, i32), *fv = NEW(m, f->nlbls + 1, i32), *fc = NEW(m, f->nlbls + 1, i32);
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_LABEL && i && f->ins[i - 1].op != O_LABEL && !av_isterm_(f->ins[i - 1].op)) nref[in->imm] += 2;
        if (in->op == O_LABEL && i && f->ins[i - 1].op == O_LABEL) nref[in->imm] += 2;   // two names: leave it
        if (in->op == O_JMP) nref[in->imm]++;
        else if (in->op == O_BR) { nref[in->b]++; nref[in->imm]++; }
        else if (in->op == O_SWITCH) {
            nref[in->b]++;
            i64 nc = f->pool[in->imm];
            for (i64 q = 0; q < nc; q++) nref[f->pool[in->imm + 2 + 2*q]]++;
        }
    }
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_SWITCH && f->vals[in->a].kind == V_REG && av_isint_(f->vals[in->a].type)) {
            i64 nc = f->pool[in->imm];
            for (i64 q = 0; q < nc; q++) {
                i32 l = (i32)f->pool[in->imm + 2 + 2*q];
                if (nref[l] != 1 || l == in->b) continue;
                fv[l] = in->a;
                fc[l] = av_intval_(f, f->vals[in->a].type, f->pool[in->imm + 1 + 2*q]);
            }
        } else if (in->op == O_BR && i && f->ins[i - 1].op == O_CMP && f->ins[i - 1].dst == in->a
                   && (f->ins[i - 1].sub == AV_EQ || f->ins[i - 1].sub == AV_NE)
                   && f->vals[f->ins[i - 1].a].kind == V_REG && f->vals[f->ins[i - 1].b].kind == V_INT
                   && av_isint_(f->vals[f->ins[i - 1].a].type)
                   && f->vals[f->ins[i - 1].a].type == f->vals[f->ins[i - 1].b].type) {
            i32 l = f->ins[i - 1].sub == AV_EQ ? in->b : (i32)in->imm;
            if (nref[l] == 1 && in->b != in->imm) { fv[l] = f->ins[i - 1].a; fc[l] = f->ins[i - 1].b; }
        }
    }
    // and on along edges into blocks with one predecessor, where not killed
    for (b32 more = 1; more; ) {
        more = 0;
        for (i32 i = 0; i < f->nins; i++) {
            if (f->ins[i].op != O_LABEL || !fv[f->ins[i].imm]) continue;
            i32 v = fv[f->ins[i].imm], c = fc[f->ins[i].imm], e = i + 1;
            b32 killed = 0;
            for (; e < f->nins && f->ins[e].op != O_LABEL && !av_isterm_(f->ins[e].op); e++) {
                killed |= f->ins[e].dst == v && f->ins[e].op != O_STORE;
            }
            if (killed || e >= f->nins) continue;
            av_ins *t = &f->ins[e];
            i32 to[2] = {-1, -1};
            if (t->op == O_LABEL || t->op == O_JMP) to[0] = (i32)t->imm;
            else if (t->op == O_BR) { to[0] = t->b; to[1] = (i32)t->imm; }
            for (i32 q = 0; q < 2; q++) {
                if (to[q] < 0 || nref[to[q]] != 1 || fv[to[q]]) continue;
                fv[to[q]] = v;
                fc[to[q]] = c;
                more = 1;
            }
        }
    }
    T.budget = 64 + f->nins / 2;
    i32 *at = NEW(m, f->nins + 1, i32), *len = NEW(m, f->nins + 1, i32);   // spliced code per jump
    b32 any = 0;
    for (i32 i = 0; i < f->nins && T.budget > 0; i++) {
        // a jump, or a block falling into the next label
        b32 falls = f->ins[i].op == O_LABEL && i && f->ins[i - 1].op != O_LABEL && !av_isterm_(f->ins[i - 1].op);
        if (f->ins[i].op != O_JMP && !falls) continue;
        av_tk k[8];
        i32 nk = 0, j = i - 1;
        while (j >= 0 && f->ins[j].op != O_LABEL && !av_isterm_(f->ins[j].op)) j--;
        if (j >= 0 && f->ins[j].op == O_LABEL && fv[f->ins[j].imm]) {   // the block's entry fact
            k[0].v = fv[f->ins[j].imm];
            k[0].c = fc[f->ins[j].imm];
            nk = 1;
        }
        for (i32 q = j + 1; q < i; q++) av_tkstep_(f, &f->ins[q], k, &nk);
        if (!nk) continue;
        i32 save = T.budget;
        i32 r = av_thread_(&T, (i32)f->ins[i].imm, k, nk, 0, 0);
        T.budget = save;
        if (!r) continue;
        at[i] = T.n;
        av_thread_(&T, (i32)f->ins[i].imm, k, nk, 0, 1);
        len[i] = T.n - at[i];
        any = 1;
    }
    if (!any) return;
    av_ins *ni = NEW(m, f->nins + T.n, av_ins);
    i32 n = 0;
    for (i32 i = 0; i < f->nins; i++) {
        if (!len[i]) { ni[n++] = f->ins[i]; continue; }
        for (i32 q = 0; q < len[i]; q++) ni[n++] = T.out[at[i] + q];
        if (f->ins[i].op == O_LABEL) ni[n++] = f->ins[i];   // a fall-through: the label stays
    }
    // values made here that are no longer used (compares now decided)
    i32 *nuse = NEW(m, f->nvals, i32);
    av_uslots u;
    for (i32 i = 0; i < n; i++) {
        av_uslots_(f, &ni[i], &u);
        for (i32 q = 0; q < u.n; q++) nuse[*u.v[q]]++;
        for (i32 q = 0; q < u.np; q++) nuse[u.pp[q]]++;
    }
    for (b32 more = 1; more; ) {
        more = 0;
        for (i32 i = n - 1; i >= 0; i--) {
            av_ins *in = &ni[i];
            if (in->op == O_NOP || !in->dst || in->dst < nv0 || nuse[in->dst] || !av_opure_(f, in)) continue;
            av_uslots_(f, in, &u);
            for (i32 q = 0; q < u.n; q++) nuse[*u.v[q]]--;
            in->op = O_NOP;
            more = 1;
        }
    }
    i32 w = 0;
    for (i32 i = 0; i < n; i++) if (ni[i].op != O_NOP) ni[w++] = ni[i];
    n = w;
    f->ins = ni;
    f->nins = n;
    f->cins = n;
    for (i32 i = 0; i < f->nins; i++) if (f->ins[i].op == O_LABEL) f->lbl[f->ins[i].imm] = i;
}

static void av_ochaseall_(av_fn *f)
{
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_JMP) in->imm = av_ochase_(f, (i32)in->imm);
        else if (in->op == O_BR) {
            in->b = av_ochase_(f, in->b);
            in->imm = av_ochase_(f, (i32)in->imm);
        } else if (in->op == O_SWITCH) {
            in->b = av_ochase_(f, in->b);
            i64 nc = f->pool[in->imm];
            for (i64 q = 0; q < nc; q++) {
                i64 *t = &f->pool[in->imm + 2 + 2*q];
                *t = av_ochase_(f, (i32)*t);
            }
        }
    }
}

static void av_orotate_(av_module *m, av_fn *f)
{
    av_ochaseall_(f);
    if (!(av_optbits_ & 2048)) {
        av_othread_(m, f);
        av_ochaseall_(f);
    }
    i32 extra = 0;
    i32 *len = NEW(m, f->nins, i32);   // header length to copy at each jump back
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op != O_JMP || f->lbl[in->imm] >= i) continue;
        i32 h = f->lbl[in->imm] + 1, k = h;
        for (; k < f->nins && k - h < 8; k++) {
            u8 op = f->ins[k].op;
            if (op == O_LABEL || op == O_CALL || op == O_ASM || op == O_ALLOCA || op == O_VASTART
                    || op == O_SPSAVE || op == O_SPRESTORE || (av_isterm_(op) && op != O_BR)) break;
            if (op == O_BR) {
                len[i] = k - h + 1;
                extra += len[i];
                break;
            }
        }
    }
    if (!extra) return;
    // values used only inside a header get new names in its copy (a
    // compare used once by its branch stays fusable)
    i32 nv0 = f->nvals;
    i32 *nuse = NEW(m, nv0, i32), *inh = NEW(m, nv0, i32), *ren = NEW(m, nv0, i32);
    av_uslots u;
    for (i32 i = 0; i < f->nins; i++) {
        av_uslots_(f, &f->ins[i], &u);
        for (i32 k = 0; k < u.n; k++) nuse[*u.v[k]]++;
        for (i32 k = 0; k < u.np; k++) nuse[u.pp[k]]++;
    }
    av_ins *ni = NEW(m, f->nins + extra, av_ins);
    i32 n = 0;
    for (i32 i = 0; i < f->nins; i++) {
        if (!len[i]) { ni[n++] = f->ins[i]; continue; }
        i32 h = f->lbl[f->ins[i].imm] + 1;
        for (i32 k = 0; k < len[i]; k++) {   // uses inside the header
            av_uslots_(f, &f->ins[h + k], &u);
            for (i32 q = 0; q < u.n; q++) inh[*u.v[q]]++;
        }
        for (i32 k = 0; k < len[i]; k++) {
            av_ins in = f->ins[h + k];
            av_uslots_(f, &in, &u);
            for (i32 q = 0; q < u.n; q++) if (ren[*u.v[q]]) *u.v[q] = ren[*u.v[q]];
            i32 d = in.dst;
            if (d && d < nv0 && f->vals[d].kind == V_REG && u.np == 0 && nuse[d] == inh[d]
                    && !(f->vals[d].flags & (VF_PARAM | VF_NAMED))) {
                ren[d] = av_newval_(f, f->vals[d].type, V_REG);
                in.dst = ren[d];
            }
            ni[n++] = in;
        }
        for (i32 k = 0; k < len[i]; k++) {
            av_ins *x = &f->ins[h + k];
            av_uslots_(f, x, &u);
            for (i32 q = 0; q < u.n; q++) inh[*u.v[q]] = 0;
            if (x->dst && x->dst < nv0) ren[x->dst] = 0;
        }
    }
    f->ins = ni;
    f->nins = n;
    f->cins = n;
    for (i32 i = 0; i < f->nins; i++) if (f->ins[i].op == O_LABEL) f->lbl[f->ins[i].imm] = i;
}

static void av_ocompact_(av_opt *o)
{
    for (i32 k = 0; k < o->nb; k++) {
        av_ob *b = &o->b[k];
        i32 w = 0;
        for (i32 j = 0; j < b->n; j++) if (o->f->ins[b->ins[j]].op != O_NOP) b->ins[w++] = b->ins[j];
        b->n = w;
    }
}

// for bisecting the optimizer: stop after a pass, or optimize only the
// functions numbered first..last (numbered per module, so modules compile
// in parallel threads without sharing anything)
static int av_optstop_ = 99, av_optfirst_ = 0, av_optlast_ = 0x7fffffff;
// Calls that return twice: locals must stay in memory across them.
static b32 av_retwice_(av_module *m, av_fn *f)
{
    static char const *const names[] = {"setjmp", "_setjmp", "__setjmp", "sigsetjmp", "__sigsetjmp",
                                        "savectx", "vfork", "getcontext", "__builtin_setjmp"};
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op != O_CALL || f->vals[in->a].kind != V_SYM) continue;
        av_str n = m->syms[f->vals[in->a].ref].name;
        for (i32 k = 0; k < countof(names); k++) if (av_eq_(n, av_cstr_(names[k]))) return 1;
    }
    return 0;
}

// Scalar replacement: a stack slot whose address goes nowhere but into
// loads and stores at constant offsets (after inlining, a local whose
// address was passed to a callee; a union read back as another member) is
// split into variables, which SSA then keeps in registers. Accesses that
// overlap form one group of up to 8 bytes, held in one variable: a
// narrower access is a shift and mask of it, a float one a bitcast. A
// register assigned once, from a slot's address, stands for the slot.
typedef struct { i32 slot, ins; i64 off; } av_pacc;
typedef struct { i64 lo, hi; i32 var; av_type vt; } av_pgrp;

static av_type av_intofsize_(i64 n) { return n == 1 ? AV_I8 : n == 2 ? AV_I16 : n <= 4 ? AV_I32 : AV_I64; }

static void av_opromote_(av_module *m, av_fn *f)
{
    i32 ns = f->nslots, nv = f->nvals;
    if (!ns || ns > 0x7ffff || av_retwice_(m, f)) return;
    i32 *ndef = NEW(m, nv, i32), *alias = NEW(m, nv, i32);
    u8 *ok = NEW(m, ns, u8);
    b32 any = 0;
    for (i32 s = 0; s < ns; s++) {
        av_slot *sl = &f->slots[s];
        ok[s] = !sl->param && !sl->gone && sl->size > 0 && sl->size <= 4096;
        any |= ok[s];
    }
    if (!any) return;
    for (i32 p = 0; p < f->nparams; p++) ndef[f->params[p]]++;
    for (i32 i = 0; i < f->nins; i++) {
        i32 d = av_odef_(f, &f->ins[i]);
        if (d) ndef[d]++;
    }
    for (b32 more = 1; more; ) {
        more = 0;
        for (i32 i = 0; i < f->nins; i++) {
            av_ins *in = &f->ins[i];
            if (in->op != O_COPY || !in->dst || f->vals[in->dst].kind != V_REG || ndef[in->dst] != 1
                    || f->vals[in->dst].flags & VF_PARAM || alias[in->dst]) continue;
            i32 src = f->vals[in->a].kind == V_SLOT ? in->a : alias[in->a];
            if (src && f->vals[src].type == AV_PTR) { alias[in->dst] = src; more = 1; }
        }
    }
    // the accesses; anything else done with a slot's address keeps it in memory
    av_pacc *acc = 0;
    i32 nacc = 0, cacc = 0;
    av_uslots u;
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_ASM) {   // register outputs are stored to slots of their own
            struct av_asmrec *r = &f->asms[in->imm];
            for (i32 k = 0; k < r->nout; k++) if (r->op[k].slot) ok[f->vals[r->op[k].slot].ref] = 0;
        }
        if (in->dst && f->vals[in->dst].kind == V_SLOT) ok[f->vals[in->dst].ref] = 0;   // written whole
        av_uslots_(f, in, &u);
        for (i32 k = 0; k < u.n + u.np; k++) {
            i32 v = k < u.n ? *u.v[k] : (i32)u.pp[k - u.n];
            i32 w = f->vals[v].kind == V_SLOT ? v : alias[v];
            if (!w) continue;
            i32 s = f->vals[w].ref;
            if (in->op == O_COPY && alias[in->dst]) continue;   // a register standing for it
            av_type t = in->type;
            i64 off = f->vals[w].imm + in->imm;
            av_type bt = in->op == O_STORE ? f->vals[in->b].type : t;   // a store may truncate its value
            if ((in->op == O_LOAD || in->op == O_STORE) && k < u.n && u.v[k] == &in->a
                    && f->vals[w].type == AV_PTR && !in->sub && !in->idx
                    && !av_isagg_(t) && t != AV_F80 && t != AV_I128 && t != AV_VOID
                    && (bt == t || (av_isint_(bt) && av_isint_(t) && bt != AV_I128))
                    && off >= 0 && off + m->types[t].size <= f->slots[s].size) {
                if (ok[s]) {
                    av_pacc *pa = PUSH(m, acc, nacc, cacc);
                    pa->slot = s;
                    pa->ins = i;
                    pa->off = off;
                }
            } else {
                ok[s] = 0;
            }
        }
    }
    // groups of overlapping accesses, per slot in offset order
    i32 *ord = NEW(m, nacc + 1, i32), *key = NEW(m, nacc + 1, i32), *grpof = NEW(m, nacc + 1, i32);
    for (i32 k = 0; k < nacc; k++) {
        ord[k] = k;
        key[k] = acc[k].slot * 4096 + (i32)acc[k].off;
    }
    av_sort_(m, ord, nacc, key);
    av_pgrp *grp = 0;
    i32 ngrp = 0, cgrp = 0;
    for (i32 k = 0; k < nacc; ) {
        i32 s = acc[ord[k]].slot, k0 = k, g0 = ngrp;
        for (; k < nacc && acc[ord[k]].slot == s; k++) {
            av_pacc *pa = &acc[ord[k]];
            av_type t = f->ins[pa->ins].type;
            i64 end = pa->off + m->types[t].size;
            if (ngrp == g0 || pa->off >= grp[ngrp - 1].hi) {
                av_pgrp *g = PUSH(m, grp, ngrp, cgrp);
                g->lo = pa->off;
                g->hi = end;
                g->vt = t;
            } else {
                av_pgrp *g = &grp[ngrp - 1];
                if (pa->off != g->lo || end != g->hi || t != g->vt) g->vt = AV_VOID;   // mixed
                if (end > g->hi) g->hi = end;
            }
            grpof[ord[k]] = ngrp - 1;
        }
        for (i32 g = g0; g < ngrp; g++) {
            if (grp[g].hi - grp[g].lo <= 8) continue;
            // a vector, read and written whole (as any vector type of its
            // size) or a lane at a time
            i64 size = grp[g].hi - grp[g].lo;
            av_type vt = 0;
            b32 good = size == 16 || size == 32;
            for (i32 j = k0; j < k && good; j++) {
                if (grpof[ord[j]] != g) continue;
                av_pacc *pa = &acc[ord[j]];
                av_type t = f->ins[pa->ins].type;
                i64 ts = m->types[t].size;
                if (av_isvec_(t)) {
                    good = pa->off == grp[g].lo && ts == size;
                    if (!vt) vt = t;
                } else {
                    good = ts <= 8 && (pa->off - grp[g].lo) % ts == 0;
                }
            }
            if (good && vt) grp[g].vt = vt;
            else ok[s] = 0;
        }
        if (ngrp - g0 > 64) ok[s] = 0;
        if (!ok[s]) {   // drop its groups
            ngrp = g0;
            for (i32 j = k0; j < k; j++) grpof[ord[j]] = -1;
        }
    }
    if (!ngrp) return;
    for (i32 g = 0; g < ngrp; g++) {
        if (grp[g].vt == AV_VOID) grp[g].vt = av_intofsize_(grp[g].hi - grp[g].lo);
        grp[g].var = av_newval_(f, grp[g].vt, V_REG);
    }
    for (i32 s = 0; s < ns; s++) if (ok[s]) f->slots[s].gone = 1;
    i32 *accof = NEW(m, f->nins, i32);   // instruction -> access + 1
    for (i32 k = 0; k < nacc; k++) if (ok[acc[k].slot]) accof[acc[k].ins] = k + 1;
    // rebuild the instruction list with the accesses rewritten
    av_ins *old = f->ins;
    i32 nold = f->nins;
    b32 dead = f->dead;
    i32 line = f->line, col = f->col, file = f->file;
    f->ins = 0;
    f->nins = f->cins = 0;
    f->dead = 0;
    for (i32 i = 0; i < nold; i++) {
        av_ins in = old[i];
        if (!accof[i]) {
            *PUSH(m, f->ins, f->nins, f->cins) = in;
            continue;
        }
        av_pacc *pa = &acc[accof[i] - 1];
        av_pgrp *g = &grp[grpof[accof[i] - 1]];
        f->line = in.line;
        f->col = in.col;
        f->file = in.file;
        av_type t = in.type, vt = g->vt, it = av_intofsize_(m->types[t].size);
        i64 sh = (pa->off - g->lo) * 8;
        b32 whole = pa->off == g->lo && m->types[t].size == m->types[vt].size;
        i32 r, x = g->var;
        if (av_isvec_(vt) && !whole) {   // a lane: of the vector type with lanes of its size
            i32 ls = (i32)m->types[t].size;
            av_type le = av_isflt_(t) ? t : ls == 1 ? AV_I8 : ls == 2 ? AV_I16 : ls == 4 ? AV_I32 : AV_I64;
            av_type lv = av_vecof_(le, m->types[vt].size);
            i32 lane = (i32)((pa->off - g->lo) / ls);
            i32 xv = lv == vt ? x : av_vop_(f, VO_BITS, lv, x, 0, 0, K_BITS);
            if (in.op == O_LOAD) {
                r = av_vop_(f, VO_LANE, le, xv, 0, 0, lane);
                if (t != le) r = av_cast_(f, K_BITS, t, r);
                av_ins *c = av_emit_(f, O_COPY);
                c->type = t;
                c->dst = in.dst;
                c->a = r;
            } else {
                i32 v = in.b;
                if (av_isflt_(f->vals[v].type) != av_isflt_(le)) v = av_cast_(f, K_BITS, le, v);
                else if (f->vals[v].type == AV_PTR) v = av_cast_(f, K_BITS, AV_I64, v);
                r = av_vop_(f, VO_SETLANE, lv, xv, v, 0, lane);
                if (lv != vt) r = av_vop_(f, VO_BITS, vt, r, 0, 0, K_BITS);
                av_ins *c = av_emit_(f, O_COPY);
                c->type = vt;
                c->dst = x;
                c->a = r;
            }
            continue;
        }
        if (av_isvec_(vt)) {   // whole, perhaps as another vector type
            if (in.op == O_LOAD) {
                r = t == vt ? x : av_vop_(f, VO_BITS, t, x, 0, 0, K_BITS);
                av_ins *c = av_emit_(f, O_COPY);
                c->type = t;
                c->dst = in.dst;
                c->a = r;
            } else {
                r = t == vt ? in.b : av_vop_(f, VO_BITS, vt, in.b, 0, 0, K_BITS);
                av_ins *c = av_emit_(f, O_COPY);
                c->type = vt;
                c->dst = x;
                c->a = r;
            }
            continue;
        }
        if (in.op == O_LOAD) {
            if (whole) r = t == vt ? x : av_cast_(f, K_BITS, t, x);
            else {
                r = sh ? av_bin_(f, B_USHR, x, av_intval_(f, vt, sh)) : x;
                r = av_cast_(f, K_UNSIGNED, it, r);
                if (t != it) r = av_cast_(f, K_BITS, t, r);
            }
            av_ins *c = av_emit_(f, O_COPY);
            c->type = t;
            c->dst = in.dst;
            c->a = r;
        } else {
            if (f->vals[in.b].type != t) in.b = av_cast_(f, K_SIGNED, t, in.b);   // what the store keeps
            if (whole) r = t == vt ? in.b : av_cast_(f, K_BITS, vt, in.b);
            else {
                i32 v = t == it ? in.b : av_cast_(f, K_BITS, it, in.b);
                v = av_cast_(f, K_UNSIGNED, vt, v);
                if (sh) v = av_bin_(f, B_SHL, v, av_intval_(f, vt, sh));
                u64 mask = ~((((u64)1 << (m->types[t].size * 8)) - 1) << sh);
                r = av_bin_(f, B_OR, av_bin_(f, B_AND, x, av_intval_(f, vt, (i64)mask)), v);
            }
            av_ins *c = av_emit_(f, O_COPY);
            c->type = vt;
            c->dst = x;
            c->a = r;
        }
    }
    f->dead = dead;
    f->line = line;
    f->col = col;
    f->file = file;
    for (i32 i = 0; i < f->nins; i++) if (f->ins[i].op == O_LABEL) f->lbl[f->ins[i].imm] = i;
}

static void av_optimize_(av_module *m, av_fn *f)
{
    if (av_optstop_ > 0 && !(av_optbits_ & 512)) av_opromote_(m, f);
    av_opt o = {0};
    o.m = m;
    o.f = f;
    if (!av_oblocks_(&o)) return;
    av_oedges_(&o);
    av_odom_(&o);
    if (av_optstop_ > 0) av_ossa_(&o);
    av_ofindmulti_(&o);
    if (av_optstop_ > 1) { av_osccp_(&o); av_ocompact_(&o); av_orecfg_(&o); }
    if (av_optstop_ > 2) { av_ocopies_(&o); av_ocompact_(&o); }
    if (av_optstop_ > 2 && !(av_optbits_ & 64)) av_oifconv_(&o);
    if (av_optstop_ > 2 && !(av_optbits_ & 32)) {
        av_opeep_(&o);
        if (!(av_optbits_ & 128)) av_obits_(&o);
        av_ocopies_(&o);
        av_ocompact_(&o);
    }
    if (av_optstop_ > 3 && !(av_optbits_ & 16)) {
        av_ognn_(&o);
        if (!(av_optbits_ & 32)) av_opeep_(&o);   // again, on merged values
        av_ocopies_(&o);
        av_ocompact_(&o);
    }
    if (av_optstop_ > 4 && !(av_optbits_ & 8)) av_olicm_(&o);
    if (av_optstop_ > 4 && !(av_optbits_ & 4096)) av_opromem_(&o);
    if (av_optstop_ > 5 && !(av_optbits_ & 256)) av_oaddr_(&o);
    if (av_optstop_ > 5) av_odce_(&o);
    av_ophicopies_(&o);
    av_osimplify_(&o);
    av_olayout_(&o);
    if (av_optstop_ > 6) av_ofold_(m, f);
}

static void av_optfn_(av_module *m, av_fn *f)
{
    if (f->optimized || f->hasasmgoto) return;
    f->optimized = 1;
    i32 n = ++m->noptfns;
    if (n < av_optfirst_ || n > av_optlast_) return;   // bisecting
    if (!(av_optbits_ & 4)) av_inline_(m, f);
    av_optimize_(m, f);
}

// the module's functions in call graph postorder: callees before callers
static void av_optall_(av_module *m)
{
    u8 *seen = NEW(m, m->nsyms, u8);
    if (m->opt >= 2) {   // static functions called once, and named nowhere else
        i32 *ncall = NEW(m, m->nsyms, i32);
        u8 *other = NEW(m, m->nsyms, u8);
        for (av_fn *f = m->fns; f; f = f->next) {
            for (i32 i = 0; i < f->nins; i++) {
                av_ins *in = &f->ins[i];
                av_uslots u;
                av_uslots_(f, in, &u);
                for (i32 k = 0; k < u.n + u.np; k++) {
                    i32 v = k < u.n ? *u.v[k] : (i32)u.pp[k - u.n];
                    if (!v || f->vals[v].kind != V_SYM) continue;
                    i32 sy = f->vals[v].ref;
                    if (in->op == O_CALL && k < u.n && u.v[k] == &in->a && !f->vals[v].imm) ncall[sy]++;
                    else other[sy] = 1;
                }
            }
        }
        for (av_data *d = m->datas; d; d = d->next) for (i32 r = 0; r < d->nrels; r++) other[d->rels[r].sym] = 1;
        m->once = NEW(m, m->nsyms, u8);
        for (i32 sy = 0; sy < m->nsyms; sy++) {
            av_symbol *s = &m->syms[sy];
            if (s->kind == SK_ALIAS) other[s->alias] = 1;
        }
        for (i32 sy = 0; sy < m->nsyms; sy++) {
            av_symbol *s = &m->syms[sy];
            m->once[sy] = s->kind == SK_FUNC && s->fn && (s->flags & AV_STATIC) && ncall[sy] == 1 && !other[sy];
        }
    }
    struct { av_fn *f; i32 at; } *st = 0;
    i32 nst = 0, cst = 0;
    for (av_fn *root = m->fns; root; root = root->next) {
        if (seen[root->sym]) continue;
        seen[root->sym] = 1;
        nst = 0;
        PUSH(m, st, nst, cst)->f = root;
        st[nst - 1].at = 0;
        while (nst) {
            av_fn *f = st[nst - 1].f;
            av_fn *g = 0;
            while (!g && st[nst - 1].at < f->nins) {
                av_ins *in = &f->ins[st[nst - 1].at++];
                if (in->op != O_CALL || f->vals[in->a].kind != V_SYM) continue;
                av_symbol *s = &m->syms[f->vals[in->a].ref];
                if (s->kind == SK_FUNC && s->fn && !seen[s->fn->sym]) g = s->fn;
            }
            if (g) {
                seen[g->sym] = 1;
                PUSH(m, st, nst, cst)->f = g;
                st[nst - 1].at = 0;
                continue;
            }
            av_optfn_(m, f);
            nst--;
        }
    }
    m->once = 0;
}

// Loads used once, by the next instruction, an integer operation that
// can take a memory operand: folded into it (add (%rdi),%eax).
static void av_foldloads_(av_cg *g)
{
    av_fn *f = g->f;
    av_module *m = g->m;
    i32 *nuse = NEW(m, f->nvals, i32), *ndef = NEW(m, f->nvals, i32);
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        av_uslots u;
        av_uslots_(f, in, &u);
        for (i32 q = 0; q < u.n; q++) nuse[*u.v[q]]++;
        for (i32 q = 0; q < u.np; q++) nuse[u.pp[q]]++;
        if (in->dst && in->op != O_STORE && !av_isterm_(in->op) && in->op != O_LABEL) ndef[in->dst]++;
    }
    for (i32 p = 0; p < f->nparams; p++) ndef[f->params[p]]++;
    for (i32 i = 0; i + 1 < f->nins; i++) {
        av_ins *ld = &f->ins[i], *in = &f->ins[i + 1];
        i32 v = ld->dst;
        if (ld->op != O_LOAD || ld->sub || !v || f->vals[v].kind != V_REG || nuse[v] != 1 || ndef[v] != 1) continue;
        // a load widened right after: one movsx/movzx from memory
        if (in->op == O_CAST && in->a == v && av_is64_(in->type) && av_isint_(in->type) && in->sub != K_BITS
                && (ld->type == AV_I32 || ld->type == AV_U8 || ld->type == AV_U16
                    || ((ld->type == AV_I8 || ld->type == AV_I16) && in->sub == K_SIGNED))
                && f->vals[in->dst].kind == V_REG) {
            if (!g->extld) g->extld = NEW(m, f->nins + 1, i32);
            if (!g->folded) {
                g->foldld = NEW(m, f->nins + 1, i32);
                g->folded = NEW(m, f->nins + 1, u8);
            }
            g->extld[i + 1] = i + 1;
            g->folded[i] = 1;
            continue;
        }
        if (!av_isflt_(ld->type) && (!av_isint_(ld->type) || ld->type == AV_I128
                || (av_ti_(m, ld->type)->size != 4 && av_ti_(m, ld->type)->size != 8))) continue;
        if (in->op == O_CMP && in->sub <= AV_UGE && (in->a == v) != (in->b == v) && av_isint_(f->vals[in->a].type)
                && av_ti_(m, f->vals[in->a].type)->size == av_ti_(m, ld->type)->size
                && av_ti_(m, f->vals[in->b].type)->size == av_ti_(m, ld->type)->size) {
            if (!g->foldld) {
                g->foldld = NEW(m, f->nins + 1, i32);
                g->folded = NEW(m, f->nins + 1, u8);
            }
            g->foldld[i + 1] = i + 1;
            g->folded[i] = 1;
            continue;
        }
        if (in->op != O_BIN || in->type != ld->type || f->vals[in->dst].kind != V_REG) continue;
        if (av_isflt_(in->type) && in->sub > B_DIV) continue;   // float: add, sub, mul, div
        b32 comm = in->sub == B_ADD || in->sub == B_AND || in->sub == B_OR || in->sub == B_XOR || in->sub == B_MUL;
        if (!comm && in->sub != B_SUB && !(in->sub == B_DIV && av_isflt_(in->type))) continue;
        if (in->a == v && in->b == v) continue;
        if (in->a == v) {
            if (!comm) continue;
            in->a = in->b;   // the memory operand second
            in->b = v;
        }
        if (in->b != v) continue;
        if (!g->foldld) {
            g->foldld = NEW(m, f->nins + 1, i32);
            g->folded = NEW(m, f->nins + 1, u8);
        }
        g->foldld[i + 1] = i + 1;
        g->folded[i] = 1;
    }
}

// Tail duplication: a small block ending in a jump table (an
// interpreter's dispatch, a computed goto) is copied into the blocks that
// jump to it, so each has its own indirect jump (one the branch predictor
// can learn); the copies share the table.
static void av_taildup_(av_module *m, av_fn *f)
{
    i32 *njmp = NEW(m, f->nlbls, i32), *body = NEW(m, f->nlbls, i32), *blen = NEW(m, f->nlbls, i32);
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_JMP && in->imm > 0 && in->imm < f->nlbls) njmp[in->imm]++;
        if (in->op != O_LABEL) continue;
        i32 k = i + 1;
        for (; k < f->nins && k - i <= 7; k++) {
            u8 op = f->ins[k].op;
            if (op == O_LABEL || op == O_CALL || op == O_ASM || (av_isterm_(op) && op != O_SWITCH)) break;
            if (op == O_SWITCH) {
                if (!f->ins[k].sub) { body[in->imm] = i + 1; blen[in->imm] = k - i; }
                break;
            }
        }
    }
    i32 extra = 0, any = 0;
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_JMP && blen[in->imm] && njmp[in->imm] >= 2) { extra += blen[in->imm] - 1; any = 1; }
    }
    if (!any || extra > 20000) return;
    av_ins *ni = NEW(m, f->nins + extra, av_ins);
    i32 n = 0;
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        if (in->op == O_JMP && blen[in->imm] && njmp[in->imm] >= 2) {
            i32 b = body[in->imm];
            for (i32 k = 0; k < blen[in->imm]; k++) {
                ni[n] = f->ins[b + k];
                ni[n].line = in->line;   // where the jump was
                ni[n].file = in->file;
                n++;
            }
            continue;
        }
        if (in->op == O_LABEL) f->lbl[in->imm] = n;
        ni[n++] = *in;
    }
    f->ins = ni;
    f->nins = n;
}

// Live-range splitting around innermost loops: each value a loop uses
// that lives into it gets a copy of its own for the loop (made before the
// header; copied back on the way out when the loop sets it), so the
// allocator can keep the copy in a register for the loop while the
// long-lived original stays in memory. Copies that land in one register
// cost nothing (moves to themselves are not emitted).
static void av_splitloops_(av_cg *g, av_module *m, av_fn *f)
{
    i32 n = f->nins, nv0 = f->nvals, nl0 = f->nlbls;
    // label -> index, or -1 (also for the labels made here: at most two
    // per instruction)
    i32 *at = NEW(m, nl0 + 2*n + 8, i32);
    for (i32 l = 0; l < nl0 + 2*n + 8; l++) at[l] = -1;
    for (i32 i = 0; i < n; i++) {
        if (f->ins[i].op == O_LABEL) at[f->ins[i].imm] = i;
        if (f->ins[i].op == O_ASM) return;
    }
    // loops: a jump back to header h from as far as spanend[h]
    i32 *spanend = NEW(m, n + 1, i32);
    for (i32 i = 0; i < n; i++) spanend[i] = -1;
    b32 any = 0;
    for (i32 i = 0; i < n; i++) {
        av_ins *in = &f->ins[i];
        i32 tg[2], nt = 0;
        if (in->op == O_JMP) tg[nt++] = (i32)in->imm;
        if (in->op == O_BR) { tg[nt++] = in->b; tg[nt++] = (i32)in->imm; }
        for (i32 k = 0; k < nt; k++) {
            i32 h = at[tg[k]];
            if (h >= 0 && h < i && i > spanend[h]) { spanend[h] = i; any = 1; }
        }
    }
    // loops that are innermost (no header inside) and small
    any = 0;
    for (i32 h = 0; h < n && !any; h++) {
        i32 e = spanend[h];
        if (e < 0 || e - h > 300) continue;
        any = 1;
        for (i32 i = h + 1; i <= e && any; i++) any = spanend[i] < 0;
    }
    if (!any || f->nvals < 2*AV_NINTREGS) return;
    // the live sets, to see where registers may run short
    if (!av_blocks_(g)) return;
    av_liveness_(g);
    // where each label is jumped to from: the first and last jump, and
    // whether a jump table names it
    i32 *jlo = NEW(m, nl0 + 1, i32), *jhi = NEW(m, nl0 + 1, i32);
    u8 *jsw = NEW(m, nl0 + 1, u8);
    for (i32 l = 0; l < nl0; l++) { jlo[l] = n; jhi[l] = -1; }
    for (i32 i = 0; i < n; i++) {
        av_ins *in = &f->ins[i];
        i32 tg[2], nt = 0;
        if (in->op == O_JMP) tg[nt++] = (i32)in->imm;
        if (in->op == O_BR) { tg[nt++] = in->b; tg[nt++] = (i32)in->imm; }
        if (in->op == O_SWITCH) {
            i64 nc = f->pool[in->imm];
            for (i64 c = 0; c < nc; c++) jsw[f->pool[in->imm + 2 + 2*c]] = 1;
            jsw[in->b] = 1;
        }
        for (i32 k = 0; k < nt; k++) {
            if (i < jlo[tg[k]]) jlo[tg[k]] = i;
            if (i > jhi[tg[k]]) jhi[tg[k]] = i;
        }
    }
    // values that are floats, as a bitset over the allocator's numbering
    i32 nw = (g->nrv + 63) / 64;
    u64 *fl = NEW(m, nw + 1, u64);
    for (i32 d = 0; d < g->nrv; d++) if (av_inxmm_(f->vals[g->rv[d]].type)) fl[d >> 6] |= (u64)1 << (d & 63);
    typedef struct { i32 v, nv; b32 set; } av_spair;
    typedef struct { i32 h, pre, p0, p1; } av_sloop;
    typedef struct { i32 lbl, to, p0, p1; } av_sexit;
    av_spair *pr = 0; i32 npr = 0, cpr = 0;
    av_sloop *lp = 0; i32 nlp = 0, clp = 0;
    av_sexit *ex = 0; i32 nex = 0, cex = 0;
    i32 *stamp = NEW(m, nv0, i32), *idx = NEW(m, nv0, i32);
    for (i32 h = 0; h < n; h++) {
        i32 e = spanend[h];
        if (e < 0 || e - h > 300 || f->ins[h].op != O_LABEL) continue;
        // only where registers may run short: many values live into it
        i32 hb = g->lblk[f->ins[h].imm];
        if (hb < 0) continue;
        i32 ni = 0, nx = 0;
        for (i32 w = 0; w < nw; w++) {
            u64 x = g->blk[hb].in[w];
            for (u64 y = x & ~fl[w]; y; y &= y - 1) ni++;
            for (u64 y = x & fl[w]; y; y &= y - 1) nx++;
        }
        if (ni < AV_NINTREGS - 2 && nx < AV_NFLTREGS - 2) continue;
        b32 ok = !jsw[f->ins[h].imm];
        for (i32 i = h + 1; i <= e && ok; i++) {
            av_ins *in = &f->ins[i];
            ok = spanend[i] < 0 && in->op != O_SWITCH;
            // no way in but the header
            if (ok && in->op == O_LABEL) ok = !jsw[in->imm] && jlo[in->imm] >= h && jhi[in->imm] <= e;
        }
        // nor through the blocks of copies on earlier loops' ways out
        for (i32 k = 0; k < nex && ok; k++) ok = at[ex[k].to] <= h || at[ex[k].to] > e;
        if (!ok) continue;
        // the values: used in the loop, and either set nowhere in it or used
        // before they are set (in layout order: they live in)
        i32 p0 = npr, st = h + 1;
        for (i32 i = h; i <= e; i++) {
            av_ins *in = &f->ins[i];
            av_uslots u;
            av_uslots_(f, in, &u);
            for (i32 q = 0; q < u.n + u.np; q++) {
                i32 v = q < u.n ? *u.v[q] : (i32)u.pp[q - u.n];
                if (v <= 0 || v >= nv0 || f->vals[v].kind != V_REG || stamp[v] == st) continue;
                av_type t = f->vals[v].type;
                stamp[v] = st;
                idx[v] = -1;
                if (t == AV_F80 || t == AV_I128 || av_isagg_(t) || (av_isvec_(t) && !av_vregw_(m, t))) continue;
                av_spair *x = PUSH(m, pr, npr, cpr);
                x->v = v;
                x->nv = av_newval_(f, t, V_REG);
                x->set = 0;
                idx[v] = npr - 1;
            }
            i32 d = av_odef_(f, in);
            if (d > 0 && d < nv0) {
                if (stamp[d] != st) { stamp[d] = st; idx[d] = -1; }   // set before used: a loop temporary
                else if (idx[d] >= 0) pr[idx[d]].set = 1;
            }
        }
        // a value the loop only reads and that lives on after it would be
        // live twice in the loop (copy and original): left alone
        for (i32 k = p0; k < npr; k++) {
            if (pr[k].set) continue;
            i32 d = g->dense[pr[k].v];
            b32 after = d < 0;
            for (i32 i = h; i <= e && !after; i++) {
                av_ins *in = &f->ins[i];
                for (i32 t = 0; t < 2 && !after; t++) {
                    if (in->op != O_BR && (in->op != O_JMP || t)) continue;
                    i32 to = in->op == O_BR && !t ? in->b : (i32)in->imm;
                    if (at[to] >= h && at[to] <= e) continue;
                    i32 bk = to < f->nlbls && to < nl0 ? g->lblk[to] : -1;
                    after = bk < 0 || av_bitget_(g->blk[bk].in, d);
                }
            }
            if (after) idx[pr[k].v] = -1;
        }
        {   // drop them from the list
            i32 w = p0;
            for (i32 k = p0; k < npr; k++) if (idx[pr[k].v] >= 0) { pr[w] = pr[k]; idx[pr[w].v] = w; w++; }
            npr = w;
        }
        if (npr == p0) continue;
        // rename inside
        for (i32 i = h; i <= e; i++) {
            av_ins *in = &f->ins[i];
            av_uslots u;
            av_uslots_(f, in, &u);
            #define REN(x) ((x) > 0 && (x) < nv0 && stamp[x] == st && idx[x] >= 0 ? pr[idx[x]].nv : (x))
            for (i32 q = 0; q < u.n; q++) *u.v[q] = REN(*u.v[q]);
            for (i32 q = 0; q < u.np; q++) u.pp[q] = REN((i32)u.pp[q]);
            i32 d = av_odef_(f, in);
            if (d) in->dst = REN(d);
            #undef REN
        }
        av_sloop *L = PUSH(m, lp, nlp, clp);
        L->h = h;
        L->pre = av_newlbl_(f);
        L->p0 = p0;
        L->p1 = npr;
        // jumps from outside to the header go to the copies before it
        for (i32 i = 0; i < n; i++) {
            if (i >= h && i <= e) continue;
            av_ins *in = &f->ins[i];
            if (in->op == O_JMP && at[in->imm] == h) in->imm = L->pre;
            if (in->op == O_BR && at[in->b] == h) in->b = L->pre;
            if (in->op == O_BR && at[in->imm] == h) in->imm = L->pre;
        }
        // jumps out, when the loop sets a value: through a block of copies back
        b32 sets = 0;
        for (i32 k = p0; k < npr; k++) sets |= pr[k].set;
        for (i32 i = h; i <= e && sets; i++) {
            av_ins *in = &f->ins[i];
            for (i32 k = 0; k < 2; k++) {
                if (in->op != O_BR && (in->op != O_JMP || k)) continue;
                i32 to = in->op == O_BR && !k ? in->b : (i32)in->imm;
                if (at[to] >= h && at[to] <= e) continue;
                av_sexit *x = PUSH(m, ex, nex, cex);
                x->lbl = av_newlbl_(f);
                x->to = to;
                x->p0 = p0;
                x->p1 = npr;
                if (in->op == O_BR && !k) in->b = x->lbl;
                else in->imm = x->lbl;
            }
        }
    }
    if (!nlp) return;
    i32 total = n + nlp + npr;
    for (i32 k = 0; k < nex; k++) total += 2 + ex[k].p1 - ex[k].p0;
    av_ins *ni = NEW(m, total + 1, av_ins);
    i32 nn = 0, li = 0;
    for (i32 i = 0; i < n; i++) {
        if (li < nlp && lp[li].h == i) {   // the copies in, under their label
            av_sloop *L = &lp[li++];
            av_zero_(&ni[nn], (iz)sizeof(av_ins));
            ni[nn].op = O_LABEL;
            ni[nn].imm = L->pre;
            nn++;
            for (i32 k = L->p0; k < L->p1; k++) {
                av_ins *c = &ni[nn++];
                av_zero_(c, (iz)sizeof(*c));
                c->op = O_COPY;
                c->dst = pr[k].nv;
                c->a = pr[k].v;
                c->type = f->vals[pr[k].v].type;
                c->line = f->ins[i].line;
                c->file = f->ins[i].file;
            }
        }
        ni[nn++] = f->ins[i];
    }
    for (i32 k = 0; k < nex; k++) {   // the exits' blocks, at the end
        av_zero_(&ni[nn], (iz)sizeof(av_ins));
        ni[nn].op = O_LABEL;
        ni[nn].imm = ex[k].lbl;
        nn++;
        for (i32 q = ex[k].p0; q < ex[k].p1; q++) {
            if (!pr[q].set) continue;
            av_ins *c = &ni[nn++];
            av_zero_(c, (iz)sizeof(*c));
            c->op = O_COPY;
            c->dst = pr[q].v;
            c->a = pr[q].nv;
            c->type = f->vals[pr[q].v].type;
        }
        av_zero_(&ni[nn], (iz)sizeof(av_ins));
        ni[nn].op = O_JMP;
        ni[nn].imm = ex[k].to;
        for (i32 q = 0; q < nlp; q++) {   // into another split loop: through its copies
            if (f->ins[lp[q].h].imm == ex[k].to) ni[nn].imm = lp[q].pre;
        }
        nn++;
    }
    f->ins = ni;
    f->nins = nn;
    for (i32 i = 0; i < nn; i++) if (ni[i].op == O_LABEL) f->lbl[ni[i].imm] = i;
}

// A compare used only by the branch ending its block moves down to the
// branch, so that the two fuse (the flags, then a jcc), when nothing
// between redefines its operands and no call or asm lies between.
static void av_sinkcmps_(av_module *m, av_fn *f)
{
    u8 *nuse = NEW(m, f->nvals, u8), *ndef = NEW(m, f->nvals, u8);
    for (i32 i = 0; i < f->nins; i++) {
        av_ins *in = &f->ins[i];
        av_uslots u;
        av_uslots_(f, in, &u);
        for (i32 k = 0; k < u.n; k++) if (nuse[*u.v[k]] < 2) nuse[*u.v[k]]++;
        for (i32 k = 0; k < u.np; k++) if (u.pp[k] > 0 && u.pp[k] < f->nvals && nuse[u.pp[k]] < 2) nuse[u.pp[k]]++;
        if (in->dst && ndef[in->dst] < 2) ndef[in->dst]++;
        if (in->op == O_ASM) {
            struct av_asmrec *r = &f->asms[in->imm];
            for (i32 k = 0; k < r->nout; k++) if (r->op[k].val && ndef[r->op[k].val] < 2) ndef[r->op[k].val] += 2;
        }
    }
    for (i32 i = 1; i < f->nins; i++) {
        av_ins *br = &f->ins[i];
        if ((br->op != O_BR && br->op != O_SELECT) || f->ins[i - 1].op == O_CMP) continue;
        i32 cv = br->op == O_BR ? br->a : br->idx;
        i32 j = i - 1;
        b32 ok = 1;
        for (; j >= 0 && ok; j--) {
            av_ins *in = &f->ins[j];
            if (in->op == O_CMP && in->dst == cv) break;
            ok = in->op != O_LABEL && in->op != O_CALL && in->op != O_ASM && !av_isterm_(in->op)
              && in->op != O_PHI && in->dst != cv;
        }
        if (!ok || j < 0) continue;
        av_ins c = f->ins[j];
        if (ndef[c.dst] != 1 || nuse[c.dst] != 1) continue;
        for (i32 k = j + 1; k < i && ok; k++) {
            i32 d = f->ins[k].dst;
            ok = !d || (d != c.a && d != c.b);
        }
        if (!ok) continue;
        for (i32 k = j; k + 1 < i; k++) f->ins[k] = f->ins[k + 1];
        f->ins[i - 1] = c;
    }
}

static void av_dbgvars_(av_cg *g, iz start);

// Win64 prologue: push rbp; rbp set 16*fo above rsp, as the unwinder
// reads it, with the saved registers between; saves; the rest of the
// frame, its pages touched first when it is large (as __chkstk would).
enum { UWOP_PUSH_NONVOL, UWOP_ALLOC_LARGE, UWOP_ALLOC_SMALL, UWOP_SET_FPREG, UWOP_SAVE_NONVOL,
       UWOP_SAVE_XMM128 = 8 };

static void av_wuw_(av_cg *g, i32 op, i32 info, u32 extra)
{
    av_dfn *df = g->dfn;
    if (df->nuw == 24) return;
    df->uw[df->nuw].off = (u8)(g->a.b->len - df->start);
    df->uw[df->nuw].op = (u8)op;
    df->uw[df->nuw].info = (u8)info;
    df->uw[df->nuw++].extra = extra;
}

static void av_wprologue_(av_cg *g)
{
    av_asm *a = &g->a;
    av_dfn *df = g->dfn;
    av_push_(a, RBP);
    av_wuw_(g, UWOP_PUSH_NONVOL, RBP, 0);
    if (g->wsave) {
        av_alui_(a, 5, 8, av_R_(RSP), g->wsave);
        av_wuw_(g, g->wsave <= 128 ? UWOP_ALLOC_SMALL : UWOP_ALLOC_LARGE, g->wsave <= 128 ? g->wsave/8 - 1 : 0, (u32)g->wsave/8);
        av_lea_(a, RBP, av_M_(RSP, g->wsave));
    } else {
        av_mov_rr_(a, 8, RBP, RSP);
    }
    av_wuw_(g, UWOP_SET_FPREG, 0, 0);
    df->uwfo = (u8)(g->wsave / 16);
    for (i32 k = 0; k < df->ncs; k++) {
        i32 r = df->csreg[k];
        av_rm x = av_M_(RBP, df->csoff[k]);
        if (r >= XMM0) {
            av_sse_(a, 0, 0, 0x0f29, r, x);   // movaps
            av_wuw_(g, UWOP_SAVE_XMM128, r - XMM0, (u32)(g->wsave + df->csoff[k]) / 16);
        } else {
            av_store_(a, 8, x, r);
            av_wuw_(g, UWOP_SAVE_NONVOL, r, (u32)(g->wsave + df->csoff[k]) / 8);
        }
    }
    i32 rest = g->frame - g->wsave;
    if (rest >= 4096) {
        av_mov_rr_(a, 8, RAX, RSP);
        av_lea_(a, R11, av_M_(RSP, -rest));
        iz top = a->b->len;
        av_alui_(a, 5, 8, av_R_(RAX), 4096);
        av_test_(a, 4, av_M_(RAX, 0), RAX);
        av_alu_(a, 7, 8, RAX, av_R_(R11));
        av_patch32_(a, av_jcc32_(a, CC_A), top);
    }
    if (rest) {
        av_xop_(a, 8, 0x81, 0x81, 5, av_R_(RSP), 4);   // sub rsp, rest
        av_e4_(a, rest);
        if (rest <= 128) av_wuw_(g, UWOP_ALLOC_SMALL, rest/8 - 1, 0);
        else av_wuw_(g, UWOP_ALLOC_LARGE, rest < 8*65536 ? 0 : 1, rest < 8*65536 ? (u32)rest/8 : (u32)rest);
    }
    df->uwprolog = (u8)(a->b->len - df->start);
}

// Restore the callee-saved registers and take down the frame (not ret)
static void av_epilogue_(av_cg *g)
{
    av_asm *a = &g->a;
    av_dfn *df = g->dfn;
    for (i32 k = df->ncs - 1; k >= 0; k--) {
        if (df->csreg[k] >= XMM0) av_sse_(a, 0, 0, 0x0f28, df->csreg[k], av_M_(RBP, df->csoff[k]));   // movaps
        else av_load_(a, 8, df->csreg[k], av_fb_(g, df->csoff[k]));
    }
    if (g->fpo) {
        av_alui_(a, 0, 8, av_R_(RSP), g->frame + 8);
    } else if (df->leaf) {
    } else if (av_win_(g->m)) {   // the form Windows' unwinder knows as an epilogue
        av_lea_(a, RSP, av_M_(RBP, 0));
        av_pop_(a, RBP);
    } else {
        av_e1_(a, 0xc9);   // leave
    }
}

static void av_genfn_(av_out *out, av_fn *f)
{
    av_module *m = out->m;
    av_cg cg = {0};
    av_cg *g = &cg;
    g->m = m;
    g->f = f;
    g->out = out;
    b32 win = av_win_(m);
    g->regs = win ? &av_w64regs_ : &av_x86regs_;
    av_osec *text = &out->o.secs[out->stext];
    g->a.m = m;
    g->a.b = &text->b;
    g->a.sec = text;
    if (f->optimized && !f->rotated && av_optstop_ > 6 && !(av_optbits_ & 1024)) {
        f->rotated = 1;
        av_orotate_(m, f);
    }
    if (f->optimized && m->opt >= 2 && !(av_optbits_ & 8192)) av_taildup_(m, f);
    if (f->optimized && m->opt >= 2 && !(av_optbits_ & 131072)) av_splitloops_(g, m, f);
    if (f->optimized && !(av_optbits_ & 8192)) av_sinkcmps_(m, f);
    if (f->optimized && !(av_optbits_ & 8192)) av_foldloads_(g);
    // no frame pointer where nothing needs one: rbp is then a register
    g->fpo = m->opt >= 2 && !out->debug && !f->variadic && !f->hasframe && !f->hasasm && !win
             && !(av_optbits_ & 16384);
    for (i32 i = 0; i < f->nins && g->fpo; i++) {
        u8 op = f->ins[i].op;
        g->fpo = op != O_ALLOCA && op != O_SPSAVE && op != O_SPRESTORE && op != O_VASTART && op != O_ASM;
    }
    if (!av_blocks_(g)) return;
    av_liveness_(g);
    av_paramabi_(g);
    av_regalloc_(g);
    for (i32 v = 0; v < f->nvals && !g->ymm; v++) {
        av_type vt = f->vals[v].type;
        g->ymm = av_isvec_(vt) && av_vbytes_(vt) == 32 && (m->cpu & AV_AVX);
    }
    g->yret = av_isvec_(f->ret) && av_vbytes_(f->ret) == 32 && !g->retmem;

    av_dfn *df = PUSH(m, out->fns, out->nfns, out->cfns);
    g->dfn = df;
    if (f->hasasm) g->usedcs |= 1u << RBX | 1u << R12 | 1u << R13 | 1u << R14 | 1u << R15;
    if (f->hasasm && win) g->usedcs |= AV_WKEPT & ~((u64)1 << RBP);
    for (i32 v = 0; v < f->nvals && win; v++) {   // Win64: the scratch xmm13-15 are callee-saved
        av_type t = f->vals[v].type;
        if (av_isflt_(t) || (av_isagg_(t) && av_ti_(m, t)->vec)) {
            g->usedcs |= (u64)7 << XMM13;
            break;
        }
    }
    av_frame_(g);

    av_secalign_(m, text, 16);
    iz start = text->b.len;
    if (out->debug && m->opt) g->ioff = NEW(m, f->nins + 1, iz);
    df->sym   = out->symmap[f->sym];
    df->name  = m->syms[f->sym].name;
    df->start = start;
    df->line  = f->declline;
    df->file  = f->declfile;
    df->ret   = f->ret;
    df->retdt = f->retdt;
    df->global = !(m->syms[f->sym].flags & AV_STATIC);
    av_asm *a = &g->a;
    if (out->debug && f->declline) {
        av_row *r = PUSH(m, out->rows, out->nrows, out->crows);
        r->off  = start;
        r->file = f->declfile;
        r->line = f->declline;
    }
    // an optimized leaf with nothing in memory and nothing on the stack:
    // no frame at all
    df->leaf = m->opt && !g->frame && !df->ncs && !f->variadic && !g->retmem && !f->hasframe;
    for (i32 p = 0; p < f->nparams && df->leaf; p++) df->leaf = !g->pabi[p].mem;
    for (i32 i = 0; i < f->nins && df->leaf; i++) {
        av_ins *in = &f->ins[i];
        switch (in->op) {
        case O_CALL: case O_ALLOCA: case O_VASTART: case O_VAARG: case O_SPSAVE: case O_SPRESTORE: case O_ASM:
            df->leaf = 0;
            break;
        case O_COPYMEM:   // a long one pushes
            df->leaf = av_ti_(m, in->type)->size <= 256;
            break;
        }
        if (in->type == AV_F80) df->leaf = 0;
    }
    if (df->leaf) g->fpo = 0;
    df->fpo = g->fpo;
    if (win) {
        if (!df->leaf) av_wprologue_(g);
    } else if (g->fpo) {   // rsp as it would be after push rbp; mov rbp, rsp; sub rsp, frame
        av_xop_(a, 8, 0x81, 0x81, 5, av_R_(RSP), 4);
        av_e4_(a, g->frame + 8);
        df->cfi_push = df->cfi_mov = a->b->len - start;
        df->cfabase = g->frame + 16;
    } else {
        if (!df->leaf) {
            av_push_(a, RBP);
            df->cfi_push = a->b->len - start;
            av_mov_rr_(a, 8, RBP, RSP);
            df->cfi_mov = a->b->len - start;
        }
        if (g->frame) {
            av_xop_(a, 8, 0x81, 0x81, 5, av_R_(RSP), 4);   // sub rsp, frame
            av_e4_(a, g->frame);
        }
    }
    for (i32 k = 0; k < df->ncs && !win; k++) av_store_(a, 8, av_fb_(g, df->csoff[k]), df->csreg[k]);
    df->cfi_saves = a->b->len - start;
    av_genparams_(g);
    if (out->debug) {
        av_row *r = PUSH(m, out->rows, out->nrows, out->crows);
        i32 line = f->declline, file = f->declfile;
        for (i32 i = 0; i < f->nins; i++) {
            if (f->ins[i].line) {
                line = f->ins[i].line;
                file = f->ins[i].file;
                break;
            }
        }
        r->off  = a->b->len;
        r->file = file;
        r->line = line;
        r->pe   = 1;
        g->lastline = line;
        g->lastfile = file;
    }
    iz *boff = NEW(m, g->nblk + 1, iz);
    i32 *fwd = NEW(m, g->nblk + 1, i32);   // a block whose code is one jmp: its target
    for (i32 k = 0; k <= g->nblk; k++) fwd[k] = -1;
    for (i32 k = 0; k < g->nblk; k++) {
        av_blk *b = &g->blk[k];
        if (!b->reach) continue;
        g->cur = k;
        boff[k] = a->b->len;
        i32 fix0 = g->nfix;
        for (i32 i = b->first; i <= b->last; i++) {
            if (g->ioff) g->ioff[i] = a->b->len;
            av_genins_(g, i);
        }
        if (b->falls && b->next < 0 && k == g->nblk - 1) {
            // falls off the end of a void function: into the epilogue
        } else if (b->falls && k + 1 < g->nblk && g->blk[k].next != k + 1) {
            av_jumpto_(g, k + 1);
        }
        if (a->b->len - boff[k] == 5 && g->nfix == fix0 + 1 && a->b->data[boff[k]] == 0xe9
                && g->fix[fix0].at == boff[k] + 1 && !g->fix[fix0].base) fwd[k] = g->fix[fix0].blk;
    }
    boff[g->nblk] = a->b->len;
    if (g->ioff) g->ioff[f->nins] = a->b->len;
    for (i32 i = 0; i < g->nfix; i++) {   // jumps to a jump go straight to its target
        av_cgfix *fx = &g->fix[i];
        for (i32 n = 0; n < 8 && fwd[fx->blk] >= 0 && fwd[fx->blk] != fx->blk; n++) fx->blk = fwd[fx->blk];
    }
    if (g->ymm && !g->yret) av_vzeroupper_(g);
    av_epilogue_(g);
    df->cfi_ret = a->b->len - start;
    av_e1_(a, 0xc3);   // ret
    for (i32 i = 0; i < g->nfix; i++) {
        av_cgfix *fx = &g->fix[i];
        if (fx->base) av_putat32_(a, fx->at, boff[fx->blk] - fx->base);
        else av_patch32_(a, fx->at, boff[fx->blk]);
    }
    df->end = a->b->len;
    out->o.syms[df->sym].value = start;
    out->o.syms[df->sym].size  = df->end - start;
    av_dbgvars_(g, start);
}

// The function's variables for the debugger.
static void av_dbgvars_(av_cg *g, iz start)
{
    av_module *m = g->m;
    av_fn *f = g->f;
    av_out *out = g->out;
    av_dfn *df = g->dfn;
    // debug variables (copied out before the arena is reset)
    av_dvar *vars = 0;
    i32 nvars = 0, cvars = 0;
    if (out->debug) {
        for (i32 v = 0; v < f->nvals; v++) {
            av_value *x = &f->vals[v];
            if (!(x->flags & VF_NAMED)) continue;
            i32 off;
            av_type t = x->type;
            // a spill slot holds the value only while it is live: none
            // after optimization, where variables are not kept in memory
            if (x->kind == V_REG && g->spill[v] && !m->opt) off = g->spill[v];
            else if (x->kind == V_SLOT && !x->imm && !f->slots[x->ref].gone) {
                off = f->slots[x->ref].off;
                t = f->slots[x->ref].type;
            } else continue;
            av_dvar dv;
            dv.name  = x->name;
            dv.type  = t;
            dv.dt    = x->dt;
            dv.fboff = off - 16;
            dv.param = (x->flags & VF_PARAM) != 0;
            dv.locs = 0;
            dv.nlocs = 0;
            *PUSH(m, vars, nvars, cvars) = dv;
        }
    }
    // optimized code: variables in registers (or spill slots) where they
    // are live, a location list for each name (its SSA values together)
    if (out->debug && g->ioff) {
        for (i32 v = 0; v < f->nvals; v++) {
            av_value *x = &f->vals[v];
            if (!(x->flags & (VF_NAMED | VF_DBG)) || x->kind != V_REG || !x->name.len) continue;
            if (x->type == AV_F80 || av_isagg_(x->type)) continue;
            i32 d = v < g->nvals0 ? g->dense[v] : -1;
            if (d < 0 || (g->reg[v] < 0 && !g->spill[v])) continue;
            i32 k = 0;
            for (; k < nvars; k++) if (vars[k].name.data == x->name.data && vars[k].nlocs >= 0 && vars[k].locs) break;
            if (k == nvars) {
                av_dvar dv = {0};
                dv.name = x->name;
                dv.type = x->type;
                dv.dt = x->dt;
                dv.locs = NEW(m, 1, av_dloc);
                *PUSH(m, vars, nvars, cvars) = dv;
            }
            av_dvar *dv = &vars[k];
            if (x->flags & VF_PARAM) dv->param = 1;
            i32 reg = g->reg[v] < 0 ? -1 : g->regs->a64 ? (g->reg[v] < 32 ? g->reg[v] : 64 + g->reg[v] - 32)
                    : g->reg[v] >= XMM0 ? 17 + g->reg[v] - XMM0 : av_dwreg_[g->reg[v]];
            for (i32 q = g->ro[d]; q < g->ro[d + 1]; q++) {
                i32 i0 = (g->rs[q] - 1) / 2, i1 = g->re[q] / 2;   // positions 2i+2: instruction i
                if (i0 < 0) i0 = 0;
                if (i1 > f->nins) i1 = f->nins;
                if (i1 <= i0) continue;
                iz lo = g->ioff[i0] - start, hi = g->ioff[i1] - start;
                if (hi <= lo) continue;
                av_dloc *nl = NEW(m, dv->nlocs + 1, av_dloc);
                if (dv->nlocs) av_cpy_(nl, dv->locs, (iz)dv->nlocs * (iz)sizeof(av_dloc));
                nl[dv->nlocs].lo = lo;
                nl[dv->nlocs].hi = hi;
                nl[dv->nlocs].reg = reg;
                nl[dv->nlocs].fboff = reg < 0 ? g->spill[v] - 16 : 0;
                dv->locs = nl;
                dv->nlocs++;
            }
        }
    }
    df->vars  = vars;
    df->nvars = nvars;
}

// ----------------------------------------------------------------------
// AArch64 target
// ----------------------------------------------------------------------
//
// AV_AARCH64: Linux, AAPCS64, ELF. Blocks, liveness, the allocator and the
// optimizer are shared with x86-64; this is the encoder, the calling
// convention, instruction selection and the frame. Register numbers in
// the code generator: x0-x30 are 0-30 (31 is sp or xzr, by instruction),
// v0-v31 are 32-63. x14-x17 are scratch (x14 for addresses), x18 holds
// the static chain, v29-v31 are float scratch; x30 is scratch too in a
// function with a frame record (it is saved there).

enum {
    R_AARCH64_ABS64 = 257, R_AARCH64_ABS32 = 258, R_AARCH64_ABS16 = 259,
    R_AARCH64_PREL64 = 260, R_AARCH64_PREL32 = 261, R_AARCH64_PREL16 = 262,
    R_AARCH64_LD_PREL_LO19 = 273, R_AARCH64_ADR_PREL_LO21 = 274,
    R_AARCH64_ADR_PREL_PG_HI21 = 275, R_AARCH64_ADR_PREL_PG_HI21_NC = 276,
    R_AARCH64_ADD_ABS_LO12_NC = 277, R_AARCH64_LDST8_ABS_LO12_NC = 278,
    R_AARCH64_TSTBR14 = 279, R_AARCH64_CONDBR19 = 280, R_AARCH64_JUMP26 = 282,
    R_AARCH64_CALL26 = 283, R_AARCH64_LDST16_ABS_LO12_NC = 284,
    R_AARCH64_LDST32_ABS_LO12_NC = 285, R_AARCH64_LDST64_ABS_LO12_NC = 286,
    R_AARCH64_LDST128_ABS_LO12_NC = 299, R_AARCH64_ADR_GOT_PAGE = 311,
    R_AARCH64_LD64_GOT_LO12_NC = 312, R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21 = 541,
    R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC = 542, R_AARCH64_TLSLE_ADD_TPREL_HI12 = 549,
    R_AARCH64_TLSLE_ADD_TPREL_LO12 = 550, R_AARCH64_TLSLE_ADD_TPREL_LO12_NC = 551,
    R_AARCH64_TLSDESC_ADR_PAGE21 = 562, R_AARCH64_TLSDESC_LD64_LO12 = 563,
    R_AARCH64_TLSDESC_ADD_LO12 = 564, R_AARCH64_TLSDESC_CALL = 569,
};

enum { A_FP = 29, A_LR = 30, A_SP = 31, A_ZR = 31, A_V0 = 32 };
enum { A_T0 = 16, A_T1 = 17, A_T2 = 15, A_AT = 14, A_CHAIN = 18, A_F0 = 63, A_F1 = 62, A_F2 = 61 };
enum {  // condition codes
    A_EQ, A_NE, A_HS, A_LO, A_MI, A_PL, A_VS, A_VC, A_HI, A_LS, A_GE, A_LT, A_GT, A_LE, A_AL,
};

// The relocation types of the target (ELF output, debug info, .eh_frame).
static u32 av_rabs64_(av_module *m) { return m->target == AV_AARCH64 ? R_AARCH64_ABS64 : R_X86_64_64; }
static u32 av_rabs32_(av_module *m) { return m->target == AV_AARCH64 ? R_AARCH64_ABS32 : R_X86_64_32; }

static u64  av_rd_(u8 const *p, i32 n);
static void av_wr_(u8 *p, u64 v, i32 n);
static void av_a4_(av_cg *g, u32 w) { av_putle_(g->m, g->a.b, w, 4); }
static iz   av_apc_(av_cg *g) { return g->a.b->len; }
static void av_arel_(av_cg *g, u32 type, i32 sym, i64 add)
{
    av_addrel_(g->m, g->a.sec, g->a.b->len, type, sym, add);
}

// Encodings. sf: 64-bit operation. Registers are numbers 0-31 here.
#define AR(r) ((u32)(r) & 31)
static void av_aaddi_(av_cg *g, b32 sf, b32 sub, b32 s, i32 d, i32 n, u32 imm12, b32 lsl12)
{
    av_a4_(g, 0x11000000u | (u32)sf << 31 | (u32)sub << 30 | (u32)s << 29 | (u32)lsl12 << 22
              | (imm12 & 0xfff) << 10 | AR(n) << 5 | AR(d));
}
// add/sub/adds/subs, shifted register (shift: 0 lsl, 1 lsr, 2 asr)
static void av_aaddr_(av_cg *g, b32 sf, b32 sub, b32 s, i32 d, i32 n, i32 mreg, u32 shift, u32 amt)
{
    av_a4_(g, 0x0b000000u | (u32)sf << 31 | (u32)sub << 30 | (u32)s << 29 | shift << 22
              | AR(mreg) << 16 | (amt & 63) << 10 | AR(n) << 5 | AR(d));
}
// add/sub, extended register: n (and d) may be sp; option 3 is uxtx, 2 uxtw, 6 sxtw
static void av_aaddx_(av_cg *g, b32 sub, b32 s, i32 d, i32 n, i32 mreg, u32 option, u32 amt)
{
    av_a4_(g, 0x8b200000u | (u32)sub << 30 | (u32)s << 29 | AR(mreg) << 16 | option << 13
              | amt << 10 | AR(n) << 5 | AR(d));
}
// logical, shifted register: opc 0 and, 1 orr, 2 eor, 3 ands; inv: bic, orn, eon, bics
static void av_alogr_(av_cg *g, b32 sf, u32 opc, b32 inv, i32 d, i32 n, i32 mreg, u32 shift, u32 amt)
{
    av_a4_(g, 0x0a000000u | (u32)sf << 31 | opc << 29 | shift << 22 | (u32)inv << 21
              | AR(mreg) << 16 | (amt & 63) << 10 | AR(n) << 5 | AR(d));
}
static void av_amov_(av_cg *g, i32 d, i32 n)   // mov xd, xn (not sp)
{
    if (d != n) av_alogr_(g, 1, 1, 0, d, A_ZR, n, 0, 0);
}
static void av_amovsp_(av_cg *g, i32 d, i32 n)   // mov to or from sp
{
    av_aaddi_(g, 1, 0, 0, d, n, 0, 0);
}
// bitfield: opc 0 sbfm, 1 bfm, 2 ubfm
static void av_abfm_(av_cg *g, b32 sf, u32 opc, i32 d, i32 n, u32 immr, u32 imms)
{
    av_a4_(g, 0x13000000u | (u32)sf << 31 | opc << 29 | (u32)sf << 22 | immr << 16 | imms << 10
              | AR(n) << 5 | AR(d));
}
static void av_alsli_(av_cg *g, b32 sf, i32 d, i32 n, u32 sh)
{
    u32 w = sf ? 64 : 32;
    sh &= w - 1;
    av_abfm_(g, sf, 2, d, n, (w - sh) & (w - 1), w - 1 - sh);
}
static void av_alsri_(av_cg *g, b32 sf, b32 arith, i32 d, i32 n, u32 sh)
{
    u32 w = sf ? 64 : 32;
    av_abfm_(g, sf, arith ? 0 : 2, d, n, sh & (w - 1), w - 1);
}
// two sources: 2 udiv, 3 sdiv, 8 lslv, 9 lsrv, 10 asrv
static void av_adp2_(av_cg *g, b32 sf, u32 op, i32 d, i32 n, i32 mreg)
{
    av_a4_(g, 0x1ac00000u | (u32)sf << 31 | AR(mreg) << 16 | op << 10 | AR(n) << 5 | AR(d));
}
// one source: 0 rbit, 1 rev16, 2 rev (32) / rev32, 3 rev (64), 4 clz
static void av_adp1_(av_cg *g, b32 sf, u32 op, i32 d, i32 n)
{
    av_a4_(g, 0x5ac00000u | (u32)sf << 31 | op << 10 | AR(n) << 5 | AR(d));
}
// d = a + n*m (msub: a - n*m)
static void av_amadd_(av_cg *g, b32 sf, b32 msub, i32 d, i32 n, i32 mreg, i32 a)
{
    av_a4_(g, 0x1b000000u | (u32)sf << 31 | AR(mreg) << 16 | (u32)msub << 15 | AR(a) << 10
              | AR(n) << 5 | AR(d));
}
// 64-bit results of 32-bit operands (smull, umull) and high halves (smulh, umulh)
static void av_amull_(av_cg *g, b32 uns, i32 d, i32 n, i32 mreg)
{
    av_a4_(g, 0x9b200000u | (u32)uns << 23 | AR(mreg) << 16 | 31u << 10 | AR(n) << 5 | AR(d));
}
static void av_amulh_(av_cg *g, b32 uns, i32 d, i32 n, i32 mreg)
{
    av_a4_(g, 0x9b407c00u | (u32)uns << 23 | AR(mreg) << 16 | AR(n) << 5 | AR(d));
}
// conditional select: op 0 csel, 1 csinc, 2 csinv, 3 csneg
static void av_acsel_(av_cg *g, b32 sf, u32 op, i32 d, i32 n, i32 mreg, i32 cc)
{
    av_a4_(g, 0x1a800000u | (u32)sf << 31 | (op >> 1) << 30 | AR(mreg) << 16 | (u32)cc << 12
              | (op & 1) << 10 | AR(n) << 5 | AR(d));
}
static void av_acset_(av_cg *g, i32 d, i32 cc)
{
    av_acsel_(g, 0, 1, d, A_ZR, A_ZR, cc ^ 1);
}
// movz (opc 2), movn (0), movk (3), on 16 bits at hw*16
static void av_amovw_(av_cg *g, b32 sf, u32 opc, i32 d, u32 imm16, u32 hw)
{
    av_a4_(g, 0x12800000u | (u32)sf << 31 | opc << 29 | hw << 21 | (imm16 & 0xffff) << 5 | AR(d));
}

// The bitmask immediate encoding of v (N:immr:imms), if it has one.
static b32 av_abitmask_(u64 v, b32 sf, u32 *enc)
{
    if (!sf) {
        v &= 0xffffffffu;
        v |= v << 32;
    }
    if (v == 0 || v == ~(u64)0) return 0;
    u32 e = 64;
    while (e > 2) {
        u32 h = e / 2;
        u64 mk = ((u64)1 << h) - 1;
        if (((v >> h) & mk) != (v & mk)) break;
        e = h;
    }
    u64 em = e == 64 ? ~(u64)0 : ((u64)1 << e) - 1;
    u64 x = v & em;
    u32 ones = 0;
    for (u64 y = x; y; y &= y - 1) ones++;
    u64 run = ((u64)1 << ones) - 1;   // ones < e
    for (u32 r = 0; r < e; r++) {
        u64 y = r ? ((x >> r) | (x << (e - r))) & em : x;
        if (y != run) continue;
        u32 immr = (e - r) % e;
        u32 imms = (u32)((~(u64)(e - 1) << 1) & 0x3f) | (ones - 1);
        *enc = (u32)(e == 64) << 12 | immr << 6 | imms;
        return 1;
    }
    return 0;
}

// logical immediate: opc 0 and, 1 orr, 2 eor, 3 ands
static void av_alogi_(av_cg *g, b32 sf, u32 opc, i32 d, i32 n, u32 enc)
{
    av_a4_(g, 0x12000000u | (u32)sf << 31 | opc << 29 | (enc >> 12) << 22 | ((enc >> 6) & 63) << 16
              | (enc & 63) << 10 | AR(n) << 5 | AR(d));
}

// Load a constant.
static void av_amovi_(av_cg *g, i32 d, u64 v, b32 sf)
{
    if (!sf) v &= 0xffffffffu;
    i32 n = sf ? 4 : 2, z = 0, o = 0;
    for (i32 k = 0; k < n; k++) {
        u32 c = (u32)(v >> 16*k) & 0xffff;
        z += c == 0;
        o += c == 0xffff;
    }
    u32 enc;
    if (n - (z > o ? z : o) > 1 && av_abitmask_(v, sf, &enc)) {
        av_alogi_(g, sf, 1, d, A_ZR, enc);
        return;
    }
    b32 inv = o > z;
    b32 first = 1;
    for (i32 k = 0; k < n; k++) {
        u32 c = (u32)(v >> 16*k) & 0xffff;
        if (c == (inv ? 0xffffu : 0)) continue;
        if (first) av_amovw_(g, sf, inv ? 0 : 2, d, inv ? ~c & 0xffff : c, (u32)k);
        else av_amovw_(g, sf, 3, d, c, (u32)k);
        first = 0;
    }
    if (first) av_amovw_(g, sf, inv ? 0 : 2, d, 0, 0);
}

static void av_amovi_(av_cg *g, i32 d, u64 v, b32 sf);

// d = n + k for any k (d and n may be sp): a large constant goes in d's
// register, or in x16 when d is sp, or when d is n in x16 (or x17) saved
// on the stack around it
static void av_aaddk_(av_cg *g, b32 sf, i32 d, i32 n, i64 k)
{
    u64 u = k < 0 ? (u64)0 - (u64)k : (u64)k;
    b32 sub = k < 0;
    if (u < 4096) {
        if (u || d != n) av_aaddi_(g, sf, sub, 0, d, n, (u32)u, 0);
        return;
    }
    if (u < ((u64)1 << 24)) {
        av_aaddi_(g, sf, sub, 0, d, n, (u32)(u >> 12), 1);
        if (u & 0xfff) av_aaddi_(g, sf, sub, 0, d, d, (u32)u & 0xfff, 0);
        return;
    }
    if (d != n && d != A_SP) {
        av_amovi_(g, d, (u64)k, sf);
        av_aaddx_(g, 0, 0, d, n, d, 3, 0);
    } else if (d == A_SP) {
        i32 t = n == A_T0 ? A_T1 : A_T0;
        av_amovi_(g, t, (u64)k, 1);
        av_aaddx_(g, 0, 0, d, n, t, 3, 0);
    } else {
        i32 t = d == A_T0 ? A_T1 : A_T0;
        av_a4_(g, 0xf81f0fe0u | AR(t));          // str t, [sp, #-16]!
        av_amovi_(g, t, (u64)k, 1);
        av_aaddx_(g, 0, 0, d, n, t, 3, 0);
        av_a4_(g, 0xf84107e0u | AR(t));          // ldr t, [sp], #16
    }
}

// Loads and stores. op: 0 store, 1 load (zero-extending; floats), 2 load
// sign-extending to 64 bits, 3 sign-extending to 32 bits. rt is a register
// number (v registers from 32), size 1, 2, 4, 8 or 16.
static u32 av_aldstop_(i32 op, i32 size, i32 rt, u32 *szf)
{
    b32 v = rt >= 32;
    u32 opc = (u32)op;
    u32 s = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : size == 8 ? 3 : 0;
    if (size == 16) opc = op ? 3 : 2;
    *szf = s;
    return (u32)v << 26 | opc << 22;
}

static void av_amem_(av_cg *g, i32 op, i32 size, i32 rt, i32 rn, i64 off)
{
    u32 s, bits = av_aldstop_(op, size, rt, &s);
    if (off >= 0 && off % size == 0 && off / size < 4096) {
        av_a4_(g, 0x39000000u | s << 30 | bits | (u32)(off / size) << 10 | AR(rn) << 5 | AR(rt));
        return;
    }
    if (off >= -256 && off < 256) {
        av_a4_(g, 0x38000000u | s << 30 | bits | ((u32)off & 0x1ff) << 12 | AR(rn) << 5 | AR(rt));
        return;
    }
    // the address in x14 (x14 as the base: moved in place)
    av_aaddk_(g, 1, A_AT, rn, off);
    av_a4_(g, 0x39000000u | s << 30 | bits | AR(A_AT) << 5 | AR(rt));
}

// [rn + rm << sh] where sh is 0 or log2(size); ext: 3 lsl (x), 2 uxtw, 6 sxtw
static void av_amemx_(av_cg *g, i32 op, i32 size, i32 rt, i32 rn, i32 rm, u32 ext, b32 shifted)
{
    u32 s, bits = av_aldstop_(op, size, rt, &s);
    av_a4_(g, 0x38200800u | s << 30 | bits | AR(rm) << 16 | ext << 13 | (u32)shifted << 12
              | AR(rn) << 5 | AR(rt));
}

// Floating point; dbl picks double.
static void av_afmov_(av_cg *g, b32 dbl, i32 d, i32 n)   // between v registers
{
    if (d != n) av_a4_(g, 0x1e204000u | (u32)dbl << 22 | AR(n) << 5 | AR(d));
}
static void av_afmovtog_(av_cg *g, b32 dbl, i32 d, i32 vn)   // to a general register
{
    av_a4_(g, (dbl ? 0x9e660000u : 0x1e260000u) | AR(vn) << 5 | AR(d));
}
static void av_afmovfromg_(av_cg *g, b32 dbl, i32 vd, i32 n)   // from one (31: zero)
{
    av_a4_(g, (dbl ? 0x9e670000u : 0x1e270000u) | AR(n) << 5 | AR(vd));
}
// two sources: 0 fmul, 1 fdiv, 2 fadd, 3 fsub, 6 fmaxnm, 7 fminnm
static void av_afp2_(av_cg *g, b32 dbl, u32 op, i32 d, i32 n, i32 mreg)
{
    av_a4_(g, 0x1e200800u | (u32)dbl << 22 | AR(mreg) << 16 | op << 12 | AR(n) << 5 | AR(d));
}
// one source: 1 fabs, 2 fneg, 3 fsqrt, 9 frintp, 10 frintm, 11 frintz, 12 frinta, 14 frintx
static void av_afp1_(av_cg *g, b32 dbl, u32 op, i32 d, i32 n)
{
    av_a4_(g, 0x1e204000u | (u32)dbl << 22 | op << 15 | AR(n) << 5 | AR(d));
}
static void av_afcmp_(av_cg *g, b32 dbl, i32 n, i32 mreg)
{
    av_a4_(g, 0x1e202000u | (u32)dbl << 22 | AR(mreg) << 16 | AR(n) << 5);
}

// ----------------------------------------------------------------------
// AArch64 calling convention (AAPCS64)
// ----------------------------------------------------------------------

// How a type is passed: in n general registers (the dwords), in n float
// registers (a homogeneous aggregate of n elements of esize bytes, or a
// float), by reference (a copy's address: larger than 16 bytes), or not
// at all (empty).
enum { AC_INT, AC_FLT, AC_REF, AC_NONE };
typedef struct { u8 kind; i32 n; i32 esize; b32 al16; } av_acls;

// The base element of a homogeneous float aggregate: its size, or 0 if t
// is not one; *n counts the elements.
static i32 av_ahfa_(av_module *m, av_type t, i64 off, i32 base, i32 *n, i64 *end)
{
    av_tinfo *ti = av_ti_(m, t);
    if (!av_isagg_(t)) {
        if (!av_isflt_(t)) return -1;
        i32 sz = (i32)ti->size;
        if ((base && base != sz) || off % sz) return -1;
        if (off + sz > *end) *end = off + sz;
        (*n)++;
        return sz;
    }
    if (ti->vec) {   // a short vector is one element
        i32 sz = (i32)ti->size;
        if ((sz != 8 && sz != 16) || (base && base != sz) || off % sz) return -1;
        if (off + sz > *end) *end = off + sz;
        (*n)++;
        return sz;
    }
    switch (ti->kind) {
    case TK_STRUCT:
        for (i32 i = 0; i < ti->nfields; i++) {
            base = av_ahfa_(m, ti->ftype[i], off + ti->foff[i], base, n, end);
            if (base < 0) return -1;
        }
        return base;
    case TK_UNION: {   // the members must agree; the widest counts
        i32 best = 0;
        for (i32 i = 0; i < ti->nfields; i++) {
            i32 k = 0;
            i64 e = off;
            base = av_ahfa_(m, ti->ftype[i], off, base, &k, &e);
            if (base < 0) return -1;
            if (e > *end) *end = e;
            if (k > best) best = k;
        }
        *n += best;
        return base;
    }
    case TK_ARRAY: {
        i64 es = av_ti_(m, ti->elem)->size;
        for (i64 i = 0; i < ti->count; i++) {
            base = av_ahfa_(m, ti->elem, off + i*es, base, n, end);
            if (base < 0) return -1;
        }
        return base;
    }
    default:
        return -1;
    }
}

static av_acls av_aclassify_(av_module *m, av_type t)
{
    av_acls c = {AC_INT, 1, 8, 0};
    if (av_isflt_(t)) {
        c.kind = AC_FLT;
        c.esize = (i32)av_ti_(m, t)->size;
        return c;
    }
    if (!av_isagg_(t)) return c;
    av_tinfo *ti = av_ti_(m, t);
    if (ti->size == 0) {
        c.kind = AC_NONE;
        c.n = 0;
        return c;
    }
    i32 n = 0;
    i64 end = 0;
    i32 base = av_ahfa_(m, t, 0, 0, &n, &end);
    if (base > 0 && n >= 1 && n <= 4 && (i64)n * base == ti->size && end == ti->size) {
        c.kind = AC_FLT;
        c.n = n;
        c.esize = base;
        return c;
    }
    if (ti->size > 16) {
        c.kind = AC_REF;
        return c;
    }
    c.n = (i32)((ti->size + 7) / 8);
    c.al16 = ti->align >= 16;
    return c;
}

// Where one argument goes: registers (reg[0..n)) or the stack at stk.
typedef struct { i8 reg[4]; i32 n; i64 stk; b32 mem; b32 ref; av_acls c; } av_aarg;
typedef struct { i32 ngr, nfr; i64 stk; } av_anext;

static av_aarg av_aplace_(av_module *m, av_type t, av_anext *nx)
{
    av_aarg a;
    av_zero_(&a, (iz)sizeof(a));
    a.c = av_aclassify_(m, t);
    for (i32 k = 0; k < 4; k++) a.reg[k] = -1;
    i64 size = av_ti_(m, t)->size, al = 8;
    switch (a.c.kind) {
    case AC_NONE:
        a.mem = 1;
        a.stk = nx->stk;
        return a;
    case AC_FLT:
        if (nx->nfr + a.c.n <= 8) {
            for (i32 k = 0; k < a.c.n; k++) a.reg[k] = (i8)(A_V0 + nx->nfr++);
            a.n = a.c.n;
            return a;
        }
        nx->nfr = 8;
        if (av_isagg_(t) && av_ti_(m, t)->align >= 16) al = 16;
        break;
    case AC_REF:
        a.ref = 1;
        size = 8;
        // fallthrough
    case AC_INT: {
        i32 n = a.ref ? 1 : a.c.n;
        if (a.c.al16 && !a.ref) nx->ngr = (nx->ngr + 1) & ~1;
        if (nx->ngr + n <= 8) {
            for (i32 k = 0; k < n; k++) a.reg[k] = (i8)nx->ngr++;
            a.n = n;
            return a;
        }
        nx->ngr = 8;
        if (a.c.al16 && !a.ref) al = 16;
    } break;
    }
    nx->stk = (nx->stk + al - 1) & -al;
    a.mem = 1;
    a.stk = nx->stk;
    nx->stk += (size + 7) & -8;
    return a;
}

// ----------------------------------------------------------------------
// AArch64 code generation
// ----------------------------------------------------------------------

typedef struct av_acg av_acg;
struct av_acg {
    av_aarg *pa;      // where each parameter arrives
    b32 dynsp;        // sp moves at run time (alloca): the frame through x29
    i32 grsa;         // varargs: the general register save area (64 bytes) at x29+grsa
    i32 vrsa;         // and the vector one (128 bytes)
    av_anext named;   // what the named parameters take
    i32 cbz;          // a compare with zero fused into the branch: its value
    b32 cbzne;        // and whether the branch is taken on nonzero
    av_ins *mul;      // a multiply fused into the add or subtract after it
};

static b32 av_ais64_(av_type t) { return av_is64_(t) || av_isagg_(t); }

// A place in the frame, as an offset from x29 (the frame record; the
// CFA is x29 + 16): its base register and displacement.
static i32 av_afb_(av_cg *g, i64 off, i64 *disp)
{
    i64 d = off + g->frame + g->spdelta;
    // sp while its offset is short (any access size), else x29 if that
    // one is (a large frame), else whichever, computed
    if (g->A->dynsp || (d >= 4096 && off >= -256 && off < 256 && !g->dfn->leaf)) {
        *disp = off;
        return A_FP;
    }
    *disp = d;
    return A_SP;
}

static void av_afmem_(av_cg *g, i32 op, i32 size, i32 rt, i64 off)
{
    i64 d;
    i32 b = av_afb_(g, off, &d);
    av_amem_(g, op, size, rt, b, d);
}

// r = the frame address x29 + off
static void av_aframeaddr_(av_cg *g, i32 r, i64 off)
{
    i64 d;
    i32 b = av_afb_(g, off, &d);
    av_aaddk_(g, 1, r, b, d);
}

static i64 av_aslotoff_(av_cg *g, i32 v)
{
    av_value *x = &g->f->vals[v];
    return g->f->slots[x->ref].off + x->imm;
}

// Whether code reaches symbol s directly (adrp): defined here, not weak,
// and for position-independent code not global.
static b32 av_anear_(av_cg *g, i32 s)
{
    av_symbol *y = &g->m->syms[s];
    if (!av_symdefined_(g->m, s) || (y->flags & AV_WEAK)) return 0;
    return !g->m->pic || (y->flags & AV_STATIC);
}

// r = the address of symbol s plus add
static void av_asymaddr_(av_cg *g, i32 r, i32 s, i64 add)
{
    av_module *m = g->m;
    i32 os = g->out->symmap[s];
    if (m->syms[s].flags & AV_TLS) {
        if (av_symdefined_(m, s) && !m->pic) {   // local exec: tp + offset
            av_a4_(g, 0xd53bd040u | AR(r));                 // mrs r, tpidr_el0
            av_arel_(g, R_AARCH64_TLSLE_ADD_TPREL_HI12, os, add);
            av_aaddi_(g, 1, 0, 0, r, r, 0, 1);
            av_arel_(g, R_AARCH64_TLSLE_ADD_TPREL_LO12_NC, os, add);
            av_aaddi_(g, 1, 0, 0, r, r, 0, 0);
            return;
        }
        // initial exec: the offset from a GOT slot (x30 is free: a TLS
        // reference keeps the frame record)
        av_arel_(g, R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21, os, 0);
        av_a4_(g, 0x90000000u | AR(r));                     // adrp
        av_arel_(g, R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC, os, 0);
        av_a4_(g, 0xf9400000u | AR(r) << 5 | AR(r));        // ldr r, [r]
        av_a4_(g, 0xd53bd040u | AR(A_LR));                  // mrs x30, tpidr_el0
        av_aaddr_(g, 1, 0, 0, r, r, A_LR, 0, 0);
        av_aaddk_(g, 1, r, r, add);
        return;
    }
    if (av_anear_(g, s) && add >= INT32_MIN && add <= INT32_MAX) {
        av_arel_(g, R_AARCH64_ADR_PREL_PG_HI21, os, add);
        av_a4_(g, 0x90000000u | AR(r));
        av_arel_(g, R_AARCH64_ADD_ABS_LO12_NC, os, add);
        av_aaddi_(g, 1, 0, 0, r, r, 0, 0);
        return;
    }
    if (av_anear_(g, s)) {
        av_arel_(g, R_AARCH64_ADR_PREL_PG_HI21, os, 0);
        av_a4_(g, 0x90000000u | AR(r));
        av_arel_(g, R_AARCH64_ADD_ABS_LO12_NC, os, 0);
        av_aaddi_(g, 1, 0, 0, r, r, 0, 0);
    } else {
        av_arel_(g, R_AARCH64_ADR_GOT_PAGE, os, 0);
        av_a4_(g, 0x90000000u | AR(r));
        av_arel_(g, R_AARCH64_LD64_GOT_LO12_NC, os, 0);
        av_a4_(g, 0xf9400000u | AR(r) << 5 | AR(r));
    }
    av_aaddk_(g, 1, r, r, add);
}

// Load integer (pointer, address) value v into general register r.
static void av_aldi_(av_cg *g, i32 r, i32 v)
{
    av_value *x = &g->f->vals[v];
    b32 sf = av_ais64_(x->type);
    switch (x->kind) {
    case V_REG: {
        i32 q = g->reg[v];
        if (q >= 32) av_afmovtog_(g, x->type != AV_F32, r, q);
        else if (q >= 0) av_amov_(g, r, q);
        else if (g->spill[v]) av_afmem_(g, 1, sf ? 8 : 4, r, g->spill[v]);
    } break;
    case V_INT: case V_FLT:
        av_amovi_(g, r, (u64)x->imm, sf);
        break;
    case V_SYM:
        av_asymaddr_(g, r, x->ref, x->imm);
        break;
    case V_SLOT:
        av_aframeaddr_(g, r, av_aslotoff_(g, v));
        break;
    }
}

// The general register holding v: its own, xzr for zero, or scratch
// loaded. The zero register reads as zero only where 31 is not sp.
static i32 av_asrc_(av_cg *g, i32 v, i32 scratch)
{
    av_value *x = &g->f->vals[v];
    if (x->kind == V_REG && g->reg[v] >= 0 && g->reg[v] < 32) return g->reg[v];
    if ((x->kind == V_INT || x->kind == V_FLT) && !x->imm) return A_ZR;
    av_aldi_(g, scratch, v);
    return scratch;
}
static i32 av_areg_(av_cg *g, i32 v, i32 scratch)   // never xzr
{
    av_value *x = &g->f->vals[v];
    if (x->kind == V_REG && g->reg[v] >= 0 && g->reg[v] < 32) return g->reg[v];
    av_aldi_(g, scratch, v);
    return scratch;
}

static void av_asti_(av_cg *g, i32 v, i32 r)
{
    if (!v || g->f->vals[v].kind != V_REG) return;
    i32 q = g->reg[v];
    if (q >= 32) av_afmovfromg_(g, g->f->vals[v].type != AV_F32, q, r);
    else if (q >= 0) av_amov_(g, q, r);
    else if (g->spill[v]) av_afmem_(g, 0, 8, r, g->spill[v]);
}

// Load float value v into v register vr.
static void av_aldf_(av_cg *g, i32 vr, i32 v)
{
    av_value *x = &g->f->vals[v];
    b32 dbl = x->type != AV_F32;
    if (x->kind == V_REG) {
        i32 q = g->reg[v];
        if (q >= 32) av_afmov_(g, dbl, vr, q);
        else if (q >= 0) av_afmovfromg_(g, dbl, vr, q);
        else if (g->spill[v]) av_afmem_(g, 1, dbl ? 8 : 4, vr, g->spill[v]);
    } else if ((x->kind == V_FLT || x->kind == V_INT) && !x->imm) {
        av_afmovfromg_(g, dbl, vr, A_ZR);
    } else {
        av_aldi_(g, A_T0, v);
        av_afmovfromg_(g, dbl, vr, A_T0);
    }
}

static i32 av_afsrc_(av_cg *g, i32 v, i32 scratch)
{
    av_value *x = &g->f->vals[v];
    if (x->kind == V_REG && g->reg[v] >= 32) return g->reg[v];
    av_aldf_(g, scratch, v);
    return scratch;
}

static void av_astf_(av_cg *g, i32 v, i32 vr)
{
    if (!v || g->f->vals[v].kind != V_REG) return;
    b32 dbl = g->f->vals[v].type != AV_F32;
    i32 q = g->reg[v];
    if (q >= 32) av_afmov_(g, dbl, q, vr);
    else if (q >= 0) av_afmovtog_(g, dbl, q, vr);
    else if (g->spill[v]) av_afmem_(g, 0, dbl ? 8 : 4, vr, g->spill[v]);
}

// The register to compute a result in: dst's own, else the scratch.
static i32 av_adreg_(av_cg *g, i32 dst, i32 scratch)
{
    if (!dst || g->f->vals[dst].kind != V_REG) return scratch;
    i32 r = g->reg[dst];
    if (r < 0 || (r >= 32) != (scratch >= 32)) return scratch;
    return r;
}

// Bring an integer result in r to its canonical form: small types
// promoted to 32 bits, zero above, as on x86-64 (an i32's upper half may
// hold anything: 32-bit instructions read none of it).
static void av_acanon_(av_cg *g, i32 r, av_type t)
{
    switch (t) {
    case AV_I8:  av_abfm_(g, 0, 0, r, r, 0, 7); break;     // sxtb w
    case AV_U8:  av_abfm_(g, 0, 2, r, r, 0, 7); break;     // uxtb w
    case AV_I16: av_abfm_(g, 0, 0, r, r, 0, 15); break;    // sxth w
    case AV_U16: av_abfm_(g, 0, 2, r, r, 0, 15); break;    // uxth w
    default: break;
    }
}


// The memory operand for the address in value v plus extra: a base
// register and a displacement (x14 holds what needs computing).
static i32 av_avaddr_(av_cg *g, i32 v, i64 extra, i64 *disp)
{
    av_value *x = &g->f->vals[v];
    if (x->kind == V_SLOT) return av_afb_(g, av_aslotoff_(g, v) + extra, disp);
    if (x->kind == V_REG && g->reg[v] >= 0 && g->reg[v] < 32) {
        *disp = extra;
        return g->reg[v];
    }
    av_aldi_(g, A_AT, v);
    *disp = extra;
    return A_AT;
}

// Copy size bytes from [sb + so] to [db + dd]: x16 and x17 carry the
// data; sb is not x14 and db not x15 (those hold far addresses).
static b32 av_anear_off_(i64 off, i64 size)
{
    return (off >= -256 && off + size <= 256) || (off >= 0 && off % 8 == 0 && off + size <= 4096);
}

static void av_amemcpy_(av_cg *g, i32 db, i64 dd, i32 sb, i64 so, i64 size)
{
    if (size <= 0) return;
    if (size > 128 || !av_anear_off_(so, size)) {
        av_aaddk_(g, 1, A_T2, sb, so);
        sb = A_T2;
        so = 0;
    }
    if (size > 128 || !av_anear_off_(dd, size)) {
        av_aaddk_(g, 1, A_AT, db, dd);
        db = A_AT;
        dd = 0;
    }
    if (size > 128) {   // a loop: x14 = dst, x15 = src, x17 = count
        av_amovi_(g, A_T1, (u64)(size / 8), 1);
        iz top = av_apc_(g);
        av_a4_(g, 0xf8408400u | AR(A_T2) << 5 | AR(A_T0));   // ldr x16, [x15], #8
        av_a4_(g, 0xf8008400u | AR(A_AT) << 5 | AR(A_T0));   // str x16, [x14], #8
        av_aaddi_(g, 1, 1, 1, A_T1, A_T1, 1, 0);              // subs x17, x17, #1
        av_a4_(g, 0x54000000u | ((u32)((top - av_apc_(g)) / 4) & 0x7ffff) << 5 | A_NE);
        size &= 7;
    }
    i64 k = 0;
    for (i32 sz = 8; sz; sz >>= 1) {
        for (; k + sz <= size; k += sz) {
            av_amem_(g, 1, sz, A_T0, sb, so + k);
            av_amem_(g, 0, sz, A_T0, db, dd + k);
        }
    }
}

// Branches go out with a zero offset and are patched when the blocks
// are placed (av_cgfix with base 0); jump table entries have a base.
static void av_abr_(av_cg *g, u32 insn, i32 blk)
{
    av_fixto_(g, av_apc_(g), blk, 0);
    av_a4_(g, insn);
}
static void av_ajump_(av_cg *g, i32 blk)
{
    if (g->blk[g->cur].next == blk && blk != g->nblk) return;
    if (blk == g->nblk && g->blk[g->cur].next < 0) return;   // the epilogue follows
    av_abr_(g, 0x14000000u, blk);
}
static void av_abcc_(av_cg *g, i32 cc, i32 blk) { av_abr_(g, 0x54000000u | (u32)cc, blk); }

// Patch the branch at `at` to go to `to`; 0 if out of range.
static b32 av_apatch_(av_cg *g, iz at, iz to)
{
    u8 *p = g->a.b->data + at;
    u32 w = (u32)av_rd_(p, 4);
    i64 d = (i64)(to - at) / 4;
    if ((w & 0x7c000000u) == 0x14000000u) {   // b, bl
        if (d < -(1 << 25) || d >= (1 << 25)) return 0;
        w = (w & 0xfc000000u) | ((u32)d & 0x3ffffffu);
    } else if ((w & 0x7e000000u) == 0x36000000u) {   // tbz, tbnz
        if (d < -(1 << 13) || d >= (1 << 13)) return 0;
        w = (w & 0xfff8001fu) | ((u32)d & 0x3fffu) << 5;
    } else {   // b.cond, cbz, cbnz
        if (d < -(1 << 18) || d >= (1 << 18)) return 0;
        w = (w & 0xff00001fu) | ((u32)d & 0x7ffffu) << 5;
    }
    av_wr_(p, w, 4);
    return 1;
}

// The condition code for comparison op (or the overflow checks).
static i32 av_acc_(i32 op, b32 flt)
{
    static const i8 icc[] = {A_EQ, A_NE, A_LT, A_LE, A_GT, A_GE, A_LO, A_LS, A_HI, A_HS,
                             A_VC, A_VS, A_VS, A_HS, A_VS, A_NE, A_NE};
    static const i8 fcc[] = {A_EQ, A_NE, A_MI, A_LS, A_GT, A_GE, A_LO, A_LS, A_HI, A_HS,
                             A_VC, A_VS};
    return flt && op <= AV_UNO ? fcc[op] : icc[op];
}

// Compare for O_CMP and set the flags; returns the condition that holds
// when the comparison is true.
static i32 av_agencmp_(av_cg *g, av_ins *in)
{
    av_fn *f = g->f;
    av_type t = f->vals[in->a].type;
    if (av_isflt_(t)) {
        b32 dbl = t == AV_F64;
        i32 ra = av_afsrc_(g, in->a, A_F0);
        av_value *yb = &f->vals[in->b];
        if (yb->kind == V_FLT && !yb->imm) {
            av_a4_(g, 0x1e202008u | (u32)dbl << 22 | AR(ra) << 5);   // fcmp, #0.0
        } else {
            i32 rb = av_afsrc_(g, in->b, A_F1);
            av_afcmp_(g, dbl, ra, rb);
        }
        return av_acc_(in->sub, 1);
    }
    b32 sf = av_ais64_(t) || av_ais64_(f->vals[in->b].type);
    i32 ra = av_asrc_(g, in->a, A_T0);
    av_value *yb = &f->vals[in->b];
    if (in->sub == CO_MULO || in->sub == CO_UMULO) {
        i32 rb = av_asrc_(g, in->b, A_T1);
        if (in->sub == CO_UMULO) {
            if (sf) {
                av_amulh_(g, 1, A_T0, ra, rb);
                av_aaddr_(g, 1, 1, 1, A_ZR, A_T0, A_ZR, 0, 0);     // cmp x16, #0 (xzr)
            } else {
                av_amull_(g, 1, A_T0, ra, rb);
                av_aaddr_(g, 1, 1, 1, A_ZR, A_ZR, A_T0, 1, 32);    // cmp xzr, x16, lsr 32
            }
        } else if (sf) {
            av_amadd_(g, 1, 0, A_T2, ra, rb, A_ZR);
            av_amulh_(g, 0, A_T0, ra, rb);
            av_aaddr_(g, 1, 1, 1, A_ZR, A_T0, A_T2, 2, 63);        // cmp hi, lo, asr 63
        } else {
            av_amull_(g, 0, A_T0, ra, rb);
            av_aaddx_(g, 1, 1, A_ZR, A_T0, A_T0, 6, 0);           // cmp x16, w16, sxtw
        }
        return A_NE;
    }
    b32 sub = in->sub != CO_ADDO && in->sub != CO_UADDO;
    if (yb->kind == V_INT && ra != A_ZR) {
        i64 k = sf ? yb->imm : (i64)(i32)yb->imm;
        b32 neg = k < 0 && k > -4096 && in->sub <= AV_UNO;   // cmn for small negatives (not for flags of overflow)
        if ((k >= 0 && k < 4096) || neg) {
            u32 u = (u32)(neg ? -k : k);
            av_aaddi_(g, sf, neg ? !sub : sub, 1, A_ZR, ra, u, 0);
            return av_acc_(in->sub, 0);
        }
    }
    i32 rb = av_asrc_(g, in->b, A_T1);
    av_aaddr_(g, sf, sub, 1, A_ZR, ra, rb, 0, 0);
    return av_acc_(in->sub, 0);
}

// x / d and x % d for a constant d by multiplying (as av_gendivk_): the
// dividend as 64 bits in x15, the result in x16. False when d is one the
// division instruction is left for.
static b32 av_agendivk_(av_cg *g, av_ins *in)
{
    av_type t = in->type;
    i64 d = g->f->vals[in->b].imm;
    b32 sign = in->sub == B_DIV || in->sub == B_REM, rem = in->sub == B_REM || in->sub == B_UREM;
    b32 w64 = av_ais64_(t);
    if (t == AV_I128 || d == 0 || d == 1 || d == -1 || (sign && d == INT64_MIN)) return 0;
    if (!w64 && sign && (d > 0x7fffffff || d < -0x7fffffff)) return 0;
    u64 ud = sign ? (u64)(d < 0 ? -d : d) : w64 ? (u64)d : (u64)(u32)d;
    if (!w64 && !sign && ud < 2) return 0;
    i32 x = av_asrc_(g, in->a, A_T2);   // its register, or x15 extended from 32 bits
    if (!w64) {   // (an i32's upper half may hold anything)
        if (sign) av_abfm_(g, 1, 0, A_T2, x, 0, 31);   // sxtw
        else av_alogr_(g, 0, 1, 0, A_T2, A_ZR, x, 0, 0);   // mov w
        x = A_T2;
    }
    i32 k = 0;
    while (k < 64 && ((u64)1 << k) < ud) k++;
    b32 pow2 = ((u64)1 << k) == ud;
    u32 enc;
    if (pow2 && !sign) {   // a shift or a mask
        if (!rem) av_alsri_(g, 1, 0, A_T0, x, (u32)k);
        else if (av_abitmask_(ud - 1, 1, &enc)) av_alogi_(g, 1, 0, A_T0, x, enc);
        else { av_amovi_(g, A_T1, ud - 1, 1); av_alogr_(g, 1, 0, 0, A_T0, x, A_T1, 0, 0); }
    } else if (pow2) {   // round toward zero: add 2^k - 1 to a negative dividend
        av_alsri_(g, 1, 1, A_T0, x, 63);
        av_alsri_(g, 1, 0, A_T0, A_T0, (u32)(64 - k));
        av_aaddr_(g, 1, 0, 0, A_T0, A_T0, x, 0, 0);
        av_alsri_(g, 1, 1, A_T0, A_T0, (u32)k);
        if (d < 0 && !rem) av_aaddr_(g, 1, 1, 0, A_T0, A_ZR, A_T0, 0, 0);
    } else if (sign) {
        i64 mg;
        i32 sh;
        av_magics_(d, &mg, &sh);
        av_amovi_(g, A_T1, (u64)mg, 1);
        av_amulh_(g, 0, A_T0, x, A_T1);
        if (d > 0 && mg < 0) av_aaddr_(g, 1, 0, 0, A_T0, A_T0, x, 0, 0);
        if (d < 0 && mg > 0) av_aaddr_(g, 1, 1, 0, A_T0, A_T0, x, 0, 0);
        if (sh) av_alsri_(g, 1, 1, A_T0, A_T0, (u32)sh);
        av_aaddr_(g, 1, 0, 0, A_T0, A_T0, A_T0, 1, 63);   // + (q >> 63, logical)
    } else {
        u64 mg;
        i32 sh;
        b32 add;
        av_magicu_(ud, &mg, &sh, &add);
        av_amovi_(g, A_T1, mg, 1);
        av_amulh_(g, 1, A_T0, x, A_T1);
        if (!add) {
            if (sh) av_alsri_(g, 1, 0, A_T0, A_T0, (u32)sh);
        } else {
            av_aaddr_(g, 1, 1, 0, A_T1, x, A_T0, 0, 0);
            av_aaddr_(g, 1, 0, 0, A_T1, A_T0, A_T1, 1, 1);   // q + ((x - q) >> 1)
            av_alsri_(g, 1, 0, A_T0, A_T1, (u32)(sh - 1));
        }
    }
    if (rem && !(pow2 && !sign)) {   // x - q * d (by |d| for a power of two)
        i64 m = sign && !pow2 ? d : (i64)ud;
        av_amovi_(g, A_T1, (u64)m, 1);
        av_amadd_(g, 1, 1, A_T0, A_T0, A_T1, x);
    }
    i32 r = av_adreg_(g, in->dst, A_T0);
    if (!w64) av_alogr_(g, 0, 1, 0, r, A_ZR, A_T0, 0, 0);   // mov w: the upper half clear
    else av_amov_(g, r, A_T0);
    av_acanon_(g, r, t);
    av_asti_(g, in->dst, r);
    return 1;
}

static void av_agenbin_(av_cg *g, av_ins *in)
{
    av_fn *f = g->f;
    av_type t = in->type;
    if (av_isflt_(t)) {
        b32 dbl = t == AV_F64;
        i32 r = av_adreg_(g, in->dst, A_F0);
        i32 ra = av_afsrc_(g, in->a, A_F0), rb = av_afsrc_(g, in->b, A_F1);
        switch (in->sub) {
        case B_ADD: av_afp2_(g, dbl, 2, r, ra, rb); break;
        case B_SUB: av_afp2_(g, dbl, 3, r, ra, rb); break;
        case B_MUL: av_afp2_(g, dbl, 0, r, ra, rb); break;
        case B_DIV: av_afp2_(g, dbl, 1, r, ra, rb); break;
        case B_MIN: av_afp2_(g, dbl, 7, r, ra, rb); break;   // fminnm: libm's fmin
        case B_MAX: av_afp2_(g, dbl, 6, r, ra, rb); break;
        case B_COPYSIGN:   // b's sign bit, a's other bits
            av_afmovtog_(g, dbl, A_T0, rb);
            av_afmovtog_(g, dbl, A_T1, ra);
            av_abfm_(g, dbl, 1, A_T0, A_T1, 0, dbl ? 62 : 30);   // bfxil
            av_afmovfromg_(g, dbl, r, A_T0);
            break;
        case B_FMA: {   // a * b + idx
            i32 rc = av_afsrc_(g, in->idx, A_F2);
            av_a4_(g, 0x1f000000u | (u32)dbl << 22 | AR(rb) << 16 | AR(rc) << 10 | AR(ra) << 5 | AR(r));
        } break;
        }
        av_astf_(g, in->dst, r);
        return;
    }
    b32 sf = av_ais64_(t);
    i32 r = av_adreg_(g, in->dst, A_T0);
    av_value *yb = &f->vals[in->b];
    if (g->A->mul) {   // c + a*b (madd), c - a*b (msub)
        av_ins *mu = g->A->mul;
        g->A->mul = 0;
        i32 ma = av_asrc_(g, mu->a, A_T0), mb = av_asrc_(g, mu->b, A_T1);
        i32 rc = av_asrc_(g, in->a == mu->dst ? in->b : in->a, A_T2);
        av_amadd_(g, sf, in->sub == B_SUB, r, ma, mb, rc);
        av_acanon_(g, r, t);
        av_asti_(g, in->dst, r);
        return;
    }
    switch (in->sub) {
    case B_ADD: case B_SUB: {
        i32 ra = av_asrc_(g, in->a, A_T0);
        i64 k = yb->kind == V_INT ? (in->sub == B_SUB ? -yb->imm : yb->imm) : 0;
        if (yb->kind == V_INT && ra != A_ZR && yb->imm != INT64_MIN && k > -(1 << 24) && k < (1 << 24)) {
            av_aaddk_(g, sf, r, ra, sf ? k : (i64)(i32)k);
        } else {
            i32 rb = av_asrc_(g, in->b, A_T1);
            av_aaddr_(g, sf, in->sub == B_SUB, 0, r, ra, rb, 0, 0);
        }
        av_acanon_(g, r, t);
    } break;
    case B_MUL: {
        i32 ra = av_asrc_(g, in->a, A_T0);
        u64 c = yb->kind == V_INT ? (sf ? (u64)yb->imm : (u64)(u32)yb->imm) : 0;
        u32 s = 0;
        while (s < 63 && ((u64)1 << s) < c) s++;
        if (yb->kind == V_INT && c > 1 && c == (u64)1 << s && ra != A_ZR) {
            av_alsli_(g, sf, r, ra, s);
        } else if (yb->kind == V_INT && c > 2 && c - 1 == (u64)1 << (s - 1) && ra != A_ZR) {
            av_aaddr_(g, sf, 0, 0, r, ra, ra, 0, s - 1);   // x + (x << k)
        } else if (yb->kind == V_INT && c > 2 && c + 1 == (u64)1 << s && s < (sf ? 64u : 32u) && ra != A_ZR) {
            av_alsli_(g, sf, A_T1, ra, s);
            av_aaddr_(g, sf, 1, 0, r, A_T1, ra, 0, 0);   // (x << k) - x
        } else {
            i32 rb = av_asrc_(g, in->b, A_T1);
            av_amadd_(g, sf, 0, r, ra, rb, A_ZR);
        }
        av_acanon_(g, r, t);
    } break;
    case B_AND: case B_OR: case B_XOR: {
        u32 opc = in->sub == B_AND ? 0 : in->sub == B_OR ? 1 : 2;
        i32 ra = av_asrc_(g, in->a, A_T0);
        u32 enc;
        if (yb->kind == V_INT && av_abitmask_((u64)yb->imm, sf, &enc)) {
            av_alogi_(g, sf, opc, r, ra, enc);
        } else {
            i32 rb = av_asrc_(g, in->b, A_T1);
            av_alogr_(g, sf, opc, 0, r, ra, rb, 0, 0);
        }
    } break;
    case B_DIV: case B_UDIV: case B_REM: case B_UREM: {
        if (yb->kind == V_INT && !(av_optbits_ & 65536) && av_agendivk_(g, in)) return;
        b32 sign = in->sub == B_DIV || in->sub == B_REM;
        i32 ra = av_asrc_(g, in->a, A_T0), rb = av_asrc_(g, in->b, A_T1);
        if (in->sub == B_DIV || in->sub == B_UDIV) {
            av_adp2_(g, sf, sign ? 3 : 2, r, ra, rb);
        } else {
            av_adp2_(g, sf, sign ? 3 : 2, A_T2, ra, rb);
            av_amadd_(g, sf, 1, r, A_T2, rb, ra);   // a - q*b
        }
        av_acanon_(g, r, t);
    } break;
    case B_UMULH: {
        i32 ra = av_asrc_(g, in->a, A_T0), rb = av_asrc_(g, in->b, A_T1);
        av_amulh_(g, 1, r, ra, rb);
    } break;
    case B_SHL: case B_SHR: case B_USHR: {
        i32 ra = av_asrc_(g, in->a, A_T0);
        if (yb->kind == V_INT) {
            u32 s = (u32)yb->imm & (sf ? 63 : 31);
            if (in->sub == B_SHL) av_alsli_(g, sf, r, ra, s);
            else av_alsri_(g, sf, in->sub == B_SHR, r, ra, s);
        } else {
            i32 rb = av_asrc_(g, in->b, A_T1);
            av_adp2_(g, sf, in->sub == B_SHL ? 8 : in->sub == B_USHR ? 9 : 10, r, ra, rb);
        }
        av_acanon_(g, r, t);
    } break;
    }
    av_asti_(g, in->dst, r);
}

static void av_agenun_(av_cg *g, av_ins *in)
{
    av_type t = in->type;
    if (av_isflt_(t)) {
        b32 dbl = t == AV_F64;
        static const u8 op[] = {3, 1, 10, 9, 11, 12, 14};   // sqrt fabs floor ceil trunc round rint
        i32 r = av_adreg_(g, in->dst, A_F0);
        i32 ra = av_afsrc_(g, in->a, A_F0);
        av_afp1_(g, dbl, in->sub == U_NEG ? 2 : op[in->sub - U_SQRT], r, ra);
        av_astf_(g, in->dst, r);
        return;
    }
    b32 sf = av_ais64_(t);
    i32 r = av_adreg_(g, in->dst, A_T0);
    i32 ra = av_asrc_(g, in->a, A_T0);
    switch (in->sub) {
    case U_NEG: av_aaddr_(g, sf, 1, 0, r, A_ZR, ra, 0, 0); av_acanon_(g, r, t); break;
    case U_NOT: av_alogr_(g, sf, 1, 1, r, A_ZR, ra, 0, 0); av_acanon_(g, r, t); break;
    case U_CLZ: av_adp1_(g, sf, 4, r, ra); break;
    case U_CTZ:
        av_adp1_(g, sf, 0, A_T0, ra);
        av_adp1_(g, sf, 4, r, A_T0);
        break;
    case U_BSWAP: av_adp1_(g, sf, sf ? 3 : 2, r, ra); break;
    case U_POPCNT:
        av_afmovfromg_(g, sf, A_F0, ra);
        av_a4_(g, 0x0e205800u | AR(A_F0) << 5 | AR(A_F0));   // cnt v.8b
        av_a4_(g, 0x0e31b800u | AR(A_F0) << 5 | AR(A_F0));   // addv b, v.8b
        av_afmovtog_(g, 0, r, A_F0);
        break;
    }
    av_asti_(g, in->dst, r);
}

static void av_agenselect_(av_cg *g, av_ins *in, i32 cc)
{
    av_fn *f = g->f;
    if (cc < 0) {
        i32 rc = av_areg_(g, in->idx, A_T0);
        av_aaddi_(g, av_ais64_(f->vals[in->idx].type), 1, 1, A_ZR, rc, 0, 0);   // cmp, #0
        cc = A_NE;
    }
    i32 r = av_adreg_(g, in->dst, A_T0);
    i32 ra = av_asrc_(g, in->a, A_T0), rb = av_asrc_(g, in->b, A_T1);
    av_acsel_(g, 1, 0, r, ra, rb, cc);
    av_asti_(g, in->dst, r);
}

static void av_agencast_(av_cg *g, av_ins *in)
{
    av_fn *f = g->f;
    av_type from = f->vals[in->a].type, to = in->type;
    b32 uns = in->sub == K_UNSIGNED;
    if (in->sub == K_BITS || from == to || (av_isint_(from) && av_isint_(to) && av_ais64_(from) && av_ais64_(to))) {
        if (av_isflt_(to)) {
            i32 r = av_adreg_(g, in->dst, A_F0);
            if (av_isflt_(from)) av_aldf_(g, r, in->a);
            else av_afmovfromg_(g, to == AV_F64, r, av_asrc_(g, in->a, A_T0));
            av_astf_(g, in->dst, r);
        } else {
            i32 r = av_adreg_(g, in->dst, A_T0);
            if (av_isflt_(from)) av_afmovtog_(g, from == AV_F64, r, av_afsrc_(g, in->a, A_F0));
            else av_aldi_(g, r, in->a);
            av_acanon_(g, r, to);
            av_asti_(g, in->dst, r);
        }
        return;
    }
    if (av_isint_(from) && av_isint_(to)) {
        i32 r = av_adreg_(g, in->dst, A_T0);
        i32 ra = av_asrc_(g, in->a, A_T0);
        if (av_ais64_(to)) {
            if (uns) av_alogr_(g, 0, 1, 0, r, A_ZR, ra, 0, 0);   // mov w, w
            else av_abfm_(g, 1, 0, r, ra, 0, 31);               // sxtw
        } else if (to == AV_I32) {
            av_amov_(g, r, ra);   // the low half is the value
        } else {   // sxtb, uxtb, sxth, uxth
            av_abfm_(g, 0, to == AV_I8 || to == AV_I16 ? 0 : 2, r, ra, 0, to == AV_I8 || to == AV_U8 ? 7 : 15);
        }
        av_asti_(g, in->dst, r);
        return;
    }
    if (av_isint_(from) && av_isflt_(to)) {
        i32 r = av_adreg_(g, in->dst, A_F0);
        i32 ra = av_asrc_(g, in->a, A_T0);
        b32 sf = av_ais64_(from);
        av_a4_(g, (uns ? 0x1e230000u : 0x1e220000u) | (u32)sf << 31 | (u32)(to == AV_F64) << 22
                  | AR(ra) << 5 | AR(r));   // scvtf, ucvtf
        av_astf_(g, in->dst, r);
        return;
    }
    if (av_isflt_(from) && av_isint_(to)) {
        i32 r = av_adreg_(g, in->dst, A_T0);
        i32 ra = av_afsrc_(g, in->a, A_F0);
        b32 sf = av_ais64_(to);
        av_a4_(g, (uns ? 0x1e390000u : 0x1e380000u) | (u32)sf << 31 | (u32)(from == AV_F64) << 22
                  | AR(ra) << 5 | AR(r));   // fcvtzs, fcvtzu
        av_acanon_(g, r, to);
        av_asti_(g, in->dst, r);
        return;
    }
    // float to float
    i32 r = av_adreg_(g, in->dst, A_F0);
    i32 ra = av_afsrc_(g, in->a, A_F0);
    av_a4_(g, (from == AV_F64 ? 0x1e624000u : 0x1e22c000u) | AR(ra) << 5 | AR(r));   // fcvt
    av_astf_(g, in->dst, r);
}

// The size and kind of a scalar load of type t (av_amem_'s op).
static i32 av_aldkind_(av_type t, i32 *size)
{
    switch (t) {
    case AV_I8:  *size = 1; return 3;
    case AV_U8:  *size = 1; return 1;
    case AV_I16: *size = 2; return 3;
    case AV_U16: *size = 2; return 1;
    case AV_I32: case AV_F32: *size = 4; return 1;
    default:     *size = 8; return 1;
    }
}

// A scalar load or store of rt: at a + idx << scale + imm. Values not in
// registers come through x14 (the base) and x15 (the index).
static void av_amemop_(av_cg *g, av_ins *in, i32 op, i32 size, i32 rt)
{
    av_fn *f = g->f;
    av_value *x = &f->vals[in->a];
    if (!in->idx && x->kind == V_SYM && av_anear_(g, x->ref) && !(g->m->syms[x->ref].flags & AV_TLS)
            && g->m->syms[x->ref].kind == SK_DATA && g->m->syms[x->ref].data->align >= size
            && (x->imm + in->imm) % size == 0 && av_fits32_(x->imm + in->imm)) {
        // data aligned for the access: adrp, then the low bits in the load or store
        static const u32 lo12[] = {R_AARCH64_LDST8_ABS_LO12_NC, R_AARCH64_LDST16_ABS_LO12_NC, 0,
                                   R_AARCH64_LDST32_ABS_LO12_NC, 0, 0, 0, R_AARCH64_LDST64_ABS_LO12_NC};
        i32 os = g->out->symmap[x->ref];
        i64 add = x->imm + in->imm;
        av_arel_(g, R_AARCH64_ADR_PREL_PG_HI21, os, add);
        av_a4_(g, 0x90000000u | AR(A_AT));
        av_arel_(g, lo12[size - 1], os, add);
        av_amem_(g, op, size, rt, A_AT, 0);
        return;
    }
    if (!in->idx) {
        i64 d;
        i32 b = av_avaddr_(g, in->a, in->imm, &d);
        av_amem_(g, op, size, rt, b, d);
        return;
    }
    i32 rx = av_areg_(g, in->idx, A_T2);
    i32 rb = av_areg_(g, in->a, A_AT);
    (void)f;
    if (!in->imm && (!in->scale || (1 << in->scale) == size)) {
        av_amemx_(g, op, size, rt, rb, rx, 3, in->scale != 0);
        return;
    }
    av_aaddr_(g, 1, 0, 0, A_AT, rb, rx, 0, in->scale);
    av_amem_(g, op, size, rt, A_AT, in->imm);
}

// The address of a load or store in x14 (for the atomic forms).
static void av_aaddrat_(av_cg *g, av_ins *in)
{
    if (!in->idx) {
        i64 d;
        i32 b = av_avaddr_(g, in->a, in->imm, &d);
        av_aaddk_(g, 1, A_AT, b, d);
        return;
    }
    i32 rx = av_areg_(g, in->idx, A_T2);
    i32 rb = av_areg_(g, in->a, A_AT);
    av_aaddr_(g, 1, 0, 0, A_AT, rb, rx, 0, in->scale);
    av_aaddk_(g, 1, A_AT, A_AT, in->imm);
}

static void av_agenload_(av_cg *g, av_ins *in)
{
    av_type t = in->type;
    if (av_isagg_(t)) {
        i64 sd;
        i32 sb = av_avaddr_(g, in->a, 0, &sd);
        if (sb == A_AT) { av_amov_(g, A_T2, A_AT); sb = A_T2; }
        i64 dd;
        i32 db = av_afb_(g, av_aslotoff_(g, in->dst), &dd);
        av_amemcpy_(g, db, dd, sb, sd, av_ti_(g->m, t)->size);
        return;
    }
    i32 size, op = av_aldkind_(t, &size);
    b32 flt = av_isflt_(t);
    i32 r = av_adreg_(g, in->dst, flt ? A_F0 : A_T0);
    if (in->sub & 2) {   // an atomic load: ldar
        av_aaddrat_(g, in);
        u32 s = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
        av_a4_(g, 0x08dffc00u | s << 30 | AR(A_AT) << 5 | AR(r));
        av_acanon_(g, r, t);
    } else {
        av_amemop_(g, in, op, size, r);
    }
    if (flt) av_astf_(g, in->dst, r);
    else av_asti_(g, in->dst, r);
}

static void av_agenstore_(av_cg *g, av_ins *in)
{
    av_type t = in->type;
    if (av_isagg_(t)) {
        i64 sd, dd;
        i32 sb = av_avaddr_(g, in->b, 0, &sd);
        if (sb == A_AT) { av_amov_(g, A_T2, A_AT); sb = A_T2; }
        i32 db = av_avaddr_(g, in->a, 0, &dd);
        av_amemcpy_(g, db, dd, sb, sd, av_ti_(g->m, t)->size);
        return;
    }
    i32 size;
    av_aldkind_(t, &size);
    i32 r = av_isflt_(t) ? av_afsrc_(g, in->b, A_F0) : av_asrc_(g, in->b, A_T0);
    av_amemop_(g, in, 0, size, r);
}

static void av_agenatomic_(av_cg *g, av_ins *in)
{
    av_fn *f = g->f;
    if (in->sub == AT_FENCE) {
        av_a4_(g, 0xd5033bbfu);   // dmb ish
        return;
    }
    av_type t = in->type;
    i32 size = (i32)av_ti_(g->m, t)->size;
    u32 s = size == 1 ? 0 : size == 2 ? 1 : size == 4 ? 2 : 3;
    b32 sf = size == 8;
    // the value (or expected) in its register or x15, the address in x14
    i32 rv = av_areg_(g, in->b, A_T2);
    i32 rd = A_T0;   // the old value
    i32 rw = A_T1;   // the new one
    if (in->sub == AT_CAS) {
        // desired: x17 if not in a register; the status in x30
        i32 rn = av_areg_(g, (i32)in->imm, A_T1);
        i64 d;
        i32 b = av_avaddr_(g, in->a, 0, &d);
        if (b != A_AT || d) av_aaddk_(g, 1, A_AT, b, d);
        iz top = av_apc_(g);
        av_a4_(g, 0x085ffc00u | s << 30 | AR(A_AT) << 5 | AR(rd));   // ldaxr
        // compare in the value's width (the expected value is canonical)
        if (size < 4) av_abfm_(g, 0, 2, A_LR, rv, 0, size == 1 ? 7 : 15);
        av_aaddr_(g, sf, 1, 1, A_ZR, rd, size < 4 ? A_LR : rv, 0, 0);
        iz ne = av_apc_(g);
        av_a4_(g, 0x54000000u | A_NE);
        av_a4_(g, 0x0800fc00u | s << 30 | AR(A_LR) << 16 | AR(A_AT) << 5 | AR(rn));   // stlxr
        av_a4_(g, 0x35000000u | ((u32)((top - av_apc_(g)) / 4) & 0x7ffff) << 5 | AR(A_LR));   // cbnz w30
        av_apatch_(g, ne, av_apc_(g));
    } else if (in->sub == AT_STORE) {
        i64 d;
        i32 b = av_avaddr_(g, in->a, 0, &d);
        if (b != A_AT || d) av_aaddk_(g, 1, A_AT, b, d);
        av_a4_(g, 0x089ffc00u | s << 30 | AR(A_AT) << 5 | AR(rv));   // stlr
        return;
    } else {
        i64 d;
        i32 b = av_avaddr_(g, in->a, 0, &d);
        if (b != A_AT || d) av_aaddk_(g, 1, A_AT, b, d);
        iz top = av_apc_(g);
        av_a4_(g, 0x085ffc00u | s << 30 | AR(A_AT) << 5 | AR(rd));   // ldaxr
        switch (in->sub) {
        case AV_AXCHG: rw = rv; break;
        case AV_AADD:  av_aaddr_(g, sf, 0, 0, rw, rd, rv, 0, 0); break;
        case AV_ASUB:  av_aaddr_(g, sf, 1, 0, rw, rd, rv, 0, 0); break;
        case AV_AAND:  av_alogr_(g, sf, 0, 0, rw, rd, rv, 0, 0); break;
        case AV_AOR:   av_alogr_(g, sf, 1, 0, rw, rd, rv, 0, 0); break;
        case AV_AXOR:  av_alogr_(g, sf, 2, 0, rw, rd, rv, 0, 0); break;
        case AV_ANAND:
            av_alogr_(g, sf, 0, 0, rw, rd, rv, 0, 0);
            av_alogr_(g, sf, 1, 1, rw, A_ZR, rw, 0, 0);
            break;
        }
        av_a4_(g, 0x0800fc00u | s << 30 | AR(A_LR) << 16 | AR(A_AT) << 5 | AR(rw));   // stlxr
        av_a4_(g, 0x35000000u | ((u32)((top - av_apc_(g)) / 4) & 0x7ffff) << 5 | AR(A_LR));
    }
    if (in->dst) {
        av_acanon_(g, rd, t);
        av_asti_(g, in->dst, rd);
    }
    (void)f;
}

// Switch: dense runs through a jump table, the rest by binary search.
// The value is in x16.
static void av_aswcmp_(av_cg *g, b32 sf, i64 v)
{
    if (v >= 0 && v < 4096) av_aaddi_(g, sf, 1, 1, A_ZR, A_T0, (u32)v, 0);
    else if (v < 0 && v > -4096) av_aaddi_(g, sf, 0, 1, A_ZR, A_T0, (u32)-v, 0);
    else {
        av_amovi_(g, A_T1, (u64)v, sf);
        av_aaddr_(g, sf, 1, 1, A_ZR, A_T0, A_T1, 0, 0);
    }
}

static void av_aswtree_(av_cg *g, b32 sf, av_swcase *c, i32 n, i32 dflt)
{
    i64 range = n ? c[n-1].v - c[0].v : 0;
    if (n >= 4 && range >= 0 && range < 3*(i64)n && range < 0x7fffffff) {
        if (c[0].v) {   // index = value - min
            av_amovi_(g, A_T1, (u64)c[0].v, sf);
            av_aaddr_(g, sf, 1, 0, A_T0, A_T0, A_T1, 0, 0);
        }
        av_aswcmp_(g, sf, range);
        av_abcc_(g, A_HI, dflt);
        iz adr = av_apc_(g);
        av_a4_(g, 0x10000000u | AR(A_T1));                       // adr x17, table
        av_a4_(g, 0xb8a04800u | AR(A_T0) << 16 | (u32)(sf ? 3 : 2) << 13 | 1u << 12
                  | AR(A_T1) << 5 | AR(A_T0));                   // ldrsw x16, [x17, x16/w16, lsl 2]
        av_aaddr_(g, 1, 0, 0, A_T0, A_T1, A_T0, 0, 0);
        av_a4_(g, 0xd61f0000u | AR(A_T0) << 5);                   // br x16
        iz base = -1;
        for (i32 t = 0; t < g->nswtab; t++) {   // a copy of a switch lowered before: its table
            if (g->swtab[t].pool == g->swpool && g->swtab[t].lo == c[0].v && g->swtab[t].n == n) base = g->swtab[t].base;
        }
        if (base < 0) {
            base = av_apc_(g);
            if (g->swpool >= 0) {
                PUSH(g->m, g->swtab, g->nswtab, g->cswtab);
                g->swtab[g->nswtab - 1].pool = g->swpool;
                g->swtab[g->nswtab - 1].lo = c[0].v;
                g->swtab[g->nswtab - 1].n = n;
                g->swtab[g->nswtab - 1].base = base;
            }
            // mapping symbols: data here, code after (for disassemblers)
            av_addsym_(g->m, &g->out->o, S("$d"), STB_LOCAL, STT_NOTYPE, g->out->stext, base, 0);
            for (i64 k = 0, j = 0; k <= range; k++) {
                i32 l = c[j].v == c[0].v + k ? c[j++].l : dflt;
                av_fixto_(g, av_apc_(g), l, base);
                av_a4_(g, 0);
            }
            av_addsym_(g->m, &g->out->o, S("$x"), STB_LOCAL, STT_NOTYPE, g->out->stext, av_apc_(g), 0);
        }
        i64 d = base - adr;
        if (d < -((i64)1 << 20) || d >= (i64)1 << 20) av_cgerr_(g, -1, "function too large for its jump tables");
        u8 *p = g->a.b->data + adr;
        av_wr_(p, (u32)av_rd_(p, 4) | ((u32)d & 3) << 29 | (((u32)d >> 2) & 0x7ffff) << 5, 4);
        return;
    }
    if (n <= 4) {
        for (i32 k = 0; k < n; k++) {
            av_aswcmp_(g, sf, c[k].v);
            av_abcc_(g, A_EQ, c[k].l);
        }
        av_ajump_(g, dflt);
        return;
    }
    i32 h = n / 2;
    av_aswcmp_(g, sf, c[h].v);
    av_abcc_(g, A_EQ, c[h].l);
    iz hi = av_apc_(g);
    av_a4_(g, 0x54000000u | A_GT);
    av_aswtree_(g, sf, c, h, dflt);
    if (!av_apatch_(g, hi, av_apc_(g))) av_cgerr_(g, -1, "switch too large");
    av_aswtree_(g, sf, c + h + 1, n - h - 1, dflt);
}

static void av_agenswitch_(av_cg *g, av_ins *in)
{
    av_fn *f = g->f;
    if (in->sub == 1) {   // asm goto's edges
        av_ajump_(g, g->lblk[in->b]);
        return;
    }
    b32 sf = av_ais64_(in->type);
    av_aldi_(g, A_T0, in->a);
    i32 n = (i32)f->pool[in->imm];
    av_swcase *c = NEW(g->m, n + 1, av_swcase);
    for (i32 k = 0; k < n; k++) {
        i64 v = f->pool[in->imm + 1 + 2*k];
        c[k].v = sf ? v : (i32)v;
        c[k].l = g->lblk[f->pool[in->imm + 2 + 2*k]];
    }
    for (i32 k = 1; k < n; k++) {
        av_swcase x = c[k];
        i32 j = k;
        for (; j > 0 && c[j-1].v > x.v; j--) c[j] = c[j-1];
        c[j] = x;
    }
    g->swpool = in->imm;
    av_aswtree_(g, sf, c, n, g->lblk[in->b]);
}

// Load n bytes (1 to 8) at [b + d] into r, zero-extended (x16 helps).
static void av_aldpart_(av_cg *g, i32 r, i32 b, i64 d, i32 n)
{
    if (n == 1 || n == 2 || n == 4 || n == 8) {
        av_amem_(g, 1, n, r, b, d);
        return;
    }
    i32 k = 0, first = 1;
    for (i32 sz = 4; sz; sz >>= 1) {
        if (k + sz > n) continue;
        if (first) av_amem_(g, 1, sz, r, b, d + k);
        else {
            av_amem_(g, 1, sz, A_T0, b, d + k);
            av_alogr_(g, 1, 1, 0, r, r, A_T0, 0, (u32)(8*k));
        }
        first = 0;
        k += sz;
    }
}

// The pieces of an aggregate at [b + d] into the registers of pa: the
// last general one exactly (whole dwords from a stack slot).
static void av_aldpieces_(av_cg *g, av_aarg *pa, i64 size, i32 b, i64 d, b32 slot)
{
    for (i32 k = 0; k < pa->n; k++) {
        i32 r = pa->reg[k];
        if (r >= 32) av_amem_(g, 1, pa->c.esize, r, b, d + (i64)k*pa->c.esize);
        else if (slot || size - 8*k >= 8) av_amem_(g, 1, 8, r, b, d + 8*k);
        else av_aldpart_(g, r, b, d + 8*k, (i32)(size - 8*k));
    }
}

// a parallel move between registers: md[i] = ms[i], through x16 or v31
static void av_apmove_(av_cg *g, i32 *md, i32 *ms, i32 nm)
{
    while (nm) {
        i32 pick = -1;
        for (i32 i = 0; i < nm && pick < 0; i++) {
            b32 busy = 0;
            for (i32 j = 0; j < nm; j++) busy |= j != i && ms[j] == md[i];
            if (!busy) pick = i;
        }
        if (pick < 0) {   // a cycle: free md[0] by saving it
            i32 d = md[0], tmp = d >= 32 ? A_F0 : A_T0;
            if (d >= 32) av_afmov_(g, 1, tmp, d);
            else av_amov_(g, tmp, d);
            for (i32 j = 0; j < nm; j++) if (ms[j] == d) ms[j] = tmp;
            continue;
        }
        if (md[pick] >= 32 && ms[pick] >= 32) av_a4_(g, 0x4ea01c00u | AR(ms[pick]) << 16 | AR(ms[pick]) << 5 | AR(md[pick]));   // mov v.16b
        else if (md[pick] >= 32) av_afmovfromg_(g, 1, md[pick], ms[pick]);
        else if (ms[pick] >= 32) av_afmovtog_(g, 1, md[pick], ms[pick]);
        else av_amov_(g, md[pick], ms[pick]);
        md[pick] = md[nm - 1];
        ms[pick] = ms[--nm];
    }
}

static void av_aepilogue_(av_cg *g);

static void av_agencall0_(av_cg *g, av_ins *in, i32 at)
{
    av_fn *f = g->f;
    av_module *m = g->m;
    i32 n = (i32)in->imm;
    av_aarg *pa = NEW(m, n + 1, av_aarg);
    i64 *coff = NEW(m, n + 1, i64);
    av_anext nx = {0, 0, 0};
    for (i32 i = 0; i < n; i++) pa[i] = av_aplace_(m, f->vals[f->pool[in->b + i]].type, &nx);
    // copies: aggregates passed by reference, and those whose address is
    // in a register the moves below may take
    i64 top = (nx.stk + 15) & -16;
    for (i32 i = 0; i < n; i++) {
        i32 v = (i32)f->pool[in->b + i];
        av_type t = f->vals[v].type;
        coff[i] = -1;
        u8 k = f->vals[v].kind;
        if (!av_isagg_(t) || (!pa[i].ref && (!pa[i].n || k == V_SLOT || k == V_SYM))) continue;
        coff[i] = top;
        top += (av_ti_(m, t)->size + 15) & -16;
    }
    i64 total = top;
    av_type rt = in->type;
    av_acls rc = rt != AV_VOID ? av_aclassify_(m, rt) : (av_acls){AC_NONE, 0, 0, 0};
    b32 retmem = av_isagg_(rt) && rc.kind == AC_REF;
    if (total > 0x7fff0000) {
        av_cgerr_(g, at, "call arguments too large");
        return;
    }
    if (total) {
        av_aaddk_(g, 1, A_SP, A_SP, -total);
        g->spdelta += (i32)total;
    }
    for (i32 i = 0; i < n; i++) {
        if (coff[i] < 0) continue;
        i32 v = (i32)f->pool[in->b + i];
        i64 sd;
        i32 sb = av_avaddr_(g, v, 0, &sd);
        if (sb == A_AT) { av_amov_(g, A_T2, A_AT); sb = A_T2; }
        av_amemcpy_(g, A_SP, coff[i], sb, sd, av_ti_(m, f->vals[v].type)->size);
    }
    for (i32 i = 0; i < n; i++) {   // the stack
        av_aarg *p = &pa[i];
        if (!p->mem || p->c.kind == AC_NONE) continue;
        i32 v = (i32)f->pool[in->b + i];
        av_type t = f->vals[v].type;
        if (p->ref) {
            av_aaddk_(g, 1, A_T0, A_SP, coff[i]);
            av_amem_(g, 0, 8, A_T0, A_SP, p->stk);
        } else if (av_isagg_(t)) {
            i64 sd = coff[i];
            i32 sb = A_SP;
            if (coff[i] < 0) {
                sb = av_avaddr_(g, v, 0, &sd);
                if (sb == A_AT) { av_amov_(g, A_T2, A_AT); sb = A_T2; }
            }
            av_amemcpy_(g, A_SP, p->stk, sb, sd, av_ti_(m, t)->size);
        } else if (av_isflt_(t)) {
            av_amem_(g, 0, t == AV_F64 ? 8 : 4, av_afsrc_(g, v, A_F0), A_SP, p->stk);
        } else {
            av_amem_(g, 0, 8, av_asrc_(g, v, A_T0), A_SP, p->stk);
        }
    }
    av_value *cv = &f->vals[in->a];
    b32 direct = cv->kind == V_SYM && !(m->syms[cv->ref].flags & AV_TLS);
    if (!direct) av_aldi_(g, A_T1, in->a);
    // register to register moves first, as one parallel move; then the
    // rest, which read no argument registers
    i32 md[40], ms[40], nm = 0;
    b32 chainreg = 0;
    if (in->idx) {
        if (f->vals[in->idx].kind == V_REG && g->reg[in->idx] >= 0) {
            md[nm] = A_CHAIN;
            ms[nm++] = g->reg[in->idx];
        } else {
            chainreg = 1;
        }
    }
    u8 *staged = NEW(m, n + 1, u8);
    for (i32 i = 0; i < n; i++) {
        av_aarg *p = &pa[i];
        i32 v = (i32)f->pool[in->b + i];
        if (p->mem || av_isagg_(f->vals[v].type) || f->vals[v].kind != V_REG || g->reg[v] < 0) continue;
        staged[i] = 1;
        if (g->reg[v] != p->reg[0] && nm < 40) {
            md[nm] = p->reg[0];
            ms[nm++] = g->reg[v];
        }
    }
    av_apmove_(g, md, ms, nm);
    for (i32 i = 0; i < n; i++) {
        av_aarg *p = &pa[i];
        if (p->mem || staged[i] || !p->n) continue;
        i32 v = (i32)f->pool[in->b + i];
        av_type t = f->vals[v].type;
        if (p->ref) {
            av_aaddk_(g, 1, p->reg[0], A_SP, coff[i]);
        } else if (av_isagg_(t)) {
            i64 d = coff[i];
            i32 b = A_SP;
            if (coff[i] < 0) b = av_avaddr_(g, v, 0, &d);
            av_aldpieces_(g, p, av_ti_(m, t)->size, b, d, coff[i] >= 0 || f->vals[v].kind == V_SLOT);
        } else if (p->reg[0] >= 32) {
            av_aldf_(g, p->reg[0], v);
        } else {
            av_aldi_(g, p->reg[0], v);
        }
    }
    if (chainreg) av_aldi_(g, A_CHAIN, in->idx);
    if (retmem) av_aframeaddr_(g, 8, av_aslotoff_(g, in->dst));
    // a tail call (level 2): nothing of this frame may be in use
    av_ins *nx2 = at + 1 < f->nins ? &f->ins[at + 1] : 0;
    if (m->opt >= 2 && !total && !f->nslots && !retmem && nx2 && nx2->op == O_RET
            && nx2->a == in->dst && in->type == f->ret && !f->hasframe && !g->A->dynsp) {
        av_aepilogue_(g);
        if (direct) {
            av_arel_(g, R_AARCH64_JUMP26, g->out->symmap[cv->ref], cv->imm);
            av_a4_(g, 0x14000000u);
        } else {
            av_a4_(g, 0xd61f0000u | AR(A_T1) << 5);   // br x17
        }
        return;
    }
    if (direct) {
        av_arel_(g, R_AARCH64_CALL26, g->out->symmap[cv->ref], cv->imm);
        av_a4_(g, 0x94000000u);
    } else {
        av_a4_(g, 0xd63f0000u | AR(A_T1) << 5);   // blr x17
    }
    if (total) {
        av_aaddk_(g, 1, A_SP, A_SP, total);
        g->spdelta -= (i32)total;
    }
    if (!in->dst) return;
    if (av_isagg_(rt)) {
        if (retmem || rc.kind == AC_NONE) return;
        i64 d;
        i32 b = av_afb_(g, av_aslotoff_(g, in->dst), &d);
        for (i32 k = 0; k < rc.n; k++) {
            if (rc.kind == AC_FLT) av_amem_(g, 0, rc.esize, A_V0 + k, b, d + (i64)k*rc.esize);
            else av_amem_(g, 0, 8, k, b, d + 8*k);
        }
    } else if (av_isflt_(rt)) {
        av_astf_(g, in->dst, A_V0);
    } else {
        av_acanon_(g, 0, rt);
        av_asti_(g, in->dst, 0);
    }
}

// a call, with the values in caller-saved registers that live across it
// saved before and loaded again after
static void av_agencall_(av_cg *g, av_ins *in, i32 at)
{
    i32 k = -1;
    if (g->xcs) {
        i32 lo = 0, hi = g->ncalls, pos = 2*at + 2;
        while (lo < hi) {
            i32 mid = (lo + hi) / 2;
            if (g->calls[mid] < pos) lo = mid + 1;
            else hi = mid;
        }
        if (lo < g->ncalls && g->calls[lo] == pos) k = lo;
    }
    if (k >= 0) {
        for (i32 j = g->xcs[k]; j < g->xcs[k + 1]; j++) {
            i32 v = g->xcv[j];
            av_afmem_(g, 0, 8, g->reg[v], g->xslot[v]);
        }
    }
    av_agencall0_(g, in, at);
    if (k >= 0) {
        for (i32 j = g->xcs[k]; j < g->xcs[k + 1]; j++) {
            i32 v = g->xcv[j];
            av_afmem_(g, 1, 8, g->reg[v], g->xslot[v]);
        }
    }
}

static void av_agenret_(av_cg *g, av_ins *in)
{
    av_module *m = g->m;
    av_fn *f = g->f;
    if (in->a) {
        av_type t = f->vals[in->a].type;
        if (av_isagg_(t)) {
            av_acls c = av_aclassify_(m, t);
            i64 size = av_ti_(m, t)->size, d;
            if (c.kind == AC_REF) {
                i32 sb = av_avaddr_(g, in->a, 0, &d);
                if (sb == A_AT) { av_amov_(g, A_T2, A_AT); sb = A_T2; }
                av_afmem_(g, 1, 8, A_AT, g->sretoff);
                av_amemcpy_(g, A_AT, 0, sb, d, size);
            } else if (c.kind != AC_NONE) {
                av_aarg pa;
                av_zero_(&pa, (iz)sizeof(pa));
                pa.c = c;
                pa.n = c.n;
                for (i32 k = 0; k < c.n; k++) pa.reg[k] = (i8)(c.kind == AC_FLT ? A_V0 + k : k);
                i32 b = av_avaddr_(g, in->a, 0, &d);
                av_aldpieces_(g, &pa, size, b, d, f->vals[in->a].kind == V_SLOT);
            }
        } else if (av_isflt_(t)) {
            av_aldf_(g, A_V0, in->a);
        } else {
            av_aldi_(g, 0, in->a);
        }
    }
    if (g->dfn->leaf && g->blk[g->cur].next >= 0) {
        av_a4_(g, 0xd65f03c0u);   // nothing to undo: ret here
        return;
    }
    av_ajump_(g, g->nblk);
}

static void av_agenvastart_(av_cg *g, av_ins *in)
{
    av_acg *A = g->A;
    i64 d;
    i32 b = av_avaddr_(g, in->a, 0, &d);
    av_aframeaddr_(g, A_T0, 16 + A->named.stk);
    av_amem_(g, 0, 8, A_T0, b, d);
    av_aframeaddr_(g, A_T0, A->grsa + 64);
    av_amem_(g, 0, 8, A_T0, b, d + 8);
    av_aframeaddr_(g, A_T0, A->vrsa + 128);
    av_amem_(g, 0, 8, A_T0, b, d + 16);
    av_amovi_(g, A_T0, (u64)(i64)(-(8 - A->named.ngr) * 8), 0);
    av_amem_(g, 0, 4, A_T0, b, d + 24);
    av_amovi_(g, A_T0, (u64)(i64)(-(8 - A->named.nfr) * 16), 0);
    av_amem_(g, 0, 4, A_T0, b, d + 28);
}

// va_arg: x14 the va_list, x16 the address of the value
static void av_agenvaarg_(av_cg *g, av_ins *in)
{
    av_module *m = g->m;
    av_type t = in->type;
    av_tinfo *ti = av_ti_(m, t);
    av_acls c = av_aclassify_(m, t);
    b32 flt = c.kind == AC_FLT;
    i64 size = c.kind == AC_REF ? 8 : ti->size;
    b32 al16 = av_isagg_(t) && ti->align >= 16 && c.kind != AC_REF;
    av_aldi_(g, A_AT, in->a);
    iz tostk[2], ntostk = 0, done = -1;
    i32 nreg = c.kind == AC_REF ? 1 : c.n;
    if (c.kind != AC_NONE) {
        i32 offs = flt ? 28 : 24;
        av_amem_(g, 2, 4, A_T0, A_AT, offs);                       // ldrsw x16, offs
        tostk[ntostk++] = av_apc_(g);
        av_a4_(g, 0x36000000u | 31u << 19 | AR(A_T0));             // tbz w16, #31 (offs >= 0: the stack)
        if (al16 && !flt) {
            av_aaddi_(g, 1, 0, 0, A_T0, A_T0, 15, 0);
            u32 enc;
            av_abitmask_(~(u64)15, 1, &enc);
            av_alogi_(g, 1, 0, A_T0, A_T0, enc);
        }
        av_aaddi_(g, 0, 0, 0, A_T1, A_T0, (u32)(nreg * (flt ? 16 : 8)), 0);
        av_amem_(g, 0, 4, A_T1, A_AT, offs);
        av_aaddi_(g, 0, 1, 1, A_ZR, A_T1, 0, 0);                   // cmp w17, #0
        tostk[ntostk++] = av_apc_(g);
        av_a4_(g, 0x54000000u | A_GT);
        av_amem_(g, 1, 8, A_T1, A_AT, flt ? 16 : 8);               // the top
        av_aaddr_(g, 1, 0, 0, A_T0, A_T1, A_T0, 0, 0);
        if (flt && c.n > 1) {   // an HFA: its elements are 16 bytes apart
            i64 dd;
            i32 db = av_afb_(g, av_aslotoff_(g, in->dst), &dd);
            for (i32 k = 0; k < c.n; k++) {
                av_amem_(g, 1, c.esize, A_F0, A_T0, 16*k);
                av_amem_(g, 0, c.esize, A_F0, db, dd + (i64)k*c.esize);
            }
            done = av_apc_(g);
            av_a4_(g, 0x14000000u);
        } else {
            done = av_apc_(g);
            av_a4_(g, 0x14000000u);
        }
    }
    for (i32 k = 0; k < ntostk; k++) av_apatch_(g, tostk[k], av_apc_(g));
    av_amem_(g, 1, 8, A_T0, A_AT, 0);                              // the stack
    if (al16) {
        av_aaddi_(g, 1, 0, 0, A_T0, A_T0, 15, 0);
        u32 enc;
        av_abitmask_(~(u64)15, 1, &enc);
        av_alogi_(g, 1, 0, A_T0, A_T0, enc);
    }
    av_aaddk_(g, 1, A_T1, A_T0, (size + 7) & -8);
    av_amem_(g, 0, 8, A_T1, A_AT, 0);
    b32 hfadone = flt && c.n > 1;
    iz skip = -1;
    if (hfadone) {   // from the stack: contiguous
        av_amov_(g, A_T2, A_T0);
        i64 dd;
        i32 db = av_afb_(g, av_aslotoff_(g, in->dst), &dd);
        av_amemcpy_(g, db, dd, A_T2, 0, ti->size);
        skip = av_apc_(g);
        av_a4_(g, 0x14000000u);
    }
    if (done >= 0) av_apatch_(g, done, av_apc_(g));
    if (!hfadone || done < 0) {
        // x16: the address of the value (or of a pointer to it)
        if (c.kind == AC_REF) av_amem_(g, 1, 8, A_T0, A_T0, 0);
        if (av_isagg_(t)) {
            if (c.kind != AC_NONE) {
                av_amov_(g, A_T2, A_T0);
                i64 dd;
                i32 db = av_afb_(g, av_aslotoff_(g, in->dst), &dd);
                av_amemcpy_(g, db, dd, A_T2, 0, ti->size);
            }
        } else if (av_isflt_(t)) {
            i32 r = av_adreg_(g, in->dst, A_F0);
            av_amem_(g, 1, t == AV_F64 ? 8 : 4, r, A_T0, 0);
            av_astf_(g, in->dst, r);
        } else {
            i32 size2, op = av_aldkind_(t, &size2);
            i32 r = av_adreg_(g, in->dst, A_T1);
            av_amem_(g, op, size2, r, A_T0, 0);
            av_asti_(g, in->dst, r);
        }
    }
    if (skip >= 0) av_apatch_(g, skip, av_apc_(g));
}

static void av_agenins_(av_cg *g, i32 i)
{
    av_fn *f = g->f;
    av_ins *in = &f->ins[i];
    av_module *m = g->m;
    if (g->out->debug && in->line && in->op != O_LABEL
            && (in->line != g->lastline || in->file != g->lastfile)) {
        av_row *r = PUSH(m, g->out->rows, g->out->nrows, g->out->crows);
        r->off  = av_apc_(g);
        r->file = in->file;
        r->line = in->line;
        r->col  = in->col;
        g->lastline = in->line;
        g->lastfile = in->file;
    }
    if (g->dead && g->dead[i]) return;
    switch (in->op) {
    case O_LABEL:
        break;
    case O_COPY: {
        if (!in->a) break;   // av_undef
        if (av_isflt_(in->type)) {
            i32 r = av_adreg_(g, in->dst, A_F0);
            av_aldf_(g, r, in->a);
            av_astf_(g, in->dst, r);
        } else if (g->reg[in->dst] >= 0 && g->reg[in->dst] < 32) {
            av_aldi_(g, g->reg[in->dst], in->a);
        } else {
            av_asti_(g, in->dst, av_asrc_(g, in->a, A_T0));
        }
    } break;
    case O_BIN: {
        av_ins *nx = i + 1 < f->nins ? &f->ins[i + 1] : 0;
        if (in->sub == B_MUL && av_isint_(in->type) && in->type != AV_I128 && nx && nx->op == O_BIN
                && (nx->sub == B_ADD || (nx->sub == B_SUB && nx->b == in->dst)) && nx->type == in->type
                && (nx->a == in->dst) != (nx->b == in->dst) && in->dst && f->vals[in->dst].kind == V_REG
                && g->nuse[in->dst] == 1 && g->ndef[in->dst] == 1 && !(g->dead && g->dead[i + 1])) {
            g->A->mul = in;   // computed by the next instruction
            break;
        }
        av_agenbin_(g, in);
    } break;
    case O_UN:  av_agenun_(g, in); break;
    case O_SELECT:
        if (g->fusedsel) {
            g->fusedsel = 0;
            av_agenselect_(g, in, g->fop);
        } else {
            av_agenselect_(g, in, -1);
        }
        break;
    case O_CMP: {
        av_ins *nx = i + 1 < f->nins ? &f->ins[i + 1] : 0;
        av_value *yb = &f->vals[in->b];
        if (nx && nx->op == O_BR && nx->a == in->dst && g->nuse[in->dst] == 1 && g->ndef[in->dst] == 1
                && (in->sub == AV_EQ || in->sub == AV_NE) && av_isint_(f->vals[in->a].type)
                && yb->kind == V_INT && !yb->imm) {   // x == 0: cbz, x != 0: cbnz
            g->A->cbz = in->a;
            g->A->cbzne = in->sub == AV_NE;
            break;
        }
        i32 cc = av_agencmp_(g, in);
        if (nx && nx->op == O_BR && nx->a == in->dst && g->nuse[in->dst] == 1 && g->ndef[in->dst] == 1) {
            g->fused = 1;
            g->fop = cc;
            break;
        }
        if (nx && nx->op == O_SELECT && nx->idx == in->dst && g->nuse[in->dst] == 1
                && g->ndef[in->dst] == 1 && !(g->dead && g->dead[i + 1])) {
            g->fusedsel = 1;
            g->fop = cc;
            break;
        }
        i32 r = av_adreg_(g, in->dst, A_T0);
        av_acset_(g, r, cc);
        av_asti_(g, in->dst, r);
    } break;
    case O_CAST:  av_agencast_(g, in); break;
    case O_LOAD:  av_agenload_(g, in); break;
    case O_STORE: av_agenstore_(g, in); break;
    case O_COPYMEM: {
        i64 sd, dd;
        i32 sb = av_avaddr_(g, in->b, 0, &sd);
        if (sb == A_AT) { av_amov_(g, A_T2, A_AT); sb = A_T2; }
        i32 db = av_avaddr_(g, in->a, 0, &dd);
        av_amemcpy_(g, db, dd, sb, sd, av_ti_(m, in->type)->size);
    } break;
    case O_ALLOCA: {
        av_aldi_(g, A_T0, in->a);
        av_aaddi_(g, 1, 0, 0, A_T0, A_T0, 15, 0);
        u32 enc;
        av_abitmask_(~(u64)15, 1, &enc);
        av_alogi_(g, 1, 0, A_T0, A_T0, enc);
        av_aaddx_(g, 1, 0, A_SP, A_SP, A_T0, 3, 0);   // sub sp, sp, x16
        av_amovsp_(g, A_T0, A_SP);
        av_asti_(g, in->dst, A_T0);
    } break;
    case O_CALL: av_agencall_(g, in, i); break;
    case O_SPSAVE:
        if (!in->sub) {
            av_amovsp_(g, A_T0, A_SP);
        } else {
            av_amov_(g, A_T0, A_FP);
            for (i64 k = 0; k < in->imm; k++) av_amem_(g, 1, 8, A_T0, A_T0, 0);
            if (in->sub == 2) av_amem_(g, 1, 8, A_T0, A_T0, 8);
        }
        av_asti_(g, in->dst, A_T0);
        break;
    case O_SPRESTORE:
        av_aldi_(g, A_T0, in->a);
        av_amovsp_(g, A_SP, A_T0);
        break;
    case O_ASM:
        av_cgerr_(g, i, "inline assembly is not supported on aarch64");
        break;
    case O_ATOMIC:  av_agenatomic_(g, in); break;
    case O_VASTART: av_agenvastart_(g, in); break;
    case O_VAARG:   av_agenvaarg_(g, in); break;
    case O_JMP:     av_ajump_(g, g->lblk[in->imm]); break;
    case O_BR: {
        i32 tb = g->lblk[in->b], fb = g->lblk[in->imm];
        if (g->fused) {
            g->fused = 0;
            if (g->blk[g->cur].next == tb) {
                av_abcc_(g, g->fop ^ 1, fb);
            } else {
                av_abcc_(g, g->fop, tb);
                av_ajump_(g, fb);
            }
            break;
        }
        i32 cv = in->a;
        b32 ne = 1;   // taken on a nonzero value
        if (g->A->cbz) {
            cv = g->A->cbz;
            ne = g->A->cbzne;
            g->A->cbz = 0;
        }
        av_value *c = &f->vals[cv];
        b32 weak = c->kind == V_SYM && ((m->syms[c->ref].flags & AV_WEAK) && m->syms[c->ref].kind == SK_UNDEF);
        if (c->kind == V_INT || (c->kind == V_SYM && !weak) || c->kind == V_SLOT) {
            av_ajump_(g, (c->kind != V_INT || c->imm) == ne ? tb : fb);
            break;
        }
        b32 sf = av_ais64_(c->type);
        i32 r = av_areg_(g, cv, A_T0);
        u32 cbz = 0x34000000u | (u32)sf << 31 | AR(r), cbnz = cbz | 1u << 24;
        if (g->blk[g->cur].next == tb) {
            av_abr_(g, ne ? cbz : cbnz, fb);
        } else {
            av_abr_(g, ne ? cbnz : cbz, tb);
            av_ajump_(g, fb);
        }
    } break;
    case O_SWITCH: av_agenswitch_(g, in); break;
    case O_RET:    av_agenret_(g, in); break;
    case O_UNREACH:
        av_a4_(g, 0xd4207d00u);   // brk #1000
        break;
    }
}

// Move incoming parameters to where the allocator put them.
static void av_agenparams_(av_cg *g)
{
    av_fn *f = g->f;
    av_module *m = g->m;
    av_acg *A = g->A;
    if (f->variadic) {
        for (i32 k = 0; k < 8; k++) av_afmem_(g, 0, 8, k, A->grsa + 8*k);
        for (i32 k = 0; k < 8; k++) av_afmem_(g, 0, 16, A_V0 + k, A->vrsa + 16*k);
    }
    if (g->retmem) av_afmem_(g, 0, 8, 8, g->sretoff);
    // aggregates first: they read argument registers the moves may take
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        av_aarg *pa = &A->pa[p];
        av_type t = f->vals[v].type;
        if (!av_isagg_(t) || (pa->mem && !pa->ref) || pa->c.kind == AC_NONE) continue;
        i64 d;
        i32 b = av_afb_(g, av_aslotoff_(g, v), &d);
        if (pa->ref) {
            i32 src = pa->reg[0];
            if (pa->mem) {
                av_afmem_(g, 1, 8, A_T2, 16 + pa->stk);
                src = A_T2;
            }
            av_amemcpy_(g, b, d, src, 0, av_ti_(m, t)->size);
            continue;
        }
        for (i32 k = 0; k < pa->n; k++) {
            if (pa->reg[k] >= 32) av_amem_(g, 0, pa->c.esize, pa->reg[k], b, d + (i64)k*pa->c.esize);
            else av_amem_(g, 0, 8, pa->reg[k], b, d + 8*k);
        }
    }
    i32 md[40], ms[40], nm = 0;
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        av_aarg *pa = &A->pa[p];
        av_type t = f->vals[v].type;
        if (av_isagg_(t) || pa->mem || !av_hasloc_(g, v)) continue;
        if (g->reg[v] < 0) {
            if (pa->reg[0] >= 32) av_afmem_(g, 0, t == AV_F64 ? 8 : 4, pa->reg[0], g->spill[v]);
            else av_afmem_(g, 0, 8, pa->reg[0], g->spill[v]);
            continue;
        }
        md[nm] = g->reg[v];
        ms[nm++] = pa->reg[0];
    }
    av_apmove_(g, md, ms, nm);
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        av_aarg *pa = &A->pa[p];
        av_type t = f->vals[v].type;
        if (av_isagg_(t) || !pa->mem || !av_hasloc_(g, v)) continue;
        if (av_isflt_(t)) {
            i32 r = g->reg[v] >= 32 ? g->reg[v] : A_F0;
            av_afmem_(g, 1, t == AV_F64 ? 8 : 4, r, 16 + pa->stk);
            av_astf_(g, v, r);
        } else {
            i32 r = g->reg[v] >= 0 && g->reg[v] < 32 ? g->reg[v] : A_T0;
            av_afmem_(g, 1, 8, r, 16 + pa->stk);
            av_asti_(g, v, r);
        }
    }
    for (i32 p = 0; p < f->nparams; p++) {   // the bits above a small value are not set by the caller
        i32 v = f->params[p];
        av_type t = f->vals[v].type;
        if (!av_issmall_(t) || !av_hasloc_(g, v)) continue;
        if (g->reg[v] >= 0) av_acanon_(g, g->reg[v], t);
        else {
            av_afmem_(g, 1, 8, A_T0, g->spill[v]);
            av_acanon_(g, A_T0, t);
            av_afmem_(g, 0, 8, A_T0, g->spill[v]);
        }
    }
}

static void av_aparamabi_(av_cg *g)
{
    av_fn *f = g->f;
    av_module *m = g->m;
    av_acg *A = g->A;
    A->pa = NEW(m, f->nparams + 1, av_aarg);
    g->pabi = NEW(m, f->nparams + 1, av_pabi);
    av_acls rc = f->ret != AV_VOID ? av_aclassify_(m, f->ret) : (av_acls){AC_NONE, 0, 0, 0};
    g->retmem = av_isagg_(f->ret) && rc.kind == AC_REF;
    av_anext nx = {0, 0, 0};
    for (i32 p = 0; p < f->nparams; p++) {
        i32 v = f->params[p];
        av_aarg *pa = &A->pa[p];
        av_pabi *pb = &g->pabi[p];
        pb->reg[0] = pb->reg[1] = -1;
        if (f->vals[v].flags & VF_CHAIN) {
            av_zero_(pa, (iz)sizeof(*pa));
            pa->n = 1;
            pa->reg[0] = A_CHAIN;
            pa->c.kind = AC_INT;
            pb->reg[0] = A_CHAIN;
            continue;
        }
        *pa = av_aplace_(m, f->vals[v].type, &nx);
        pb->mem = pa->mem;
        pb->stk = pa->stk;
        pb->reg[0] = pa->reg[0];
        if (av_isagg_(f->vals[v].type) && pa->mem && !pa->ref) {
            f->slots[f->vals[v].ref].off = (i32)(16 + pa->stk);
            pb->mem = 1;
        } else if (av_isagg_(f->vals[v].type)) {
            pb->mem = 0;   // a slot of this frame
        }
    }
    A->named = nx;
}

// The frame below x29: saved registers, the varargs save areas, the
// hidden result pointer, spills and stack objects.
static void av_aframe_(av_cg *g)
{
    av_fn *f = g->f;
    av_acg *A = g->A;
    i64 off = 0;
    av_dfn *df = g->dfn;
    df->ncs = 0;
    for (i32 r = 0; r < 64; r++) {
        if (!(g->usedcs & ((u64)1 << r))) continue;
        off += 8;
        df->csreg[df->ncs] = (u8)r;
        df->csoff[df->ncs++] = (i32)-off;
    }
    if (f->variadic) {
        off = (off + 192 + 15) & -16;
        A->grsa = (i32)-off;
        A->vrsa = A->grsa + 64;
    }
    if (g->retmem) {
        off += 8;
        g->sretoff = (i32)-off;
    }
    for (i32 v = 0; v < f->nvals; v++) {
        if (g->xsave && g->xsave[v]) {
            off += 8;
            g->xslot[v] = (i32)-off;
        }
        if (g->spill[v]) {
            off += 8;
            g->spill[v] = (i32)-off;
        }
    }
    for (i32 s = 0; s < f->nslots; s++) {
        av_slot *sl = &f->slots[s];
        if (sl->gone) continue;
        if (sl->param) {
            av_aarg *pa = &A->pa[sl->param - 1];
            if (pa->mem && !pa->ref) continue;
        }
        off = (off + sl->size + sl->align - 1) & -(i64)sl->align;
        if (off > 0x7fff0000) {
            av_cgerr_(g, -1, "stack frame too large");
            off = 0;
        }
        sl->off = (i32)-off;
    }
    g->frame = (i32)((off + 15) & -16);
}

static i32 av_adwreg_(i32 r) { return r < 32 ? r : 64 + r - 32; }

// Save (load) the callee-saved registers below x29: pairs of one kind by
// stp (ldp), at x29 - 8(k+2) and x29 - 8(k+1)
static void av_acsregs_(av_cg *g, b32 load)
{
    av_dfn *df = g->dfn;
    for (i32 k = 0; k < df->ncs; k++) {
        i32 r = df->csreg[k], r2 = k + 1 < df->ncs ? df->csreg[k + 1] : -1;
        if (r2 >= 0 && (r >= 32) == (r2 >= 32) && df->csoff[k + 1] == df->csoff[k] - 8 && df->csoff[k + 1] >= -512) {
            u32 op = (r >= 32 ? 0x6d000000u : 0xa9000000u) | (u32)load << 22;
            av_a4_(g, op | ((u32)(df->csoff[k + 1] / 8) & 0x7f) << 15 | AR(r) << 10 | AR(A_FP) << 5 | AR(r2));
            k++;
            continue;
        }
        av_amem_(g, load, 8, r, A_FP, df->csoff[k]);
    }
}

// Restore the saved registers and the caller's frame.
static void av_aepilogue_(av_cg *g)
{
    av_dfn *df = g->dfn;
    if (df->leaf) return;
    av_acsregs_(g, 1);
    if (g->frame || g->A->dynsp) av_amovsp_(g, A_SP, A_FP);
    av_a4_(g, 0xa8c17bfdu);   // ldp x29, x30, [sp], #16
}

static void av_dbgvars_(av_cg *g, iz start);

static void av_agenfn_(av_out *out, av_fn *f)
{
    av_module *m = out->m;
    av_cg cg = {0};
    av_acg A = {0};
    av_cg *g = &cg;
    g->m = m;
    g->f = f;
    g->out = out;
    g->A = &A;
    g->regs = &av_a64regs_;
    av_osec *text = &out->o.secs[out->stext];
    g->a.m = m;
    g->a.b = &text->b;
    g->a.sec = text;
    b32 bad = f->ret == AV_F80;
    for (i32 v = 0; v < f->nvals && !bad; v++) bad = f->vals[v].type == AV_F80;
    if (bad) {
        av_cgerr_(g, -1, "long double (AV_F80) is not supported on aarch64");
        return;
    }
    if (f->hasasm) {
        av_cgerr_(g, -1, "inline assembly is not supported on aarch64");
        return;
    }
    if (f->optimized && !f->rotated && av_optstop_ > 6 && !(av_optbits_ & 1024)) {
        f->rotated = 1;
        av_orotate_(m, f);
    }
    if (f->optimized && m->opt >= 2 && !(av_optbits_ & 8192)) av_taildup_(m, f);
    if (f->optimized && !(av_optbits_ & 8192)) av_sinkcmps_(m, f);
    for (i32 i = 0; i < f->nins; i++) {
        u8 op = f->ins[i].op;
        if (op == O_ALLOCA || op == O_SPRESTORE) A.dynsp = 1;
    }
    if (!av_blocks_(g)) return;
    av_liveness_(g);
    av_aparamabi_(g);
    av_regalloc_(g);

    av_dfn *df = PUSH(m, out->fns, out->nfns, out->cfns);
    g->dfn = df;
    av_aframe_(g);
    while (text->b.len & 15) av_a4_(g, 0xd503201fu);   // nop
    iz start = text->b.len;
    if (out->debug && m->opt) g->ioff = NEW(m, f->nins + 1, iz);
    df->sym   = out->symmap[f->sym];
    df->name  = m->syms[f->sym].name;
    df->start = start;
    df->line  = f->declline;
    df->file  = f->declfile;
    df->ret   = f->ret;
    df->retdt = f->retdt;
    df->global = !(m->syms[f->sym].flags & AV_STATIC);
    if (out->debug && f->declline) {
        av_row *r = PUSH(m, out->rows, out->nrows, out->crows);
        r->off  = start;
        r->file = f->declfile;
        r->line = f->declline;
    }
    // no frame record: nothing in memory, no calls, nothing that needs x30
    df->leaf = !g->frame && !df->ncs && !f->variadic && !g->retmem && !f->hasframe && !A.dynsp;
    for (i32 p = 0; p < f->nparams && df->leaf; p++) df->leaf = !A.pa[p].mem;
    for (i32 i = 0; i < f->nins && df->leaf; i++) {
        av_ins *in = &f->ins[i];
        switch (in->op) {
        case O_CALL: case O_ALLOCA: case O_VASTART: case O_VAARG: case O_SPSAVE: case O_SPRESTORE:
        case O_ATOMIC:
            df->leaf = 0;
            break;
        }
    }
    for (i32 v = 0; v < f->nvals && df->leaf; v++) {
        av_value *x = &f->vals[v];
        if (x->kind == V_SYM && (m->syms[x->ref].flags & AV_TLS)) df->leaf = 0;
    }
    if (!df->leaf) {
        av_a4_(g, 0xa9bf7bfdu);   // stp x29, x30, [sp, #-16]!
        df->cfi_push = av_apc_(g) - start;
        av_amovsp_(g, A_FP, A_SP);
        df->cfi_mov = av_apc_(g) - start;
        if (g->frame) av_aaddk_(g, 1, A_SP, A_SP, -(i64)g->frame);
        av_acsregs_(g, 0);
    }
    df->cfi_saves = av_apc_(g) - start;
    av_agenparams_(g);
    if (out->debug) {
        av_row *r = PUSH(m, out->rows, out->nrows, out->crows);
        i32 line = f->declline, file = f->declfile;
        for (i32 i = 0; i < f->nins; i++) {
            if (f->ins[i].line) {
                line = f->ins[i].line;
                file = f->ins[i].file;
                break;
            }
        }
        r->off  = av_apc_(g);
        r->file = file;
        r->line = line;
        r->pe   = 1;
        g->lastline = line;
        g->lastfile = file;
    }
    iz *boff = NEW(m, g->nblk + 1, iz);
    i32 *fwd = NEW(m, g->nblk + 1, i32);   // a block whose code is one b: its target
    for (i32 k = 0; k <= g->nblk; k++) fwd[k] = -1;
    for (i32 k = 0; k < g->nblk; k++) {
        av_blk *b = &g->blk[k];
        if (!b->reach) continue;
        g->cur = k;
        boff[k] = av_apc_(g);
        i32 fix0 = g->nfix;
        for (i32 i = b->first; i <= b->last; i++) {
            if (g->ioff) g->ioff[i] = av_apc_(g);
            av_agenins_(g, i);
        }
        if (b->falls && b->next < 0 && k == g->nblk - 1) {
            // falls off the end of a void function: into the epilogue
        } else if (b->falls && k + 1 < g->nblk && g->blk[k].next != k + 1) {
            av_ajump_(g, k + 1);
        }
        if (av_apc_(g) - boff[k] == 4 && g->nfix == fix0 + 1 && g->fix[fix0].at == boff[k]
                && !g->fix[fix0].base && (av_rd_(g->a.b->data + boff[k], 4) & 0xfc000000u) == 0x14000000u) {
            fwd[k] = g->fix[fix0].blk;
        }
    }
    boff[g->nblk] = av_apc_(g);
    if (g->ioff) g->ioff[f->nins] = av_apc_(g);
    for (i32 i = 0; i < g->nfix; i++) {   // jumps to a jump go straight to its target
        av_cgfix *fx = &g->fix[i];
        for (i32 k = 0; k < 8 && fwd[fx->blk] >= 0 && fwd[fx->blk] != fx->blk; k++) fx->blk = fwd[fx->blk];
    }
    av_aepilogue_(g);
    df->cfi_ret = av_apc_(g) - start;
    av_a4_(g, 0xd65f03c0u);   // ret
    for (i32 i = 0; i < g->nfix; i++) {
        av_cgfix *fx = &g->fix[i];
        if (fx->base) av_wr_(g->a.b->data + fx->at, (u64)(boff[fx->blk] - fx->base), 4);
        else if (!av_apatch_(g, fx->at, boff[fx->blk])) av_cgerr_(g, -1, "function too large for its branches");
    }
    df->end = av_apc_(g);
    out->o.syms[df->sym].value = start;
    out->o.syms[df->sym].size  = df->end - start;
    av_dbgvars_(g, start);
}

static void av_acfaadv_(av_module *m, av_buf *b, iz delta)
{
    delta /= 4;
    if (delta <= 0) return;
    if (delta < 64) av_put1_(m, b, 0x40 | delta);
    else if (delta < 256) { av_put1_(m, b, 0x02); av_put1_(m, b, delta); }
    else if (delta < 65536) { av_put1_(m, b, 0x03); av_putle_(m, b, (u64)delta, 2); }
    else { av_put1_(m, b, 0x04); av_putle_(m, b, (u64)delta, 4); }
}

static void av_aehframe_(av_out *out)
{
    av_module *m = out->m;
    av_osec *s = &out->o.secs[out->sehframe];
    av_buf *b = &s->b;
    // CIE: code alignment 4, data alignment -8, return address x30; the
    // CFA is sp at entry
    av_putle_(m, b, 0, 4);
    av_putle_(m, b, 0, 4);
    av_put1_(m, b, 1);
    av_putstr_(m, b, S("zR"));
    av_put1_(m, b, 0);
    av_putuleb_(m, b, 4);
    av_putsleb_(m, b, -8);
    av_putuleb_(m, b, 30);
    av_putuleb_(m, b, 1);
    av_put1_(m, b, 0x1b);
    av_put1_(m, b, 0x0c); av_putuleb_(m, b, 31); av_putuleb_(m, b, 0);
    while (b->len % 8) av_put1_(m, b, 0);
    b->data[0] = (u8)(b->len - 4);
    i32 textsym = out->o.secs[out->stext].sym;
    for (i32 i = 0; i < out->nfns; i++) {
        av_dfn *df = &out->fns[i];
        iz at = b->len;
        av_putle_(m, b, 0, 4);
        av_putle_(m, b, (u64)(b->len), 4);   // CIE pointer: back to offset 0
        av_addrel_(m, s, b->len, R_AARCH64_PREL32, textsym, df->start);
        av_putle_(m, b, 0, 4);
        av_putle_(m, b, (u64)(df->end - df->start), 4);
        av_putuleb_(m, b, 0);
        if (!df->leaf) {
            av_acfaadv_(m, b, df->cfi_push);
            av_put1_(m, b, 0x0e); av_putuleb_(m, b, 16);               // def_cfa_offset 16
            av_put1_(m, b, 0x80 | 29); av_putuleb_(m, b, 2);           // x29 at cfa-16
            av_put1_(m, b, 0x80 | 30); av_putuleb_(m, b, 1);           // x30 at cfa-8
            av_acfaadv_(m, b, df->cfi_mov - df->cfi_push);
            av_put1_(m, b, 0x0d); av_putuleb_(m, b, 29);               // def_cfa_register x29
            av_acfaadv_(m, b, df->cfi_saves - df->cfi_mov);
            for (i32 k = 0; k < df->ncs; k++) {
                av_put1_(m, b, 0x05);                                   // offset_extended
                av_putuleb_(m, b, (u64)av_adwreg_(df->csreg[k]));
                av_putuleb_(m, b, (u64)((16 - df->csoff[k]) / 8));
            }
            av_acfaadv_(m, b, df->cfi_ret - df->cfi_saves);
            av_put1_(m, b, 0x0c); av_putuleb_(m, b, 31); av_putuleb_(m, b, 0);   // def_cfa sp, 0
        }
        while ((b->len - at) % 8) av_put1_(m, b, 0);
        u64 len = (u64)(b->len - at - 4);
        for (i32 k = 0; k < 4; k++) b->data[at + k] = (u8)(len >> (8*k));
    }
}

// ----------------------------------------------------------------------
// Module compilation
// ----------------------------------------------------------------------


static void av_cfaadv_(av_module *m, av_buf *b, iz delta)
{
    if (delta <= 0) return;
    if (delta < 64) av_put1_(m, b, 0x40 | delta);
    else if (delta < 256) { av_put1_(m, b, 0x02); av_put1_(m, b, delta); }
    else if (delta < 65536) { av_put1_(m, b, 0x03); av_putle_(m, b, (u64)delta, 2); }
    else { av_put1_(m, b, 0x04); av_putle_(m, b, (u64)delta, 4); }
}

static i32 av_secsym_(av_out *out, i32 sec);

// Win64 unwind information: an UNWIND_INFO in .xdata for each function
// (its codes in reverse order) and a RUNTIME_FUNCTION in .pdata
static void av_wunwind_(av_out *out)
{
    av_module *m = out->m;
    av_obj *o = &out->o;
    i32 sx = av_addsec_(m, o, ".xdata", SHT_PROGBITS, SHF_ALLOC, 4);
    i32 sp = av_addsec_(m, o, ".pdata", SHT_PROGBITS, SHF_ALLOC, 4);
    av_secsym_(out, sx);
    av_secsym_(out, sp);
    i32 textsym = o->secs[out->stext].sym, xsym = o->secs[sx].sym;
    for (i32 i = 0; i < out->nfns; i++) {
        av_dfn *df = &out->fns[i];
        av_buf *x = &o->secs[sx].b;
        iz at = x->len;
        u8 slot[24*6];
        i32 ns = 0;
        for (i32 k = df->nuw - 1; k >= 0; k--) {
            u8 op = df->uw[k].op, info = df->uw[k].info;
            u32 e = df->uw[k].extra;
            slot[ns++] = df->uw[k].off;
            slot[ns++] = (u8)(op | info << 4);
            if (op == UWOP_SAVE_NONVOL || op == UWOP_SAVE_XMM128 || (op == UWOP_ALLOC_LARGE && !info)) {
                slot[ns++] = (u8)e;
                slot[ns++] = (u8)(e >> 8);
            } else if (op == UWOP_ALLOC_LARGE) {
                for (i32 b = 0; b < 4; b++) slot[ns++] = (u8)(e >> 8*b);
            }
        }
        av_put1_(m, x, 1);   // version 1, no handler
        av_put1_(m, x, df->uwprolog);
        av_put1_(m, x, ns / 2);
        av_put1_(m, x, df->nuw ? (u8)(RBP | df->uwfo << 4) : 0);
        av_put_(m, x, slot, ns);
        while (x->len & 3) av_put1_(m, x, 0);
        av_buf *p = &o->secs[sp].b;
        av_addrel_(m, &o->secs[sp], p->len, R_W_ADDR32NB, textsym, df->start);
        av_putle_(m, p, 0, 4);
        av_addrel_(m, &o->secs[sp], p->len, R_W_ADDR32NB, textsym, df->end);
        av_putle_(m, p, 0, 4);
        av_addrel_(m, &o->secs[sp], p->len, R_W_ADDR32NB, xsym, at);
        av_putle_(m, p, 0, 4);
    }
}

static void av_ehframe_(av_out *out)
{
    if (av_win_(out->m)) {
        av_wunwind_(out);
        return;
    }
    if (out->m->target == AV_AARCH64) {
        av_aehframe_(out);
        return;
    }
    av_module *m = out->m;
    av_osec *s = &out->o.secs[out->sehframe];
    av_buf *b = &s->b;
    // CIE
    av_putle_(m, b, 0, 4);
    av_putle_(m, b, 0, 4);
    av_put1_(m, b, 1);
    av_putstr_(m, b, S("zR"));
    av_put1_(m, b, 0);
    av_putuleb_(m, b, 1);
    av_putsleb_(m, b, -8);
    av_putuleb_(m, b, 16);
    av_putuleb_(m, b, 1);
    av_put1_(m, b, 0x1b);
    av_put1_(m, b, 0x0c); av_put1_(m, b, 7); av_put1_(m, b, 8);
    av_put1_(m, b, 0x90); av_put1_(m, b, 1);
    while (b->len % 8) av_put1_(m, b, 0);
    av_putle_(m, b, 0, 0);
    b->data[0] = (u8)(b->len - 4);
    i32 textsym = out->o.secs[out->stext].sym;
    for (i32 i = 0; i < out->nfns; i++) {
        av_dfn *df = &out->fns[i];
        iz at = b->len;
        av_putle_(m, b, 0, 4);
        av_putle_(m, b, (u64)(b->len), 4);   // CIE pointer: back to offset 0
        av_addrel_(m, s, b->len, R_X86_64_PC32, textsym, df->start);
        av_putle_(m, b, 0, 4);
        av_putle_(m, b, (u64)(df->end - df->start), 4);
        av_putuleb_(m, b, 0);
        if (df->leaf) goto pad;   // the CIE's rule holds throughout
        if (df->fpo) {   // rsp-based: the CFA moves with rsp
            av_cfaadv_(m, b, df->cfi_push);
            av_put1_(m, b, 0x0e); av_putuleb_(m, b, (u64)df->cfabase);
            av_cfaadv_(m, b, df->cfi_saves - df->cfi_push);
            for (i32 k = 0; k < df->ncs; k++) {
                av_put1_(m, b, 0x80 | av_dwreg_[df->csreg[k]]);
                av_putuleb_(m, b, (u64)((16 - df->csoff[k]) / 8));
            }
            iz at2 = df->cfi_saves;
            for (i32 k = 0; k < df->ncfa; k++) {
                av_cfaadv_(m, b, df->cfapc[k] - at2);
                at2 = df->cfapc[k];
                av_put1_(m, b, 0x0e); av_putuleb_(m, b, (u64)df->cfaoff[k]);
            }
            av_cfaadv_(m, b, df->cfi_ret - at2);
            av_put1_(m, b, 0x0e); av_putuleb_(m, b, 8);
            goto pad;
        }
        av_cfaadv_(m, b, df->cfi_push);
        av_put1_(m, b, 0x0e); av_putuleb_(m, b, 16);
        av_put1_(m, b, 0x86); av_putuleb_(m, b, 2);
        av_cfaadv_(m, b, df->cfi_mov - df->cfi_push);
        av_put1_(m, b, 0x0d); av_putuleb_(m, b, 6);
        av_cfaadv_(m, b, df->cfi_saves - df->cfi_mov);
        for (i32 k = 0; k < df->ncs; k++) {
            av_put1_(m, b, 0x80 | av_dwreg_[df->csreg[k]]);
            av_putuleb_(m, b, (u64)((16 - df->csoff[k]) / 8));
        }
        av_cfaadv_(m, b, df->cfi_ret - df->cfi_saves);
        av_put1_(m, b, 0x0c); av_putuleb_(m, b, 7); av_putuleb_(m, b, 8);
    pad:
        while ((b->len - at) % 8) av_put1_(m, b, 0);
        u64 len = (u64)(b->len - at - 4);
        for (i32 k = 0; k < 4; k++) b->data[at + k] = (u8)(len >> (8*k));
    }
}

enum {
    DW_TAG_array_type = 0x01, DW_TAG_formal_parameter = 0x05, DW_TAG_member = 0x0d,
    DW_TAG_pointer_type = 0x0f, DW_TAG_compile_unit = 0x11, DW_TAG_structure_type = 0x13,
    DW_TAG_union_type = 0x17, DW_TAG_subrange_type = 0x21, DW_TAG_base_type = 0x24,
    DW_TAG_subprogram = 0x2e, DW_TAG_variable = 0x34,
    DW_AT_location = 0x02, DW_AT_name = 0x03, DW_AT_byte_size = 0x0b,
    DW_AT_stmt_list = 0x10, DW_AT_low_pc = 0x11, DW_AT_high_pc = 0x12,
    DW_AT_language = 0x13, DW_AT_producer = 0x25, DW_AT_count = 0x37,
    DW_AT_data_member_location = 0x38, DW_AT_decl_file = 0x3a,
    DW_AT_decl_line = 0x3b, DW_AT_encoding = 0x3e, DW_AT_external = 0x3f,
    DW_AT_frame_base = 0x40, DW_AT_type = 0x49,
    DW_FORM_addr = 0x01, DW_FORM_data1 = 0x0b, DW_FORM_data2 = 0x05,
    DW_FORM_data8 = 0x07, DW_FORM_string = 0x08, DW_FORM_flag = 0x0c,
    DW_FORM_udata = 0x0f, DW_FORM_ref4 = 0x13, DW_FORM_sec_offset = 0x17,
    DW_FORM_exprloc = 0x18,
};

enum {
    AB_CU = 1, AB_FN, AB_FNVOID, AB_PARAM, AB_VAR, AB_BASE, AB_PTR, AB_STRUCT,
    AB_MEMBER, AB_UNION, AB_ARRAY, AB_RANGE, AB_OPAQUE, AB_PTRT, AB_DSTRUCT, AB_DUNION,
    AB_DMEMBER, AB_BMEMBER, AB_TYPEDEF, AB_RANGE0, AB_GVAR, AB_PARAML, AB_VARL,
};

static void av_abbrev_(av_module *m, av_buf *b, i32 code, i32 tag, b32 children, ...)
{
    va_list ap;
    va_start(ap, children);
    av_putuleb_(m, b, (u64)code);
    av_putuleb_(m, b, (u64)tag);
    av_put1_(m, b, children);
    for (;;) {
        i32 at = va_arg(ap, int);
        if (!at) break;
        i32 form = va_arg(ap, int);
        av_putuleb_(m, b, (u64)at);
        av_putuleb_(m, b, (u64)form);
    }
    av_put1_(m, b, 0);
    av_put1_(m, b, 0);
    va_end(ap);
}

static void av_dwtype_(av_out *out, av_buf *b, av_type t);

static void av_dwtypes_(av_out *out, av_buf *b, av_type t)
{
    av_module *m = out->m;
    if (t <= AV_VOID || t >= m->ntypes || m->types[t].dwarf) return;
    av_tinfo *ti = &m->types[t];
    if (ti->kind == TK_STRUCT || ti->kind == TK_UNION) {
        for (i32 i = 0; i < ti->nfields; i++) av_dwtypes_(out, b, ti->ftype[i]);
    } else if (ti->kind == TK_ARRAY) {
        av_dwtypes_(out, b, ti->elem);
    }
    av_dwtype_(out, b, t);
}

static void av_dwtype_(av_out *out, av_buf *b, av_type t)
{
    av_module *m = out->m;
    av_tinfo *ti = &m->types[t];
    ti->dwarf = (i32)(b->len);
    if (t == AV_F80) {
        av_putuleb_(m, b, AB_BASE);
        av_putstr_(m, b, S("f80"));
        av_put1_(m, b, 0);
        av_put1_(m, b, 4);
        av_put1_(m, b, 16);
        return;
    }
    if (t < AV_VALIST) {
        static char const *names[] = {
            "", "i8", "u8", "i16", "u16", "i32", "i64", "ptr", "f32", "f64",
        };
        if (t == AV_PTR) {
            av_putuleb_(m, b, AB_PTR);
            av_put1_(m, b, 8);
            return;
        }
        av_putuleb_(m, b, AB_BASE);
        av_putstr_(m, b, av_cstr_(names[t]));
        av_put1_(m, b, 0);
        u8 enc = av_isflt_(t) ? 4 : (t == AV_U8 || t == AV_U16) ? 8 : 5;
        av_put1_(m, b, enc);
        av_put1_(m, b, ti->size);
        return;
    }
    switch (ti->kind) {
    case TK_STRUCT: case TK_UNION:
        av_putuleb_(m, b, ti->kind == TK_STRUCT ? AB_STRUCT : AB_UNION);
        av_putuleb_(m, b, (u64)ti->size);
        for (i32 i = 0; i < ti->nfields; i++) {
            av_putuleb_(m, b, AB_MEMBER);
            av_fmt_(m, b, "f%d", i);
            av_put1_(m, b, 0);
            av_putle_(m, b, (u64)m->types[ti->ftype[i]].dwarf, 4);
            av_putuleb_(m, b, (u64)ti->foff[i]);
        }
        av_put1_(m, b, 0);
        break;
    case TK_ARRAY:
        av_putuleb_(m, b, AB_ARRAY);
        av_putle_(m, b, (u64)m->types[ti->elem].dwarf, 4);
        av_putuleb_(m, b, AB_RANGE);
        av_putuleb_(m, b, (u64)ti->count);
        av_put1_(m, b, 0);
        break;
    default:
        av_putuleb_(m, b, AB_OPAQUE);
        av_putuleb_(m, b, (u64)ti->size);
        break;
    }
}

static void av_debuginfo_(av_out *out, i32 sinfo, i32 sabbrev, i32 sline, i32 sloc)
{
    av_module *m = out->m;
    av_obj *o = &out->o;
    // abbreviations
    av_buf *ab = &o->secs[sabbrev].b;
    av_abbrev_(m, ab, AB_CU, DW_TAG_compile_unit, 1,
               DW_AT_producer, DW_FORM_string, DW_AT_language, DW_FORM_data2,
               DW_AT_name, DW_FORM_string, DW_AT_low_pc, DW_FORM_addr,
               DW_AT_high_pc, DW_FORM_data8, DW_AT_stmt_list, DW_FORM_sec_offset, 0);
    av_abbrev_(m, ab, AB_FN, DW_TAG_subprogram, 1,
               DW_AT_name, DW_FORM_string, DW_AT_decl_file, DW_FORM_udata,
               DW_AT_decl_line, DW_FORM_udata, DW_AT_type, DW_FORM_ref4,
               DW_AT_external, DW_FORM_flag, DW_AT_low_pc, DW_FORM_addr,
               DW_AT_high_pc, DW_FORM_data8, DW_AT_frame_base, DW_FORM_exprloc, 0);
    av_abbrev_(m, ab, AB_FNVOID, DW_TAG_subprogram, 1,
               DW_AT_name, DW_FORM_string, DW_AT_decl_file, DW_FORM_udata,
               DW_AT_decl_line, DW_FORM_udata,
               DW_AT_external, DW_FORM_flag, DW_AT_low_pc, DW_FORM_addr,
               DW_AT_high_pc, DW_FORM_data8, DW_AT_frame_base, DW_FORM_exprloc, 0);
    av_abbrev_(m, ab, AB_PARAM, DW_TAG_formal_parameter, 0, DW_AT_name, DW_FORM_string,
               DW_AT_type, DW_FORM_ref4, DW_AT_location, DW_FORM_exprloc, 0);
    av_abbrev_(m, ab, AB_VAR, DW_TAG_variable, 0, DW_AT_name, DW_FORM_string,
               DW_AT_type, DW_FORM_ref4, DW_AT_location, DW_FORM_exprloc, 0);
    av_abbrev_(m, ab, AB_PARAML, DW_TAG_formal_parameter, 0, DW_AT_name, DW_FORM_string,
               DW_AT_type, DW_FORM_ref4, DW_AT_location, DW_FORM_sec_offset, 0);
    av_abbrev_(m, ab, AB_VARL, DW_TAG_variable, 0, DW_AT_name, DW_FORM_string,
               DW_AT_type, DW_FORM_ref4, DW_AT_location, DW_FORM_sec_offset, 0);
    av_abbrev_(m, ab, AB_BASE, DW_TAG_base_type, 0, DW_AT_name, DW_FORM_string,
               DW_AT_encoding, DW_FORM_data1, DW_AT_byte_size, DW_FORM_data1, 0);
    av_abbrev_(m, ab, AB_PTR, DW_TAG_pointer_type, 0, DW_AT_byte_size, DW_FORM_data1, 0);
    av_abbrev_(m, ab, AB_STRUCT, DW_TAG_structure_type, 1, DW_AT_byte_size, DW_FORM_udata, 0);
    av_abbrev_(m, ab, AB_MEMBER, DW_TAG_member, 0, DW_AT_name, DW_FORM_string,
               DW_AT_type, DW_FORM_ref4, DW_AT_data_member_location, DW_FORM_udata, 0);
    av_abbrev_(m, ab, AB_UNION, DW_TAG_union_type, 1, DW_AT_byte_size, DW_FORM_udata, 0);
    av_abbrev_(m, ab, AB_ARRAY, DW_TAG_array_type, 1, DW_AT_type, DW_FORM_ref4, 0);
    av_abbrev_(m, ab, AB_RANGE, DW_TAG_subrange_type, 0, DW_AT_count, DW_FORM_udata, 0);
    av_abbrev_(m, ab, AB_OPAQUE, DW_TAG_structure_type, 0, DW_AT_byte_size, DW_FORM_udata, 0);
    av_abbrev_(m, ab, AB_PTRT, DW_TAG_pointer_type, 0, DW_AT_byte_size, DW_FORM_data1,
               DW_AT_type, DW_FORM_ref4, 0);
    av_abbrev_(m, ab, AB_DSTRUCT, DW_TAG_structure_type, 1, DW_AT_name, DW_FORM_string,
               DW_AT_byte_size, DW_FORM_udata, 0);
    av_abbrev_(m, ab, AB_DUNION, DW_TAG_union_type, 1, DW_AT_name, DW_FORM_string,
               DW_AT_byte_size, DW_FORM_udata, 0);
    av_abbrev_(m, ab, AB_DMEMBER, DW_TAG_member, 0, DW_AT_name, DW_FORM_string,
               DW_AT_type, DW_FORM_ref4, DW_AT_data_member_location, DW_FORM_udata, 0);
    av_abbrev_(m, ab, AB_BMEMBER, DW_TAG_member, 0, DW_AT_name, DW_FORM_string,
               DW_AT_type, DW_FORM_ref4, 0x6b, DW_FORM_udata, 0x0d, DW_FORM_udata, 0);
    av_abbrev_(m, ab, AB_TYPEDEF, 0x16, 0, DW_AT_name, DW_FORM_string, DW_AT_type, DW_FORM_ref4, 0);
    av_abbrev_(m, ab, AB_RANGE0, DW_TAG_subrange_type, 0, 0);
    av_abbrev_(m, ab, AB_GVAR, DW_TAG_variable, 0, DW_AT_name, DW_FORM_string,
               DW_AT_type, DW_FORM_ref4, DW_AT_external, DW_FORM_flag,
               DW_AT_location, DW_FORM_exprloc, 0);
    av_put1_(m, ab, 0);

    i32 textsym = o->secs[out->stext].sym;
    iz textsize = o->secs[out->stext].b.len;

    // info
    av_osec *is = &o->secs[sinfo];
    av_buf *b = &is->b;
    av_putle_(m, b, 0, 4);
    av_putle_(m, b, 4, 2);
    av_addrel_(m, is, b->len, av_rabs32_(m), o->secs[sabbrev].sym, 0);
    av_putle_(m, b, 0, 4);
    av_put1_(m, b, 8);
    av_putuleb_(m, b, AB_CU);
    av_putstr_(m, b, S("anvil " ANVIL_VERSION));
    av_put1_(m, b, 0);
    av_putle_(m, b, 0x0c, 2);   // C99
    av_putstr_(m, b, m->files[0]);
    av_put1_(m, b, 0);
    av_addrel_(m, is, b->len, av_rabs64_(m), textsym, 0);
    av_putle_(m, b, 0, 8);
    av_putle_(m, b, (u64)textsize, 8);
    av_addrel_(m, is, b->len, av_rabs32_(m), o->secs[sline].sym, 0);
    av_putle_(m, b, 0, 4);
    for (i32 t = 0; t < m->ntypes; t++) m->types[t].dwarf = 0;
    for (av_type t = AV_I8; t <= AV_F64; t++) av_dwtypes_(out, b, t);
    av_dwtypes_(out, b, AV_F80);
    for (i32 i = 0; i < out->nfns; i++) {
        av_dfn *df = &out->fns[i];
        av_dwtypes_(out, b, df->ret);
        for (i32 k = 0; k < df->nvars; k++) av_dwtypes_(out, b, df->vars[k].type);
    }
    // debug types, with references patched once every one has its offset
    i32 nfix = 0;
    for (i32 d = 1; d < m->ndts; d++) nfix += m->dts[d].nfields;
    iz *fix = NEW(m, nfix + 2*(iz)m->ndts + 1, iz);
    av_dtype *fixdt = NEW(m, nfix + 2*(iz)m->ndts + 1, av_dtype);
    nfix = 0;
    #define DTREF(t) do { fix[nfix] = b->len; fixdt[nfix++] = (t); av_putle_(m, b, 0, 4); } while (0)
    for (i32 d = 1; d < m->ndts; d++) {
        struct av_dt *dt = &m->dts[d];
        dt->die = (i32)b->len;
        switch (dt->kind) {
        case DT_SCALAR: {
            av_putuleb_(m, b, AB_BASE);
            av_putstr_(m, b, dt->name);
            av_put1_(m, b, 0);
            u8 enc = av_isfp_(dt->type) ? 4 : (dt->type == AV_U8 || dt->type == AV_U16) ? 8 : 5;
            if (dt->type == AV_PTR) enc = 8;
            av_put1_(m, b, enc);
            av_put1_(m, b, m->types[dt->type].size);
        } break;
        case DT_PTR:
            if (!dt->target) {
                av_putuleb_(m, b, AB_PTR);
                av_put1_(m, b, 8);
            } else {
                av_putuleb_(m, b, AB_PTRT);
                av_put1_(m, b, 8);
                DTREF(dt->target);
            }
            break;
        case DT_ARRAY:
            av_putuleb_(m, b, AB_ARRAY);
            DTREF(dt->target);
            if (dt->count >= 0) {
                av_putuleb_(m, b, AB_RANGE);
                av_putuleb_(m, b, (u64)dt->count);
            } else {
                av_putuleb_(m, b, AB_RANGE0);
            }
            av_put1_(m, b, 0);
            break;
        case DT_RECORD:
            av_putuleb_(m, b, dt->isunion ? AB_DUNION : AB_DSTRUCT);
            av_putstr_(m, b, dt->name);
            av_put1_(m, b, 0);
            av_putuleb_(m, b, (u64)dt->count);
            for (i32 k = 0; k < dt->nfields; k++) {
                av_dtfield *fl = &dt->fields[k];
                av_putuleb_(m, b, fl->bits ? AB_BMEMBER : AB_DMEMBER);
                av_putstr_(m, b, fl->name);
                av_put1_(m, b, 0);
                DTREF(fl->dt);
                if (fl->bits) {
                    av_putuleb_(m, b, (u64)(fl->off*8 + fl->boff));
                    av_putuleb_(m, b, (u64)fl->bits);
                } else {
                    av_putuleb_(m, b, (u64)fl->off);
                }
            }
            av_put1_(m, b, 0);
            break;
        case DT_TYPEDEF:
            av_putuleb_(m, b, AB_TYPEDEF);
            av_putstr_(m, b, dt->name);
            av_put1_(m, b, 0);
            DTREF(dt->target);
            break;
        }
    }
    #undef DTREF
    for (i32 k = 0; k < nfix; k++) {
        u64 v = (u64)m->dts[fixdt[k]].die;
        for (i32 j = 0; j < 4; j++) b->data[fix[k] + j] = (u8)(v >> (8*j));
    }
    for (i32 g = 0; g < m->ndglobals; g++) {
        struct av_dglobal *dg = &m->dglobals[g];
        i32 os = out->symmap[dg->sym];
        if (os < 0 || m->syms[dg->sym].kind != SK_DATA) continue;
        av_putuleb_(m, b, AB_GVAR);
        av_putstr_(m, b, m->syms[dg->sym].name);
        av_put1_(m, b, 0);
        av_putle_(m, b, (u64)m->dts[dg->dt].die, 4);
        av_put1_(m, b, !(m->syms[dg->sym].flags & AV_STATIC));
        av_putuleb_(m, b, 9);
        av_put1_(m, b, 0x03);   // DW_OP_addr
        av_addrel_(m, is, b->len, av_rabs64_(m), os, 0);
        av_putle_(m, b, 0, 8);
    }
    for (i32 i = 0; i < out->nfns; i++) {
        av_dfn *df = &out->fns[i];
        b32 isvoid = df->ret == AV_VOID;
        av_putuleb_(m, b, isvoid ? AB_FNVOID : AB_FN);
        av_putstr_(m, b, df->name);
        av_put1_(m, b, 0);
        av_putuleb_(m, b, (u64)(df->file ? df->file : 1));
        av_putuleb_(m, b, (u64)df->line);
        if (!isvoid) av_putle_(m, b, (u64)(df->retdt ? m->dts[df->retdt].die
                                                     : m->types[df->ret].dwarf), 4);
        av_put1_(m, b, df->global);
        av_addrel_(m, is, b->len, av_rabs64_(m), textsym, df->start);
        av_putle_(m, b, 0, 8);
        av_putle_(m, b, (u64)(df->end - df->start), 8);
        av_putuleb_(m, b, 1);
        av_put1_(m, b, 0x9c);   // DW_OP_call_frame_cfa
        for (i32 k = 0; k < df->nvars; k++) {
            av_dvar *dv = &df->vars[k];
            if (dv->type == AV_VOID && !dv->dt) continue;
            av_putuleb_(m, b, dv->locs ? (dv->param ? AB_PARAML : AB_VARL) : dv->param ? AB_PARAM : AB_VAR);
            av_putstr_(m, b, dv->name);
            av_put1_(m, b, 0);
            av_putle_(m, b, (u64)(dv->dt ? m->dts[dv->dt].die : m->types[dv->type].dwarf), 4);
            if (dv->locs) {   // a location list: offsets from the unit's base (.text)
                av_buf *lb = &o->secs[sloc].b;
                av_addrel_(m, is, b->len, av_rabs32_(m), o->secs[sloc].sym, lb->len);
                av_putle_(m, b, 0, 4);
                for (i32 q = 0; q < dv->nlocs; q++) {
                    av_dloc *l = &dv->locs[q];
                    av_putle_(m, lb, (u64)(df->start + l->lo), 8);
                    av_putle_(m, lb, (u64)(df->start + l->hi), 8);
                    av_buf e = {0};
                    if (l->reg >= 0 && l->reg < 32) av_put1_(m, &e, 0x50 + l->reg);   // DW_OP_reg<n>
                    else if (l->reg >= 0) { av_put1_(m, &e, 0x90); av_putuleb_(m, &e, (u64)l->reg); }
                    else { av_put1_(m, &e, 0x91); av_putsleb_(m, &e, l->fboff); }
                    av_putle_(m, lb, (u64)e.len, 2);
                    av_put_(m, lb, e.data, e.len);
                }
                av_putz_(m, lb, 16);
                continue;
            }
            av_buf loc = {0};
            av_put1_(m, &loc, 0x91);   // DW_OP_fbreg
            av_putsleb_(m, &loc, dv->fboff);
            av_putuleb_(m, b, (u64)loc.len);
            av_put_(m, b, loc.data, loc.len);
        }
        av_put1_(m, b, 0);
    }
    av_put1_(m, b, 0);
    u64 len = (u64)(b->len - 4);
    for (i32 k = 0; k < 4; k++) b->data[k] = (u8)(len >> (8*k));

    // line program
    av_osec *ls = &o->secs[sline];
    b = &ls->b;
    av_putle_(m, b, 0, 4);
    av_putle_(m, b, 4, 2);
    iz hl = b->len;
    av_putle_(m, b, 0, 4);
    av_put1_(m, b, 1);    // min instruction length
    av_put1_(m, b, 1);    // max ops per instruction
    av_put1_(m, b, 1);    // default is_stmt
    av_put1_(m, b, -5);   // line base
    av_put1_(m, b, 14);   // line range
    av_put1_(m, b, 13);   // opcode base
    static const u8 lens[12] = {0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1};
    av_put_(m, b, lens, 12);
    av_put1_(m, b, 0);    // no include directories
    for (i32 i = 0; i < m->nfiles; i++) {
        av_putstr_(m, b, m->files[i]);
        av_put1_(m, b, 0);
        av_put1_(m, b, 0);
        av_put1_(m, b, 0);
        av_put1_(m, b, 0);
    }
    av_put1_(m, b, 0);
    u64 hlen = (u64)(b->len - hl - 4);
    for (i32 k = 0; k < 4; k++) b->data[hl + k] = (u8)(hlen >> (8*k));
    av_put1_(m, b, 0);
    av_put1_(m, b, 9);
    av_put1_(m, b, 2);    // DW_LNE_set_address
    av_addrel_(m, ls, b->len, av_rabs64_(m), textsym, 0);
    av_putle_(m, b, 0, 8);
    iz off = 0;
    i32 file = 1, line = 1, col = 0;
    for (i32 i = 0; i < out->nrows; i++) {
        av_row *r = &out->rows[i];
        if (!r->file || !r->line) continue;
        if (r->file != file) {
            av_put1_(m, b, 4);
            av_putuleb_(m, b, (u64)r->file);
            file = r->file;
        }
        if (r->col != col) {
            av_put1_(m, b, 5);
            av_putuleb_(m, b, (u64)r->col);
            col = r->col;
        }
        if (r->pe) av_put1_(m, b, 10);
        if (r->off != off) {
            av_put1_(m, b, 2);
            av_putuleb_(m, b, (u64)(r->off - off));
            off = r->off;
        }
        if (r->line != line) {
            av_put1_(m, b, 3);
            av_putsleb_(m, b, r->line - line);
            line = r->line;
        }
        av_put1_(m, b, 1);    // copy
    }
    if (textsize > off) {
        av_put1_(m, b, 2);
        av_putuleb_(m, b, (u64)(textsize - off));
    }
    av_put1_(m, b, 0);
    av_put1_(m, b, 1);
    av_put1_(m, b, 1);    // DW_LNE_end_sequence
    len = (u64)(b->len - 4);
    for (i32 k = 0; k < 4; k++) b->data[k] = (u8)(len >> (8*k));
}

static i32 av_secsym_(av_out *out, i32 sec)
{
    av_obj *o = &out->o;
    i32 s = av_addsym_(out->m, o, o->secs[sec].name, STB_LOCAL, STT_SECTION, sec, 0, 0);
    o->secs[sec].sym = s;
    return s;
}

// Compile the module into out.o. Returns 0 on error.

// JIT thread-local stubs: r = the calling thread's TLS block, every other
// register (and xmm) kept.
static void av_tlsstubs_(av_out *out)
{
    av_module *m = out->m;
    av_osec *text = &out->o.secs[out->stext];
    av_asm a = {m, &text->b, text};
    static const u8 save[] = {RAX, RCX, RDX, RSI, RDI, R8, R9, R10, R11};
    for (i32 r = 0; r < 16; r++) {
        if (!out->tlsstub[r]) continue;
        while (text->b.len & 15) av_e1_(&a, 0x90);
        out->o.syms[out->tlsstub[r] - 1].value = text->b.len;
        av_e1_(&a, 0x55);                                  // push rbp
        av_mov_rr_(&a, 8, RBP, RSP);
        av_alui_(&a, 4, 8, av_R_(RSP), -16);               // and rsp, -16
        i32 n = 0;
        for (i32 k = 0; k < 9; k++) {
            if (save[k] == r) continue;
            if (save[k] & 8) av_e1_(&a, 0x41);
            av_e1_(&a, (u8)(0x50 + (save[k] & 7)));       // push
            n++;
        }
        if (n & 1) av_alui_(&a, 5, 8, av_R_(RSP), 8);
        av_alui_(&a, 5, 8, av_R_(RSP), 256);
        for (i32 k = 0; k < 16; k++) av_sse_(&a, 0xf3, 0, 0x0f7f, XMM0 + k, av_M_(RSP, 16*k));
        av_movi_(&a, 8, RDI, (i64)(uintptr_t)m->jittlsctx);
        void *(*fn)(void *) = m->jittlsfn;
        i64 fa;
        av_cpy_(&fa, &fn, 8);
        av_movi_(&a, 8, RAX, fa);
        av_enc_(&a, 0, 0, 0, 0xff, 2, av_R_(RAX), 0);     // call rax
        if (r != RAX) av_mov_rr_(&a, 8, r, RAX);
        for (i32 k = 0; k < 16; k++) av_sse_(&a, 0xf3, 0, 0x0f6f, XMM0 + k, av_M_(RSP, 16*k));
        av_alui_(&a, 0, 8, av_R_(RSP), 256 + (n & 1) * 8);
        for (i32 k = 8; k >= 0; k--) {
            if (save[k] == r) continue;
            if (save[k] & 8) av_e1_(&a, 0x41);
            av_e1_(&a, (u8)(0x58 + (save[k] & 7)));       // pop
        }
        av_mov_rr_(&a, 8, RSP, RBP);
        av_e1_(&a, 0x5d);                                  // pop rbp
        av_e1_(&a, 0xc3);
    }
}


// A section for data that names its own (av_symsection).
static i32 av_namedsec_(av_out *out, av_str name, i32 flags, b32 nonzero)
{
    av_obj *o = &out->o;
    for (i32 i = 1; i < o->nsecs; i++) if (av_eq_(o->secs[i].name, name)) return i;
    u32 type = SHT_PROGBITS;
    u64 fl = SHF_ALLOC | (flags & AV_RDONLY ? 0 : SHF_WRITE);
    b32 pre = 0;
    static char const *arr[] = {".init_array", ".fini_array", ".preinit_array"};
    static const u32 types[] = {SHT_INIT_ARRAY, SHT_FINI_ARRAY, SHT_PREINIT_ARRAY};
    for (i32 k = 0; k < 3; k++) {
        av_str a = av_cstr_(arr[k]);
        if (name.len >= a.len && av_eq_((av_str){name.data, a.len}, a)) {
            type = types[k];
            fl = SHF_ALLOC | SHF_WRITE;
            pre = 1;
        }
    }
    if (!pre && !nonzero && name.len >= 4 && av_eq_((av_str){name.data, 4}, S(".bss"))) type = SHT_NOBITS;
    i32 sec = av_addsec_(out->m, o, "", type, fl, 8);
    o->secs[sec].name = av_strdup_(out->m, name);
    av_secsym_(out, sec);
    return sec;
}

static b32 av_compile_(av_out *out, av_module *m, b32 jit)
{
    out->m = m;
    out->jit = jit;
    out->debug = m->nfiles > 0;   // the JIT's goes to gdb (the hosted layer)
    for (av_fn *f = m->fns; f; f = f->next) {
        if (f->nctl) {
            static char const *names[] = {"av_if", "av_else", "av_loop", "av_switch"};
            av_ctl *k = &f->ctl[f->nctl - 1];
            av_str fname = m->syms[f->sym].name;
            av_merr_(m, "%S: %s opened at line %d is never closed with av_end",
                     fname, names[k->kind], k->line);
        }
    }
    // lowering and optimization (they may add symbols)
    for (av_fn *f = m->fns; f; f = f->next) {
        if (m->target != AV_X86_64) {   // vector values are x86-64 Linux's (elsewhere av_vector makes aggregates)
            b32 vec = f->hasvec || av_isvec_(f->ret);
            for (i32 v = 1; v < f->nvals && !vec; v++) vec = av_isvec_(f->vals[v].type);
            if (vec) av_merr_(m, "%S: vector values and av_x86 are only for x86-64 Linux", m->syms[f->sym].name);
        } else if (f->hasvec) {
            av_lowervec_(f);
        }
        if (f->hascpuops) av_lowercpu_(f);
        if (f->has128) {
            f->has128 = 0;
            av_lower128_(f);
        }
    }
    if (m->opt) av_optall_(m);
    if (m->errors) return 0;
    av_obj *o = &out->o;
    av_addsec_(m, o, "", SHT_NULL, 0, 0);
    av_addsym_(m, o, S(""), 0, 0, 0, 0, 0);
    out->stext    = av_addsec_(m, o, ".text", SHT_PROGBITS, SHF_ALLOC|SHF_EXECINSTR, 16);
    out->sdata    = av_addsec_(m, o, ".data", SHT_PROGBITS, SHF_ALLOC|SHF_WRITE, 1);
    out->srodata  = av_addsec_(m, o, ".rodata", SHT_PROGBITS, SHF_ALLOC, 1);
    out->sbss     = av_addsec_(m, o, ".bss", SHT_NOBITS, SHF_ALLOC|SHF_WRITE, 1);
    out->stdata   = av_addsec_(m, o, ".tdata", SHT_PROGBITS, SHF_ALLOC|SHF_WRITE|SHF_TLS, 1);
    out->stbss    = av_addsec_(m, o, ".tbss", SHT_NOBITS, SHF_ALLOC|SHF_WRITE|SHF_TLS, 1);
    out->sehframe = av_addsec_(m, o, ".eh_frame", m->target == AV_AARCH64 ? SHT_PROGBITS : SHT_X86_64_UNWIND,
                               SHF_ALLOC, 8);
    for (i32 s = 1; s < o->nsecs; s++) av_secsym_(out, s);

    out->symmap = NEW(m, m->nsyms, i32);
    for (i32 i = 0; i < m->nsyms; i++) {
        av_symbol *s = &m->syms[i];
        out->symmap[i] = -1;
        if (s->kind == SK_UNDEF && !s->used) continue;
        u8 bind = s->flags & AV_STATIC ? STB_LOCAL : s->flags & AV_WEAK ? STB_WEAK : STB_GLOBAL;
        u8 type = s->kind == SK_FUNC ? STT_FUNC : s->flags & AV_TLS ? STT_TLS
                : s->kind == SK_DATA ? STT_OBJECT : STT_NOTYPE;
        if (s->kind == SK_UNDEF && (s->flags & AV_STATIC)) {
            av_merr_(m, "static symbol %S is used but never defined", s->name);
            bind = STB_GLOBAL;
        }
        if (s->kind == SK_ALIAS) type = m->syms[s->alias].kind == SK_FUNC ? STT_FUNC : STT_OBJECT;
        out->symmap[i] = av_addsym_(m, o, s->name, bind, type,
                                    s->kind == SK_FUNC ? out->stext : SEC_UNDEF, 0, 0);
    }
    if (m->errors) return 0;

    for (av_data *d = m->datas; d; d = d->next) {
        av_symbol *s = &m->syms[d->sym];
        i32 sec = s->flags & AV_TLS ? (d->nonzero ? out->stdata : out->stbss)
                : s->flags & AV_RDONLY ? out->srodata
                : d->nonzero ? out->sdata : out->sbss;
        if (s->section.len && !(s->flags & AV_TLS)) sec = av_namedsec_(out, s->section, s->flags, d->nonzero);
        av_osec *os = &o->secs[sec];
        av_secalign_(m, os, d->align);
        av_osym *sym = &o->syms[out->symmap[d->sym]];
        sym->sec  = sec;
        sym->size = d->bytes.len;
        if (os->type == SHT_NOBITS) {
            sym->value = os->size;
            os->size += d->bytes.len;
            continue;
        }
        sym->value = os->b.len;
        for (i32 r = 0; r < d->nrels; r++) {
            av_addrel_(m, os, os->b.len + d->rels[r].off, av_rabs64_(m),
                       out->symmap[d->rels[r].sym], d->rels[r].add);
        }
        av_put_(m, &os->b, d->bytes.data, d->bytes.len);
    }

    for (av_fn *f = m->fns; f; f = f->next) {
        if (m->target == AV_AARCH64) av_agenfn_(out, f);
        else av_genfn_(out, f);
    }
    if (m->errors) return 0;
    av_tlsstubs_(out);
    // aliases take their target's place
    for (i32 i = 0; i < m->nsyms; i++) {
        av_symbol *s = &m->syms[i];
        if (s->kind != SK_ALIAS) continue;
        av_symbol *t = &m->syms[s->alias];
        if (t->kind != SK_FUNC && t->kind != SK_DATA) {
            av_merr_(m, "alias %S: %S is not defined in this module", s->name, t->name);
            continue;
        }
        av_osym *ts = &o->syms[out->symmap[s->alias]], *as = &o->syms[out->symmap[i]];
        as->sec = ts->sec;
        as->value = ts->value;
        as->size = ts->size;
    }
    if (m->errors) return 0;
    av_ehframe_(out);
    if (out->debug) {
        i32 si = av_addsec_(m, o, ".debug_info", SHT_PROGBITS, 0, 1);
        i32 sa = av_addsec_(m, o, ".debug_abbrev", SHT_PROGBITS, 0, 1);
        i32 sl = av_addsec_(m, o, ".debug_line", SHT_PROGBITS, 0, 1);
        av_secsym_(out, si);
        av_secsym_(out, sa);
        av_secsym_(out, sl);
        i32 sloc = av_addsec_(m, o, ".debug_loc", SHT_PROGBITS, 0, 1);
        av_secsym_(out, sloc);
        av_debuginfo_(out, si, sa, sl, sloc);
    }
    // an external that only unreachable code named (code after a return,
    // under a constant condition) is weak: no import, no link error
    u8 *refd = NEW(m, o->nsyms + 1, u8);
    for (i32 k = 1; k < o->nsecs; k++) {
        for (i32 r = 0; r < o->secs[k].nrels; r++) refd[o->secs[k].rels[r].sym] = 1;
    }
    for (i32 i = 0; i < m->nsyms; i++) {
        if (m->syms[i].kind != SK_UNDEF || out->symmap[i] < 0 || refd[out->symmap[i]]) continue;
        o->syms[out->symmap[i]].bind = STB_WEAK;
    }
    return 1;
}

// ----------------------------------------------------------------------
// ELF relocatable output
// ----------------------------------------------------------------------

static void av_shdr_(av_module *m, av_buf *b, u32 name, u32 type, u64 flags, u64 addr,
                     u64 off, u64 size, u32 link, u32 info, u64 align, u64 entsize)
{
    av_putle_(m, b, name, 4);
    av_putle_(m, b, type, 4);
    av_putle_(m, b, flags, 8);
    av_putle_(m, b, addr, 8);
    av_putle_(m, b, off, 8);
    av_putle_(m, b, size, 8);
    av_putle_(m, b, link, 4);
    av_putle_(m, b, info, 4);
    av_putle_(m, b, align, 8);
    av_putle_(m, b, entsize, 8);
}

static void av_ehdr_(av_module *m, av_buf *b, u16 type, u64 entry, u64 phoff, u16 phnum,
                     u64 shoff, u16 shnum, u16 shstrndx)
{
    static const u8 ident[16] = {0x7f, 'E', 'L', 'F', 2, 1, 1, 0};
    av_put_(m, b, ident, 16);
    av_putle_(m, b, type, 2);
    av_putle_(m, b, m->target == AV_AARCH64 ? 183 : 62, 2);   // EM_AARCH64, EM_X86_64
    av_putle_(m, b, 1, 4);
    av_putle_(m, b, entry, 8);
    av_putle_(m, b, phoff, 8);
    av_putle_(m, b, shoff, 8);
    av_putle_(m, b, 0, 4);
    av_putle_(m, b, 64, 2);
    av_putle_(m, b, phnum ? 56 : 0, 2);
    av_putle_(m, b, phnum, 2);
    av_putle_(m, b, 64, 2);
    av_putle_(m, b, shnum, 2);
    av_putle_(m, b, shstrndx, 2);
}

static u32 av_strtab_(av_module *m, av_buf *b, av_str s)
{
    if (!s.len) return 0;
    u32 r = (u32)b->len;
    av_putstr_(m, b, s);
    av_put1_(m, b, 0);
    return r;
}

static av_str av_writeobj_(av_module *m, av_obj *o)
{
    // keep non-empty sections (and .text), in order
    i32 *secmap = NEW(m, o->nsecs, i32);
    i32 nsec = 1;
    for (i32 i = 1; i < o->nsecs; i++) {
        av_osec *s = &o->secs[i];
        b32 empty = s->type == SHT_NOBITS ? !s->size : !s->b.len;
        secmap[i] = empty && !av_eq_(s->name, S(".text")) ? -1 : nsec++;
    }
    // symbols: null, locals, globals
    i32 *symmap = NEW(m, o->nsyms, i32);
    i32 nsym = 1;
    for (i32 pass = 0; pass < 2; pass++) {
        for (i32 i = 1; i < o->nsyms; i++) {
            av_osym *s = &o->syms[i];
            if ((s->bind == STB_LOCAL) != (pass == 0)) continue;
            if (s->sec > 0 && secmap[s->sec] < 0) {
                symmap[i] = -1;
                continue;
            }
            symmap[i] = nsym++;
        }
    }
    i32 firstglobal = 1;
    for (i32 i = 1; i < o->nsyms; i++) {
        if (symmap[i] > 0 && o->syms[i].bind == STB_LOCAL) firstglobal++;
    }
    av_buf strtab = {0}, shstr = {0}, symtab = {0};
    av_put1_(m, &strtab, 0);
    av_put1_(m, &shstr, 0);
    av_putz_(m, &symtab, 24);
    av_osym **order = NEW(m, nsym, av_osym *);
    for (i32 i = 1; i < o->nsyms; i++) if (symmap[i] > 0) order[symmap[i]] = &o->syms[i];
    for (i32 i = 1; i < nsym; i++) {
        av_osym *s = order[i];
        av_putle_(m, &symtab, s->type == STT_SECTION ? 0 : av_strtab_(m, &strtab, s->name), 4);
        av_put1_(m, &symtab, (s->bind << 4) | s->type);
        av_put1_(m, &symtab, s->vis);
        u16 shndx = s->sec > 0 ? (u16)secmap[s->sec] : s->sec == SEC_ABS ? SHN_ABS
                  : s->sec == SEC_COMMON ? SHN_COMMON : SHN_UNDEF;
        av_putle_(m, &symtab, shndx, 2);
        av_putle_(m, &symtab, (u64)s->value, 8);
        av_putle_(m, &symtab, (u64)s->size, 8);
    }
    // relocation sections
    i32 nrela = 0;
    for (i32 i = 1; i < o->nsecs; i++) nrela += secmap[i] > 0 && o->secs[i].nrels;
    i32 ssymtab = nsec + nrela, sstrtab = ssymtab + 1, sshstr = ssymtab + 2,
        snote = ssymtab + 3, total = ssymtab + 4;

    av_buf out = {0};
    av_putz_(m, &out, 64);
    av_buf sh = {0};
    av_putz_(m, &sh, 64);
    for (i32 i = 1; i < o->nsecs; i++) {
        if (secmap[i] < 0) continue;
        av_osec *s = &o->secs[i];
        i64 al = s->align ? s->align : 1;
        while (out.len % al) av_put1_(m, &out, 0);
        iz off = out.len;
        if (s->type != SHT_NOBITS) av_put_(m, &out, s->b.data, s->b.len);
        av_shdr_(m, &sh, av_strtab_(m, &shstr, s->name), s->type, s->flags, 0, (u64)off,
                 (u64)(s->type == SHT_NOBITS ? s->size : s->b.len), 0, 0, (u64)al,
                 (u64)s->entsize);
    }
    for (i32 i = 1; i < o->nsecs; i++) {
        av_osec *s = &o->secs[i];
        if (secmap[i] < 0 || !s->nrels) continue;
        while (out.len % 8) av_put1_(m, &out, 0);
        iz off = out.len;
        for (i32 r = 0; r < s->nrels; r++) {
            av_orel *rl = &s->rels[r];
            av_putle_(m, &out, (u64)rl->off, 8);
            av_putle_(m, &out, ((u64)symmap[rl->sym] << 32) | rl->type, 8);
            av_putle_(m, &out, (u64)rl->add, 8);
        }
        av_buf nm = {0};
        av_fmt_(m, &nm, ".rela%S", s->name);
        av_str nms = {(char *)nm.data, nm.len};
        av_shdr_(m, &sh, av_strtab_(m, &shstr, nms), SHT_RELA, SHF_INFO_LINK, 0, (u64)off,
                 (u64)s->nrels * 24, (u32)ssymtab, (u32)secmap[i], 8, 24);
    }
    while (out.len % 8) av_put1_(m, &out, 0);
    av_shdr_(m, &sh, av_strtab_(m, &shstr, S(".symtab")), SHT_SYMTAB, 0, 0, (u64)out.len,
             (u64)symtab.len, (u32)sstrtab, (u32)firstglobal, 8, 24);
    av_put_(m, &out, symtab.data, symtab.len);
    av_shdr_(m, &sh, av_strtab_(m, &shstr, S(".strtab")), SHT_STRTAB, 0, 0, (u64)out.len,
             (u64)strtab.len, 0, 0, 1, 0);
    av_put_(m, &out, strtab.data, strtab.len);
    u32 shname = av_strtab_(m, &shstr, S(".shstrtab"));
    u32 notename = av_strtab_(m, &shstr, S(".note.GNU-stack"));
    av_shdr_(m, &sh, shname, SHT_STRTAB, 0, 0, (u64)out.len, (u64)shstr.len, 0, 0, 1, 0);
    av_put_(m, &out, shstr.data, shstr.len);
    av_shdr_(m, &sh, notename, SHT_PROGBITS, 0, 0, (u64)out.len, 0, 0, 0, 1, 0);
    while (out.len % 8) av_put1_(m, &out, 0);
    iz shoff = out.len;
    av_put_(m, &out, sh.data, sh.len);
    av_buf hdr = {0};
    av_ehdr_(m, &hdr, 1, 0, 0, 0, (u64)shoff, (u16)total, (u16)sshstr);
    av_cpy_(out.data, hdr.data, 64);
    (void)snote;
    av_str r = {(char *)out.data, out.len};
    return r;
}

// ----------------------------------------------------------------------
// COFF relocatable output (Win64)
// ----------------------------------------------------------------------
//
// The object is built as for ELF (sections, symbols, relocations of ELF
// types) and translated here: .rodata is .rdata, thread-locals are in
// .tls$, constructors in .ctors; PC-relative relocations become REL32
// with the addend in place, GOT loads (weak references) read a pointer
// of our own in .rdata, debug sections' 32-bit references are SECREL.

enum {
    IMAGE_REL_AMD64_ADDR64 = 1, IMAGE_REL_AMD64_ADDR32 = 2, IMAGE_REL_AMD64_ADDR32NB = 3,
    IMAGE_REL_AMD64_REL32 = 4, IMAGE_REL_AMD64_SECTION = 10, IMAGE_REL_AMD64_SECREL = 11,
    SCN_CODE = 0x20, SCN_IDATA = 0x40, SCN_UDATA = 0x80, SCN_LNK_REMOVE = 0x800,
    SCN_DISCARD = 0x02000000, SCN_NRELOC_OVFL = 0x01000000, SCN_EXEC = 0x20000000,
    SCN_READ = 0x40000000,
};
#define SCN_WRITE 0x80000000u

// The COFF name and flags of section s
static av_str av_coffsec_(av_osec *s, u32 *flags)
{
    av_str n = s->name;
    b32 code = (s->flags & SHF_EXECINSTR) != 0, bss = s->type == SHT_NOBITS;
    *flags = code ? SCN_CODE | SCN_EXEC | SCN_READ : bss ? SCN_UDATA | SCN_READ | SCN_WRITE
           : SCN_IDATA | SCN_READ | (s->flags & SHF_WRITE ? SCN_WRITE : 0);
    if (!(s->flags & SHF_ALLOC)) *flags = SCN_IDATA | SCN_READ | SCN_DISCARD;
    if (s->flags & SHF_TLS) {
        *flags = SCN_IDATA | SCN_READ | SCN_WRITE;
        return S(".tls$");
    }
    if (av_eq_(n, S(".rodata"))) return S(".rdata");
    return n;
}

// Constructors and destructors as mingw's runtime and gcc keep them:
// .init_array(.N) becomes .ctors(.65535-N), .fini_array(.N) .dtors(...),
// each with its entries reversed (they run last to first)
static void av_wctors_(av_module *m, av_obj *o)
{
    for (i32 i = 1; i < o->nsecs; i++) {
        av_osec *s = &o->secs[i];
        if (s->type != SHT_INIT_ARRAY && s->type != SHT_FINI_ARRAY) continue;
        b32 fini = s->type == SHT_FINI_ARRAY;
        i64 prio = -1;
        if (s->name.len > 12 && s->name.data[11] == '.') {
            prio = 0;
            for (iz k = 12; k < s->name.len && s->name.data[k] >= '0' && s->name.data[k] <= '9'; k++) {
                prio = prio * 10 + (s->name.data[k] - '0');
            }
        }
        av_buf nm = {0};
        av_putstr_(m, &nm, fini ? S(".dtors") : S(".ctors"));
        if (prio >= 0 && prio <= 65535) {
            av_put1_(m, &nm, '.');
            for (i64 d = 10000; d; d /= 10) av_put1_(m, &nm, '0' + (65535 - prio) / d % 10);
        }
        s->name = (av_str){(char *)nm.data, nm.len};
        s->type = SHT_PROGBITS;
        s->flags = SHF_ALLOC | SHF_WRITE;
        iz n = s->b.len / 8;
        for (iz k = 0; k < n / 2; k++) {
            for (iz b = 0; b < 8; b++) {
                u8 t = s->b.data[8*k + b];
                s->b.data[8*k + b] = s->b.data[8*(n - 1 - k) + b];
                s->b.data[8*(n - 1 - k) + b] = t;
            }
        }
        for (i32 r = 0; r < s->nrels; r++) s->rels[r].off = 8*(n - 1 - s->rels[r].off / 8) + s->rels[r].off % 8;
    }
}

// Weak references through the GOT: a pointer each instead (.rdata)
static void av_wrefptrs_(av_module *m, av_obj *o)
{
    i32 *refptr = NEW(m, o->nsyms + 1, i32), sref = -1, nsec0 = o->nsecs;
    for (i32 i = 1; i < nsec0; i++) {
        for (i32 r = 0; r < o->secs[i].nrels; r++) {
            av_orel *rl = &o->secs[i].rels[r];
            if (rl->type != R_X86_64_REX_GOTPCRELX && rl->type != R_X86_64_GOTPCRELX
                    && rl->type != R_X86_64_GOTPCREL) continue;
            if (sref < 0) {
                sref = av_addsec_(m, o, ".rdata", SHT_PROGBITS, SHF_ALLOC, 8);
                o->secs[sref].sym = av_addsym_(m, o, S(".rdata"), STB_LOCAL, STT_SECTION, sref, 0, 0);
                rl = &o->secs[i].rels[r];
            }
            if (!refptr[rl->sym]) {
                av_osec *rs = &o->secs[sref];
                refptr[rl->sym] = (i32)rs->b.len + 1;
                av_addrel_(m, rs, rs->b.len, R_X86_64_64, rl->sym, 0);
                av_putle_(m, &rs->b, 0, 8);
            }
            rl->type = R_X86_64_PC32;
            rl->add += refptr[rl->sym] - 1;
            rl->sym = o->secs[sref].sym;
        }
    }
}

static av_str av_writecoff_(av_module *m, av_obj *o)
{
    av_wrefptrs_(m, o);
    av_wctors_(m, o);
    // sections: those with contents (and .text)
    i32 *secmap = NEW(m, o->nsecs, i32);
    i32 nsec = 0;
    for (i32 i = 1; i < o->nsecs; i++) {
        av_osec *s = &o->secs[i];
        b32 empty = s->type == SHT_NOBITS ? !s->size : !s->b.len;
        secmap[i] = empty && !av_eq_(s->name, S(".text")) ? -1 : ++nsec;
    }
    // symbols: one (and an aux record) per section, then the others
    i32 *symmap = NEW(m, o->nsyms, i32);
    i32 nsym = 2*nsec;
    for (i32 i = 1; i < o->nsyms; i++) {
        av_osym *y = &o->syms[i];
        symmap[i] = -1;
        if (y->type == STT_SECTION) {
            if (y->sec > 0 && secmap[y->sec] > 0) symmap[i] = 2*(secmap[y->sec] - 1);
            continue;
        }
        if (y->type == STT_FILE || (y->sec > 0 && secmap[y->sec] < 0)) continue;
        symmap[i] = nsym;
        nsym += y->bind == STB_WEAK ? 3 : 1;   // a weak one: aux, and its default
    }
    av_buf strtab = {0}, symtab = {0}, body = {0}, sh = {0};
    av_putle_(m, &strtab, 0, 4);
    #define AV_CNAME(B, N) do { av_str n_ = (N); \
        if (n_.len <= 8) { av_put_(m, (B), n_.data, n_.len); av_putz_(m, (B), 8 - n_.len); } \
        else { av_putle_(m, (B), 0, 4); av_putle_(m, (B), (u64)strtab.len, 4); \
               av_putstr_(m, &strtab, n_); av_put1_(m, &strtab, 0); } } while (0)
    iz hdrsize = 20 + 40*(iz)nsec;
    for (i32 i = 1; i < o->nsecs; i++) {
        if (secmap[i] < 0) continue;
        av_osec *s = &o->secs[i];
        u32 fl;
        av_str name = av_coffsec_(s, &fl);
        i64 al = s->align > 1 ? s->align : 1;
        i32 lg = 0;
        while ((1 << lg) < al && lg < 13) lg++;
        fl |= (u32)(lg + 1) << 20;
        b32 bss = s->type == SHT_NOBITS && !(s->flags & SHF_TLS);
        i64 size = s->type == SHT_NOBITS ? s->size : s->b.len;
        while (body.len & 3) av_put1_(m, &body, 0);
        iz raw = hdrsize + body.len;
        if (!bss) {
            iz at = body.len;
            if (s->type == SHT_NOBITS) av_putz_(m, &body, size);   // .tbss: zeros, in .tls$
            else av_put_(m, &body, s->b.data, s->b.len);
            for (i32 r = 0; r < s->nrels; r++) {   // addends in place
                av_orel *rl = &s->rels[r];
                i64 add = rl->add;
                i32 w = 4;
                if (rl->type == R_X86_64_64) w = 8;
                else if (rl->type == R_X86_64_PC32 || rl->type == R_X86_64_PLT32) add += 4;
                else if (rl->type == R_W_SECTION) w = 2;
                for (i32 b = 0; b < w; b++) body.data[at + rl->off + b] = (u8)(add >> 8*b);
            }
        }
        iz relat = 0;
        i32 nrel = s->nrels;
        if (nrel) {
            while (body.len & 3) av_put1_(m, &body, 0);
            relat = hdrsize + body.len;
            if (nrel > 0xffff) {   // the count in the first one's address
                fl |= SCN_NRELOC_OVFL;
                av_putle_(m, &body, (u64)nrel + 1, 4);
                av_putle_(m, &body, 0, 4);
                av_putle_(m, &body, 0, 2);
            }
            for (i32 r = 0; r < nrel; r++) {
                av_orel *rl = &s->rels[r];
                u32 t;
                switch (rl->type) {
                case R_X86_64_64:   t = IMAGE_REL_AMD64_ADDR64; break;
                case R_X86_64_PC32: case R_X86_64_PLT32: t = IMAGE_REL_AMD64_REL32; break;
                case R_X86_64_32: case R_X86_64_32S:
                    t = s->flags & SHF_ALLOC ? IMAGE_REL_AMD64_ADDR32 : IMAGE_REL_AMD64_SECREL;
                    break;
                case R_W_SECREL:    t = IMAGE_REL_AMD64_SECREL; break;
                case R_W_ADDR32NB:  t = IMAGE_REL_AMD64_ADDR32NB; break;
                case R_W_SECTION:   t = IMAGE_REL_AMD64_SECTION; break;
                default:
                    av_merr_(m, "COFF output: relocation type %d has no COFF form", (i32)rl->type);
                    t = 0;
                }
                i32 sy = symmap[rl->sym];
                if (sy < 0) {
                    av_merr_(m, "COFF output: relocation against a dropped symbol %S", o->syms[rl->sym].name);
                    sy = 0;
                }
                av_putle_(m, &body, (u64)rl->off, 4);
                av_putle_(m, &body, (u64)sy, 4);
                av_putle_(m, &body, t, 2);
            }
            if (nrel > 0xffff) nrel = 0xffff;
        }
        if (name.len <= 8) {
            AV_CNAME(&sh, name);
        } else {   // "/123": the offset in the string table, in decimal
            char d[8] = "/";
            i32 nd = 1;
            for (i64 v = strtab.len, p10 = 1000000; p10; p10 /= 10) if (v >= p10 || nd > 1) d[nd++] = (char)('0' + v / p10 % 10);
            av_put_(m, &sh, d, 8);
            av_putstr_(m, &strtab, name);
            av_put1_(m, &strtab, 0);
        }
        av_putle_(m, &sh, 0, 4);   // virtual size
        av_putle_(m, &sh, 0, 4);   // address
        av_putle_(m, &sh, (u64)size, 4);
        av_putle_(m, &sh, bss ? 0 : (u64)raw, 4);
        av_putle_(m, &sh, (u64)relat, 4);
        av_putle_(m, &sh, 0, 4);
        av_putle_(m, &sh, (u64)nrel, 2);
        av_putle_(m, &sh, 0, 2);
        av_putle_(m, &sh, fl, 4);
        // its symbol, with the aux record
        AV_CNAME(&symtab, name);
        av_putle_(m, &symtab, 0, 4);
        av_putle_(m, &symtab, (u64)secmap[i], 2);
        av_putle_(m, &symtab, 0, 2);
        av_put1_(m, &symtab, 3);   // static
        av_put1_(m, &symtab, 1);
        av_putle_(m, &symtab, (u64)size, 4);
        av_putle_(m, &symtab, (u64)s->nrels > 0xffff ? 0xffff : (u64)s->nrels, 2);
        av_putle_(m, &symtab, 0, 2);
        av_putle_(m, &symtab, 0, 4);
        av_putle_(m, &symtab, 0, 2);
        av_putz_(m, &symtab, 4);
    }
    av_str uniq = S("anvil");   // makes the names of weak definitions' defaults unique, as gcc does
    for (i32 i = 1; i < o->nsyms; i++) {
        av_osym *y = &o->syms[i];
        if (y->bind == STB_GLOBAL && y->sec > 0 && y->type != STT_SECTION) {
            uniq = y->name;
            break;
        }
    }
    for (i32 i = 1; i < o->nsyms; i++) {
        av_osym *y = &o->syms[i];
        if (y->type == STT_SECTION || symmap[i] < 0) continue;
        b32 weak = y->bind == STB_WEAK;
        i64 value = y->sec == SEC_COMMON ? y->size : y->value;
        i32 secno = y->sec > 0 ? secmap[y->sec] : y->sec == SEC_ABS ? -1 : 0;
        if (weak) {   // a weak external defaulting to the definition, else to absolute 0
            AV_CNAME(&symtab, y->name);
            av_putle_(m, &symtab, 0, 4);
            av_putle_(m, &symtab, 0, 2);
            av_putle_(m, &symtab, y->type == STT_FUNC ? 0x20 : 0, 2);
            av_put1_(m, &symtab, 105);
            av_put1_(m, &symtab, 1);
            av_putle_(m, &symtab, (u64)symmap[i] + 2, 4);
            av_putle_(m, &symtab, y->sec == SEC_UNDEF ? 1 : 3, 4);   // SEARCH_NOLIBRARY, SEARCH_ALIAS
            av_putz_(m, &symtab, 10);
            av_buf nm = {0};
            av_fmt_(m, &nm, ".weak.%S.default.%S", y->name, uniq);
            AV_CNAME(&symtab, ((av_str){(char *)nm.data, nm.len}));
            if (y->sec == SEC_UNDEF) secno = -1;
        } else {
            AV_CNAME(&symtab, y->name);
        }
        av_putle_(m, &symtab, (u64)value, 4);
        av_putle_(m, &symtab, (u64)(u32)secno & 0xffff, 2);
        av_putle_(m, &symtab, y->type == STT_FUNC ? 0x20 : 0, 2);
        av_put1_(m, &symtab, y->bind == STB_LOCAL ? 3 : 2);
        av_put1_(m, &symtab, 0);
    }
    #undef AV_CNAME
    for (i32 k = 0; k < 4; k++) strtab.data[k] = (u8)((u64)strtab.len >> 8*k);
    av_buf out = {0};
    av_putle_(m, &out, 0x8664, 2);
    av_putle_(m, &out, (u64)nsec, 2);
    av_putle_(m, &out, 0, 4);
    while (body.len & 3) av_put1_(m, &body, 0);
    av_putle_(m, &out, (u64)(hdrsize + body.len), 4);
    av_putle_(m, &out, (u64)nsym, 4);
    av_putle_(m, &out, 0, 2);
    av_putle_(m, &out, 0, 2);
    av_put_(m, &out, sh.data, sh.len);
    av_put_(m, &out, body.data, body.len);
    av_put_(m, &out, symtab.data, symtab.len);
    av_put_(m, &out, strtab.data, strtab.len);
    if (m->errors) return (av_str){0, 0};
    return (av_str){(char *)out.data, out.len};
}

static av_str av_object_(av_module *m)
{
    av_out out = {0};
    av_str r = {0, 0};
    if (av_compile_(&out, m, 0)) r = av_win_(m) ? av_writecoff_(m, &out.o) : av_writeobj_(m, &out.o);
    return r;
}

av_str av_object(av_arena *a, av_module *m)
{
    av_str none = {0, 0};
    if (!m || m->oom || m->errors || !a) return none;
    av_errstate es = av_errsave_(m);
    av_arena *save = m->arena;
    m->arena = a;
    if (setjmp(m->jb)) {
        m->arena = save;
        av_outfail_(m, es, 1);
        return none;
    }
    av_str r = av_object_(m);
    m->arena = save;
    return r;
}

// ----------------------------------------------------------------------
// ELF relocatable input
// ----------------------------------------------------------------------

static u64 av_rd_(u8 const *p, i32 n)
{
    u64 v = 0;
    for (i32 i = n - 1; i >= 0; i--) v = v << 8 | p[i];
    return v;
}

static av_str av_cstrat_(av_str tab, u64 off)
{
    av_str r = {0, 0};
    if (off >= (u64)tab.len) return r;
    r.data = tab.data + off;
    while (off + (u64)r.len < (u64)tab.len && r.data[r.len]) r.len++;
    return r;
}

// Parse an ELF64 x86-64 relocatable object. 0 (after an error) if bad.
// ----------------------------------------------------------------------
// COFF relocatable input (Win64)
// ----------------------------------------------------------------------
//
// A COFF object becomes an av_obj like an ELF one: relocations of ELF
// types (R_W_* for COFF's own) with the addend taken from the place,
// weak externals as weak undefined symbols with their default (alias),
// COMDAT sections marked. Import library members, both the short import
// format and dlltool's objects (.idata$5, $6, $7, a jmp thunk), become
// import objects: symbols X and __imp_X naming one function or datum of
// a DLL.

static av_str av_concat_(av_module *m, av_str a, av_str b);
static u64 av_ardec_(u8 const *p, i32 n);

// The name of a COFF symbol or section at p (8 bytes or a string table offset)
static av_str av_coffname_(u8 const *p, av_str strtab, b32 sec)
{
    av_str r = {(char *)p, 0};
    if (sec && p[0] == '/') {   // "/123": in the string table
        r = av_cstrat_(strtab, av_ardec_(p + 1, 7));
    } else if (!sec && !p[0] && !p[1] && !p[2] && !p[3]) {
        r = av_cstrat_(strtab, av_rd_(p + 4, 4));
    } else {
        while (r.len < 8 && p[r.len]) r.len++;
    }
    return r;
}

static b32 av_shortimport_(av_module *m, av_str in, av_obj *o, av_str name)
{
    u8 const *p = (u8 const *)in.data;
    u64 n = (u64)in.len, size = av_rd_(p + 12, 4);
    if (av_rd_(p + 6, 2) != 0x8664 || size > n - 20) {
        av_merr_(m, "%S: not an x86-64 import object", name);
        return 0;
    }
    av_str strs = {(char *)p + 20, (iz)size};
    av_str sym = av_cstrat_(strs, 0), dll = av_cstrat_(strs, (u64)sym.len + 1);
    u64 ty = av_rd_(p + 18, 2);
    o->imp = 1;
    o->impdata = (ty & 3) != 0;
    o->impnoname = (ty >> 2 & 7) == 0;
    o->imphint = (i32)av_rd_(p + 16, 2);
    o->impdll = dll;
    o->impname = sym;
    if ((ty >> 2 & 7) == 4) o->impname = av_cstrat_(strs, (u64)(sym.len + dll.len + 2));   // export as
    av_addsec_(m, o, "", SHT_NULL, 0, 0);
    av_addsym_(m, o, S(""), 0, 0, 0, 0, 0);
    av_addsym_(m, o, av_concat_(m, S("__imp_"), sym), STB_GLOBAL, STT_OBJECT, SEC_ABS, 0, 0);
    if (!o->impdata) av_addsym_(m, o, sym, STB_GLOBAL, STT_FUNC, SEC_ABS, 0, 0);
    return 1;
}

static b32 av_readcoff_(av_module *m, av_str in, av_obj *o, av_str name)
{
    u8 const *p = (u8 const *)in.data;
    u64 n = (u64)in.len;
    o->name = name;
    if (n >= 20 && av_rd_(p, 2) == 0 && av_rd_(p + 2, 2) == 0xffff) return av_shortimport_(m, in, o, name);
    if (n < 20 || av_rd_(p, 2) != 0x8664) {
        av_merr_(m, "%S: not an x86-64 COFF object", name);
        return 0;
    }
    u64 nsec = av_rd_(p + 2, 2), symoff = av_rd_(p + 8, 4), nsym = av_rd_(p + 12, 4);
    u64 shoff = 20 + av_rd_(p + 16, 2);
    if (shoff + 40*nsec > n || symoff > n || nsym > (n - symoff) / 18) {
        av_merr_(m, "%S: bad COFF header", name);
        return 0;
    }
    av_str strtab = {(char *)p + symoff + 18*nsym, 0};
    if (symoff + 18*nsym + 4 <= n) {
        u64 sl = av_rd_(p + symoff + 18*nsym, 4);
        if (sl <= n - symoff - 18*nsym) strtab.len = (iz)sl;
    }
    av_addsec_(m, o, "", SHT_NULL, 0, 0);
    av_addsym_(m, o, S(""), 0, 0, 0, 0, 0);
    i32 idata5 = 0, idata6 = 0, idata7 = 0, text = 0;
    for (u64 i = 0; i < nsec; i++) {
        u8 const *h = p + shoff + 40*i;
        u64 size = av_rd_(h + 16, 4), raw = av_rd_(h + 20, 4), fl = av_rd_(h + 36, 4);
        u64 al = fl >> 20 & 15;
        b32 bss = (fl & SCN_UDATA) && !(fl & SCN_IDATA);
        u64 flags = (fl & (SCN_LNK_REMOVE | SCN_DISCARD)) || !(fl & (SCN_CODE | SCN_IDATA | SCN_UDATA))
                  ? 0 : SHF_ALLOC;
        if (fl & SCN_EXEC) flags |= SHF_EXECINSTR;
        if (fl & SCN_WRITE) flags |= SHF_WRITE;
        i32 s = av_addsec_(m, o, "", bss ? SHT_NOBITS : SHT_PROGBITS, flags, al ? (i64)1 << (al - 1) : 1);
        av_osec *os = &o->secs[s];
        os->name = av_coffname_(h, strtab, 1);
        if (os->name.len >= 4 && av_eq_((av_str){os->name.data, 4}, S(".tls"))) os->flags |= SHF_TLS;
        if (fl & 0x1000) os->comdat = 255;   // IMAGE_SCN_LNK_COMDAT: selection from its symbol
        if (bss) {
            os->size = (i64)size;
        } else if (raw && size) {
            if (raw > n || size > n - raw) {
                av_merr_(m, "%S: section %S is outside the file", name, os->name);
                return 0;
            }
            os->b.data = (u8 *)p + raw;
            os->b.len = os->b.cap = (iz)size;
        }
        if (av_eq_(os->name, S(".idata$5"))) idata5 = s;
        if (av_eq_(os->name, S(".idata$6"))) idata6 = s;
        if (av_eq_(os->name, S(".idata$7"))) idata7 = s;
        if (av_eq_(os->name, S(".text"))) text = s;
    }
    // symbols (COFF index -> ours)
    i32 *map = NEW(m, (iz)nsym + 1, i32);
    for (u64 i = 0; i < nsym; i++) {
        u8 const *y = p + symoff + 18*i;
        i64 secno = (i16)av_rd_(y + 12, 2);
        u64 value = av_rd_(y + 8, 4), cls = y[16], naux = y[17];
        av_str nm = av_coffname_(y, strtab, 0);
        map[i] = 0;
        if (secno > (i64)nsec) secno = 0;
        if (cls == 3 && secno > 0 && naux && !value && av_eq_(nm, o->secs[secno].name)) {
            // a section's own symbol; its aux record says how a COMDAT selects
            av_osec *os = &o->secs[secno];
            u8 const *x = y + 18;
            if (os->comdat == 255 && i + 1 < nsym) {
                os->comdat = x[14] ? x[14] : 2;
                os->assoc = (i32)av_rd_(x + 12, 2);
            }
            map[i] = av_addsym_(m, o, nm, STB_LOCAL, STT_SECTION, (i32)secno, 0, 0);
            if (os->sym < 0) os->sym = map[i];
        } else if (cls == 2 || cls == 3 || cls == 6 || cls == 105) {
            u8 bind = cls == 2 ? STB_GLOBAL : cls == 105 ? STB_WEAK : STB_LOCAL;
            i32 sec = secno > 0 ? (i32)secno : secno == -1 ? SEC_ABS : SEC_UNDEF;
            i64 size = 0;
            if (cls == 2 && !secno && value) {   // common
                sec = SEC_COMMON;
                size = (i64)value;
                value = 1;
            }
            u8 type = av_rd_(y + 14, 2) >> 4 == 2 ? STT_FUNC : STT_NOTYPE;
            if (secno == -2) continue;
            map[i] = av_addsym_(m, o, nm, bind, type, sec, (i64)value, size);
            if (cls == 105 && naux) o->syms[map[i]].alias = (i32)av_rd_(y + 18, 4) + 1;   // a COFF index for now
            if (secno > 0 && o->secs[secno].comdat && !o->secs[secno].comkey) o->secs[secno].comkey = map[i];
        }
        i += naux;
    }
    for (i32 k = 1; k < o->nsyms; k++) {   // weak defaults to our numbering
        av_osym *y = &o->syms[k];
        if (y->alias) y->alias = y->alias - 1 < (i32)nsym && map[y->alias - 1] ? map[y->alias - 1] + 1 : 0;
        av_osym *t = y->alias ? &o->syms[y->alias - 1] : 0;
        if (t && t->sec > 0) {   // defaulting to a definition here: a weak definition
            y->sec = t->sec;
            y->value = t->value;
            y->type = t->type;
            y->alias = 0;
        }
    }
    for (i32 s = 1; s < o->nsecs; s++) {
        av_osec *os = &o->secs[s];
        if (os->assoc && (u64)os->assoc > nsec) os->assoc = 0;
    }
    // relocations
    for (u64 i = 0; i < nsec; i++) {
        u8 const *h = p + shoff + 40*i;
        u64 roff = av_rd_(h + 24, 4), nrel = av_rd_(h + 32, 2), fl = av_rd_(h + 36, 4);
        av_osec *os = &o->secs[i + 1];
        if (!nrel) continue;
        if ((fl & SCN_NRELOC_OVFL) && roff + 10 <= n) {
            nrel = av_rd_(p + roff, 4) - 1;
            roff += 10;
        }
        if (roff > n || nrel > (n - roff) / 10) {
            av_merr_(m, "%S: bad relocations", name);
            return 0;
        }
        for (u64 r = 0; r < nrel; r++) {
            u8 const *q = p + roff + 10*r;
            u64 off = av_rd_(q, 4), si = av_rd_(q + 4, 4), ty = av_rd_(q + 8, 2);
            if (ty == 0) continue;   // IMAGE_REL_AMD64_ABSOLUTE
            i32 w = ty == IMAGE_REL_AMD64_ADDR64 ? 8 : ty == IMAGE_REL_AMD64_SECTION ? 2 : 4;
            if (si >= nsym || !map[si] || off > (u64)os->b.len || (u64)os->b.len - off < (u64)w) {
                av_merr_(m, "%S: bad relocation in %S", name, os->name);
                return 0;
            }
            i64 add = (i64)av_rd_(os->b.data + off, w);
            if (w == 4) add = (i32)add;
            if (w == 2) add = 0;
            u32 t;
            switch (ty) {
            case IMAGE_REL_AMD64_ADDR64:   t = R_X86_64_64; break;
            case IMAGE_REL_AMD64_ADDR32:   t = R_X86_64_32; break;
            case IMAGE_REL_AMD64_ADDR32NB: t = R_W_ADDR32NB; break;
            case IMAGE_REL_AMD64_SECTION:  t = R_W_SECTION; break;
            case IMAGE_REL_AMD64_SECREL:   t = R_W_SECREL; break;
            case 4: case 5: case 6: case 7: case 8: case 9:   // REL32, REL32_1 .. REL32_5
                t = R_X86_64_PC32;
                add -= 4 + (i64)(ty - 4);
                break;
            default:
                av_merr_(m, "%S: unsupported relocation type %d in %S", name, (i32)ty, os->name);
                return 0;
            }
            av_addrel_(m, os, (i64)off, t, map[si], add);
        }
    }
    // a dlltool import member: one symbol of a DLL, which the head names
    if (idata5 && idata6 && !o->secs[idata5].nrels) idata6 = 0;
    if (idata5 && idata7) {
        av_osec *s5 = &o->secs[idata5], *s7 = &o->secs[idata7];
        av_str imp = {0, 0};
        for (i32 k = 1; k < o->nsyms; k++) {
            av_osym *y = &o->syms[k];
            if (y->bind == STB_GLOBAL && y->sec == idata5 && y->name.len > 6
                    && av_eq_((av_str){y->name.data, 6}, S("__imp_"))) imp = y->name;
        }
        if (imp.len && s7->nrels == 1 && s5->b.len >= 8) {
            o->imp = 1;
            o->impdata = !text || !o->secs[text].b.len;
            o->imphead = o->syms[s7->rels[0].sym].name;
            if (idata6 && o->secs[idata6].b.len > 2) {
                av_osec *s6 = &o->secs[idata6];
                o->imphint = (i32)av_rd_(s6->b.data, 2);
                o->impname = av_cstrat_((av_str){(char *)s6->b.data, s6->b.len}, 2);
            } else {
                o->impnoname = 1;
                o->imphint = (i32)av_rd_(s5->b.data, 2);
            }
            av_str sym = {imp.data + 6, imp.len - 6};
            o->nsecs = 1;
            o->nsyms = 1;
            av_addsym_(m, o, imp, STB_GLOBAL, STT_OBJECT, SEC_ABS, 0, 0);
            if (!o->impdata) av_addsym_(m, o, sym, STB_GLOBAL, STT_FUNC, SEC_ABS, 0, 0);
        }
    }
    return 1;
}

static b32 av_readobj_(av_module *m, av_str in, av_obj *o, av_str name)
{
    if (av_win_(m)) return av_readcoff_(m, in, o, name);
    u8 const *p = (u8 const *)in.data;
    u64 n = (u64)in.len;
    o->name = name;
    if (n < 64 || p[0] != 0x7f || p[1] != 'E' || p[2] != 'L' || p[3] != 'F'
            || p[4] != 2 || p[5] != 1) {
        av_merr_(m, "%S: not a 64-bit little-endian ELF file", name);
        return 0;
    }
    if (av_rd_(p + 16, 2) != 1 || av_rd_(p + 18, 2) != (m->target == AV_AARCH64 ? 183 : 62)) {
        av_merr_(m, "%S: not an %s relocatable object", name, m->target == AV_AARCH64 ? "aarch64" : "x86-64");
        return 0;
    }
    u64 shoff = av_rd_(p + 40, 8);
    u64 shnum = av_rd_(p + 60, 2);
    u64 shstrndx = av_rd_(p + 62, 2);
    if (av_rd_(p + 58, 2) != 64 || shoff > n || shnum > (n - shoff) / 64 || shstrndx >= shnum) {
        av_merr_(m, "%S: bad section header table", name);
        return 0;
    }
    u8 const *sh = p + shoff;
    for (u64 i = 0; i < shnum; i++) {
        u8 const *h = sh + 64*i;
        u32 type = (u32)av_rd_(h + 4, 4);
        u64 off = av_rd_(h + 24, 8), size = av_rd_(h + 32, 8);
        if (type != SHT_NOBITS && type != SHT_NULL && (off > n || size > n - off)) {
            av_merr_(m, "%S: section %D out of bounds", name, (i64)i);
            return 0;
        }
    }
    u8 const *ss = sh + 64*shstrndx;
    av_str shstr = {0, 0};
    u32 sstype = (u32)av_rd_(ss + 4, 4);
    if (sstype != SHT_NOBITS && sstype != SHT_NULL) {
        shstr.data = (char *)p + av_rd_(ss + 24, 8);
        shstr.len = (iz)av_rd_(ss + 32, 8);
    }
    o->secs = NEW(m, (iz)shnum, av_osec);
    o->nsecs = o->csecs = (i32)shnum;
    i32 symsec = -1;
    for (u64 i = 0; i < shnum; i++) {
        u8 const *h = sh + 64*i;
        av_osec *s = &o->secs[i];
        s->name    = av_cstrat_(shstr, av_rd_(h, 4));
        s->type    = (u32)av_rd_(h + 4, 4);
        s->flags   = av_rd_(h + 8, 8);
        s->align   = (i64)av_rd_(h + 48, 8);
        s->entsize = (i64)av_rd_(h + 56, 8);
        s->link    = (i32)av_rd_(h + 40, 4);
        s->info    = (i32)av_rd_(h + 44, 4);
        s->sym     = -1;
        s->out     = -1;
        if (s->align <= 0 || (s->align & (s->align - 1)) || s->align > 0x10000) s->align = 1;
        u64 off = av_rd_(h + 24, 8), size = av_rd_(h + 32, 8);
        if (s->type == SHT_NOBITS) {
            s->size = (i64)(size > ((u64)1 << 40) ? 0 : size);
        } else if (s->type != SHT_NULL) {
            s->b.data = (u8 *)p + off;
            s->b.len = s->b.cap = (iz)size;
        }
        if ((s->flags & 0x800) && !(s->flags & SHF_ALLOC)) {
            // compressed debug information: dropped (no decompressor)
            s->type = SHT_NULL;
            s->b.len = 0;
        }
        if (s->type == SHT_SYMTAB) symsec = (i32)i;
    }
    if (symsec >= 0) {
        av_osec *st = &o->secs[symsec];
        if (st->link <= 0 || st->link >= (i32)shnum) {
            av_merr_(m, "%S: bad symbol table", name);
            return 0;
        }
        av_str strtab = {(char *)o->secs[st->link].b.data, o->secs[st->link].b.len};
        iz ns = st->b.len / 24;
        o->syms = NEW(m, ns, av_osym);
        o->nsyms = o->csyms = (i32)ns;
        for (iz i = 0; i < ns; i++) {
            u8 const *e = st->b.data + 24*i;
            av_osym *s = &o->syms[i];
            s->name  = av_cstrat_(strtab, av_rd_(e, 4));
            s->bind  = e[4] >> 4;
            s->type  = e[4] & 15;
            s->vis   = e[5] & 3;
            u64 shndx = av_rd_(e + 6, 2);
            s->value = (i64)av_rd_(e + 8, 8);
            s->size  = (i64)av_rd_(e + 16, 8);
            s->glob  = -1;
            if (shndx == SHN_UNDEF) s->sec = SEC_UNDEF;
            else if (shndx == SHN_ABS) s->sec = SEC_ABS;
            else if (shndx == SHN_COMMON) s->sec = SEC_COMMON;
            else if (shndx < shnum) s->sec = (i32)shndx;
            else {
                av_merr_(m, "%S: symbol %S has an unsupported section index", name, s->name);
                return 0;
            }
            if (s->type == STT_SECTION && s->sec > 0) s->name = o->secs[s->sec].name;
        }
    }
    for (u64 i = 0; i < shnum; i++) {
        av_osec *rs = &o->secs[i];
        if (rs->type == 9) {   // SHT_REL
            av_merr_(m, "%S: REL relocations are not supported", name);
            return 0;
        }
        if (rs->type != SHT_RELA) continue;
        if (rs->info > 0 && rs->info < (i32)shnum && o->secs[rs->info].type == SHT_NULL) continue;
        if (rs->info <= 0 || rs->info >= (i32)shnum || rs->link != symsec) {
            av_merr_(m, "%S: bad relocation section %S", name, rs->name);
            return 0;
        }
        av_osec *t = &o->secs[rs->info];
        iz nr = rs->b.len / 24;
        t->rels = NEW(m, nr, av_orel);
        t->nrels = t->crels = (i32)nr;
        i64 tsize = t->type == SHT_NOBITS ? 0 : t->b.len;
        for (iz k = 0; k < nr; k++) {
            u8 const *e = rs->b.data + 24*k;
            av_orel *r = &t->rels[k];
            r->off  = (i64)av_rd_(e, 8);
            u64 info = av_rd_(e + 8, 8);
            r->type = (u32)info;
            r->sym  = (i32)(info >> 32);
            r->add  = (i64)av_rd_(e + 16, 8);
            if (r->sym < 0 || r->sym >= o->nsyms || r->off < 0 || r->off > tsize - 1) {
                av_merr_(m, "%S: bad relocation in %S", name, t->name);
                return 0;
            }
        }
    }
    return 1;
}

// ----------------------------------------------------------------------
// Disassembler
// ----------------------------------------------------------------------
//
// av_dis1_ decodes one instruction from tables of templates: a mnemonic
// and its operands in Intel order, as the opcode maps list them. An
// operand is two letters, how it is addressed and its size:
//   E G   ModRM r/m and reg (integer)        M  r/m, memory only
//   V W U ModRM reg, r/m, r/m register only (xmm, ymm)
//   H     VEX vvvv (xmm, ymm; Hm: only when r/m is a register), absent
//         without VEX           B  VEX vvvv, integer      L  imm8[7:4], xmm
//   I     immediate (Is: a byte sign-extended)   J  branch displacement
//   Z     register in the opcode's low bits      S  segment register
//   A     fixed: Ab %al, Av %rax by size, Ac %cl, Ad %dx, A1 $1, A0 %xmm0
//   X Y   string source and destination: (%rsi), (%rdi)
//   F     x87: Ft %st, Fi %st(i)
// Sizes: b w d q, v the operand size (16, 32, 64), y 32 or 64 by REX.W, z
// 16 or 32, x 128 or 256 by VEX.L, s an xmm register (scalars).
// In a mnemonic, % is the operand size's letter (w l q), & is d or q by
// REX.W, and a trailing * adds the letter of the r/m operand's size when
// no register gives it (addl $1,(%rax)). A leading ^ makes the operand
// size 64 by default (push, call); @ marks a VEX-only template, named in
// full. Alternatives by mandatory prefix (none, 66, f3, f2) are separated
// by |. Text is AT&T syntax as objdump prints it.

enum { DK_REG = 1, DK_MEM, DK_IMM, DK_ONE, DK_REL, DK_ST };

typedef struct {
    u8  kind;
    u8  size;        // registers: 1 2 4 8, 16 xmm, 32 ymm, 3 segment; immediates
    i8  reg;         // register (16+: ah..bh); memory: the base, NOREG or RIP
    i8  index;       // memory: NOREG, or 16 for %riz
    u8  scale, seg, a32, sized, nodisp;
    u8  foff, fsz;   // the field holding v, in the instruction's bytes
    i64 v;           // immediate, displacement, branch target, st(i)
} av_dop;

typedef struct {
    i32    len, nop, star;   // star: an indirect call or jump
    char   mn[24], pfx[32];
    av_dop op[5];            // Intel order
} av_dins;

static char const *const av_ccn_[16] = {"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns",
                                        "p", "np", "l", "ge", "le", "g"};

static char const *const av_grp_[] = {
    "add* or* adc* sbb* and* sub* xor* cmp*", "^pop - - - - - - -",
    "rol* ror* rcl* rcr* shl* shr* shl* sar*", "test* test* not* neg* mul* imul* div* idiv*",
    "mov* - - - - - - -", "inc* dec* - - - - - -", "inc* dec* ^call ^lcall ^jmp ^ljmp ^push -",
    "- - - - bt* bts* btr* btc*", "nop% nop% nop% nop% nop% nop% nop% nop%",
    "prefetchnta prefetcht0 prefetcht1 prefetcht2 - - - -", "- - psrlw - psraw - psllw -",
    "- - psrld - psrad - pslld -", "- - psrlq psrldq - - psllq pslldq",
    "- blsr blsmsk blsi - - - -",
};

static char const *const av_map1_[256] = {
    [0x63] = "movslq Gv,Ed", [0x68] = "^push Iz", [0x69] = "imul Gv,Ev,Iz", [0x6a] = "^push Is",
    [0x6b] = "imul Gv,Ev,Is", [0x80] = "#0 Eb,Ib", [0x81] = "#0 Ev,Iz", [0x83] = "#0 Ev,Is",
    [0x84] = "test Eb,Gb", [0x85] = "test Ev,Gv", [0x86] = "xchg Eb,Gb", [0x87] = "xchg Ev,Gv",
    [0x88] = "mov Eb,Gb", [0x89] = "mov Ev,Gv", [0x8a] = "mov Gb,Eb", [0x8b] = "mov Gv,Ev",
    [0x8c] = "mov Ev,Sw", [0x8d] = "lea Gv,Mv", [0x8e] = "mov Sw,Ev", [0x8f] = "#1 Ev",
    [0x9b] = "fwait", [0x9c] = "^pushf", [0x9d] = "^popf", [0x9e] = "sahf", [0x9f] = "lahf",
    [0xa4] = "movsb Yb,Xb", [0xa5] = "movs% Yv,Xv", [0xa6] = "cmpsb Xb,Yb", [0xa7] = "cmps% Xv,Yv",
    [0xa8] = "test Ab,Ib", [0xa9] = "test Av,Iz", [0xaa] = "stos Yb,Ab", [0xab] = "stos Yv,Av",
    [0xac] = "lods Ab,Xb", [0xad] = "lods Av,Xv", [0xae] = "scas Ab,Yb", [0xaf] = "scas Av,Yv",
    [0xc0] = "#2 Eb,Ib", [0xc1] = "#2 Ev,Ib", [0xc2] = "^ret Iw", [0xc3] = "^ret",
    [0xc6] = "#4 Eb,Ib", [0xc7] = "#4 Ev,Iz", [0xc8] = "^enter Iw,Ib", [0xc9] = "^leave",
    [0xcc] = "int3", [0xcd] = "int Ib", [0xd0] = "#2 Eb,A1", [0xd1] = "#2 Ev,A1",
    [0xd2] = "#2 Eb,Ac", [0xd3] = "#2 Ev,Ac", [0xe0] = "loopne Jb", [0xe1] = "loope Jb",
    [0xe2] = "loop Jb", [0xe3] = "jrcxz Jb", [0xe8] = "^call Jz", [0xe9] = "^jmp Jz",
    [0xeb] = "jmp Jb", [0xf4] = "hlt", [0xf5] = "cmc", [0xf6] = "#3 Eb", [0xf7] = "#3 Ev",
    [0xf8] = "clc", [0xf9] = "stc", [0xfa] = "cli", [0xfb] = "sti", [0xfc] = "cld", [0xfd] = "std",
    [0xfe] = "#5 Eb", [0xff] = "#6 Ev",
};

static char const *const av_map2_[256] = {
    [0x05] = "syscall", [0x0b] = "ud2", [0x31] = "rdtsc", [0xa2] = "cpuid",
    [0x10] = "movups Vx,Wx|movupd Vx,Wx|movss Vs,Hm,Ws|movsd Vs,Hm,Ws",
    [0x11] = "movups Wx,Vx|movupd Wx,Vx|movss Ws,Hm,Vs|movsd Ws,Hm,Vs",
    [0x12] = "movlps Vs,Hs,Mq|movlpd Vs,Hs,Mq|movsldup Vx,Wx|movddup Vx,Wx",
    [0x13] = "movlps Mq,Vs|movlpd Mq,Vs", [0x14] = "unpcklps Vx,Hx,Wx|unpcklpd Vx,Hx,Wx",
    [0x15] = "unpckhps Vx,Hx,Wx|unpckhpd Vx,Hx,Wx",
    [0x16] = "movhps Vs,Hs,Mq|movhpd Vs,Hs,Mq|movshdup Vx,Wx", [0x17] = "movhps Mq,Vs|movhpd Mq,Vs",
    [0x18] = "#9 Mb", [0x1f] = "#8 Ev", [0x28] = "movaps Vx,Wx|movapd Vx,Wx",
    [0x29] = "movaps Wx,Vx|movapd Wx,Vx", [0x2a] = "||cvtsi2ss* Vs,Hs,Ey|cvtsi2sd* Vs,Hs,Ey",
    [0x2b] = "movntps Mx,Vx|movntpd Mx,Vx", [0x2c] = "||cvttss2si Gy,Ws|cvttsd2si Gy,Ws",
    [0x2d] = "||cvtss2si Gy,Ws|cvtsd2si Gy,Ws", [0x2e] = "ucomiss Vs,Ws|ucomisd Vs,Ws",
    [0x2f] = "comiss Vs,Ws|comisd Vs,Ws", [0x50] = "movmskps Gy,Ux|movmskpd Gy,Ux",
    [0x51] = "sqrtps Vx,Wx|sqrtpd Vx,Wx|sqrtss Vs,Hs,Ws|sqrtsd Vs,Hs,Ws",
    [0x52] = "rsqrtps Vx,Wx||rsqrtss Vs,Hs,Ws", [0x53] = "rcpps Vx,Wx||rcpss Vs,Hs,Ws",
    [0x54] = "andps Vx,Hx,Wx|andpd Vx,Hx,Wx", [0x55] = "andnps Vx,Hx,Wx|andnpd Vx,Hx,Wx",
    [0x56] = "orps Vx,Hx,Wx|orpd Vx,Hx,Wx", [0x57] = "xorps Vx,Hx,Wx|xorpd Vx,Hx,Wx",
    [0x58] = "addps Vx,Hx,Wx|addpd Vx,Hx,Wx|addss Vs,Hs,Ws|addsd Vs,Hs,Ws",
    [0x59] = "mulps Vx,Hx,Wx|mulpd Vx,Hx,Wx|mulss Vs,Hs,Ws|mulsd Vs,Hs,Ws",
    [0x5a] = "cvtps2pd Vx,Ws|cvtpd2ps Vs,Wx|cvtss2sd Vs,Hs,Ws|cvtsd2ss Vs,Hs,Ws",
    [0x5b] = "cvtdq2ps Vx,Wx|cvtps2dq Vx,Wx|cvttps2dq Vx,Wx",
    [0x5c] = "subps Vx,Hx,Wx|subpd Vx,Hx,Wx|subss Vs,Hs,Ws|subsd Vs,Hs,Ws",
    [0x5d] = "minps Vx,Hx,Wx|minpd Vx,Hx,Wx|minss Vs,Hs,Ws|minsd Vs,Hs,Ws",
    [0x5e] = "divps Vx,Hx,Wx|divpd Vx,Hx,Wx|divss Vs,Hs,Ws|divsd Vs,Hs,Ws",
    [0x5f] = "maxps Vx,Hx,Wx|maxpd Vx,Hx,Wx|maxss Vs,Hs,Ws|maxsd Vs,Hs,Ws",
    [0x6e] = "|mov& Vs,Ey", [0x6f] = "|movdqa Vx,Wx|movdqu Vx,Wx",
    [0x70] = "|pshufd Vx,Wx,Ib|pshufhw Vx,Wx,Ib|pshuflw Vx,Wx,Ib",
    [0x71] = "|#10 Hx,Ux,Ib", [0x72] = "|#11 Hx,Ux,Ib", [0x73] = "|#12 Hx,Ux,Ib",
    [0x7e] = "|mov& Ey,Vs|movq Vs,Ws", [0x7f] = "|movdqa Wx,Vx|movdqu Wx,Vx",
    [0xa3] = "bt Ev,Gv", [0xa4] = "shld Ev,Gv,Ib", [0xa5] = "shld Ev,Gv,Ac", [0xab] = "bts Ev,Gv",
    [0xac] = "shrd Ev,Gv,Ib", [0xad] = "shrd Ev,Gv,Ac", [0xaf] = "imul Gv,Ev",
    [0xb0] = "cmpxchg Eb,Gb", [0xb1] = "cmpxchg Ev,Gv", [0xb3] = "btr Ev,Gv",
    [0xb6] = "movzb% Gv,Eb", [0xb7] = "movzw% Gv,Ew", [0xb8] = "||popcnt Gv,Ev", [0xba] = "#7 Ev,Ib",
    [0xbb] = "btc Ev,Gv", [0xbc] = "bsf Gv,Ev||tzcnt Gv,Ev", [0xbd] = "bsr Gv,Ev||lzcnt Gv,Ev",
    [0xbe] = "movsb% Gv,Eb", [0xbf] = "movsw% Gv,Ew", [0xc0] = "xadd Eb,Gb", [0xc1] = "xadd Ev,Gv",
    [0xc2] = "cmpps Vx,Hx,Wx,Ib|cmppd Vx,Hx,Wx,Ib|cmpss Vs,Hs,Ws,Ib|cmpsd Vs,Hs,Ws,Ib",
    [0xc3] = "movnti My,Gy", [0xc4] = "|pinsrw Vs,Hs,Ed,Ib", [0xc5] = "|pextrw Gd,Us,Ib",
    [0xc6] = "shufps Vx,Hx,Wx,Ib|shufpd Vx,Hx,Wx,Ib", [0xd0] = "|addsubpd Vx,Hx,Wx||addsubps Vx,Hx,Wx",
    [0xd6] = "|movq Ws,Vs", [0xd7] = "|pmovmskb Gd,Ux",
    [0xe6] = "|cvttpd2dq Vs,Wx|cvtdq2pd Vx,Ws|cvtpd2dq Vs,Wx", [0xe7] = "|movntdq Mx,Vx",
    [0xf0] = "|||lddqu Vx,Mx", [0xf7] = "|maskmovdqu Vx,Ux",
};

// SSE2 integer operations of the 0f map: 66, Vx,Hx,Wx
static char const *av_p66_(u8 op)
{
    static char const *const lo[] = {"punpcklbw", "punpcklwd", "punpckldq", "packsswb", "pcmpgtb",
        "pcmpgtw", "pcmpgtd", "packuswb", "punpckhbw", "punpckhwd", "punpckhdq", "packssdw",
        "punpcklqdq", "punpckhqdq"};
    static char const *const hi[] = {0, "psrlw", "psrld", "psrlq", "paddq", "pmullw", 0, 0,
        "psubusb", "psubusw", "pminub", "pand", "paddusb", "paddusw", "pmaxub", "pandn", "pavgb",
        "psraw", "psrad", "pavgw", "pmulhuw", "pmulhw", 0, 0, "psubsb", "psubsw", "pminsw", "por",
        "paddsb", "paddsw", "pmaxsw", "pxor", 0, "psllw", "pslld", "psllq", "pmuludq", "pmaddwd",
        "psadbw", 0, "psubb", "psubw", "psubd", "psubq", "paddb", "paddw", "paddd", 0};
    if (op >= 0x60 && op <= 0x6d) return lo[op - 0x60];
    if (op >= 0x74 && op <= 0x76) return op == 0x74 ? "pcmpeqb" : op == 0x75 ? "pcmpeqw" : "pcmpeqd";
    if (op >= 0xd0) return hi[op - 0xd0];
    return 0;
}

// The 0f38 and 0f3a maps: key map << 12 | prefix << 8 | opcode (prefix:
// 0 none, 1 66, 2 f3, 3 f2).
static const struct { u16 key; char const *t; } av_map3_[] = {
    {0x2100, "pshufb Vx,Hx,Wx"}, {0x2101, "phaddw Vx,Hx,Wx"}, {0x2102, "phaddd Vx,Hx,Wx"},
    {0x2103, "phaddsw Vx,Hx,Wx"}, {0x2104, "pmaddubsw Vx,Hx,Wx"}, {0x2105, "phsubw Vx,Hx,Wx"},
    {0x2106, "phsubd Vx,Hx,Wx"}, {0x2107, "phsubsw Vx,Hx,Wx"}, {0x2108, "psignb Vx,Hx,Wx"},
    {0x2109, "psignw Vx,Hx,Wx"}, {0x210a, "psignd Vx,Hx,Wx"}, {0x210b, "pmulhrsw Vx,Hx,Wx"},
    {0x210c, "@vpermilps Vx,Hx,Wx"}, {0x210d, "@vpermilpd Vx,Hx,Wx"},
    {0x210e, "@vtestps Vx,Wx"}, {0x210f, "@vtestpd Vx,Wx"}, {0x21db, "aesimc Vx,Wx"},
    {0x21dc, "aesenc Vx,Hx,Wx"}, {0x21dd, "aesenclast Vx,Hx,Wx"}, {0x21de, "aesdec Vx,Hx,Wx"},
    {0x21df, "aesdeclast Vx,Hx,Wx"}, {0x31df, "aeskeygenassist Vx,Wx,Ib"}, {0x2110, "pblendvb Vx,Wx,A0"},
    {0x2113, "@vcvtph2ps Vx,Ws"}, {0x2114, "blendvps Vx,Wx,A0"}, {0x2115, "blendvpd Vx,Wx,A0"},
    {0x2116, "@vpermps Vx,Hx,Wx"}, {0x2117, "ptest Vx,Wx"}, {0x2118, "@vbroadcastss Vx,Ws"},
    {0x2119, "@vbroadcastsd Vx,Ws"}, {0x211a, "@vbroadcastf128 Vx,Mx"}, {0x211c, "pabsb Vx,Wx"},
    {0x211d, "pabsw Vx,Wx"}, {0x211e, "pabsd Vx,Wx"}, {0x2120, "pmovsxbw Vx,Ws"},
    {0x2121, "pmovsxbd Vx,Ws"}, {0x2122, "pmovsxbq Vx,Ws"}, {0x2123, "pmovsxwd Vx,Ws"},
    {0x2124, "pmovsxwq Vx,Ws"}, {0x2125, "pmovsxdq Vx,Ws"}, {0x2128, "pmuldq Vx,Hx,Wx"},
    {0x2129, "pcmpeqq Vx,Hx,Wx"}, {0x212a, "movntdqa Vx,Mx"}, {0x212b, "packusdw Vx,Hx,Wx"},
    {0x212c, "@vmaskmovps Vx,Hx,Mx"}, {0x212e, "@vmaskmovps Mx,Hx,Vx"},
    {0x2130, "pmovzxbw Vx,Ws"}, {0x2131, "pmovzxbd Vx,Ws"}, {0x2132, "pmovzxbq Vx,Ws"},
    {0x2133, "pmovzxwd Vx,Ws"}, {0x2134, "pmovzxwq Vx,Ws"}, {0x2135, "pmovzxdq Vx,Ws"},
    {0x2136, "@vpermd Vx,Hx,Wx"}, {0x2137, "pcmpgtq Vx,Hx,Wx"}, {0x2138, "pminsb Vx,Hx,Wx"},
    {0x2139, "pminsd Vx,Hx,Wx"}, {0x213a, "pminuw Vx,Hx,Wx"}, {0x213b, "pminud Vx,Hx,Wx"},
    {0x213c, "pmaxsb Vx,Hx,Wx"}, {0x213d, "pmaxsd Vx,Hx,Wx"}, {0x213e, "pmaxuw Vx,Hx,Wx"},
    {0x213f, "pmaxud Vx,Hx,Wx"}, {0x2140, "pmulld Vx,Hx,Wx"}, {0x2141, "phminposuw Vx,Wx"},
    {0x2145, "@vpsrlv& Vx,Hx,Wx"}, {0x2146, "@vpsravd Vx,Hx,Wx"}, {0x2147, "@vpsllv& Vx,Hx,Wx"},
    {0x2158, "@vpbroadcastd Vx,Ws"}, {0x2159, "@vpbroadcastq Vx,Ws"},
    {0x215a, "@vbroadcasti128 Vx,Mx"}, {0x2178, "@vpbroadcastb Vx,Ws"},
    {0x2179, "@vpbroadcastw Vx,Ws"}, {0x218c, "@vpmaskmov& Vx,Hx,Mx"},
    {0x218e, "@vpmaskmov& Mx,Hx,Vx"}, {0x20f0, "movbe Gv,Mv"}, {0x20f1, "movbe Mv,Gv"},
    {0x23f0, "crc32* Ky,Eb"}, {0x23f1, "crc32* Ky,Ev"}, {0x20f2, "@andn Gy,By,Ey"},
    {0x20f3, "@#13 By,Ey"}, {0x20f5, "@bzhi Gy,Ey,By"}, {0x22f5, "@pext Gy,By,Ey"},
    {0x23f5, "@pdep Gy,By,Ey"}, {0x23f6, "@mulx Gy,By,Ey"}, {0x20f7, "@bextr Gy,Ey,By"},
    {0x21f7, "@shlx Gy,Ey,By"}, {0x22f7, "@sarx Gy,Ey,By"}, {0x23f7, "@shrx Gy,Ey,By"},
    {0x3100, "@vpermq Vx,Wx,Ib"}, {0x3101, "@vpermpd Vx,Wx,Ib"}, {0x3102, "@vpblendd Vx,Hx,Wx,Ib"},
    {0x3104, "@vpermilps Vx,Wx,Ib"}, {0x3105, "@vpermilpd Vx,Wx,Ib"},
    {0x3106, "@vperm2f128 Vx,Hx,Wx,Ib"}, {0x3108, "roundps Vx,Wx,Ib"}, {0x3109, "roundpd Vx,Wx,Ib"},
    {0x310a, "roundss Vs,Hs,Ws,Ib"}, {0x310b, "roundsd Vs,Hs,Ws,Ib"},
    {0x310c, "blendps Vx,Hx,Wx,Ib"}, {0x310d, "blendpd Vx,Hx,Wx,Ib"},
    {0x310e, "pblendw Vx,Hx,Wx,Ib"}, {0x310f, "palignr Vx,Hx,Wx,Ib"}, {0x3114, "pextrb Ed,Vs,Ib"},
    {0x3115, "pextrw Ed,Vs,Ib"}, {0x3116, "pextr& Ey,Vs,Ib"}, {0x3117, "extractps Ed,Vs,Ib"},
    {0x3118, "@vinsertf128 Vx,Hx,Ws,Ib"}, {0x3119, "@vextractf128 Ws,Vx,Ib"},
    {0x311d, "@vcvtps2ph Ws,Vx,Ib"}, {0x3120, "pinsrb Vs,Hs,Ed,Ib"},
    {0x3121, "insertps Vs,Hs,Ws,Ib"}, {0x3122, "pinsr& Vs,Hs,Ey,Ib"},
    {0x3138, "@vinserti128 Vx,Hx,Ws,Ib"}, {0x3139, "@vextracti128 Ws,Vx,Ib"},
    {0x3140, "dpps Vx,Hx,Wx,Ib"}, {0x3141, "dppd Vx,Hx,Wx,Ib"}, {0x3142, "mpsadbw Vx,Hx,Wx,Ib"},
    {0x3144, "pclmulqdq Vx,Hx,Wx,Ib"}, {0x3146, "@vperm2i128 Vx,Hx,Wx,Ib"},
    {0x314a, "@vblendvps Vx,Hx,Wx,Lx"}, {0x314b, "@vblendvpd Vx,Hx,Wx,Lx"},
    {0x314c, "@vpblendvb Vx,Hx,Wx,Lx"}, {0x3160, "pcmpestrm Vs,Ws,Ib"},
    {0x3161, "pcmpestri Vs,Ws,Ib"}, {0x3162, "pcmpistrm Vs,Ws,Ib"}, {0x3163, "pcmpistri Vs,Ws,Ib"},
    {0x33f0, "@rorx Gy,Ey,Ib"},
};

static char const *const av_x87m_[8] = {   // memory forms, by opcode d8..df then reg
    "fadds fmuls fcoms fcomps fsubs fsubrs fdivs fdivrs", "flds - fsts fstps fldenv fldcw fnstenv fnstcw",
    "fiaddl fimull ficoml ficompl fisubl fisubrl fidivl fidivrl", "fildl fisttpl fistl fistpl - fldt - fstpt",
    "faddl fmull fcoml fcompl fsubl fsubrl fdivl fdivrl", "fldl fisttpll fstl fstpl frstor - fnsave fnstsw",
    "fiadds fimuls ficoms ficomps fisubs fisubrs fidivs fidivrs", "filds fisttps fists fistps fbld fildll fbstp fistpll",
};
static char const *const av_x87r_[8] = {   // register forms: t %st,%st(i); i %st(i),%st; 1 %st(i)
    "fadd:t fmul:t fcom:1 fcomp:1 fsub:t fsubr:t fdiv:t fdivr:t", "fld:1 fxch:1 - - - - - -",
    "fcmovb:t fcmove:t fcmovbe:t fcmovu:t - - - -", "fcmovnb:t fcmovne:t fcmovnbe:t fcmovnu:t - fucomi:t fcomi:t -",
    "fadd:i fmul:i - - fsub:i fsubr:i fdiv:i fdivr:i", "ffree:1 - fst:1 fstp:1 fucom:1 fucomp:1 - -",
    "faddp:i fmulp:i - - fsubp:i fsubrp:i fdivp:i fdivrp:i", "- - - - - fucomip:t fcomip:t -",
};

// Word k (from 0) of a space-separated list; its length in *n, 0 if none.
static char const *av_dword_(char const *s, i32 k, i32 *n)
{
    for (; k > 0 && *s; s++) if (*s == ' ') k--;
    *n = 0;
    while (s[*n] && s[*n] != ' ' && s[*n] != '|') ++*n;
    return *n && !(*n == 1 && *s == '-') ? s : 0;
}

typedef struct {
    u8 const *p;
    iz  n;
    i32 i, mod, reg, rm, osz, vex, vl, vw, vvvv, vused, rex, bad;
    av_dop mem;
} av_dst;

static u64 av_dimm_(av_dst *S, i32 n)
{
    if (S->i + n > S->n) { S->bad = 1; return 0; }
    u64 v = av_rd_(S->p + S->i, n);
    S->i += n;
    return v;
}

static i64 av_dsx_(u64 v, i32 bytes)
{
    i32 s = 64 - 8*bytes;
    return s ? (i64)(v << s) >> s : (i64)v;
}

// ModRM and the memory operand it names
static void av_dmodrm_(av_dst *S, b32 a32)
{
    u8 b = (u8)av_dimm_(S, 1);
    S->mod = b >> 6;
    S->reg = (b >> 3 & 7) | (S->rex & 4 ? 8 : 0);
    S->rm  = (b & 7) | (S->rex & 1 ? 8 : 0);
    if (S->bad || S->mod == 3) return;
    av_dop *x = &S->mem;
    x->kind = DK_MEM;
    x->index = NOREG;
    x->scale = 1;
    x->a32 = (u8)a32;
    i32 dl = S->mod == 1 ? 1 : S->mod == 2 ? 4 : 0;
    if ((b & 7) == 4) {
        u8 sib = (u8)av_dimm_(S, 1);
        i32 ix = (sib >> 3 & 7) | (S->rex & 2 ? 8 : 0);
        x->scale = (u8)(1 << (sib >> 6));
        x->reg = (i8)((sib & 7) | (S->rex & 1 ? 8 : 0));
        if ((sib & 7) == 5 && S->mod == 0) { x->reg = NOREG; dl = 4; }
        if (ix != 4) x->index = (i8)ix;
        else if (x->reg == NOREG ? x->scale != 1 : ((x->reg & 7) != 4 || x->scale != 1)) x->index = 16;
    } else if ((b & 7) == 5 && S->mod == 0) {
        x->reg = RIP;
        dl = 4;
    } else {
        x->reg = (i8)S->rm;
    }
    x->nodisp = (u8)(dl == 0);
    x->foff = (u8)S->i;
    x->fsz = (u8)dl;
    x->v = dl ? av_dsx_(av_dimm_(S, dl), dl) : 0;
}

static av_dop av_dopreg_(i32 r, i32 size)
{
    av_dop o = {0};
    o.kind = DK_REG;
    o.reg = (i8)r;
    o.size = (u8)size;
    return o;
}

// One instruction at p (n bytes there), at offset at (for branch
// targets). Its length, or 0 if it is not one av_dis1_ knows.
static i32 av_dis1_(u8 const *p, iz n, iz at, av_dins *d)
{
    av_dst S = {0};
    S.p = p;
    S.n = n < 15 ? n : 15;
    av_zero_(d, (iz)sizeof(*d));
    u8 pf[16];
    i32 npf = 0, o66 = 0, a32 = 0, rep = 0, seg = 0;
    while (S.i < S.n) {
        u8 c = p[S.i];
        if (c == 0x66) o66 = 1;
        else if (c == 0x67) a32 = 1;
        else if (c == 0xf2 || c == 0xf3) rep = c;
        else if (c == 0x2e || c == 0x36 || c == 0x3e || c == 0x26 || c == 0x64 || c == 0x65) seg = c;
        else if (c != 0xf0) break;
        pf[npf++] = c;
        S.i++;
    }
    if (S.i < S.n && (p[S.i] & 0xf0) == 0x40) S.rex = p[S.i++];
    i32 op = (i32)av_dimm_(&S, 1), map = 0, mp = rep == 0xf3 ? 2 : rep == 0xf2 ? 3 : o66;
    if ((op == 0xc4 || op == 0xc5) && !S.rex && !o66 && !rep) {
        u32 b1 = (u32)av_dimm_(&S, 1), b2 = op == 0xc4 ? (u32)av_dimm_(&S, 1) : b1;
        S.vex = 1;
        S.rex = (b1 & 0x80 ? 0 : 4) | (op == 0xc5 ? 0 : (b1 & 0x40 ? 0 : 2) | (b1 & 0x20 ? 0 : 1));
        map = op == 0xc5 ? 1 : (i32)(b1 & 31);
        S.vw = op == 0xc4 && (b2 & 0x80);
        if (S.vw) S.rex |= 8;
        S.vvvv = (i32)(~b2 >> 3 & 15);
        S.vl = (b2 >> 2) & 1;
        mp = (i32)(b2 & 3);
        op = (i32)av_dimm_(&S, 1);
        if (map < 1 || map > 3) return 0;
    } else if (op == 0x0f) {
        op = (i32)av_dimm_(&S, 1);
        map = 1;
        if (op == 0x38 || op == 0x3a) {
            map = op == 0x38 ? 2 : 3;
            op = (i32)av_dimm_(&S, 1);
        }
    }
    if (S.bad) return 0;
    i32 w = (S.rex & 8) != 0;
    b32 used66 = 0, usedrep = 0, usedseg = 0;
    char buf[48];
    char const *t = 0;
    // the template
    if (map == 0) {
        static char const *const alu[] = {"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp"};
        static char const *const form[] = {"* Eb,Gb", "* Ev,Gv", " Gb,Eb", " Gv,Ev", " Ab,Ib", " Av,Iz"};
        char const *f = 0, *mn = 0;
        if (op < 0x40 && (op & 7) < 6) { mn = alu[op >> 3]; f = form[op & 7]; }
        else if (op >= 0x50 && op < 0x58) t = "^push Zv";
        else if (op >= 0x58 && op < 0x60) t = "^pop Zv";
        else if (op >= 0x70 && op < 0x80) { mn = av_ccn_[op & 15]; f = " Jb"; }
        else if (op >= 0x91 && op < 0x98) t = "xchg Zv,Av";
        else if (op >= 0xb0 && op < 0xb8) t = "mov Zb,Ib";
        else if (op >= 0xb8 && op < 0xc0) t = w ? "movabs Zv,Iv" : "mov Zv,Iv";
        else if (op == 0x90) {
            if (S.rex & 1) t = "xchg Zv,Av";
            else if (rep == 0xf3) { t = "pause"; usedrep = 1; }
            else t = o66 ? "xchg Zv,Av" : "nop";
        }
        else if (op == 0x98 || op == 0x99) {
            i32 k = w ? 2 : o66 ? 0 : 1;
            t = op == 0x98 ? (char const *const[]){"cbtw", "cwtl", "cltq"}[k]
                           : (char const *const[]){"cwtd", "cltd", "cqto"}[k];
            used66 = o66;
        }
        else if (op >= 0xd8 && op <= 0xdf) t = "x87";
        else t = av_map1_[op];
        if (mn) {
            i32 k = 0;
            if (f[1] == 'J') buf[k++] = 'j';
            for (char const *s = mn; *s; s++) buf[k++] = *s;
            for (char const *s = f; *s; s++) buf[k++] = *s;
            buf[k] = 0;
            t = buf;
        }
    } else if (map == 1) {
        char const *cf = op >= 0x40 && op < 0x50 ? "cmov" : op >= 0x80 && op < 0x90 ? "j"
                       : op >= 0x90 && op < 0xa0 ? "set" : 0;
        if (cf && !S.vex) {
            i32 k = 0;
            for (char const *s = cf; *s; s++) buf[k++] = *s;
            for (char const *s = av_ccn_[op & 15]; *s; s++) buf[k++] = *s;
            char const *f = cf[0] == 'c' ? " Gv,Ev" : cf[0] == 'j' ? " Jz" : " Eb";
            for (char const *s = f; *s; s++) buf[k++] = *s;
            buf[k] = 0;
            t = buf;
        } else if (op >= 0xc8 && op < 0xd0 && !S.vex) {
            t = "bswap Zv";
        } else if (op == 0x01 && !S.vex && S.i < S.n) {
            u8 c = p[S.i];
            t = c == 0xd0 ? "xgetbv" : c == 0xd1 ? "xsetbv" : c == 0xf9 ? "rdtscp" : 0;
            if (t) S.i++;
        } else if (op == 0x1e && rep == 0xf3 && S.i < S.n && (p[S.i] == 0xfa || p[S.i] == 0xfb)) {
            t = p[S.i++] == 0xfa ? "endbr64" : "endbr32";
            usedrep = 1;
        } else if (op == 0x77) {
            t = !S.vex ? "emms" : S.vl ? "@vzeroall" : "@vzeroupper";
        } else if (op == 0xae || op == 0xc7) {
            t = "special";
        } else if (av_map2_[op]) {
            t = av_map2_[op];
        } else if (mp == 1 && av_p66_((u8)op)) {
            i32 k = 0;
            for (char const *s = av_p66_((u8)op); *s; s++) buf[k++] = *s;
            b32 sh = op == 0xd1 || op == 0xd2 || op == 0xd3 || op == 0xe1 || op == 0xe2 || op == 0xf1 || op == 0xf2
                  || op == 0xf3;   // shifts: the count is an xmm register at any size
            for (char const *s = sh ? " Vx,Hx,Ws" : " Vx,Hx,Wx"; *s; s++) buf[k++] = *s;
            buf[k] = 0;
            t = buf;
            used66 = 1;
        }
        if (t && t != buf) {   // the alternative for the mandatory prefix
            i32 nb = 0;
            for (char const *s = t; *s; s++) nb += *s == '|';
            if (nb) {
                i32 k = mp;
                char const *s = t;
                for (i32 j = 0; j < k && *s; s++) if (*s == '|') j++;
                if (!*s || *s == '|') {   // none for it: 66 is the operand size
                    if (mp != 1 || S.vex || t[0] == '|') return 0;
                    s = t;
                    k = 0;
                } else if (k) {
                    if (k == 1) used66 = 1; else usedrep = 1;
                }
                i32 j = 0;
                while (s[j] && s[j] != '|' && j < 47) { buf[j] = s[j]; j++; }
                buf[j] = 0;
                t = buf;
            }
        }
    } else if (S.vex && map == 2 && mp == 1 && ((op >= 0x96 && op <= 0x9f) || (op >= 0xa6 && op <= 0xaf)
                                               || (op >= 0xb6 && op <= 0xbf))) {
        static char const *const fn[] = {"fmaddsub", "fmsubadd", "fmadd", "fmadd", "fmsub", "fmsub",
                                         "fnmadd", "fnmadd", "fnmsub", "fnmsub"};
        i32 lo = op & 15, k = 0;
        b32 sc = lo >= 9 && (lo & 1);
        buf[k++] = '@';
        buf[k++] = 'v';
        for (char const *s = fn[lo - 6]; *s; s++) buf[k++] = *s;
        for (char const *s = op < 0xa0 ? "132" : op < 0xb0 ? "213" : "231"; *s; s++) buf[k++] = *s;
        buf[k++] = sc ? 's' : 'p';
        buf[k++] = S.vw ? 'd' : 's';
        for (char const *s = sc ? " Vs,Hs,Ws" : " Vx,Hx,Wx"; *s; s++) buf[k++] = *s;
        buf[k] = 0;
        t = buf;
    } else {
        for (i32 pass = 0; pass < 2 && !t; pass++) {   // then 66 as the operand size (movbe)
            u32 key = (u32)map << 12 | (u32)(pass ? 0 : mp) << 8 | (u32)op;
            for (i32 k = 0; k < countof(av_map3_); k++) if (av_map3_[k].key == key) t = av_map3_[k].t;
            if (t && !pass && mp == 1) used66 = 1;
            else if (t && !pass && mp) usedrep = 1;
            if (mp != 1 || S.vex) break;
        }
    }
    if (!t) return 0;
    // flags and the mnemonic
    b32 d64 = 0, vonly = 0, sfx = 0;
    i32 grp = -1, x87 = t[0] == 'x' && t[1] == '8';
    if (*t == '@') { vonly = 1; t++; }
    if (*t == '^') { d64 = 1; t++; }
    if (*t == '#') {
        grp = 0;
        for (t++; *t >= '0' && *t <= '9'; t++) grp = grp*10 + *t - '0';
    }
    char const *mn = t;
    while (*t && *t != ' ') t++;
    i32 mnl = (i32)(t - mn);
    if (*t == ' ') t++;
    char const *ops = t;
    if (vonly && !S.vex) return 0;
    b32 xmm = 0, needm = grp >= 0 || x87 || (map == 1 && (op == 0xae || op == 0xc7));
    for (char const *s = ops; *s; s++) {
        if (s == ops || s[-1] == ',') {
            if (*s == 'V' || *s == 'W' || *s == 'U' || *s == 'H') xmm = 1;
            if (*s == 'E' || *s == 'G' || *s == 'K' || *s == 'M' || *s == 'V' || *s == 'W' || *s == 'U' || *s == 'S') needm = 1;
        }
    }
    if (S.vex && !xmm && !vonly && !(map == 1 && op == 0xae)) return 0;
    if (needm) av_dmodrm_(&S, a32);
    if (S.bad) return 0;
    if (grp >= 0) {
        i32 gl;
        mn = av_dword_(av_grp_[grp], S.reg & 7, &gl);
        if (!mn) return 0;
        mnl = gl;
        if (*mn == '^') { d64 = 1; mn++; mnl--; }
        if (grp == 6 && (S.reg & 7) >= 2 && (S.reg & 7) <= 5) d->star = 1;
        if (grp == 3 && (S.reg & 7) < 2) ops = op == 0xf6 ? "Eb,Ib" : "Ev,Iz";   // test $imm
        if (grp == 6 && ((S.reg & 7) == 3 || (S.reg & 7) == 5) && S.mod == 3) return 0;
        if (grp == 8 && S.mod == 3) mnl = 3;   // nop %eax
    }
    if (x87) {
        i32 k = op - 0xd8, r = S.reg & 7, l;
        if (S.mod != 3) {
            mn = av_dword_(av_x87m_[k], r, &l);
            if (!mn) return 0;
            mnl = l;
            ops = "Mb";
        } else {
            static char const *const d9[] = {"fchs", "fabs", 0, 0, "ftst", "fxam", 0, 0, "fld1", "fldl2t",
                "fldl2e", "fldpi", "fldlg2", "fldln2", "fldz", 0, "f2xm1", "fyl2x", "fptan", "fpatan",
                "fxtract", "fprem1", "fdecstp", "fincstp", "fprem", "fyl2xp1", "fsqrt", "fsincos",
                "frndint", "fscale", "fsin", "fcos"};
            i32 rm = S.rm & 7, c = 0xc0 | r << 3 | rm;
            ops = "";
            mn = 0;
            if (k == 1 && c >= 0xe0) mn = d9[c - 0xe0];
            else if (k == 1 && c == 0xd0) mn = "fnop";
            else if (k == 2 && c == 0xe9) mn = "fucompp";
            else if (k == 3 && c == 0xe2) mn = "fnclex";
            else if (k == 3 && c == 0xe3) mn = "fninit";
            else if (k == 6 && c == 0xd9) mn = "fcompp";
            else if (k == 7 && c == 0xe0) { mn = "fnstsw"; ops = "Aw"; }
            if (mn) {
                mnl = 0;
                while (mn[mnl]) mnl++;
            } else {
                mn = av_dword_(av_x87r_[k], r, &l);
                if (!mn) return 0;
                mnl = l - 2;
                char f = mn[l - 1];
                ops = f == 't' ? "Ft,Fi" : f == 'i' ? "Fi,Ft" : "Fi";
            }
        }
    }
    if (map == 1 && op == 0xae) {   // fences, mxcsr, fxsave
        static char const *const mem[] = {"fxsave", "fxrstor", "ldmxcsr", "stmxcsr", "xsave", "xrstor",
                                          "xsaveopt", "clflush"};
        i32 r = S.reg & 7;
        mn = S.mod == 3 ? (r == 5 ? "lfence" : r == 6 ? "mfence" : r == 7 ? "sfence" : 0) : mem[r];
        if (!mn || (S.vex && (S.mod == 3 || (r != 2 && r != 3))) || rep || o66) return 0;
        if (S.vex) mn = r == 2 ? "vldmxcsr" : "vstmxcsr";
        vonly = S.vex;
        mnl = 0;
        while (mn[mnl]) mnl++;
        ops = S.mod == 3 ? "" : "Mb";
    }
    if (map == 1 && op == 0xc7) {
        i32 r = S.reg & 7;
        if (S.vex || (r != 1 && r != 6 && r != 7) || (r == 1) != (S.mod != 3)) return 0;
        mn = r == 1 ? (w ? "cmpxchg16b" : "cmpxchg8b") : r == 6 ? "rdrand" : rep == 0xf3 ? "rdpid" : "rdseed";
        if (rep == 0xf3 && r == 7) usedrep = 1, w = 1;
        mnl = 0;
        while (mn[mnl]) mnl++;
        ops = r == 1 ? "Mq" : "Ev";
    }
    if (map == 1 && (op == 0x12 || op == 0x16) && mp == 0 && S.mod == 3) {
        mn = op == 0x12 ? "movhlps" : "movlhps";
        mnl = 7;
        ops = "Vs,Hs,Us";
    }
    S.osz = w ? 8 : o66 && !used66 ? 2 : d64 ? 8 : 4;
    if (o66 && !used66 && !xmm) used66 = 1;
    // operands
    i32 esz = 0, sized = 0, vh = 0;
    for (char const *s = ops; *s && d->nop < 5;) {
        char c0 = s[0], c1 = s[1];
        if (!c1) return 0;
        s += 2;
        if (*s == ',') s++;
        av_dop *o = &d->op[d->nop];
        i32 sz = c1 == 'b' ? 1 : c1 == 'w' ? 2 : c1 == 'd' ? 4 : c1 == 'q' ? 8 : c1 == 'v' ? S.osz
               : c1 == 'y' ? (w ? 8 : 4) : c1 == 'z' ? (S.osz == 2 ? 2 : 4) : c1 == 'x' ? (S.vl ? 32 : 16)
               : c1 == 's' ? 16 : S.osz;
        switch (c0) {
        case 'E': case 'M': case 'W': case 'U':
            if (S.mod == 3) {
                if (c0 == 'M') return 0;
                *o = av_dopreg_(S.rm, c0 == 'E' ? sz : sz < 16 ? 16 : sz);
                if (c0 == 'E') { o->sized = 1; sized = 1; }
            } else {
                if (c0 == 'U') return 0;
                *o = S.mem;
                usedseg = 1;
                if (c0 == 'E' && !esz) esz = sz;
            }
            break;
        case 'G': case 'K':   // K: not a size (crc32)
            *o = av_dopreg_(S.reg, sz);
            o->sized = c0 == 'G';
            sized |= c0 == 'G';
            break;
        case 'V':
            *o = av_dopreg_(S.reg, sz);
            break;
        case 'H':
            if (!S.vex || (c1 == 'm' && S.mod != 3)) continue;
            *o = av_dopreg_(S.vvvv, c1 == 'm' ? 16 : sz);
            vh = 1;
            break;
        case 'B':
            *o = av_dopreg_(S.vvvv, sz);
            o->sized = 1;
            vh = 1;
            break;
        case 'L':
            *o = av_dopreg_((i32)(av_dimm_(&S, 1) >> 4), sz);
            break;
        case 'Z':
            *o = av_dopreg_((op & 7) | (S.rex & 1 ? 8 : 0), sz);
            o->sized = 1;
            sized = 1;
            break;
        case 'S':
            if ((S.reg & 7) > 5) return 0;
            *o = av_dopreg_(S.reg & 7, 3);
            break;
        case 'F':
            o->kind = DK_ST;
            o->v = c1 == 'i' ? S.rm & 7 : -1;
            break;
        case 'X': case 'Y':
            o->kind = DK_MEM;
            o->reg = c0 == 'X' ? RSI : RDI;
            o->index = NOREG;
            o->scale = 1;
            o->nodisp = 1;
            o->a32 = (u8)a32;
            if (c0 == 'X') usedseg = 1;
            else o->seg = 1;   // never a segment
            break;
        case 'A':
            if (c1 == '1') o->kind = DK_ONE;
            else if (c1 == '0') *o = av_dopreg_(0, 16);
            else {
                *o = av_dopreg_(c1 == 'c' ? RCX : c1 == 'd' ? RDX : RAX,
                              c1 == 'b' || c1 == 'c' ? 1 : c1 == 'v' ? S.osz : 2);
                if (c1 == 'v' || c1 == 'b') { o->sized = 1; sized = 1; }
                if (c1 == 'd') o->size = 5;   // (%dx)
            }
            break;
        case 'I': {
            i32 n = c1 == 'b' || c1 == 's' ? 1 : c1 == 'w' ? 2 : c1 == 'v' ? (w ? 8 : 4) : (S.osz == 2 ? 2 : 4);
            o->kind = DK_IMM;
            o->foff = (u8)S.i;
            o->fsz = (u8)n;
            u64 v = av_dimm_(&S, n);
            o->size = (u8)(c1 == 'b' || c1 == 'w' ? n : S.osz);
            o->v = c1 == 'b' || c1 == 'w' ? (i64)v : av_dsx_(v, n);
            break;
        }
        case 'J': {
            i32 n = c1 == 'b' ? 1 : S.osz == 2 ? 2 : 4;   // objdump's 16 bits with 66
            o->kind = DK_REL;
            o->foff = (u8)S.i;
            o->fsz = (u8)n;
            o->v = av_dsx_(av_dimm_(&S, n), n);
            break;
        }
        default:
            return 0;
        }
        if (o->kind == DK_REG && o->size == 1 && o->reg >= 4 && o->reg < 8 && !S.rex && !S.vex) o->reg += 12;
        d->nop++;
    }
    if (S.bad || (S.vex && !vh && S.vvvv)) return 0;
    d->len = S.i;
    for (i32 k = 0; k < d->nop; k++) if (d->op[k].kind == DK_REL) d->op[k].v += at + d->len;
    // the mnemonic's text
    i32 k = 0;
    if (S.vex && !vonly) d->mn[k++] = 'v';
    char sl = S.osz == 1 ? 'b' : S.osz == 2 ? 'w' : S.osz == 4 ? 'l' : 'q';
    for (i32 j = 0; j < mnl && k < 20; j++) {
        char c = mn[j];
        if (c == '%') d->mn[k++] = sl;
        else if (c == '&') d->mn[k++] = w ? 'q' : 'd';
        else if (c == '*') sfx = 1;
        else d->mn[k++] = c;
    }
    if (sfx && !sized && esz) d->mn[k++] = esz == 1 ? 'b' : esz == 2 ? 'w' : esz == 4 ? 'l' : 'q';
    b32 rel = d->nop && d->op[0].kind == DK_REL;
    if ((d64 || (rel && d->op[0].fsz > 1)) && S.osz == 2 && !sized) d->mn[k++] = 'w';   // objdump's pushw, jnew
    if (rel && S.osz == 2) d->op[0].v &= 0xffff;
    if (S.vex && S.mod != 3 && mp && ((op == 0x5a && mp == 1) || (op == 0xe6 && mp != 2))) d->mn[k++] = S.vl ? 'y' : 'x';
    b32 jcc = rel && ((map == 0 && ((op >= 0x70 && op < 0x80) || (op >= 0xe0 && op < 0xe4)))
                      || (map == 1 && op >= 0x80 && op < 0x90));
    if (jcc && (seg == 0x2e || seg == 0x3e)) {   // branch hints
        d->mn[k++] = ',';
        d->mn[k++] = 'p';
        d->mn[k++] = seg == 0x2e ? 'n' : 't';
    }
    d->mn[k] = 0;
    if (map == 0 && op == 0x63 && !w) av_cpy_(d->mn, "movsxd", 7);
    if (map == 1 && op == 0xae && S.mod != 3 && w && ((S.reg & 7) < 2 || ((S.reg & 7) > 3 && (S.reg & 7) < 7))) {
        av_cpy_(d->mn + k, "64", 3);
    }
    if (map == 1 && op == 0xc2) {   // cmpps $k: cmpltps and the like
        static char const *const pr[] = {"eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord", "eq_uq",
            "nge", "ngt", "false", "neq_oq", "ge", "gt", "true", "eq_os", "lt_oq", "le_oq", "unord_s",
            "neq_us", "nlt_uq", "nle_uq", "ord_s", "eq_us", "nge_uq", "ngt_uq", "false_os", "neq_os",
            "ge_oq", "gt_oq", "true_us"};
        i64 v = d->op[d->nop - 1].v;
        if (v < (S.vex ? 32 : 8)) {
            char s0 = d->mn[k - 2], s1 = d->mn[k - 1];
            k = S.vex;
            d->mn[0] = 'v';
            for (char const *s = "cmp"; *s; s++) d->mn[k++] = *s;
            for (char const *s = pr[v]; *s; s++) d->mn[k++] = *s;
            d->mn[k++] = s0;
            d->mn[k++] = s1;
            d->mn[k] = 0;
            d->nop--;
        }
    }
    if (map == 3 && op == 0x44 && mp == 1) {   // pclmulqdq $k: pclmullqhqdq and the like
        i64 v = d->op[d->nop - 1].v;
        if ((v & 0xee) == 0) {
            k = S.vex;
            d->mn[0] = 'v';
            for (char const *t = v & 1 ? "pclmulhq" : "pclmullq"; *t; t++) d->mn[k++] = *t;
            for (char const *t = v & 0x10 ? "hqdq" : "lqdq"; *t; t++) d->mn[k++] = *t;
            d->mn[k] = 0;
            d->nop--;
        }
    }
    // prefixes nothing used, by name
    b32 hasmem = 0, str = map == 0 && ((op >= 0xa4 && op <= 0xa7) || (op >= 0xaa && op <= 0xaf));
    for (i32 j = 0; j < d->nop; j++) hasmem |= d->op[j].kind == DK_MEM;
    i32 pl = 0, last66 = -1, lastrep = -1, lastseg = -1;
    for (i32 j = 0; j < npf; j++) {
        if (pf[j] == 0x66) last66 = j;
        if (pf[j] == 0xf2 || pf[j] == 0xf3) lastrep = j;
        if (pf[j] != 0x66 && pf[j] != 0x67 && pf[j] != 0xf0 && pf[j] != 0xf2 && pf[j] != 0xf3) lastseg = j;
    }
    if (jcc && (seg == 0x2e || seg == 0x3e)) {
        // a branch hint: in the mnemonic
    } else if ((seg == 0x64 || seg == 0x65) && hasmem && usedseg) {
        for (i32 j = 0; j < d->nop; j++) if (d->op[j].kind == DK_MEM && !d->op[j].seg) d->op[j].seg = (u8)seg;
    } else {
        lastseg = -1;
    }
    for (i32 j = 0; j < npf; j++) {
        u8 c = pf[j];
        char const *s = 0;
        if (c == 0x66) s = j == last66 && used66 ? 0 : "data16 ";
        else if (c == 0x67) s = hasmem ? 0 : "addr32 ";
        else if (c == 0xf0) s = "lock ";
        else if (c == 0xf2 || c == 0xf3) {
            if (j == lastrep && usedrep) s = 0;
            else if (str && c == 0xf3) s = op == 0xa6 || op == 0xa7 || op == 0xae || op == 0xaf ? "repz " : "rep ";
            else s = c == 0xf3 ? "repz " : (rel && !(map == 0 && op >= 0xe0 && op < 0xe4)) || (map == 0 && (op == 0xc3 || op == 0xc2))
                                 || d->star ? "bnd " : "repnz ";
        } else if (j != lastseg) {
            s = c == 0x2e ? "cs " : c == 0x36 ? "ss " : c == 0x26 ? "es " : c == 0x64 ? "fs " : c == 0x65 ? "gs "
              : d->star ? "notrack " : "ds ";
        }
        for (; s && *s && pl < 30; s++) d->pfx[pl++] = *s;
    }
    d->pfx[pl] = 0;
    return d->len;
}

// The listing: GNU as source for an object. Each instruction is its
// bytes, with its text as a comment; relocations are .reloc directives
// (.quad in data), so the source assembles back to the same object.
typedef struct {
    av_module *m;
    av_obj    *o;
    av_buf     b;
    i32        sec, nr, ns;
    i32       *ri, *si;   // the section's relocations by offset, symbols by value
    u8        *kind;      // code: per byte, below
} av_lst;

enum { LK_INSN = 1, LK_RAW = 2, LK_TAB = 3, LK_SYM = 0x40, LK_LBL = 0x80 };

static i32 av_relsize_(u32 t)
{
    switch (t) {
    case R_X86_64_64: case R_X86_64_DTPMOD64: case R_X86_64_DTPOFF64: case R_X86_64_TPOFF64:
    case R_X86_64_PC64: case 25: case 27: case 28: case 29: case 30: case 31: case R_X86_64_SIZE64:
    case 38: return 8;
    case R_X86_64_16: case R_X86_64_PC16: return 2;
    case R_X86_64_8: case R_X86_64_PC8: return 1;
    case R_X86_64_NONE: case 35: return 0;
    default: return 4;
    }
}

static char const *av_relname_(u32 t)
{
    static char const *const n[] = {"NONE", "64", "PC32", "GOT32", "PLT32", "COPY", "GLOB_DAT",
        "JUMP_SLOT", "RELATIVE", "GOTPCREL", "32", "32S", "16", "PC16", "8", "PC8", "DTPMOD64",
        "DTPOFF64", "TPOFF64", "TLSGD", "TLSLD", "DTPOFF32", "GOTTPOFF", "TPOFF32", "PC64",
        "GOTOFF64", "GOTPC32", "GOT64", "GOTPCREL64", "GOTPC64", "GOTPLT64", "PLTOFF64", "SIZE32",
        "SIZE64", "GOTPC32_TLSDESC", "TLSDESC_CALL", "TLSDESC", "IRELATIVE", "RELATIVE64", "", "",
        "GOTPCRELX", "REX_GOTPCRELX"};
    return t < (u32)countof(n) && n[t][0] ? n[t] : 0;
}

static void av_lsthex2_(av_lst *L, u8 c)
{
    av_putstr_(L->m, &L->b, S("0x"));
    av_put1_(L->m, &L->b, "0123456789abcdef"[c >> 4]);
    av_put1_(L->m, &L->b, "0123456789abcdef"[c & 15]);
}

// A name, quoted when as would not take it bare (sec: in .section, where
// it may have a '-')
static void av_lstname_(av_module *m, av_buf *b, av_str s, b32 sec)
{
    b32 q = !s.len || (s.data[0] >= '0' && s.data[0] <= '9');
    for (iz i = 0; i < s.len; i++) {
        char c = s.data[i];
        if (!((c | 32) >= 'a' && (c | 32) <= 'z') && !(c >= '0' && c <= '9') && c != '_' && c != '.' && c != '$'
                && !(sec && c == '-')) q = 1;
    }
    if (!q) { av_putstr_(m, b, s); return; }
    av_put1_(m, b, '"');
    for (iz i = 0; i < s.len; i++) {
        if (s.data[i] == '"' || s.data[i] == '\\') av_put1_(m, b, '\\');
        av_put1_(m, b, s.data[i]);
    }
    av_put1_(m, b, '"');
}

static void av_lstsym_(av_lst *L, av_buf *b, i32 sym)
{
    av_osym *s = &L->o->syms[sym];
    av_lstname_(L->m, b, s->type == STT_SECTION && s->sec > 0 ? L->o->secs[s->sec].name : s->name, 0);
}

// A relocation's target: sym@KIND+addend, the addend moved by adj
static void av_lstexpr_(av_lst *L, av_buf *b, av_orel *r, i64 adj, b32 kind)
{
    static const struct { u8 t; char const *s; } k[] = {
        {R_X86_64_PLT32, "@PLT"}, {R_X86_64_GOTPCREL, "@GOTPCREL"}, {R_X86_64_GOTPCRELX, "@GOTPCREL"},
        {R_X86_64_REX_GOTPCRELX, "@GOTPCREL"}, {R_X86_64_TLSGD, "@TLSGD"}, {R_X86_64_TLSLD, "@TLSLD"},
        {R_X86_64_DTPOFF32, "@DTPOFF"}, {R_X86_64_GOTTPOFF, "@GOTTPOFF"}, {R_X86_64_TPOFF32, "@TPOFF"},
        {R_X86_64_SIZE32, "@SIZE"}, {3, "@GOT"}, {25, "@GOTOFF"}, {34, "@TLSDESC"},
    };
    if (r->sym) av_lstsym_(L, b, r->sym);
    for (i32 i = 0; kind && i < countof(k); i++) if (k[i].t == r->type) av_putstr_(L->m, b, av_cstr_(k[i].s));
    i64 a = (i64)((u64)r->add + (u64)adj);
    if (a > 0 && r->sym) av_put1_(L->m, b, '+');
    if (a || !r->sym) av_putdec_(L->m, b, a);
}

// The relocation at off in the section, or null
static av_orel *av_lstrel_(av_lst *L, i64 off)
{
    av_osec *s = &L->o->secs[L->sec];
    i32 lo = 0, hi = L->nr;
    while (lo < hi) {
        i32 mid = (lo + hi) / 2;
        if (s->rels[L->ri[mid]].off < off) lo = mid + 1; else hi = mid;
    }
    return lo < L->nr && s->rels[L->ri[lo]].off == off ? &s->rels[L->ri[lo]] : 0;
}

// The first symbol at off in the section, or -1
static i32 av_lstsymat_(av_lst *L, i64 off)
{
    i32 lo = 0, hi = L->ns;
    while (lo < hi) {
        i32 mid = (lo + hi) / 2;
        if (L->o->syms[L->si[mid]].value < off) lo = mid + 1; else hi = mid;
    }
    return lo < L->ns && L->o->syms[L->si[lo]].value == off ? L->si[lo] : -1;
}

static void av_lstlabel_(av_lst *L, av_buf *b, i64 off)
{
    i32 s = av_lstsymat_(L, off);
    if (s >= 0) { av_lstsym_(L, b, s); return; }
    av_fmt_(L->m, b, ".L%d_", L->sec);
    i32 k = 0;
    char h[16];
    do h[k++] = "0123456789abcdef"[off & 15]; while (off >>= 4);
    while (k) av_put1_(L->m, b, h[--k]);
}

static b32 av_haslabel_(av_lst *L, i64 off)
{
    return off >= 0 && off < L->o->secs[L->sec].b.len && (L->kind[off] & LK_LBL) && (L->kind[off] & 3) != LK_RAW;
}

static void av_putshex_(av_module *m, av_buf *b, i64 v)
{
    if (v < 0) av_put1_(m, b, '-');
    av_puthex_(m, b, v < 0 ? -(u64)v : (u64)v);
}

// One operand in AT&T syntax; with L, relocated fields and branch targets
// by name.
static void av_dopfmt_(av_module *m, av_buf *b, av_dins *d, av_dop *o, av_lst *L, i64 at)
{
    static char const *const hb[] = {"ah", "ch", "dh", "bh"}, *const sr[] = {"es", "cs", "ss", "ds", "fs", "gs"};
    av_orel *r = L && o->fsz ? av_lstrel_(L, at + o->foff) : 0;
    u32 t = r ? r->type : 0;
    b32 pc = t == R_X86_64_PC32 || t == R_X86_64_PLT32 || t == R_X86_64_GOTPCREL || t == R_X86_64_PC16
          || t == R_X86_64_PC8 || t == R_X86_64_TLSGD || t == R_X86_64_TLSLD || t == R_X86_64_GOTTPOFF
          || t == R_X86_64_GOTPC32 || t == R_X86_64_GOTPCRELX || t == R_X86_64_REX_GOTPCRELX || t == 34;
    i64 adj = pc ? d->len - o->foff : 0;
    switch (o->kind) {
    case DK_REG:
        av_put1_(m, b, '%');
        if (o->size >= 16) av_fmt_(m, b, o->size == 16 ? "xmm%d" : "ymm%d", o->reg);
        else if (o->size == 3) av_putstr_(m, b, av_cstr_(sr[o->reg]));
        else if (o->size == 5) { b->len--; av_putstr_(m, b, S("(%dx)")); }
        else if (o->reg >= 16) av_putstr_(m, b, av_cstr_(hb[o->reg - 16]));
        else {
            char const *const *n = o->size == 8 ? av_r64_ : o->size == 4 ? av_r32_ : o->size == 2 ? av_r16_ : av_r8_;
            av_putstr_(m, b, av_cstr_(n[o->reg]));
        }
        break;
    case DK_ST:
        av_putstr_(m, b, S("%st"));
        if (o->v >= 0) av_fmt_(m, b, "(%D)", o->v);
        break;
    case DK_ONE:
        av_putstr_(m, b, S("$1"));
        break;
    case DK_IMM:
        av_put1_(m, b, '$');
        if (r) av_lstexpr_(L, b, r, adj, 1);
        else av_puthex_(m, b, o->size >= 8 ? (u64)o->v : (u64)o->v & (((u64)1 << 8*o->size) - 1));
        break;
    case DK_REL:
        if (r) av_lstexpr_(L, b, r, adj, 1);
        else if (L && av_haslabel_(L, o->v)) av_lstlabel_(L, b, o->v);
        else av_puthex_(m, b, (u64)o->v);
        break;
    case DK_MEM:
        if (o->seg > 1) av_putstr_(m, b, o->seg == 0x64 ? S("%fs:") : S("%gs:"));
        if (r) av_lstexpr_(L, b, r, adj, 1);
        else if (o->reg == NOREG && o->index == NOREG) av_puthex_(m, b, o->a32 ? (u64)o->v & 0xffffffff : (u64)o->v);
        else if (!o->nodisp || o->reg == NOREG) av_putshex_(m, b, o->v);
        if (o->reg == NOREG && o->index == NOREG) break;
        av_put1_(m, b, '(');
        char const *const *n = o->a32 ? av_r32_ : av_r64_;
        if (o->reg == RIP) av_putstr_(m, b, o->a32 ? S("%eip") : S("%rip"));
        else if (o->reg != NOREG) av_fmt_(m, b, "%%%s", n[o->reg]);
        if (o->index != NOREG) {
            av_fmt_(m, b, ",%%%s,%d", o->index == 16 ? (o->a32 ? "eiz" : "riz") : n[o->index], o->scale);
        }
        av_put1_(m, b, ')');
        break;
    }
}

// The instruction in AT&T syntax: operands reversed (not enter's)
static void av_disfmt_(av_module *m, av_buf *b, av_dins *d, av_lst *L, i64 at)
{
    av_putstr_(m, b, av_cstr_(d->pfx));
    av_putstr_(m, b, av_cstr_(d->mn));
    b32 rev = !(d->nop == 2 && d->op[0].kind == DK_IMM && d->op[1].kind == DK_IMM);
    for (i32 i = 0; i < d->nop; i++) {
        av_put1_(m, b, i ? ',' : ' ');
        av_dop *o = &d->op[rev ? d->nop - 1 - i : i];
        if (d->star && o->kind != DK_REL) av_put1_(m, b, '*');
        av_dopfmt_(m, b, d, o, L, at);
    }
}

// Sort ix[0..n) by key (shell sort: the input is nearly sorted)
static void av_lstsort_(i32 *ix, i64 const *key, i32 n)
{
    for (i32 gap = n / 2; gap > 0; gap = gap == 2 ? 1 : gap * 5 / 11) {
        for (i32 i = gap; i < n; i++) {
            i32 x = ix[i], j = i;
            for (; j >= gap && key[ix[j - gap]] > key[x]; j -= gap) ix[j] = ix[j - gap];
            ix[j] = x;
        }
    }
}

// Code: which bytes start instructions, which are jump tables (anvil's:
// lea of a table after the code, then movslq through it; its size from
// the cmp before) and which are only bytes; branch targets get labels.
static void av_lstscan_(av_lst *L)
{
    av_osec *s = &L->o->secs[L->sec];
    iz n = s->b.len;
    u8 const *p = s->b.data;
    u8 *k = L->kind = NEW(L->m, n + 1, u8), *rs = NEW(L->m, n + 1, u8);
    for (i32 i = 0; i < L->ns; i++) {
        i64 v = L->o->syms[L->si[i]].value;
        if (v >= 0 && v < n) k[v] |= LK_SYM;
    }
    for (i32 i = 0; i < L->nr; i++) {
        av_orel *r = &s->rels[L->ri[i]];
        rs[r->off] = (u8)(av_relsize_(r->type) | 0x80);
    }
    struct { i64 at, n; } *tab = 0;
    i32 ntab = 0, ctab = 0, age = 99;
    i64 cmpv = 0;
    for (iz pos = 0; pos < n;) {
        i32 t = -1;
        for (i32 i = 0; i < ntab; i++) if (tab[i].at == pos) t = i;
        if (t >= 0) {
            iz q = pos;
            for (i64 e = 0; e < tab[t].n && q + 4 <= n; e++, q += 4) {
                if (rs[q] || rs[q + 1] || rs[q + 2] || rs[q + 3] || (k[q + 1] | k[q + 2] | k[q + 3]) & LK_SYM) break;
                if (q > pos && k[q] & LK_SYM) break;
                k[q] |= LK_TAB;
                i64 to = pos + av_dsx_(av_rd_(p + q, 4), 4);
                if (to >= 0 && to < n) k[to] |= LK_LBL;
            }
            if (q > pos) { pos = q; age = 99; continue; }
        }
        av_dins d;
        i32 len = av_dis1_(p + pos, n - pos, pos, &d);
        b32 ok = len > 0 && !rs[pos];
        for (i32 j = 1; ok && j < len; j++) {
            if (k[pos + j] & LK_SYM) ok = 0;
            for (i32 i = 0; i < ntab; i++) if (tab[i].at == pos + j) ok = 0;
            if (rs[pos + j]) {
                b32 f = 0;
                for (i32 o = 0; o < d.nop; o++) f |= d.op[o].foff == j && d.op[o].fsz == (rs[pos + j] & 0x7f);
                ok = f;
            }
        }
        if (!ok) {
            k[pos++] |= LK_RAW;
            age = 99;
            continue;
        }
        k[pos] |= LK_INSN;
        for (i32 o = 0; o < d.nop; o++) {
            if (d.op[o].kind == DK_REL && !rs[pos + d.op[o].foff] && d.op[o].v >= 0 && d.op[o].v < n) k[d.op[o].v] |= LK_LBL;
        }
        age++;
        if (d.mn[0] == 'c' && d.mn[1] == 'm' && d.mn[2] == 'p' && d.nop == 2 && d.op[1].kind == DK_IMM
                && d.op[0].kind == DK_REG && d.op[0].reg == RAX) {
            cmpv = d.op[1].v;
            age = 0;
        }
        av_dop *x = &d.op[1];
        if (age <= 4 && d.mn[0] == 'l' && d.mn[1] == 'e' && d.nop == 2 && x->kind == DK_MEM && x->reg == RIP
                && !rs[pos + x->foff]) {
            i64 to = pos + len + x->v;
            av_dins e;
            if (to > pos + len && to < n && av_dis1_(p + pos + len, n - pos - len, pos + len, &e) && e.nop == 2
                    && e.mn[0] == 'm' && e.mn[3] == 's' && e.mn[4] == 'l' && e.op[1].kind == DK_MEM
                    && e.op[1].reg == d.op[0].reg && e.op[1].scale == 4 && cmpv >= 0 && cmpv < (n - to) / 4) {
                PUSH(L->m, tab, ntab, ctab);
                tab[ntab - 1].at = to;
                tab[ntab - 1].n = cmpv + 1;
                k[to] |= LK_LBL;
            }
        }
        pos += len;
    }
}

// Bytes [from, to) of data: zeros as .zero, text as .ascii or .string
static void av_lstbytes_(av_lst *L, u8 const *p, i64 from, i64 to, b32 code)
{
    av_module *m = L->m;
    while (from < to) {
        i64 z = 0, t = 0;
        while (!code && from + z < to && !p[from + z]) z++;
        while (!code && from + t < to && p[from + t] >= 0x20 && p[from + t] < 0x7f) t++;
        if (z >= 8) {
            av_fmt_(m, &L->b, "\t.zero %D\n", z);
            from += z;
        } else if (t >= 4) {
            if (t > 64) t = 64;
            b32 nul = from + t < to && !p[from + t];
            av_putstr_(m, &L->b, nul ? S("\t.string \"") : S("\t.ascii \""));
            for (i64 i = 0; i < t; i++) {
                if (p[from + i] == '"' || p[from + i] == '\\') av_put1_(m, &L->b, '\\');
                av_put1_(m, &L->b, p[from + i]);
            }
            av_putstr_(m, &L->b, S("\"\n"));
            from += t + nul;
        } else {
            av_putstr_(m, &L->b, S("\t.byte "));
            for (i64 i = 0; i < 16 && from < to; i++, from++) {
                if (i && !code) {   // a run worth its own line next?
                    i64 zz = 0, tt = 0;
                    while (from + zz < to && zz < 8 && !p[from + zz]) zz++;
                    while (from + tt < to && tt < 4 && p[from + tt] >= 0x20 && p[from + tt] < 0x7f) tt++;
                    if (zz >= 8 || tt >= 4) break;
                }
                if (i) av_put1_(m, &L->b, ',');
                av_lsthex2_(L, p[from]);
            }
            av_put1_(m, &L->b, '\n');
        }
    }
}

static void av_lstreloc_(av_lst *L, av_orel *r, i64 k)
{
    av_putstr_(L->m, &L->b, S("\t.reloc ."));
    if (k) av_fmt_(L->m, &L->b, "+%D", k);
    av_fmt_(L->m, &L->b, ", R_X86_64_%s, ", av_relname_(r->type));
    av_lstexpr_(L, &L->b, r, 0, 0);
    av_put1_(L->m, &L->b, '\n');
}

// A symbol's directives and its label
static void av_lstdef_(av_lst *L, i32 si, b32 label)
{
    av_module *m = L->m;
    av_osym *s = &L->o->syms[si];
    static char const *const vis[] = {0, "internal", "hidden", "protected"};
    static char const *const ty[] = {0, "object", "function", 0, 0, 0, "tls_object", 0, 0, 0, "gnu_indirect_function"};
    if (s->bind == STB_GLOBAL || s->bind == STB_WEAK) {
        av_putstr_(m, &L->b, s->bind == STB_WEAK ? S("\t.weak ") : S("\t.globl "));
        av_lstname_(m, &L->b, s->name, 0);
        av_put1_(m, &L->b, '\n');
    }
    if (vis[s->vis]) {
        av_fmt_(m, &L->b, "\t.%s ", vis[s->vis]);
        av_lstname_(m, &L->b, s->name, 0);
        av_put1_(m, &L->b, '\n');
    }
    if (s->type < countof(ty) && ty[s->type]) {
        av_putstr_(m, &L->b, S("\t.type "));
        av_lstname_(m, &L->b, s->name, 0);
        av_fmt_(m, &L->b, ", @%s\n", ty[s->type]);
    }
    if (s->size && s->sec != SEC_COMMON) {
        av_putstr_(m, &L->b, S("\t.size "));
        av_lstname_(m, &L->b, s->name, 0);
        av_fmt_(m, &L->b, ", %D\n", s->size);
    }
    if (label) {
        av_lstname_(m, &L->b, s->name, 0);
        av_putstr_(m, &L->b, S(":\n"));
    }
}

static void av_lstsecdir_(av_lst *L, i32 i, i32 const *grp)
{
    av_module *m = L->m;
    av_osec *s = &L->o->secs[i];
    static const struct { u32 f; char c; } fl[] = {
        {SHF_ALLOC, 'a'}, {SHF_WRITE, 'w'}, {SHF_EXECINSTR, 'x'}, {SHF_MERGE, 'M'}, {SHF_STRINGS, 'S'},
        {SHF_TLS, 'T'}, {SHF_GROUP, 'G'}, {0x80000000u, 'e'}, {0x200000, 'R'},
    };
    av_putstr_(m, &L->b, S("\t.section "));
    av_lstname_(m, &L->b, s->name, 1);
    av_putstr_(m, &L->b, S(",\""));
    for (i32 k = 0; k < countof(fl); k++) {
        if ((s->flags & fl[k].f) && (fl[k].c != 'G' || grp[i] > 0)) av_put1_(m, &L->b, fl[k].c);
    }
    av_put1_(m, &L->b, '"');
    switch (s->type) {
    case SHT_PROGBITS: av_putstr_(m, &L->b, S(",@progbits")); break;
    case SHT_NOBITS: av_putstr_(m, &L->b, S(",@nobits")); break;
    case SHT_NOTE: av_putstr_(m, &L->b, S(",@note")); break;
    case SHT_INIT_ARRAY: av_putstr_(m, &L->b, S(",@init_array")); break;
    case SHT_FINI_ARRAY: av_putstr_(m, &L->b, S(",@fini_array")); break;
    case SHT_PREINIT_ARRAY: av_putstr_(m, &L->b, S(",@preinit_array")); break;
    case SHT_X86_64_UNWIND: av_putstr_(m, &L->b, S(",@unwind")); break;
    default: av_putstr_(m, &L->b, S(",@")); av_puthex_(m, &L->b, s->type); break;
    }
    if (s->flags & SHF_MERGE) av_fmt_(m, &L->b, ",%D", s->entsize);
    if ((s->flags & SHF_GROUP) && grp[i] > 0) {
        av_osec *g = &L->o->secs[grp[i]];
        av_put1_(m, &L->b, ',');
        if (g->info > 0 && g->info < L->o->nsyms) av_lstname_(m, &L->b, L->o->syms[g->info].name, 0);
        if (g->b.len >= 4 && (av_rd_(g->b.data, 4) & 1)) av_putstr_(m, &L->b, S(",comdat"));
    }
    av_put1_(m, &L->b, '\n');
}

// One section's contents
static void av_lstsec_(av_lst *L)
{
    av_module *m = L->m;
    av_obj *o = L->o;
    av_osec *s = &o->secs[L->sec];
    b32 code = (s->flags & SHF_EXECINSTR) && s->type != SHT_NOBITS;
    i64 n = s->type == SHT_NOBITS ? s->size : s->b.len;
    u8 const *p = s->b.data;
    if (!n && !L->ns && s->align <= 1) return;   // as warns when .note.GNU-stack is entered again
    av_putstr_(m, &L->b, S("\n\t.section "));
    av_lstname_(m, &L->b, s->name, 1);
    av_put1_(m, &L->b, '\n');
    if (s->align > 1) av_fmt_(m, &L->b, "\t.balign %D\n", s->align);
    if (code) av_lstscan_(L);
    i32 si = 0, ri = 0;
    i64 pos = 0;
    for (;;) {
        b32 named = 0;
        for (; si < L->ns && o->syms[L->si[si]].value <= pos; si++) {
            av_osym *y = &o->syms[L->si[si]];
            if (y->value == pos) {
                av_lstdef_(L, L->si[si], 1);
                named = 1;
            } else {   // inside an instruction or relocation before: by its distance
                av_lstdef_(L, L->si[si], 0);
                av_putstr_(m, &L->b, S("\t.set "));
                av_lstname_(m, &L->b, y->name, 0);
                av_fmt_(m, &L->b, ", .-%D\n", (i64)((u64)pos - (u64)y->value));   // a corrupt value wraps
            }
        }
        if (pos >= n) break;
        i32 kd = code ? L->kind[pos] & 3 : 0;
        if (code && (L->kind[pos] & LK_LBL) && kd != LK_RAW && !named) {
            av_lstlabel_(L, &L->b, pos);
            av_putstr_(m, &L->b, S(":\n"));
        }
        if (kd == LK_INSN) {
            av_dins d;
            i32 len = av_dis1_(p + pos, n - pos, pos, &d);
            for (; ri < L->nr && s->rels[L->ri[ri]].off < pos + len; ri++) {
                av_lstreloc_(L, &s->rels[L->ri[ri]], s->rels[L->ri[ri]].off - pos);
            }
            iz at = L->b.len;
            av_putstr_(m, &L->b, S("\t.byte "));
            for (i32 i = 0; i < len; i++) {
                if (i) av_put1_(m, &L->b, ',');
                av_lsthex2_(L, p[pos + i]);
            }
            do av_put1_(m, &L->b, ' '); while (L->b.len - at < 48);
            av_putstr_(m, &L->b, S("# "));
            av_disfmt_(m, &L->b, &d, L, pos);
            av_put1_(m, &L->b, '\n');
            pos += len;
            continue;
        }
        if (kd == LK_TAB) {
            i64 base = pos;   // the table's start: labeled
            while (base > 0 && (L->kind[base] & 3) == LK_TAB && !(L->kind[base] & LK_LBL)) base -= 4;
            i64 to = base + av_dsx_(av_rd_(p + pos, 4), 4);
            if (av_haslabel_(L, to) && (L->kind[base] & LK_LBL) && (ri >= L->nr || s->rels[L->ri[ri]].off >= pos + 4)) {
                av_putstr_(m, &L->b, S("\t.long "));
                av_lstlabel_(L, &L->b, to);
                av_put1_(m, &L->b, '-');
                av_lstlabel_(L, &L->b, base);
                av_put1_(m, &L->b, '\n');
                pos += 4;
                continue;
            }
        }
        i64 end = n;
        if (ri < L->nr && s->rels[L->ri[ri]].off == pos) {
            av_orel *r = &s->rels[L->ri[ri++]];
            b32 zero = pos + 8 <= n && r->type == R_X86_64_64 && !code;
            for (i32 i = 0; zero && i < 8; i++) zero = !p[pos + i];
            if (zero && (si >= L->ns || o->syms[L->si[si]].value >= pos + 8)
                    && (ri >= L->nr || s->rels[L->ri[ri]].off >= pos + 8)) {
                av_putstr_(m, &L->b, S("\t.quad "));
                av_lstexpr_(L, &L->b, r, 0, 0);
                av_put1_(m, &L->b, '\n');
                pos += 8;
                continue;
            }
            av_lstreloc_(L, r, 0);
            i32 rl = av_relsize_(r->type);
            if (pos + rl < end && rl) end = pos + rl;   // its field on a line of its own
        }
        if (si < L->ns && o->syms[L->si[si]].value < end) end = o->syms[L->si[si]].value;
        if (ri < L->nr && s->rels[L->ri[ri]].off < end) end = s->rels[L->ri[ri]].off;
        if (code) {
            i64 e = pos + 1;
            if (kd == LK_TAB) e = pos + 4;
            else while (e < end && (L->kind[e] & 3) == LK_RAW && !(L->kind[e] & LK_LBL)) e++;
            if (e < end) end = e;
        }
        if (end <= pos) end = pos + 1;
        if (end > n) end = n;
        if (s->type == SHT_NOBITS) av_fmt_(m, &L->b, "\t.zero %D\n", end - pos);
        else av_lstbytes_(L, p, pos, end, code);
        pos = end;
    }
    for (; si < L->ns; si++) {   // beyond the end
        av_osym *y = &o->syms[L->si[si]];
        av_lstdef_(L, L->si[si], 0);
        av_putstr_(m, &L->b, S("\t.set "));
        av_lstname_(m, &L->b, y->name, 0);
        av_fmt_(m, &L->b, ", .+%D\n", y->value - n);
    }
}

// Set L up for section i: its symbols and relocations in order. 0 (after
// an error) for relocations the listing cannot write.
static b32 av_lstprep_(av_lst *L, i32 i, i64 const *key)
{
    av_module *m = L->m;
    av_obj *o = L->o;
    av_osec *s = &o->secs[i];
    L->sec = i;
    L->si = NEW(m, o->nsyms + 1, i32);
    L->ns = 0;
    for (i32 k = 1; k < o->nsyms; k++) {
        av_osym *y = &o->syms[k];
        if (y->sec == i && y->type != STT_SECTION && y->type != STT_FILE) L->si[L->ns++] = k;
    }
    av_lstsort_(L->si, key, L->ns);
    L->ri = NEW(m, s->nrels + 1, i32);
    L->nr = s->nrels;
    i64 *rk = NEW(m, s->nrels + 1, i64);
    i64 size = s->type == SHT_NOBITS ? s->size : s->b.len;
    for (i32 k = 0; k < s->nrels; k++) {
        L->ri[k] = k;
        rk[k] = s->rels[k].off;
        if (!av_relname_(s->rels[k].type) || s->rels[k].off + av_relsize_(s->rels[k].type) > size) {
            av_merr_(m, "listing: unsupported relocation %d in %S", (i32)s->rels[k].type, s->name);
            return 0;
        }
    }
    av_lstsort_(L->ri, rk, L->nr);
    for (i32 k = 1; k < L->nr; k++) {
        if (s->rels[L->ri[k]].off < s->rels[L->ri[k - 1]].off + av_relsize_(s->rels[L->ri[k - 1]].type)) {
            av_merr_(m, "listing: overlapping relocations in %S", s->name);
            return 0;
        }
    }
    return 1;
}

static av_str av_list_(av_module *m, av_obj *o)
{
    av_lst L = {0};
    L.m = m;
    L.o = o;
    i32 *grp = NEW(m, o->nsecs + 1, i32);
    for (i32 i = 0; i < o->nsecs; i++) {
        av_osec *g = &o->secs[i];
        if (g->type != SHT_GROUP) continue;
        for (iz k = 4; k + 4 <= g->b.len; k += 4) {
            u64 x = av_rd_(g->b.data + k, 4);
            if (x < (u64)o->nsecs) grp[x] = i;
        }
    }
    for (i32 i = 0; i < o->nsyms; i++) {
        av_osym *s = &o->syms[i];
        if (s->type == STT_FILE) {
            av_putstr_(m, &L.b, S("\t.file \""));
            av_putstr_(m, &L.b, s->name);
            av_putstr_(m, &L.b, S("\"\n"));
            break;
        }
    }
    b32 *keep = NEW(m, o->nsecs + 1, b32);
    for (i32 i = 1; i < o->nsecs; i++) {
        u32 t = o->secs[i].type;
        keep[i] = t != SHT_NULL && t != SHT_SYMTAB && t != SHT_STRTAB && t != SHT_RELA && t != SHT_GROUP && t != 9;
    }
    // gcc's .comment: as wants it made by .ident
    for (i32 i = 1; i < o->nsecs; i++) {
        av_osec *s = &o->secs[i];
        if (!keep[i] || !av_eq_(s->name, S(".comment")) || s->flags != (SHF_MERGE | SHF_STRINGS) || s->entsize != 1
                || s->nrels || s->b.len < 2 || s->b.data[0] || s->b.data[s->b.len - 1]) continue;
        b32 ok = 1;
        for (iz k = 1; k < s->b.len; k++) ok &= s->b.data[k] == 0 ? s->b.data[k - 1] != 0 : s->b.data[k] >= 0x20 && s->b.data[k] < 0x7f && s->b.data[k] != '"' && s->b.data[k] != '\\';
        for (i32 k = 1; k < o->nsyms; k++) ok &= o->syms[k].sec != i || o->syms[k].type == STT_SECTION;
        for (iz k = 1; ok && k < s->b.len; k += av_cstrat_((av_str){(char *)s->b.data, s->b.len}, (u64)k).len + 1) {
            av_putstr_(m, &L.b, S("\t.ident \""));
            av_putstr_(m, &L.b, av_cstrat_((av_str){(char *)s->b.data, s->b.len}, (u64)k));
            av_putstr_(m, &L.b, S("\"\n"));
        }
        keep[i] = !ok;
    }
    for (i32 i = 1; i < o->nsecs; i++) if (keep[i]) av_lstsecdir_(&L, i, grp);   // all first, in order: all known
    // symbols defined nowhere in a section: undefined, absolute, common
    for (i32 i = 1; i < o->nsyms; i++) {
        av_osym *s = &o->syms[i];
        if (s->type == STT_SECTION || s->type == STT_FILE) continue;
        if (s->sec == SEC_UNDEF && s->bind != STB_LOCAL) {
            av_lstdef_(&L, i, 0);
        } else if (s->sec == SEC_ABS) {
            av_lstdef_(&L, i, 0);
            av_putstr_(m, &L.b, S("\t.set "));
            av_lstname_(m, &L.b, s->name, 0);
            av_fmt_(m, &L.b, ", %D\n", s->value);
        } else if (s->sec == SEC_COMMON) {
            av_lstdef_(&L, i, 0);
            av_putstr_(m, &L.b, S("\t.comm "));
            av_lstname_(m, &L.b, s->name, 0);
            av_fmt_(m, &L.b, ", %D, %D\n", s->size, s->value);
        }
    }
    i64 *key = NEW(m, (o->nsyms > 0 ? o->nsyms : 1), i64);
    for (i32 i = 0; i < o->nsyms; i++) key[i] = o->syms[i].value;
    for (i32 i = 1; i < o->nsecs; i++) {
        if (!keep[i]) continue;
        if (!av_lstprep_(&L, i, key)) return (av_str){0, 0};
        av_lstsec_(&L);
    }
    return av_bufstr_(m, &L.b);
}

av_str av_listing(av_arena *a, av_module *m, av_str obj)
{
    av_str none = {0, 0};
    if (!m || m->oom || !a || (!obj.data && m->errors)) return none;
    av_errstate es = av_errsave_(m);
    av_arena *save = m->arena;
    m->arena = a;
    if (setjmp(m->jb)) {
        m->arena = save;
        av_outfail_(m, es, 1);
        return none;
    }
    av_str r = none;
    av_obj o = {0};
    if (m->target != AV_X86_64) {   // the reader would take the target's objects
        av_merr_(m, "av_listing: x86-64 objects only");
        m->arena = save;
        return none;
    }
    if (!obj.data) obj = av_object_(m);
    if (obj.data && av_readobj_(m, obj, &o, S("listing"))) r = av_list_(m, &o);
    m->arena = save;
    return r;
}

// ----------------------------------------------------------------------
// Linker
// ----------------------------------------------------------------------

enum {
    LS_TEXT, LS_PLT, LS_INTERP, LS_HASH, LS_DYNSYM, LS_DYNSTR, LS_RELADYN,
    LS_RODATA, LS_EHFRAME, LS_TDATA, LS_TBSS, LS_INITARRAY, LS_FINIARRAY,
    LS_DYNAMIC, LS_GOT, LS_DATA, LS_BSS, LS_EHHDR, LS_VERSYM, LS_VERNEED, LS_INIT, LS_FINI,
    LS_PREINITARRAY, LS_NALLOC,
};

typedef struct {
    av_str name;
    u32    type;
    u64    flags;
    i64    align;
    av_buf b;
    i64    size;      // memory size
    u64    addr;      // relative to the base
    i32    shidx;     // in the output section headers
} av_lsec;

typedef struct {
    av_str name;
    i32    obj, sym;  // definition, obj < 0 if none
    b32    strong;    // some reference or definition is not weak
    b32    import;
    b32    synth;     // defined by the linker
    b32    found;     // an import some given shared library defines
    av_str ver;       // and its default version there (GLIBC_2.33, say)
    i32    verlib;    // in libs[verlib]
    i32    synsec;    // __start_X, __stop_X: output section + 1
    iz     synoff;    // and the offset in it
    b32    synend;    // or its end (etext, edata, end)
    i32    got, plt, dyn;
    u64    addr;
    u8     type;
    // from the shared library that defines an import (with libbytes)
    u8     libtype;   // its symbol type there
    i32    lib;       // the first of libs defining it, -1 if none
    i64    libsize;
    u64    libvalue;
    b32    copy;      // data copied into .bss (R_X86_64_COPY): 1 wanted,
    i32    copyof;    // 2 placed at addr, 3 an alias sharing copyof's
    b32    canon;     // a function whose address is its PLT entry
    b32    exp;       // defined here and exported (in .dynsym)
} av_gsym;

// A GOT slot: for symbol sym of obj, its address (kind 0) or a pair for
// __tls_get_addr: module and offset of sym (1, 2), or of the module (3, 4)
typedef struct { i32 obj, sym; u8 kind; } av_gotent;
// A dynamic relocation at off in output section sec. Its addend adds
// the address of symbol sym of obj (R_X86_64_RELATIVE) or its offset in
// the TLS block (R_X86_64_TPOFF64) when obj >= 0, its own address when
// obj is -2.
typedef struct { i32 sec; u64 off; u32 type; i32 dyn; i64 add; i32 obj, sym; } av_drel;

typedef struct {
    av_str  data, name, longnames;
    av_str *symname;   // archive symbol index: name -> member header offset
    u64    *symoff;
    i32     nsyms;
} av_archive;

struct av_image {
    av_module  *m;
    av_obj     *objs;  i32 nobjs, cobjs;
    av_archive *ars;   i32 nars, cars;
    av_lsec    *secs;  i32 nsecs;
    av_gsym    *g;     i32 ng, cg;
    av_symtrie *gtab;
    av_gotent  *got;   i32 ngot, cgot;
    i32        *plt;   i32 nplt, cplt;
    av_drel    *drel;  i32 ndrel, cdrel;
    i32        *dyns;  i32 ndyn, cdyn;   // imported globals in .dynsym order
    av_str     *groups; i32 ngroups, cgroups;
    b32         jit, dynamic;
    b32         shared;     // a shared library (base 0)
    b32         statictls;  // initial exec thread-locals (DF_STATIC_TLS)
    b32         ownstart;   // static with the built-in _start (no C library)
    av_str      soname;
    u64         sonameoff;  // in .dynstr
    av_resolver resolve;
    void       *ctx;
    u64         base;
    u64         tlsaddr, tlsend;
    i64         tlsalign;
    av_str      interp;
    av_str const *libs; i32 nlibs;
    av_str const *libbytes, *alsobytes; i32 nalso;   // to check imports and find versions
    b32         nodynamic, asneeded;
    i32         nneeded;    // DT_NEEDED entries
    i32           nverneed;
    u64         size, textsize, rend, rxend;
    iz          pltfde;
    b32         placed;
    b32         a64;        // AArch64 objects (static links only)
    u64         page;       // segment alignment
    u64         tlsblk;     // AArch64, built-in _start: the TLS block in .bss
};

static i32 av_gsym_(av_image *L, av_str name)
{
    av_module *m = L->m;
    av_symtrie **t = &L->gtab;
    for (u64 h = av_hash_(name); *t; h <<= 2) {
        if (av_eq_((*t)->name, name)) return (*t)->sym;
        t = &(*t)->child[h >> 62];
    }
    *t = NEW(m, 1, av_symtrie);
    av_gsym *g = PUSH(m, L->g, L->ng, L->cg);
    av_zero_(g, (iz)sizeof(*g));
    g->name = name;
    g->obj = -1;
    g->got = g->plt = g->dyn = g->lib = -1;
    (*t)->name = name;
    (*t)->sym = L->ng - 1;
    return L->ng - 1;
}

static i32 av_findgsym_(av_image *L, av_str name)
{
    av_symtrie *t = L->gtab;
    for (u64 h = av_hash_(name); t; h <<= 2) {
        if (av_eq_(t->name, name)) return t->sym;
        t = t->child[h >> 62];
    }
    return -1;
}

static b32 av_secdropped_(av_obj *o, i32 sec)
{
    return sec > 0 && o->secs[sec].out < 0;
}

// Which output section an input section goes to; -1 to drop.
static i32 av_outsec_(av_osec *s)
{
    if (!(s->flags & SHF_ALLOC)) return -1;
    if (s->type == SHT_NOTE || s->type == SHT_GROUP) return -1;
    if (s->flags & SHF_TLS) return s->type == SHT_NOBITS ? LS_TBSS : LS_TDATA;
    if (s->type == SHT_INIT_ARRAY) return LS_INITARRAY;
    if (s->type == SHT_FINI_ARRAY) return LS_FINIARRAY;
    if (s->type == SHT_PREINIT_ARRAY) return LS_PREINITARRAY;
    if (av_eq_(s->name, S(".init")) && (s->flags & SHF_EXECINSTR)) return LS_INIT;   // crti.o, crtn.o
    if (av_eq_(s->name, S(".fini")) && (s->flags & SHF_EXECINSTR)) return LS_FINI;
    if (s->flags & SHF_EXECINSTR) return LS_TEXT;
    if (s->type == SHT_X86_64_UNWIND || av_eq_(s->name, S(".eh_frame"))) return LS_EHFRAME;
    if (s->type == SHT_NOBITS) return LS_BSS;
    if (s->flags & SHF_WRITE) return LS_DATA;
    return LS_RODATA;
}

static b32 av_isdebug_(av_str n)
{
    return n.len > 7 && av_eq_((av_str){n.data, 7}, S(".debug_"));
}

static void av_lerr_(av_image *L, char const *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    av_str none = {0, 0};
    av_adderr_(L->m, none, -1, -1, 0, 0, fmt, ap);
    va_end(ap);
}

static u64 av_align_(u64 v, u64 a) { return (v + a - 1) & ~(a - 1); }

// Address (relative to the base) of symbol si in object oi.
static u64 av_defaddr_(av_image *L, i32 oi, i32 si);
static u64 av_symaddr2_(av_image *L, i32 oi, i32 si)
{
    av_obj *o = &L->objs[oi];
    av_osym *s = &o->syms[si];
    if (s->bind != STB_LOCAL && s->glob >= 0) {
        av_gsym *g = &L->g[s->glob];
        if (g->obj >= 0 && !(g->obj == oi && g->sym == si)) return g->addr;
        if (g->obj < 0 || g->plt >= 0) return g->addr;   // an IFUNC is its PLT entry
    }
    return av_defaddr_(L, oi, si);
}

// The address of a definition itself (an IFUNC's resolver).
static u64 av_defaddr_(av_image *L, i32 oi, i32 si)
{
    av_obj *o = &L->objs[oi];
    av_osym *s = &o->syms[si];
    if (s->sec == SEC_ABS) return (u64)s->value - L->base;
    if (s->sec == SEC_COMMON) return s->glob >= 0 ? L->g[s->glob].addr : 0;
    if (s->sec <= 0 || av_secdropped_(o, s->sec)) return 0;
    av_osec *sec = &o->secs[s->sec];
    return L->secs[sec->out].addr + (u64)sec->outoff + (u64)s->value;
}

static b32 av_gotneed_(u32 t)
{
    return t == R_X86_64_GOTPCREL || t == R_X86_64_GOTPCRELX
        || t == R_X86_64_REX_GOTPCRELX || t == R_X86_64_GOTTPOFF
        || t == R_X86_64_TLSGD || t == R_X86_64_TLSLD
        || t == R_AARCH64_ADR_GOT_PAGE || t == R_AARCH64_LD64_GOT_LO12_NC
        || t == R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21 || t == R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC;
}

// AArch64's thread pointer points at a 16-byte TCB; the TLS block follows,
// aligned (variant 1)
static u64 av_atcb_(av_image *L)
{
    return av_align_(16, (u64)(L->tlsalign > 16 ? L->tlsalign : 16));
}

// Whether references to a global may bind elsewhere at run time: an
// import, or in a shared library an export of default visibility.
static b32 av_preempt_(av_image *L, av_gsym *g)
{
    if (!g) return 0;
    if (g->import) return !g->copy;
    return L->shared && g->exp && (L->objs[g->obj].syms[g->sym].vis & 3) != 3;
}

static i32 av_gotslot_(av_image *L, i32 oi, i32 si, b32 add);

static void av_adddrel_(av_image *L, i32 sec, u64 off, u32 type, i32 dyn, i64 add,
                        i32 obj, i32 sym)
{
    av_drel *d = PUSH(L->m, L->drel, L->ndrel, L->cdrel);
    d->sec = sec;
    d->off = off;
    d->type = type;
    d->dyn = dyn;
    d->add = add;
    d->obj = obj;
    d->sym = sym;
}

// The GOT pair for a TLSGD (module, offset) or TLSLD (module) reference.
static i32 av_gotpair_(av_image *L, i32 oi, i32 si, b32 ld, b32 add)
{
    av_osym *s = &L->objs[oi].syms[si];
    u8 kind = ld ? 3 : 1;
    for (i32 i = 0; i < L->ngot; i++) {
        av_gotent *e = &L->got[i];
        if (e->kind != kind) continue;
        if (ld) return i;
        av_osym *t = &L->objs[e->obj].syms[e->sym];
        if (s->bind != STB_LOCAL && s->glob >= 0 ? t->bind != STB_LOCAL && t->glob == s->glob
                                                 : e->obj == oi && e->sym == si) return i;
    }
    if (!add) return -1;
    for (u8 k = 0; k < 2; k++) {
        av_gotent *e = PUSH(L->m, L->got, L->ngot, L->cgot);
        e->obj = oi;
        e->sym = si;
        e->kind = (u8)(kind + k);
    }
    return L->ngot - 2;
}

static i32 av_gotfor_(av_image *L, i32 oi, i32 si, u32 type, b32 add)
{
    if (type == R_X86_64_TLSGD || type == R_X86_64_TLSLD)
        return av_gotpair_(L, oi, si, type == R_X86_64_TLSLD, add);
    return av_gotslot_(L, oi, si, add);
}

static i32 av_gotslot_(av_image *L, i32 oi, i32 si, b32 add)
{
    av_osym *s = &L->objs[oi].syms[si];
    if (s->bind != STB_LOCAL && s->glob >= 0) {
        av_gsym *g = &L->g[s->glob];
        if (g->got < 0 && add) {
            av_gotent *e = PUSH(L->m, L->got, L->ngot, L->cgot);
            e->obj = oi;
            e->sym = si;
            e->kind = 0;
            g->got = L->ngot - 1;
        }
        return g->got;
    }
    for (i32 i = 0; i < L->ngot; i++) {
        if (L->got[i].obj == oi && L->got[i].sym == si && !L->got[i].kind) return i;
    }
    if (!add) return -1;
    av_gotent *e = PUSH(L->m, L->got, L->ngot, L->cgot);
    e->obj = oi;
    e->sym = si;
    e->kind = 0;
    return L->ngot - 1;
}

static b32 av_istls_(av_image *L, i32 oi, i32 si)
{
    av_osym *s = &L->objs[oi].syms[si];
    if (s->type == STT_TLS) return 1;
    if (s->glob >= 0) return L->g[s->glob].type == STT_TLS;
    return 0;
}

// Placement class of an input section (see av_linkprep_ placement); for
// class 1 the priority of .init_array.N or .fini_array.N.
static i32 av_secclass_(av_str n, i64 *prio)
{
    static char const *arr[] = {".init_array", ".fini_array", ".preinit_array"};
    for (i32 k = 0; k < 3; k++) {
        av_str a = av_cstr_(arr[k]);
        if (n.len < a.len || !av_eq_((av_str){n.data, a.len}, a)) continue;
        if (n.len == a.len) return 2;
        if (n.data[a.len] != '.') continue;
        i64 p = 0;
        for (iz i = a.len + 1; i < n.len && n.data[i] >= '0' && n.data[i] <= '9'; i++) p = 10*p + n.data[i] - '0';
        if (prio) *prio = p;
        return 1;
    }
    if (!n.len || n.data[0] == '.') return 0;
    for (iz i = 0; i < n.len; i++) {
        char c = n.data[i];
        if (!(c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (i && c >= '0' && c <= '9'))) return 0;
    }
    return 3;
}

static i32 av_cmpstr_(av_str a, av_str b)
{
    for (iz i = 0; i < a.len && i < b.len; i++) {
        if (a.data[i] != b.data[i]) return (u8)a.data[i] < (u8)b.data[i] ? -1 : 1;
    }
    return a.len < b.len ? -1 : a.len > b.len;
}

static av_str av_concat_(av_module *m, av_str a, av_str b)
{
    char *p = NEW(m, a.len + b.len + 1, char);
    av_cpy_(p, a.data, a.len);
    av_cpy_(p + a.len, b.data, b.len);
    return (av_str){p, a.len + b.len};
}

static void av_libsyms_(av_image *L, av_str lib, i32 libi);
static void av_libaliases_(av_image *L, av_str lib, i32 libi);
static void av_wr_(u8 *p, u64 v, i32 n);

// The SysV ELF hash of a name.
static u32 av_elfhash_(av_str s)
{
    u32 h = 0;
    for (iz c = 0; c < s.len; c++) {
        h = (h << 4) + (u8)s.data[c];
        u32 x = h & 0xf0000000u;
        if (x) h ^= x >> 24;
        h &= ~x;
    }
    return h;
}

static const struct { char const *name; i32 sec; b32 end; } av_trad_[] = {
    {"etext", LS_TEXT, 1}, {"_etext", LS_TEXT, 1}, {"__etext", LS_TEXT, 1},
    {"edata", LS_DATA, 1}, {"_edata", LS_DATA, 1}, {"end", LS_BSS, 1}, {"_end", LS_BSS, 1},
    {"__bss_start", LS_BSS, 0},
    {"__preinit_array_start", LS_PREINITARRAY, 0}, {"__preinit_array_end", LS_PREINITARRAY, 1},
    {"__init_array_start", LS_INITARRAY, 0}, {"__init_array_end", LS_INITARRAY, 1},
    {"__fini_array_start", LS_FINIARRAY, 0}, {"__fini_array_end", LS_FINIARRAY, 1},
    {"__ehdr_start", LS_TEXT, 2}, {"__executable_start", LS_TEXT, 2},
    {"__rela_iplt_start", LS_RELADYN, 0}, {"__rela_iplt_end", LS_RELADYN, 1},
    {"_DYNAMIC", LS_DYNAMIC, 0},
};

// Whether the linker may define name (in an executable).
static b32 av_linkerdef_(av_str n)
{
    for (i32 k = 0; k < countof(av_trad_); k++) if (av_eq_(n, av_cstr_(av_trad_[k].name))) return 1;
    return av_eq_(n, S("_GLOBAL_OFFSET_TABLE_")) || av_eq_(n, S("__dso_handle"))
        || (n.len > 8 && av_eq_((av_str){n.data, 8}, S("__start_")))
        || (n.len > 7 && av_eq_((av_str){n.data, 7}, S("__stop_")));
}

// Resolve symbols, assign sections, lay everything out.
static void av_pullarchives_(av_image *L);

static b32 av_linkprep_(av_image *L)
{
    av_module *m = L->m;
    av_pullarchives_(L);
    // comdat groups: keep the first of each signature
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        av_obj *o = &L->objs[oi];
        for (i32 i = 1; i < o->nsecs; i++) {
            av_osec *s = &o->secs[i];
            s->out = av_outsec_(s);
            // a shared library's read-only data that holds addresses is
            // relocated by the loader, so it is written
            for (i32 k = 0; k < s->nrels && L->shared && s->out == LS_RODATA; k++) {
                if (s->rels[k].type == R_X86_64_64) s->out = LS_DATA;
            }
        }
        for (i32 i = 1; i < o->nsecs; i++) {
            av_osec *s = &o->secs[i];
            if (s->type != SHT_GROUP || s->b.len < 4) continue;
            if (s->info < 0 || s->info >= o->nsyms) continue;
            av_str sig = o->syms[s->info].name;
            b32 seen = 0;
            for (i32 k = 0; k < L->ngroups; k++) seen |= av_eq_(L->groups[k], sig);
            if (!seen) {
                *PUSH(m, L->groups, L->ngroups, L->cgroups) = sig;
                continue;
            }
            for (iz k = 4; k + 4 <= s->b.len; k += 4) {
                u64 idx = av_rd_(s->b.data + k, 4);
                if (idx < (u64)o->nsecs) o->secs[idx].out = -2;
            }
        }
        for (i32 i = 1; i < o->nsecs; i++) if (o->secs[i].out == -2) o->secs[i].out = -1;
    }
    // global symbols
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        av_obj *o = &L->objs[oi];
        for (i32 si = 1; si < o->nsyms; si++) {
            av_osym *s = &o->syms[si];
            if (s->bind == STB_LOCAL || s->type == STT_SECTION || s->type == STT_FILE) continue;
            if (!s->name.len) continue;
            i32 gi = av_gsym_(L, s->name);
            av_gsym *g = &L->g[gi];
            s->glob = gi;
            b32 weak = s->bind == STB_WEAK;
            if (!weak) g->strong = 1;
            b32 def = s->sec == SEC_ABS || s->sec == SEC_COMMON
                   || (s->sec > 0 && !av_secdropped_(o, s->sec));
            if (s->sec > 0 && av_secdropped_(o, s->sec)) continue;   // comdat duplicate
            if (s->type == STT_TLS) g->type = STT_TLS;
            if (!def) continue;
            if (g->obj >= 0) {
                av_osym *prev = &L->objs[g->obj].syms[g->sym];
                b32 pweak = prev->bind == STB_WEAK || prev->sec == SEC_COMMON;
                b32 nweak = weak || s->sec == SEC_COMMON;
                if (!pweak && !nweak) {
                    av_lerr_(L, "%S defined in both %S and %S", s->name,
                             L->objs[g->obj].name, o->name);
                    continue;
                }
                if (prev->sec == SEC_COMMON && s->sec == SEC_COMMON) {
                    if (s->size > prev->size) prev->size = s->size;
                    if (s->value > prev->value) prev->value = s->value;
                    continue;
                }
                if (!(pweak && !nweak)) continue;
            }
            g->obj = oi;
            g->sym = si;
            g->type = s->type;
        }
    }
    if (m->errors) return 0;
    i32 gotsym = av_findgsym_(L, S("_GLOBAL_OFFSET_TABLE_"));
    if (gotsym >= 0 && L->g[gotsym].obj < 0) L->g[gotsym].synth = 1;
    // __dso_handle, as crtbegin.o defines it: a word in .data, 0 in an
    // executable (atexit in libc_nonshared.a passes it)
    i32 dso = av_findgsym_(L, S("__dso_handle"));
    if (dso >= 0 && L->g[dso].obj < 0
            && (!L->jit || !L->resolve || !L->resolve(L->ctx, S("__dso_handle")))) {
        L->g[dso].synth = 1;
        L->g[dso].synsec = LS_DATA + 1;
    }
    // __start_X and __stop_X for sections named X; and the traditional
    // etext, edata, end, __bss_start
    // etext, edata, end, __bss_start; what C libraries' start code asks
    // for (end 2: the ELF header; .rela.dyn holds the IRELATIVE relocations
    // of a static executable)
    for (i32 gi = 0; gi < L->ng; gi++) {
        av_gsym *g = &L->g[gi];
        if (g->obj >= 0) continue;
        for (i32 k = 0; k < countof(av_trad_) && !L->jit; k++) {
            if (!av_eq_(g->name, av_cstr_(av_trad_[k].name))) continue;
            if (av_trad_[k].sec == LS_DYNAMIC && !L->dynamic) continue;   // 0 when static
            if (av_trad_[k].sec == LS_RELADYN && L->dynamic) {   // the loader does them
                g->synth = 1;
                g->synsec = LS_RELADYN + 1;
                continue;
            }
            g->synth = 1;
            g->synsec = av_trad_[k].sec + 1;
            g->synend = av_trad_[k].end;
        }
        if (g->synth) continue;
        av_str n = g->name, x;
        if (n.len > 8 && av_eq_((av_str){n.data, 8}, S("__start_"))) x = (av_str){n.data + 8, n.len - 8};
        else if (n.len > 7 && av_eq_((av_str){n.data, 7}, S("__stop_"))) x = (av_str){n.data + 7, n.len - 7};
        else continue;
        for (i32 oi = 0; oi < L->nobjs && !g->synth; oi++) {
            av_obj *o = &L->objs[oi];
            for (i32 i = 1; i < o->nsecs; i++) {
                if (av_eq_(o->secs[i].name, x) && av_secclass_(x, 0) == 3) { g->synth = 1; break; }
            }
        }
    }
    // imports
    for (i32 gi = 0; gi < L->ng; gi++) {
        av_gsym *g = &L->g[gi];
        if (g->obj >= 0 || g->synth) continue;
        if (L->jit) {
            void *p = L->resolve ? L->resolve(L->ctx, g->name) : 0;
            if (!p && g->strong) {
                av_lerr_(L, "undefined symbol %S", g->name);
                continue;
            }
            g->addr = (u64)(uintptr_t)p;   // absolute; fixed up once the base is known
            g->import = 1;
        } else if (g->strong || L->dynamic) {
            g->import = 1;
            L->dynamic = 1;
        }
    }
    if (m->errors) return 0;
    if (L->dynamic && !L->jit) {
        for (i32 gi = 0; gi < L->ng; gi++) {
            if (L->g[gi].obj < 0 && !L->g[gi].synth) L->g[gi].import = 1;
        }
    }
    // a shared library exports what it defines, but hidden symbols
    for (i32 gi = 0; gi < L->ng && L->shared; gi++) {
        av_gsym *g = &L->g[gi];
        if (g->obj < 0) continue;
        av_osym *d = &L->objs[g->obj].syms[g->sym];
        g->exp = d->bind != STB_LOCAL && ((d->vis & 3) == 0 || (d->vis & 3) == 3);
    }
    // what the libraries define: types, sizes, versions
    if (L->dynamic && !L->jit && L->libbytes) {
        for (i32 i = 0; i < L->nlibs; i++) av_libsyms_(L, L->libbytes[i], i);
        for (i32 i = 0; i < L->nalso; i++) av_libsyms_(L, L->alsobytes[i], -1);
    }
    // GOT, PLT and copies: calls to imports go through the PLT; the
    // address of an import taken without the GOT is its PLT entry for a
    // function and a copy in .bss for data, as ld does
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        av_obj *o = &L->objs[oi];
        for (i32 i = 1; i < o->nsecs; i++) {
            av_osec *s = &o->secs[i];
            if (s->out < 0) continue;
            for (i32 k = 0; k < s->nrels; k++) {
                av_orel *r = &s->rels[k];
                av_osym *sym = &o->syms[r->sym];
                av_gsym *g = sym->glob >= 0 ? &L->g[sym->glob] : 0;
                b32 call = r->type == R_X86_64_PLT32;
                if (av_gotneed_(r->type)) av_gotfor_(L, oi, r->sym, r->type, 1);
                if (L->a64) {
                    if ((s->flags & SHF_ALLOC) && (sym->type == STT_GNU_IFUNC || (g && g->type == STT_GNU_IFUNC)))
                        av_lerr_(L, "%S: IFUNC %S is not supported on aarch64", o->name, sym->name);
                    continue;
                }
                if ((s->flags & SHF_ALLOC) && (sym->type == STT_GNU_IFUNC
                        || (g && g->obj >= 0 && g->type == STT_GNU_IFUNC))) {
                    // an IFUNC: its PLT entry is its address, its resolver fills the
                    // slot (R_X86_64_IRELATIVE)
                    if (L->jit || !g || sym->bind == STB_LOCAL) {
                        av_lerr_(L, "%S: IFUNC %S is not supported%s", o->name, sym->name,
                                 L->jit ? " by the JIT" : " (local)");
                        continue;
                    }
                    if (g->plt < 0) {
                        *PUSH(m, L->plt, L->nplt, L->cplt) = sym->glob;
                        g->plt = L->nplt - 1;
                    }
                    continue;
                }
                if (L->shared && (s->flags & SHF_ALLOC) && sym->sec != SEC_ABS
                        && (!g || g->obj < 0 || L->objs[g->obj].syms[g->sym].sec != SEC_ABS)
                        && (r->type == R_X86_64_32 || r->type == R_X86_64_32S
                            || r->type == R_X86_64_TPOFF32 || r->type == R_X86_64_TPOFF64
                            || (av_preempt_(L, g) && (r->type == R_X86_64_PC32
                                                   || r->type == R_X86_64_PC64)))) {
                    av_lerr_(L, "%S: relocation to %S in %S cannot be used in a shared library:"
                             " compile with -fPIC", o->name, sym->name, s->name);
                    continue;
                }
                if (!g || !g->import || !(s->flags & SHF_ALLOC) || L->shared) {
                    if (L->shared && call && g && g->import && g->plt < 0) {
                        *PUSH(m, L->plt, L->nplt, L->cplt) = sym->glob;
                        g->plt = L->nplt - 1;
                    }
                    continue;
                }
                b32 addr = r->type == R_X86_64_PC32 || r->type == R_X86_64_32
                        || r->type == R_X86_64_32S
                        || (r->type == R_X86_64_64 && !(s->flags & SHF_WRITE));
                if (L->jit || (!call && !addr)) {
                    // the JIT reaches imports directly, or calls them by the PLT
                    if (L->jit && call && g->plt < 0) {
                        *PUSH(m, L->plt, L->nplt, L->cplt) = sym->glob;
                        g->plt = L->nplt - 1;
                    }
                    continue;
                }
                if (!call && !g->found && !g->strong && L->libbytes) continue;   // 0
                if (!call && (!g->found || !L->libbytes)) {
                    av_lerr_(L, "%S: %S is taken from a shared library without the GOT in %S:"
                             " give the library's contents (libbytes) or compile with -fPIC",
                             o->name, sym->name, s->name);
                    continue;
                }
                if (!call && g->libtype != STT_FUNC && g->libtype != STT_GNU_IFUNC) {
                    if (g->libtype == STT_TLS || g->libtype == STT_SECTION || g->libsize <= 0) {
                        av_lerr_(L, "%S: cannot copy %S from its shared library (in %S)",
                                 o->name, sym->name, s->name);
                    } else if (!g->copy) {
                        g->copy = 1;
                    }
                    continue;
                }
                if (!call) g->canon = 1;
                if (g->plt < 0) {
                    *PUSH(m, L->plt, L->nplt, L->cplt) = sym->glob;
                    g->plt = L->nplt - 1;
                }
            }
        }
    }
    if (m->errors) return 0;
    for (i32 i = 0; i < L->nlibs && L->libbytes && !L->jit; i++) av_libaliases_(L, L->libbytes[i], i);
    if (L->jit && L->g) {   // the JIT reaches only the host's thread-locals by the GOT
        for (i32 i = 0; i < L->ngot; i++) {
            av_osym *s = &L->objs[L->got[i].obj].syms[L->got[i].sym];
            if (!av_istls_(L, L->got[i].obj, L->got[i].sym)) continue;
            if (s->glob < 0 || !L->g[s->glob].import) {
                av_lerr_(L, "thread-local storage is not supported by the JIT");
                return 0;
            }
            if (!m->jittp) {
                av_lerr_(L, "thread-local %S of the host needs av_jit (the thread pointer)", s->name);
                return 0;
            }
        }
    }

    // output sections
    L->nsecs = LS_NALLOC;
    av_str *dnames = 0;
    i32 ndn = 0, cdn = 0;
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        av_obj *o = &L->objs[oi];
        for (i32 i = 1; i < o->nsecs; i++) {
            av_osec *s = &o->secs[i];
            if (s->out >= 0 || (s->flags & SHF_ALLOC) || !av_isdebug_(s->name)) continue;
            if (s->type == SHT_GROUP || s->type == SHT_RELA) continue;
            i32 k;
            for (k = 0; k < ndn; k++) if (av_eq_(dnames[k], s->name)) break;
            if (k == ndn) *PUSH(m, dnames, ndn, cdn) = s->name;
            s->out = LS_NALLOC + k;
        }
    }
    L->nsecs = LS_NALLOC + ndn;
    av_lsec *ls = NEW(m, L->nsecs, av_lsec);
    for (i32 k = 0; k < ndn; k++) ls[LS_NALLOC + k].name = dnames[k];
    static const struct { char const *name; u32 type; u64 flags; } info[LS_NALLOC] = {
        {".text", SHT_PROGBITS, SHF_ALLOC|SHF_EXECINSTR},
        {".plt.got", SHT_PROGBITS, SHF_ALLOC|SHF_EXECINSTR},
        {".interp", SHT_PROGBITS, SHF_ALLOC},
        {".hash", SHT_HASH, SHF_ALLOC},
        {".dynsym", SHT_DYNSYM, SHF_ALLOC},
        {".dynstr", SHT_STRTAB, SHF_ALLOC},
        {".rela.dyn", SHT_RELA, SHF_ALLOC},
        {".rodata", SHT_PROGBITS, SHF_ALLOC},
        {".eh_frame", SHT_PROGBITS, SHF_ALLOC},
        {".tdata", SHT_PROGBITS, SHF_ALLOC|SHF_WRITE|SHF_TLS},
        {".tbss", SHT_NOBITS, SHF_ALLOC|SHF_WRITE|SHF_TLS},
        {".init_array", SHT_INIT_ARRAY, SHF_ALLOC|SHF_WRITE},
        {".fini_array", SHT_FINI_ARRAY, SHF_ALLOC|SHF_WRITE},
        {".dynamic", SHT_DYNAMIC, SHF_ALLOC|SHF_WRITE},
        {".got", SHT_PROGBITS, SHF_ALLOC|SHF_WRITE},
        {".data", SHT_PROGBITS, SHF_ALLOC|SHF_WRITE},
        {".bss", SHT_NOBITS, SHF_ALLOC|SHF_WRITE},
        {".eh_frame_hdr", SHT_PROGBITS, SHF_ALLOC},
        {".gnu.version", 0x6fffffff, SHF_ALLOC},
        {".gnu.version_r", 0x6ffffffe, SHF_ALLOC},
        {".init", SHT_PROGBITS, SHF_ALLOC|SHF_EXECINSTR},
        {".fini", SHT_PROGBITS, SHF_ALLOC|SHF_EXECINSTR},
        {".preinit_array", SHT_PREINIT_ARRAY, SHF_ALLOC|SHF_WRITE},
    };
    for (i32 k = 0; k < L->nsecs; k++) {
        ls[k].align = 1;
        if (k < LS_NALLOC) {
            ls[k].name  = av_cstr_(info[k].name);
            ls[k].type  = info[k].type;
            ls[k].flags = info[k].flags;
        } else {
            ls[k].type = SHT_PROGBITS;
        }
    }
    L->secs = ls;
    // input sections in order: the rest; .init_array.N and .fini_array.N by
    // priority, then the plain ones; then sections named like C
    // identifiers, grouped by name (for __start_ and __stop_ symbols)
    for (i32 pass = 0; pass < 4; pass++) {
        i32 *ord = 0, nord = 0, cord = 0;
        for (i32 oi = 0; oi < L->nobjs; oi++) {
            av_obj *o = &L->objs[oi];
            for (i32 i = 1; i < o->nsecs; i++) {
                av_osec *s = &o->secs[i];
                if (s->out < 0) continue;
                i32 k = av_secclass_(s->name, 0);
                if (k != pass) continue;
                *PUSH(m, ord, nord, cord) = oi;
                *PUSH(m, ord, nord, cord) = i;
            }
        }
        // sort pairs (stable insertion): by priority, or by name
        for (i32 a = 2; a < nord; a += 2) {
            i32 oi = ord[a], si = ord[a + 1], b = a;
            av_str nm = L->objs[oi].secs[si].name;
            i64 pr = 0;
            av_secclass_(nm, &pr);
            while (b > 0) {
                av_str pn = L->objs[ord[b - 2]].secs[ord[b - 1]].name;
                i64 pp = 0;
                av_secclass_(pn, &pp);
                b32 after = pass == 1 ? pp > pr : pass == 3 ? av_cmpstr_(pn, nm) > 0 : 0;
                if (!after) break;
                ord[b] = ord[b - 2];
                ord[b + 1] = ord[b - 1];
                b -= 2;
            }
            ord[b] = oi;
            ord[b + 1] = si;
        }
        for (i32 a = 0; a < nord; a += 2) {
            av_osec *s = &L->objs[ord[a]].secs[ord[a + 1]];
            av_lsec *d = &ls[s->out];
            if (s->out >= LS_NALLOC && !d->name.len) d->name = s->name;
            if (s->align > d->align) d->align = s->align;
            if (d->type == SHT_NOBITS) {
                d->size = (i64)av_align_((u64)d->size, (u64)s->align);
                s->outoff = d->size;
                d->size += s->size;
            } else {
                while (d->b.len % s->align) av_put1_(m, &d->b, d->flags & SHF_EXECINSTR ? 0xcc : 0);
                s->outoff = d->b.len;
                iz len = s->b.len;
                for (iz k = 0; s->out == LS_EHFRAME && k + 4 <= len;) {
                    u64 n = av_rd_((u8 *)s->b.data + k, 4);
                    if (!n) len = k;   // a terminator (crtend.o's) would hide what follows
                    else if (n > (u64)(len - k - 4)) break;
                    else k += 4 + (iz)n;
                }
                if (s->type == SHT_NOBITS) av_putz_(m, &d->b, s->size);
                else av_put_(m, &d->b, s->b.data, len);
            }
            if (pass == 3) {   // the extent of each named section
                i32 gs = av_findgsym_(L, av_concat_(m, S("__start_"), s->name));
                i32 ge = av_findgsym_(L, av_concat_(m, S("__stop_"), s->name));
                iz end = s->outoff + (d->type == SHT_NOBITS || s->type == SHT_NOBITS ? s->size : s->b.len);
                if (gs >= 0 && L->g[gs].obj < 0 && !L->g[gs].synsec) {
                    L->g[gs].synsec = s->out + 1;
                    L->g[gs].synoff = s->outoff;
                }
                if (ge >= 0 && L->g[ge].obj < 0) {
                    L->g[ge].synsec = s->out + 1;
                    L->g[ge].synoff = end;
                }
            }
        }
    }
    if (dso >= 0 && L->g[dso].synsec == LS_DATA + 1) {
        while (ls[LS_DATA].b.len % 8) av_put1_(m, &ls[LS_DATA].b, 0);
        L->g[dso].synoff = ls[LS_DATA].b.len;
        av_putz_(m, &ls[LS_DATA].b, 8);
        if (ls[LS_DATA].align < 8) ls[LS_DATA].align = 8;
    }
    // common symbols into .bss
    for (i32 gi = 0; gi < L->ng; gi++) {
        av_gsym *g = &L->g[gi];
        if (g->obj < 0) continue;
        av_osym *s = &L->objs[g->obj].syms[g->sym];
        if (s->sec != SEC_COMMON) continue;
        i64 al = s->value > 0 && !(s->value & (s->value - 1)) ? s->value : 8;
        if (al > ls[LS_BSS].align) ls[LS_BSS].align = al;
        ls[LS_BSS].size = (i64)av_align_((u64)ls[LS_BSS].size, (u64)al);
        g->addr = (u64)ls[LS_BSS].size;   // offset for now
        ls[LS_BSS].size += s->size;
    }
    for (i32 gi = 0; gi < L->ng; gi++) {   // copies of shared library data
        av_gsym *g = &L->g[gi];
        if (g->copy != 1) continue;
        i64 al = 1;
        while (al < 64 && !(g->libvalue & (u64)al)) al <<= 1;
        if (al > ls[LS_BSS].align) ls[LS_BSS].align = al;
        ls[LS_BSS].size = (i64)av_align_((u64)ls[LS_BSS].size, (u64)al);
        g->addr = (u64)ls[LS_BSS].size;
        g->copy = 2;
        ls[LS_BSS].size += g->libsize;
    }
    if (L->nplt) {
        // unwind info for the PLT: the CIE's initial rules (CFA = rsp+8)
        static const u8 cie[24] = {
            20, 0, 0, 0, 0, 0, 0, 0, 1, 'z', 'R', 0, 1, 0x78, 16, 1, 0x1b,
            0x0c, 7, 8, 0x90, 1, 0, 0,
        };
        av_buf *eh = &ls[LS_EHFRAME].b;
        while (eh->len % 8) av_put1_(m, eh, 0);
        L->pltfde = eh->len + 24;
        av_put_(m, eh, cie, 24);
        av_putle_(m, eh, 20, 4);
        av_putle_(m, eh, 28, 4);   // back to the CIE
        av_putle_(m, eh, 0, 4);    // pc_begin, set when relocating
        av_putle_(m, eh, 8*(u64)L->nplt, 4);
        av_putz_(m, eh, 8);
        ls[LS_EHFRAME].align = ls[LS_EHFRAME].align < 8 ? 8 : ls[LS_EHFRAME].align;
    }
    if (ls[LS_EHFRAME].b.len) {
        av_putz_(m, &ls[LS_EHFRAME].b, 4);   // terminator
        // .eh_frame_hdr: a sorted table of the FDEs, filled after relocation
        i32 nfde = 0;
        av_buf *eh = &ls[LS_EHFRAME].b;
        for (iz at = 0; at + 8 <= eh->len;) {
            u32 len = (u32)av_rd_(eh->data + at, 4);
            if (!len || len == 0xffffffffu) break;
            if (av_rd_(eh->data + at + 4, 4)) nfde++;
            at += 4 + (iz)len;
        }
        if (!L->jit) {
            av_putz_(m, &ls[LS_EHHDR].b, 12 + 8*(iz)nfde);
            ls[LS_EHHDR].align = 4;
        }
    }
    // PLT and GOT contents are filled when relocating
    av_putz_(m, &ls[LS_PLT].b, 8*(iz)L->nplt);
    av_putz_(m, &ls[LS_GOT].b, 8*(iz)(L->ngot + L->nplt));   // the PLT's slots last
    ls[LS_PLT].align = ls[LS_GOT].align = 8;
    if (ls[LS_TDATA].b.len || ls[LS_TBSS].size) {
        if (L->jit && !m->jittlsfn) {
            av_lerr_(L, "thread-local storage is not supported by this JIT");
            return 0;
        }
        if (L->ownstart && L->a64) {
            // the built-in _start makes the thread's block (TCB, then the
            // TLS image) in .bss and points tpidr_el0 at it
            u64 al = (u64)(ls[LS_TDATA].align > ls[LS_TBSS].align ? ls[LS_TDATA].align : ls[LS_TBSS].align);
            if (al < 16) al = 16;
            u64 size = av_align_(16, al) + av_align_(av_align_((u64)ls[LS_TDATA].b.len, (u64)ls[LS_TBSS].align)
                                                     + (u64)ls[LS_TBSS].size, al);
            if ((i64)al > ls[LS_BSS].align) ls[LS_BSS].align = (i64)al;
            ls[LS_BSS].size = (i64)av_align_((u64)ls[LS_BSS].size, al);
            L->tlsblk = (u64)ls[LS_BSS].size;
            ls[LS_BSS].size += (i64)size;
        } else if (L->ownstart) {   // nothing would set up the thread pointer
            av_lerr_(L, "thread-local storage in a static executable needs the C library's"
                     " start code (an entry, crt1.o)");
            return 0;
        }
    }
    // dynamic linking sections
    if (L->dynamic && !L->jit) {
        av_buf *ds = &ls[LS_DYNSTR].b;
        av_put1_(m, ds, 0);
        av_putz_(m, &ls[LS_DYNSYM].b, 24);
        ls[LS_DYNSYM].align = 8;
        for (i32 gi = 0; gi < L->ng; gi++) {
            av_gsym *g = &L->g[gi];
            if (!g->import && !g->exp) continue;
            g->dyn = L->ndyn + 1;
            *PUSH(m, L->dyns, L->ndyn, L->cdyn) = gi;
            av_putle_(m, &ls[LS_DYNSYM].b, av_strtab_(m, ds, g->name), 4);
            u8 type = g->plt >= 0 || g->libtype == STT_FUNC || g->libtype == STT_GNU_IFUNC ? STT_FUNC
                    : g->type == STT_TLS ? STT_TLS : g->copy ? STT_OBJECT : STT_NOTYPE;
            u8 bind = g->strong ? STB_GLOBAL : STB_WEAK, vis = 0;
            if (g->exp) {   // value, section and size once laid out
                av_osym *d = &L->objs[g->obj].syms[g->sym];
                type = d->type == STT_COMMON ? STT_OBJECT : d->type;
                bind = d->bind;
                vis = d->vis & 3;
            }
            av_put1_(m, &ls[LS_DYNSYM].b, (u8)(bind << 4 | type));
            av_put1_(m, &ls[LS_DYNSYM].b, vis);
            av_putz_(m, &ls[LS_DYNSYM].b, 18);
        }
        // the SysV hash table, so that the loader finds what is defined here
        u32 nd = (u32)L->ndyn + 1, nb = nd / 2 + 1;
        av_buf *hb = &ls[LS_HASH].b;
        av_putle_(m, hb, nb, 4);
        av_putle_(m, hb, nd, 4);
        av_putz_(m, hb, 4*(iz)(nb + nd));
        for (u32 d = nd - 1; d >= 1; d--) {   // chains in dynsym order
            u32 h = av_elfhash_(L->g[L->dyns[d - 1]].name) % nb;
            u8 *bk = hb->data + 8 + 4*h;
            av_wr_(hb->data + 8 + 4*nb + 4*d, av_rd_(bk, 4), 4);
            av_wr_(bk, d, 4);
        }
        ls[LS_HASH].align = 8;
        if (!L->shared) {
            av_putstr_(m, &ls[LS_INTERP].b, L->interp);
            av_put1_(m, &ls[LS_INTERP].b, 0);
        }
        // the helpers of 128-bit and complex arithmetic live in libgcc_s
        b32 gcc = 0, hasgcc = 0;
        for (i32 i = 0; i < L->nlibs; i++) hasgcc |= av_eq_(L->libs[i], S("libgcc_s.so.1"));
        for (i32 gi = 0; gi < L->ng && !hasgcc && !gcc; gi++) {
            av_str n = L->g[gi].name;
            if (!L->g[gi].import || n.len < 8 || n.data[0] != '_' || n.data[1] != '_') continue;
            static char const *h[] = {"__divti3", "__udivti3", "__modti3", "__umodti3",
                "__floattidf", "__floatuntidf", "__floattisf", "__floatuntisf", "__floattixf",
                "__floatuntixf", "__fixdfti", "__fixunsdfti", "__fixsfti", "__fixunssfti",
                "__fixxfti", "__fixunsxfti", "__mulsc3", "__muldc3", "__mulxc3", "__divsc3",
                "__divdc3", "__divxc3"};
            for (i32 k = 0; k < countof(h); k++) gcc |= av_eq_(n, av_cstr_(h[k]));
        }
        i32 nlibs0 = L->nlibs;   // libs given (the ones as-needed applies to)
        if (gcc) {
            av_str *nl = NEW(m, L->nlibs + 2, av_str);
            for (i32 i = 0; i < L->nlibs; i++) nl[i] = L->libs[i];
            if (!L->nlibs) nl[L->nlibs++] = S("libc.so.6");
            nl[L->nlibs++] = S("libgcc_s.so.1");
            L->libs = nl;
        }
        u32 *needed = NEW(m, L->nlibs ? L->nlibs : 1, u32);
        for (i32 i = 0; i < L->nlibs; i++) needed[i] = av_strtab_(m, ds, L->libs[i]);
        if (!L->nlibs) needed[0] = av_strtab_(m, ds, S("libc.so.6"));
        // symbol versions: each import asks for the version its library
        // defines by default (without one the loader would bind the oldest)
        i32 nver = 0;
        i32 *vidx = NEW(m, L->ndyn + 1, i32);
        for (i32 d = 0; d < L->ndyn; d++) {
            av_gsym *g = &L->g[L->dyns[d]];
            if (!g->ver.len) continue;
            for (i32 e = 0; e < d && !vidx[d]; e++) {
                av_gsym *h = &L->g[L->dyns[e]];
                if (vidx[e] && h->verlib == g->verlib && av_eq_(h->ver, g->ver)) vidx[d] = vidx[e];
            }
            if (!vidx[d]) vidx[d] = 2 + nver++;
        }
        if (nver) {
            av_buf *vs = &ls[LS_VERSYM].b, *vn = &ls[LS_VERNEED].b;
            av_putle_(m, vs, 0, 2);
            for (i32 d = 0; d < L->ndyn; d++) av_putle_(m, vs, vidx[d] ? (u64)vidx[d] : 1, 2);
            ls[LS_VERSYM].align = 2;
            ls[LS_VERNEED].align = 8;
            // one Verneed per library, a Vernaux per version
            i32 nfile = 0;
            for (i32 lib = 0; lib < L->nlibs; lib++) {
                i32 cnt = 0;
                for (i32 v = 2; v < 2 + nver; v++) {
                    for (i32 d = 0; d < L->ndyn; d++) {
                        if (vidx[d] == v) { cnt += L->g[L->dyns[d]].verlib == lib; break; }
                    }
                }
                if (!cnt) continue;
                iz at = vn->len;
                av_putle_(m, vn, 1, 2);                 // vn_version
                av_putle_(m, vn, (u64)cnt, 2);
                av_putle_(m, vn, needed[lib], 4);       // vn_file
                av_putle_(m, vn, 16, 4);                // vn_aux
                av_putle_(m, vn, 0, 4);                 // vn_next, set below
                i32 k = 0;
                for (i32 v = 2; v < 2 + nver; v++) {
                    i32 d = 0;
                    while (d < L->ndyn && vidx[d] != v) d++;
                    av_gsym *g = &L->g[L->dyns[d]];
                    if (g->verlib != lib) continue;
                    av_putle_(m, vn, av_elfhash_(g->ver), 4);
                    av_putle_(m, vn, 0, 2);             // vna_flags
                    av_putle_(m, vn, (u64)v, 2);        // vna_other: the index
                    av_putle_(m, vn, av_strtab_(m, ds, g->ver), 4);
                    av_putle_(m, vn, ++k < cnt ? 16 : 0, 4);
                }
                if (nfile++) {   // link the previous entry here
                    iz prev = 0;
                    for (iz q = 0; q < at;) { prev = q; u64 nx = av_rd_(vn->data + q + 12, 4); if (!nx) break; q += (iz)nx; }
                    av_wr_(vn->data + prev + 12, (u64)(at - prev), 4);
                }
            }
            L->nverneed = nfile;
        }
        // dynamic relocations: GOT entries of imports, absolute data words
        // (and in a shared library everything that holds an address)
        for (i32 i = 0; i < L->ngot; i++) {
            av_gotent *e = &L->got[i];
            av_osym *s = &L->objs[e->obj].syms[e->sym];
            av_gsym *g = s->glob >= 0 && s->bind != STB_LOCAL ? &L->g[s->glob] : 0;
            b32 pre = av_preempt_(L, g), tls = av_istls_(L, e->obj, e->sym);
            b32 abs = s->sec == SEC_ABS || (g && g->obj >= 0
                   && L->objs[g->obj].syms[g->sym].sec == SEC_ABS);
            i32 dyn = g ? g->dyn : 0;
            if (e->kind == 2 || e->kind == 4 || (g && g->copy)) continue;
            if (e->kind == 1 || e->kind == 3) {   // module (and offset): from the loader
                if (pre && e->kind == 1) {
                    av_adddrel_(L, LS_GOT, 8*(u64)i, R_X86_64_DTPMOD64, dyn, 0, -1, 0);
                    av_adddrel_(L, LS_GOT, 8*(u64)i + 8, R_X86_64_DTPOFF64, dyn, 0, -1, 0);
                } else if (L->shared) {
                    av_adddrel_(L, LS_GOT, 8*(u64)i, R_X86_64_DTPMOD64, 0, 0, -1, 0);
                }   // else the executable's own block: module 1, set when relocating
                continue;
            }
            if (pre) {
                av_adddrel_(L, LS_GOT, 8*(u64)i, tls ? R_X86_64_TPOFF64 : R_X86_64_GLOB_DAT,
                            dyn, 0, -1, 0);
                L->statictls |= tls && L->shared;
            } else if (L->shared && tls) {
                av_adddrel_(L, LS_GOT, 8*(u64)i, R_X86_64_TPOFF64, 0, 0, e->obj, e->sym);
                L->statictls = 1;
            } else if (L->shared && !abs) {
                av_adddrel_(L, LS_GOT, 8*(u64)i, R_X86_64_RELATIVE, 0, 0, e->obj, e->sym);
            }
        }
        for (i32 i = 0; i < L->nplt; i++) {
            av_gsym *g = &L->g[L->plt[i]];
            if (g->import) av_adddrel_(L, LS_GOT, 8*(u64)(L->ngot + i), R_X86_64_JUMP_SLOT, g->dyn, 0, -1, 0);
        }
        for (i32 gi = 0; gi < L->ng; gi++) {
            av_gsym *g = &L->g[gi];
            if (g->copy == 2) av_adddrel_(L, LS_BSS, g->addr, R_X86_64_COPY, g->dyn, 0, -1, 0);
        }
        i32 dso = av_findgsym_(L, S("__dso_handle"));
        if (L->shared && dso >= 0 && L->g[dso].synsec == LS_DATA + 1)   // its own address
            av_adddrel_(L, LS_DATA, (u64)L->g[dso].synoff, R_X86_64_RELATIVE, 0, 0, -2, 0);
        for (i32 oi = 0; oi < L->nobjs; oi++) {
            av_obj *o = &L->objs[oi];
            for (i32 i = 1; i < o->nsecs; i++) {
                av_osec *s = &o->secs[i];
                if (s->out < 0 || !(s->flags & SHF_ALLOC)) continue;
                for (i32 k = 0; k < s->nrels; k++) {
                    av_orel *r = &s->rels[k];
                    av_osym *sym = &o->syms[r->sym];
                    if (r->type != R_X86_64_64) continue;
                    av_gsym *g = sym->glob >= 0 && sym->bind != STB_LOCAL ? &L->g[sym->glob] : 0;
                    b32 pre = av_preempt_(L, g);
                    b32 abs = sym->sec == SEC_ABS || (g && g->obj >= 0
                           && L->objs[g->obj].syms[g->sym].sec == SEC_ABS);
                    if (g && g->copy) continue;
                    if (!pre && (!L->shared || abs)) continue;   // known when relocating
                    if (!L->shared && !(s->flags & SHF_WRITE)) continue;   // a copy or PLT entry
                    if (!(ls[s->out].flags & SHF_WRITE)) {
                        av_lerr_(L, "%S: absolute address of %S in read-only %S of a shared library",
                                 o->name, sym->name, s->name);
                        continue;
                    }
                    u64 at = (u64)(s->outoff + r->off);
                    if (pre) av_adddrel_(L, s->out, at, R_X86_64_64, g->dyn, r->add, -1, 0);
                    else av_adddrel_(L, s->out, at, R_X86_64_RELATIVE, 0, r->add, oi, r->sym);
                }
            }
        }
        // .dynamic: filled in after layout, sized now
        b32 *used = NEW(m, L->nlibs + 1, b32);
        for (i32 i = 0; i < L->nlibs; i++) used[i] = !L->asneeded || i >= nlibs0;
        for (i32 d = 0; d < L->ndyn; d++) {
            i32 lib = L->g[L->dyns[d]].lib;
            if (lib >= 0 && lib < L->nlibs) used[lib] = 1;
        }
        if (!L->nlibs) used[0] = 1;
        L->nneeded = 0;
        for (i32 i = 0; i < (L->nlibs ? L->nlibs : 1); i++) L->nneeded += used[i];
        if (L->soname.len) L->sonameoff = av_strtab_(m, ds, L->soname);
        i32 ndyn = L->nneeded + 28;
        av_putz_(m, &ls[LS_DYNAMIC].b, 16*(iz)ndyn);
        ls[LS_DYNAMIC].align = 8;
        for (i32 i = 0, j = 0; i < (L->nlibs ? L->nlibs : 1); i++) {
            if (!used[i]) continue;
            u8 *e = ls[LS_DYNAMIC].b.data + 16*j++;
            e[0] = 1;   // DT_NEEDED
            for (i32 k = 0; k < 4; k++) e[8 + k] = (u8)(needed[i] >> (8*k));
        }
    }
    if (!L->jit) {   // IFUNCs: their PLT slots, filled by their resolvers, last
        for (i32 i = 0; i < L->nplt; i++) {
            av_gsym *g = &L->g[L->plt[i]];
            if (g->obj >= 0) av_adddrel_(L, LS_GOT, 8*(u64)(L->ngot + i), R_X86_64_IRELATIVE,
                                         0, 0, g->obj, g->sym);
        }
        av_putz_(m, &ls[LS_RELADYN].b, 24*(iz)L->ndrel);
        ls[LS_RELADYN].align = 8;
    }
    if (m->errors) return 0;

    // addresses (relative to the base); the TLS block starts aligned to
    // its strictest member (static glibc assumes so)
    if (ls[LS_TBSS].align > ls[LS_TDATA].align) ls[LS_TDATA].align = ls[LS_TBSS].align;
    u64 page = L->page, a = 0;
    static const i32 rorder[] = {LS_INTERP, LS_HASH, LS_DYNSYM, LS_DYNSTR, LS_VERSYM, LS_VERNEED,
                                 LS_RELADYN, LS_RODATA, LS_EHFRAME, LS_EHHDR};
    static const i32 xorder[] = {LS_INIT, LS_TEXT, LS_FINI, LS_PLT};
    static const i32 worder[] = {LS_TDATA, LS_TBSS, LS_PREINITARRAY, LS_INITARRAY, LS_FINIARRAY,
                                 LS_DYNAMIC, LS_GOT, LS_DATA, LS_BSS};
    if (!L->jit) a = 64 + 56*10;   // headers
    for (i32 pass = 0; pass < 3; pass++) {
        i32 const *ord = L->jit ? (pass == 0 ? xorder : pass == 1 ? rorder : worder)
                                : (pass == 0 ? rorder : pass == 1 ? xorder : worder);
        i32 n = ord == rorder ? countof(rorder) : ord == xorder ? countof(xorder) : countof(worder);
        if (pass) a = av_align_(a, page);
        for (i32 i = 0; i < n; i++) {
            av_lsec *s = &ls[ord[i]];
            a = av_align_(a, (u64)s->align);
            s->addr = a;
            if (ord[i] == LS_TBSS) continue;   // occupies no address space
            a += s->type == SHT_NOBITS ? (u64)s->size : (u64)s->b.len;
            if (ord[i] == LS_TDATA) {
                L->tlsaddr = s->addr;
                L->tlsalign = s->align > ls[LS_TBSS].align ? s->align : ls[LS_TBSS].align;
            }
        }
        if (pass == 0) L->rend = a;
        if (pass == 1) L->rxend = a;
        if (L->jit && pass == 0) L->textsize = av_align_(a, page);
    }
    L->size = av_align_(a, page);
    // .tbss follows .tdata in the TLS template
    ls[LS_TBSS].addr = av_align_(ls[LS_TDATA].addr + (u64)ls[LS_TDATA].b.len, (u64)ls[LS_TBSS].align);
    L->tlsend = av_align_(ls[LS_TBSS].addr + (u64)ls[LS_TBSS].size - L->tlsaddr,
                          (u64)(L->tlsalign ? L->tlsalign : 1));
    for (i32 gi = 0; gi < L->ng; gi++) {
        av_gsym *g = &L->g[gi];
        if (g->obj >= 0 && L->objs[g->obj].syms[g->sym].sec == SEC_COMMON) {
            g->addr += ls[LS_BSS].addr;
        }
    }
    if (L->tlsblk) L->tlsblk += ls[LS_BSS].addr;
    for (i32 gi = 0; gi < L->ng; gi++) {
        av_gsym *g = &L->g[gi];
        if (g->obj >= 0 && g->plt >= 0) {
            g->addr = ls[LS_PLT].addr + 8*(u64)g->plt;   // an IFUNC
        } else if (g->obj >= 0 && L->objs[g->obj].syms[g->sym].sec != SEC_COMMON) {
            av_osym *s = &L->objs[g->obj].syms[g->sym];
            if (s->sec == SEC_ABS) g->addr = (u64)s->value;   // absolute: fixed later
            else g->addr = av_symaddr2_(L, g->obj, g->sym);
        } else if (g->synth && g->synsec) {
            av_lsec *ss = &ls[g->synsec - 1];
            g->addr = g->synend == 2 ? 0 : ss->addr + (g->synend ? (ss->type == SHT_NOBITS
                      ? (u64)ss->size : (u64)ss->b.len) : (u64)g->synoff);
        } else if (g->synth) {
            g->addr = ls[LS_GOT].addr;
        } else if (g->copy == 2) {
            g->addr += ls[LS_BSS].addr;
        } else if (g->copy) {
            continue;
        } else if (g->obj < 0 && g->plt >= 0) {
            g->addr = ls[LS_PLT].addr + 8*(u64)g->plt;   // calls go through the PLT
        } else if (g->obj < 0 && !L->jit) {
            g->addr = 0;
        }
    }
    for (i32 gi = 0; gi < L->ng; gi++) {
        if (L->g[gi].copy == 3) L->g[gi].addr = L->g[L->g[gi].copyof].addr;
    }
    return 1;
}

static void av_wr_(u8 *p, u64 v, i32 n)
{
    for (i32 i = 0; i < n; i++) p[i] = (u8)(v >> (8*i));
}

// Output section header numbers (0 for sections left out).
static void av_shidx_(av_image *L)
{
    i32 nsh = 1;
    for (i32 k = 0; k < L->nsecs; k++) {
        av_lsec *s = &L->secs[k];
        b32 nobits = s->type == SHT_NOBITS;
        s->shidx = k != LS_TEXT && (nobits ? !s->size : !s->b.len) ? 0 : nsh++;
    }
}

// One AArch64 relocation at p (address P): S the symbol's address, A the
// addend, G its GOT slot's.
static void av_areloc_(av_image *L, av_obj *o, av_osec *s, av_orel *r, av_osym *sym, u8 *p,
                       u64 P, u64 S, i64 A, u64 G, b32 undef, b32 alloc)
{
    u64 X = S + (u64)A, base = L->base;
    u32 w = r->type >= 263 ? (u32)av_rd_(p, 4) : 0;
    i64 d = (i64)(X - P);
    i64 lo = 0, hi = 0;   // range of d (or of the value)
    u64 v = 0;
    i32 n = 4;
    #define PAGE(x) ((x) & ~(u64)0xfff)
    switch (r->type) {
    case 0: case 256: return;
    case R_AARCH64_ABS64: av_wr_(p, X, 8); return;
    case R_AARCH64_ABS32:
        if (alloc && (i64)X < INT32_MIN) goto range;
        if (alloc && X > UINT32_MAX && (i64)X >= 0) goto range;
        av_wr_(p, X, 4);
        return;
    case R_AARCH64_ABS16: av_wr_(p, X, 2); return;
    case R_AARCH64_PREL64: av_wr_(p, (u64)d, 8); return;
    case R_AARCH64_PREL32:
        if (d < INT32_MIN || d > INT32_MAX) goto range;
        av_wr_(p, (u64)d, 4);
        return;
    case R_AARCH64_PREL16:
        if (d < INT16_MIN || d > INT16_MAX) goto range;
        av_wr_(p, (u64)d, 2);
        return;
    case R_AARCH64_CALL26: case R_AARCH64_JUMP26:
        if (undef && !S) {   // an undefined weak function: a call does nothing
            w = r->type == R_AARCH64_CALL26 ? 0xd503201fu : w;
            break;
        }
        lo = -((i64)1 << 27), hi = (i64)1 << 27;
        if (d < lo || d >= hi || (d & 3)) goto range;
        w = (w & 0xfc000000u) | ((u32)(d >> 2) & 0x3ffffffu);
        break;
    case R_AARCH64_CONDBR19: case R_AARCH64_LD_PREL_LO19:
        if (d < -((i64)1 << 20) || d >= (i64)1 << 20 || (d & 3)) goto range;
        w = (w & 0xff00001fu) | ((u32)(d >> 2) & 0x7ffffu) << 5;
        break;
    case R_AARCH64_TSTBR14:
        if (d < -((i64)1 << 15) || d >= (i64)1 << 15 || (d & 3)) goto range;
        w = (w & 0xfff8001fu) | ((u32)(d >> 2) & 0x3fffu) << 5;
        break;
    case R_AARCH64_ADR_PREL_LO21:
        if (d < -((i64)1 << 20) || d >= (i64)1 << 20) goto range;
        w = (w & 0x9f00001fu) | ((u32)d & 3) << 29 | (((u32)d >> 2) & 0x7ffffu) << 5;
        break;
    case R_AARCH64_ADR_PREL_PG_HI21: case R_AARCH64_ADR_PREL_PG_HI21_NC:
    case R_AARCH64_ADR_GOT_PAGE: case R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21: {
        u64 t = r->type == R_AARCH64_ADR_GOT_PAGE || r->type == R_AARCH64_TLSIE_ADR_GOTTPREL_PAGE21 ? G + (u64)A : X;
        i64 pd = (i64)(PAGE(t) - PAGE(P)) >> 12;
        if (r->type != R_AARCH64_ADR_PREL_PG_HI21_NC && (pd < -((i64)1 << 20) || pd >= (i64)1 << 20)) goto range;
        w = (w & 0x9f00001fu) | ((u32)pd & 3) << 29 | (((u32)pd >> 2) & 0x7ffffu) << 5;
    } break;
    case R_AARCH64_ADD_ABS_LO12_NC:
        w = (w & 0xffc003ffu) | ((u32)X & 0xfff) << 10;
        break;
    case R_AARCH64_LDST8_ABS_LO12_NC: case R_AARCH64_LDST16_ABS_LO12_NC:
    case R_AARCH64_LDST32_ABS_LO12_NC: case R_AARCH64_LDST64_ABS_LO12_NC:
    case R_AARCH64_LDST128_ABS_LO12_NC: case R_AARCH64_LD64_GOT_LO12_NC:
    case R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC: {
        u32 sh = r->type == R_AARCH64_LDST8_ABS_LO12_NC ? 0 : r->type == R_AARCH64_LDST16_ABS_LO12_NC ? 1
               : r->type == R_AARCH64_LDST32_ABS_LO12_NC ? 2 : r->type == R_AARCH64_LDST128_ABS_LO12_NC ? 4 : 3;
        u64 t = r->type == R_AARCH64_LD64_GOT_LO12_NC || r->type == R_AARCH64_TLSIE_LD64_GOTTPREL_LO12_NC
              ? G + (u64)A : X;
        if (t & (((u64)1 << sh) - 1)) {
            av_lerr_(L, "%S: misaligned address of %S for its access in %S", o->name, sym->name, s->name);
            return;
        }
        w = (w & 0xffc003ffu) | (((u32)t & 0xfff) >> sh) << 10;
    } break;
    case R_AARCH64_TLSLE_ADD_TPREL_HI12: case R_AARCH64_TLSLE_ADD_TPREL_LO12:
    case R_AARCH64_TLSLE_ADD_TPREL_LO12_NC:
        v = X - base - L->tlsaddr + av_atcb_(L);
        if (r->type == R_AARCH64_TLSLE_ADD_TPREL_HI12 && v >= ((u64)1 << 24)) goto range;
        if (r->type == R_AARCH64_TLSLE_ADD_TPREL_LO12 && v >= 4096) goto range;
        w = (w & 0xffc003ffu) | ((u32)(r->type == R_AARCH64_TLSLE_ADD_TPREL_HI12 ? v >> 12 : v) & 0xfff) << 10;
        break;
    case R_AARCH64_TLSDESC_ADR_PAGE21: case R_AARCH64_TLSDESC_LD64_LO12:
    case R_AARCH64_TLSDESC_ADD_LO12: case R_AARCH64_TLSDESC_CALL:
        // a TLS descriptor (clang -fPIC): local exec in a static executable,
        // as ld does: x0 = the offset (movz, movk), the add and call nops
        v = X - base - L->tlsaddr + av_atcb_(L);
        if (v >= ((u64)1 << 32)) goto range;
        w = r->type == R_AARCH64_TLSDESC_ADR_PAGE21 ? 0xd2a00000u | (u32)(v >> 16 & 0xffff) << 5
          : r->type == R_AARCH64_TLSDESC_LD64_LO12 ? 0xf2800000u | (u32)(v & 0xffff) << 5 : 0xd503201fu;
        break;
    case 263: case 264: case 265: case 266: case 267: case 268: case 269: {   // MOVW_UABS_G0..G3
        u32 k = (r->type - 263) / 2;
        w = (w & 0xffe0001fu) | ((u32)(X >> 16*k) & 0xffff) << 5;
    } break;
    default:
        av_lerr_(L, "%S: unsupported relocation type %d in %S", o->name, (int)r->type, s->name);
        return;
    }
    #undef PAGE
    av_wr_(p, w, n);
    return;
range:
    av_lerr_(L, "%S: relocation to %S out of range in %S", o->name, sym->name, s->name);
}

// The built-in AArch64 _start's TLS setup: tpidr_el0 = the block, and
// the TLS image copied in after the TCB.
static void av_atlsstart_(av_image *L)
{
    av_obj *o = &L->objs[L->nobjs - 1];
    if (!L->tlsblk || !av_eq_(o->name, S("<start>")) || o->nsecs < 2 || o->secs[1].out != LS_TEXT) return;
    u64 blk = L->base + L->tlsblk, src = L->base + L->secs[LS_TDATA].addr;
    u64 len = (u64)L->secs[LS_TDATA].b.len, tcb = av_atcb_(L);
    if (tcb >= 4096 || blk >= ((u64)1 << 48) || src >= ((u64)1 << 48) || len >= ((u64)1 << 32)) {
        av_lerr_(L, "thread-local storage too large or too aligned for the built-in _start");
        return;
    }
    u32 code[16];
    i32 n = 0;
    for (u32 k = 0; k < 3; k++) code[n++] = (k ? 0xf2800000u : 0xd2800000u) | k << 21 | (u32)(blk >> 16*k & 0xffff) << 5 | 9;
    code[n++] = 0xd51bd049u;                          // msr tpidr_el0, x9
    code[n++] = 0x91000129u | (u32)tcb << 10;         // add x9, x9, #tcb
    for (u32 k = 0; k < 3; k++) code[n++] = (k ? 0xf2800000u : 0xd2800000u) | k << 21 | (u32)(src >> 16*k & 0xffff) << 5 | 10;
    for (u32 k = 0; k < 2; k++) code[n++] = (k ? 0xf2800000u : 0xd2800000u) | k << 21 | (u32)(len >> 16*k & 0xffff) << 5 | 11;
    code[n++] = 0xb40000abu;                          // cbz x11, .+20
    code[n++] = 0x3840154cu;                          // ldrb w12, [x10], #1
    code[n++] = 0x3800152cu;                          // strb w12, [x9], #1
    code[n++] = 0xd100056bu;                          // sub x11, x11, #1
    code[n++] = 0x17fffffcu;                          // b .-16
    u8 *p = L->secs[LS_TEXT].b.data + o->secs[1].outoff + 8;
    for (i32 k = 0; k < n; k++) av_wr_(p + 4*k, code[k], 4);
}

// Apply relocations for loading at base; fill PLT, GOT and dynamic data.
static b32 av_linkapply_(av_image *L, u64 base)
{
    av_module *m = L->m;
    av_lsec *ls = L->secs;
    L->base = base;
    if (L->a64 && L->ownstart) av_atlsstart_(L);
    // absolute symbol addresses in the JIT are already absolute
    #define AV_ABSADDR(g) ((g)->obj < 0 && L->jit && (g)->plt < 0)
    for (i32 i = 0; i < L->nplt; i++) {
        u8 *p = ls[LS_PLT].b.data + 8*i;
        u64 at = ls[LS_PLT].addr + 8*(u64)i;
        u64 slot = ls[LS_GOT].addr + 8*(u64)(L->ngot + i);
        p[0] = 0xff;
        p[1] = 0x25;
        av_wr_(p + 2, slot - (at + 6), 4);
        p[6] = 0x66;
        p[7] = 0x90;
    }
    if (L->nplt) {
        u64 at = base + ls[LS_EHFRAME].addr + (u64)L->pltfde + 8;
        av_wr_(ls[LS_EHFRAME].b.data + L->pltfde + 8, base + ls[LS_PLT].addr - at, 4);
    }
    for (i32 i = 0; i < L->nplt; i++) {   // the PLT's slots: the loader fills them
        av_gsym *g = &L->g[L->plt[i]];
        u64 v = L->jit && L->resolve ? (u64)(uintptr_t)L->resolve(L->ctx, g->name) : 0;
        if (L->jit && !v && g->strong) av_lerr_(L, "undefined symbol %S", g->name);
        av_wr_(ls[LS_GOT].b.data + 8*(L->ngot + i), v, 8);
    }
    for (i32 i = 0; i < L->ngot; i++) {
        av_gotent *e = &L->got[i];
        av_osym *s = &L->objs[e->obj].syms[e->sym];
        av_gsym *g = s->glob >= 0 ? &L->g[s->glob] : 0;
        u64 v;
        if (e->kind && L->jit) {
            av_lerr_(L, "%S: general dynamic thread-local access is not supported by the JIT",
                     L->objs[e->obj].name);
            break;
        }
        if (e->kind == 1 || e->kind == 3) {
            v = 1;   // module 1: the executable (in a shared library the loader's)
        } else if (e->kind == 4 || (e->kind == 2 && av_preempt_(L, g))) {
            v = 0;
        } else if (e->kind == 2) {
            v = av_symaddr2_(L, e->obj, e->sym) - L->tlsaddr;
        } else if (g && g->copy) {
            v = base + g->addr;
        } else if (g && g->import) {
            v = L->jit && L->resolve ? (u64)(uintptr_t)L->resolve(L->ctx, g->name) : 0;
            if (L->jit && !v && g->strong) {
                av_lerr_(L, "undefined symbol %S", g->name);
            }
            if (L->jit && v && g->type == STT_TLS) {
                // the host's thread-local, at a fixed offset from the thread
                // pointer when it is in static TLS (the executable and the
                // libraries loaded with it)
                i64 off = (i64)(v - m->jittp);
                if (off >= 0 || (m->jittlsmax && -off > m->jittlsmax)) {
                    av_lerr_(L, "thread-local %S is not in static TLS (a dlopen'ed library?)", g->name);
                }
                v = (u64)off;
            }
        } else if (av_istls_(L, e->obj, e->sym)) {
            v = L->a64 ? av_symaddr2_(L, e->obj, e->sym) - L->tlsaddr + av_atcb_(L)
                       : av_symaddr2_(L, e->obj, e->sym) - L->tlsaddr - L->tlsend;
        } else if (g && g->obj < 0 && !g->synth) {
            v = 0;   // undefined weak
        } else {
            v = base + av_symaddr2_(L, e->obj, e->sym);
            if (s->sec == SEC_ABS || (g && g->obj >= 0
                    && L->objs[g->obj].syms[g->sym].sec == SEC_ABS)) v -= base;
        }
        av_wr_(ls[LS_GOT].b.data + 8*i, v, 8);
    }
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        av_obj *o = &L->objs[oi];
        for (i32 i = 1; i < o->nsecs; i++) {
            av_osec *s = &o->secs[i];
            if (s->out < 0) continue;
            av_lsec *d = &ls[s->out];
            b32 alloc = (s->flags & SHF_ALLOC) != 0;
            if (d->type == SHT_NOBITS && s->nrels) {
                av_lerr_(L, "%S: relocations in %S", o->name, s->name);
                continue;
            }
            for (i32 k = 0; k < s->nrels; k++) {
                av_orel *r = &s->rels[k];
                av_osym *sym = &o->syms[r->sym];
                av_gsym *g = sym->glob >= 0 ? &L->g[sym->glob] : 0;
                u8 *p = d->b.data + s->outoff + r->off;
                u64 P = base + d->addr + (u64)s->outoff + (u64)r->off;
                u64 S = av_symaddr2_(L, oi, r->sym);
                b32 isabs = sym->sec == SEC_ABS || (g && g->obj >= 0
                         && L->objs[g->obj].syms[g->sym].sec == SEC_ABS);
                b32 undef = g && g->obj < 0 && !g->synth && !g->copy;
                if (!alloc) {
                    // debug sections: addresses are absolute, offsets plain
                } else if (isabs) {
                    S = (u64)(sym->sec == SEC_ABS ? sym->value
                              : L->objs[g->obj].syms[g->sym].value);
                } else if (undef && L->jit && (g->plt < 0 || r->type != R_X86_64_PLT32)) {
                    S = L->resolve ? (u64)(uintptr_t)L->resolve(L->ctx, g->name) : 0;
                } else if (undef && !L->jit && g->plt < 0) {
                    S = 0;
                } else {
                    S += base;
                }
                if (!alloc && sym->sec > 0 && !av_secdropped_(o, sym->sec)
                        && (o->secs[sym->sec].flags & SHF_ALLOC)) {
                    S += base;
                }
                i64 A = r->add;
                u64 G = 0;
                if (av_gotneed_(r->type)) {
                    i32 slot = av_gotfor_(L, oi, r->sym, r->type, 0);
                    G = base + ls[LS_GOT].addr + 8*(u64)slot;
                }
                if (L->a64) {
                    av_areloc_(L, o, s, r, sym, p, P, S, A, G, undef, alloc);
                    continue;
                }
                u64 v;
                i32 n;
                b32 pcrel = 0, sgn = 0;
                switch (r->type) {
                case R_X86_64_NONE: continue;
                case R_X86_64_64:
                    if (undef && L->dynamic && !L->jit && (s->flags & SHF_WRITE)) {
                        v = 0;   // filled by the dynamic linker
                    } else {
                        v = S + (u64)A;
                    }
                    n = 8;
                    break;
                case R_X86_64_PC32: case R_X86_64_PLT32:
                    v = S + (u64)A - P; n = 4; pcrel = 1; break;
                case R_X86_64_PC64: v = S + (u64)A - P; n = 8; break;
                case R_X86_64_GOTPCRELX: case R_X86_64_REX_GOTPCRELX:
                    // a load of a local address from the GOT becomes a lea of it
                    if (alloc && r->off >= 2 && p[-2] == 0x8b && !undef && !isabs
                            && !av_istls_(L, oi, r->sym) && sym->type != STT_GNU_IFUNC
                            && (!g || g->type != STT_GNU_IFUNC) && !av_preempt_(L, g)) {
                        p[-2] = 0x8d;
                        v = S + (u64)A - P; n = 4; pcrel = 1; break;
                    }
                    v = G + (u64)A - P; n = 4; pcrel = 1; break;
                case R_X86_64_GOTPCREL: case R_X86_64_GOTTPOFF:
                case R_X86_64_TLSGD: case R_X86_64_TLSLD:
                    v = G + (u64)A - P; n = 4; pcrel = 1; break;
                case R_X86_64_32:  v = S + (u64)A; n = 4; break;
                case R_X86_64_32S: v = S + (u64)A; n = 4; sgn = 1; break;
                case R_X86_64_16:  v = S + (u64)A; n = 2; break;
                case R_X86_64_8:   v = S + (u64)A; n = 1; break;
                case R_X86_64_PC16: v = S + (u64)A - P; n = 2; break;
                case R_X86_64_PC8:  v = S + (u64)A - P; n = 1; break;
                case R_X86_64_TPOFF32:
                    if (L->jit) {   // JIT code reaches TLS only through its stubs
                        av_lerr_(L, "%S: thread-local access the JIT cannot do", o->name);
                        continue;
                    }
                    v = S - base - L->tlsaddr - L->tlsend + (u64)A; n = 4; sgn = 1; break;
                case R_X86_64_TPOFF64:
                    v = S - base - L->tlsaddr - L->tlsend + (u64)A; n = 8; break;
                case R_X86_64_DTPOFF32:
                    v = S - L->tlsaddr - (alloc ? base : 0) + (u64)A; n = 4; break;
                case R_X86_64_DTPOFF64:
                    v = S - L->tlsaddr - (alloc ? base : 0) + (u64)A; n = 8; break;
                case R_X86_64_SIZE32: v = (u64)sym->size + (u64)A; n = 4; break;
                case R_X86_64_SIZE64: v = (u64)sym->size + (u64)A; n = 8; break;
                default:
                    av_lerr_(L, "%S: unsupported relocation type %d in %S", o->name,
                             (int)r->type, s->name);
                    continue;
                }
                if (n == 4 && (pcrel || sgn) && ((i64)v < INT32_MIN || (i64)v > INT32_MAX)) {
                    av_lerr_(L, "%S: relocation to %S out of range in %S%s", o->name,
                             sym->name, s->name, undef && L->jit ? ": compile with -fPIC" : "");
                    continue;
                }
                if (n == 4 && !pcrel && !sgn && v > UINT32_MAX && alloc) {
                    av_lerr_(L, "%S: relocation to %S out of range in %S", o->name,
                             sym->name, s->name);
                    continue;
                }
                av_wr_(p, v, n);
            }
        }
    }
    if (L->dynamic && !L->jit) {
        av_shidx_(L);
        for (i32 d = 0; d < L->ndyn; d++) {   // what this executable defines
            av_gsym *g = &L->g[L->dyns[d]];
            u8 *e = ls[LS_DYNSYM].b.data + 24*(d + 1);
            if (g->exp) {
                av_osym *y = &L->objs[g->obj].syms[g->sym];
                u64 shndx = y->sec == SEC_ABS ? SHN_ABS : y->sec == SEC_COMMON ? (u64)ls[LS_BSS].shidx
                          : (u64)ls[L->objs[g->obj].secs[y->sec].out].shidx;
                av_wr_(e + 6, shndx, 2);
                av_wr_(e + 8, y->sec == SEC_ABS ? (u64)y->value : y->type == STT_TLS
                              ? g->addr - L->tlsaddr : y->type == STT_GNU_IFUNC
                              ? base + av_defaddr_(L, g->obj, g->sym) : base + g->addr, 8);
                av_wr_(e + 16, (u64)y->size, 8);
            } else if (g->copy) {
                av_wr_(e + 6, (u64)ls[LS_BSS].shidx, 2);
                av_wr_(e + 8, base + g->addr, 8);
                av_wr_(e + 16, (u64)g->libsize, 8);
            } else if (g->canon) {
                av_wr_(e + 8, base + g->addr, 8);   // its PLT entry, still undefined
            }
        }
        u8 *e = ls[LS_DYNAMIC].b.data + 16*L->nneeded;
        u64 tags[][2] = {
            {4, base + ls[LS_HASH].addr}, {5, base + ls[LS_DYNSTR].addr},
            {6, base + ls[LS_DYNSYM].addr}, {10, (u64)ls[LS_DYNSTR].b.len}, {11, 24},
            {7, base + ls[LS_RELADYN].addr}, {8, (u64)ls[LS_RELADYN].b.len}, {9, 24},
            {21, 0}, {24, 0}, {30, L->statictls ? 0x18 : 8}, {0x6ffffffb, 1}, {14, L->sonameoff},
            {25, base + ls[LS_INITARRAY].addr}, {27, (u64)ls[LS_INITARRAY].b.len},
            {26, base + ls[LS_FINIARRAY].addr}, {28, (u64)ls[LS_FINIARRAY].b.len},
            {0x6ffffff0, base + ls[LS_VERSYM].addr}, {0x6ffffffe, base + ls[LS_VERNEED].addr},
            {0x6fffffff, (u64)L->nverneed},
            {32, base + ls[LS_PREINITARRAY].addr}, {33, (u64)ls[LS_PREINITARRAY].b.len},
            {12, base + ls[LS_INIT].addr}, {13, base + ls[LS_FINI].addr},
        };
        i32 nt = 0;
        for (i32 i = 0; i < countof(tags); i++) {
            if ((tags[i][0] == 25 || tags[i][0] == 27) && !ls[LS_INITARRAY].b.len) continue;
            if ((tags[i][0] == 26 || tags[i][0] == 28) && !ls[LS_FINIARRAY].b.len) continue;
            if (tags[i][0] >= 0x6ffffff0 && !L->nverneed) continue;
            if ((tags[i][0] == 21 && L->shared) || (tags[i][0] == 14 && !L->soname.len)) continue;
            if ((tags[i][0] == 32 || tags[i][0] == 33) && !ls[LS_PREINITARRAY].b.len) continue;
            if ((tags[i][0] == 12 && !ls[LS_INIT].b.len) || (tags[i][0] == 13 && !ls[LS_FINI].b.len)) continue;
            av_wr_(e + 16*nt, tags[i][0], 8);
            av_wr_(e + 16*nt + 8, tags[i][1], 8);
            nt++;
        }
    }
    for (i32 i = 0; i < L->ndrel && !L->jit; i++) {
        av_drel *d = &L->drel[i];
        u64 off = base + ls[d->sec].addr + d->off, add = (u64)d->add;
        if (d->obj == -2) add += off;
        else if (d->obj >= 0 && d->type == R_X86_64_TPOFF64)
            add += av_symaddr2_(L, d->obj, d->sym) - L->tlsaddr;
        else if (d->obj >= 0 && d->type == R_X86_64_IRELATIVE)
            add += base + av_defaddr_(L, d->obj, d->sym);
        else if (d->obj >= 0) add += base + av_symaddr2_(L, d->obj, d->sym);
        u8 *e = ls[LS_RELADYN].b.data + 24*i;
        av_wr_(e, off, 8);
        av_wr_(e + 8, (u64)d->dyn << 32 | d->type, 8);
        av_wr_(e + 16, add, 8);
    }
    #undef AV_ABSADDR
    (void)m;
    return !L->m->errors;
}

// The built-in _start, as an object.
static void av_startobj_(av_module *m, av_obj *o, b32 dynamic)
{
    av_addsec_(m, o, "", SHT_NULL, 0, 0);
    i32 t = av_addsec_(m, o, ".text", SHT_PROGBITS, SHF_ALLOC|SHF_EXECINSTR, 16);
    o->secs[t].out = -1;
    av_addsym_(m, o, S(""), 0, 0, 0, 0, 0);
    av_addsym_(m, o, S("_start"), STB_GLOBAL, STT_FUNC, t, 0, 0);
    i32 smain = av_addsym_(m, o, S("main"), STB_GLOBAL, STT_NOTYPE, SEC_UNDEF, 0, 0);
    av_buf *b = &o->secs[t].b;
    if (m->target == AV_AARCH64) {   // static only
        static const u32 code[] = {
            0xd280001du,   // mov x29, #0
            0xd280001eu,   // mov x30, #0
            // room for the TLS setup (av_atlsstart_)
            0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu,
            0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu,
            0xd503201fu, 0xd503201fu, 0xd503201fu, 0xd503201fu,
            0xf94003e0u,   // ldr x0, [sp]          argc
            0x910023e1u,   // add x1, sp, #8        argv
            0x8b000c22u,   // add x2, x1, x0, lsl 3
            0x91002042u,   // add x2, x2, #8        envp
            0x94000000u,   // bl main
            0xd2800bc8u,   // mov x8, #94           exit_group
            0xd4000001u,   // svc #0
            0xd4207d00u,   // brk #1000
        };
        for (i32 k = 0; k < countof(code); k++) av_putle_(m, b, code[k], 4);
        av_addrel_(m, &o->secs[t], 88, R_AARCH64_CALL26, smain, 0);
        (void)dynamic;
    } else if (!dynamic) {
        static const u8 code[] = {
            0x31, 0xed,                     // xor ebp, ebp
            0x48, 0x8b, 0x3c, 0x24,         // mov rdi, [rsp]
            0x48, 0x8d, 0x74, 0x24, 0x08,   // lea rsi, [rsp+8]
            0x48, 0x8d, 0x54, 0xfe, 0x08,   // lea rdx, [rsi+rdi*8+8]
            0x48, 0x83, 0xe4, 0xf0,         // and rsp, -16
            0xe8, 0, 0, 0, 0,               // call main
            0x89, 0xc7,                     // mov edi, eax
            0xb8, 0xe7, 0, 0, 0,            // mov eax, 231 (exit_group)
            0x0f, 0x05,                     // syscall
            0xf4,                           // hlt
        };
        av_put_(m, b, code, countof(code));
        av_addrel_(m, &o->secs[t], 21, R_X86_64_PLT32, smain, -4);
    } else {
        i32 slsm = av_addsym_(m, o, S("__libc_start_main"), STB_GLOBAL, STT_FUNC, SEC_UNDEF, 0, 0);
        static const u8 code[] = {
            0x31, 0xed,                     // xor ebp, ebp
            0x49, 0x89, 0xd1,               // mov r9, rdx
            0x5e,                           // pop rsi
            0x48, 0x89, 0xe2,               // mov rdx, rsp
            0x48, 0x83, 0xe4, 0xf0,         // and rsp, -16
            0x50,                           // push rax
            0x54,                           // push rsp
            0x45, 0x31, 0xc0,               // xor r8d, r8d
            0x31, 0xc9,                     // xor ecx, ecx
            0x48, 0x8d, 0x3d, 0, 0, 0, 0,   // lea rdi, [rip+main]
            0xff, 0x15, 0, 0, 0, 0,         // call [rip+__libc_start_main@GOT]
            0xf4,                           // hlt
        };
        av_put_(m, b, code, countof(code));
        av_addrel_(m, &o->secs[t], 23, R_X86_64_PC32, smain, -4);
        av_addrel_(m, &o->secs[t], 29, R_X86_64_GOTPCRELX, slsm, -4);
    }
    o->name = S("<start>");
}

// ar archives: members are loaded only when they define something still
// undefined, as linkers do

static u64 av_ardec_(u8 const *p, i32 n)
{
    u64 v = 0;
    for (i32 i = 0; i < n && p[i] >= '0' && p[i] <= '9'; i++) v = v*10 + (u64)(p[i] - '0');
    return v;
}

// the member whose header is at off: its name and contents
static b32 av_armember_(av_archive *ar, u64 off, av_str *name, av_str *body)
{
    u8 const *p = (u8 const *)ar->data.data;
    u64 n = (u64)ar->data.len;
    if (off > n || n - off < 60 || p[off + 58] != '`') return 0;
    u64 size = av_ardec_(p + off + 48, 10);
    if (size > n - off - 60) return 0;
    body->data = (char *)p + off + 60;
    body->len = (iz)size;
    char const *nm = (char const *)p + off;
    iz len = 0;
    if (nm[0] == '/' && nm[1] >= '0' && nm[1] <= '9') {   // "/123": in the long names
        u64 lo = av_ardec_((u8 const *)nm + 1, 15);
        if (lo >= (u64)ar->longnames.len) return 0;
        name->data = ar->longnames.data + lo;
        while (lo + (u64)len < (u64)ar->longnames.len && name->data[len] != '/'
               && name->data[len] != '\n') len++;
    } else {
        name->data = (char *)nm;
        while (len < 16 && nm[len] != '/' && nm[len] != ' ') len++;
    }
    name->len = len;
    return 1;
}

static b32 av_readarchive_(av_image *L, av_str data, av_str name)
{
    av_module *m = L->m;
    av_archive *ar = PUSH(m, L->ars, L->nars, L->cars);
    av_zero_(ar, (iz)sizeof(*ar));
    ar->data = data;
    ar->name = name;
    u8 const *p = (u8 const *)data.data;
    u64 n = (u64)data.len, off = 8;
    av_str symtab = {0, 0};
    b32 sym64 = 0;
    while (off + 60 <= n) {
        u64 size = av_ardec_(p + off + 48, 10);
        if (p[off + 58] != '`' || size > n - off - 60) {
            av_merr_(m, "%S: bad archive", name);
            return 0;
        }
        char const *nm = (char const *)p + off;
        if (nm[0] == '/' && nm[1] == ' ') symtab = (av_str){(char *)p + off + 60, (iz)size};
        else if (av_eq_((av_str){(char *)nm, 7}, S("/SYM64/"))) {
            symtab = (av_str){(char *)p + off + 60, (iz)size};
            sym64 = 1;
        }
        else if (nm[0] == '/' && nm[1] == '/') ar->longnames = (av_str){(char *)p + off + 60, (iz)size};
        off += 60 + size + (size & 1);
    }
    if (symtab.len >= 4) {
        i32 w = sym64 ? 8 : 4;
        u8 const *q = (u8 const *)symtab.data;
        u64 cnt = 0;
        for (i32 i = 0; i < w; i++) cnt = cnt << 8 | q[i];
        if (cnt > (u64)symtab.len / (u64)w) cnt = 0;
        ar->symname = NEW(m, (iz)cnt, av_str);
        ar->symoff = NEW(m, (iz)cnt, u64);
        u64 so = (u64)w * (cnt + 1);
        for (u64 k = 0; k < cnt && so < (u64)symtab.len; k++) {
            u64 mo = 0;
            for (i32 i = 0; i < w; i++) mo = mo << 8 | q[(u64)w * (k + 1) + (u64)i];
            av_str sn = {(char *)q + so, 0};
            while (so + (u64)sn.len < (u64)symtab.len && sn.data[sn.len]) sn.len++;
            so += (u64)sn.len + 1;
            ar->symname[ar->nsyms] = sn;
            ar->symoff[ar->nsyms++] = mo;
        }
        return 1;
    }
    // no index: read every member's symbols
    i32 cap = 0;
    for (off = 8; off + 60 <= n;) {
        av_str mn, body;
        if (!av_armember_(ar, off, &mn, &body)) break;
        u64 next = off + 60 + (u64)body.len + ((u64)body.len & 1);
        if (body.len >= 4 && body.data[0] == 0x7f) {
            av_obj o = {0};
            if (av_readobj_(m, body, &o, mn)) {
                for (i32 i = 1; i < o.nsyms; i++) {
                    av_osym *sy = &o.syms[i];
                    if (sy->bind == STB_LOCAL || sy->sec == SEC_UNDEF || !sy->name.len) continue;
                    GROW(m, ar->symname, ar->nsyms, cap, ar->nsyms + 1);
                    i32 c2 = cap - 1;
                    GROW(m, ar->symoff, ar->nsyms, c2, cap);
                    ar->symname[ar->nsyms] = sy->name;
                    ar->symoff[ar->nsyms++] = off;
                }
            }
        }
        off = next;
    }
    return 1;
}

// Load the archive members needed to define undefined symbols.
static void av_ardefs_(av_image *def, av_obj *o)
{
    for (i32 si = 1; si < o->nsyms; si++) {
        av_osym *s = &o->syms[si];
        if (s->bind == STB_LOCAL || !s->name.len || s->sec == SEC_UNDEF) continue;
        av_gsym_(def, s->name);
    }
}

static void av_pullarchives_(av_image *L)
{
    av_module *m = L->m;
    if (!L->nars) return;
    av_image def = {0}, idx = {0};
    def.m = idx.m = m;
    for (i32 oi = 0; oi < L->nobjs; oi++) av_ardefs_(&def, &L->objs[oi]);
    for (i32 ai = 0; ai < L->nars; ai++) {   // first archive defining a name wins
        av_archive *ar = &L->ars[ai];
        for (i32 k = 0; k < ar->nsyms; k++) {
            i32 before = idx.ng;
            i32 gi = av_gsym_(&idx, ar->symname[k]);
            if (gi >= before) {
                idx.g[gi].obj = ai;
                idx.g[gi].sym = k;
            }
        }
    }
    for (i32 oi = 0; oi < L->nobjs; oi++) {   // nobjs grows as members load
        for (i32 si = 1; si < L->objs[oi].nsyms; si++) {
            av_osym *s = &L->objs[oi].syms[si];
            if (s->bind != STB_GLOBAL || s->sec != SEC_UNDEF || !s->name.len) continue;
            if (av_findgsym_(&def, s->name) >= 0) continue;
            i32 gi = av_findgsym_(&idx, s->name);
            if (gi < 0) continue;
            av_archive *ar = &L->ars[idx.g[gi].obj];
            u64 mo = ar->symoff[idx.g[gi].sym];
            if (mo == (u64)-1) continue;
            for (i32 j = 0; j < ar->nsyms; j++) if (ar->symoff[j] == mo) ar->symoff[j] = (u64)-1;
            av_str mn, body;
            if (!av_armember_(ar, mo, &mn, &body)) continue;
            if (L->nobjs == L->cobjs) {
                av_obj *no = NEW(m, L->cobjs * 2, av_obj);
                av_cpy_(no, L->objs, (iz)L->nobjs * (iz)sizeof(av_obj));
                L->objs = no;
                L->cobjs *= 2;
            }
            av_obj *nobj = &L->objs[L->nobjs];
            if (!av_readobj_(m, body, nobj, mn)) continue;
            for (i32 x = 0; x < nobj->nsyms; x++) nobj->syms[x].glob = -1;
            L->nobjs++;
            av_ardefs_(&def, nobj);
        }
    }
}

static av_image *av_linkinit_(av_module *m, av_str const *objs, i32 nobjs, b32 jit,
                              b32 start, b32 dynstart)
{
    av_image *L = NEW(m, 1, av_image);
    L->m = m;
    L->jit = jit;
    L->a64 = m->target == AV_AARCH64;
    L->page = L->a64 ? 0x10000 : 0x1000;   // AArch64 kernels may have 64K pages
    if (jit && L->a64) {
        av_merr_(m, "the JIT runs x86-64 code only (the target is aarch64)");
        return 0;
    }
    if (jit && av_win_(m)) {
        av_merr_(m, "the JIT runs x86-64 Linux code only (the target is Windows)");
        return 0;
    }
    L->cobjs = nobjs + 2;
    L->objs = NEW(m, L->cobjs, av_obj);
    av_out out = {0};
    if (!av_compile_(&out, m, jit)) return 0;
    for (i32 i = 0; i < out.o.nsecs; i++) out.o.secs[i].out = -1;
    for (i32 i = 0; i < out.o.nsyms; i++) out.o.syms[i].glob = -1;
    out.o.name = S("<module>");
    L->objs[L->nobjs++] = out.o;
    for (i32 i = 0; i < nobjs; i++) {
        av_buf nm = {0};
        av_fmt_(m, &nm, "object %d", i + 1);
        av_str name = {(char *)nm.data, nm.len};
        if (objs[i].len >= 8 && av_eq_((av_str){objs[i].data, 8}, S("!<arch>\n"))) {
            if (!av_readarchive_(L, objs[i], name)) return 0;
            continue;
        }
        if (!av_readobj_(m, objs[i], &L->objs[L->nobjs], name)) return 0;
        L->nobjs++;
    }
    if (start) {
        av_startobj_(m, &L->objs[L->nobjs], dynstart);
        for (i32 i = 0; i < L->objs[L->nobjs].nsyms; i++) L->objs[L->nobjs].syms[i].glob = -1;
        L->nobjs++;
    }
    return L;
}

// Write the executable file.
static av_str av_writeexe_(av_image *L, u64 entry)
{
    av_module *m = L->m;
    av_lsec *ls = L->secs;
    u64 base = L->base;
    // end of file content: the end of the last non-bss section
    u64 fend = 64 + 56*10;
    for (i32 k = 0; k < LS_NALLOC; k++) {
        if (ls[k].type == SHT_NOBITS || !ls[k].b.len) continue;
        u64 e = ls[k].addr + (u64)ls[k].b.len;
        if (e > fend) fend = e;
    }
    if (fend > ((u64)1 << 40)) av_oom_(m);
    av_buf out = {0};
    av_putz_(m, &out, (iz)fend);
    for (i32 k = 0; k < LS_NALLOC; k++) {
        if (ls[k].type == SHT_NOBITS || !ls[k].b.len) continue;
        av_cpy_(out.data + ls[k].addr, ls[k].b.data, ls[k].b.len);
    }
    u64 wstart = av_align_(L->rxend, L->page);
    // program headers
    av_buf ph = {0};
    i32 nph = 0;
    #define PH(type, flags, off, vaddr, filesz, memsz, align) do { \
        av_putle_(m, &ph, (u64)(type), 4); av_putle_(m, &ph, (u64)(flags), 4); \
        av_putle_(m, &ph, (u64)(off), 8); av_putle_(m, &ph, base + (u64)(vaddr), 8); \
        av_putle_(m, &ph, base + (u64)(vaddr), 8); av_putle_(m, &ph, (u64)(filesz), 8); \
        av_putle_(m, &ph, (u64)(memsz), 8); av_putle_(m, &ph, (u64)(align), 8); \
        nph++; } while (0)
    if (L->dynamic && !L->shared) {
        PH(6, 4, 64, 64, 56*10, 56*10, 8);
        PH(3, 4, ls[LS_INTERP].addr, ls[LS_INTERP].addr, ls[LS_INTERP].b.len,
           ls[LS_INTERP].b.len, 1);
    }
    PH(1, 4, 0, 0, L->rend, L->rend, L->page);
    u64 xs = av_align_(L->rend, L->page);
    if (L->rxend > xs) PH(1, 5, xs, xs, L->rxend - xs, L->rxend - xs, L->page);
    u64 wend = L->size, wfile = fend > wstart ? fend - wstart : 0;
    u64 wmem = ls[LS_BSS].addr + (u64)ls[LS_BSS].size;
    if (wmem > wstart) PH(1, 6, wstart, wstart, wfile, wmem - wstart, L->page);
    if (L->dynamic) PH(2, 6, ls[LS_DYNAMIC].addr, ls[LS_DYNAMIC].addr, ls[LS_DYNAMIC].b.len,
                       ls[LS_DYNAMIC].b.len, 8);
    if (ls[LS_TDATA].b.len || ls[LS_TBSS].size) {
        PH(7, 4, ls[LS_TDATA].addr, ls[LS_TDATA].addr, ls[LS_TDATA].b.len,
           L->tlsend, L->tlsalign);
    }
    if (ls[LS_EHHDR].b.len) {
        PH(0x6474e550, 4, ls[LS_EHHDR].addr, ls[LS_EHHDR].addr, ls[LS_EHHDR].b.len,
           ls[LS_EHHDR].b.len, 4);
    }
    PH(0x6474e551, 6, 0, 0, 0, 0, 16);
    #undef PH
    (void)wend;
    av_cpy_(out.data + 64, ph.data, ph.len);

    // non-allocated sections, symbols, section headers
    av_buf shstr = {0}, sh = {0}, strtab = {0}, symtab = {0};
    av_put1_(m, &shstr, 0);
    av_put1_(m, &strtab, 0);
    av_putz_(m, &sh, 64);
    av_shidx_(L);
    i32 nsh = 1;
    for (i32 k = 0; k < L->nsecs; k++) {
        av_lsec *s = &ls[k];
        b32 nobits = s->type == SHT_NOBITS;
        if (!s->shidx) continue;
        u64 off, addr = 0;
        if (k < LS_NALLOC) {
            off = s->addr;
            addr = base + s->addr;
        } else {
            while (out.len % 8) av_put1_(m, &out, 0);
            off = (u64)out.len;
            av_put_(m, &out, s->b.data, s->b.len);
        }
        u32 link = 0, info = 0;
        u64 ent = 0;
        if (k == LS_DYNSYM) { link = (u32)ls[LS_DYNSTR].shidx; info = 1; ent = 24; }
        if (k == LS_HASH) link = (u32)ls[LS_DYNSYM].shidx;
        if (k == LS_RELADYN) { link = (u32)ls[LS_DYNSYM].shidx; ent = 24; }
        if (k == LS_DYNAMIC) { link = (u32)ls[LS_DYNSTR].shidx; ent = 16; }
        if (k == LS_VERSYM) { link = (u32)ls[LS_DYNSYM].shidx; ent = 2; }
        if (k == LS_VERNEED) { link = (u32)ls[LS_DYNSTR].shidx; info = (u32)L->nverneed; }
        nsh++;
        av_shdr_(m, &sh, av_strtab_(m, &shstr, s->name), s->type, s->flags, addr, off,
                 nobits ? (u64)s->size : (u64)s->b.len, link, info, (u64)s->align, ent);
    }
    // symbol table: locals of every object, then globals
    av_putz_(m, &symtab, 24);
    i32 nsym = 1;
    for (i32 pass = 0; pass < 2; pass++) {
        for (i32 oi = 0; oi < L->nobjs; oi++) {
            av_obj *o = &L->objs[oi];
            for (i32 si = 1; si < o->nsyms; si++) {
                av_osym *s = &o->syms[si];
                if (s->type == STT_SECTION || s->type == STT_FILE || !s->name.len) continue;
                b32 local = s->bind == STB_LOCAL;
                if (local != (pass == 0)) continue;
                if (!local) {
                    av_gsym *g = &L->g[s->glob];
                    if (g->obj != oi || g->sym != si) continue;
                } else if (s->sec <= 0 || av_secdropped_(o, s->sec)) {
                    continue;
                }
                u16 shndx = SHN_ABS;
                if (s->sec > 0 && !av_secdropped_(o, s->sec)) {
                    shndx = (u16)ls[o->secs[s->sec].out].shidx;
                }
                u64 v = s->type == STT_TLS ? av_symaddr2_(L, oi, si) - L->tlsaddr
                      : s->sec == SEC_ABS ? (u64)s->value : base + av_symaddr2_(L, oi, si);
                av_putle_(m, &symtab, av_strtab_(m, &strtab, s->name), 4);
                av_put1_(m, &symtab, (s->bind << 4) | s->type);
                av_put1_(m, &symtab, s->vis);
                av_putle_(m, &symtab, shndx, 2);
                av_putle_(m, &symtab, v, 8);
                av_putle_(m, &symtab, (u64)s->size, 8);
                nsym++;
            }
        }
        for (i32 i = 0; pass == 0 && i < L->nplt; i++) {
            av_buf nm = {0};
            av_fmt_(m, &nm, "%S@plt", L->g[L->plt[i]].name);
            av_putle_(m, &symtab, av_strtab_(m, &strtab, (av_str){(char *)nm.data, nm.len}), 4);
            av_put1_(m, &symtab, STT_FUNC);
            av_put1_(m, &symtab, 0);
            av_putle_(m, &symtab, (u64)ls[LS_PLT].shidx, 2);
            av_putle_(m, &symtab, base + ls[LS_PLT].addr + 8*(u64)i, 8);
            av_putle_(m, &symtab, 8, 8);
            nsym++;
        }
        if (pass == 0) {
            u64 firstglobal = (u64)nsym;
            ls[0].size = (i64)firstglobal;   // stash
        }
    }
    u64 firstglobal = (u64)ls[0].size;
    ls[0].size = 0;
    while (out.len % 8) av_put1_(m, &out, 0);
    av_shdr_(m, &sh, av_strtab_(m, &shstr, S(".symtab")), SHT_SYMTAB, 0, 0, (u64)out.len,
             (u64)symtab.len, (u32)nsh + 1, (u32)firstglobal, 8, 24);
    av_put_(m, &out, symtab.data, symtab.len);
    av_shdr_(m, &sh, av_strtab_(m, &shstr, S(".strtab")), SHT_STRTAB, 0, 0, (u64)out.len,
             (u64)strtab.len, 0, 0, 1, 0);
    av_put_(m, &out, strtab.data, strtab.len);
    u32 shname = av_strtab_(m, &shstr, S(".shstrtab"));
    av_shdr_(m, &sh, shname, SHT_STRTAB, 0, 0, (u64)out.len, (u64)shstr.len, 0, 0, 1, 0);
    av_put_(m, &out, shstr.data, shstr.len);
    nsh += 3;
    while (out.len % 8) av_put1_(m, &out, 0);
    iz shoff = out.len;
    av_put_(m, &out, sh.data, sh.len);
    av_buf hdr = {0};
    av_ehdr_(m, &hdr, L->shared ? 3 : 2, entry, 64, (u16)nph, (u64)shoff, (u16)nsh, (u16)(nsh - 1));
    av_cpy_(out.data, hdr.data, 64);
    av_str r = {(char *)out.data, out.len};
    return r;
}

// The encoded pointer at p (in an .eh_frame at address base + off)
static u64 av_ehptr_(u8 const *p, u8 enc, u64 at, i32 *size)
{
    u64 v = 0;
    switch (enc & 15) {
    case 0: case 4: case 12: v = av_rd_(p, 8); *size = 8; break;   // absptr, udata8, sdata8
    case 2: v = av_rd_(p, 2); *size = 2; break;
    case 10: v = (u64)(i64)(i16)av_rd_(p, 2); *size = 2; break;
    case 3: v = av_rd_(p, 4); *size = 4; break;
    case 11: v = (u64)(i64)(i32)av_rd_(p, 4); *size = 4; break;
    default: *size = 0; return 0;
    }
    if ((enc & 0x70) == 0x10) v += at;   // pcrel
    return v;
}

static iz av_skipleb_(u8 const *c, iz k)
{
    while (c[k] & 0x80) k++;
    return k + 1;
}

// Fill .eh_frame_hdr from the relocated .eh_frame.
static void av_ehhdr_(av_image *L, u64 base)
{
    av_lsec *ls = L->secs;
    av_buf *eh = &ls[LS_EHFRAME].b, *h = &ls[LS_EHHDR].b;
    if (!h->len) return;
    u64 ehaddr = base + ls[LS_EHFRAME].addr, haddr = base + ls[LS_EHHDR].addr;
    u8 *t = h->data;
    i32 n = 0, cap = (i32)((h->len - 12) / 8);
    u8 *tab = t + 12;
    for (iz at = 0; at + 8 <= eh->len;) {
        u32 len = (u32)av_rd_(eh->data + at, 4);
        if (!len || len == 0xffffffffu) break;
        u32 id = (u32)av_rd_(eh->data + at + 4, 4);
        if (id && n < cap) {
            // the CIE's pointer encoding ('R' in its augmentation)
            iz cie = at + 4 - (iz)id;
            u8 enc = 0;
            if (cie >= 0 && cie + 9 < eh->len) {
                u8 const *c = eh->data + cie + 8;   // version, then augmentation
                char const *aug = (char const *)c + 1;
                iz k = 1;
                while (c[k]) k++;
                k++;
                k = av_skipleb_(c, k);        // code alignment
                k = av_skipleb_(c, k);        // data alignment
                k = c[0] == 1 ? k + 1 : av_skipleb_(c, k);   // return register
                if (aug[0] == 'z') {
                    k = av_skipleb_(c, k);    // augmentation length
                    for (i32 q = 1; aug[q]; q++) {
                        if (aug[q] == 'R') { enc = c[k++]; break; }
                        if (aug[q] == 'L') k++;
                        else if (aug[q] == 'P') {
                            u8 pe = c[k++];
                            i32 psz;
                            av_ehptr_(c + k, pe, 0, &psz);
                            k += psz;
                        }
                    }
                }
            }
            i32 sz;
            u64 pc = av_ehptr_(eh->data + at + 8, enc, ehaddr + (u64)at + 8, &sz);
            av_wr_(tab + 8*n, pc - haddr, 4);
            av_wr_(tab + 8*n + 4, ehaddr + (u64)at - haddr, 4);
            n++;
        }
        at += 4 + (iz)len;
    }
    // sort by pc (insertion sort on the pairs)
    for (i32 i = 1; i < n; i++) {
        u8 e[8];
        av_cpy_(e, tab + 8*i, 8);
        i32 pc = (i32)av_rd_(e, 4), j = i;
        while (j > 0 && (i32)av_rd_(tab + 8*(j - 1), 4) > pc) {
            av_cpy_(tab + 8*j, tab + 8*(j - 1), 8);
            j--;
        }
        av_cpy_(tab + 8*j, e, 8);
    }
    t[0] = 1;       // version
    t[1] = 0x1b;    // eh_frame_ptr: pcrel sdata4
    t[2] = 0x03;    // fde_count: udata4
    t[3] = 0x3b;    // table: datarel sdata4
    av_wr_(t + 4, ehaddr - (haddr + 4), 4);
    av_wr_(t + 8, (u64)n, 4);
    h->len = 12 + 8*(iz)n;
}


// A shared library's dynamic symbols (ELF bytes), for reading.
typedef struct {
    u8 const *p;
    u64       n;
    u8 const *sym;              // .dynsym
    u64       nsym;
    av_str    str;              // .dynstr
    u8 const *versym, *verdef;  // .gnu.version, .gnu.version_d
    u64       verdefend;
} av_dynlib;

static b32 av_dynlib_(av_str lib, av_dynlib *d)
{
    av_zero_(d, (iz)sizeof(*d));
    u8 const *p = (u8 const *)lib.data;
    u64 n = (u64)lib.len;
    if (n < 64 || p[0] != 0x7f || p[1] != 'E' || p[4] != 2) return 0;
    u64 shoff = av_rd_(p + 40, 8), shnum = av_rd_(p + 60, 2);
    if (shoff > n || shnum > (n - shoff) / 64) return 0;
    d->p = p;
    d->n = n;
    for (u64 i = 0; i < shnum; i++) {
        u8 const *h = p + shoff + 64*i;
        if (av_rd_(h + 4, 4) != SHT_DYNSYM) continue;
        u64 off = av_rd_(h + 24, 8), size = av_rd_(h + 32, 8), link = av_rd_(h + 40, 4);
        if (link >= shnum || off > n || size > n - off) return 0;
        u8 const *sh = p + shoff + 64*link;
        u64 soff = av_rd_(sh + 24, 8), ssize = av_rd_(sh + 32, 8);
        if (soff > n || ssize > n - soff) return 0;
        d->sym = p + off;
        d->nsym = size / 24;
        d->str = (av_str){(char *)p + soff, (iz)ssize};
        for (u64 j = 0; j < shnum; j++) {
            u8 const *vh = p + shoff + 64*j;
            u64 t = av_rd_(vh + 4, 4), vo = av_rd_(vh + 24, 8), vs = av_rd_(vh + 32, 8);
            if (vo > n || vs > n - vo) continue;
            if (t == 0x6fffffff && vs >= 2*d->nsym) d->versym = p + vo;
            if (t == 0x6ffffffd) { d->verdef = p + vo; d->verdefend = vo + vs; }
        }
        return 1;
    }
    return 0;
}

// The default version of dynamic symbol k (GLIBC_2.33, say), or none.
static av_str av_dynver_(av_dynlib *d, u64 k)
{
    av_str none = {0, 0};
    if (!d->versym || !d->verdef) return none;
    u64 vi = av_rd_(d->versym + 2*k, 2);
    if (vi & 0x8000 || (vi & 0x7fff) < 2) return none;   // hidden, or unversioned
    for (u8 const *v = d->verdef; (u64)(v - d->p) + 20 <= d->verdefend;) {
        if (av_rd_(v + 4, 2) == vi) {   // vd_ndx: the first aux names it
            u8 const *aux = v + av_rd_(v + 12, 4);
            if ((u64)(aux - d->p) + 8 <= d->n) return av_cstrat_(d->str, av_rd_(aux, 4));
            return none;
        }
        u64 next = av_rd_(v + 16, 4);
        if (!next) break;
        v += next;
    }
    return none;
}

// Mark the imports a shared library (ELF bytes) defines: the first
// library defining a name gives its type, size and version.
static void av_libsyms_(av_image *L, av_str lib, i32 libi)
{
    av_dynlib d;
    if (!av_dynlib_(lib, &d)) return;
    for (u64 k = 1; k < d.nsym; k++) {
        u8 const *e = d.sym + 24*k;
        if (!av_rd_(e + 6, 2)) continue;   // undefined here
        i32 gi = av_findgsym_(L, av_cstrat_(d.str, av_rd_(e, 4)));
        if (gi < 0) continue;
        av_gsym *g = &L->g[gi];
        // an old version (hidden) counts only until the default one is seen
        b32 old = d.versym && (av_rd_(d.versym + 2*k, 2) & 0x8000);
        if (g->found && (old || g->lib != libi || g->ver.len || libi < 0)) continue;
        g->found = 1;
        g->lib = libi;
        g->libtype = e[4] & 15;
        g->libvalue = av_rd_(e + 8, 8);
        g->libsize = (i64)av_rd_(e + 16, 8);
        if (libi < 0) continue;
        g->ver = av_dynver_(&d, k);
        g->verlib = libi;
    }
}

// Other names of the data copied from library libi (environ and
// __environ, say) are defined at the copy too, so that the library's own
// references reach it; aliases share one copy.
static void av_libaliases_(av_image *L, av_str lib, i32 libi)
{
    av_dynlib d;
    if (!av_dynlib_(lib, &d)) return;
    i32 ng = L->ng;
    for (i32 gi = 0; gi < ng; gi++) {
        if (L->g[gi].copy != 1 || L->g[gi].lib != libi) continue;
        u64 v = L->g[gi].libvalue;
        for (u64 k = 1; k < d.nsym; k++) {
            u8 const *e = d.sym + 24*k;
            if (!av_rd_(e + 6, 2) || av_rd_(e + 8, 8) != v || (e[4] & 15) == STT_TLS) continue;
            av_str nm = av_cstrat_(d.str, av_rd_(e, 4));
            i32 ai = av_gsym_(L, nm);
            av_gsym *a = &L->g[ai];
            if (ai == gi || a->obj >= 0 || a->synth) continue;
            if (!a->found) {
                a->found = 1;
                a->lib = libi;
                a->libtype = e[4] & 15;
                a->libvalue = v;
                a->libsize = (i64)av_rd_(e + 16, 8);
                a->ver = av_dynver_(&d, k);
                a->verlib = libi;
            }
            a->import = 1;
            a->strong |= L->g[gi].strong;
            a->copy = 3;      // an alias: no space or relocation of its own
            a->copyof = gi;
        }
    }
}

// ----------------------------------------------------------------------
// PE linker (Win64)
// ----------------------------------------------------------------------
//
// av_link for AV_X86_64_WIN: COFF objects and archives in, a PE32+
// executable (or DLL) out. Input sections go to .text, .rdata, .data,
// .pdata, .tls and .bss by kind, sorted by name within each (so .text$a
// comes before .text$b, as with other PE linkers); a COMDAT section is
// kept once. Functions and data of DLLs come from import libraries (both
// mingw's dlltool members and the short import format), from DLL files
// given as objects (their export tables), or, still undefined, from the
// first of libs: the linker builds the import directory, a jmp thunk for
// each function, and base relocations for every absolute address.

enum { WS_TEXT, WS_RDATA, WS_DATA, WS_PDATA, WS_TLS, WS_IDATA, WS_EDATA, WS_BSS, WS_RELOC, WS_N };

typedef struct {
    i32    obj;        // the import object
    i32    dll;        // index in dlls
    u64    thunk, iat; // addresses (RVAs)
} av_wimp;

typedef struct {
    av_image *L;
    av_wimp  *imps;  i32 nimps, cimps;
    av_str   *dlls;  i32 ndlls, cdlls;
    i32      *ord;   i32 nord;        // input sections in layout order: obj << 20 | sec (pairs)
    u64       rva[WS_N], size[WS_N];
    av_buf    b[WS_N];
    i32       hdr[WS_N];              // 1 + section header number, 0 if empty
    u64      *brel;  i32 nbrel, cbrel;   // where base relocations go
    u64       thunks, tlsdir, tlsindex, ctors[2], dtors[2];
    b32       dll;
    av_str    dllname;
} av_wl;

// Which output section an input section goes to (-1: dropped) and the
// name it sorts by
static i32 av_wsecclass_(av_osec *s, av_str *key)
{
    *key = s->name;
    if (!(s->flags & SHF_ALLOC)) return -1;
    if (s->flags & SHF_TLS) {   // as GNU ld: .tls$AAA, .tls (mingw's _tls_start), .tls$*, .tls$ZZZ
        if (av_eq_(s->name, S(".tls$AAA"))) *key = S(".tls!");
        else if (av_eq_(s->name, S(".tls"))) *key = S(".tls#");
        else if (av_eq_(s->name, S(".tls$ZZZ"))) *key = S(".tls~");
        else if (s->name.len < 5 || !av_eq_((av_str){s->name.data, 5}, S(".tls$"))) *key = S(".tls$");
        return WS_TLS;
    }
    if (av_eq_(s->name, S(".pdata"))) return WS_PDATA;
    if (s->flags & SHF_EXECINSTR) return WS_TEXT;
    if (s->type == SHT_NOBITS) return WS_BSS;
    if (s->name.len >= 6 && av_eq_((av_str){s->name.data, 6}, S(".idata"))) return WS_IDATA;
    if (s->flags & SHF_WRITE) return WS_DATA;
    if (s->name.len >= 6 && (av_eq_((av_str){s->name.data, 6}, S(".ctors"))
                             || av_eq_((av_str){s->name.data, 6}, S(".dtors")))) return WS_DATA;
    return WS_RDATA;
}

static i32 av_wcmpkey_(av_wl *W, i32 a, i32 b)
{
    av_image *L = W->L;
    av_str ka, kb;
    av_wsecclass_(&L->objs[a >> 20].secs[a & 0xfffff], &ka);
    av_wsecclass_(&L->objs[b >> 20].secs[b & 0xfffff], &kb);
    i32 c = av_cmpstr_(ka, kb);
    return c ? c : a < b ? -1 : a > b;
}

// The DLL that a dlltool import library's head symbol stands for: the
// head member's import descriptor names the tail's .idata$7 string
static av_str av_wheaddll_(av_image *L, av_str head)
{
    av_module *m = L->m;
    for (i32 step = 0; step < 2; step++) {
        av_obj o = {0};
        b32 found = 0;
        for (i32 ai = 0; ai < L->nars && !found; ai++) {
            av_archive *ar = &L->ars[ai];
            for (i32 k = 0; k < ar->nsyms && !found; k++) {
                if (!av_eq_(ar->symname[k], head)) continue;
                av_str mn, body;
                found = av_armember_(ar, ar->symoff[k], &mn, &body) && av_readcoff_(m, body, &o, mn);
            }
        }
        if (!found) break;
        for (i32 s = 1; s < o.nsecs; s++) {
            av_osec *os = &o.secs[s];
            if (step == 0 && av_eq_(os->name, S(".idata$2"))) {
                for (i32 r = 0; r < os->nrels; r++) if (os->rels[r].off == 12) head = o.syms[os->rels[r].sym].name;
            } else if (step == 1 && av_eq_(os->name, S(".idata$7"))) {
                return av_cstrat_((av_str){(char *)os->b.data, os->b.len}, 0);
            }
        }
    }
    return (av_str){0, 0};
}

// An import object for a symbol that nothing defines (from libs[0])
static void av_wimpobj_(av_image *L, av_str sym, av_str dll)
{
    av_module *m = L->m;
    if (L->nobjs == L->cobjs) {
        av_obj *no = NEW(m, L->cobjs * 2, av_obj);
        av_cpy_(no, L->objs, (iz)L->nobjs * (iz)sizeof(av_obj));
        L->objs = no;
        L->cobjs *= 2;
    }
    av_obj *o = &L->objs[L->nobjs++];
    av_zero_(o, (iz)sizeof(*o));
    o->name = dll;
    o->imp = 1;
    b32 data = sym.len > 6 && av_eq_((av_str){sym.data, 6}, S("__imp_"));
    if (data) sym = (av_str){sym.data + 6, sym.len - 6};
    o->impname = sym;
    o->impdll = dll;
    av_addsec_(m, o, "", SHT_NULL, 0, 0);
    av_addsym_(m, o, S(""), 0, 0, 0, 0, 0);
    av_addsym_(m, o, av_concat_(m, S("__imp_"), sym), STB_GLOBAL, STT_OBJECT, SEC_ABS, 0, 0);
    av_addsym_(m, o, sym, STB_GLOBAL, STT_FUNC, SEC_ABS, 0, 0);
    for (i32 i = 0; i < o->nsyms; i++) o->syms[i].glob = -1;
}

// A DLL given as an input: an import object for each name it exports
static b32 av_wdllimports_(av_image *L, av_str in, av_str name)
{
    av_module *m = L->m;
    u8 const *p = (u8 const *)in.data;
    u64 n = (u64)in.len, pe = n >= 64 ? av_rd_(p + 60, 4) : n;
    if (pe > n || n - pe < 24 + 112 + 8 || av_rd_(p + pe, 4) != 0x4550 || av_rd_(p + pe + 24, 2) != 0x20b) {
        av_merr_(m, "%S: not a PE32+ DLL", name);
        return 0;
    }
    u64 nsec = av_rd_(p + pe + 6, 2), opt = pe + 24, sh = opt + av_rd_(p + pe + 20, 2);
    u64 erva = av_rd_(p + opt + 112, 4);
    #define RVA2OFF(R, OUT) do { OUT = n; for (u64 k_ = 0; k_ < nsec && sh + 40*k_ + 40 <= n; k_++) { \
        u8 const *h_ = p + sh + 40*k_; u64 va_ = av_rd_(h_ + 12, 4), vs_ = av_rd_(h_ + 16, 4); \
        if ((R) >= va_ && (R) < va_ + vs_) OUT = (R) - va_ + av_rd_(h_ + 20, 4); } } while (0)
    u64 ed;
    RVA2OFF(erva, ed);
    if (!erva || ed > n || n - ed < 40) {
        av_merr_(m, "%S: a DLL without exports", name);
        return 0;
    }
    u64 nameoff, nnames = av_rd_(p + ed + 24, 4), namesrva = av_rd_(p + ed + 32, 4), namesoff;
    RVA2OFF(av_rd_(p + ed + 12, 4), nameoff);
    RVA2OFF(namesrva, namesoff);
    if (nameoff >= n || namesoff > n || nnames > (n - namesoff) / 4) return 0;
    av_str dll = av_cstrat_(in, nameoff);
    for (u64 k = 0; k < nnames; k++) {
        u64 so;
        RVA2OFF(av_rd_(p + namesoff + 4*k, 4), so);
        if (so >= n) continue;
        i32 before = L->nobjs;
        av_wimpobj_(L, av_cstrat_(in, so), dll);
        L->objs[before].imphint = (i32)k;
    }
    #undef RVA2OFF
    return 1;
}

// The built-in entry: arguments from the C library (__getmainargs), main,
// the destructors (.dtors and .fini_array, when main returns), exit; and
// __main, which runs the constructors (.ctors and .init_array, last first
// as gcc's do), once.
// X of __start_X or __stop_X, else empty
static av_str av_wstartstop_(av_str n)
{
    if (n.len > 8 && av_eq_((av_str){n.data, 8}, S("__start_"))) return (av_str){n.data + 8, n.len - 8};
    if (n.len > 7 && av_eq_((av_str){n.data, 7}, S("__stop_"))) return (av_str){n.data + 7, n.len - 7};
    return (av_str){0, 0};
}

static b32 av_wstartobj_(av_image *L, av_obj *o)
{
    av_module *m = L->m, *sm = av_new(m->arena);
    if (!sm) return 0;
    av_target(sm, AV_X86_64_WIN);
    av_dzero(av_global(sm, S("__anvil_once"), AV_STATIC), 4);
    // destructors, first to last
    av_fn *f = av_func(sm, S("__anvil_dtors"), AV_I32);
    av_symflags(sm, S("__anvil_dtors"), AV_STATIC);
    av_val p = av_var(f, AV_PTR);
    av_set(f, p, av_sym(f, S("__anvil_dtors_start")));
    av_loop(f);
        av_breakif(f, av_uge(f, p, av_sym(f, S("__anvil_dtors_end"))));
        av_val fp = av_load(f, AV_PTR, p);
        av_if(f, av_ult(f, av_sub(f, fp, av_int(f, AV_I64, 1)), av_int(f, AV_I64, -2)));
            av_call(f, fp, AV_VOID, 0, 0);
        av_end(f);
        av_set(f, p, av_add(f, p, av_int(f, AV_I64, 8)));
    av_end(f);
    av_ret(f, av_int(f, AV_I32, 0));
    // __main: constructors, last to first
    f = av_func(sm, S("__main"), AV_VOID);
    av_symflags(sm, S("__main"), AV_WEAK);
    av_val once = av_sym(f, S("__anvil_once"));
    av_if(f, av_load(f, AV_I32, once));
        av_ret(f, AV_NONE);
    av_end(f);
    av_store(f, once, av_int(f, AV_I32, 1));
    p = av_var(f, AV_PTR);
    av_set(f, p, av_sym(f, S("__anvil_ctors_end")));
    av_loop(f);
        av_breakif(f, av_ule(f, p, av_sym(f, S("__anvil_ctors_start"))));
        av_set(f, p, av_sub(f, p, av_int(f, AV_I64, 8)));
        av_val cp = av_load(f, AV_PTR, p);
        av_if(f, av_ult(f, av_sub(f, cp, av_int(f, AV_I64, 1)), av_int(f, AV_I64, -2)));
            av_call(f, cp, AV_VOID, 0, 0);
        av_end(f);
    av_end(f);
    av_ret(f, AV_NONE);
    // the entry
    f = av_func(sm, S("__anvil_start"), AV_VOID);
    av_val argc = av_local(f, AV_I32), argv = av_local(f, AV_PTR), env = av_local(f, AV_PTR);
    av_val si = av_local(f, AV_I32);
    av_inlineasm(f, S("fninit"), 0, 0, 0, 0, S(""));   // x87 at 64-bit precision, as mingw's start leaves it
    av_store(f, si, av_int(f, AV_I32, 0));
    av_call(f, av_sym(f, S("__getmainargs")), AV_I32,
            AV_ARGS(argc, argv, env, av_int(f, AV_I32, 0), si));
    av_call(f, av_sym(f, S("__main")), AV_VOID, 0, 0);
    av_val r = av_call(f, av_sym(f, S("main")), AV_I32,
                       AV_ARGS(av_load(f, AV_I32, argc), av_load(f, AV_PTR, argv), av_load(f, AV_PTR, env)));
    av_call(f, av_sym(f, S("__anvil_dtors")), AV_I32, 0, 0);
    av_call(f, av_sym(f, S("exit")), AV_VOID, AV_ARGS(r));
    av_unreachable(f);
    av_str obj = av_object(m->arena, sm);
    if (!obj.data) {
        av_merr_(m, "the built-in entry does not compile: %S", sm->errors ? sm->errors->msg : S("?"));
        return 0;
    }
    return av_readcoff_(m, obj, o, S("<start>"));
}

static void av_wbrel_(av_wl *W, u64 rva)
{
    *PUSH(W->L->m, W->brel, W->nbrel, W->cbrel) = rva;
}

// The address (RVA) of symbol si of object oi; *abs when it is absolute
// (no base relocation)
static u64 av_wsym_(av_wl *W, i32 oi, i32 si, b32 *abs)
{
    av_image *L = W->L;
    av_osym *s = &L->objs[oi].syms[si];
    *abs = 0;
    if (s->bind != STB_LOCAL && s->glob >= 0) {
        av_gsym *g = &L->g[s->glob];
        if (g->obj >= 0 && L->objs[g->obj].syms[g->sym].sec == SEC_ABS && !L->objs[g->obj].imp) {
            *abs = 1;
            return (u64)L->objs[g->obj].syms[g->sym].value;
        }
        if (g->obj >= 0 || g->synth) return g->addr;
        *abs = 1;   // an undefined weak: 0
        return 0;
    }
    if (s->sec == SEC_ABS) {
        *abs = 1;
        return (u64)s->value;
    }
    return av_defaddr_(L, oi, si);
}

static av_str av_wlink_(av_module *m, av_linkopts const *opt)
{
    av_str none = {0, 0};
    av_linkopts dflt = {0};
    if (!opt) opt = &dflt;
    av_wl wl = {0}, *W = &wl;
    av_image *L = NEW(m, 1, av_image);
    W->L = L;
    W->dll = opt->shared != 0;
    L->m = m;
    L->base = W->dll ? 0x180000000ull : 0x140000000ull;
    L->cobjs = opt->nobjs + 8;
    L->objs = NEW(m, L->cobjs, av_obj);
    av_out out = {0};
    if (!av_compile_(&out, m, 0)) return none;
    av_wrefptrs_(m, &out.o);
    av_wctors_(m, &out.o);
    out.o.name = S("<module>");
    L->objs[L->nobjs++] = out.o;
    for (i32 i = 0; i < opt->nobjs; i++) {
        av_buf nm = {0};
        av_fmt_(m, &nm, "object %d", i + 1);
        av_str name = {(char *)nm.data, nm.len};
        av_str in = opt->objs[i];
        if (in.len >= 8 && av_eq_((av_str){in.data, 8}, S("!<arch>\n"))) {
            if (!av_readarchive_(L, in, name)) return none;
            continue;
        }
        if (in.len >= 2 && in.data[0] == 'M' && in.data[1] == 'Z') {
            if (!av_wdllimports_(L, in, name)) return none;
            continue;
        }
        if (L->nobjs == L->cobjs) break;
        if (!av_readcoff_(m, in, &L->objs[L->nobjs], name)) return none;
        L->nobjs++;
    }
    for (i32 i = 0; i < opt->nlibs && opt->libbytes; i++) {   // import libraries or DLLs for libs
        av_str in = opt->libbytes[i];
        if (in.len >= 2 && in.data[0] == 'M' && in.data[1] == 'Z') {
            if (!av_wdllimports_(L, in, opt->libs[i])) return none;
        } else if (in.len >= 8 && av_eq_((av_str){in.data, 8}, S("!<arch>\n"))) {
            if (!av_readarchive_(L, in, opt->libs[i])) return none;
        }
    }
    b32 start = !opt->entry.len && !W->dll;
    if (start) {
        if (L->nobjs == L->cobjs) {
            av_obj *no = NEW(m, L->cobjs * 2, av_obj);
            av_cpy_(no, L->objs, (iz)L->nobjs * (iz)sizeof(av_obj));
            L->objs = no;
            L->cobjs *= 2;
        }
        if (!av_wstartobj_(L, &L->objs[L->nobjs])) return none;
        L->nobjs++;
    }
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        for (i32 si = 0; si < L->objs[oi].nsyms; si++) L->objs[oi].syms[si].glob = -1;
    }
    av_pullarchives_(L);
    if (m->errors) return none;
    // COMDAT: the first section of each key stays; its symbols' twins go
    {
        av_image keys = {0};
        keys.m = m;
        for (i32 oi = 0; oi < L->nobjs; oi++) {
            av_obj *o = &L->objs[oi];
            for (i32 s = 1; s < o->nsecs; s++) o->secs[s].out = 0;
            for (i32 s = 1; s < o->nsecs; s++) {
                av_osec *os = &o->secs[s];
                if (!os->comdat || os->comdat == 5 || !os->comkey) continue;
                i32 before = keys.ng;
                i32 k = av_gsym_(&keys, o->syms[os->comkey].name);
                if (k < before) os->out = -1;
            }
            for (i32 s = 1; s < o->nsecs; s++) {   // associative ones follow theirs
                av_osec *os = &o->secs[s];
                if (os->comdat == 5 && os->assoc > 0 && os->assoc < o->nsecs && o->secs[os->assoc].out < 0) os->out = -1;
            }
            for (i32 si = 1; si < o->nsyms; si++) {
                av_osym *y = &o->syms[si];
                if (y->sec > 0 && o->secs[y->sec].out < 0) {
                    if (y->bind == STB_LOCAL) y->sec = SEC_ABS;
                    else y->sec = SEC_UNDEF;
                }
            }
        }
    }
    // global symbols
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        av_obj *o = &L->objs[oi];
        for (i32 si = 1; si < o->nsyms; si++) {
            av_osym *s = &o->syms[si];
            if (s->bind == STB_LOCAL || !s->name.len || s->type == STT_SECTION) continue;
            i32 gi = av_gsym_(L, s->name);
            s->glob = gi;
            av_gsym *g = &L->g[gi];
            if (s->bind == STB_GLOBAL) g->strong = 1;
            if (s->sec == SEC_UNDEF) continue;
            if (g->obj < 0) {
                g->obj = oi;
                g->sym = si;
                continue;
            }
            av_osym *d = &L->objs[g->obj].syms[g->sym];
            if (s->sec == SEC_COMMON) {
                if (d->sec == SEC_COMMON && s->size > d->size) { g->obj = oi; g->sym = si; }
            } else if (d->sec == SEC_COMMON || (d->bind == STB_WEAK && s->bind == STB_GLOBAL)) {
                g->obj = oi;
                g->sym = si;
            } else if (s->bind == STB_GLOBAL && d->bind == STB_GLOBAL && !o->imp && !L->objs[g->obj].imp) {
                av_lerr_(L, "multiple definition of %S (%S and %S)", s->name, L->objs[g->obj].name, o->name);
            }
        }
    }
    // linker-defined symbols; then what is left undefined: a weak
    // external's default, an import from libs[0], or an error
    static char const *const synth[] = {"__ImageBase", "__image_base__", "_tls_index", "_tls_used",
        "__anvil_ctors_start", "__anvil_ctors_end", "__anvil_dtors_start", "__anvil_dtors_end",
        "__RUNTIME_PSEUDO_RELOC_LIST__", "__RUNTIME_PSEUDO_RELOC_LIST_END__"};
    for (i32 k = 0; k < countof(synth); k++) {
        i32 gi = av_findgsym_(L, av_cstr_(synth[k]));
        if (gi >= 0 && L->g[gi].obj < 0) L->g[gi].synth = 1;
    }
    for (i32 gi = 0; gi < L->ng; gi++) {   // __start_X and __stop_X for a section named X
        av_gsym *g = &L->g[gi];
        av_str x = av_wstartstop_(g->name);
        for (i32 oi = 0; oi < L->nobjs && x.len && g->obj < 0 && !g->synth; oi++) {
            for (i32 s = 1; s < L->objs[oi].nsecs; s++) {
                if (L->objs[oi].secs[s].out >= 0 && av_eq_(L->objs[oi].secs[s].name, x)) g->synth = 1;
            }
        }
    }
    i32 ng0 = L->ng;
    for (i32 gi = 0; gi < ng0; gi++) {
        av_gsym *g = &L->g[gi];
        if (g->obj >= 0 || g->synth) continue;
        b32 aliased = 0;   // a weak external with a default
        for (i32 oi = 0; oi < L->nobjs && !aliased; oi++) {
            av_obj *o = &L->objs[oi];
            for (i32 si = 1; si < o->nsyms && !aliased; si++) {
                av_osym *s = &o->syms[si];
                if (s->glob != gi || !s->alias) continue;
                av_osym *t = &o->syms[s->alias - 1];
                if (t->glob >= 0 && t->glob != gi) {
                    g->obj = L->g[t->glob].obj;
                    g->sym = L->g[t->glob].sym;
                    aliased = g->obj >= 0;
                } else if (t->sec != SEC_UNDEF) {
                    g->obj = oi;
                    g->sym = s->alias - 1;
                    aliased = 1;
                }
            }
        }
        if (aliased || !g->strong) continue;
        if (opt->nlibs > 0 && !opt->libbytes) {
            i32 oi = L->nobjs;
            av_wimpobj_(L, g->name, opt->libs[0]);
            av_obj *o = &L->objs[oi];
            for (i32 si = 1; si < o->nsyms; si++) {
                i32 gj = av_gsym_(L, o->syms[si].name);
                g = &L->g[gi];
                o->syms[si].glob = gj;
                if (L->g[gj].obj < 0) { L->g[gj].obj = oi; L->g[gj].sym = si; }
            }
        } else {
            av_str from = S("?");
            for (i32 oi = 0; oi < L->nobjs && from.data[0] == '?'; oi++) {
                for (i32 si = 1; si < L->objs[oi].nsyms; si++) if (L->objs[oi].syms[si].glob == gi) from = L->objs[oi].name;
            }
            av_lerr_(L, "undefined reference to %S (in %S)", g->name, from);
        }
    }
    if (m->errors) return none;
    // imports: every import object something links to
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        av_obj *o = &L->objs[oi];
        if (!o->imp) continue;
        b32 used = 0;
        for (i32 si = 1; si < o->nsyms; si++) used |= o->syms[si].glob >= 0 && L->g[o->syms[si].glob].obj == oi;
        if (!used) continue;
        if (!o->impdll.len && o->imphead.len) o->impdll = av_wheaddll_(L, o->imphead);
        if (!o->impdll.len) {
            av_lerr_(L, "%S: no DLL found for import %S", o->name, o->impname);
            continue;
        }
        i32 d = 0;
        while (d < W->ndlls && !av_eq_(W->dlls[d], o->impdll)) d++;
        if (d == W->ndlls) *PUSH(m, W->dlls, W->ndlls, W->cdlls) = o->impdll;
        av_wimp *im = PUSH(m, W->imps, W->nimps, W->cimps);
        im->obj = oi;
        im->dll = d;
    }
    if (m->errors) return none;
    // input sections in layout order
    i32 nsec = 0;
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        av_obj *o = &L->objs[oi];
        if (o->nsecs >= 0x100000) av_lerr_(L, "%S: too many sections", o->name);
        for (i32 s = 1; s < o->nsecs; s++) {
            av_str key;
            if (o->secs[s].out >= 0) o->secs[s].out = av_wsecclass_(&o->secs[s], &key);
            nsec += o->secs[s].out >= 0;
        }
    }
    if (L->nobjs >= 0x800) av_lerr_(L, "too many objects");
    if (m->errors) return none;
    W->ord = NEW(m, nsec + 1, i32);
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        for (i32 s = 1; s < L->objs[oi].nsecs; s++) if (L->objs[oi].secs[s].out >= 0) W->ord[W->nord++] = oi << 20 | s;
    }
    // (a merge sort: stable, by output section then key)
    i32 *tmp = NEW(m, nsec + 1, i32);
    for (i32 w = 1; w < W->nord; w *= 2) {
        for (i32 lo = 0; lo < W->nord; lo += 2*w) {
            i32 mid = lo + w < W->nord ? lo + w : W->nord, hi = lo + 2*w < W->nord ? lo + 2*w : W->nord;
            i32 a = lo, b = mid, k = lo;
            while (a < mid || b < hi) {
                b32 left = b >= hi;
                if (a < mid && b < hi) {
                    av_osec *x = &L->objs[W->ord[a] >> 20].secs[W->ord[a] & 0xfffff];
                    av_osec *y = &L->objs[W->ord[b] >> 20].secs[W->ord[b] & 0xfffff];
                    left = x->out != y->out ? x->out < y->out : av_wcmpkey_(W, W->ord[a], W->ord[b]) <= 0;
                }
                tmp[k++] = left ? W->ord[a++] : W->ord[b++];
            }
        }
        i32 *t = W->ord; W->ord = tmp; tmp = t;
    }
    // offsets within the output sections
    for (i32 k = 0; k < W->nord; k++) {
        av_osec *s = &L->objs[W->ord[k] >> 20].secs[W->ord[k] & 0xfffff];
        u64 al = s->align > 1 ? (u64)s->align : 1;
        W->size[s->out] = av_align_(W->size[s->out], al);
        s->outoff = (i64)W->size[s->out];
        W->size[s->out] += (u64)(s->type == SHT_NOBITS ? s->size : s->b.len);
        av_str key;
        av_wsecclass_(s, &key);
        b32 c = av_eq_(key, S(".ctors")) || (key.len > 7 && av_eq_((av_str){key.data, 7}, S(".ctors.")));
        b32 d = av_eq_(key, S(".dtors")) || (key.len > 7 && av_eq_((av_str){key.data, 7}, S(".dtors.")));
        u64 *r = c ? W->ctors : d ? W->dtors : 0;
        if (r && !r[1]) r[0] = (u64)s->outoff;
        if (r) r[1] = W->size[s->out] + 1;
    }
    // common symbols in .bss
    for (i32 gi = 0; gi < L->ng; gi++) {
        av_gsym *g = &L->g[gi];
        if (g->obj < 0 || L->objs[g->obj].syms[g->sym].sec != SEC_COMMON) continue;
        i64 sz = L->objs[g->obj].syms[g->sym].size;
        W->size[WS_BSS] = av_align_(W->size[WS_BSS], sz >= 16 ? 16 : 8);
        g->addr = W->size[WS_BSS];   // an offset for now
        W->size[WS_BSS] += (u64)sz;
    }
    // what the linker adds: thunks, _tls_index, the TLS directory
    W->size[WS_TEXT] = av_align_(W->size[WS_TEXT], 8);
    W->thunks = W->size[WS_TEXT];
    for (i32 k = 0; k < W->nimps; k++) W->size[WS_TEXT] += L->objs[W->imps[k].obj].impdata ? 0 : 8;
    i32 gtls = av_findgsym_(L, S("_tls_index"));
    if (gtls >= 0 && L->g[gtls].synth) {
        W->size[WS_DATA] = av_align_(W->size[WS_DATA], 4);
        W->tlsindex = W->size[WS_DATA];
        W->size[WS_DATA] += 4;
    }
    i32 gused = av_findgsym_(L, S("_tls_used"));
    if ((W->size[WS_TLS] && (gused < 0 || L->g[gused].obj < 0)) || (gused >= 0 && L->g[gused].synth)) {
        W->size[WS_RDATA] = av_align_(W->size[WS_RDATA], 8);
        W->tlsdir = W->size[WS_RDATA] + 1;
        W->size[WS_RDATA] += 48;   // the directory and an empty callback list
        if (gtls < 0 || !L->g[gtls].synth) {   // _tls_index for the directory to name
            gtls = av_gsym_(L, S("_tls_index"));
            L->g[gtls].synth = 1;
            W->size[WS_DATA] = av_align_(W->size[WS_DATA], 4);
            W->tlsindex = W->size[WS_DATA];
            W->size[WS_DATA] += 4;
        }
    }
    // the import directory: descriptors, lookup tables, address tables, names
    u64 idt = av_align_(W->size[WS_IDATA], 8), ilt = idt + 20*(u64)(W->ndlls + 1), at = ilt;
    for (i32 d = 0; d < W->ndlls; d++) {
        for (i32 k = 0; k < W->nimps; k++) at += W->imps[k].dll == d ? 8 : 0;
        at += 8;
    }
    u64 iat = at, names = iat + (at - ilt);
    if (W->ndlls) W->size[WS_IDATA] = names;
    // exports (a DLL): the module's global definitions
    i32 *exps = 0, nexp = 0;
    if (W->dll) {
        exps = NEW(m, out.o.nsyms + 1, i32);
        for (i32 si = 1; si < out.o.nsyms; si++) {
            av_osym *y = &out.o.syms[si];
            if (y->bind == STB_LOCAL || y->sec <= 0 || y->type == STT_SECTION || y->glob < 0
                    || L->g[y->glob].obj != 0) continue;
            exps[nexp++] = si;
        }
        for (i32 i = 1; i < nexp; i++) {   // sorted by name
            i32 x = exps[i], j = i;
            for (; j > 0 && av_cmpstr_(out.o.syms[exps[j-1]].name, out.o.syms[x].name) > 0; j--) exps[j] = exps[j-1];
            exps[j] = x;
        }
    }
    // addresses: headers, then the sections
    i32 nhdr = 0;
    for (i32 k = 0; k < WS_N; k++) {
        b32 has = W->size[k] || (k == WS_IDATA && W->ndlls) || (k == WS_EDATA && W->dll) || k == WS_RELOC;
        if (has) W->hdr[k] = ++nhdr;
    }
    u64 hsize = av_align_(64 + 4 + 20 + 240 + 40*(u64)nhdr, 0x200), rva = 0x1000;
    // .idata and .edata are filled now (they need only their own addresses)
    for (i32 k = 0; k < WS_N; k++) {
        if (!W->hdr[k]) continue;
        W->rva[k] = rva;
        if (k == WS_IDATA && W->ndlls) {   // names go at the end: the size grows
            av_buf *b = &W->b[k];
            av_putz_(m, b, (i64)names);
            for (i32 d = 0; d < W->ndlls; d++) {
                u64 la = ilt, aa = iat;
                for (i32 e = 0; e < d; e++) {
                    for (i32 q = 0; q < W->nimps; q++) { la += W->imps[q].dll == e ? 8 : 0; aa += W->imps[q].dll == e ? 8 : 0; }
                    la += 8; aa += 8;
                }
                av_wr_(b->data + idt + 20*(u64)d, rva + la, 4);
                av_wr_(b->data + idt + 20*(u64)d + 16, rva + aa, 4);
                for (i32 q = 0; q < W->nimps; q++) {
                    av_wimp *im = &W->imps[q];
                    if (im->dll != d) continue;
                    av_obj *o = &L->objs[im->obj];
                    u64 v;
                    if (o->impnoname) {
                        v = (u64)1 << 63 | (u64)(u16)o->imphint;
                    } else {
                        if (b->len & 1) av_put1_(m, b, 0);
                        v = rva + (u64)b->len;
                        av_putle_(m, b, (u64)(u16)o->imphint, 2);
                        av_putstr_(m, b, o->impname);
                        av_put1_(m, b, 0);
                    }
                    av_wr_(b->data + la, v, 8);
                    av_wr_(b->data + aa, v, 8);
                    im->iat = rva + aa;
                    la += 8;
                    aa += 8;
                }
                av_wr_(b->data + idt + 20*(u64)d + 12, rva + (u64)b->len, 4);
                av_putstr_(m, b, W->dlls[d]);
                av_put1_(m, b, 0);
            }
            W->size[k] = (u64)b->len;
        }
        if (k == WS_EDATA) {   // export directory, address table, name pointers, ordinals, names
            av_buf *b = &W->b[k];
            av_putz_(m, b, 40 + 10*(i64)nexp);
            u64 eat = 40, npt = eat + 4*(u64)nexp, eot = npt + 4*(u64)nexp;
            av_wr_(b->data + 12, rva + (u64)b->len, 4);
            av_putstr_(m, b, opt->soname.len ? opt->soname : S("anvil.dll"));
            av_put1_(m, b, 0);
            av_wr_(b->data + 16, 1, 4);   // ordinal base
            av_wr_(b->data + 20, (u64)nexp, 4);
            av_wr_(b->data + 24, (u64)nexp, 4);
            av_wr_(b->data + 28, rva + eat, 4);
            av_wr_(b->data + 32, rva + npt, 4);
            av_wr_(b->data + 36, rva + eot, 4);
            for (i32 e = 0; e < nexp; e++) {
                av_wr_(b->data + npt + 4*(u64)e, rva + (u64)b->len, 4);
                av_wr_(b->data + eot + 2*(u64)e, (u64)e, 2);
                av_putstr_(m, b, out.o.syms[exps[e]].name);
                av_put1_(m, b, 0);
            }
            W->size[k] = (u64)b->len;
        }
        if (k == WS_RELOC) break;   // last: its size is known after the relocations
        rva = av_align_(rva + W->size[k], 0x1000);
    }
    // symbol addresses
    u64 th = W->rva[WS_TEXT] + W->thunks;
    for (i32 k = 0; k < W->nimps; k++) {   // thunks: jmp [rip + IAT slot]
        av_wimp *im = &W->imps[k];
        av_obj *o = &L->objs[im->obj];
        im->thunk = o->impdata ? 0 : th;
        if (!o->impdata) th += 8;
        for (i32 si = 1; si < o->nsyms; si++) {
            i32 gi = o->syms[si].glob;
            if (gi < 0 || L->g[gi].obj != im->obj) continue;
            L->g[gi].addr = o->syms[si].type == STT_FUNC ? im->thunk : im->iat;
        }
    }
    L->secs = NEW(m, WS_N, av_lsec);
    for (i32 k = 0; k < WS_N; k++) L->secs[k].addr = W->rva[k];
    for (i32 gi = 0; gi < L->ng; gi++) {
        av_gsym *g = &L->g[gi];
        if (g->obj >= 0 && L->objs[g->obj].imp) continue;
        if (g->obj >= 0 && L->objs[g->obj].syms[g->sym].sec == SEC_COMMON) g->addr += W->rva[WS_BSS];
        else if (g->obj >= 0) g->addr = av_defaddr_(L, g->obj, g->sym);
    }
    static struct { char const *n; i32 sec; i32 what; } const syn[] = {
        {"__ImageBase", -1, 0}, {"__image_base__", -1, 0}, {"_tls_index", WS_DATA, 1},
        {"__anvil_ctors_start", WS_DATA, 2}, {"__anvil_ctors_end", WS_DATA, 3},
        {"__anvil_dtors_start", WS_DATA, 4}, {"__anvil_dtors_end", WS_DATA, 5},
        {"__RUNTIME_PSEUDO_RELOC_LIST__", WS_RDATA, 6}, {"__RUNTIME_PSEUDO_RELOC_LIST_END__", WS_RDATA, 6},
    };
    for (i32 gi = 0; gi < L->ng; gi++) {   // __start_X, __stop_X: around the sections named X
        av_gsym *g = &L->g[gi];
        av_str x = av_wstartstop_(g->name);
        if (!g->synth || !x.len) continue;
        b32 stop = g->name.data[2] == 's' && g->name.data[3] == 't' && g->name.data[4] == 'o';
        b32 any = 0;
        for (i32 k = 0; k < W->nord; k++) {
            av_osec *s = &L->objs[W->ord[k] >> 20].secs[W->ord[k] & 0xfffff];
            if (!av_eq_(s->name, x)) continue;
            u64 a0 = W->rva[s->out] + (u64)s->outoff, a1 = a0 + (u64)(s->type == SHT_NOBITS ? s->size : s->b.len);
            if (!any || (stop ? a1 > g->addr : a0 < g->addr)) g->addr = stop ? a1 : a0;
            any = 1;
        }
    }
    for (i32 k = 0; k < countof(syn); k++) {
        i32 gi = av_findgsym_(L, av_cstr_(syn[k].n));
        if (gi < 0 || !L->g[gi].synth) continue;
        u64 v = 0;
        switch (syn[k].what) {
        case 1: v = W->tlsindex; break;
        case 2: v = W->ctors[1] ? W->ctors[0] : 0; break;
        case 3: v = W->ctors[1] ? W->ctors[1] - 1 : 0; break;
        case 4: v = W->dtors[1] ? W->dtors[0] : 0; break;
        case 5: v = W->dtors[1] ? W->dtors[1] - 1 : 0; break;
        }
        L->g[gi].addr = syn[k].sec < 0 ? 0 : W->rva[syn[k].sec] + v;
    }
    if (gused >= 0 && L->g[gused].synth) L->g[gused].addr = W->rva[WS_RDATA] + W->tlsdir - 1;
    // contents: input sections, then relocations applied
    for (i32 k = 0; k < WS_N; k++) {
        if (k == WS_IDATA || k == WS_EDATA || k == WS_BSS || k == WS_RELOC || !W->size[k]) continue;
        av_putz_(m, &W->b[k], (i64)W->size[k]);
        if (k == WS_TEXT) {   // padding between functions: int3
            for (u64 i = 0; i < W->size[k]; i++) W->b[k].data[i] = 0xcc;
        }
    }
    for (i32 k = 0; k < W->nord; k++) {
        av_osec *s = &L->objs[W->ord[k] >> 20].secs[W->ord[k] & 0xfffff];
        if (s->type != SHT_NOBITS && s->out != WS_BSS) av_cpy_(W->b[s->out].data + s->outoff, s->b.data, s->b.len);
    }
    for (i32 k = 0; k < W->nord; k++) {
        i32 oi = W->ord[k] >> 20;
        av_obj *o = &L->objs[oi];
        av_osec *s = &o->secs[W->ord[k] & 0xfffff];
        if (s->type == SHT_NOBITS) continue;
        u8 *base = W->b[s->out].data + s->outoff;
        u64 secrva = W->rva[s->out] + (u64)s->outoff;
        for (i32 r = 0; r < s->nrels; r++) {
            av_orel *rl = &s->rels[r];
            av_osym *y = &o->syms[rl->sym];
            b32 abs;
            u64 sv = av_wsym_(W, oi, rl->sym, &abs), place = secrva + (u64)rl->off;
            i64 v;
            switch (rl->type) {
            case R_X86_64_64:
                if (abs) {
                    av_wr_(base + rl->off, sv + (u64)rl->add, 8);
                } else {
                    av_wr_(base + rl->off, L->base + sv + (u64)rl->add, 8);
                    av_wbrel_(W, place);
                }
                break;
            case R_X86_64_PC32: case R_X86_64_PLT32:
                if (abs && sv) {
                    av_lerr_(L, "%S: a PC-relative reference to absolute %S", o->name, y->name);
                    break;
                }
                v = (i64)sv + rl->add - (i64)place;
                if (abs) v = rl->add - (i64)place;
                if (!av_fits32_(v)) av_lerr_(L, "%S: %S is out of reach", o->name, y->name);
                av_wr_(base + rl->off, (u64)v, 4);
                break;
            case R_X86_64_32: case R_X86_64_32S:
                v = abs ? (i64)sv + rl->add : (i64)(L->base + sv) + rl->add;
                if (v < 0 || v > (i64)UINT32_MAX) av_lerr_(L, "%S: a 32-bit address of %S (the image is above 4 GB)", o->name, y->name);
                av_wr_(base + rl->off, (u64)v, 4);
                break;
            case R_W_ADDR32NB:
                av_wr_(base + rl->off, sv + (u64)rl->add, 4);
                break;
            case R_W_SECREL: case R_W_SECTION: {
                i32 ws = -1;   // the output section the symbol is in
                i32 ys = y->bind != STB_LOCAL && y->glob >= 0 && L->g[y->glob].obj >= 0
                         ? L->objs[L->g[y->glob].obj].syms[L->g[y->glob].sym].sec : y->sec;
                av_obj *yo = y->bind != STB_LOCAL && y->glob >= 0 && L->g[y->glob].obj >= 0 ? &L->objs[L->g[y->glob].obj] : o;
                if (ys > 0) ws = yo->secs[ys].out;
                if (ws < 0) {
                    av_lerr_(L, "%S: a section-relative reference to %S, which is in no section", o->name, y->name);
                    break;
                }
                if (rl->type == R_W_SECTION) av_wr_(base + rl->off, (u64)W->hdr[ws], 2);
                else av_wr_(base + rl->off, sv + (u64)rl->add - W->rva[ws], 4);
            } break;
            default:
                av_lerr_(L, "%S: relocation type %d is not supported in a PE image", o->name, (i32)rl->type);
            }
        }
    }
    for (i32 k = 0; k < W->nimps; k++) {
        av_wimp *im = &W->imps[k];
        if (!im->thunk) continue;
        u8 *t = W->b[WS_TEXT].data + (im->thunk - W->rva[WS_TEXT]);
        t[0] = 0xff;
        t[1] = 0x25;
        av_wr_(t + 2, im->iat - (im->thunk + 6), 4);
    }
    if (W->tlsdir) {   // IMAGE_TLS_DIRECTORY64
        u8 *t = W->b[WS_RDATA].data + W->tlsdir - 1;
        u64 at0 = W->rva[WS_RDATA] + W->tlsdir - 1;
        av_wr_(t, L->base + W->rva[WS_TLS], 8);
        av_wr_(t + 8, L->base + W->rva[WS_TLS] + W->size[WS_TLS], 8);
        av_wr_(t + 16, L->base + L->g[gtls].addr, 8);
        av_wr_(t + 24, L->base + at0 + 40, 8);
        for (i32 q = 0; q < 4; q++) av_wbrel_(W, at0 + 8*(u64)q);
    }
    if (W->dll) {   // the export address table
        u8 *e = W->b[WS_EDATA].data + 40;
        for (i32 q = 0; q < nexp; q++) {
            b32 abs;
            av_wr_(e + 4*q, av_wsym_(W, 0, exps[q], &abs), 4);
        }
    }
    {   // .pdata in address order (the unwinder searches it)
        u8 *pd = W->b[WS_PDATA].data;
        u64 np = W->size[WS_PDATA] / 12;
        for (u64 i = 1; i < np; i++) {
            u8 e[12];
            av_cpy_(e, pd + 12*i, 12);
            u64 j = i;
            for (; j > 0 && av_rd_(pd + 12*(j-1), 4) > av_rd_(e, 4); j--) av_cpy_(pd + 12*j, pd + 12*(j-1), 12);
            av_cpy_(pd + 12*j, e, 12);
        }
    }
    // base relocations: a block per page, sorted
    for (i32 i = 1; i < W->nbrel; i++) {
        u64 x = W->brel[i];
        i32 j = i;
        for (; j > 0 && W->brel[j-1] > x; j--) W->brel[j] = W->brel[j-1];
        W->brel[j] = x;
    }
    {
        av_buf *b = &W->b[WS_RELOC];
        for (i32 i = 0; i < W->nbrel;) {
            u64 page = W->brel[i] & ~(u64)0xfff;
            iz at0 = b->len;
            av_putle_(m, b, page, 4);
            av_putle_(m, b, 0, 4);
            for (; i < W->nbrel && (W->brel[i] & ~(u64)0xfff) == page; i++) av_putle_(m, b, 0xa000 | (W->brel[i] & 0xfff), 2);
            if (b->len & 3) av_putle_(m, b, 0, 2);
            av_wr_(b->data + at0 + 4, (u64)(b->len - at0), 4);
        }
        if (!b->len) {   // an empty block (keeps the directory valid)
            av_putle_(m, b, 0, 4);
            av_putle_(m, b, 8, 4);
        }
        W->size[WS_RELOC] = (u64)b->len;
    }
    if (m->errors) return none;
    // the entry
    u64 entry = 0;
    av_str ename = start ? S("__anvil_start") : opt->entry;
    if (ename.len) {
        i32 gi = av_findgsym_(L, ename);
        if (start && (av_findgsym_(L, S("main")) < 0 || L->g[av_findgsym_(L, S("main"))].obj < 0)) {
            av_lerr_(L, "main is not defined");
            return none;
        }
        if (gi < 0 || L->g[gi].obj < 0) {
            av_lerr_(L, "entry symbol %S is not defined", ename);
            return none;
        }
        entry = L->g[gi].addr;
    }
    // the file: DOS header, PE signature, COFF header, optional header, sections
    static char const *const secnames[WS_N] = {".text", ".rdata", ".data", ".pdata", ".tls", ".idata", ".edata",
                                               ".bss", ".reloc"};
    static const u32 chars[WS_N] = {0x60000020, 0x40000040, 0xc0000040, 0x40000040, 0xc0000040, 0xc0000040,
                                    0x40000040, 0xc0000080, 0x42000040};
    av_buf f = {0};
    av_putz_(m, &f, (i64)hsize);
    u64 imgsize = av_align_(W->rva[WS_RELOC] + W->size[WS_RELOC], 0x1000);
    u64 codesize = 0, idsize = 0, udsize = 0;
    av_buf sh = {0};
    for (i32 k = 0; k < WS_N; k++) {
        if (!W->hdr[k]) continue;
        u64 raw = k == WS_BSS ? 0 : av_align_(W->size[k], 0x200), ptr = k == WS_BSS ? 0 : (u64)f.len;
        if (k == WS_TEXT) codesize += raw;
        else if (k == WS_BSS) udsize += W->size[k];
        else idsize += raw;
        av_buf nm = {0};
        av_putstr_(m, &nm, av_cstr_(secnames[k]));
        av_putz_(m, &nm, 8 - nm.len);
        av_put_(m, &sh, nm.data, 8);
        av_putle_(m, &sh, W->size[k], 4);
        av_putle_(m, &sh, W->rva[k], 4);
        av_putle_(m, &sh, raw, 4);
        av_putle_(m, &sh, ptr, 4);
        av_putz_(m, &sh, 12);
        av_putle_(m, &sh, chars[k], 4);
        if (k != WS_BSS) {
            av_put_(m, &f, W->b[k].data, W->b[k].len);
            av_putz_(m, &f, (i64)(raw - (u64)W->b[k].len));
        }
    }
    u8 *h = f.data;
    h[0] = 'M';
    h[1] = 'Z';
    av_wr_(h + 60, 64, 4);
    av_wr_(h + 64, 0x4550, 4);   // "PE\0\0"
    u8 *c = h + 68;
    av_wr_(c, 0x8664, 2);
    av_wr_(c + 2, (u64)nhdr, 2);
    av_wr_(c + 16, 240, 2);
    av_wr_(c + 18, W->dll ? 0x2022 : 0x22, 2);   // executable, large address aware (DLL)
    u8 *o = c + 20;
    av_wr_(o, 0x20b, 2);
    o[2] = 2;
    av_wr_(o + 4, codesize, 4);
    av_wr_(o + 8, idsize, 4);
    av_wr_(o + 12, udsize, 4);
    av_wr_(o + 16, entry, 4);
    av_wr_(o + 20, W->rva[WS_TEXT], 4);
    av_wr_(o + 24, L->base, 8);
    av_wr_(o + 32, 0x1000, 4);
    av_wr_(o + 36, 0x200, 4);
    av_wr_(o + 40, 4, 2);   // OS version 4.0
    av_wr_(o + 48, 5, 2);   // subsystem version 5.2
    av_wr_(o + 50, 2, 2);
    av_wr_(o + 56, imgsize, 4);
    av_wr_(o + 60, hsize, 4);
    av_wr_(o + 68, 3, 2);   // console
    av_wr_(o + 70, W->dll ? 0x160 : 0x8160, 2);   // high entropy, dynamic base, NX (terminal server aware)
    av_wr_(o + 72, 0x200000, 8);
    av_wr_(o + 80, 0x1000, 8);
    av_wr_(o + 88, 0x100000, 8);
    av_wr_(o + 96, 0x1000, 8);
    av_wr_(o + 108, 16, 4);
    u8 *dd = o + 112;
    if (W->dll) { av_wr_(dd, W->rva[WS_EDATA], 4); av_wr_(dd + 4, W->size[WS_EDATA], 4); }
    if (W->ndlls) {
        av_wr_(dd + 8, W->rva[WS_IDATA] + idt, 4);
        av_wr_(dd + 12, 20*(u64)(W->ndlls + 1), 4);
        av_wr_(dd + 96, W->rva[WS_IDATA] + iat, 4);
        av_wr_(dd + 100, names - iat, 4);
    }
    if (W->size[WS_PDATA]) { av_wr_(dd + 24, W->rva[WS_PDATA], 4); av_wr_(dd + 28, W->size[WS_PDATA], 4); }
    av_wr_(dd + 40, W->rva[WS_RELOC], 4);
    av_wr_(dd + 44, W->size[WS_RELOC], 4);
    if (W->tlsdir) { av_wr_(dd + 72, W->rva[WS_RDATA] + W->tlsdir - 1, 4); av_wr_(dd + 76, 40, 4); }
    else if (gused >= 0 && L->g[gused].obj >= 0) { av_wr_(dd + 72, L->g[gused].addr, 4); av_wr_(dd + 76, 40, 4); }
    av_cpy_(o + 240, sh.data, sh.len);
    return (av_str){(char *)f.data, f.len};
}

static av_str av_link_(av_module *m, av_linkopts const *opt)
{
    if (av_win_(m)) return av_wlink_(m, opt);
    av_str none = {0, 0};
    av_linkopts dflt = {0};
    if (!opt) opt = &dflt;
    b32 shared = opt->shared != 0;
    b32 start = !opt->entry.len && !shared;
    // decide static or dynamic: a trial resolution without the start code
    b32 pic = m->pic;
    m->pic |= shared;
    av_image *L = av_linkinit_(m, opt->objs, opt->nobjs, 0, start, 0);
    m->pic = pic;
    av_str r = none;
    u64 base = shared ? 0 : 0x400000;
    if (L) {
        L->shared = shared;
        L->soname = opt->soname;
        L->libs = opt->libs;
        L->libbytes = opt->libbytes;
        L->alsobytes = opt->alsobytes;
        L->nalso = opt->nalso;
        L->nodynamic = opt->nodynamic != 0;
        L->asneeded = opt->asneeded && opt->libbytes;
        L->nlibs = opt->nlibs;
        L->interp = opt->interp.len ? opt->interp : S("/lib64/ld-linux-x86-64.so.2");
        L->dynamic = opt->nlibs > 0 || shared;
        if (L->a64 && L->dynamic) av_lerr_(L, "aarch64: only static executables can be linked");
        if (L->a64) L->nodynamic = 1;
        if (!L->dynamic) {
            // dynamic if anything is undefined (after what archives supply)
            av_pullarchives_(L);
            av_image probe = *L;
            probe.g = 0; probe.ng = probe.cg = 0; probe.gtab = 0;
            probe.got = 0; probe.ngot = probe.cgot = 0;
            probe.plt = 0; probe.nplt = probe.cplt = 0;
            probe.groups = 0; probe.ngroups = probe.cgroups = 0;
            for (i32 oi = 0; oi < L->nobjs; oi++) {
                av_obj *o = &L->objs[oi];
                for (i32 i = 1; i < o->nsecs; i++) o->secs[i].out = av_outsec_(&o->secs[i]);
                for (i32 si = 1; si < o->nsyms; si++) {
                    av_osym *s = &o->syms[si];
                    if (s->bind == STB_LOCAL || !s->name.len || s->type == STT_SECTION) continue;
                    i32 gi = av_gsym_(&probe, s->name);
                    if (s->sec != SEC_UNDEF) probe.g[gi].obj = oi;
                    if (s->bind != STB_WEAK) probe.g[gi].strong = 1;
                }
            }
            for (i32 gi = 0; gi < probe.ng; gi++) {
                if (probe.g[gi].obj < 0 && probe.g[gi].strong && !av_linkerdef_(probe.g[gi].name)) {
                    if (L->nodynamic) av_lerr_(L, "undefined reference to %S (static link)", probe.g[gi].name);
                    else L->dynamic = 1;
                }
            }
            for (i32 oi = 0; oi < L->nobjs; oi++) {
                av_obj *o = &L->objs[oi];
                for (i32 si = 1; si < o->nsyms; si++) o->syms[si].glob = -1;
            }
        }
        if (start && L->dynamic) {
            av_zero_(&L->objs[L->nobjs - 1], (iz)sizeof(av_obj));
            av_startobj_(m, &L->objs[L->nobjs - 1], 1);
            av_obj *so = &L->objs[L->nobjs - 1];
            for (i32 i = 0; i < so->nsyms; i++) so->syms[i].glob = -1;
        }
        L->ownstart = start && !L->dynamic;
        b32 prepped = av_linkprep_(L);
        if (prepped && L->dynamic && opt->libbytes && !shared) {
            for (i32 gi = 0; gi < L->ng; gi++) {
                av_gsym *g = &L->g[gi];
                if (g->obj < 0 && !g->synth && g->strong && !g->found) {
                    av_lerr_(L, "undefined reference to %S", g->name);
                }
            }
        }
        if (prepped && !m->errors) {
            av_str ename = start ? S("_start") : opt->entry;
            i32 gi = av_findgsym_(L, ename);
            i32 gm = av_findgsym_(L, S("main"));
            if (start && (gm < 0 || L->g[gm].obj < 0)) {
                av_lerr_(L, "main is not defined");
            } else if ((gi < 0 || L->g[gi].obj < 0) && (!shared || opt->entry.len)) {
                av_lerr_(L, "entry symbol %S is not defined", ename);
            } else if (av_linkapply_(L, base)) {
                av_ehhdr_(L, base);
                r = av_writeexe_(L, gi >= 0 && L->g[gi].obj >= 0 ? base + L->g[gi].addr : 0);
            }
        }
    }
    if (m->errors) r = none;
    return r;
}

av_str av_link(av_arena *a, av_module *m, av_linkopts const *opt)
{
    av_str none = {0, 0};
    if (!m || m->oom || m->errors || !a) return none;
    av_errstate es = av_errsave_(m);
    av_arena *save = m->arena;
    m->arena = a;
    if (setjmp(m->jb)) {
        m->arena = save;
        av_outfail_(m, es, 1);
        return none;
    }
    av_str r = av_link_(m, opt);
    m->arena = save;
    return r;
}

static av_image *av_image_new_(av_module *m, av_str const *objs, i32 nobjs,
                               av_resolver resolve, void *ctx)
{
    av_image *L = av_linkinit_(m, objs, nobjs, 1, 0, 0);
    if (L) {
        L->resolve = resolve;
        L->ctx = ctx;
        if (!av_linkprep_(L)) L = 0;
    }
    return m->errors ? 0 : L;
}


av_image *av_image_new(av_arena *a, av_module *m, av_str const *objs, int32_t nobjs,
                       av_resolver resolve, void *ctx)
{
    if (!m || m->oom || m->errors || !a || nobjs < 0 || (nobjs && !objs)) return 0;
    av_errstate es = av_errsave_(m);
    av_arena *save = m->arena;
    m->arena = a;
    if (setjmp(m->jb)) {
        m->arena = save;
        av_outfail_(m, es, 1);
        return 0;
    }
    av_image *L = av_image_new_(m, objs, nobjs, resolve, ctx);
    m->arena = save;
    return L;
}

ptrdiff_t av_image_size(av_image *L)     { return L ? (iz)L->size : 0; }
ptrdiff_t av_image_textsize(av_image *L) { return L ? (iz)L->textsize : 0; }

int32_t av_image_place(av_image *L, void *mem)
{
    if (!L || !mem) return 0;
    av_module *m = L->m;
    GUARD(m, 0);
    if (!av_linkapply_(L, (u64)(uintptr_t)mem)) return 0;
    u8 *d = (u8 *)mem;
    av_zero_(d, (iz)L->size);
    for (i32 k = 0; k < LS_NALLOC; k++) {
        av_lsec *s = &L->secs[k];
        if (s->type == SHT_NOBITS || !s->b.len) continue;
        av_cpy_(d + s->addr, s->b.data, s->b.len);
    }
    L->placed = 1;
    return 1;
}

void *av_image_sym(av_image *L, void *mem, av_str name)
{
    if (!L || !mem) return 0;
    i32 gi = av_findgsym_(L, name);
    if (gi < 0 || L->g[gi].obj < 0) return 0;
    return (u8 *)mem + L->g[gi].addr;
}

// ----------------------------------------------------------------------
// Hosted layer
// ----------------------------------------------------------------------

#ifdef ANVIL_HOSTED
#include <stdio.h>
#include <stdlib.h>

#include <pthread.h>

// POSIX functions, declared here so that strict C99 builds see them.
int posix_memalign(void **, size_t, size_t);
void *mmap(void *, size_t, int, int, int, long);
int   munmap(void *, size_t);
int   mprotect(void *, size_t, int);
void *dlopen(char const *, int);
void *dlsym(void *, char const *);
int   chmod(char const *, unsigned);

static void *av_hostgrow_(void *ctx, iz *size)
{
    iz want = *size, block = (iz)(uintptr_t)ctx;
    if (want < block) want = block;
    void *p = malloc((size_t)want);
    if (p) *size = want;
    return p;
}

static void av_hostdrop_(void *ctx, void *p, iz size)
{
    (void)ctx;
    (void)size;
    free(p);
}

av_arena av_newarena(ptrdiff_t blocksize)
{
    av_arena a = {0};
    a.grow = av_hostgrow_;
    a.drop = av_hostdrop_;
    a.ctx  = (void *)(uintptr_t)(blocksize > 4096 ? blocksize : 4096);
    return a;
}

int32_t av_writefile(char const *path, av_str data, int32_t exec)
{
    FILE *f = fopen(path, "wb");
    if (!f) return 0;
    b32 ok = fwrite(data.data, 1, (size_t)data.len, f) == (size_t)data.len;
    ok &= !fclose(f);
    if (ok && exec) ok = !chmod(path, 0755);
    return ok;
}

av_str av_readfile(av_arena *a, char const *path)
{
    av_str r = {0, 0};
    FILE *f = fopen(path, "rb");
    if (!f) return r;
    iz cap = 1 << 16, len = 0;
    char *buf = (char *)av_alloc(a, cap, 16);
    while (buf) {
        size_t n = fread(buf + len, 1, (size_t)(cap - len), f);
        len += (iz)n;
        if (len < cap) break;
        char *nb = (char *)av_alloc(a, cap*2, 16);
        if (nb) av_cpy_(nb, buf, len);
        buf = nb;
        cap *= 2;
    }
    if (buf && !ferror(f)) {
        r.data = buf;
        r.len = len;
    }
    fclose(f);
    return r;
}

struct av_jit {
    av_image *img;
    void     *mem;
    size_t    size;
    void     *ehframe;   // registered with the unwinder
    struct av_gdbentry *gdb;   // registered with gdb
};

// gdb's JIT interface: gdb puts a breakpoint in __jit_debug_register_code
// and reads the in-memory ELF files listed in __jit_debug_descriptor (weak:
// another JIT in the program may define them too).
struct av_gdbentry {
    struct av_gdbentry *next, *prev;
    char const *file;
    uint64_t    size;
};
struct av_gdbdesc {
    uint32_t version, action;
    struct av_gdbentry *relevant, *first;
};
#if defined(__GNUC__) || defined(__clang__)
#  define AV_WEAKFN __attribute__((weak, noinline))
#  define AV_WEAKDATA __attribute__((weak))
#else
#  define AV_WEAKFN
#  define AV_WEAKDATA
#endif
void __jit_debug_register_code(void);
extern struct av_gdbdesc __jit_debug_descriptor;
static volatile int av_gdbsink_;
AV_WEAKFN void __jit_debug_register_code(void) { av_gdbsink_ = 0; }
AV_WEAKDATA struct av_gdbdesc __jit_debug_descriptor = {1, 0, 0, 0};
static pthread_mutex_t av_gdblock_ = PTHREAD_MUTEX_INITIALIZER;

// An ELF file for gdb: the image's code as a section at its address, its
// symbols, .eh_frame and the relocated DWARF.
static struct av_gdbentry *av_gdbregister_(av_image *L, u8 *mem)
{
    av_module *m = L->m;
    b32 dbg = 0;
    for (i32 k = LS_NALLOC; k < L->nsecs; k++) dbg |= L->secs[k].b.len > 0;
    if (!dbg) return 0;
    av_arena a = av_newarena(1 << 16);
    av_arena *save = m->arena;
    m->arena = &a;
    if (setjmp(m->jb)) {
        m->arena = save;
        av_freechain(&a);
        return 0;
    }
    av_buf o = {0}, sh = {0}, shstr = {0}, sym = {0}, str = {0};
    av_putz_(m, &o, 64);
    av_put1_(m, &shstr, 0);
    av_put1_(m, &str, 0);
    av_putz_(m, &sh, 64);
    av_putz_(m, &sym, 24);
    u64 text = (u64)(uintptr_t)mem + L->secs[LS_TEXT].addr;
    // 1: .text, no bits
    av_shdr_(m, &sh, av_strtab_(m, &shstr, S(".text")), SHT_NOBITS, SHF_ALLOC|SHF_EXECINSTR, text, 0,
             (u64)L->secs[LS_TEXT].b.len, 0, 0, 16, 0);
    i32 nsh = 2;
    av_lsec *eh = &L->secs[LS_EHFRAME];
    if (eh->b.len) {
        av_shdr_(m, &sh, av_strtab_(m, &shstr, S(".eh_frame")), SHT_PROGBITS, SHF_ALLOC,
                 (u64)(uintptr_t)mem + eh->addr, (u64)o.len, (u64)eh->b.len, 0, 0, 8, 0);
        av_put_(m, &o, mem + eh->addr, eh->b.len);   // as placed: relocated
        nsh++;
    }
    for (i32 k = LS_NALLOC; k < L->nsecs; k++) {
        av_lsec *d = &L->secs[k];
        if (!d->b.len) continue;
        av_shdr_(m, &sh, av_strtab_(m, &shstr, d->name), SHT_PROGBITS, 0, 0, (u64)o.len,
                 (u64)d->b.len, 0, 0, 1, 0);
        av_put_(m, &o, d->b.data, d->b.len);
        nsh++;
    }
    // functions, as symbols of .text
    i32 nsym = 1;
    for (i32 oi = 0; oi < L->nobjs; oi++) {
        av_obj *ob = &L->objs[oi];
        for (i32 si = 1; si < ob->nsyms; si++) {
            av_osym *x = &ob->syms[si];
            if (x->type != STT_FUNC || x->sec <= 0 || av_secdropped_(ob, x->sec) || !x->name.len) continue;
            if (ob->secs[x->sec].out != LS_TEXT) continue;
            av_putle_(m, &sym, av_strtab_(m, &str, x->name), 4);
            av_put1_(m, &sym, STB_GLOBAL << 4 | STT_FUNC);
            av_put1_(m, &sym, 0);
            av_putle_(m, &sym, 1, 2);
            av_putle_(m, &sym, (u64)(uintptr_t)mem + av_symaddr2_(L, oi, si), 8);
            av_putle_(m, &sym, (u64)x->size, 8);
            nsym++;
        }
    }
    while (o.len % 8) av_put1_(m, &o, 0);
    av_shdr_(m, &sh, av_strtab_(m, &shstr, S(".symtab")), SHT_SYMTAB, 0, 0, (u64)o.len,
             (u64)sym.len, (u32)nsh + 1, 1, 8, 24);
    av_put_(m, &o, sym.data, sym.len);
    av_shdr_(m, &sh, av_strtab_(m, &shstr, S(".strtab")), SHT_STRTAB, 0, 0, (u64)o.len,
             (u64)str.len, 0, 0, 1, 0);
    av_put_(m, &o, str.data, str.len);
    u32 shn = av_strtab_(m, &shstr, S(".shstrtab"));
    av_shdr_(m, &sh, shn, SHT_STRTAB, 0, 0, (u64)o.len, (u64)shstr.len, 0, 0, 1, 0);
    av_put_(m, &o, shstr.data, shstr.len);
    nsh += 3;
    while (o.len % 8) av_put1_(m, &o, 0);
    iz shoff = o.len;
    av_put_(m, &o, sh.data, sh.len);
    av_buf hdr = {0};
    av_ehdr_(m, &hdr, 2, 0, 0, 0, (u64)shoff, (u16)nsh, (u16)(nsh - 1));   // ET_EXEC: addresses as they are
    av_cpy_(o.data, hdr.data, 64);
    m->arena = save;
    (void)nsym;
    struct av_gdbentry *e = (struct av_gdbentry *)malloc(sizeof(*e) + (size_t)o.len);
    if (e) {
        av_cpy_(e + 1, o.data, o.len);
        e->file = (char const *)(e + 1);
        e->size = (uint64_t)o.len;
        pthread_mutex_lock(&av_gdblock_);
        e->prev = 0;
        e->next = __jit_debug_descriptor.first;
        if (e->next) e->next->prev = e;
        __jit_debug_descriptor.first = e;
        __jit_debug_descriptor.relevant = e;
        __jit_debug_descriptor.action = 1;   // register
        __jit_debug_register_code();
        pthread_mutex_unlock(&av_gdblock_);
    }
    av_freechain(&a);
    return e;
}

static void av_gdbunregister_(struct av_gdbentry *e)
{
    if (!e) return;
    pthread_mutex_lock(&av_gdblock_);
    if (e->prev) e->prev->next = e->next;
    else __jit_debug_descriptor.first = e->next;
    if (e->next) e->next->prev = e->prev;
    __jit_debug_descriptor.relevant = e;
    __jit_debug_descriptor.action = 2;   // unregister
    __jit_debug_register_code();
    pthread_mutex_unlock(&av_gdblock_);
    free(e);
}

// The unwinder (libgcc_s) learns about JIT code through __register_frame,
// so exceptions, backtrace() and debuggers can walk through it.
// libgcc_s is opened once (pthread_once: JITs may be made in many threads).
static void *av_libgcc_;
static pthread_once_t av_libgcconce_ = PTHREAD_ONCE_INIT;
static void av_openlibgcc_(void) { av_libgcc_ = dlopen("libgcc_s.so.1", 0x102); }

static void (*av_unwindfn_(char const *name))(void *)
{
    void *p = dlsym((void *)0, name);   // RTLD_DEFAULT
    if (!p) {
        pthread_once(&av_libgcconce_, av_openlibgcc_);
        if (av_libgcc_) p = dlsym(av_libgcc_, name);
    }
    void (*fn)(void *) = 0;
    if (p) av_cpy_(&fn, &p, (iz)sizeof(fn));
    return fn;
}

static void *av_dlresolve_(void *ctx, av_str name)
{
    char buf[512];
    (void)ctx;
    if (name.len >= (iz)sizeof(buf)) return 0;
    av_cpy_(buf, name.data, name.len);
    buf[name.len] = 0;
    return dlsym((void *)0, buf);   // RTLD_DEFAULT: the program and its libraries
}

// thread-local storage for JIT code: a block per thread, made from the
// image's TLS template on first use
typedef struct {
    pthread_key_t key;
    u8   *tmpl;
    iz    tdata, size;
} av_jittls;

static void *av_jittls_(void *ctx)
{
    av_jittls *t = (av_jittls *)ctx;
    void *b = pthread_getspecific(t->key);
    if (b) return b;
    if (posix_memalign(&b, 64, (size_t)(t->size ? t->size : 1))) abort();
    av_zero_(b, t->size);
    if (t->tdata) av_cpy_(b, t->tmpl, t->tdata);
    pthread_setspecific(t->key, b);   // freed at thread exit
    return b;
}

static void av_jittlsfree_(void *b) { free(b); }

// The size of static TLS, from glibc's dynamic loader (0 elsewhere: unknown).
static i64 av_tlsstatic_;
static pthread_once_t av_tlsinfoonce_ = PTHREAD_ONCE_INIT;
static void av_gettlsinfo_(void)
{
    void *p = dlsym((void *)0, "_dl_get_tls_static_info");
    if (!p) return;
    void (*fn)(size_t *, size_t *);
    av_cpy_(&fn, &p, (iz)sizeof(fn));
    size_t size = 0, align = 0;
    fn(&size, &align);
    av_tlsstatic_ = (i64)size;
}

av_jit *av_jit_objs(av_arena *a, av_module *m, av_str const *objs, int32_t nobjs,
                    av_resolver resolve, void *ctx)
{
    if (!m) return 0;
    av_jittls *tls = (av_jittls *)av_alloc(a, (iz)sizeof(av_jittls), (iz)av_alignof_(av_jittls));
    if (!tls) return 0;
    av_zero_(tls, (iz)sizeof(*tls));
    m->jittlsfn = av_jittls_;
    m->jittlsctx = tls;
    // x86-64 glibc and musl: pthread_self() is the thread pointer (fs:0)
    m->jittp = (u64)(uintptr_t)pthread_self();
    pthread_once(&av_tlsinfoonce_, av_gettlsinfo_);
    m->jittlsmax = av_tlsstatic_;
    av_image *img = av_image_new(a, m, objs, nobjs, resolve ? resolve : av_dlresolve_, ctx);
    m->jittlsfn = 0;
    if (!img) {
        m->jittp = 0;
        return 0;
    }
    size_t size = (size_t)av_image_size(img);
    if (!size) size = 4096;
    void *mem = mmap(0, size, 3, 0x22, -1, 0);   // RW, MAP_PRIVATE|MAP_ANONYMOUS
    if (mem == (void *)-1) {
        av_merr_(m, "mmap failed");
        return 0;
    }
    b32 placed = av_image_place(img, mem);
    m->jittp = 0;
    if (!placed) {
        munmap(mem, size);
        return 0;
    }
    if (img->tlsend) {
        tls->tmpl = (u8 *)mem + img->tlsaddr;
        tls->tdata = img->secs[LS_TDATA].b.len;
        tls->size = (iz)img->tlsend;
        if (pthread_key_create(&tls->key, av_jittlsfree_)) {
            munmap(mem, size);
            av_merr_(m, "pthread_key_create failed");
            return 0;
        }
    }
    size_t text = (size_t)av_image_textsize(img);
    if (text && mprotect(mem, text, 5)) {   // R|X
        munmap(mem, size);
        av_merr_(m, "mprotect failed");
        return 0;
    }
    av_jit *j = (av_jit *)av_alloc(a, (iz)sizeof(av_jit), (iz)av_alignof_(av_jit));
    if (!j) {
        munmap(mem, size);
        return 0;
    }
    j->img  = img;
    j->mem  = mem;
    j->size = size;
    j->ehframe = 0;
    j->gdb  = av_gdbregister_(img, (u8 *)mem);
    if (img->secs[LS_EHFRAME].b.len > 4) {
        void (*reg)(void *) = av_unwindfn_("__register_frame");
        if (reg) {
            j->ehframe = (u8 *)mem + img->secs[LS_EHFRAME].addr;
            reg(j->ehframe);
        }
    }
    return j;
}

av_jit *av_jit_new(av_arena *a, av_module *m, av_resolver resolve, void *ctx)
{
    return av_jit_objs(a, m, 0, 0, resolve, ctx);
}

void *av_jit_sym(av_jit *j, av_str name)
{
    return j ? av_image_sym(j->img, j->mem, name) : 0;
}

void (*av_jit_fn(av_jit *j, av_str name))(void)
{
    void *p = av_jit_sym(j, name);
    void (*fp)(void) = 0;
    if (p) av_cpy_(&fp, &p, (iz)sizeof(fp));
    return fp;
}

void av_jit_ctors(av_jit *j, int32_t fini)
{
    if (!j || !j->mem) return;
    for (i32 k = fini ? 1 : 0; k < 2; k++) {   // .preinit_array, then .init_array
        av_lsec *s = &j->img->secs[fini ? LS_FINIARRAY : k ? LS_INITARRAY : LS_PREINITARRAY];
        iz n = s->b.len / 8;
        for (iz i = 0; i < n; i++) {
            void *p;
            av_cpy_(&p, (u8 *)j->mem + s->addr + 8*(fini ? n - 1 - i : i), 8);
            void (*fn)(void) = 0;
            av_cpy_(&fn, &p, (iz)sizeof(fn));
            if (fn) fn();
        }
    }
}

void av_jit_free(av_jit *j)
{
    if (j && j->ehframe) {
        void (*dereg)(void *) = av_unwindfn_("__deregister_frame");
        if (dereg) dereg(j->ehframe);
        j->ehframe = 0;
    }
    if (j) av_gdbunregister_(j->gdb);
    if (j) j->gdb = 0;
    if (j && j->mem) munmap(j->mem, j->size);
    if (j) j->mem = 0;
}

int32_t av_hostcpu(void)
{
    i32 r = 0;
#if defined(__GNUC__) || defined(__clang__)
    __builtin_cpu_init();
    if (__builtin_cpu_supports("popcnt")) r |= AV_POPCNT;
    if (__builtin_cpu_supports("sse4.1")) r |= AV_SSE41;
    if (__builtin_cpu_supports("bmi")) r |= AV_LZCNT;   // BMI1 machines all have lzcnt
    if (__builtin_cpu_supports("bmi2")) r |= AV_BMI2;
    if (__builtin_cpu_supports("avx")) r |= AV_AVX;
    if (__builtin_cpu_supports("avx2")) r |= AV_AVX2;
    if (__builtin_cpu_supports("fma")) r |= AV_FMA;
    if (__builtin_cpu_supports("sse3")) r |= AV_SSE3;
    if (__builtin_cpu_supports("ssse3")) r |= AV_SSSE3;
    if (__builtin_cpu_supports("sse4.2")) r |= AV_SSE42;
#endif
    return r;
}

int32_t av_printerrors(av_module *m)
{
    i32 n = 0;
    for (av_error *e = av_errors(m); e; e = e->next, n++) {
        fprintf(stderr, "anvil: %.*s\n", (int)e->msg.len, e->msg.data);
    }
    return n;
}
#endif  // ANVIL_HOSTED

#undef i8
#undef i16
#undef i32
#undef i64
#undef u8
#undef u16
#undef u32
#undef u64
#undef iz
#undef uz
#undef b32
#undef countof
#undef S
#undef NEW
#undef GROW
#undef PUSH
#undef GUARD
#undef FGUARD
#undef IDX
#undef TAG
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC diagnostic pop
#endif
#endif  // ANVIL_IMPLEMENTATION
