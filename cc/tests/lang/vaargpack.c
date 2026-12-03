// glibc's inline-only wrappers that pass on their variadic arguments
// (__builtin_va_arg_pack: error.h at -O, fortified printf): avcc calls
// the external functions
// cflags: -O2 -D_FORTIFY_SOURCE=2
#include <stdio.h>
#include <error.h>
#include <errno.h>
static void prog(void) { fputs("prog: ", stderr); }
int main(void)
{
    error_print_progname = prog;
    char b[32];
    snprintf(b, sizeof b, "%d-%s", 42, "x");
    printf("%s %d\n", b, printf("%s\n", "fortified"));
    fflush(stdout);
    error(0, 0, "error %d", 7);
    return 0;
}
