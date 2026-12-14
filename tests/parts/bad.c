// What cannot cross parts: avcc's errors, with the function and line.
#include "../../parts/parts.h"

__server__ int secret(void) { return 42; }
__server__ __boundary__ int poke(int *p) { return *p; }

__client__ __boundary__ int peek(void)
{
    return secret();
}

__client__ __boundary__ int pokes(void)
{
    int x = 1;
    return poke(&x);
}
