// avcc-only: MSVC __asm blocks (Intel syntax, C variables, labels, addresses)
#include <stdio.h>
int f(int x, int y) {
    int r, cnt = 0;
    __asm {
        mov eax, x
        add eax, y      ; sum
        imul eax, 3
        mov r, eax
    }
    __asm {
        mov ecx, 0
    top:
        add cnt, 2
        inc ecx
        cmp ecx, 5
        jl top
    }
    long arr[4] = {1, 2, 3, 4};
    long *p = arr;
    long s;
    __asm mov rax, p
    __asm mov rdx, qword ptr [rax + 8*2]
    __asm add rdx, [rax+8]
    __asm mov s, rdx
    return r + cnt + (int)s;
}
int main(void) { printf("%d\n", f(3, 4)); }
