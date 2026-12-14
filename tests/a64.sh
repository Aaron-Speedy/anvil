#!/bin/sh
# AArch64 tests: tests/a64.sh [first] [count] [avcc]
# Needs qemu-aarch64-static and clang with the aarch64 target (for the C
# halves and tests/a64rt.c, a freestanding runtime); skipped without.
# - random programs (progen) for AArch64 at -O0..2, C halves by clang -O0
#   and -O2, linked by anvil: the output must equal the x86-64 run's
# - random calling-convention tests (abigen) against clang's AAPCS64, all
#   four pairings, linked by anvil and by ld.lld when it is there
# - tests/a64.c: hand-written cases, the same module on both targets, and
#   its code through llvm-objdump (every word an instruction or marked data)
# - avcc -target aarch64 on language tests, shared libraries (avcc -shared,
#   loaded and run by tests/a64so.c, linked against by ld.lld), and gdb on
#   its -g code through qemu's gdb stub (with ../cparse)
cd "$(dirname "$0")/.." || exit 1
first=${1:-1}
count=${2:-100}
AVCC=$3   # the avcc to test (tests/run.sh's), else built here
Q=qemu-aarch64-static
CL="clang --target=aarch64-linux-gnu -ffreestanding -fno-builtin -fno-stack-protector -nostdlib -ffp-contract=off -w"
if ! command -v $Q > /dev/null || ! echo 'int x;' | $CL -x c -c -o /dev/null - 2>/dev/null; then
    echo "a64 tests: skipped (needs $Q and clang for aarch64)"
    exit 0
fi
T=${TMPDIR:-/tmp}/anvil-a64.$$
mkdir -p $T
. tests/lib.sh
cc -std=c99 -O1 -w -o $T/progen tests/progen.c $(anvil_o -O1) && cc -std=c99 -O1 -w -o $T/abigen tests/abigen.c $(anvil_o -O1) &&
cc -std=c99 -O1 -w -rdynamic -o $T/hand tests/a64.c $(anvil_o -O1) -lm && $CL -O1 -c -o $T/rt.o tests/a64rt.c || exit 1
LLD=; command -v ld.lld > /dev/null && LLD=ld.lld && $CL -O1 -DA64RT_START -c -o $T/rts.o tests/a64rt.c
fail=0
note() { fail=$((fail+1)); echo "$1"; }
export ANVIL_TARGET
i=$first
while [ $i -lt $((first + count)) ]; do
    r=""
    # the reference: x86-64, gcc
    ANVIL_TARGET= $T/progen $i c $T/c.c && ANVIL_TARGET= $T/progen $i o $T/a.o &&
        cc -w -o $T/x $T/c.c $T/a.o && $T/x > $T/ref || r="$r x86"
    ANVIL_TARGET=aarch64
    $T/progen $i c $T/ca.c && $CL -O0 -c -o $T/c0.o $T/ca.c && $CL -O2 -c -o $T/c2.o $T/ca.c || r="$r gen"
    for o in 0 1 2; do
        [ -n "$r" ] && break
        c=c$((o / 2 * 2))
        ANVIL_OPT=$o $T/progen $i x $T/y $T/$c.o $T/rt.o && timeout 10 $Q $T/y > $T/out && cmp -s $T/ref $T/out || r="$r prog-O$o"
    done
    ANVIL_TARGET=
    [ -n "$r" ] && note "progen seed $i:$r"
    r=""
    ANVIL_TARGET=aarch64
    $T/abigen $i c $T/b.c && $CL -O1 -c -o $T/b.o $T/b.c || r="$r gen"
    for o in 0 2; do
        [ -n "$r" ] && break
        ANVIL_OPT=$o $T/abigen $i x $T/z $T/b.o $T/rt.o && timeout 10 $Q $T/z > $T/out || { r="$r run-O$o"; break; }
        : > $T/p1; : > $T/p2; : > $T/p3; : > $T/p4
        awk -v d=$T 'BEGIN {n = 1} /^--$/ {n++; next} {print > (d "/p" n)}' $T/out
        for k in 2 3 4; do cmp -s $T/p1 $T/p$k || r="$r abi$k-O$o"; done
        if [ -n "$LLD" ] && [ $o = 0 ]; then
            ANVIL_OPT=$o $T/abigen $i o $T/ba.o && $LLD -static -o $T/z2 $T/b.o $T/ba.o $T/rts.o &&
                timeout 10 $Q $T/z2 > $T/out2 && cmp -s $T/out $T/out2 || r="$r lld"
        fi
    done
    ANVIL_TARGET=
    [ -n "$r" ] && note "abigen seed $i:$r"
    i=$((i+1))
done
for o in 0 1 2; do
    ANVIL_OPT=$o $T/hand x86 > $T/h86 2>&1 || note "a64.c -O$o: x86 run failed"
    ANVIL_OPT=$o $T/hand a64 $T/h $T/rt.o > $T/herr 2>&1 && timeout 10 $Q $T/h > $T/ha 2>&1 || { note "a64.c -O$o: aarch64 build or run failed"; head -5 $T/herr; }
    cmp -s $T/h86 $T/ha || { note "a64.c -O$o: differs"; diff $T/h86 $T/ha | head -10; }
    ANVIL_PIC=1 ANVIL_OPT=$o $T/hand a64 $T/h $T/rt.o > $T/herr 2>&1 && timeout 10 $Q $T/h > $T/ha 2>&1 &&
        cmp -s $T/h86 $T/ha || note "a64.c -O$o, position-independent: differs"
    # every instruction decodes (tables are marked as data)
    if command -v llvm-objdump > /dev/null; then
        ANVIL_OPT=$o $T/hand a64 $T/h.o && llvm-objdump -d $T/h.o > $T/hd &&
            ! grep -E '<unknown>|udf' $T/hd > $T/hbad || { note "a64.c -O$o: undecodable code"; head -3 $T/hbad; }
    fi
done
# avcc -target aarch64: the language tests that need no more of a C library
# than tests/a64rt.c has (and no constructors: anvil's _start runs none)
CP=${CPARSE_H:-../cparse/cparse.h}   # (tests/run.sh's)
case "$CP" in /*) ;; *) CP=$PWD/$CP;; esac
if [ -n "$AVCC" ] || { [ -f "$CP" ] && cc -std=c99 -O1 -w "-DAVCC_CPARSE=\"$CP\"" -o $T/avcc cc/avcc.c -lm 2>/dev/null && AVCC=$T/avcc; }; then
    for n in agginline bigcopy bitfield_assign bitint bitint_big bitops bitpromote cold ctmask deadconst \
             divconst divshare fconst frameaddr gotomany initrange ldfwd msvc overflow ovfconst rangecheck switch tailrec x87union; do
        f=cc/tests/lang/$n.c
        if head -1 $f | grep -q avcc-only; then cp cc/tests/lang/$n.out $T/want
        else gcc -std=gnu23 -w -o $T/g $f -lm && $T/g > $T/want 2>&1 || { note "avcc $n: gcc failed"; continue; }; fi
        for o in 0 1 2; do
            $AVCC -target aarch64 -O$o -o $T/l $f $T/rt.o > $T/lerr 2>&1 && timeout 20 $Q $T/l > $T/got 2>&1 &&
                cmp -s $T/want $T/got || { note "avcc -target aarch64 -O$o $n: differs"; head -3 $T/lerr; }
        done
    done
    # clang -fPIC objects reach thread-locals by TLS descriptors: relaxed
    printf 'int printf(const char *, ...);\nextern _Thread_local int x;\n_Thread_local int y = 3, x = 40;\nint main(void) { x++; printf("%%d\\n", x + y); return 0; }\n' > $T/td.c
    $CL -O1 -fPIC -c -o $T/td.o $T/td.c && $AVCC -target aarch64 -o $T/td $T/td.o $T/rt.o &&
        [ "$(timeout 10 $Q $T/td)" = 44 ] || note "TLS descriptors"
    # shared libraries (Android's lib<name>.so): tests/a64so.c loads one as a
    # dynamic loader does and calls it; ld.lld links against it
    $CL -O1 -c -o $T/so.o tests/a64so.c && $AVCC -target aarch64 -o $T/a64so $T/so.o $T/rt.o || note "a64so: the loader"
    printf 'one two 49\n5 7 30 8\n12 42\n16; needed 1; relative 4, glob_dat 4, jump_slot 2, abs64 2\n' > $T/sowant
    printf 'int lib_main(int);\nint f(void) { return lib_main(1); }\n' > $T/sm.c && $CL -fPIC -c -o $T/sm.o $T/sm.c
    for o in 0 1 2; do
        $AVCC -target aarch64 -O$o -fPIC -shared -DA64SO_LIB -Wl,-soname,libt.so -o $T/libt.so tests/a64so.c > $T/soerr 2>&1 &&
            timeout 10 $Q $T/a64so $T/libt.so > $T/sogot 2>&1 && cmp -s $T/sowant $T/sogot ||
            { note "aarch64 shared library -O$o"; head -5 $T/soerr $T/sogot; }
        [ -z "$LLD" ] || $LLD -shared -o $T/sm.so $T/sm.o $T/libt.so || note "ld.lld against an aarch64 shared library -O$o"
    done
    # -Bsymbolic: its own globals bound to itself (RELATIVE, no lookups);
    # -z max-page-size=16384: segments aligned for 16 KiB pages (Android's)
    printf 'one two 49\n5 7 30 8\n12 42\n16; needed 1; relative 7, glob_dat 1, jump_slot 2, abs64 2\n' > $T/sowant
    $AVCC -target aarch64 -O1 -fPIC -shared -Wl,-Bsymbolic -Wl,-z,max-page-size=16384 -DA64SO_LIB -Wl,-soname,libt.so \
        -o $T/libt.so tests/a64so.c > $T/soerr 2>&1 &&
        timeout 10 $Q $T/a64so $T/libt.so > $T/sogot 2>&1 && cmp -s $T/sowant $T/sogot &&
        llvm-readelf -d $T/libt.so | grep -q 'SYMBOLIC' &&
        [ "$(llvm-readelf -l $T/libt.so | awk '$1 == "LOAD" { print $NF }' | sort -u)" = 0x4000 ] ||
        { note "aarch64 shared library, -Bsymbolic, 16 KiB pages"; head -5 $T/soerr $T/sogot; }
    # gdb through qemu's stub: a breakpoint, the backtrace, arguments
    if command -v gdb > /dev/null && gdb -batch -ex 'set architecture aarch64' > /dev/null 2>&1; then
        printf 'int leaf(int x) { return x * 3; }\nint mid(int a, int b) {\n    return leaf(a) + b;\n}\nint main(void) { return mid(4, 5) != 17; }\n' > $T/g.c
        port=$((20000 + $$ % 20000))
        $AVCC -target aarch64 -g -O0 -o $T/g $T/g.c > $T/gerr 2>&1 && { timeout 30 $Q -g $port $T/g > /dev/null 2>&1 & }
        for k in 1 2 3 4 5; do
            timeout 30 gdb -batch -ex 'set architecture aarch64' -ex 'set debuginfod enabled off' \
                -ex "target remote :$port" -ex 'break leaf' -ex continue -ex bt -ex up -ex 'p a * 10 + b' \
                -ex continue $T/g > $T/gout 2>&1
            grep -q 'Remote connection closed\|Connection refused' $T/gout || break
            sleep 1
        done
        grep -q '#2 .* in main () at .*g.c:5' $T/gout && grep -q '#1 .* in mid (a=4, b=5) at .*g.c:3' $T/gout &&
            grep -q '\$1 = 45' $T/gout && grep -q 'exited normally' $T/gout || { note "gdb on aarch64"; cat $T/gerr; tail -5 $T/gout; }
    fi
fi
rm -rf $T
echo "a64 tests: $count seeds, $fail failed"
[ $fail = 0 ]
