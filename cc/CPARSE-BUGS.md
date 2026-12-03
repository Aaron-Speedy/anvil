# cparse bugs found by avcc

Each entry has a minimal reproduction, its state, and what avcc does about
it. The first ones are fixed in cparse commit 41c6b07 ("Fix bugs found by
avcc"), the last three on cparse's branch avcc-fixes (a42b2ad, d2d24f5, 7530bec
with 2b79187), each
with a regression test in cparse's own tests. Until that branch is merged,
build avcc against it with -DAVCC_CPARSE='"path/cparse.h"' (tests/run.sh:
CPARSE_H=path).

## Parameters: `func` is the enclosing function, not their own

Fixed (41c6b07; tests/api.c). `cp_sym.func` was set while the declarator
was parsed, before `curfunc` changed, so a top-level function's
parameters got `func == 0` and a nested function's got the outer one.

```c
int outer(int x)
{
    int add(int y) { return x + y; }   // y->func was outer, x->func 0
    return add(1);
}
```

avcc's workaround (a parameter-to-function map, `regparams`, `ownerof`)
is removed; it uses `func`.

## 128-bit constants are folded in 64 bits

Fixed as far as correctness goes (41c6b07; tests/cases/gnu.c, checked
against gcc). cparse holds constants in 64 bits, a 128-bit one as its
sign-extended value. Values beyond that were mostly left unknown, but
unsigned division, remainder and right shift of values of 2^127 or more,
`INT64_MIN / -1` and `-INT64_MIN` came out wrong. They are now unknown
too: a constant is never wrong, though one needing more than 64 bits is
not folded, e.g. `(unsigned __int128)1 << 100`.

avcc still folds 128-bit expressions itself (`i128eval`), for the values
cparse leaves unknown.

## Unknown struct members are not diagnosed

Fixed (41c6b07; tests/cases/warnings.c). A member that a complete struct
lacks was already warned about; one of an incomplete struct now is too.
autoconf's `AC_CHECK_MEMBERS` (`sizeof ac_aggr.member`) depends on the
compiler rejecting them:

```c
#include <sys/stat.h>
int main(void) { static struct stat s; return sizeof s.st_birthtim; }
```

cparse reports semantic mistakes as warnings; avcc makes this one an
error, as gcc does (its own check of the unit is removed).

## A conditional with a void operand is not void

Fixed (41c6b07; tests/cases/gnu.c). `c ? x : (void)0` took the other
operand's type instead of `void` (C11 6.5.15p5), so `_Generic` selected
the wrong association, or none. From tcc's tests2/33_ternary_op.c:

```c
int fp = 1;
int sel = _Generic((__typeof(fp ? 0L : (void)0) *)0, void *: 7, long *: 3);
```

## Negative array sizes are not diagnosed

Fixed (41c6b07; tests/cases/warnings.c): now a warning, which avcc makes
an error. The length was made 0 silently; curl's configure checks that
the compiler stops ("compiler halts on negative sized arrays").

```c
typedef char bad_t[sizeof(char) == sizeof(int) ? -1 : -1];
```

## Conflicting function declarations are not diagnosed

Fixed (41c6b07; tests/cases/warnings.c): a warning, an error in avcc.
curl's configure checks `int rand(int n);` after `<stdlib.h>`.

## ++ and -- on a compound literal

Fixed (41c6b07; tests/cases/gnu.c). `++(int){1}` was a parse error: the
operand was read as a unary expression, which in cparse does not include
compound literals.

## Some libc builtins are typed int

Fixed (a42b2ad; tests/cases/gnu.c). `__builtin_strncat`, `strdup`,
`memchr`, `strpbrk`, `stpcpy` and others missing from the builtin table
took the implicit `int` type, truncating the pointer they return. From
tcc's tests2/117_builtins.c, which crashed:

```c
char *p = __builtin_strncat(tmp, str, __builtin_strlen(str));
```

## A tag declared in an if condition outlives the statement

Fixed (d2d24f5; tests/cases/gnu.c). Selection and iteration statements
and their substatements are blocks (C11 6.8.4p3, 6.8.5p5); cparse gave
them no scope of their own. From tcc's tests2/129_scopes.c:

```c
enum { in = 0 };
if (sizeof(enum { in = 1 })) f();
_Static_assert(in == 0, "");
```

## typeof_unqual of an array keeps its elements' qualifiers

Fixed (7530bec; tests/cases/c23.c). An array type's qualifiers are its
elements' (C23), so `typeof_unqual(const int[2][3])` is `int[2][3]`; the
copy is a new type, and a VLA's semantic type now keeps its length
expression (2b79187), which avcc uses to find the length of either. From
tcc's tests2/156_typeof_unqual.c.

## transparent_union is not kept on the type

Fixed (cparse fb58937, branch transparent-union; tests/api.c). The
attribute was scanned and dropped, so avcc could not tell glibc's
`__SOCKADDR_ARG` (connect, accept) from a plain union. The union type now
has `CP_TF_TRANSPARENT`, set from its definition or a typedef of it, as
GCC changes the union itself. avcc passes a member-typed argument for such
a parameter as the first member, and rejects it for any other union.

```c
typedef union { struct sockaddr *a; } A __attribute__((transparent_union));
int connect(int, A, int);
int f(struct sockaddr *p) { return connect(0, p, 16); }   // fine
union U { int *p; };
int g(union U);
int h(int *p) { return g(p); }                            // an error
```
