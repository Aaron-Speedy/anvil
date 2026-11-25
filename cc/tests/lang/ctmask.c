// regression (mbedtls base64 at -O2): x - c as x + -c takes the constant in
// the operation's type; a u8 constant inlined into an i32 subtraction is no -c
#include <stdio.h>
#include <stdint.h>
static inline uintptr_t opaque(uintptr_t x) { volatile uintptr_t v = x; return v; }
static inline unsigned char in_range_if(unsigned char low, unsigned char high, unsigned char c, unsigned char t)
{
    const unsigned char co = (unsigned char) opaque(c);
    const unsigned char to = (unsigned char) opaque(t);
    unsigned low_mask = ((unsigned) co - low) >> 8;
    unsigned high_mask = ((unsigned) high - co) >> 8;
    return (unsigned char) (~(low_mask | high_mask)) & to;
}
unsigned char enc_char(unsigned char value)
{
    unsigned char digit = 0;
    digit |= in_range_if(0, 25, value, 'A' + value);
    digit |= in_range_if(26, 51, value, 'a' + value - 26);
    digit |= in_range_if(52, 61, value, '0' + value - 52);
    digit |= in_range_if(62, 62, value, '+');
    digit |= in_range_if(63, 63, value, '/');
    return digit;
}
int main(void)
{
    for (int i = 0; i < 64; i++) putchar(enc_char((unsigned char)i));
    putchar('\n');
    return 0;
}
