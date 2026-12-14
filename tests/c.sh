#!/bin/sh
# The C target (AV_C): tests/c.sh AVCC [quick]
# Each cc/tests/lang/*.c (through avcc -target c, at -O0 and -O2) and
# each of $CPROGS (60) random programs (tests/progen.c, against gcc's
# build of the same code) becomes C, which every C and C++ compiler
# found must compile with no warning at -Wall -Wextra (C99 and C11; C++11
# and C++20; tcc) to a program that prints what gcc's does. A lang test
# that needs what the C target lacks (vectors, inline asm, x86
# intrinsics) is counted as skipped when avcc says so; an avcc-only test
# (gcc differs) is compared with its NAME.out. unwind, frameaddr and
# gotomany are only compiled (counted apart): their output is the C
# compiler's choice (tail calls, VLA space).
AVCC=$(realpath "$1")
cd "$(dirname "$0")/.." || exit 1
T=${TMPDIR:-/tmp}/anvil-c.$$
mkdir -p $T
. tests/lib.sh
cd cc/tests/lang || exit 1
CCS="gcc:-std=c99 gcc:-std=c11 clang:-std=c99 clang:-std=c11 tcc: g++:-std=c++11 g++:-std=c++20 clang++:-std=c++11 clang++:-std=c++20"
[ "$2" = quick ] && { CCS="gcc:-std=c99 g++:-std=c++11 tcc:"; CPROGS=${CPROGS:-20}; }
have=""
for c in $CCS; do command -v ${c%%:*} > /dev/null && have="$have $c"; done
pass=0 fail=0 skip=0 nrun=0
for f in *.c; do
    n=${f%.c}
    [ $n = hasbuiltin ] && { skip=$((skip+1)); echo "$n: skipped (its answers are per target)"; continue; }
    if head -1 $f | grep -q "avcc-only"; then cp $n.out $T/want   # (avcc's own output)
    else gcc -std=gnu23 -w -pthread -o $T/g $f -lm && timeout 60 $T/g > $T/want 2>&1 || { echo "$n: gcc failed"; fail=$((fail+1)); continue; }; fi
    r="" why=""
    case $n in   # compiled by every compiler, not run: what they print is the C compiler's choice
    unwind|frameaddr) why="needs guaranteed tail calls and frames";;
    gotomany) why="a VLA's space is kept until the return";;
    esac
    for o in 0 2; do
        if ! $AVCC -target c -O$o -c -o $T/$n.c $f 2> $T/err; then
            if grep -q "not supported\|only for x86-64\|alignment .* is above" $T/err; then r="skip"; break; fi
            r="$r O$o:avcc"; head -3 $T/err; continue
        fi
        for c in $have; do
            cc=${c%%:*} std=${c#*:} x="" w="-Wall -Wextra"
            case $cc in *++) x="-x c++";; tcc) w="-Wall";; esac
            [ $cc = tcc ] && grep -q 'AVC_TLS\|__atomic\|avc_fence\|avc_cld' $T/$n.c && continue
            if ! $cc $std $w -O1 -pthread -o $T/a $x $T/$n.c -lm > $T/err 2>&1 || [ -s $T/err ]; then
                r="$r O$o:$cc$std"; [ -n "$V" ] && head -5 $T/err; continue
            fi
            [ -n "$why" ] && continue
            timeout 60 $T/a > $T/got 2>&1 && cmp -s $T/want $T/got || r="$r O$o:$cc$std:run"
        done
    done
    if [ "$r" = skip ]; then skip=$((skip+1)); echo "$n: skipped ($(grep -m1 'not supported\|only for x86-64\|alignment .* is above' $T/err | cut -c1-100))"
    elif [ -n "$r" ]; then echo "$n:$r"; fail=$((fail+1))
    elif [ -n "$why" ]; then echo "$n: compiled, not run ($why)"; nrun=$((nrun+1))
    else pass=$((pass+1)); fi
done
# random programs (tests/progen.c): anvil's C against gcc's
P=${CPROGS:-60}
cc -std=c99 -O1 -w -o $T/progen ../../../tests/progen.c $(anvil_o -O1) || exit 1
for i in $(seq 1 $P); do
    r=""
    $T/progen $i c $T/m.c && gcc -std=c99 -w -O1 -c -o $T/m.o $T/m.c || { echo "seed $i: gen"; fail=$((fail+1)); continue; }
    for o in 0 2; do
        ANVIL_TARGET=c ANVIL_OPT=$o $T/progen $i o $T/p.c || { r="$r O$o:gen"; continue; }
        for c in $have; do
            cc=${c%%:*} std=${c#*:} x="" w="-Wall -Wextra"
            case $cc in *++) x="-x c++";; tcc) w="-Wall";; esac
            if ! $cc $std $w -O1 -c -o $T/p.o $x $T/p.c > $T/err 2>&1 || [ -s $T/err ]; then r="$r O$o:$cc$std"; [ -n "$V" ] && head -5 $T/err; continue; fi
            lf=""; [ $cc = tcc ] && lf="-Wl,--no-eh-frame-hdr $(ls /usr/lib/tcc/libtcc1.a /usr/local/lib/tcc/libtcc1.a 2>/dev/null | head -1)"   # (tcc's runtime; ld: its FDEs)
            gcc -o $T/x $T/m.o $T/p.o $lf -lm && timeout 10 $T/x > $T/got 2>&1 && tail -1 $T/got | grep -q same || r="$r O$o:$cc$std:run"
        done
    done
    [ -n "$r" ] && { echo "seed $i:$r"; fail=$((fail+1)); } || pass=$((pass+1))
done
# debugging: with -g, gdb on the compiled C shows the source's lines and names
if command -v gdb > /dev/null; then
    printf '#include <stdio.h>\nint sq(int n)\n{\n    int r = n * n;\n    return r;\n}\nint main(int argc, char **argv) { (void)argv; printf("%%d\\n", sq(argc + 6)); return 0; }\n' > $T/d.c
    if $AVCC -target c -g -O0 -c -o $T/dc.c $T/d.c && gcc -g -O0 -o $T/d $T/dc.c &&
       gdb -batch -ex 'break sq' -ex run -ex next -ex 'info locals' -ex 'p n' $T/d > $T/gdb 2>&1 &&
       grep -q 'd.c:4' $T/gdb && grep -q '^5[[:space:]]*return r;' $T/gdb && grep -q '^r = 49' $T/gdb && grep -q '= 7$' $T/gdb; then
        pass=$((pass+1))
    else
        echo "gdb: the source's lines or names missing"; fail=$((fail+1)); head -20 $T/gdb
    fi
fi
rm -rf $T
echo "C target ($(echo $have | tr ' ' ',')): $pass passed, $nrun compiled not run, $fail failed, $skip skipped"
[ $fail = 0 ]
