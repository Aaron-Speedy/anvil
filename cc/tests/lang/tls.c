// thread-local variables, initialized and not, from several threads
#include <pthread.h>
#include <stdio.h>
static __thread int counter = 5;
__thread long big[100];
_Thread_local char name[8] = "main";
static void *work(void *arg)
{
    long id = (long)arg;
    for (int i = 0; i < 1000; i++) { counter++; big[i % 100] += id; }
    name[0] = (char)('a' + id);
    return (void *)(long)(counter + big[7] + name[0]);
}
int main(void)
{
    pthread_t t[4];
    long r[4];
    for (long i = 0; i < 4; i++) pthread_create(&t[i], 0, work, (void *)i);
    for (int i = 0; i < 4; i++) { void *x; pthread_join(t[i], &x); r[i] = (long)x; }
    printf("%ld %ld %ld %ld %d %ld %s\n", r[0], r[1], r[2], r[3], counter, big[7], name);
    return 0;
}
