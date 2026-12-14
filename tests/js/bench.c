// Kernels to time the JavaScript target against wasm32 (tests/js/bench.sh):
// 32-bit integers (a sieve, CRC-32), 64-bit integers (xorshift64*,
// FNV-1a 64, Core3's checked arithmetic), doubles (n-body), memory and
// the C library (qsort, snprintf). Prints each kernel's best of 3 in ms
// and a checksum. bench N: 1/N of the work, the times multiplied by N
// (for an interpreter, node --jitless).
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec * 1e-6; }

__attribute__((noinline)) static uint32_t sieve(int n)
{
    static uint8_t comp[1 << 21];
    uint32_t count = 0;
    memset(comp, 0, (size_t)n);
    for (int i = 2; i < n; i++) {
        if (comp[i]) continue;
        count++;
        for (int j = 2 * i; j < n; j += i) comp[j] = 1;
    }
    return count;
}

__attribute__((noinline)) static uint32_t crc32(uint8_t const *p, size_t n, int rounds)
{
    uint32_t t[256], c = 0;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t x = i;
        for (int k = 0; k < 8; k++) x = x & 1 ? 0xedb88320u ^ (x >> 1) : x >> 1;
        t[i] = x;
    }
    for (int r = 0; r < rounds; r++) {
        c = ~c;
        for (size_t i = 0; i < n; i++) c = t[(c ^ p[i]) & 255] ^ (c >> 8);
        c = ~c;
    }
    return c;
}

__attribute__((noinline)) static uint64_t xorshift(int n)
{
    uint64_t x = 88172645463325252ull, s = 0;
    for (int i = 0; i < n; i++) {
        x ^= x >> 12; x ^= x << 25; x ^= x >> 27;
        s += x * 2685821657736338717ull;
    }
    return s;
}

__attribute__((noinline)) static uint64_t fnv(uint8_t const *p, size_t n, int rounds)
{
    uint64_t h = 0xcbf29ce484222325ull;
    for (int r = 0; r < rounds; r++)
        for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 0x100000001b3ull;
    return h;
}

__attribute__((noinline)) static int64_t cloop(int64_t n)   // Core3's checked Int ops (tests/bench/ck2.c)
{
    int64_t s = 0, t;
    while (n > 0) {
        if (__builtin_sub_overflow(n, 1, &n)) __builtin_trap();
        if (__builtin_add_overflow(s, n, &t)) __builtin_trap();
        if (__builtin_mul_overflow(t, 2, &s)) __builtin_trap();
        s &= 0xffffff;
    }
    return s;
}

typedef struct { double x, y, z, vx, vy, vz, m; } body;
__attribute__((noinline)) static double nbody(int steps)
{
    body b[5] = {{0, 0, 0, 0, 0, 0, 39.47841760435743},
                 {4.84, -1.16, -0.10, 0.606, 2.81, -0.025, 0.037},
                 {8.34, 4.12, -0.40, -1.01, 1.82, 0.008, 0.011},
                 {12.89, -15.11, -0.22, 1.08, 0.868, -0.010, 0.0017},
                 {15.37, -25.91, 0.179, 0.979, 0.594, -0.034, 0.002}};
    for (int s = 0; s < steps; s++) {
        for (int i = 0; i < 5; i++)
            for (int j = i + 1; j < 5; j++) {
                double dx = b[i].x - b[j].x, dy = b[i].y - b[j].y, dz = b[i].z - b[j].z;
                double d2 = dx * dx + dy * dy + dz * dz, mag = 0.01 / (d2 * sqrt(d2));
                b[i].vx -= dx * b[j].m * mag; b[i].vy -= dy * b[j].m * mag; b[i].vz -= dz * b[j].m * mag;
                b[j].vx += dx * b[i].m * mag; b[j].vy += dy * b[i].m * mag; b[j].vz += dz * b[i].m * mag;
            }
        for (int i = 0; i < 5; i++) { b[i].x += 0.01 * b[i].vx; b[i].y += 0.01 * b[i].vy; b[i].z += 0.01 * b[i].vz; }
    }
    return b[0].x + b[1].y + b[2].z;
}

static int cmp(void const *a, void const *b) { int x = *(int const *)a, y = *(int const *)b; return (x > y) - (x < y); }
__attribute__((noinline)) static uint32_t libc(int n)
{
    int *v = malloc(sizeof(int) * (size_t)n);
    uint32_t r = 1;
    for (int i = 0; i < n; i++) v[i] = (int)((uint32_t)i * 2654435761u >> 8);
    qsort(v, (size_t)n, sizeof *v, cmp);
    char buf[64];
    for (int i = 0; i < n; i += 16) r = r * 31 + (uint32_t)snprintf(buf, sizeof buf, "%d %.3f", v[i], v[i] / 7.0) + (uint8_t)buf[1];
    free(v);
    return r;
}

int main(int argc, char **argv)
{
    int d = argc > 1 ? atoi(argv[1]) : 1;
    static uint8_t data[1 << 20];
    for (size_t i = 0; i < sizeof data; i++) data[i] = (uint8_t)(i * 7 + (i >> 9));
    char const *names[] = {"sieve", "crc32", "xorshift64", "fnv64", "checked64", "nbody", "qsort+printf"};
    double best[7];
    uint64_t sum = 0;
    for (int k = 0; k < 7; k++) {
        best[k] = 1e30;
        for (int rep = 0; rep < 3; rep++) {
            double t = now();
            switch (k) {
            case 0: sum += sieve(2000000 / d); break;
            case 1: sum += crc32(data, sizeof data / (size_t)d, 20); break;
            case 2: sum += xorshift(20000000 / d); break;
            case 3: sum += fnv(data, sizeof data / (size_t)d, 20); break;
            case 4: sum += (uint64_t)cloop(20000000 / d); break;
            case 5: sum += (uint64_t)(nbody(2000000 / d) * 1000); break;
            case 6: sum += libc(300000 / d); break;
            }
            t = (now() - t) * d;
            if (t < best[k]) best[k] = t;
        }
        printf("%-13s %8.1f ms\n", names[k], best[k]);
    }
    printf("checksum %llu\n", (unsigned long long)sum);
    return 0;
}
