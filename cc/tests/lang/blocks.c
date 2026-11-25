// avcc-only
// Clang blocks: captures by value and by reference (__block), block
// parameters and returns, Block_copy, blocks calling blocks
#include <stdio.h>
#include <stdlib.h>
void *_Block_copy(const void *);
void _Block_release(const void *);
typedef int (^intblock)(int);
static int apply(intblock b, int x) { return b(x); }
static intblock keep;
int main(void)
{
    int k = 3;
    intblock twice = ^(int v) { return v * k * 2; };
    k = 100;   // the block keeps its copy
    __block int total = 0;
    void (^add)(int) = ^(int v) { total += v; };
    for (int i = 1; i <= 4; i++) add(i);
    double (^scale)(double, double) = ^ double (double a, double b) { return a * b + k; };
    keep = _Block_copy(twice);
    int (^compose)(int) = ^(int v) { return apply(keep, v) + 1; };
    printf("%d %d %d %g %d\n", apply(twice, 4), twice(1), total, scale(1.5, 2), compose(5));
    _Block_release(keep);
    return 0;
}
