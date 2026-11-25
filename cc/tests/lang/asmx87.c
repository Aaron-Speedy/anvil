// x87 control word instructions; "m" operands of an asm with no outputs
#include <stdio.h>
int main(void){ unsigned short cw, cw2; __asm__ __volatile__("fnstcw %0" : "=m"(cw)); cw2 = cw; __asm__ __volatile__("fldcw %0" : : "m"(cw2)); printf("%x\n", cw); return 0; }
