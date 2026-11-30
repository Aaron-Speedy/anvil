// GNU and C23 odds and ends: __label__, zero-length and flexible arrays,
// __auto_type, case ranges, labels as values, typeof_unqual, #embed,
// constexpr, nullptr, auto, [[attributes]], statement expressions
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
struct zero { int n; char tail[0]; };
struct flex { int n; int v[]; };
static const unsigned char blob[] = {
#embed "gnu_c23.c" limit(16)
};
constexpr int K = 6;
[[nodiscard]] static int classify(int c)
{
    switch (c) {
    case 'a' ... 'z': return 1;
    case '0' ... '9': return 2;
    [[fallthrough]];
    default: return 0;
    }
}
static int locallabel(int n)
{
    int r = 0;
    ({ __label__ out; for (int i = 0; i < n; i++) { if (i == 3) goto out; r += i; } out: ; });
    return r;
}
// typeof_unqual of a VLA: its elements unqualified, its length kept
static int unqualvla(int n)
{
    const int a[n];
    typeof_unqual(a) b;
    b[0] = 1;
    _Static_assert(__builtin_types_compatible_p(typeof_unqual(const int[2][3]) *, int (*)[2][3]), "unqual");
    return (int)(sizeof b / sizeof b[0]) + b[0];
}
int main(void)
{
    struct flex *f = malloc(sizeof *f + 4 * sizeof(int));
    f->n = 4;
    for (int i = 0; i < 4; i++) f->v[i] = i * K;
    struct zero *z = malloc(sizeof *z + 8);
    strcpy(z->tail, "tail");
    __auto_type x = 2.5;
    auto y = 7;
    typeof_unqual(const int) w = 9;
    w++;
    void *labs[] = {&&one, &&two};
    int hits = 0;
    goto *labs[0];
one:
    hits += 1;
    goto *labs[1];
two:
    hits += 10;
    int *np = nullptr;
    int s = ({ int t = 0; for (int i = 0; i < 5; i++) t += i; t; });
    printf("%d %s %g %d %d %d %d %d %d %d %d %zu %c\n", f->v[3], z->tail, x, y, w, classify('q'), classify('5'),
           locallabel(10), hits, np == nullptr, s, sizeof(struct zero), blob[3]);
    printf("%d\n", unqualvla(7));
    return 0;
}
