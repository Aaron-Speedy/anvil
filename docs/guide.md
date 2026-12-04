# anvil guide

This guide walks through anvil's API by topic. `anvil.h` is the reference:
every function, type and constant has its comment there. The code here is
taken from programs that were compiled and run.

Contents:

1. Building with anvil
2. The IR model
3. Types and aggregates
4. Calls and varargs
5. Data and symbols
6. The optimizer
7. Targets
8. Objects
9. The linkers
10. The JIT
11. Threads
12. The hosted layer and use without libc
13. Debug information
14. Error handling
15. Arenas
16. Coverage for fuzzers

## 1. Building with anvil

anvil is one header. In exactly one C file, define `ANVIL_IMPLEMENTATION`
before including it; other files include it plain. Define `ANVIL_HOSTED`
in every file that wants the hosted layer (section 12).

    #define ANVIL_IMPLEMENTATION
    #define ANVIL_HOSTED
    #include "anvil.h"

The work goes in three steps:

1. Make an arena and a module (`av_new`). Set the module's target and
   options (`av_target`, `av_optlevel`, `av_cpu`, `av_pic`,
   `av_threads`).
2. Build functions (`av_func` and the calls after it) and data
   (`av_global`).
3. Output the module: `av_object` for an object file, `av_link` for an
   executable or shared library, `av_jit_new` to run it in process,
   `av_listing` for assembler source, `av_dump` for a readable listing.

A module can be output any number of times, in any of these ways. The
whole compilation (lowering, optimization, code generation) happens in
the output call.

## 2. The IR model

There is no text form of the IR. A function is built by calls, in order,
as if writing it out. Each call that computes something returns an
`av_val`: a handle to a value of the function being built. Handles of one
function mean nothing in another; using one there is an error. Handle 0,
`AV_NONE`, is "no value".

### Values

- Constants: `av_int`, `av_float`, `av_float80`, `av_vconst`. They have
  the type given.
- Addresses: `av_sym` (a symbol of the module or an external one),
  `av_string` (a 0-terminated copy in read-only data), `av_local` (a
  stack object). They are `AV_PTR`.
- Results of instructions: arithmetic, loads, calls and the rest.
- Parameters, in order of `av_param` calls.
- Variables (`av_var`).

An instruction's result is assigned once, where the instruction is. Using
it on a path that did not run the instruction gives an unspecified value,
as reading a variable before assigning it does.

### Variables

A variable is a value that can be assigned any number of times, from any
block, with `av_set`. Scalar parameters are variables too. There are no
phis to write: the optimizer builds SSA form itself.

    av_val r = av_var(f, AV_I64);
    av_set(f, r, av_int(f, AV_I64, 1));

`av_undef(f, v)` says that the variable's value is dead from here on, as
a C local is each time its declaration is reached. Loops then need not
carry the old value.

### Slots

Memory on the stack is a slot. `av_local(f, t)` makes one for the
duration of the call and returns its address. Use slots for aggregates
and for anything whose address is taken. At optimization level 1 and up,
slots whose address escapes nowhere become variables (scalar
replacement), so a front end can put every C local in a slot and let the
optimizer sort it out.

`av_alloca` allocates stack memory at run time; `av_stacksave` and
`av_stackrestore` give it back early, as C's variable length arrays need.

### Labels and raw control flow

A label is a place in the code. `av_newlabel` makes one, `av_place` puts
it at the current position. `av_jmp` jumps, `av_br` branches on a
condition (any integer, true when nonzero), `av_jumptable` jumps by an
integer value to one of several labels, `av_ret` returns and
`av_unreachable` marks a place control never reaches. Code after a jump
or return and before the next label is dropped.

    // int sign(int x), with labels and jumps
    av_fn   *g   = av_func(m, AV_S("sign"), AV_I32);
    av_val   x2  = av_param(g, AV_I32);
    av_label neg = av_newlabel(g), done = av_newlabel(g);
    av_val   r   = av_var(g, AV_I32);
    av_set(g, r, av_int(g, AV_I32, 0));
    av_br(g, av_lt(g, x2, av_int(g, AV_I32, 0)), neg, done);
    av_place(g, neg);
    av_set(g, r, av_int(g, AV_I32, -1));
    av_jmp(g, done);
    av_place(g, done);
    av_ret(g, r);

Every path through a function must end in `av_ret`, a jump or
`av_unreachable`. Reaching the end of the function is an error.

### Structured control flow

`av_if`, `av_else`, `av_loop`, `av_next`, `av_switch`, `av_case` and
`av_default` open constructs; `av_end` closes the innermost one.
`av_break` leaves the innermost loop or switch, `av_continue` goes to the
innermost loop's step (from `av_next`) or, without one, its top.
`av_breakif` and `av_continueif` do so when a condition holds.

    // long sum(long *p, long n): the sum of p[0..n)
    av_fn *f = av_func(m, AV_S("sum"), AV_I64);
    av_val p = av_param(f, AV_PTR);
    av_val n = av_param(f, AV_I64);
    av_val s = av_var(f, AV_I64);
    av_val i = av_var(f, AV_I64);
    av_set(f, s, av_int(f, AV_I64, 0));
    av_set(f, i, av_int(f, AV_I64, 0));
    av_loop(f);
        av_breakif(f, av_ge(f, i, n));
        av_val x = av_load(f, AV_I64, av_index(f, p, AV_I64, i));
        av_set(f, s, av_add(f, s, x));
    av_next(f);
        av_set(f, i, av_add(f, i, av_int(f, AV_I64, 1)));
    av_end(f);
    av_ret(f, s);

Switch cases fall through as in C. Without `av_default`, a value that
matches no case leaves the switch.

    // int days(int month): days in a month of a common year
    av_fn *h  = av_func(m, AV_S("days"), AV_I32);
    av_val mo = av_param(h, AV_I32);
    av_val d  = av_var(h, AV_I32);
    av_set(h, d, av_int(h, AV_I32, 31));
    av_switch(h, mo);
        av_case(h, 4); av_case(h, 6); av_case(h, 9); av_case(h, 11);
            av_set(h, d, av_int(h, AV_I32, 30));
            av_break(h);
        av_case(h, 2);
            av_set(h, d, av_int(h, AV_I32, 28));
    av_end(h);
    av_ret(h, d);

Structured constructs are labels and jumps underneath, so raw labels and
jumps mix with them freely: a `goto` out of a loop is an `av_jmp`. A
construct left open is an error when the module is output.

## 3. Types and aggregates

Types are small integers (`av_type`). The built-in ones:

| type | C type | notes |
|---|---|---|
| `AV_I8`, `AV_U8` | `signed char`, `unsigned char` | int in registers |
| `AV_I16`, `AV_U16` | `short`, `unsigned short` | int in registers |
| `AV_I32`, `AV_I64` | `int`, `long` | signedness is the operation's |
| `AV_I128` | `__int128` | division through libgcc |
| `AV_PTR` | `void *` | mixes with `AV_I64` |
| `AV_F32`, `AV_F64` | `float`, `double` | |
| `AV_F80` | `long double` | x87; not on AArch64 |
| `AV_VALIST` | `va_list` | only in memory |
| `AV_VOID` | `void` | function results |

The small types behave as C's do: in registers they hold their value
promoted to `int`, arithmetic is done on that, and results wrap back into
the type. `AV_I32` and `AV_I64` have no sign; the operations choose one:
`av_div` or `av_udiv`, `av_lt` or `av_ult`, `av_cast` or `av_ucast`.
Operands of an operation have one type, except that `AV_PTR` and
`AV_I64` mix (an add or subtract then gives `AV_PTR`; `PTR - PTR` gives
`AV_I64`).

Aggregates have C's layout: `av_struct`, `av_union` and `av_array`
take field or element types, `av_opaque` is a size and alignment with no
fields, `av_aligned` raises an aggregate's alignment, `av_complex` is
C's `_Complex`. `av_sizeof`, `av_alignof` and `av_offsetof` report the
layout. Aggregate types belong to the module that made them.

A load of an aggregate type gives an aggregate value: a copy that can be
stored, passed, returned, or addressed with `av_addrof`. Aggregate
parameters are such values too. `av_field` and `av_index` compute
addresses of fields and elements; `av_copy` copies an object.

    // struct point { double x, y; };
    // struct point scale(struct point p, double k)
    av_type pt = av_struct(m, 2, (av_type[]){AV_F64, AV_F64});
    av_fn *f = av_func(m, AV_S("scale"), pt);
    av_val p = av_param(f, pt);
    av_val k = av_param(f, AV_F64);
    av_val q = av_local(f, pt);
    av_val pa = av_addrof(f, p);
    for (int i = 0; i < 2; i++) {
        av_val c = av_load(f, AV_F64, av_field(f, pa, pt, i));
        av_store(f, av_field(f, q, pt, i), av_mul(f, c, k));
    }
    av_ret(f, av_load(f, pt, q));

The function is called from C as `struct point scale(struct point,
double)`: anvil passes and returns aggregates as the target's C ABI does.

`av_vector` makes vector types (GNU C's `vector_size`). On x86-64 Linux
those of 16 and 32 bytes are values held in xmm or ymm registers, and
the arithmetic, comparison and conversion operations work on them lane
by lane; `av_splat`, `av_lane`, `av_setlane`, `av_shuffle`,
`av_select` and `av_x86` (one SSE or AVX instruction by name) are for
vectors only. On the other targets every vector is an aggregate.

## 4. Calls and varargs

`av_call(f, callee, ret, n, args)` calls any address: `av_sym(f, name)`
for a named function, or a pointer value for an indirect call. The
argument types are the types of the values passed. `AV_ARGS(a, b, ...)`
expands to the count and an array.

    // void show(struct point p): printf("%g %g\n", p.x, p.y)
    av_fn *g = av_func(m, AV_S("show"), AV_VOID);
    av_val gp = av_addrof(g, av_param(g, pt));
    av_val x = av_load(g, AV_F64, av_field(g, gp, pt, 0));
    av_val y = av_load(g, AV_F64, av_field(g, gp, pt, 1));
    av_call(g, av_sym(g, AV_S("printf")), AV_I32,
            AV_ARGS(av_string(g, AV_S("%g %g\n")), x, y));
    av_ret(g, AV_NONE);

anvil does not know a callee's parameters, so for a variadic callee pass
the arguments as C's default promotions leave them: `AV_F64` for a
float, `AV_I32` for the small integer types.

A function that takes `...` calls `av_variadic`. It reads its arguments
through a `va_list` in a slot: `av_vastart`, then `av_vaarg` with the
promoted type. `va_end` needs no call, and `va_copy` is `av_copy` of
`AV_VALIST`.

    // int vsum(int n, ...): the sum of n int arguments
    av_fn *h = av_func(m, AV_S("vsum"), AV_I32);
    av_val n = av_param(h, AV_I32);
    av_variadic(h);
    av_val ap = av_local(h, AV_VALIST);
    av_vastart(h, ap);
    av_val s = av_var(h, AV_I32);
    av_set(h, s, av_int(h, AV_I32, 0));
    av_loop(h);
        av_breakif(h, av_le(h, n, av_int(h, AV_I32, 0)));
        av_set(h, s, av_add(h, s, av_vaarg(h, AV_I32, ap)));
        av_set(h, n, av_sub(h, n, av_int(h, AV_I32, 1)));
    av_end(h);
    av_ret(h, s);

GNU C's nested functions take a static chain: the callee reads it with
`av_chain`, the caller passes it with `av_callc`. It travels in r10 (x18
on AArch64), as gcc passes it.

At optimization level 2 a call whose result is returned at once becomes
a jump (a tail call) when the caller has no stack objects.

## 5. Data and symbols

Symbols are named by strings. A name used but not defined in the module
is external: the linker resolves it, or the JIT's resolver does.

`av_global` defines data, built item by item with no padding between
items: `av_dint`, `av_dfloat`, `av_dfloat80`, `av_dbytes`, `av_dzero`
and `av_daddr` (the address of a symbol plus an addend, resolved by
relocation). `av_dalign` sets the alignment (8 by default).

    // static const char *const names[] = {"zero", "one", 0};
    av_data *z = av_global(m, AV_S("zero_s"), AV_STATIC | AV_RDONLY);
    av_dbytes(z, "zero", 5);
    av_data *o = av_global(m, AV_S("one_s"), AV_STATIC | AV_RDONLY);
    av_dbytes(o, "one", 4);
    av_data *t = av_global(m, AV_S("names"), AV_STATIC | AV_RDONLY);
    av_daddr(t, AV_S("zero_s"), 0);
    av_daddr(t, AV_S("one_s"), 0);
    av_dzero(t, 8);
    // int counter = 41; and int next(void) { return ++counter; }
    av_data *c = av_global(m, AV_S("counter"), 0);
    av_dalign(c, 4);
    av_dint(c, AV_I32, 41);
    av_fn *nx = av_func(m, AV_S("next"), AV_I32);
    av_val cp = av_sym(nx, AV_S("counter"));
    av_val v = av_add(nx, av_load(nx, AV_I32, cp), av_int(nx, AV_I32, 1));
    av_store(nx, cp, v);
    av_ret(nx, v);

Data that is all zeros goes to `.bss`, read-only data to `.rodata`, the
rest to `.data`.

Symbol flags (`av_global`'s flags, or `av_symflags` for any symbol):
`AV_STATIC` (local to the module), `AV_WEAK`, `AV_RDONLY`, `AV_TLS`
(thread-local data), `AV_NOINLINE` and `AV_INLINE` (functions).
`av_symflags` replaces a symbol's flags; it works before or after the
definition.

Thread-local data is reached through `av_sym` like any other: the
address is the current thread's copy.

    // _Thread_local long hits; long hit(void) { return ++hits; }
    av_data *ht = av_global(m, AV_S("hits"), AV_TLS);
    av_dint(ht, AV_I64, 0);
    av_fn *hit = av_func(m, AV_S("hit"), AV_I64);
    av_val hp = av_sym(hit, AV_S("hits"));   // this thread's hits
    av_val hv = av_add(hit, av_load(hit, AV_I64, hp), av_int(hit, AV_I64, 1));
    av_store(hit, hp, hv);
    av_ret(hit, hv);

`av_symsection` puts data in a named section. The linker defines
`__start_X` and `__stop_X` for a section named X. Constructors and
destructors are entries in `.init_array` and `.fini_array`:

    // static int ready; __attribute__((constructor)) static void init(void)
    av_data *rd = av_global(m, AV_S("ready"), AV_STATIC);
    av_dalign(rd, 4);
    av_dint(rd, AV_I32, 0);
    av_fn *init = av_func(m, AV_S("init"), AV_VOID);
    av_symflags(m, AV_S("init"), AV_STATIC);
    av_store(init, av_sym(init, AV_S("ready")), av_int(init, AV_I32, 1));
    av_ret(init, AV_NONE);
    av_data *ct = av_global(m, AV_S("init_entry"), AV_STATIC);
    av_symsection(m, AV_S("init_entry"), AV_S(".init_array"));
    av_daddr(ct, AV_S("init"), 0);

`av_alias` defines a second name for a function or data, as GNU C's
`alias` attribute.

## 6. The optimizer

`av_optlevel(m, level)` sets the level for the next output.

- Level 0 (the default) compiles fastest; the code is about what
  `gcc -O0` makes.
- Level 1 works on SSA form: scalar replacement of slots, sparse
  conditional constant propagation, copy propagation, known bits,
  if-conversion to conditional moves, value numbering that merges loads
  and forwards stores, loop-invariant code motion and promotion of loop
  memory to registers, dead code removal, and inlining of small and
  `AV_INLINE` functions. The code generator threads jumps, rotates
  loops, lays out jump tables, folds loads into operations, divides by
  constants with multiplications, and allocates registers by linear scan
  with live-range splitting.
- Level 2 also inlines larger functions and static functions called
  once, makes tail calls, duplicates small blocks that end in a jump
  table (interpreter dispatch), and leaves out the frame pointer when the
  module has no debug information.

Functions are optimized callees first, so what is inlined is already
optimized. `AV_NOINLINE` keeps a function from being inlined at any
level. Functions that are variadic or use inline assembly, `av_alloca`
or a static chain are never inlined.

What the front end knows helps:

- Alias classes. `av_loadc` and `av_storec` take a class from 1 to 255;
  accesses of two different nonzero classes never touch the same memory
  (C's effective type rule). Class 0 may overlap anything.
- Volatile accesses (`av_vload`, `av_vstore`) are never removed, merged
  or moved. Atomics neither.
- `av_cold` marks the current block as rarely run; optimized code lays
  it out after the rest of the function.
- `av_cpu` names the CPU features the code may use beyond SSE2 (popcnt,
  SSE4.1, LZCNT, BMI2, AVX, AVX2, FMA and others). Without them,
  operations such as `av_popcount` and `av_floor` are made of other
  instructions or libm calls. `av_hostcpu` gives this machine's.

Overflow-checked arithmetic gives a result and a flag; a branch on the
flag right after is one `jo` or `jc`:

    // int checked_mul(int a, int b): a*b, or -1 when it overflows
    av_fn *cm = av_func(m, AV_S("checked_mul"), AV_I32);
    av_val ca = av_param(cm, AV_I32), cb = av_param(cm, AV_I32);
    av_val ovf;
    av_val prod = av_mulo(cm, ca, cb, &ovf);
    av_if(cm, ovf);
        av_cold(cm);
        av_ret(cm, av_int(cm, AV_I32, -1));
    av_end(cm);
    av_ret(cm, prod);

## 7. Targets

`av_target(m, t)` picks the machine. Set it first, before making types or
functions: type sizes depend on it, and vectors are values on one target
and aggregates on the others.

    av_module *m = av_new(&a);
    av_target(m, targets[k]);   // first, before types and functions
    av_optlevel(m, 2);
    av_fn *f = av_func(m, AV_S("add3"), AV_I64);
    av_val x = av_param(f, AV_I64);
    av_ret(f, av_add(f, x, av_int(f, AV_I64, 3)));
    av_str obj = av_object(&a, m);

The IR, the optimizer and the register allocator are shared; each target
has its own code generator, calling convention and object format.

### x86-64 Linux (`AV_X86_64`, the default)

The System V ABI, ELF objects, executables (static or dynamic), shared
libraries and the JIT. Everything in the API works here: inline
assembly, `AV_F80` on the x87, vector values and `av_x86`, `av_listing`.
No AVX-512 (64-byte vectors are aggregates) and no MMX.

### AArch64 Linux (`AV_AARCH64`)

AAPCS64: floats and homogeneous float aggregates in v0-v7, structures
over 16 bytes by reference, the result address in x8, the static chain in
x18, Linux's five-field `va_list` (32 bytes). Thread-locals by local or
initial exec through `tpidr_el0`; atomics as LDAXR/STLXR loops, LDAR and
STLR. ELF objects and static executables.

Limits: no JIT (it runs x86-64 code), no dynamic linking or shared
libraries, no inline assembly, no `AV_F80` (AArch64's `long double` is
IEEE quad), no vector values or `av_x86`, no `av_listing`, no
constructors run by anvil's own `_start`, and conditional branches reach
only a function's first megabyte (a larger function is an error).

### x86-64 Windows (`AV_X86_64_WIN`)

The Win64 ABI as mingw-w64's gcc has it: four register arguments by
position, 32 bytes of shadow space, aggregates of 1, 2, 4 or 8 bytes in
registers and the rest by reference to a copy, `long double` (x87) and
`__int128` by reference, floats in both kinds of register for variadic
callees, `va_list` a `char *`. Prologues Windows can unwind, stack probes
past a page, thread-locals through the TEB and `_tls_index`. COFF objects
with `.pdata`/`.xdata`, and PE32+ executables and DLLs from the PE
linker.

Limits: no JIT, no vector values or `av_x86`, no `av_listing`, no debug
information in anvil's own executables (COFF objects carry DWARF for
mingw's ld), data in DLLs only through `__imp_` pointers, destructors run
when `main` returns (not from `exit`), console programs only, and the
module's own exports only in DLLs.

### WebAssembly (`AV_WASM32`)

WebAssembly with 32-bit memory, the C ABI clang has for wasm32: `PTR` is
4 bytes (as are `av_daddr`'s addresses) and `va_list` a pointer; `I64`
and `F64` are aligned to 8. `#if ANVIL_HAS_WASM32` tells a front end the
target exists. Values are WebAssembly locals (`I8` to `I32` and `PTR` an
i32, kept normalized; `I64` an i64), control flow becomes structured
blocks and loops, and an irreducible function becomes a loop over a
`br_table`. Stack objects live in linear memory below the
`__stack_pointer` global. Aggregates are passed by reference to a copy
(a struct of one scalar member as that scalar) and returned through a
hidden pointer. An `I128` is passed as two `i64` (low half first) and
returned through the hidden pointer, as clang does; a struct holding only
an `I128` is not supported as a parameter or result there. Variadic arguments are passed in a memory buffer, so a
call to a variadic function needs its named parameter count: `av_callv`,
or the callee's `av_func` or `av_extern`.

WebAssembly imports every function it calls by type, and must know an
address is a function's: `av_extern(m, name, ret, n, params, variadic)`
declares an external function. `av_wasmimport(m, name, module, field)`
imports one from a given module (default `env`, its own name), such as
WASI's `fd_write`. `av_wasmexport(m, name, as)` exports a function under
a name of its choice.

`av_object` writes a relocatable object for `wasm-ld` (the WASI SDK's
linker), with exported functions marked so wasm-ld keeps and exports
them. Linked with wasi-libc's `crt1-command.o`, C's `main` must be named
as clang names it: `__main_argc_argv` (taking `argc` and `argv`) or
`__main_void`. `av_link` writes a whole module: data from address 1024, a 1 MiB
stack (`wasmstack` in `av_linkopts` sizes it), then the heap. It links
the module with the relocatable objects in `objs` (from `av_object`,
avcc `-c` or clang `-c`) and archives of them, as wasm-ld does: symbols
resolved across them all, data and the function table merged, archive
members (wasi-libc's `libc.a`, say) pulled in as they define what is
still undefined, tags (setjmp's) included. Objects with thread-local
data or position-independent code need wasm-ld. It exports
the memory (`wasmmaxpages` caps its growth), the function table as
`__indirect_function_table` (a function's address is its index there,
so the host calls it with `table.get(p)(...)`), the entry, and has a
`name` section. Its own `_start` calls `__wasm_call_ctors` (which the
linker makes to run every object's constructors, by priority), gets the
arguments through WASI and calls `main` (the module's, or an object's
`main` or `__main_argc_argv`), then `proc_exit`; destructors are
registered with `atexit`. An object defining `_start` (wasi-libc's
`crt1-command.o`) replaces it. `shared` makes a library: the global
functions of the module and `objs` exported (clang hides its symbols
unless `-fvisibility=default`; archive members' only if marked
exported), no entry, and `_initialize` to run the constructors (call it
first). `av_wasmexport`'s names are exported either way. Undefined
functions are imports, from `env` unless an object names another
module; undefined weak ones are null, and calling them traps, as with
wasm-ld. Like wasm-ld's `--gc-sections`, `av_link` leaves out what is
unused: it keeps the entry, the exports, the constructors, no-strip
symbols, retained and named sections, and what they refer to, so a
library on wasi-libc that never calls WASI imports nothing.

For an allocator of its own, a front end needs no import:
`av_wmemsize(f)` and `av_wmemgrow(f, pages)` are memory.size and
memory.grow, and `av_link` defines `__heap_base` (the heap's start, above
the stack), `__heap_end` (the initial memory's end) and `__data_end`, as
wasm-ld does. A static chain (`av_chain`, `av_callc`) is passed as a last
`i32` parameter.

setjmp and longjmp, called by those names, are lowered as clang's
`-mllvm -wasm-enable-sjlj` does it, with the exception handling proposal
(`try_table`, exnref: node 22 and later, wasmtime with `-W exceptions`).
setjmp records its site in the `jmp_buf` through wasi-libc's
`__wasm_setjmp`, longjmp throws the `__c_longjmp` tag, and the function
that called setjmp catches it and resumes after that site. Locals keep
their latest values, as volatile ones do. Such code needs wasi-libc's
`libsetjmp.a`, linked by `av_link` or by `wasm-ld` with `-lsetjmp`.

Limits: no JIT, no `AV_F80`, no inline assembly, no vector values or
`av_x86`, no `av_listing`; thread-locals are ordinary data (one
thread). avcc's `long double` is `double` on wasm32 (clang's is
IEEE quad): they disagree on it across a call.

## 8. Objects

`av_object(arena, m)` returns a relocatable object: ELF for the Linux
targets, COFF for Windows. It goes to the system linker with the C code
it calls and is called by (`examples/point.c`).

`av_pic(m, 1)` makes position-independent code for shared libraries, as
`gcc -fPIC`: global symbols defined in the module are reached through
the GOT so they can be interposed, and thread-locals by initial exec.

`av_listing(arena, m, obj)` turns an ELF object (the module's own when
`obj` is a null string, or one from gcc) into GNU assembler source that
`as` assembles back to the same object. Each instruction is its bytes
with its AT&T text in a comment. It needs the module's target to be
x86-64 Linux.

    .byte 0x48,0x83,0xc7,0x03                      # add $0x3,%rdi
    .byte 0x48,0x89,0xf8                           # mov %rdi,%rax
    .byte 0xc3                                     # ret

`av_dump` prints the module's functions and data in a readable form, for
debugging; it runs even when the module has errors.

## 9. The linkers

`av_link(arena, m, opts)` links the module, with any objects and
archives in `opts->objs`, into an executable or a shared library. `opts`
may be null.

### ELF

Without imports the result is a static executable. Symbols still
undefined after the objects and archives are imported from shared
libraries: `libc.so.6`, or the `libs` given (their DT_NEEDED names).
Executables load at 0x400000. Unless `entry` is given, a built-in
`_start` calls `main(argc, argv, envp)` and exits with its result,
through `__libc_start_main` when the executable is dynamic.

    av_module *m3 = av_new(&a);
    av_fn *mainf = av_func(m3, AV_S("main"), AV_I32);
    av_ret(mainf, av_int(mainf, AV_I32, 42));
    av_linkopts lo = {0};
    lo.nodynamic = 1;   // undefined symbols are errors
    av_str exe = av_link(&a, m3, &lo);
    if (!exe.data || !av_writefile("answer", exe, 1)) return av_printerrors(m3);

The other options:

- `libbytes`: the libraries' contents, one per `libs` entry. With them,
  every strong import must be defined by one, else it is an undefined
  reference as with ld; data that gcc's code reaches without the GOT is
  copied into the executable, and function addresses are PLT entries.
- `alsobytes`: more libraries that define symbols but are not DT_NEEDED
  (the dynamic loader, `libgcc_s`).
- `asneeded`: with `libbytes`, leave out the libraries that define no
  import (`ld --as-needed`).
- `nodynamic`: static only; anything undefined is an error.
- `interp`: the dynamic loader, `/lib64/ld-linux-x86-64.so.2` by default.
- `shared` and `soname`: a shared library, position-independent, at base
  0, exporting the global symbols it defines.

The linker reads objects made by gcc and clang, pulls members from `.a`
archives, writes `.eh_frame_hdr`, and links static executables against
glibc's `libc.a` (IFUNCs through IRELATIVE relocations, static TLS). For
AArch64 it makes static executables only, with a `_start` that also sets
up thread-local storage.

### PE

For `AV_X86_64_WIN`, `objs` are COFF objects, archives (static libraries
and import libraries, such as mingw's `libkernel32.a` and `libmsvcrt.a`)
and DLLs, whose exports become importable. A function from a DLL is
called through a thunk the linker makes; data from a DLL only through
`__imp_NAME`. What is still undefined is imported from `libs[0]` (a DLL
name), else it is an error. The built-in entry gets `argc` and `argv`
from the C library's `__getmainargs`, runs the constructors, calls `main`,
the destructors, then `exit`. `shared` makes a DLL. Images are
relocatable, at 0x140000000 (DLLs at 0x180000000).

## 10. The JIT

`av_jit_new(arena, m, resolve, ctx)` compiles the module and loads it
into memory mapped with `mmap`; `av_jit_objs` loads ELF objects and
archives (from gcc, say) with it. `av_jit_fn` and `av_jit_sym` look up
code and data. Names the image does not define go to the resolver,
`dlsym` over the program and its libraries by default.

    static void *resolve(void *ctx, av_str name)
    {
        (void)ctx;
        if (name.len == 5 && !memcmp(name.data, "twice", 5))
            return (void *)twice;
        return 0;
    }

    av_module *m4 = av_new(&a);
    av_hostthreads(m4, 0);
    av_fn *h = av_func(m4, AV_S("quad"), AV_I64);
    av_val y = av_param(h, AV_I64);
    av_val t = av_call(h, av_sym(h, AV_S("twice")), AV_I64, AV_ARGS(y));
    av_ret(h, av_call(h, av_sym(h, AV_S("twice")), AV_I64, AV_ARGS(t)));
    av_jit *j = av_jit_new(&a, m4, resolve, 0);

The JIT runs no constructors by itself. `av_jit_ctors(j, 0)` runs
`.preinit_array` and `.init_array`, `av_jit_ctors(j, 1)` the destructors
in reverse.

Thread-locals of JIT code get a block per thread, made on first use and
freed at thread exit; the host's extern thread-locals work too. Objects
given to `av_jit_objs` reach theirs by general or local dynamic access
(gcc's and clang's `-fPIC` objects call `__tls_get_addr`, which the JIT
serves for them); local or initial exec access in an object (no
`-fPIC`, or avcc's `-fPIC`) is an error, as it needs a fixed place in
static TLS. Unwind
information is registered, so backtraces and exceptions cross JIT code,
and debug information goes to gdb through its JIT interface.
`av_jit_free` unregisters all that and unmaps the code; the memory taken
from the arena stays the arena's.

The JIT runs x86-64 Linux code only. It does not take IFUNCs or general
dynamic thread-locals from gcc objects, and code that reaches shared
library data without the GOT (gcc's default objects) only if the data is
within 2 GB of the JIT's memory; `-fPIC` objects always load.

To manage the memory yourself, use `av_image_new`, `av_image_size`,
`av_image_textsize`, `av_image_place` and `av_image_sym`, which the JIT
is built on: map the size given, place the image there, then make the
first `textsize` bytes executable.

## 11. Threads

Each module is independent. Different threads may build and output
different modules at once, each with its own arena; one module must not
be used by two threads at once. anvil writes no global state while
compiling.

One module's output can also use several threads. `av_threads` takes a
set of callbacks (run jobs on n workers, a lock, a condition variable);
`av_hostthreads(m, n)` sets them up on pthreads, with n threads or, for
0, one per processor. Functions are optimized in an order that keeps
inlining what it is on one thread, and generated into separate fragments
joined in function order, so the output is byte for byte what one thread
makes. The workers take blocks of 256 KB from the output arena under the
lock, so that arena should be able to grow.

Code generation stays on one thread for AArch64, and for modules with
thread-locals going to the JIT or to Windows; optimization still runs on
the workers there.

## 12. The hosted layer and use without libc

The core does no I/O and allocates only from arenas the caller gives it.
`ANVIL_HOSTED` adds what needs an operating system:

- `av_newarena`: a growable arena backed by `malloc`;
- `av_writefile` and `av_readfile`;
- the JIT (`mmap`, `mprotect`, `dlsym`, pthread keys, the unwinder's
  `__register_frame`);
- `av_hostcpu` and `av_hostthreads`;
- `av_printerrors`, which prints the errors to stderr.

Without `ANVIL_HOSTED`, anvil includes `<stddef.h>`, `<stdint.h>`,
`<stdarg.h>` and `<setjmp.h>`, and calls only `setjmp` and `longjmp`
(it unwinds to the API entry point with them when an arena runs out).
The program supplies the arena, a fixed block or one with `grow` and
`drop` hooks, and does its own I/O with the bytes `av_object` or
`av_link` return. Compilers also emit calls to `memcpy` and `memset`
(and `__stack_chk_fail` with stack protection), so provide those.

    static char big[1 << 22];

    av_arena fixed = {big, big + sizeof big};   // no grow: one block
    av_module *m2 = av_new(&fixed);
    av_fn *g = av_func(m2, AV_S("answer"), AV_I32);
    av_ret(g, av_int(g, AV_I32, 42));
    av_mark mk = av_save(&fixed);
    av_str obj = av_object(&fixed, m2);
    // ... write obj somewhere ...
    av_reset(&fixed, mk);   // the object's memory is free again

## 13. Debug information

`av_srcfile(m, path)` names the source file for the locations that
follow; a module may have any number of files. `av_loc(f, line, col)`
sets the location of the instructions after it; the first one in a
function is its declaration line. A module with no `av_srcfile` gets no
debug information.

With it, objects and executables carry DWARF: line tables, functions,
and variables named with `av_name`. At optimization levels 1 and 2,
variables kept in registers have location lists, so gdb shows them in
optimized code. Variables of inlined functions have no locations (there
are no inlined-subroutine entries). Level 2 keeps the frame pointer when
there is debug information.

Values show as their anvil type unless given a debug type. The optional
debug type API describes C's types: `av_dt_scalar` (a named scalar),
`av_dt_pointer`, `av_dt_array`, `av_dt_record` with `av_dt_field` (made
empty first, so records can point to themselves), `av_dt_typedef`; then
`av_dt_value` for a named value, `av_dt_return` for a function's result
and `av_dt_global` for a global variable.

`examples/hello.c` sets locations and names; the executable it writes
can be stepped through in gdb. JIT code registers its debug information
with gdb as it loads. On Windows, COFF objects carry DWARF for mingw's
ld; anvil's PE linker writes none.

## 14. Error handling

API calls do not crash on bad input and do not abort. Each call checks
its arguments; a bad one records an error and returns something harmless
(a dummy value of a fitting type, `AV_I8` for a type, a function or data
object detached from the module), so building can go on and report more.

    av_fn *f = av_func(m, AV_S("bad"), AV_I32);
    av_val x = av_param(f, AV_I32);
    av_ret(f, av_add(f, x, av_float(f, AV_F64, 1)));   // i32 + f64
    for (av_error *e = av_errors(m); e; e = e->next) {
        printf("%.*s\n", (int)e->msg.len, e->msg.data);
    }

prints

    bad: @0, #0: add: type mismatch, i32 and f64

Each `av_error` has the whole message and its parts: the function, the
block (label number), the instruction number and the source line from
`av_loc`. Some errors are found only at output: a construct never closed,
a function whose end is reachable, a static symbol used but never
defined, an alias of an undefined symbol, an instruction the inline
assembler does not know, an operation the target lacks.

`av_object`, `av_link`, `av_image_new` and the JIT do not run while the
module has errors, and return null when they find new ones. Error
messages may change between versions; the fields will not.

## 15. Arenas

Everything is allocated from arenas (`av_arena`): `[beg, end)` is the
free space. A plain arena is one fixed block. With a `grow` hook it
expands: `grow(ctx, &size)` returns a new block of at least `size` bytes
and stores the block's real size back. Blocks are chained, never moved,
so pointers stay valid. `drop(ctx, block, size)` gives a block back.

A module allocates from its arena for as long as it lives. Output
functions allocate from the arena they are given, which may be another.
A pattern that keeps memory flat when outputting often is a second arena
for output, reset after each use:

    av_mark mk = av_save(&out);
    av_str obj = av_object(&out, m);
    // ... use obj ...
    av_reset(&out, mk);

`av_reset` frees everything allocated since `av_save`, whole grown
blocks included; `av_freechain` gives every grown block back. When an
arena runs out, the call that needed memory fails cleanly: building
calls add one "out of memory" error and the module ignores later calls;
an output call returns null and adds the same error, after which the
module cannot be output again.

## 16. Coverage for fuzzers

`av_coverage` instruments a module for coverage-guided fuzzers the way
clang's `-fsanitize-coverage=` does (LLVM's SanitizerCoverage): the same
hook functions, section names and constructor, so libFuzzer's and
AFL++'s runtimes take anvil's objects as they take clang's. The kinds are
bits:

    av_coverage(m, AV_COV_COUNTERS | AV_COV_PCTABLE | AV_COV_CMP | AV_COV_INDIR);  // libFuzzer
    av_coverage(m, AV_COV_GUARD | AV_COV_CMP);                                     // AFL++

What goes in, after optimization (so the optimizer sees none of it):

- Edges. An edge from a branch or switch to a block that has other
  predecessors gets a block of its own (at the function's end), then
  every block counts its runs: a byte in `__sancov_cntrs` incremented in
  place (`AV_COV_COUNTERS`), or a call
  `__sanitizer_cov_trace_pc_guard(&guard)` with 32-bit guards in
  `__sancov_guards` (`AV_COV_GUARD`), or both. Blocks that only reach
  `av_unreachable` count nothing.
- `AV_COV_PCTABLE`: a (pc, flags) pair per counter in `__sancov_pcs`, the
  address of the block's code, flags 1 at a function's entry. Code
  generation records where each block's counter landed.
- `AV_COV_CMP`: `__sanitizer_cov_trace_cmp1/2/4/8(a, b)` before integer
  comparisons (`const_cmp` with the constant first when there is one),
  `__sanitizer_cov_trace_switch(v, cases)` before switches (not a
  dispatch, a switch whose default is unreachable, as avcc makes
  computed goto: LLVM's `indirectbr` has no hook either);
  `AV_COV_DIV`, `AV_COV_GEP` and `AV_COV_INDIR` add the division,
  address arithmetic and indirect call hooks.
- A constructor, `sancov.module_ctor`, at priority 2
  (`.init_array.2`), hands the runtime each section's bounds
  (`__start___sancov_cntrs` and so on, hidden, defined by the linker):
  `__sanitizer_cov_8bit_counters_init`, `__sanitizer_cov_pcs_init`,
  `__sanitizer_cov_trace_pc_guard_init`. Every object's constructor
  passes the whole linked range; the runtimes take the first call and
  ignore repeats, as with clang's objects.

The counters section is aligned to 1 and the pc-table to 8, so the
counters of many objects run on from each other and pair with the
pc-table entry for entry, as libFuzzer requires. The instrumentation is
made once per function, however often the module is output; functions
added after an output get counters of their own at the next. ELF only:
x86-64 and AArch64 Linux objects and executables (on AArch64 anvil's own
`_start` runs no constructors: link with a C library's start files).
Windows, WebAssembly and the JIT are errors.

avcc takes clang's flags: `-fsanitize=fuzzer` instruments as clang does
(8-bit counters, pc-table, trace-cmp, indirect calls) and links libFuzzer
and its interceptors (memcmp, strcmp and the like) from clang's runtime
directory (`clang --print-runtime-dir`, or `AVCC_FUZZER`), with the C++
library; `-fsanitize=fuzzer-no-link` only instruments;
`-fsanitize-coverage=trace-pc-guard,inline-8bit-counters,pc-table,trace-cmp,trace-div,trace-gep,indirect-calls`
picks kinds (`-fno-sanitize-coverage=` takes them away). A libFuzzer
target:

    avcc -O2 -fsanitize=fuzzer -o fuzz target.c     # target.c: LLVMFuzzerTestOneInput
    ./fuzz corpus/

For AFL++, guards and comparisons with its runtime linked in, and CmpLog
on the same binary:

    avcc -O2 -fsanitize-coverage=trace-pc-guard,trace-cmp -o prog prog.c /usr/lib/afl/afl-compiler-rt.o
    afl-fuzz -i in -o out -c ./prog -- ./prog @@

(`/usr/lib/afl/libAFLDriver.a` gives an `LLVMFuzzerTestOneInput` target
a `main` for afl-fuzz.) `tests/fuzzcov.sh` builds a target with nested
magic bytes and a 32-bit compare both ways and checks that each fuzzer
finds the crash, and that the uninstrumented build is not found in the
same time; it also runs the language tests with every kind on and a
stand-in runtime (`tests/covrt.c`) that checks what the hooks are given.
