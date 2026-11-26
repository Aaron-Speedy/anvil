// jump threading through a state machine whose blocks hold inline asm:
// an asm statement's operands are shared, so such blocks are not copied
#include <stdio.h>
static int run(const unsigned char *p, int n)
{
    int state = 0, acc = 0;
    for (int i = 0; i < n; i++) {
        int t = p[i] * 3 + state;
        if (state == 1) __asm__("" : "+r"(t));
        switch (state) {
        case 0: acc += t; state = 1; break;
        case 1: acc ^= t; state = p[i] & 1 ? 2 : 0; break;
        default: acc -= t; state = 0; break;
        }
    }
    return acc * 4 + state;
}
int main(void)
{
    unsigned char b[64];
    for (int i = 0; i < 64; i++) b[i] = (unsigned char)(i * 37 + 11);
    printf("%d %d\n", run(b, 64), run(b + 5, 40));
    return 0;
}
