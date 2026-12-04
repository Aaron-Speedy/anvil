// #pragma weak: a weak undefined function and variable (null when nothing
// defines them), and the a = b form (a weak alias)
#include <stdio.h>
#pragma weak missingfn
int missingfn(int);
#pragma weak missingvar
extern int missingvar;
int twice(int x) { return 2 * x; }
#pragma weak alsotwice = twice
int alsotwice(int);
int main(void)
{
    printf("%d\n", missingfn ? missingfn(3) : -1);
    printf("%d\n", &missingvar ? missingvar : -2);
    printf("%d\n", alsotwice(21));
    return 0;
}
