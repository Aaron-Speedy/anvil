#!/bin/sh
# The linker on what gcc's objects and glibc ask of it: tests/link.sh AVCC
# Each check builds with avcc (anvil's linker) and compares with gcc.
AVCC=$(realpath "$1")
A=$(cd "$(dirname "$0")/.." && pwd)
T=${TMPDIR:-/tmp}/anvil-link.$$
mkdir -p $T && cd $A && . tests/lib.sh && cd $T || exit 1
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

# Shared libraries: exported functions, data (copied by the executable),
# callbacks, TLS, constructors, jump tables; loaded at start (linked by gcc
# and by anvil) and by dlopen. Also gcc -fPIC objects in anvil's library
# (general dynamic TLS) and avcc -fPIC objects in gcc's.
mkdir so && cd so
cat > lib.c <<'X'
#include <stdio.h>
#include <stdlib.h>
int counter = 5;
const char *names[] = {"zero", "one", "two"};
__thread int tcount = 7;
static __thread int tlocal = 3;
static int inited;
__attribute__((constructor)) static void init(void) { inited = 1; }
int bump(void) { tlocal++; return ++counter + ++tcount + tlocal; }
int apply(int (*f)(int), int x) { return f(x) + inited; }
const char *name(int i) { return names[i]; }
int *counterp(void) { return &counter; }
int sw(int x) { switch (x) { case 0: return 10; case 1: return 11; case 2: return 12; case 3: return 13; case 4: return 14; default: return -1; } }
void hello(void) { printf("hello from lib %d\n", (int)abs(-3)); }
X
cat > main.c <<'X'
#include <stdio.h>
extern int counter; extern __thread int tcount;
int bump(void); int apply(int (*)(int), int); const char *name(int); int *counterp(void); int sw(int); void hello(void);
static int twice(int x) { return 2 * x; }
int main(void)
{
    hello();
    int b = bump();
    printf("%d %d %s %d\n", b, apply(twice, 20), name(2), sw(3));
    counter = 100;
    b = bump();
    printf("%d %d %d %d\n", *counterp(), b, tcount, counterp() == &counter);
    return 0;
}
X
cat > dl.c <<'X'
#include <stdio.h>
#include <dlfcn.h>
static int twice(int x) { return 2 * x; }
int main(int argc, char **argv)
{
    void *h = dlopen(argv[1], RTLD_NOW);
    if (!h) { printf("%s\n", dlerror()); return 1; }
    int (*bump)(void) = (int (*)(void))dlsym(h, "bump");
    int (*apply)(int (*)(int), int) = (int (*)(int (*)(int), int))dlsym(h, "apply");
    int *c = dlsym(h, "counter");
    int b = bump();
    printf("%d %d %d\n", b, apply(twice, 4), *c);
    return dlclose(h);
}
X
gcc -fPIC -O1 -c -o libg.o lib.c && gcc -shared -o libgcc.so libg.o && gcc -o want main.c -L. -lgcc -Wl,-rpath,'$ORIGIN' && gcc -o dg dl.c
ck "shared library (gcc executable)" sh -c "$AVCC -O1 -shared -Wl,-soname,libt.so -o libt.so lib.c && readelf -d libt.so | grep -q 'SONAME.*libt.so' &&
    gcc -o mg main.c -L. -lt -Wl,-rpath,'\$ORIGIN' && [ \"\$(./mg)\" = \"\$(./want)\" ]"
ck "shared library (anvil executable)" sh -c "$AVCC -o ma main.c -L. -lt && [ \"\$(LD_LIBRARY_PATH=. ./ma)\" = \"\$(./want)\" ]"
ck "shared library (dlopen)" sh -c "$AVCC -o da dl.c && [ \"\$(./da ./libt.so)\" = \"\$(./dg ./libgcc.so)\" ] && [ \"\$(./dg ./libt.so)\" = \"\$(./dg ./libgcc.so)\" ]"
ck "shared library of gcc -fPIC objects" sh -c "$AVCC -shared -o libg.so libg.o && readelf -r libg.so | grep -q DTPMOD64 &&
    gcc -o mg2 main.c -L. -lg -Wl,-rpath,'\$ORIGIN' && [ \"\$(./mg2)\" = \"\$(./want)\" ]"
ck "avcc -fPIC objects in gcc -shared" sh -c "$AVCC -O2 -fPIC -c -o liba.o lib.c && gcc -shared -o liba.so liba.o &&
    gcc -o mg3 main.c -L. -la -Wl,-rpath,'\$ORIGIN' && [ \"\$(./mg3)\" = \"\$(./want)\" ]"
ck "shared library needs -fPIC objects" sh -c "$AVCC -c -o np.o lib.c && ! $AVCC -shared -o np.so np.o 2>&1 && $AVCC -shared -o np.so np.o 2>&1 | grep -q 'compile with -fPIC'"
ck "general dynamic TLS in an executable" sh -c "$AVCC -o mx main.c libg.o && [ \"\$(./mx)\" = \"\$(./want)\" ]"
cd ..

# Through the API: read-only data holding addresses in a shared library;
# thread-locals in a static executable with the built-in start are an error
cat > api.c <<'X'
#define ANVIL_HOSTED
#include "anvil.h"
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
int main(void)
{
    av_arena a = av_newarena(1 << 20);
    av_module *m = av_new(&a);
    av_data *d = av_global(m, AV_S("msg"), AV_STATIC | AV_RDONLY);
    av_dbytes(d, "hi", 3);
    d = av_global(m, AV_S("tbl"), AV_RDONLY);
    av_daddr(d, AV_S("msg"), 0);
    av_fn *f = av_func(m, AV_S("get"), AV_PTR);
    av_ret(f, av_load(f, AV_PTR, av_sym(f, AV_S("tbl"))));
    av_linkopts lo = {0};
    lo.shared = 1;
    av_str so = av_link(&a, m, &lo);
    if (!so.data || !av_writefile("ro.so", so, 0)) return av_printerrors(m);
    void *h = dlopen("./ro.so", RTLD_NOW);
    char *(*get)(void) = h ? (char *(*)(void))dlsym(h, "get") : 0;
    puts(get ? get() : dlerror());
    m = av_new(&a);
    av_dint(av_global(m, AV_S("t"), AV_TLS), AV_I32, 1);
    f = av_func(m, AV_S("main"), AV_I32);
    av_ret(f, av_load(f, AV_I32, av_sym(f, AV_S("t"))));
    so = av_link(&a, m, 0);
    av_error *e = av_errors(m);
    puts(!so.data && e && strstr(e->msg.data, "start code") ? "tls error" : "no tls error");
}
X
ck "API: shared read-only data; static TLS" sh -c "gcc -w -I$A -o api api.c $(anvil_o -O0) && [ \"\$(./api)\" = 'hi
tls error' ]"

# Static executables against glibc: IFUNCs (strlen), static TLS (errno,
# __thread), threads, atexit, malloc; and IFUNCs of gcc objects, static and
# dynamic, PIE, non-PIE and PIC (function pointers equal)
cat > st.c <<'X'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <pthread.h>
__thread int tv = 3;
static void bye(void) { puts("bye"); }
static void *th(void *p) { tv += (int)(long)p; errno = 7; return (void *)(long)(tv + errno); }
int main(int argc, char **argv)
{
    atexit(bye);
    char *s = malloc(100);
    strcpy(s, "hello static");
    printf("%s %zu %d\n", s, strlen(s), argc);
    pthread_t t; void *r;
    pthread_create(&t, 0, th, (void *)5L);
    pthread_join(t, &r);
    errno = 0;
    printf("%ld %d %d\n", (long)r, tv, errno);
    free(s);
    return 0;
}
X
cat > ifn.c <<'X'
static int impl(void) { return 42; }
static int (*resolve(void))(void) { return impl; }
int answer(void) __attribute__((ifunc("resolve")));
int (*answerp(void))(void) { return answer; }
X
cat > ifm.c <<'X'
#include <stdio.h>
int answer(void); int (*answerp(void))(void);
int main(void) { int (*p)(void) = answer; printf("%d %d %d\n", answer(), p == answerp(), answerp()()); return 0; }
X
gcc -static -o stg st.c
ck "static glibc" sh -c "$AVCC -static -o st st.c && [ \"\$(./st)\" = \"\$(./stg)\" ] && ! readelf -lW st | grep -q INTERP &&
    ! readelf -n st | grep -q ABI && readelf -rW st | grep -q IRELATIVE"
for f in -fpie -fno-pie -fPIC; do
    ck "IFUNC ($f)" sh -c "gcc -O1 $f -c ifn.c && $AVCC -o ifm ifm.c ifn.o && [ \"\$(./ifm)\" = '42 1 42' ] &&
        $AVCC -static -o ifs ifm.c ifn.o && [ \"\$(./ifs)\" = '42 1 42' ]"
done
ck "IFUNC in the JIT is an error" sh -c "! $AVCC ifn.o -run ifm.c 2>/dev/null && $AVCC ifn.o -run ifm.c 2>&1 | grep -q 'IFUNC answer is not supported by the JIT'"

# An .eh_frame terminator in the middle (crtend.o) hides no FDE
echo 'int f2(int x) { return x + 1; }' > f2.c && gcc -c f2.c
echo 'int f2(int); int main(void) { return f2(-1); }' > fm.c
ck ".eh_frame terminators" sh -c "$AVCC -o fe fm.c \$(gcc -print-file-name=crtend.o) f2.o && ./fe && $AVCC -o fe2 fm.c f2.o &&
    [ \"\$(readelf -x .eh_frame_hdr fe | sed -n 3p | awk '{print \$4}')\" = \"\$(readelf -x .eh_frame_hdr fe2 | sed -n 3p | awk '{print \$4}')\" ]"

# Thread-locals of -fPIC objects in the JIT (general and local dynamic,
# through the JIT's own __tls_get_addr): a block per thread; local exec
# (no -fPIC) is an error
cat > tl.c <<'X'
static __thread int x = 5;
__thread int y;
int bump(void) { x += 1; y += 2; return x * 100 + y; }
X
cat > tm.c <<'X'
#include <stdio.h>
#include <pthread.h>
int bump(void);
static void *th(void *p) { (void)p; bump(); printf("thread %d\n", bump()); return 0; }
int main(void)
{
    int a = bump(), b = bump();
    pthread_t t;
    pthread_create(&t, 0, th, 0);
    pthread_join(t, 0);
    printf("main %d %d %d\n", a, b, bump());
    return 0;
}
X
gcc -O2 -fPIC -c -o tlp.o tl.c && gcc -O2 -fno-pic -c -o tln.o tl.c
ck "JIT: thread-locals of -fPIC objects" sh -c "[ \"\$($AVCC tlp.o -run tm.c -lpthread)\" = 'thread 704
main 602 704 806' ]"
ck "JIT: local exec thread-locals are an error" sh -c "! $AVCC tln.o -run tm.c 2>/dev/null && $AVCC tln.o -run tm.c 2>&1 | grep -q 'local exec thread-local access is not supported by the JIT'"

rm -rf $T
echo "link tests: $pass passed, $fail failed"
[ $fail = 0 ]
