// locals declared without an initializer inside a loop, assigned on some
// paths only (as Lua's tonumber macros do): each time the declaration is
// reached the old value is dead (av_undef), the assigned paths still work
#include <stdio.h>
static int tonum(int tag, double v, double *out)
{
    if (tag == 1) { *out = v; return 1; }
    if (tag == 2) { *out = (int)v; return 1; }
    return 0;
}
int main(void)
{
    double acc = 0;
    long iacc = 0;
    for (int i = 0; i < 1000; i++) {
        double n1, n2;
        long k;
        if (tonum(i % 3, i * 0.5, &n1) && tonum((i / 3) % 3, i * 0.25, &n2)) acc += n1 * n2;
        if (i & 1) k = i * 7;
        if (i & 1) iacc += k;
        switch (i % 4) {
        case 0: { double t; t = acc / (i + 1); acc -= t * 0.001; break; }
        case 1: { long u; if (i > 10) u = iacc; else u = 3; iacc ^= u >> 2; break; }
        default: break;
        }
    }
    printf("%.6f %ld\n", acc, iacc);
    return 0;
}
