#!/bin/sh
# Which function does avcc miscompile? cc/tests/fnbisect.sh AVCC prog.c [cflags]
# Builds the program with gcc and with avcc (everything made non-static),
# then for each function links avcc's code with that one function taken
# from gcc's object; a run that prints what gcc's build prints names it.
AVCC=$1; SRC=$2; shift 2
T=${TMPDIR:-/tmp}/fnbisect.$$
mkdir -p $T
sed 's/^static //' $SRC > $T/p.c
gcc -w -O0 -fno-inline "$@" -c -o $T/g.o $T/p.c && $AVCC -w "$@" -c -o $T/a.o $T/p.c || exit 1
gcc -o $T/gx $T/g.o -lm && want=$($T/gx)
for f in $(nm $T/g.o | awk '$2=="T" && $3!="main" {print $3}'); do
    objcopy -W $f $T/a.o $T/a2.o
    args=$(nm $T/g.o | awk -v f=$f '$2 ~ /[TDBRC]/ && $3 != f {printf " -W %s", $3}')
    objcopy $args $T/g.o $T/g2.o
    gcc -o $T/m $T/a2.o $T/g2.o -lm 2>/dev/null && [ "$(timeout 10 $T/m)" = "$want" ] && echo "miscompiled: $f"
done
rm -rf $T
