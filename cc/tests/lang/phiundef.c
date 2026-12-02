// A loop that keeps the previous node (last = t; t = t->p[b]) with last
// undefined before it: last is not t's phi, whose value is the next node
// (Tcl's regex colormap, subblock, at -O1). The loop runs once here.
#include <stdio.h>
union tree { short c[256]; union tree *p[256]; };
static union tree top, fill, solid;
__attribute__((noinline)) static void sub(unsigned uc)
{
    int shift, level, b;
    union tree *t, *fillt, *lastt;
    t = &top;
    fillt = 0;
    for (level = 0, shift = 8; shift > 0; level++, shift -= 8) {
        b = (uc >> shift) & 255;
        lastt = t;
        t = lastt->p[b];
        fillt = &fill;
    }
    if (t == fillt) lastt->p[b] = &solid;
}
__attribute__((noinline)) static int walk(int *next, int n)
{
    int prev, i = 0;
    for (int k = 0; k < n; k++) {
        prev = i;
        i = next[i];
    }
    return n ? prev * 10 + i : -1;
}
int main(void)
{
    for (int i = 0; i < 256; i++) top.p[i] = &fill;
    sub(0x100);
    int next[] = {3, 0, 1, 2};
    printf("%d %d %d %d\n", top.p[1] == &solid, top.p[0] == &fill, walk(next, 1), walk(next, 3));
    return 0;
}
