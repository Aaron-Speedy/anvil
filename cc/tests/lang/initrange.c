// GNU range designators evaluate their value once ([0 ... 1] = ++c);
// expressions of type void through a void pointer read nothing (tcc's
// tests2/90_struct-init.c and 119_random_stuff.c); a static object with
// its flexible array member initialized holds the elements (CPython's
// empty_keys_struct)
#include <stdio.h>
struct keys { long r; unsigned char a, b; unsigned v; long n; signed char ix[]; };
static struct keys empty = {7, 0, 0, 1, 0, {-1, -1, -1, -1, -1, -1, -1, -1}};
struct named { int n; char s[]; } named = {3, "abc"};
static int after = 99;
static void touch(void *pv, int i)
{
    i ? *pv : *pv;
    (void)*pv;
}
int main(void)
{
    int c = 0, x = 5;
    int a[4] = {[0 ... 1] = ++c, [2 ... 3] = ++c};
    struct { int v; } s[3] = {[0 ... 2] = {c++}};
    touch(&x, 1);
    printf("%d %d %d %d | %d %d %d | %d\n", a[0], a[1], a[2], a[3], s[0].v, s[1].v, s[2].v, c);
    static struct { int n; short d[]; } local = {2, {[1] = 20, 30}};
    printf("%d %d %s %d %d %d\n", empty.ix[0], empty.ix[7], named.s, local.d[1], local.d[2], after);
    return 0;
}
