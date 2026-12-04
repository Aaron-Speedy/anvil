// Loads from earlier stores and loads of the same place, past stores to
// other fields of the object (Core3's particles: q->x += ..; q->y += ..;
// then q->x tested). Not past a store that may overlap: through another
// pointer, the same base at an overlapping offset or of another size, on
// one path of a branch, in a loop, in a call.
#include <stdio.h>
#include <stdint.h>

typedef struct { double x, y, vx, vy; } P;
typedef union { int64_t q; int32_t w[2]; uint8_t b[8]; } U;
struct node { struct node *next; int64_t v; };
static unsigned long long B(double d) { union { double d; unsigned long long u; } x; x.d = d; return x.u; }   // no %g in tests/a64rt.c

__attribute__((noinline)) void touch(P *p) { p->x += 0.25; }

__attribute__((noinline)) void step(P *ps, int64_t n)
{
    for (int64_t i = 0; i < n; i++) {
        P *q = &ps[i];
        q->x += q->vx; q->y += q->vy;
        if (q->x < 0 || q->x > 10) q->vx = -q->vx;
        if (q->y < 0 || q->y > 5) q->vy = -q->vy;
    }
}
__attribute__((noinline)) double alias2(P *p, P *q) { p->x = 1; q->x = 2; return p->x; }   // p == q
__attribute__((noinline)) double alias3(P *p, double *d) { p->y = 3; *d = 4; return p->y; }   // d == &p->y
__attribute__((noinline)) int64_t overlap(U *u) { u->q = 0x1111111122222222; u->w[1] = 7; return u->q; }
__attribute__((noinline)) int64_t bytes(U *u) { u->q = -1; u->b[3] = 0; return u->q + u->w[0]; }
__attribute__((noinline)) double branchy(P *p, int c) { p->x = 5; if (c) p->x = 6; else p->y = 9; return p->x + p->y; }
__attribute__((noinline)) double oneway(P *p, int c) { p->vx = 2; if (c) { p->vy = 3; } else { p->x = 1; } return p->vx * 10 + p->vy; }
__attribute__((noinline)) double called(P *p) { p->x = 1; touch(p); return p->x; }
__attribute__((noinline)) double looped(P *p, int n) { p->x = 1; for (int i = 0; i < n; i++) p->y += p->x, p->x += 1; return p->x + p->y; }
__attribute__((noinline)) int64_t list(struct node *a) { a->v = 3; a->next->v = 4; return a->v + a->next->v; }   // a->next may be a
__attribute__((noinline)) int64_t idx(int64_t *a, int64_t i, int64_t j) { a[i] = 1; a[i + 1] = 2; a[j] = 5; return a[i] + a[i + 1]; }
__attribute__((noinline)) int64_t idx2(int64_t *a, int64_t i) { a[i] = 10; a[i + 1] = 20; a[i - 1] = 30; return a[i] * 100 + a[i + 1] + a[i - 1]; }
__attribute__((noinline)) int32_t neg(int32_t *a) { int32_t *b = a + 4; b[-4] = 8; b[-3] = 9; a[1] += 1; return a[0] * 10 + b[-3]; }

int main(void)
{
    P ps[8];
    for (int i = 0; i < 8; i++) ps[i] = (P){i * 1.5, i * 0.7, 0.5 - i * 0.2, -0.25 + i * 0.1};
    for (int k = 0; k < 50; k++) step(ps, 8);
    double s = 0;
    for (int i = 0; i < 8; i++) s += ps[i].x * 3 + ps[i].y * 5 + ps[i].vx * 7 + ps[i].vy;
    printf("step %llx\n", B(s));
    P p = {0, 0, 0, 0};
    double d1 = alias2(&p, &p), d2 = alias3(&p, &p.y);
    printf("alias %llx %llx\n", B(d1), B(d2));
    U u;
    int64_t o1 = overlap(&u), o2 = bytes(&u);
    printf("overlap %llx %lld\n", (unsigned long long)o1, (long long)o2);
    double b1 = branchy(&p, 1), b2 = branchy(&p, 0), w1 = oneway(&p, 1), w2 = oneway(&p, 0);
    printf("branch %llx %llx %llx %llx\n", B(b1), B(b2), B(w1), B(w2));
    double c1 = called(&p), l1 = looped(&p, 5);
    printf("call %llx loop %llx\n", B(c1), B(l1));
    struct node n = {0, 0};
    n.next = &n;
    struct node m = {0, 0}, k = {0, 0};
    m.next = &k;
    int64_t a1 = list(&n), a2 = list(&m);
    printf("list %lld %lld\n", (long long)a1, (long long)a2);
    int64_t arr[8] = {0};
    int64_t i1 = idx(arr, 2, 3), i2 = idx(arr, 2, 5), i3 = idx2(arr, 3);
    int32_t ar[8] = {0};
    int32_t n1 = neg(ar);
    printf("idx %lld %lld %lld %d %d\n", (long long)i1, (long long)i2, (long long)i3, n1, ar[1]);
    return 0;
}
