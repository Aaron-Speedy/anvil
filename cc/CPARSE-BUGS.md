# cparse bugs found by avcc

Each entry has a minimal reproduction and the workaround in avcc, if any.

## Parameters: `func` is the enclosing function, not their own

`cp_sym.func` is documented as the enclosing function of a block-scope
entity. For parameters it is set while the declarator is parsed, before
`curfunc` changes, so a top-level function's parameters get `func == 0`
and a nested function's parameters get the outer function.

```c
int outer(int x)
{
    int add(int y) { return x + y; }   // y->func is outer, x->func is 0
    return add(1);
}
```

Workaround: avcc maps each parameter to its function from the definitions
(`regparams`, `ownerof` in cc/avcc.c).

## 128-bit constants are folded in 64 bits

Integer constant expressions of type `__int128` are folded with 64-bit
arithmetic, so values beyond 64 bits come out wrong (or `isconst` is left
unset for them). Example: `(unsigned __int128)1 << 100`.

Workaround: avcc folds 128-bit expressions itself (`i128eval`) and never
uses cparse's `cval` for them.

## Unknown struct members are not diagnosed

A member access naming no member of the struct is left untyped without
an error. Inside `sizeof`, which is folded, nothing ever notices, so
autoconf's `AC_CHECK_MEMBERS` (which uses `sizeof ac_aggr.member`)
finds members that do not exist.

```c
#include <sys/stat.h>
int main(void) { static struct stat s; return sizeof s.st_birthtim; }
```

Workaround: avcc walks the unit and reports every untyped member access.

## A conditional with a void operand is not void

`c ? x : (void)0` should have type `void` (C11 6.5.15p5). cparse gives it
the other operand's type (`long` below), so a `_Generic` on a type built
from it selects the wrong association, or none (`e->ref` stays null).
`_Generic((__typeof(fp ? 0L : (void)0) *)0, void *: 7, long *: 3)` is 7
with gcc and 3 with cparse. From tcc's tests2/33_ternary_op.c:

```c
int main(void)
{
    int fp = 1;
    _Generic((__typeof(fp ? 0L : (void)0) *){0}, void *: (void)0);
    return 0;
}
```

gcc accepts it; avcc reports "unsupported expression (GENERIC)". No
workaround: avcc relies on cparse's selection.
