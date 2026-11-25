# cparse bugs found by avcc

Each entry has a minimal reproduction, its state, and what avcc does about
it. All of them are fixed in cparse commit 41c6b07 ("Fix bugs found by
avcc"), each with a regression test in cparse's own tests.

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
