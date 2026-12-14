#!/bin/sh
# avcc's driver: cc/tests/driver.sh AVCC
# - file-scope asm (.incbin) and .s sources on each target: the host, and
#   AArch64 (clang, qemu-aarch64-static) and Windows (mingw-w64, wine)
#   when they are there; linked in one step, and through -c objects
#   (merged with the target's ld -r) and -r
# - a file-scope asm that does not assemble fails the compile: exit
#   status 1 and no object
# - -g on a self-referential record through a typedef'd pointer
# - SIMD: SSE2 on x86-64 Linux; elsewhere none advertised, one clear error
# - an error is labelled error: (promoted cparse warnings too)
# - __has_builtin is true for every builtin avcc's builtin() tests for
# - atomic memory orders (x86-64 mov or xchg; AArch64 str/stlr/ldr/ldar),
#   -rdynamic, undeclared names in sizeof/_Alignof (max_align_t in C99)
# - the last -target wins (-target llvm -target c, and the reverse)
AVCC=$(realpath "$1")
SRC=$(cd "$(dirname "$0")/../.." && pwd)
T=${TMPDIR:-/tmp}/avcc-driver.$$
mkdir -p $T && cd $T || exit 1
pass=0 fail=0
bad() { echo "$1"; fail=$((fail+1)); }

printf 'ABCDEFGHIJ' > data.bin
cat > a.c <<'EOF'
#include <stdio.h>
__asm__(".section .rodata\n.globl blob\n.balign 16\nblob:\n.incbin \"data.bin\"\n.globl blob_end\nblob_end:\n.byte 0\n.text");
extern const unsigned char blob[], blob_end[], three[];
int count(void);
int main(void) { printf("%d %c %d %d\n", (int)(blob_end - blob), blob[2], count(), three[0]); return 0; }
EOF
cat > b.c <<'EOF'
__asm__(".section .rodata\n.globl two\ntwo:\n.incbin \"data.bin\", 1, 2\n.text");
extern const unsigned char two[];
int count(void) { return two[0] + two[1]; }
EOF
printf '\t.section .rodata\n\t.globl three\nthree:\n\t.byte 7\n' > c.s
printf '__asm__(".incbin \\"no-such-file.bin\\"");\nint main(void) { return 0; }\n' > missing.c
want="10 C 133 7"

# check NAME RUN AVCC-ARGS...: the program, built three ways, prints $want
check() {
    name=$1 run=$2; shift 2
    for how in one c r; do
        rm -f x x.exe *.o
        case $how in
        one) $AVCC "$@" -o x a.c b.c c.s $EXTRA ;;
        c)   $AVCC "$@" -c a.c && $AVCC "$@" -c b.c && $AVCC "$@" -c c.s && $AVCC "$@" -o x a.o b.o c.o $EXTRA ;;
        r)   $AVCC "$@" -c a.c && $AVCC "$@" -c b.c && $AVCC "$@" -c c.s && $AVCC "$@" -r -o ab.o a.o b.o c.o &&
             $AVCC "$@" -o x ab.o $EXTRA ;;
        esac > err 2>&1
        [ -f x ] || mv x.exe x 2>/dev/null
        got=$($run ./x 2>&1 | tr -d '\r')
        if [ "$got" = "$want" ]; then pass=$((pass+1)); else bad "$name $how: $got"; head -3 err; fi
    done
    rm -f missing.o
    if $AVCC "$@" -c missing.c > err 2>&1; then bad "$name: missing .incbin compiled"; else pass=$((pass+1)); fi
    grep -q 'file-scope asm does not assemble' err || bad "$name: no error for the missing .incbin"
    [ -f missing.o ] && bad "$name: missing .incbin left an object"
}

EXTRA= check host ""
mkdir -p rt
if command -v qemu-aarch64-static > /dev/null && echo 'int x;' | clang --target=aarch64-linux-gnu -x c -c -o /dev/null - 2>/dev/null; then
    clang --target=aarch64-linux-gnu -ffreestanding -fno-builtin -fno-stack-protector -nostdlib -w -O1 -c -o rt/rt.o $SRC/tests/a64rt.c &&
        EXTRA=$T/rt/rt.o check aarch64 qemu-aarch64-static -target aarch64-linux-gnu
else
    echo "aarch64: skipped"
fi
if command -v x86_64-w64-mingw32-gcc > /dev/null && command -v wine > /dev/null; then
    export WINEPREFIX=${ANVIL_WINEPREFIX:-${TMPDIR:-/tmp}/anvil-wineprefix} WINEDEBUG=-all
    export WINEDLLOVERRIDES="winedbg.exe=d;mscoree=d;mshtml=d"
    unset DISPLAY WAYLAND_DISPLAY
    timeout 60 wine cmd /c exit > /dev/null 2>&1   # (a new prefix is made here, not in a check)
    EXTRA= check windows "timeout 30 wine" -target x86_64-windows-gnu
    wineserver -k > /dev/null 2>&1
else
    echo "windows: skipped"
fi

# diagnostics that fail the compile say error:, never warning: (cparse
# reports these as warnings; avcc rejects them, as gcc does)
printf 'struct s;\nstatic int f(struct s *p) { return p->x; }\nstruct s { int x; };\nint main(void) { struct s v = {7}; return f(&v); }\n' > inc.c
printf 'int main(void) { foo_t x; return 0; }\n' > unk.c
# a struct assigned, initialized, returned or passed from an undeclared
# function's int (Core3: av_copy crashed on it)
printf 'typedef struct { char *beg, *end; void *ctx, *chain; } arena;\ntypedef struct { int x; arena ca; } state;\nstatic state *S;\nvoid init(void) { S->ca = mk(4096); }\n' > rec1.c
printf 'typedef struct { char *b, *e; void *c, *d; } A;\nA g;\nvoid h(void) { A x = mk(1); g = x; }\nA k(void) { return mk2(3); }\nvoid z(A);\nvoid q(void) { z(mk3(1)); }\n' > rec2.c
for f in rec1.c rec2.c; do
    if $AVCC -c -o x.o $f > err 2>&1; then bad "$f compiled"
    elif grep -q '^anvil:' err || ! grep -q 'error: incompatible types' err; then bad "$f: $(head -1 err)"
    else pass=$((pass+1)); fi
done
# ... but a union parameter of GNU C's transparent_union takes a member's
# type (Core3's repro: glibc's __SOCKADDR_ARG)
printf '#define _GNU_SOURCE\n#include <sys/socket.h>\nint f(int s, struct sockaddr *a) { return connect(s, a, 16); }\nint g(int s) { return accept(s, 0, 0); }\n' > tu.c
$AVCC -c -o x.o tu.c > err 2>&1 && pass=$((pass+1)) || { bad "tu.c:"; head -3 err; }
# ... and only then: a plain union parameter takes only the union
printf 'union u { int *p; long *q; };\nint f(union u);\nint g(int *p) { return f(p); }\n' > ntu.c
if $AVCC -c -o x.o ntu.c > err 2>&1; then bad "ntu.c compiled"
elif grep -q '^anvil:' err || ! grep -q 'error: incompatible types' err; then bad "ntu.c: $(head -1 err)"
else pass=$((pass+1)); fi
for f in inc.c unk.c; do
    if $AVCC -c -o x.o $f > err 2>&1; then bad "$f compiled"
    elif grep -q 'warning:' err || ! grep -q 'error:' err; then bad "$f: $(head -1 err)"
    else pass=$((pass+1)); fi
done

# -g: a record first reached through a typedef'd pointer it contains
printf 'typedef struct N *P;\nstruct N { P next; };\nint f(P n) { return n->next != 0; }\n' > rec.c
$AVCC -g -c -o x.o rec.c > err 2>&1 && pass=$((pass+1)) || { bad "-g rec.c:"; head -3 err; }

# SIMD: x86-64 Linux has SSE/SSE2 intrinsics (no MMX: __m64 is not
# compiled); Windows and AArch64 have none and advertise none, and using
# them is a single clear error there
printf '#if defined(__SSE__) || defined(__SSE2__) || defined(__MMX__) || defined(__ARM_NEON) || __has_builtin(__builtin_ia32_packssdw128)\n#error SIMD advertised\n#endif\n' > nosimd.c
printf '#if !defined(__SSE2__) || defined(__MMX__) || !__has_builtin(__builtin_ia32_packssdw128) || __has_builtin(__builtin_ia32_emms)\n#error SSE2 not advertised, or MMX advertised\n#endif\n' > hostsimd.c
$AVCC -E -o /dev/null hostsimd.c > err 2>&1 && pass=$((pass+1)) || bad "x86-64 SIMD predefines"
for t in "-target aarch64-linux-gnu" "-target x86_64-windows-gnu"; do
    $AVCC $t -E -o /dev/null nosimd.c > err 2>&1 && pass=$((pass+1)) || bad "SIMD predefined ($t)"
done
printf '#include <stdio.h>\n#include <emmintrin.h>\nint f(int *p) { __m128i v = _mm_loadu_si128((void *)p); v = _mm_add_epi32(v, v); return _mm_cvtsi128_si32(_mm_packs_epi32(v, v)); }\nint main(void) { int a[4] = {7, 2, 3, 4}; printf("%%d\\n", f(a)); return 0; }\n' > sse.c
rm -f x; $AVCC -O2 -o x sse.c > err 2>&1 && [ "$(./x)" = 262158 ] && pass=$((pass+1)) || { bad "SSE2 intrinsics:"; head -3 err; }
if $AVCC -target x86_64-windows-gnu -c -o x.o sse.c > err 2>&1; then bad "SSE intrinsics compiled for Windows"
else [ "$(grep -c 'error:' err)" = 1 ] && grep -q 'SIMD intrinsics are not supported' err && pass=$((pass+1)) || { bad "Windows SSE intrinsics:"; head -3 err; }; fi

# every builtin avcc tests for by name, __has_builtin has
sed -n '/^static av_val builtin(cp_node \*e, int \*done)$/,/^}/p' $SRC/cc/avcc.c |
    grep -o 'namedis(c, "__builtin_[a-z0-9_]*")' | grep -o '__builtin_[a-z0-9_]*' | sort -u |
    while read n; do printf '#if !__has_builtin(%s)\n#error no %s\n#endif\n' $n $n; done > hb.c
if [ -s hb.c ] && $AVCC -E -o /dev/null hb.c > err 2>&1; then pass=$((pass+1)); else bad "__has_builtin:"; head -5 err; fi

# atomic stores and loads by memory order: relaxed and release stores are a
# plain mov on x86-64 (only seq_cst is xchg); AArch64 str, stlr, ldr, ldar
cat > ao.c <<'EOF'
unsigned long x;
void rlx(unsigned long v) { __atomic_store_n(&x, v, __ATOMIC_RELAXED); }
void rel(unsigned long v) { __atomic_store_n(&x, v, __ATOMIC_RELEASE); }
void sc(unsigned long v) { __atomic_store_n(&x, v, __ATOMIC_SEQ_CST); }
unsigned long lrlx(void) { return __atomic_load_n(&x, __ATOMIC_RELAXED); }
unsigned long lacq(void) { return __atomic_load_n(&x, __ATOMIC_ACQUIRE); }
EOF
$AVCC -O2 -S -o ao.s ao.c > err 2>&1 && [ "$(grep -c 'xchg' ao.s)" = 1 ] && [ "$(grep -c 'mov %rdx,x(%rip)' ao.s)" = 2 ] &&
    pass=$((pass+1)) || { bad "x86-64 atomic store orders:"; grep -E 'xchg|x\(%rip\)' ao.s | head -5; }
if command -v llvm-objdump > /dev/null; then
    $AVCC -O2 -target aarch64 -c -o ao.o ao.c > err 2>&1 && llvm-objdump -d ao.o > ao.d &&
        [ "$(grep -cw stlr ao.d) $(grep -cw str ao.d) $(grep -cw ldar ao.d) $(grep -cw ldr ao.d)" = "2 1 1 1" ] &&
        pass=$((pass+1)) || { bad "AArch64 atomic orders:"; grep -wE 'stlr|str|ldar|ldr' ao.d | head -5; }
fi
# -rdynamic: dlsym finds the executable's own functions
cat > rd.c <<'EOF'
#include <dlfcn.h>
#include <stdio.h>
void hello(void) {}
int main(void) { printf("%s\n", dlsym(RTLD_DEFAULT, "hello") ? "found" : "not found"); return 0; }
EOF
rm -f x; $AVCC -rdynamic -o x rd.c -ldl > err 2>&1 && [ "$(./x)" = found ] && pass=$((pass+1)) || { bad "-rdynamic:"; head -3 err; }
rm -f x; $AVCC -o x rd.c -ldl > err 2>&1 && [ "$(./x)" = "not found" ] && pass=$((pass+1)) || bad "exported without -rdynamic"
# an undeclared name in sizeof or _Alignof is an error (max_align_t in C99)
printf '#include <stddef.h>\nint a = _Alignof(max_align_t);\n' > ma.c
if $AVCC -std=c99 -c -o x.o ma.c > err 2>&1; then bad "max_align_t accepted in C99"
else grep -q 'error: undeclared identifier max_align_t' err && pass=$((pass+1)) || bad "max_align_t: $(head -1 err)"; fi
$AVCC -std=c11 -c -o x.o ma.c > err 2>&1 && pass=$((pass+1)) || bad "max_align_t in C11: $(head -1 err)"
# the last -target wins, in either order (C and LLVM IR)
printf 'int main(void) { return 0; }\n' > tg.c
$AVCC -target llvm -target c -c -o tg.out tg.c > err 2>&1 && head -1 tg.out | grep -q 'C from anvil' && pass=$((pass+1)) || bad "-target llvm -target c: $(head -1 err)"
$AVCC -target c -target llvm -S -o tg.out tg.c > err 2>&1 && grep -q '^target triple = "x86_64' tg.out && pass=$((pass+1)) || bad "-target c -target llvm: $(head -1 err)"

cd / && rm -rf $T
echo "avcc driver tests: $pass passed, $fail failed"
[ $fail = 0 ]
