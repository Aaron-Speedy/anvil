// __builtin_frame_address and __builtin_return_address
#include <stdio.h>
__attribute__((noinline)) void *ret(void) { return __builtin_return_address(0); }
__attribute__((noinline)) int inner(void **outer)
{
    void **fp = __builtin_frame_address(0);
    return fp[0] == (void *)outer && __builtin_frame_address(1) == outer;
}
__attribute__((noinline)) int outer(void) { return inner(__builtin_frame_address(0)); }
int main(void)
{
    void *r = ret();
    printf("%d %d\n", outer(), r > (void *)main && (char *)r < (char *)main + 200);
    return 0;
}
