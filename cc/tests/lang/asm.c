// inline assembly: register, memory and immediate operands, matching and
// named operands, read-write operands, local labels, clobbers
#include <stdio.h>
int main(void)
{
    long a = 5, b = 7, sum, x = 40, old;
    int bits = 0x50, top;
    unsigned lo, hi;
    asm("lea (%1,%2), %0" : "=r"(sum) : "r"(a), "r"(b));
    asm("bsr %1, %0" : "=r"(top) : "rm"(bits));
    asm("lock xaddq %0, %1" : "=r"(old), "+m"(x) : "0"(2L) : "memory");
    long cnt = 0;
    asm("xor %0, %0\n1:\n\tinc %0\n\tcmp $10, %0\n\tjl 1b" : "=&r"(cnt) : : "cc");
    long cur = 100, want = 100, nv = 9;
    asm("lock cmpxchgq %[nv], %[mem]" : [mem] "+m"(cur), "+a"(want) : [nv] "r"(nv) : "cc");
    asm("mull %3" : "=a"(lo), "=d"(hi) : "a"(0x80000000u), "rm"(6u) : "cc");
    long k = 3;
    asm("imul $7, %0" : "+r"(k));
    asm volatile("" ::: "memory");
    printf("%ld %d %ld %ld %ld %ld %u %u %ld\n", sum, top, old, x, cnt, cur, lo, hi, k);
    return 0;
}
