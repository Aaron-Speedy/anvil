url=https://musl.libc.org/releases/musl-1.2.5.tar.gz
# the x86_64 math files use inline asm with x87/SSE operands, which avcc
# does not take: musl's generic C versions are used instead
build() { rm -f src/math/x86_64/*.c; ./configure -q CC="$CC" CFLAGS="$CFLAGS" --target=x86_64-linux-musl --disable-shared > /dev/null && make -j${J:-4} AR=ar RANLIB=ranlib lib/libc.a lib/crt1.o > /dev/null && musltest; }
musltest() {
    cat > mt.c <<'C'
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
static int cmp(const void *a, const void *b) { return *(const int *)a - *(const int *)b; }
int main(void)
{
    int v[64]; char buf[256]; double s = 0;
    for (int i = 0; i < 64; i++) v[i] = (i * 7919) % 101;
    qsort(v, 64, sizeof *v, cmp);
    for (int i = 0; i < 2000; i++) s += sqrt(i) * sin(i * 0.01) + exp(-i * 0.001) + log1p(i);
    snprintf(buf, sizeof buf, "%d %d %.6f %.3e %s %ld", v[0], v[63], s, pow(2.5, 7.25), strstr("needle in hay", "in"), strtol("-12345", 0, 10));
    char *d = strdup(buf); size_t n = strlen(d);
    printf("%s | %zu %g %g\n", d, n, fmod(10.5, 3.25), atan2(1, -1));
    free(d);
    return 0;
}
C
    I="-nostdinc -I include -I obj/include -I arch/x86_64 -I arch/generic"
    $CC $CFLAGS $I -c -o mt.o mt.c && $CC -static -nostdlib -o mt lib/crt1.o mt.o lib/libc.a
}
check() { ./mt > /dev/null && echo 1/1 || echo 0/1; }
work() { ./mt; }
bench() { for i in $(seq 200); do ./mt > /dev/null; done; }
