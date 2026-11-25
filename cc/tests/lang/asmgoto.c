// asm goto: jumps from inline assembly to C labels, by number and name
#include <stdio.h>
static int classify(long x)
{
    asm goto("test %0, %0\n\tjz %l[zero]\n\tjs %l2" : : "r"(x) : "cc" : zero, negative);
    return 1;
zero:
    return 0;
negative:
    return -1;
}
static int loop(int n)
{
    int count = 0;
again:
    count++;
    asm goto("cmpl %1, %0\n\tjl %l2" : : "r"(count), "r"(n) : "cc" : again);
    return count;
}
int main(void)
{
    printf("%d %d %d %d\n", classify(5), classify(0), classify(-3), loop(7));
    return 0;
}
