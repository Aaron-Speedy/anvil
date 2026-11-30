// Inlining functions that take and return structures by value
#include <stdio.h>
typedef struct { long a, b, c; } T;
typedef struct { int x, y; } P;
static inline __attribute__((always_inline)) T mk(long a, P p) { T t = {a, p.x, p.y + a}; return t; }
static P sw(P p) { P q = {p.y, p.x}; return q; }
static long sum(T t) { return t.a + 2*t.b + 3*t.c; }
int main(void) { long s = 0; for (int i = 0; i < 10; i++) { P p = {i, 2*i}; s += sum(mk(i, sw(p))); } printf("%ld\n", s); }
