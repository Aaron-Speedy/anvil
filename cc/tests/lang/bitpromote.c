// an unsigned int bit-field narrower than int promotes to int (csmith
// seeds 20262 and 21234); a 32-bit one stays unsigned
#include <stdio.h>
#include <stdint.h>
struct S2 { unsigned f0 : 23; unsigned f1 : 27; unsigned w : 32; unsigned s : 4; };
__attribute__((noinline)) int le(int8_t a, struct S2 p) { return a <= p.f1; }
int main(void)
{
    struct S2 s = {0x7abcde, 0x5a5a5a5, 7, 7};
    long n1 = -s.f1, n2 = -s.w;
    long q1 = -90 / s.s, q2 = -90 / s.w;
    printf("%d %d %ld %ld %ld %ld %d %d\n", le(-3, s), -3 < s.w, n1, n2, q1, q2,
           (s.f0 - 0x800000) >> 4, (s.w - 8) > 0);
    return 0;
}
