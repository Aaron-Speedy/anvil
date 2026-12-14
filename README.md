# anvil

anvil is a compiler back end in one C file. You build functions through a
small API and get x86-64 machine code out of it in three ways: run it in
process, write an ELF object for the system linker, or link an executable
with its own linker. It targets Linux and the System V ABI, so the code it
makes calls C and is called by C, structs and varargs included. Give it
source locations and gdb can step through the result. It also makes
AArch64 code (AAPCS64), as objects, static executables and shared
libraries (Android's `lib<name>.so`), and Windows
x64 code (the Win64 ABI), as COFF objects, PE executables and DLLs, and
WebAssembly (wasm32, clang's C ABI), as objects for wasm-ld and whole
modules, linked with wasm objects and archives, the Java virtual
machine, as class files and jars that `java -jar` runs, and C: source
that C and C++ compilers build, with `#line` for their debuggers. And
it writes textual LLVM IR (x86-64 and AArch64 Linux, the C ABI lowered
as clang lowers it, with debug info) for opt, llc, lli or clang to
finish, and JavaScript: one ES module translated from the wasm32 code,
for where WebAssembly is off (`docs/js.md`).

There is no text IR to print and parse back. Values are handles,
variables can be assigned any number of times, and control flow is
either structured (if, loop, switch) or plain labels and jumps. The
optimizer builds SSA form internally; the API never shows it.

It's written in C99, allocates only from arenas you give it, and needs
nothing from libc in the core but setjmp (and not that with
`ANVIL_BUILTIN_JMP`). The API is documented in `anvil.h`, and
`docs/guide.md` walks through it. `CHANGELOG.md` has the history.

## Quick start

anvil is the one file `anvil.h`. In exactly one C file of your program,
define `ANVIL_IMPLEMENTATION` before including it; elsewhere include it
plain. Define `ANVIL_HOSTED` too (in every file) for the JIT, file I/O
and the malloc-backed arena. The examples build with any C99 compiler:

    cd examples
    cc -o fact fact.c && ./fact      JIT: prints 10! = 3628800
    cc -o hello hello.c && ./hello   writes a.out, dynamically linked
    ./a.out world                    hello, world
    cc -o point point.c && ./point   writes point.o, for gcc to link
    cc -o calc calc.c && ./calc 'x*x + y' 3 1          an expression JIT: 10
    cc -o bf bf.c && ./bf '++++++++[>++++++++<-]>+.'  a brainfuck JIT: A
    cc -o mini mini.c && ./mini fib.mini && ./a.out    a small language

anvil.h is large (about 30,000 lines). In a program of several files, or
one built often, put the implementation in a file of its own and compile
it once:

    // anvil.c
    #define ANVIL_IMPLEMENTATION
    #define ANVIL_HOSTED
    #include "anvil.h"

    cc -O2 -c anvil.c               once: a minute or two (-O0: seconds)
    cc -o prog prog.c anvil.o -lm   prog.c: ANVIL_HOSTED, then anvil.h

The hosted layer uses `mmap`, `dlsym` and pthreads; with glibc 2.34 or
later they are in libc, older systems need `-ldl -lpthread`.

### avcc

avcc needs [cparse](https://github.com/Aaron-Speedy/cparse) 1.1.0
checked out next to anvil (it includes `../../cparse/cparse.h` from
`cc/`), or the path given with `-DAVCC_CPARSE='"path/cparse.h"'`:

    git clone https://github.com/Aaron-Speedy/anvil
    git clone --branch v1.1.0 https://github.com/Aaron-Speedy/cparse
    cd anvil
    cc -O2 -o avcc cc/avcc.c -lm
    ./avcc -O2 -o prog main.c util.c
    ./avcc -run prog.c arg1 arg2

It takes gcc's common flags and ignores the warning and code generation
flags it does not know:

- `-c`, `-S` (a listing: GNU as source, x86-64 Linux only), `-E`, `-o`,
  `-r` (through the target's `ld`), `-shared`, `-fPIC`, `-static`
  (anvil's linker with the C library's archives), `-nostdlib`,
  `-nostartfiles`, `-run file args...` (JIT, x86-64 Linux only);
- `-O0`, `-O1`, `-O2` (any other `-O` is `-O2`), `-g`;
- `-I`, `-D`, `-U`, `-include`, `-isystem`, `-iquote`, `-std=`, `-x`,
  `-MD`, `-MMD`, `-MF`, `-MT`, `-MQ`, `-MP`, `-Wp,-MD,file`;
- `-L`, `-l`, `-Wl,--as-needed`, `-Wl,--no-as-needed`, `-Wl,-soname,x`;
- `-march=native`, `-march=x86-64-v2` and `-v3`, `-mpopcnt`, `-msse4.1`,
  `-mavx2`, `-mfma` and the like, and their `-mno-` forms (`av_cpu`);
- `-ffreestanding`, `-fno-builtin`, `-fno-strict-aliasing`;
- `-target T` or `--target=T`: `x86_64-linux-gnu` (the default),
  `aarch64-linux-gnu` (also `-march=armv8-a`), `x86_64-windows-gnu`
  (also `x86_64-w64-mingw32`);
- `-part server` or `-part client` (with `-manifest file`, the boundary
  functions of every source compiled): build that part of a program in
  parts (`docs/parts.md`);
- `--version`, `-dumpmachine`, `-dumpversion`, `-dump-ir` (`av_dump`).

Environment:

    AVCC_A64CC    the AArch64 C compiler driver, for .s/.S files, file-scope
                  asm and -r (default: clang --target=aarch64-linux-gnu)
    AVCC_WINCC    the mingw-w64 gcc, for headers, predefined macros,
                  libraries and assembly (default: x86_64-w64-mingw32-gcc)
    AVCC_THREADS  threads for optimization and code generation (default:
                  one per processor; the output is the same)
    AVCC_TIME     print the time each phase takes

What each target supports, in anvil and through avcc:

| | x86-64 Linux | AArch64 Linux | x86-64 Windows |
|---|---|---|---|
| objects | ELF | ELF | COFF |
| executables | static, dynamic | static | PE32+ |
| shared libraries | yes | yes | DLLs |
| JIT, `avcc -run` | yes | no | no |
| inline assembly | yes | no | yes |
| `long double` | x87 | no | x87 |
| vector values, x86 intrinsics | yes | no | no |
| listings, `avcc -S` | yes | no | no |
| debug information | DWARF | DWARF | DWARF in objects |
| C library for avcc | the system's | none (freestanding) | mingw-w64 |

## Example

```c
#define ANVIL_IMPLEMENTATION
#define ANVIL_HOSTED
#include "anvil.h"
#include <stdio.h>

int main(void)
{
    av_arena   a = av_newarena(1 << 20);
    av_module *m = av_new(&a);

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

    av_jit *j = av_jit_new(&a, m, 0, 0);
    if (!j) return av_printerrors(m);
    long (*fact)(long) = (long (*)(long))av_jit_fn(j, AV_S("fact"));
    printf("10! = %ld\n", fact(10));
}
```

The same module could instead go to `av_object` (an ELF `.o`) or to
`av_link` (an executable, static, or dynamic against libc when it calls
into libc). `examples/` has one of each, and three small compilers: an
expression JIT (`calc.c`), a brainfuck JIT (`bf.c`) and a language with
functions and loops made into executables (`mini.c`).
`docs/tutorial.md` is a first hour with the API.

`av_printdump(m)` shows what was built, one instruction a line:

    function i64 $fact(i64 %1)
    @0:
      #0  %2 =i64 copy 1
    @1:
      #2  %5 =i32 le i64 %1, 1
      #3  br %5, @2, @4
    @4:
      #5  %6 =i64 mul %2, %1
    ...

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
- Vectors of 16 and 32 bytes as values in xmm and ymm registers: the
  arithmetic, logic, shifts, comparisons (giving masks), min and max,
  float operations and conversions lane by lane, splats, lanes, constant
  shuffles and selects; SSE2 code, VEX with AVX, AVX2 and FMA where the
  module asks for them (`av_cpu`), what the CPU lacks done a lane at a
  time; and single SSE and AVX instructions by name (`av_x86`).
- Calls of every shape: direct, indirect, variadic both ways, many
  arguments, mixed integer and float aggregates, a static chain for
  nested functions.
- Globals, constants, strings, thread-locals, named sections, aliases,
  weak symbols, constructors and destructors, and data that points at
  other symbols.
- Inline assembly with GCC-style constraints, integer, SSE, AVX and x87
  register operands included (its own AT&T assembler for the common
  instructions), asm goto, and real atomics.
- Bit counts (`av_ctz`, `av_clz`, `av_popcount`) and byte swaps
  (`av_bswap`) as instructions; `av_undef` marks a variable dead where a
  C local's declaration is reached again, so loops do not carry it.
- Overflow-checked arithmetic (`av_addo` and friends: the result and a
  flag, one `jo` or `jc` when a branch follows); `av_min`, `av_max`, and
  float `av_sqrt`, `av_fabs`, `av_floor`, `av_round`, `av_copysign`,
  `av_fma` and the like as instructions where the CPU has them (`av_cpu`
  names the features beyond SSE2, `av_hostcpu` this machine's), else
  libm calls; `av_cold` lays rarely run code out of the way.
- An x86-64 encoder, a linear-scan register allocator, and a linker for
  executables: static, or dynamic with an interpreter, GOT, PLT and
  DT_NEEDED. It links objects made by gcc and pulls members from `.a`
  archives, checks imports against the shared libraries (given their
  contents: then data that gcc's code reaches without the GOT is copied
  into the executable, and function addresses are PLT entries, as ld
  does), and writes `.eh_frame_hdr`. It also makes shared libraries
  (position-independent code, exported symbols, thread-locals by initial
  or general dynamic access), and `av_pic` makes objects for
  `gcc -shared`. Static executables link against glibc's `libc.a`
  (IFUNCs through IRELATIVE relocations, static TLS).
- A JIT with thread-local storage (its own, `-fPIC` objects', and the
  host's extern thread-locals) and unwind information registered, so backtraces and
  exceptions cross JIT code, and debug information registered with gdb
  through its JIT interface. Modules compile and load in parallel
  threads, each with its own arena.
- A disassembler: `av_listing` turns an ELF object (anvil's or gcc's,
  or the module's own) into GNU assembler source that `as` assembles
  back to the same object. Sections, symbols and data are directives
  (`.quad sym+8` for pointers, `.reloc` for other relocations); each
  instruction is its bytes with its AT&T text, as objdump prints it, in a
  comment, branch targets and jump table entries by label:

      .byte 0x48,0x8b,0x05,0x00,0x00,0x00,0x00     # mov counter(%rip),%rax

  It decodes the integer, x87, SSE to SSE4.2, FMA and BMI instructions
  and most of AVX and AVX2; bytes it does not know stay `.byte`, still
  exact. `avcc -S` writes listings.
- A second target, AArch64 Linux (`av_target`): the same IR, optimizer
  and allocator with an AArch64 encoder and code generator behind them.
  Calls follow AAPCS64 (floats and homogeneous float aggregates in v0-v7,
  structs over 16 bytes by reference, sret in x8, the static chain in x18,
  Linux's varargs with their five-field `va_list`); thread-locals by local
  or initial exec through `tpidr_el0`; atomics as LDAXR/STLXR loops, LDAR,
  STLR; `.eh_frame` and DWARF for it. `av_object` writes AArch64 objects,
  and the linker makes static executables of them and of clang's (TLS
  descriptors relaxed to local exec; anvil's `_start` sets up the thread
  pointer and TLS block itself), and shared libraries of position-
  independent code (PLT stubs bound at load time, `R_AARCH64_RELATIVE`,
  `GLOB_DAT`, `JUMP_SLOT` and `ABS64`; thread-locals in the initial-exec
  model only, `DF_STATIC_TLS`, which Android's loader refuses in a library
  it dlopens: a library for Android has none).
- A third target, Windows x64 (`av_target(m, AV_X86_64_WIN)`): the x86
  code generator with the Win64 calling convention as mingw-w64's gcc has
  it (four register arguments by position, shadow space, aggregates of 1,
  2, 4 or 8 bytes in registers and the rest by reference to a copy,
  `long double` and `__int128` by reference, floats in both kinds of
  register for variadic callees, `va_list` a `char *`), rsi, rdi and
  xmm6-15 callee-saved, prologues Windows can unwind, stack probes past a
  page, thread-locals through the TEB and `_tls_index`. `av_object` writes
  COFF objects with `.pdata`/`.xdata` for every function (mingw's ld and
  lld-link take them); the linker makes PE32+ executables and DLLs from
  them and from mingw gcc's objects, with imports from import libraries
  (dlltool's and the short format) or from DLL files, base relocations,
  TLS, constructors, and a built-in entry over the C runtime's
  `__getmainargs`.
- Programs in parts (`docs/parts.md`): one program whose functions run in
  different places, a native server and a wasm32 browser client say, each
  part a module with its own target. Calls across parts go only through
  boundary functions, whose stubs and receivers anvil writes: arguments
  encoded in a small versioned byte format (scalars, structs and arrays by
  value, bytes with lengths; never pointers), carried by the host's
  transport; anything else that crosses is an error naming the function
  and line. avcc builds both parts of one C file (`-part server`,
  `-part client`; `__client__`, `__server__`, `__boundary__`), and
  `parts/parts.js` runs a wasm part in the browser, its calls waiting by
  JSPI or, in every browser, in a Worker (`Atomics.wait`).
- DWARF line tables, functions, variables and types (a small optional API
  names fields and types pointers), location lists for variables kept in
  registers by optimized code, inlined calls (DW_TAG_inlined_subroutine,
  with the line of each call), and `.eh_frame` for unwinding.

Optimization levels (`av_optlevel`): 0 compiles fastest and gives about
`gcc -O0` code. 1 works on SSA form:
- stack slots whose address escapes nowhere become variables, unions and
  type punning included;
- sparse conditional constant propagation, copy propagation, known bits,
  and if-conversion to conditional moves;
- value numbering that also merges loads and forwards stores; alias
  classes (`av_loadc`, `av_storec`) let a store of one class leave loads
  of another alone;
- range checks as one compare;
- loop-invariant code motion, loads included where the loop cannot write
  them, and memory a loop keeps updating held in a register through the
  loop;
- address arithmetic folded into loads and stores, and dead code removal.

The code generator then:
- threads jumps through blocks whose branch or switch the values already
  decide, and rotates loops;
- lays out jump tables;
- folds loads into the arithmetic and compares that use them, and uses
  `lea` for three-address adds;
- divides by constants with multiplications;
- allocates registers by linear scan over exact live ranges with holes,
  with values in caller-saved registers saved around the calls they cross
  when that is cheaper than memory.

Functions are optimized callees first, inlining small and `AV_INLINE`
ones. Level 2 inlines more (static functions called once at any size)
and leaves out the frame pointer where nothing needs it. See
`cc/CORPUS.md` for speed against gcc and clang at each level.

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
- The disassembler (`tests/dis.sh`): listings of anvil's and gcc's
  objects assembled back by `as` to the same sections, symbols and
  relocations, and every instruction's text the same as objdump's.
- An AFL harness for the API and the object reader (`fuzz/`), with crash
  inputs kept as regressions.
- gdb sessions: breakpoints, backtraces, stepping, locals.
- The linker on gcc's objects and glibc (`tests/link.sh`, through avcc).
- AArch64 under qemu-aarch64 (`tests/a64.sh`, with clang for the C
  halves and a tiny freestanding runtime, `tests/a64rt.c`): the random
  programs at each optimization level must print what the x86-64 build
  prints, the random ABI tests must agree with clang's AAPCS64 in all four
  pairings (linked by anvil and by ld.lld), a hand-written module runs the
  same on both targets, its code all decodes (llvm-objdump), and avcc
  `-target aarch64` passes the language tests that need no C library.
- Windows under wine (`tests/win.sh`, with mingw-w64's gcc for the C
  halves and its import libraries; wine runs headless in a prefix of its
  own): the random programs at each optimization level must print what
  the Linux build prints, the random ABI tests must agree with mingw gcc
  in all four pairings (linked by anvil and by mingw's ld), the
  hand-written AArch64 module runs the same for Windows, `tests/win.c`
  unwinds through anvil frames with `RtlVirtualUnwind` and `longjmp` and
  checks the callee-saved registers, and avcc `-target x86_64-windows-gnu`
  passes the language tests against mingw gcc.
- WebAssembly under node's WASI (`tests/wasm.sh`, with clang
  `--target=wasm32-wasip1`, wasm-ld and wasi-libc): the API's modules
  (libraries, programs, objects), avcc `-target wasm32-wasi` on the
  language tests, c-testsuite and csmith programs against clang's output,
  the random ABI tests against clang in all four pairings, the random
  programs against clang's C halves, and anvil itself built as
  WebAssembly by avcc making x86-64 and wasm32 objects that run as the
  native build's do; `av_link` linking objects from avcc and clang with
  the module, and (through `tests/wasmld.c`, a wasm-ld on it) the
  language tests, ABI tests, random programs and anvil itself with
  wasi-libc in place of wasm-ld.
- The JVM (`tests/jvm.sh`, with OpenJDK's java, javac and javap): the
  API's jars (a library Java code calls, its memory read and written
  through the accessors, a program as class file version 49, the error
  for a method too large), avcc `-target jvm` on the language tests at
  -O0 and -O2 against gcc `-m32`, every class under `java
  -Xverify:all`, `-g`'s line and local variable tables, and files
  (`tests/jvmfiles.c`) against gcc's build.
- The C target (`tests/c.sh`): the language tests at -O0 and -O2 and
  random programs (tests/progen.c, against gcc's build of the same code)
  through `avcc -target c`, compiled by every C and C++ compiler found
  (gcc and clang as C99 and C11, tcc, g++ and clang++ as C++11 and
  C++20) with no warning at `-Wall -Wextra`, each program's output the
  same as gcc's; gdb on `-g`'s C stopping on the source's lines with its
  variables' names.
- JavaScript (`tests/js.sh`, with node, clang and wasi-libc; chromium
  when there): avcc `-target js` on the language tests at -O0, -O1 and
  -O2 against clang's wasm32 output, the random ABI tests and random
  programs against clang's C halves, the API's modules run by the wasm32
  host code, source maps in node's stack traces, and a headless page with
  and without the JIT (`--jitless`: no WebAssembly).
- LLVM IR (`tests/llvm.sh`, with opt and clang; lli, gdb and qemu when
  there): avcc `-target llvm` on the language tests at -O0 and -O2,
  each through `opt -passes=verify` and clang at -O0 and -O2, against
  gcc; random programs and random ABI tests (all four pairings) against
  gcc, and for AArch64 against clang under qemu; lli running IR; gdb
  stepping through a `-g` program built from the IR.

## A C compiler

`cc/avcc.c` is a C compiler made of
[cparse](https://github.com/Aaron-Speedy/cparse) as the front end and
anvil as the back end, to show what the API takes. It compiles with
system headers and gcc-like flags, to objects, executables, shared
libraries, or straight into memory with `-run`:

    cc -O2 -o avcc cc/avcc.c -lm
    ./avcc -g -o prog main.c util.c
    ./avcc -shared -o libx.so x.c
    ./avcc -run prog.c arg1 arg2
    ./avcc -O2 -S prog.c           prog.s: the listing, for as or avcc

It builds real projects and runs their own tests (see `cc/CORPUS.md`:
SQLite, Lua, QuickJS, zstd, zlib, Wren, LMDB, chibicc and more), runs the
c-testsuite and tcc's tests, and agrees with gcc on csmith programs. GNU C
is covered broadly: nested functions with trampolines, `__int128`,
`_Complex`, vectors and gcc's x86 intrinsics (`<immintrin.h>`, SSE to
AVX2 and FMA), inline assembly and asm goto, attributes
(constructor, section, alias, weak, cleanup and others), C23 including
`_BitInt` of any width, Clang blocks, and the MSVC extensions that make
sense on Linux. `cc/CORPUS.md` has the coverage table.

With `-target aarch64-linux-gnu` (or `--target=aarch64...`, `-march=armv8-a`)
avcc makes AArch64 objects and static executables, with clang's predefined
macros for that target (`__aarch64__`, unsigned `char`); without an
AArch64 C library that means freestanding programs:

    ./avcc -target aarch64-linux-gnu -ffreestanding -o prog prog.c rt.o

With `-target x86_64-windows-gnu` (or `x86_64-w64-mingw32`) it compiles
against mingw-w64's headers and predefined macros (asked of
`x86_64-w64-mingw32-gcc`, or `AVCC_WINCC`), LLP64 types, and links with
anvil's PE linker and mingw's libraries (UCRT through `libmsvcrt.a`,
kernel32, winpthreads, libgcc, and `-l` ones); `-shared` makes a DLL:

    ./avcc -target x86_64-windows-gnu -O2 -o prog.exe prog.c

With `-target wasm32-wasi` (or `wasm32-wasip1`, `wasm32-unknown-wasi`) it
makes WebAssembly modules for WASI: wasi-libc's headers and clang's wasm32
macros (`--sysroot` or `AVCC_WASI_SYSROOT`), objects for `wasm-ld`, and
programs linked by anvil's own linker (`av_link`; `-fuse-ld=wasm-ld` for
wasm-ld) with wasi-libc and compiler-rt's builtins.
They run under node, wasmtime or a browser's WASI shim:

    ./avcc -target wasm32-wasi --sysroot=$WASI_SYSROOT -O2 -o prog.wasm prog.c

With `-target jvm` it makes class files (`-c`) and jars for the Java
virtual machine, with glibc's headers in 32-bit mode (gcc `-m32`'s
macros less x86's, `long double` as `double`) and a small C library of
its own, `cc/jvm/libc.c` (stdio, printf exact as musl's, files through
`java.io.RandomAccessFile` with `fopen`, `fseek`, `freopen`, `remove`,
`rename` and POSIX `open`, `read`, `write`, `lseek`, `close`, malloc,
strings, qsort, glibc's `rand`, the math `java.lang.Math` lacks, complex
and `__int128` helpers; no `stat`, directories, setjmp, signals or
threads). The jar's main class is named after the
output; `-g` adds line numbers and local variables, so jdb and IDE
debuggers step through the C source:

    ./avcc -target jvm -O2 -o hello.jar hello.c && java -jar hello.jar
    ./avcc -g -target jvm -o prog.jar prog.c && jdb -classpath prog.jar -sourcepath . prog

With `-target c` it writes C (anvil's C target, below) against x86-64
Linux's headers, macros and layout: `-c` gives the C file (`-o` names
it, else `prog.avc.c`), and without `-c` the C files, objects and
libraries are built by `$AVCC_CCC` (default `cc -O2`). `-target
c-windows` (experimental) compiles against mingw-w64's headers (LLP64:
32-bit `long`) for Windows' C compilers: 28 of the 35 language tests it
takes run right through mingw-w64 gcc under wine; constructors (ELF
`.init_array` sections), `__int128`'s helpers, `errno` and MSVC-style
thread-locals do not yet. With `-g` the C has the source's lines and
variable names, so the debugger of the compiled program shows `prog.c`;
`-fno-c-lines` leaves the lines out, to step through the C itself:

    ./avcc -target c -O2 -c -o prog_c.c prog.c && g++ -std=c++11 -O2 -o prog prog_c.c
    ./avcc -g -target c -o prog prog.c && gdb ./prog
    ./avcc -target c-windows -O2 -c -o prog_w.c prog.c && x86_64-w64-mingw32-gcc -o prog.exe prog_w.c

With `-target js` it makes JavaScript the same way (`docs/js.md`): a
program is one ES module (`-g`: and a source map) that `js/wasi.js` runs
in node or a page; `-S` makes one file's module:

    ./avcc -target js -O2 -o prog.js prog.c

With `-target llvm` (x86-64 Linux; `llvm-aarch64` for AArch64), or
`-emit-llvm` as clang spells it, it writes LLVM IR: `-S` makes `prog.ll`,
`-c` an object (bitcode with `-emit-llvm`) and a link an executable,
through clang (`AVCC_LLVMCC`) at avcc's `-O` level:

    ./avcc -target llvm -O2 -g -S prog.c      # prog.ll
    ./avcc -target llvm -O2 -o prog prog.c    # through clang

    cc/tests/lang.sh ./avcc        one test per language feature, against gcc
    cc/corpus/run.sh zlib lua ...          real projects; see cc/CORPUS.md
    cc/corpus/bench.sh avcc2 zlib ...      instructions and cycles (CPU counters)
    cc/corpus/pmu record OUT CMD...        samples for cc/corpus/prof.py profiles
    cc/tests/fnbisect.sh ./avcc prog.c     which function is miscompiled
    cc/tests/creduce.py ./avcc prog.c out.c   shrink a miscompiled program

## The C target

`AV_C` (`av_target(m, AV_C)`) makes `av_object` write C instead of an
object: one file per module, in the subset of C99 that is also C++11, so
C compilers (C99 to C23) and C++ compilers (C++11 to C++20) take it, with
no warning at `-Wall -Wextra` from gcc, clang, tcc, g++ or clang++. It
runs anvil's code where anvil has no code generator, and lets a C or C++
compiler check and optimize it:

- Each function is a C function with C's types at its interface
  (`int32_t`, `double`, `void *`, structs by value, `...`), so the C
  compiler passes and returns everything by its platform's ABI and the
  file links with C and C++ code (its symbols in an `extern "C"` block,
  `main` after it).
- Values are locals: integers as `uint32_t` or `uint64_t` holding what
  anvil's registers hold, so arithmetic wraps exactly as anvil's does
  (signed division overflow and division by zero stay undefined, as in
  C). Stack slots are aligned byte arrays, blocks are labels and
  `goto`s, and memory is reached through `memcpy` (any alignment, no
  strict-aliasing assumptions), volatile pointers or `__atomic`
  builtins. Data is structs of byte arrays and pointer fields with
  address constants as initializers (static data in an unnamed
  namespace under C++).
- The layout is x86-64 System V's sizes and alignment. The file checks
  what it depends on: 64-bit pointers, little endian, a `va_list` of at
  most 24 bytes where it has variadic functions, and x87's 80-bit
  `long double` where it uses one; a compiler without them stops with
  an error that says which. Nothing else in it is platform-specific, so
  it builds for LP64 and LLP64 machines alike (x86-64 Linux and
  Windows, by gcc, clang, mingw-w64 or MSVC). What it calls in the C
  library has the prototypes its front end saw: avcc's `-target c` is
  for Linux's headers, `-target c-windows` for Windows'.
- What needs GNU C (weak symbols, aliases, sections, renamed globals,
  atomics, packed data, complex `long double`) is written for gcc, clang
  and tcc, and says so with `#error` elsewhere; the rest is also in
  MSVC's dialect (`__declspec(align)`, `_alloca`).
- Debugging: with source locations (`av_srcfile`, `av_loc`) the file
  has `#line` directives, so gdb, lldb or Visual Studio on the compiled
  program show the original source and step through its lines, and
  variables keep their `av_name` names and declared types (`info
  locals`, `p n`). `av_clines(m, 0)` leaves the directives out.
- Not supported: inline assembly, vector values and `av_x86`, static
  chains (`av_chain`: nested functions whose address escapes), GCC's
  `__builtin_setjmp` (C's `setjmp` works), the JIT and `av_link` (the C
  compiler links). Stack save and restore keep `alloca`'s memory until
  the function returns.

## The JVM target

`AV_JVM` compiles with wasm32's C ABI (32-bit pointers, the same sizes,
alignment and passing of structs and variadic arguments) into class
files that use only `java.lang` (and `java.io`'s standard streams in
the default host functions): no invokedynamic, reflection, `Unsafe`,
`java.nio`, native code or class loading at run time. Class files are
version 50 (Java 6) with stack map frames by default
(`av_linkopts.jvmversion`: 49 to 65; strictfp up to 60), which d8/R8
(Android) and GraalVM's native-image take. What a program is, in Java:

- Memory is one `long[]`, `public static long[] mem` of the main class,
  little-endian: byte address p is bits `(p & 7) * 8` of `mem[p >> 3]`,
  so an aligned `double` or `long` is one array element. Addresses are
  `int`s; the first KiB is unused (null faults show as wrong values, not
  exceptions), then data, a 1 MiB stack (`av_linkopts.wasmstack`), the
  heap, grown by `__builtin_wasm_memory_grow` (a bigger array, copied).
  Measured against `byte[]` (OpenJDK 21's C2 does not merge byte loads):
  `double` kernels 2.4 to 2.7 times faster, byte stores about 1.8 times
  slower (read, mask, write a word), byte loads and `int`s alike.
- A function is a `public static` method of its object's class
  (`Main$0`, `Main$1`, ...) whose descriptor follows the C types: `int`
  for 8 to 32 bit integers and pointers, `long`, `float`, `double`;
  structs by address, as on wasm32; values live in JVM locals, memory
  only for what has its address taken. A call through a pointer goes to
  a dispatcher of the main class per descriptor (a `tableswitch` on the
  function's table index). Data is in string constants, unpacked by the
  main class's static initializer (no resources, under the 64 KiB
  `<clinit>` limit).
- The main class (`av_linkopts.jvmclass`, default `Main`) has `mem`,
  `sp` (the stack pointer), the helpers (unsigned division and
  comparison, loads and stores, float conversions C needs and Java lacks,
  all in its own bytecode), `main(String[])` running constructors and C's
  `main`, and in a library (`shared`) the exports (`av_wasmexport`'s
  names) as `public static` methods with the accessors `getByte`,
  `getShort`, `getInt`, `getLong`, `getFloat`, `getDouble`, their `put`
  pairs, `getString` (UTF-8 up to a 0), `getBytes` and `putBytes`.
- An undefined function is a Java static method where `av_wasmimport`
  names one (module: the class in internal form, field: the method; its
  descriptor from the C prototype), else one of the main class's host
  functions (`__jvm_write`, `__jvm_read`, `__jvm_exit`, the clocks,
  `__jvm_strtod`, `__jvm_memmove`, and for files `__jvm_open`,
  `__jvm_close`, `__jvm_seek`, `__jvm_remove`, `__jvm_rename`: files are
  `RandomAccessFile`s in the main class's `fd$`, descriptors from 3) or
  a `java.lang.Math` method of the same name (`sin`, `pow` and the
  like). The C library's I/O goes only
  through those, so a host (Android, a server, a sandbox) that maps them
  to its own static methods by `av_wasmimport` runs it unchanged.
- `exit` throws `Main$Exit` (a `RuntimeException`), caught by `main`.
- Debug information: `SourceFile`, `LineNumberTable` from the source
  locations (`av_srcfile`, `av_loc`), and `LocalVariableTable` for named
  scalar variables in JVM locals; variables in memory (address taken,
  arrays, structs) are not shown.

## Limits

- Eight targets: x86-64 Linux (System V ABI), AArch64 Linux (AAPCS64),
  x86-64 Windows (Win64), WebAssembly (wasm32, clang's C ABI), the JVM
  (wasm32's C ABI), C (x86-64 System V's layout), LLVM IR (x86-64 and
  AArch64 Linux) and JavaScript (wasm32's). On
  AArch64: no
  JIT (it runs on the host, x86-64), static executables only (no dynamic
  linking or shared libraries), no inline assembly, no `long double`
  (`AV_F80` is an error: AArch64's is IEEE quad), no constructors run by
  anvil's own `_start`, conditional branches within a function's first
  megabyte of reach (a larger function is an error), and avcc keeps
  cparse's `sizeof(va_list)` (24, not 32).
- On Windows: no JIT, no debug information in anvil's own executables
  (COFF objects carry DWARF for mingw's ld), data in DLLs only through
  `__imp_` pointers (no auto-import), destructors run when main returns
  (not from `exit`), a console subsystem, and the module's own exports
  only in DLLs.
- On WebAssembly: `long double` is `double` (clang's is IEEE quad, 16
  bytes: they disagree on it across a call, and wasi-libc's `%Lf` reads
  quad); setjmp and longjmp need the exception handling proposal and
  wasi-libc's libsetjmp; a struct holding only an `__int128`
  is not passed as clang passes it (an error); no JIT, `AV_F80`, inline
  assembly, vector values or threads.
- On the JVM: no `AV_F80`, inline assembly, vector values, setjmp and
  longjmp, threads (atomics are plain memory operations), trampolines
  (nested functions whose address escapes) or JIT; a function over
  65535 bytes of bytecode is an error (no splitting); the stack and
  memory bounds are the array's (an access past it throws
  `ArrayIndexOutOfBoundsException`); fma is not fused. Untested on
  Android and GraalVM.
- On the C target: 64-bit little-endian machines only (no ILP32: anvil's
  `PTR` is 8 bytes there); `long double` only where it is x87's 80-bit
  type (not MSVC's or AArch64's); GNU C for weak symbols, aliases,
  sections, atomics and packed data; no inline assembly, vector values,
  static chains or `__builtin_setjmp`. MSVC is untested (no MSVC here):
  its dialect is checked by clang-cl with `__clang__` undefined, and the
  Windows build runs under wine through mingw-w64.
- JavaScript (`AV_JS`): wasm32's limits, and memory up to 2 GiB, no
  tail calls (a call and a return), 1.1x to 5x slower than WebAssembly with
  a JIT and 2x to 3x its size gzipped (`docs/js.md`).
- LLVM IR (`AV_LLVM`, `AV_LLVM_AARCH64`): triples
  `x86_64-unknown-linux-gnu` and `aarch64-unknown-linux-gnu`, opaque
  pointers, no data layout (LLVM takes the triple's); tested with LLVM 23
  only. It is written for LLVM 15 and later (opaque pointers by default;
  `freeze`, `callbr`, `elementtype` are older), with intrinsics by their
  unmangled names and debug info as `llvm.dbg.declare` and
  `llvm.dbg.value` calls, which LLVM 19 and later turn into debug
  records; older versions than 23 are untested. A NaN result's sign and
  payload are LLVM's (folding 0.0/0.0 it gives +nan, x86's divss -nan). Not on this target: vectors and
  `av_x86` (vectors are aggregates there), `long double` on AArch64,
  inline assembly on AArch64 or with vector operands, the JIT and
  `av_link` (LLVM links). avcc: no `__builtin_setjmp`, x86 intrinsics,
  `-run` or `-shared`.
- No AVX-512 (vectors of 64 bytes are aggregates in memory) and no MMX
  (`__m64` builtins). A 32-byte vector on the stack is aligned to 16. On
  AArch64 and Windows vectors stay aggregates (GNU vector code lane by
  lane, no x86 intrinsics or `av_x86`).
- The JIT does not take IFUNCs from gcc objects, and takes their
  thread-locals only by general or local dynamic access (gcc's and
  clang's `-fPIC` objects; not local or initial exec, which need a fixed
  place in static TLS), and code that reaches shared library data without the GOT
  (gcc's default objects) only if the data is within 2 GB of the JIT's
  memory; `-fPIC` objects always load.
- avcc compiles MSVC `__asm` blocks in Intel syntax for anvil's
  assembler (registers, `[base+index*scale+disp]`, integer and pointer
  variables, labels), not MASM's directives.
- In optimized code, variables of inlined functions have no debug
  locations (there are no inlined-subroutine entries).
- A listing assembles back to the same object up to what `as` does by
  itself: it keeps `.L` local symbols only with `as -L`, may add its own
  `.note.gnu.property`, and may compress debug sections. Compressed debug
  sections in the input are left out.

## License

anvil is in the public domain (the Unlicense; see `UNLICENSE`).
