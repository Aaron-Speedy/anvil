// codegen attributes: constructor/destructor (with priorities), section
// with __start_/__stop_, alias, weak, cleanup, used, aligned
#include <stdio.h>
#include <stdlib.h>
static int order[8], norder;
__attribute__((constructor(200))) static void late(void) { order[norder++] = 200; }
__attribute__((constructor(101))) static void early(void) { order[norder++] = 101; }
__attribute__((constructor)) static void plain(void) { order[norder++] = 1; }
__attribute__((destructor)) static void bye(void) { printf("destructor\n"); }
struct entry { char const *name; int v; };
#define ENTRY(n, v) static struct entry const e_##n __attribute__((section("myset"), used)) = {#n, v}
ENTRY(one, 1);
ENTRY(two, 2);
ENTRY(three, 3);
extern struct entry const __start_myset[], __stop_myset[];
int real_fn(int x) { return x * 3; }
int alias_fn(int x) __attribute__((alias("real_fn")));
int gvar = 42;
extern int gvar_alias __attribute__((alias("gvar")));
__attribute__((weak)) int maybe(void);
__attribute__((weak)) int defaulted(void) { return 7; }
static void release(char **p) { printf("free %s\n", *p); }
static void unwind(int *p) { printf("unwind %d\n", *p); }
static int scoped(int n)
{
    char *a __attribute__((cleanup(release))) = "a";
    for (int i = 0; i < n; i++) {
        int c __attribute__((cleanup(unwind))) = i;
        if (i == 1) continue;
        if (i == 2) break;
    }
    {
        char *b __attribute__((cleanup(release))) = "b";
        if (n > 5) return 1;
    }
    return 0;
}
// goto out of a block into a sibling one runs the cleanup it leaves; a
// for declaration's cleanup runs when the loop ends; the attribute may
// follow the declarator's '*'
static void jumps(void)
{
    char *__attribute__((cleanup(release))) outer = "outer";
    int chk = 0;
    if (chk) {
    inside:
        {
            char *__attribute__((cleanup(release))) two = "two";
            printf("inside %d\n", chk);
        }
    }
    if (!chk) {
        char *__attribute__((cleanup(release))) one = "one";
        if (!chk++) goto inside;
    }
    for (__attribute__((cleanup(unwind))) int i = 0; i < 3; i++) {
        __attribute__((cleanup(unwind))) int j = 10 + i;
    }
    printf("loop done\n");
}
static int big __attribute__((aligned(64)));
int main(void)
{
    for (int i = 0; i < norder; i++) printf("ctor %d\n", order[i]);
    int sum = 0, n = 0;
    for (struct entry const *e = __start_myset; e < __stop_myset; e++) { sum += e->v; n++; }
    printf("set %d %d\n", n, sum);
    printf("alias %d %d\n", alias_fn(5), gvar_alias);
    printf("weak %d %d\n", maybe ? maybe() : -1, defaulted());
    printf("scoped %d\n", scoped(3));
    printf("scoped %d\n", scoped(9));
    jumps();
    printf("aligned %d\n", (int)((unsigned long)&big % 64));
    return 0;
}
