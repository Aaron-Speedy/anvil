// setjmp and longjmp: across calls, nested buffers, longjmp(b, 0) as 1
#include <setjmp.h>
#include <stdio.h>
static jmp_buf jb, jb2;
static int depth;
static void deep(int n)
{
    if (n == 0) longjmp(jb, 42);
    deep(n - 1);
}
static void inner(void)
{
    if (setjmp(jb2) == 0) { printf("inner set\n"); longjmp(jb2, 0); }
    printf("inner back\n");
}
int main(void)
{
    volatile int count = 0;
    int r = setjmp(jb);
    printf("setjmp %d count %d\n", r, count);
    if (count++ < 3) deep(5 + count);
    inner();
    volatile int x = 0;
    if (!setjmp(jb)) { x = 7; deep(1); }
    printf("x %d depth %d\n", x, depth);
    return 0;
}
