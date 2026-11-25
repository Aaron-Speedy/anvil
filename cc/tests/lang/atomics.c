// atomics under contention: builtins, _Atomic objects and stdatomic.h
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
enum { N = 4, ITERS = 20000 };
static long sum;
static _Atomic int counter;
static _Atomic unsigned char small;
static atomic_long viahdr;
static _Atomic double fsum;
static int lock;
static long guarded;
static unsigned bits;
static void *work(void *arg)
{
    long id = (long)arg;
    for (int i = 0; i < ITERS; i++) {
        __atomic_fetch_add(&sum, 2, __ATOMIC_SEQ_CST);
        __sync_fetch_and_sub(&sum, 1);
        counter++;
        counter += 2;
        small += 1;
        atomic_fetch_add(&viahdr, 3);
        if (i % 100 == 0) fsum += 0.5;
        while (__sync_lock_test_and_set(&lock, 1)) ;
        guarded++;
        __sync_lock_release(&lock);
        __atomic_or_fetch(&bits, 1u << id, __ATOMIC_RELAXED);
        int want = atomic_load(&counter);
        while (!atomic_compare_exchange_weak(&counter, &want, want + 1)) ;
    }
    return 0;
}
int main(void)
{
    pthread_t t[N];
    for (long i = 0; i < N; i++) pthread_create(&t[i], 0, work, (void *)i);
    for (int i = 0; i < N; i++) pthread_join(t[i], 0);
    long x = 5, old = __atomic_exchange_n(&x, 7, __ATOMIC_SEQ_CST);
    long e = 7, ok = __atomic_compare_exchange_n(&x, &e, 9, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    long e2 = 1, ok2 = __atomic_compare_exchange_n(&x, &e2, 11, 0, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
    unsigned char c = 0xf0; __atomic_fetch_nand(&c, 0x3c, __ATOMIC_SEQ_CST);
    printf("%ld %d %d %ld %g %ld %x\n", sum, counter, small, (long)viahdr, fsum, guarded, bits);
    printf("%ld %ld %ld %ld %ld %ld %x %d\n", old, x, ok, e, ok2, e2, c, __atomic_always_lock_free(8, 0));
    return 0;
}
