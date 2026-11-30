#!/bin/sh
# The linker on what gcc's objects and glibc ask of it: tests/link.sh AVCC
# Each check builds with avcc (anvil's linker) and compares with gcc.
AVCC=$(realpath "$1")
T=${TMPDIR:-/tmp}/anvil-link.$$
mkdir -p $T && cd $T || exit 1
pass=0 fail=0
ck() { n=$1; shift; if "$@" > $T/out 2>&1; then pass=$((pass+1)); else echo "$n: FAIL"; head -5 $T/out; fail=$((fail+1)); fi; }
same() { [ "$($1)" = "$($2)" ]; }   # two programs print the same

# Copy relocations and canonical PLT entries: gcc objects (PIE and not)
# take libc's data and functions without the GOT
cat > lib.c <<'X'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
extern char **environ;
void *fp_puts(void) { return (void *)puts; }
int g1(void *other)
{
    int n = 0;
    for (char **e = environ; *e; e++) n += !strcmp(*e, "LINKT=1");
    fprintf(stderr, "stderr %d\n", n);
    fprintf(stdout, "stdout %d %d %d\n", n, fp_puts() == other, fp_puts() == dlsym(RTLD_DEFAULT, "puts"));
    return 0;
}
X
cat > main.c <<'X'
#include <stdio.h>
#include <stdlib.h>
int g1(void *);
int main(void) { setenv("LINKT", "1", 1); return g1((void *)puts); }
X
gcc -O1 -fno-pie -c -o np.o lib.c && gcc -O1 -fpie -c -o pie.o lib.c
for o in np pie; do
    ck "copy relocations ($o)" sh -c "$AVCC -o $o main.c $o.o && [ \"\$(./$o 2>&1)\" = 'stderr 1
stdout 1 1 1' ]"
done
ck "JIT: data out of reach is an error" sh -c "! $AVCC pie.o -run main.c 2>&1 && $AVCC pie.o -run main.c 2>&1 | grep -q 'stderr out of range.*-fPIC'"

# Symbol versions: the default one (pthread_cond_init@@GLIBC_2.3.2), not the
# first in the library (@GLIBC_2.2.5)
cat > ver.c <<'X'
#include <stdio.h>
#include <pthread.h>
int main(void)
{
    pthread_condattr_t a; pthread_cond_t c;
    pthread_condattr_init(&a);
    pthread_condattr_setpshared(&a, PTHREAD_PROCESS_SHARED);
    puts(pthread_cond_init(&c, &a) ? "fail" : "ok");
}
X
ck "symbol versions" sh -c "$AVCC -o ver ver.c && [ \"\$(./ver)\" = ok ]"

# GOT loads of addresses defined in the link become lea (mov to lea)
cat > r1.c <<'X'
extern int x; int *px(void);
int main(void) { return !(px() == &x && x == 42); }
X
echo 'int x = 42; int *px(void) { return &x; }' > r2.c
ck "GOTPCRELX relaxed" sh -c "$AVCC -o r r1.c r2.c && ./r && objdump -d r | grep -q 'lea .*<x>' && ! objdump -d r | grep -q 'mov .*<x>'"

# As needed: libm only when something calls into it
echo 'int main(void) { return 0; }' > e.c
printf '#include <math.h>\nint main(int c, char **v) { return cos(c - 1.0) != 1; }\n' > m.c
ck "as needed" sh -c "$AVCC -o e e.c && ! readelf -d e | grep -q libm && $AVCC -o m m.c && ./m && readelf -d m | grep -q libm &&
    $AVCC -Wl,--no-as-needed -o e e.c && readelf -d e | grep -q libm"

# __dso_handle from the linker (crtbegin.o's job): 0 in an executable
cat > dso.c <<'X'
#include <stdio.h>
extern void *__dso_handle;
int __cxa_atexit(void (*)(void *), void *, void *);
static void bye(void *p) { puts(p); }
int dsotest(void) { printf("dso %d\n", __dso_handle == 0); return __cxa_atexit(bye, "bye", __dso_handle); }
X
echo 'int dsotest(void); int main(void) { return dsotest(); }' > dm.c
gcc -O1 -c dso.c
ck "__dso_handle" sh -c "$AVCC -o dm dm.c dso.o && [ \"\$(./dm)\" = 'dso 1
bye' ] && [ \"\$($AVCC dso.o -run dm.c)\" = 'dso 1
bye' ]"

rm -rf $T
echo "link tests: $pass passed, $fail failed"
[ $fail = 0 ]
