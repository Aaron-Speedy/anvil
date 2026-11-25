// GNU range designators evaluate their value once ([0 ... 1] = ++c);
// expressions of type void through a void pointer read nothing (tcc's
// tests2/90_struct-init.c and 119_random_stuff.c)
#include <stdio.h>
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
    return 0;
}
