// times Core3's kernels (anvil-opt.c and ck2.c, from avcc or gcc): best of 5
#include <stdio.h>
#include <stdint.h>
#include <time.h>
int64_t collatz(int64_t), dec(int64_t), fib(int64_t), cloop(int64_t), cthru(int64_t const *, int64_t);
static int64_t arr[4096];
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }
int main(void)
{
    volatile int64_t sink = 0;
    double best[5] = {1e9, 1e9, 1e9, 1e9, 1e9};
    for (int i = 0; i < 4096; i++) arr[i] = i * 7919 % 1000;
    for (int rep = 0; rep < 5; rep++) {
        double t = now(); int64_t s = 0;
        for (int64_t n = 1; n < 300000; n++) s += collatz(n);
        sink += s; t = now() - t; if (t < best[0]) best[0] = t;
        t = now(); s = 0;
        for (int64_t n = 0; n < 100000000; n++) s += dec(n);
        sink += s; t = now() - t; if (t < best[1]) best[1] = t;
        t = now(); sink += fib(30); t = now() - t; if (t < best[2]) best[2] = t;
        t = now(); sink += cloop(200000000); t = now() - t; if (t < best[3]) best[3] = t;
        t = now(); for (int k = 0; k < 20000; k++) sink += cthru(arr, 4096); t = now() - t; if (t < best[4]) best[4] = t;
    }
    printf("collatz %6.2f ms  dec %6.2f ms  fib(30) %5.2f ms  cloop %6.2f ms  cthru %6.2f ms  (%lld)\n",
           best[0] * 1e3, best[1] * 1e3, best[2] * 1e3, best[3] * 1e3, best[4] * 1e3, (long long)sink);
    return 0;
}
