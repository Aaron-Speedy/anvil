# anvil

anvil is a compiler back end in one C file. You build functions through a
small API and get x86-64 machine code out of it in three ways: run it in
process, write an ELF object for the system linker, or link an executable
with its own linker. It targets Linux and the System V ABI, so the code it
makes calls C and is called by C, structs and varargs included. Give it
source locations and gdb can step through the result.

There is no text IR to print and parse back, and no SSA to build. Values
are handles, variables can be assigned any number of times, and control
flow is either structured (if, loop, switch) or plain labels and jumps.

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

- Types i8 to i64, f32, f64, the x87 80-bit float (C's long double),
  pointers, and structs, unions and arrays with C layout, passed and
  returned by value as C does.
- Calls of every shape: direct, indirect, variadic both ways, many
  arguments, mixed integer and float aggregates.
- Globals, constants, strings, thread-locals, and data that points at
  other symbols.
- An x86-64 encoder, a linear-scan register allocator, and a linker for
  executables: static, or dynamic with an interpreter, GOT, PLT and
  DT_NEEDED. It links objects made by gcc too.
- DWARF line tables, functions, variables and types (a small optional API
  names fields and types pointers), and `.eh_frame` for unwinding.

It does no optimization beyond picking registers and fusing compares into
branches. Code is about as fast as `gcc -O0`.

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

It builds and passes the tests of zlib, Lua 5.4 (its full test suite) and
SQLite (the shell, with results matching a gcc build), runs the
c-testsuite and tcc's tests, and agrees with gcc on csmith programs. It
does not support `_Complex`, `__int128`, vector types or inline assembly;
it reports them instead of guessing.
Atomic builtins work but are not atomic.

## Limits

- One target: x86-64 Linux, System V ABI, ELF.
- The JIT does not support thread-local storage.
- Static executables cannot use libc (there is no archive reader).
