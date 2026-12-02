// regression: a computed goto with more than 64 targets and many values
// live across the dispatch (phis with many arguments); a goto back before
// a VLA's declaration gives its space back (tcc's tests2/122_vla_reuse.c),
// as does one out of its block
#include <stdio.h>
__attribute__((noinline)) static int vlareuse(void)
{
    int n = 0, same = 1;
    char *first = 0;
again:;
    char x[n % 7 + 50];
    if (!first) first = x;
    same &= x == first;
    x[0] = (char)n;
    {
        char y[n % 5 + 20];
        y[0] = x[0];
        if (++n < 200000 && y[0] >= 0) goto again;
    }
    return same;
}
__attribute__((noinline)) long run(const unsigned char *pc)
{
    static void *tab[] = {&&l0, &&l1, &&l2, &&l3, &&l4, &&l5, &&l6, &&l7, &&l8, &&l9, &&l10, &&l11, &&l12, &&l13, &&l14, &&l15, &&l16, &&l17, &&l18, &&l19, &&l20, &&l21, &&l22, &&l23, &&l24, &&l25, &&l26, &&l27, &&l28, &&l29, &&l30, &&l31, &&l32, &&l33, &&l34, &&l35, &&l36, &&l37, &&l38, &&l39, &&l40, &&l41, &&l42, &&l43, &&l44, &&l45, &&l46, &&l47, &&l48, &&l49, &&l50, &&l51, &&l52, &&l53, &&l54, &&l55, &&l56, &&l57, &&l58, &&l59, &&l60, &&l61, &&l62, &&l63, &&l64, &&l65, &&l66, &&l67, &&l68, &&l69, &&l70, &&l71};
    long a = 1, b = 2, c = 3, d = 4, e = 5, f = 6, g = 7, h = 8, steps = 0;
#define NEXT steps++; goto *tab[*pc++]
    NEXT;
l0: a = a * 3 + b + 0; if (a & 1) b ^= 0; NEXT;
l1: b = b * 3 + e + 1; if (b & 1) e ^= 1; NEXT;
l2: c = c * 3 + h + 2; if (c & 1) h ^= 2; NEXT;
l3: d = d * 3 + c + 3; if (d & 1) c ^= 3; NEXT;
l4: e = e * 3 + f + 4; if (e & 1) f ^= 4; NEXT;
l5: f = f * 3 + a + 5; if (f & 1) a ^= 5; NEXT;
l6: g = g * 3 + d + 6; if (g & 1) d ^= 6; NEXT;
l7: h = h * 3 + g + 7; if (h & 1) g ^= 7; NEXT;
l8: a = a * 3 + b + 8; if (a & 1) b ^= 8; NEXT;
l9: b = b * 3 + e + 9; if (b & 1) e ^= 9; NEXT;
l10: c = c * 3 + h + 10; if (c & 1) h ^= 10; NEXT;
l11: d = d * 3 + c + 11; if (d & 1) c ^= 11; NEXT;
l12: e = e * 3 + f + 12; if (e & 1) f ^= 12; NEXT;
l13: f = f * 3 + a + 13; if (f & 1) a ^= 13; NEXT;
l14: g = g * 3 + d + 14; if (g & 1) d ^= 14; NEXT;
l15: h = h * 3 + g + 15; if (h & 1) g ^= 15; NEXT;
l16: a = a * 3 + b + 16; if (a & 1) b ^= 16; NEXT;
l17: b = b * 3 + e + 17; if (b & 1) e ^= 17; NEXT;
l18: c = c * 3 + h + 18; if (c & 1) h ^= 18; NEXT;
l19: d = d * 3 + c + 19; if (d & 1) c ^= 19; NEXT;
l20: e = e * 3 + f + 20; if (e & 1) f ^= 20; NEXT;
l21: f = f * 3 + a + 21; if (f & 1) a ^= 21; NEXT;
l22: g = g * 3 + d + 22; if (g & 1) d ^= 22; NEXT;
l23: h = h * 3 + g + 23; if (h & 1) g ^= 23; NEXT;
l24: a = a * 3 + b + 24; if (a & 1) b ^= 24; NEXT;
l25: b = b * 3 + e + 25; if (b & 1) e ^= 25; NEXT;
l26: c = c * 3 + h + 26; if (c & 1) h ^= 26; NEXT;
l27: d = d * 3 + c + 27; if (d & 1) c ^= 27; NEXT;
l28: e = e * 3 + f + 28; if (e & 1) f ^= 28; NEXT;
l29: f = f * 3 + a + 29; if (f & 1) a ^= 29; NEXT;
l30: g = g * 3 + d + 30; if (g & 1) d ^= 30; NEXT;
l31: h = h * 3 + g + 31; if (h & 1) g ^= 31; NEXT;
l32: a = a * 3 + b + 32; if (a & 1) b ^= 32; NEXT;
l33: b = b * 3 + e + 33; if (b & 1) e ^= 33; NEXT;
l34: c = c * 3 + h + 34; if (c & 1) h ^= 34; NEXT;
l35: d = d * 3 + c + 35; if (d & 1) c ^= 35; NEXT;
l36: e = e * 3 + f + 36; if (e & 1) f ^= 36; NEXT;
l37: f = f * 3 + a + 37; if (f & 1) a ^= 37; NEXT;
l38: g = g * 3 + d + 38; if (g & 1) d ^= 38; NEXT;
l39: h = h * 3 + g + 39; if (h & 1) g ^= 39; NEXT;
l40: a = a * 3 + b + 40; if (a & 1) b ^= 40; NEXT;
l41: b = b * 3 + e + 41; if (b & 1) e ^= 41; NEXT;
l42: c = c * 3 + h + 42; if (c & 1) h ^= 42; NEXT;
l43: d = d * 3 + c + 43; if (d & 1) c ^= 43; NEXT;
l44: e = e * 3 + f + 44; if (e & 1) f ^= 44; NEXT;
l45: f = f * 3 + a + 45; if (f & 1) a ^= 45; NEXT;
l46: g = g * 3 + d + 46; if (g & 1) d ^= 46; NEXT;
l47: h = h * 3 + g + 47; if (h & 1) g ^= 47; NEXT;
l48: a = a * 3 + b + 48; if (a & 1) b ^= 48; NEXT;
l49: b = b * 3 + e + 49; if (b & 1) e ^= 49; NEXT;
l50: c = c * 3 + h + 50; if (c & 1) h ^= 50; NEXT;
l51: d = d * 3 + c + 51; if (d & 1) c ^= 51; NEXT;
l52: e = e * 3 + f + 52; if (e & 1) f ^= 52; NEXT;
l53: f = f * 3 + a + 53; if (f & 1) a ^= 53; NEXT;
l54: g = g * 3 + d + 54; if (g & 1) d ^= 54; NEXT;
l55: h = h * 3 + g + 55; if (h & 1) g ^= 55; NEXT;
l56: a = a * 3 + b + 56; if (a & 1) b ^= 56; NEXT;
l57: b = b * 3 + e + 57; if (b & 1) e ^= 57; NEXT;
l58: c = c * 3 + h + 58; if (c & 1) h ^= 58; NEXT;
l59: d = d * 3 + c + 59; if (d & 1) c ^= 59; NEXT;
l60: e = e * 3 + f + 60; if (e & 1) f ^= 60; NEXT;
l61: f = f * 3 + a + 61; if (f & 1) a ^= 61; NEXT;
l62: g = g * 3 + d + 62; if (g & 1) d ^= 62; NEXT;
l63: h = h * 3 + g + 63; if (h & 1) g ^= 63; NEXT;
l64: a = a * 3 + b + 64; if (a & 1) b ^= 64; NEXT;
l65: b = b * 3 + e + 65; if (b & 1) e ^= 65; NEXT;
l66: c = c * 3 + h + 66; if (c & 1) h ^= 66; NEXT;
l67: d = d * 3 + c + 67; if (d & 1) c ^= 67; NEXT;
l68: e = e * 3 + f + 68; if (e & 1) f ^= 68; NEXT;
l69: f = f * 3 + a + 69; if (f & 1) a ^= 69; NEXT;
l70: g = g * 3 + d + 70; if (g & 1) d ^= 70; NEXT;
l71: return a + b * 3 + c * 5 + d * 7 + e * 11 + f * 13 + g * 17 + h * 19 + steps;
}
int main(void)
{
    printf("vla %d\n", vlareuse());
    unsigned char code[400];
    unsigned x = 12345;
    for (int i = 0; i < 399; i++) { x = x * 1103515245 + 12345; code[i] = (unsigned char)((x >> 16) % 71); }
    code[399] = 71;
    printf("%ld\n", run(code));
    return 0;
}
