# Changelog

Versions before 1.0 promise no compatibility. From 1.0 on, the promise in
`anvil.h` (next to `ANVIL_VERSION`) holds: within a major version names
and values keep their meaning and minor versions only add.

## Unreleased (1.1)

Added:

- `av_dbgname(f, name)`: a function's name in debug information when its
  symbol is a front end's mangled one (gdb's `break name`, backtraces);
  the symbol table keeps the symbol. A debug scalar named `bool` or
  `_Bool` is DW_ATE_boolean in DWARF (gdb prints true and false), as the
  LLVM IR already had it.
- Calls inlined by the optimizer are in the DWARF: a
  DW_TAG_inlined_subroutine for each (its callee, the call's file, line
  and column, its code as address ranges in `.debug_ranges`), nested as
  the calls were, so gdb's backtrace and `addr2line -i` show each inlined
  call with the line it was made from. An instruction keeps its inlined
  call (8 more bytes an instruction while compiling, 40 to 48; Core3's
  builds about 2% slower).
- WebAssembly (`AV_WASM32`) with debug information (`av_srcfile`) has the
  `anvil.lines` line table JavaScript had: a host's stack trace finds a
  frame's file and line from its code offset. An inlined call's code is
  at its call's line (WebAssembly's stacks have no frame for it).
- A function without source lines (no `av_loc`) has line 0 in the DWARF
  line table: gdb shows no line for it, where it showed the previous
  function's last line.
- `AV_C`, the C target: `av_object` writes the module as one C file in
  the common subset of C99 and C++11, warning-free at `-Wall -Wextra`
  under gcc, clang and tcc (C99, C11) and g++ and clang++ (C++11 to
  C++20), with anvil's integer semantics and the x86-64 System V data
  layout. With source locations it has `#line` directives and the
  variables' `av_name` names, so gdb and lldb show the original source
  (`av_clines` turns the directives off). `ANVIL_HAS_C`.
- avcc `-target c` (`-c`: the C; else built by `$AVCC_CCC`, default
  `cc -O2`); `-g` carries the source's lines and names,
  `-fno-c-lines` leaves the lines out.
- tests/c.sh (in tests/run.sh): the language tests and random programs
  through the C target, by every C and C++ compiler found.
- `AV_JVM`, the Java virtual machine: `av_object` writes a class file
  (public static methods over a `long[]` memory, wasm32's C ABI),
  `av_link` a jar of such objects with a main class (memory, stack,
  helpers, dispatchers for calls through pointers, `main`, exports and
  memory accessors in libraries); `av_wasmimport` names Java static
  methods, `av_wasmexport` exports. Debug information as
  `LineNumberTable` and `LocalVariableTable`. `av_linkopts.jvmclass`
  and `jvmversion` (class file version, default 50).
- avcc `-target jvm`: glibc's 32-bit headers and `cc/jvm/libc.c`, a small
  C library for the JVM; `java -jar` runs the result.
- JVM files: the main class's `__jvm_open`, `__jvm_close`, `__jvm_seek`,
  `__jvm_remove` and `__jvm_rename` (over `java.io.RandomAccessFile`), and
  `__jvm_read` and `__jvm_write` on their descriptors; `cc/jvm/libc.c`
  has `fopen`, `freopen`, `fseek`, `ftell`, `fgetpos`, `remove`,
  `rename`, `open`, `lseek`, `close` and `access` on them
  (tests/jvmfiles.c).
- The C target's file checks what it depends on by name: 64-bit
  pointers, little endian, `va_list` of at most 24 bytes (with variadic
  functions), x87's `long double` (where it has one). avcc
  `-target c-windows` (experimental): the C against mingw-w64's headers
  (LLP64), for Windows' C compilers.
- JavaScript target (`docs/js.md`): `av_target(m, AV_JS)` compiles as
  wasm32 (its ABI, objects and libraries) and `av_link` translates the
  linked module to one ES module of plain JavaScript, for engines and
  pages without WebAssembly (iOS Lockdown, `--jitless`, CSPs without
  `'wasm-unsafe-eval'`). `instantiate(imports)` returns what a
  WebAssembly instance's exports would be; i64 as int32 pairs, memory
  through a DataView, labelled blocks and loops, exceptions for setjmp;
  a version 3 source map (`av_linkopts.jsmap`). `ANVIL_HAS_JS`. avcc
  `-target js` (`-S` writes one file's module); `js/wasi.js`, WASI
  preview 1 in JavaScript. Tests: `tests/js.sh`, with headless chromium
  with and without its JIT.
- AArch64 shared libraries: `av_link` with `shared` (from position-
  independent code) makes an ELF shared object, as for x86-64: imports
  called through 16-byte PLT stubs whose GOT slots are bound at load
  (`DF_BIND_NOW`), `R_AARCH64_RELATIVE`, `GLOB_DAT`, `JUMP_SLOT` and
  `ABS64`, `DT_SONAME`, `DT_NEEDED` from `libs`, 64 KiB segments: what
  Android's loader takes (`lib<name>.so` for a NativeActivity).
  Thread-locals by initial exec only (`DF_STATIC_TLS`); no TLS
  descriptors, IFUNCs or copy relocations. avcc `-target aarch64
  -shared` (`-l` names the `DT_NEEDED` libraries). Tested by
  `tests/a64so.c`, a loader run under qemu, and ld.lld.
- `av_linkopts.symbolic` (avcc `-Wl,-Bsymbolic`): a shared library's
  references to its own globals bound to itself (`DT_SYMBOLIC`), on both
  ELF targets.
- `av_linkopts.maxpage` (avcc `-Wl,-z,max-page-size=N`): the ELF
  segments' alignment, 4 KiB to 64 KiB; Android wants 16 KiB.
- LLVM IR target: `av_target(m, AV_LLVM)` (x86-64 Linux) and
  `AV_LLVM_AARCH64` (AArch64 Linux); `av_object` writes textual IR (a
  `.ll`) that passes `opt -passes=verify`, with the C ABI lowered as
  clang lowers it (structs by value, varargs, `va_arg` inline), wrapping
  arithmetic (no `nsw`, `nuw` or `inbounds`), volatile and atomic
  accesses as written, inline assembly as LLVM inline assembly (x86-64),
  and debug info (lines, functions, variables, types) from the source
  locations. `ANVIL_HAS_LLVM`. avcc `-target llvm`, `-target
  llvm-aarch64` and `-emit-llvm`: `-S` writes IR, `-c` and links go
  through clang (`AVCC_LLVMCC`). Tests: `tests/llvm.sh`.

- Programs in parts (`docs/parts.md`): `av_part`, `av_partfn`,
  `av_partbytes`, `av_partmanifest`. A part is a module with its own
  target; functions placed on other parts are left out, shared ones go
  where they are used, and calls across parts go only through boundary
  functions, for which anvil writes the stubs (to the host's
  `av_part_post` and `av_part_call`) and the receiver (`av_part_recv`),
  in a versioned byte encoding. avcc `-part server|client` and
  `-manifest`; `parts/parts.h` and `parts/parts.js`; `examples/parts`.
  In the browser a call waits by JSPI, or in a Worker by `Atomics.wait`
  on a cross-origin isolated page (`WorkerChannel`, `PartWorker`), so
  calls work in every browser; the server calls the browser back over
  the same relay. Tested headless in Chromium, Firefox and WebKitGTK.
- `av_debuginfo(m, 0)`: files and lines for errors only, no debug
  information in the outputs (avcc `-part` names the file in its errors
  without `-g`).
- Shorthands, each one line over the calls it stands for: `av_i32`,
  `av_i64`, `av_f32`, `av_f64` and `av_null` for constants,
  `av_callsym(f, name, ...)` for `av_call(f, av_sym(f, name), ...)`,
  `av_cstr` for an `av_str` of a C string, and (hosted) `av_printdump`,
  which writes `av_dump` to stderr. `docs/tutorial.md`, a first hour with
  the API; `examples/` has an expression JIT, a brainfuck JIT and a small
  language compiled to executables.
- wasm32 `av_link` links relocatable wasm objects and ar archives of them
  (`objs`, from avcc, clang or `av_object`) with the module, as wasm-ld
  does: symbols resolved across them, data, the function table, globals
  and imports merged, constructors run by a linker-made
  `__wasm_call_ctors`, archive members pulled in as needed (wasi-libc's
  `libc.a` links). `main` may be an object's; an object's `_start`
  (`crt1-command.o`) replaces the built-in one. Libraries (`shared`)
  always export `_initialize`. Before, `objs` was an error.
- wasm32 `av_link` leaves out unused functions, data and imports, as
  wasm-ld's `--gc-sections` does (roots: the entry, exports,
  constructors, no-strip symbols, retained and named sections).
- `av_linkopts.wasmkeepall`: keep everything linked in (the old
  behaviour; every defined function gets a table slot).
- wasm32 `av_link` reads the tag section (setjmp/longjmp objects and
  wasi-libc's libsetjmp link).
- avcc `-target wasm32-wasi` links with `av_link`; `-fuse-ld=wasm-ld` (or
  `AVCC_WASMLD`) uses wasm-ld, `-Wl,--no-gc-sections` keeps everything.
- avcc: `__builtin_wasm_memory_size` and `_grow`; on wasm32
  `__builtin_floor` and the like are instructions, not libm calls.
- avcc: `transparent_union` arguments (glibc's `__SOCKADDR_ARG`): an
  argument of the first member's type is accepted, only for unions
  cparse marks transparent (`CP_TF_TRANSPARENT`); a plain union is an
  error, as with gcc.

Fixed:

- avcc on wasm32: `_Block_copy` read the block's size at a 64-bit
  offset; `_Complex long double` constants were written as `AV_F80`.
- A construct left open (`av_loop` without `av_end`) crashed the
  optimizer at output; it is the error it was meant to be, and the
  message leaves out "at line 0" when there was no `av_loc`.
- avcc: a struct from a non-struct (an undeclared function's int) is an
  "incompatible types" error, not an anvil crash.
- avcc on wasm32: `__builtin_` names other than `__builtin_wasm_` lost
  their prefix, so a `floor` made of `__builtin_floor` called itself and
  the memory builtins became imports.

## Unreleased (toward 1.0)

Added:

- A WebAssembly target (`AV_WASM32`, `#if ANVIL_HAS_WASM32`): clang's
  wasm32 C ABI, structured control flow from any CFG, relocatable
  objects for wasm-ld and whole WASI modules from `av_link`; setjmp and
  longjmp with the exception handling proposal; `av_callv`,
  `av_extern`, `av_wasmimport`, `av_wasmexport`; `av_wmemsize` and
  `av_wmemgrow` (memory.size and memory.grow), static chains,
  `__heap_base`, `_initialize` for libraries, the function table
  exported, `av_linkopts.wasmmaxpages` and `wasmstack`. avcc
  `-target wasm32-wasi` with wasi-libc.
- Memory orders for atomics: `av_aload_order`, `av_astore_order` (`AV_SEQCST`,
  `AV_RELAXED`, `AV_ACQUIRE`, `AV_RELEASE`, `AV_ACQREL`); relaxed and
  release stores are plain stores.
- `av_linkopts.exportdynamic` (avcc `-rdynamic`) and, hosted,
  `av_hostlibs`: link options for this machine's C library as gcc
  links.
- No C library needed by the core: `ANVIL_BUILTIN_JMP` (GCC's and
  clang's builtin setjmp) or the host's own `ANVIL_JMPBUF`,
  `ANVIL_SETJMP` and `ANVIL_LONGJMP` replace `<setjmp.h>`; built
  freestanding, the core needs only the compiler's `memcpy` and
  `memset`.
- The JIT takes thread-locals of objects (`av_jit_objs`, avcc `-run`)
  by general and local dynamic access, as gcc's and clang's `-fPIC`
  objects reach them: it serves their `__tls_get_addr`, with a block per
  thread. Local and initial exec access there is a clearer error.
- Out of memory: output functions change the module only in its home
  arena, so an output arena may be freed; running out there leaves the
  module usable.

Changed (the API freeze):

- `av_copy(f, t, dst, src)`: the type comes first, as in `av_load` and
  `av_cast` (it came last).
- `av_aloado` and `av_astoreo` are `av_aload_order` and
  `av_astore_order`.
- Unknown `av_global` flags are an error, as in `av_symflags`.
- The compatibility promise names the ABIs promised (wasm32's static
  chain, exported table, memory and `_initialize`) and what is not
  (`av_type` numbers beyond the `AV_` constants).
- `av_target` after making a type or function is an error.
- Scalar replacement through whole-aggregate copies (by-value struct
  temporaries in registers), overflow checks computed once, comparison
  identities folded.

Fixed:

- wasm32: `U8` and `U16` values were read as signed (and `I8`, `I16`
  as unsigned) of their own width by signed (unsigned) casts, division,
  shifts and comparisons; they are their value promoted to int, as on
  the other targets (`av_cast(I64, a U8 of 233)` gave -23).
- wasm32: `I128` parameters and arguments (also to `__divti3` and the
  other helpers) are two `i64` and results come through the hidden
  pointer, as clang passes `__int128` (they were refused, or passed by
  reference). A struct holding only an `I128` is refused there.
- wasm32: comparisons of 128-bit integers compared the high halves as
  32-bit (the lowering's comparisons now carry their operands' type).
- avcc: glibc's inline-only wrappers that pass on their variadic
  arguments (`__builtin_va_arg_pack`: `error.h` when optimizing,
  fortified printf) were refused; calls go to the external functions.
- A register-allocation list overflow (values reopened in a block wrote
  past it), sanitizer findings (an out-of-bounds lane-type read, shifts
  by 64), and avcc's `max_align_t` under `-std=c99`.

## 0.9.0 (2026-12-02): the 1.0 candidate

The `gaps` branch, from 0.1.0 (`known-good`) through b14d00f.

Added:

- An AArch64 Linux target (`av_target(m, AV_AARCH64)`): AAPCS64, an
  AArch64 encoder and code generator behind the shared optimizer and
  allocator, ELF objects and static executables, thread-locals through
  `tpidr_el0`, LDAXR/STLXR atomics. avcc `-target aarch64-linux-gnu`.
- A Windows x64 target (`AV_X86_64_WIN`): the Win64 ABI as mingw-w64 has
  it, COFF objects with `.pdata`/`.xdata`, and a PE linker for
  executables and DLLs (import libraries, DLL exports, TLS, base
  relocations, constructors, a built-in entry). avcc
  `-target x86_64-windows-gnu` with mingw-w64's headers and libraries.
- Vector values: `av_vector` types of 16 and 32 bytes in xmm and ymm
  registers, the arithmetic, comparisons and conversions lane by lane,
  `av_vconst`, `av_splat`, `av_lane`, `av_setlane`, `av_shuffle`,
  `av_select`, and `av_x86` for single SSE and AVX instructions. avcc
  compiles gcc's `<immintrin.h>` (SSE to AVX2, FMA, AES, PCLMUL).
- `av_cpu` and `av_hostcpu`: CPU features beyond SSE2 (popcnt, SSE4.1,
  LZCNT, BMI2, AVX, AVX2, FMA, SSE3, SSSE3, SSE4.2); avcc `-march=` and
  `-m` flags set them.
- Overflow-checked arithmetic (`av_addo`, `av_subo`, `av_mulo` and the
  unsigned forms); `av_min`, `av_max`, `av_umin`, `av_umax`; float
  `av_sqrt`, `av_fabs`, `av_floor`, `av_ceil`, `av_trunc`, `av_round`,
  `av_rint`, `av_copysign`, `av_fma`.
- `av_cold`: rarely run blocks laid out after the rest of the function.
- Alias classes: `av_loadc` and `av_storec` (avcc: C's effective types
  at `-O2`, `-fno-strict-aliasing`).
- `av_threads` and `av_hostthreads`: optimization and code generation on
  worker threads, with output identical to one thread. Modules compile
  and load in parallel threads race-free.
- `av_listing`: a built-in x86-64 disassembler that turns ELF objects into
  GNU assembler source assembling back to the same object; avcc `-S`.
- Linker: copy relocations, canonical PLT entries, GOTPCRELX relaxation,
  `.hash`, `__dso_handle`, `av_linkopts.asneeded`, shared libraries
  (`av_linkopts.shared`, `soname`, `av_pic`), static links against
  glibc's `libc.a` (IFUNC, static TLS).
- JIT: debug information registered with gdb through its JIT interface;
  the host's extern thread-locals.
- DWARF location lists for variables in optimized code.
- `ANVIL_VERSION_MAJOR`, `_MINOR`, `_PATCH` and the compatibility promise.
- avcc: MSVC `__asm` blocks, `__builtin_setjmp`, `__has_builtin`, more
  builtins, file-scope asm and `.s` files for every target,
  `__AVCC__`/`__AVCC_MINOR__`.

Changed:

- The optimizer: scalar replacement of stack slots, small memcpy/memset
  as loads and stores, load CSE and store forwarding, promotion of loop
  memory to registers, jump threading, loop rotation, tail duplication of
  dispatch blocks, inlining of static functions called once and of
  callees with structure parameters, division by constants as
  multiplication.
- The code generator: loads folded into ALU operations, compares and
  float arithmetic; `lea` for three-address adds; frame pointer omission
  at level 2 without debug information; caller-saved registers kept
  across calls when cheaper than memory; RDX and R11 allocatable;
  live-range splitting around loops under register pressure.
- `av_symflags` replaces a symbol's flags; unknown bits are an error.
- Compile time: liveness, SCCP and known bits made scalable (sqlite3.c at
  `-O2` compiles in fewer instructions than with 0.1.0).

Fixed:

- Scalar replacement widened narrow stores by the wrong sign (Redis at
  `-O2`).
- `x - c` rewritten as `x + -c` took the constant's type (mbedtls at
  `-O2`).
- Phis with an undefined operand, jump threading through inline asm,
  unsigned widening of small types, cast contracts, and a race in
  threaded code generation over vector constants.
- The JIT read the host's extern thread-locals wrongly.
- avcc: cleanup attributes, designated initializers, flexible array
  members of static objects, VLAs left by `goto`, `-g` records reached
  through typedef'd pointers, file-scope asm failures, intrinsics
  advertised where avcc has none.

## 0.1.0 (2026-11-25)

The first version (`master`, tagged `known-good`).

- The API: arenas, modules, types (integers to I128, F32, F64, the x87
  F80, pointers, structs, unions, arrays, complex), values, variables,
  stack slots, labels and structured control flow, calls of every
  shape, varargs, a static chain for nested functions, inline assembly
  with GCC constraints and asm goto, atomics, `av_stacksave`,
  `av_frameaddr`, vectors as aggregates, named sections, aliases,
  constructors, thread-locals, debug types.
- An x86-64 code generator for the System V ABI with a linear-scan
  register allocator, and an SSA optimizer (`av_optlevel`: SCCP, copy
  propagation, value numbering, LICM, DCE, inlining, tail calls at level
  2).
- ELF objects; a linker for static and dynamic executables (GOT, PLT,
  DT_NEEDED, symbol versions, `.eh_frame_hdr`), reading gcc's objects and
  `.a` archives; a JIT with thread-locals and unwind registration; DWARF
  line tables, functions, variables and types.
- Errors recorded, never fatal; arenas for all memory; no libc in the
  core.
- Tests: QBE's suite through a translator, random ABI and program tests
  against gcc, the encoder against GNU as, AFL fuzzers, gdb sessions.
- avcc, a C compiler from cparse and anvil, building real projects
  (SQLite, Lua, zlib, Redis and more; see `cc/CORPUS.md`).
