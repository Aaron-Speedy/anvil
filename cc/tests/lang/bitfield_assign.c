// regression (csmith 2031): the value of a compound assignment to a
// bit-field is the value the field holds afterwards
#include <stdio.h>
struct s { signed f2 : 1; unsigned u : 3; int w : 5; };
int main(void)
{
    struct s x = {0, 0, 0};
    unsigned p = 7;
    int a = (x.f2 ^= p);
    int b = (x.u += 9);
    int c = ++x.w;
    x.w = 15;
    int d = ++x.w;
    int e = (x.w -= 20);
    printf("%d %d %d %d %d %d\n", a, b, c, d, e, x.f2);
    return 0;
}
