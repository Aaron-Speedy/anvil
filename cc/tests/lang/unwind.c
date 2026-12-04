// the unwinder walks through compiled code (in the JIT too, where the
// frames are registered with __register_frame)
#include <execinfo.h>
#include <stdio.h>
__attribute__((noinline)) static int depth(void)
{
    void *pcs[64];
    return backtrace(pcs, 64);
}
// (the volatile read after the call keeps the frames: a tail call would be a loop)
static volatile int zero;
__attribute__((noinline)) static int a(int n) { return n ? a(n - 1) + zero : depth(); }
int main(void)
{
    int base = depth(), deep = a(5);
    printf("%d\n", deep - base);
    return 0;
}
