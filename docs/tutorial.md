# anvil in an hour

This is a first walk through anvil's API: a function built and run, then
the pieces a small compiler needs. `docs/guide.md` covers each topic in
full and `anvil.h` documents every call. Every snippet here was compiled
and run; `tests/api.c` checks most of them.

## Setting up

anvil is the one file `anvil.h`. It is large, so compile its
implementation once, in a file of its own:

    // anvil.c
    #define ANVIL_IMPLEMENTATION
    #define ANVIL_HOSTED
    #include "anvil.h"

    cc -O2 -c anvil.c
    cc -o prog prog.c anvil.o -lm

Your own files define `ANVIL_HOSTED` (for the JIT, file I/O and the
malloc-backed arena) and include `anvil.h`.

## A function, run in process

Everything lives in an arena. A module holds functions and data; a
function is built by calls in order, as if writing it out, and each call
that computes something returns an `av_val`, a handle to the value.

    av_arena   a = av_newarena(1 << 20);
    av_module *m = av_new(&a);

    // long add3(long x) { return x + 3; }
    av_fn *f = av_func(m, AV_S("add3"), AV_I64);
    av_val x = av_param(f, AV_I64);
    av_ret(f, av_add(f, x, av_i64(f, 3)));

    av_jit *j = av_jit_new(&a, m, 0, 0);
    if (!j) return av_printerrors(m);
    long (*add3)(long) = (long (*)(long))av_jit_fn(j, AV_S("add3"));
    printf("%ld\n", add3(4));   // 7

Names are `av_str`s: `AV_S("...")` for a literal, `av_cstr(p)` for a C
string. The whole compilation happens in `av_jit_new`; the calls before
it only record the function.

## Types and constants

Types are C's: `AV_I8` to `AV_I64` (`AV_U8` and `AV_U16` unsigned),
`AV_PTR`, `AV_F32`, `AV_F64`. There are no implicit conversions: both
sides of `av_add` have one type (except that `AV_PTR` and `AV_I64` mix),
and `av_cast` converts. A constant has the type it is made with:
`av_i32(f, 1)`, `av_i64(f, 1)`, `av_f64(f, 0.5)`, `av_null(f)`, or
`av_int(f, AV_U8, 1)` for the others.

`AV_I32` and `AV_I64` have no sign; the operation chooses one: `av_div`
or `av_udiv`, `av_lt` or `av_ult`, `av_cast` or `av_ucast`.
Comparisons give an `AV_I32` 0 or 1.

## Variables and control flow

A variable (`av_var`) can be assigned any number of times, from
anywhere; parameters are variables too. There are no phis to write: the
optimizer makes SSA form itself. Control flow is structured, with each
construct closed by `av_end`:

    // long fact(long n)
    av_fn *f = av_func(m, AV_S("fact"), AV_I64);
    av_val n = av_param(f, AV_I64);
    av_val r = av_var(f, AV_I64);
    av_set(f, r, av_i64(f, 1));
    av_loop(f);
        av_breakif(f, av_le(f, n, av_i64(f, 1)));
        av_set(f, r, av_mul(f, r, n));
        av_set(f, n, av_sub(f, n, av_i64(f, 1)));
    av_end(f);
    av_ret(f, r);

`av_if(f, c)`, `av_else(f)` and `av_end(f)` make an if; `av_loop`
repeats until `av_break` or `av_breakif`; `av_switch` and `av_case` make
a C switch. Labels and jumps (`av_newlabel`, `av_place`, `av_jmp`,
`av_br`) mix in freely, for `goto`.

## Calling C

`av_callsym` calls a function by name: one in the module, or one the JIT
finds in the program (with `dlsym`), or the linker in a library.
`av_string` makes a string constant. Arguments are passed as C passes
them; for a variadic function such as `printf`, pass them as C's
promotions leave them (`AV_F64` for a float, `AV_I32` for a char).

    // void hello(long n) { printf("hello %ld\n", n); }
    av_fn *f = av_func(m, AV_S("hello"), AV_VOID);
    av_val n = av_param(f, AV_I64);
    av_val fmt = av_string(f, AV_S("hello %ld\n"));
    av_callsym(f, AV_S("printf"), AV_I32, AV_ARGS(fmt, n));
    av_ret(f, AV_NONE);

`AV_ARGS(a, b, ...)` expands to a count and an array. To call through a
pointer, `av_call` takes any address as the callee.

## Memory and structs

`av_local` makes a stack object and returns its address. Loads and
stores name their type. Structs have C's layout; `av_field` gives a
field's address, `av_index` an array element's.

    // struct point { double x, y; };
    // double norm2(struct point p) { return p.x * p.x + p.y * p.y; }
    av_type point = av_struct(m, 2, (av_type[]){AV_F64, AV_F64});
    av_fn *f = av_func(m, AV_S("norm2"), AV_F64);
    av_val p = av_addrof(f, av_param(f, point));
    av_val x = av_load(f, AV_F64, av_field(f, p, point, 0));
    av_val y = av_load(f, AV_F64, av_field(f, p, point, 1));
    av_ret(f, av_add(f, av_mul(f, x, x), av_mul(f, y, y)));

Structs are passed and returned by value as C does: a struct parameter
is a value (`av_addrof` gives its address), and `av_load` of a struct
type gives a value to pass, return or store.

## Seeing what you built

`av_printdump(m)` writes the module to stderr, one instruction a line:
`%` values, `@` blocks, `#` instruction numbers.

    function i64 $fact(i64 %1)
    @0:
      #0  %2 =i64 copy 1
    @1:
      #2  %5 =i32 le i64 %1, 1
      #3  br %5, @2, @4
    ...

`av_name(f, v, AV_S("n"))` names a value there (`%n.1`) and in gdb.

## When something is wrong

A bad call does not crash. It records an error and returns a harmless
value, so building goes on; the output calls then refuse to run and
`av_printerrors` prints every error:

    av_fn *f = av_func(m, AV_S("bad"), AV_I32);
    av_val x = av_param(f, AV_I32);
    av_ret(f, av_add(f, x, av_f64(f, 1)));

    anvil: bad: @0, #0: add: type mismatch, i32 and f64

The message names the function, the block (`@0`) and instruction
(`#0`) as `av_printdump` numbers them, and the source line when there
is one (`av_loc`).

## Other outputs

The same module can go to:

- `av_object(&a, m)`: an ELF object for `cc` or `ld` (`examples/point.c`);
- `av_link(&a, m, 0)`: an executable, dynamically linked against libc
  when it calls into it (`examples/hello.c`, `examples/mini.c`);
- `av_jit_new`: memory, as above.

`av_writefile` writes the result. `av_optlevel(m, 1)` or `2` optimizes;
`av_srcfile` and `av_loc` add debug information, so gdb steps through
the code by your source's lines (`examples/mini.c` does).

## Where next

- `examples/`: an expression JIT (`calc.c`), a brainfuck JIT (`bf.c`), a
  small language compiled to executables (`mini.c`).
- `docs/guide.md`: each topic in full: types and aggregates, calls and
  varargs, data and symbols, the optimizer, targets, the linkers, the
  JIT, threads, debug information, arenas.
- `anvil.h`: the reference.
