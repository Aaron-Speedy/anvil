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
    // local labels by address and by call; indirect jumps through registers
    void *l1, *l2;
    int r;
    asm volatile("lea 1f(%%rip), %0\n\tcall 2f\n1:\n\tmovl $1, %%eax\n\tjmp 3f\n2:\n\tpop %1\n\t"
                 "lea 4f(%%rip), %%rax\n\tjmp *%%rax\n\tud2\n4:\n\tmovl $2, %%eax\n3:"
                 : "=r"(l1), "=c"(l2), "=a"(r) :: "memory", "cc");
    printf("%d %d\n", l1 == l2, r);
    return 0;
}
