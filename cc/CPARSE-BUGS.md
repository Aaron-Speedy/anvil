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
