#include <stdint.h>
// checked Int ops in a loop, as Core3 emits them
int64_t cloop(int64_t n) { int64_t s = 0, t; while (n > 0) { if (__builtin_sub_overflow(n, 1, &n)) __builtin_trap();
    if (__builtin_add_overflow(s, n, &t)) __builtin_trap(); if (__builtin_mul_overflow(t, 2, &s)) __builtin_trap(); s &= 0xffffff; } return s; }
// independent checked ops per element (throughput, not one chain)
int64_t cthru(int64_t const *x, int64_t n) { int64_t a = 0, b = 0, c = 0, d = 0;
    for (int64_t i = 0; i < n; i++) { int64_t v = x[i], t;
        if (__builtin_add_overflow(a, v, &a)) __builtin_trap();
        if (__builtin_sub_overflow(b, 1, &b)) __builtin_trap();
        if (__builtin_mul_overflow(v, 4, &t)) __builtin_trap();
        if (__builtin_sub_overflow(t, 3, &t)) __builtin_trap();
        c ^= t; d += v & 1; }
    return a + b + c + d; }
