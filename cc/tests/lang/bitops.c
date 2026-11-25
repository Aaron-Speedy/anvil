// __builtin_ctz/clz/popcount/parity/ffs/bswap in all widths (anvil ops)
#include <stdio.h>
#include <stdint.h>
static volatile uint64_t vals[] = {1, 2, 3, 0x80, 0x8000000000000000ull, 0xffffffffull, 0x100000000ull, 0x123456789abcdef0ull, 0xf0, 7, 0xffffffffffffffffull, 0x10, 0};
int main(void)
{
    unsigned long long h = 0;
    for (int i = 0; i < 13; i++) {
        uint64_t v = vals[i];
        unsigned u = (unsigned)v;
        h = h * 131 + (unsigned)__builtin_popcountll(v) + 7u * (unsigned)__builtin_popcount(u)
          + 11u * (unsigned)__builtin_parityll(v) + 13u * (unsigned)__builtin_parity(u)
          + 17u * (unsigned)__builtin_ffsll((long long)v) + 19u * (unsigned)__builtin_ffs((int)u)
          + __builtin_bswap64(v) + __builtin_bswap32(u) + __builtin_bswap16((uint16_t)u);
        if (v) h = h * 3 + (unsigned)__builtin_ctzll(v) + 5u * (unsigned)__builtin_clzll(v);
        if (u) h = h * 3 + (unsigned)__builtin_ctz(u) + 5u * (unsigned)__builtin_clz(u);
    }
    printf("%llu %d %d %d\n", h, __builtin_ctz(8), __builtin_clzll(1), __builtin_popcount(0xff));
    return 0;
}
