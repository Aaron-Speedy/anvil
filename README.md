# anvil

anvil is a compiler back end in one C file. You build functions through a
small API and get x86-64 machine code out of it in three ways: run it in
process, write an ELF object for the system linker, or link an executable
with its own linker. It targets Linux and the System V ABI, so the code it
makes calls C and is called by C, structs and varargs included. Give it
source locations and gdb can step through the result.

There is no text IR to print and parse back. Values are handles,
variables can be assigned any number of times, and control flow is
either structured (if, loop, switch) or plain labels and jumps. The
optimizer builds SSA form internally; the API never shows it.

It's written in C99, allocates only from arenas you give it, and needs
nothing from libc in the core. The API is documented in `anvil.h`.

## Example

```c
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "anvil.h"

int main(void)
{
    av_arena   a = av_newarena(1 << 20);
    av_module *m = av_new(&a);

    av_fn *f = av_func(m, AV_S("fact"), AV_I64);
    av_val n = av_param(f, AV_I64);
    av_val r = av_var(f, AV_I64);
    av_set(f, r, av_int(f, AV_I64, 1));
    av_loop(f);
        av_breakif(f, av_le(f, n, av_int(f, AV_I64, 1)));
        av_set(f, r, av_mul(f, r, n));
        av_set(f, n, av_sub(f, n, av_int(f, AV_I64, 1)));
    av_end(f);
    av_ret(f, r);

    av_jit *j = av_jit_new(&a, m, 0, 0);
    long (*fact)(long) = (long (*)(long))av_jit_fn(j, AV_S("fact"));
    return fact(5) != 120;
}
```

The same module could instead go to `av_object` (an ELF `.o`) or to
`av_link` (an executable, static, or dynamic against libc when it calls
into libc). `examples/` has one of each.

Mistakes in API use don't crash. Each call is checked, and a bad one
leaves an error naming the function, block, instruction and source line,
then returns something harmless so building can go on. Output functions
refuse to run while there are errors.

Arenas are fixed blocks unless you give them a `grow` hook, which is asked
for new blocks as needed. Blocks are chained, never moved; `av_reset`
rolls back to a saved mark and gives back the blocks grown since.

`ANVIL_HOSTED` adds the parts that need an OS: a malloc-backed arena, file
I/O, and the JIT (mmap, dlsym).

## What it does

- Types i8 to i64, i128, f32, f64, the x87 80-bit float (C's long
  double), pointers, vectors, complex numbers, and structs, unions and
  arrays with C layout, passed and returned by value as C does.
- Calls of every shape: direct, indirect, variadic both ways, many
  arguments, mixed integer and float aggregates, a static chain for
  nested functions.
- Globals, constants, strings, thread-locals, named sections, aliases,
  weak symbols, constructors and destructors, and data that points at
  other symbols.
- Inline assembly with GCC-style constraints (its own AT&T assembler for
  the common instructions), asm goto, and real atomics.
- An x86-64 encoder, a linear-scan register allocator, and a linker for
  executables: static, or dynamic with an interpreter, GOT, PLT and
  DT_NEEDED. It links objects made by gcc and pulls members from `.a`
  archives, checks imports against the shared libraries, and writes
  `.eh_frame_hdr`.
- A JIT with thread-local storage and unwind information registered, so
  backtraces and exceptions cross JIT code.
- DWARF line tables, functions, variables and types (a small optional API
  names fields and types pointers), and `.eh_frame` for unwinding.

Optimization levels (`av_optlevel`): 0 compiles fastest and gives about
`gcc -O0` code; 1 adds SSA-based constant propagation (sparse
conditional), copy propagation, value numbering, loop-invariant code
motion, dead code removal, algebraic simplification, branch and block
cleanup, folding of copies and address arithmetic into instructions, and
register hints; 2 also inlines small functions. Code at level 2 is
roughly 1.5 to 3 times slower than `gcc -O2`; see `cc/CORPUS.md`.

## Tests

    tests/run.sh          a few minutes
    tests/run.sh full     more random seeds, more fuzzing

- QBE's test suite through a QBE IL to anvil translator, with QBE itself
  as the oracle, each program built four ways (QBE, anvil object, anvil
  linker, JIT): `QBE=dir tests/run.sh`.
- Random ABI tests: structs, unions, arrays, varargs and many arguments,
  called from C into anvil and back, all pairs.
- Random programs built through the API and as equivalent C, compared
  with gcc -O0 and -O2.
- The encoder against the GNU assembler, byte for byte.
- An AFL harness for the API and the object reader (`fuzz/`), with crash
  inputs kept as regressions.
- gdb sessions: breakpoints, backtraces, stepping, locals.

## A C compiler

`cc/avcc.c` is a C compiler made of [cparse](../cparse) as the front end
and anvil as the back end, to show what the API takes. It compiles with
system headers and gcc-like flags, to objects, executables, or straight
into memory with `-run`:

    cc -O2 -o avcc cc/avcc.c -lm
    ./avcc -g -o prog main.c util.c
    ./avcc -run prog.c arg1 arg2

It builds real projects and runs their own tests (see `cc/CORPUS.md`:
SQLite, Lua, QuickJS, zstd, zlib, Wren, LMDB, chibicc and more), runs the
c-testsuite and tcc's tests, and agrees with gcc on csmith programs. GNU C
is covered broadly: nested functions with trampolines, `__int128`,
`_Complex`, vectors, inline assembly and asm goto, attributes
(constructor, section, alias, weak, cleanup and others), C23 including
`_BitInt` of any width, Clang blocks, and the MSVC extensions that make
sense on Linux. `cc/CORPUS.md` has the coverage table.

    cc/tests/lang.sh ./avcc        one test per language feature, against gcc
    cc/corpus/run.sh [-O n] zlib lua ...   real projects; see cc/CORPUS.md
    cc/tests/fnbisect.sh ./avcc prog.c     which function is miscompiled
    cc/tests/creduce.py ./avcc prog.c out.c   shrink a miscompiled program

## Limits

- One target: x86-64 Linux, System V ABI, ELF.
- No AVX code generation, so x86 SIMD intrinsics (`__builtin_ia32_*`)
  are not compiled; GNU vector code is, lane by lane.
- Static executables cannot use glibc (it needs IFUNC relocations).
