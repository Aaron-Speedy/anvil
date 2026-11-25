## Language coverage

Every row has a test in `cc/tests/lang/` (run by `cc/tests/lang.sh`, which
compares with gcc at -O0, -O1, -O2 and in the JIT), unless it says
otherwise. The checklist is cparse's test cases and the Dialects section
of `cparse.h`.

| construct | status | test |
|---|---|---|
| C89 to C17, K&R definitions | yes | c-testsuite, tcc tests, csmith |
| C23: `constexpr`, `nullptr`, `auto`, `typeof`, `typeof_unqual`, `[[attributes]]`, `#embed`, `bool`, digit separators, `0b` literals | yes | gnu_c23.c, cparse c23.c |
| C23 `_BitInt(N)`, any N (up to 128 in registers, wider as limb arrays) | yes | bitint.c, bitint_big.c |
| `_Atomic`, `<stdatomic.h>`, `__atomic_*`, `__sync_*`, `__c11_atomic_*` | yes, real atomics | atomics.c |
| `_Complex` float, double, long double, integer complex; `__real__`, `__imag__`, `~` | yes (complex long double returns in st0/st1 as gcc) | complex.c |
| `__int128` | yes | int128.c |
| GNU vectors (`vector_size`), `__builtin_shuffle`, `__builtin_convertvector` | yes, lane by lane; one xmm register in calls | vector.c |
| x86 SIMD intrinsics (`__builtin_ia32_*`, `<immintrin.h>`) | no: would need AVX code generation | cparse simd.c fails |
| nested functions: calls, static chain, deep nesting | yes | nested.c |
| nested function addresses (trampolines) | yes: a per-thread pool of executable pages | nested.c |
| `__label__`, statement expressions, computed goto, case ranges, `__auto_type`, zero-length and flexible arrays | yes | gnu_c23.c, gotomany.c |
| inline assembly with constraints and named operands | yes (its own AT&T assembler for the common instructions) | (phase 1 asm test) |
| `asm goto` | yes | asmgoto.c |
| attributes: constructor/destructor (priorities), section, alias, weak, cleanup, used, aligned, packed, noinline, always_inline | yes | attrs.c |
| attributes: visibility, noreturn, format, nonnull, and the like | accepted; no effect on executables | |
| `__builtin_frame_address`, `__builtin_return_address` | yes | frameaddr.c |
| other `__builtin_*` (overflow checks, bit counts, `fpclassify`, math) | yes | various |
| thread-local storage, in executables and in the JIT | yes | tls.c |
| unwinding through compiled code (backtrace, exceptions), JIT too | yes | unwind.c |
| Clang blocks, `__block` | yes, with a minimal weak runtime | blocks.c |
| Clang nullability qualifiers | accepted | cparse blocks.c |
| MSVC: `__int64`, `__declspec(align, noinline, thread)`, `__forceinline` | yes | msvc.c |
| MSVC `__try`/`__finally`, `__leave` | yes | msvc.c |
| MSVC `__try`/`__except` | the handler never runs: Linux has no structured exceptions | msvc.c |
| MSVC inline assembly (`__asm { ... }`, Intel syntax) | no | |
| Windows target (`windows.c`), SDCC 8051 (`sdcc.c`), embedded dialects (`embedded.c`) | not applicable: other targets | |
| code with missing headers (`missing.c`) | rejected, as gcc does (cparse's guesses are errors in avcc) | |
