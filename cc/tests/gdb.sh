#!/bin/sh
# gdb on C compiled by avcc -g: cc/tests/gdb.sh AVCC
AVCC=$(realpath "$1")
cd "$(dirname "$0")" || exit 1
command -v gdb > /dev/null || { echo "avcc gdb tests: skipped (no gdb)"; exit 0; }
T=${TMPDIR:-/tmp}/avcc-gdb.$$
mkdir -p $T
# variables are checked unoptimized, and optimized where their registers
# have location lists (inlined code's have none)
cp dbg.c $T/ && (cd $T && AVCC_OPT=0 $AVCC -g -o dbg dbg.c && AVCC_OPT=2 $AVCC -g -o dbg2 dbg.c) ||
    { echo "build failed"; exit 1; }
fail=0
check() {
    what=$1; shift
    exe=dbg; case $what in -O2*) exe=dbg2;; esac
    printf 'set debuginfod enabled off\n%s\n' "$@" > $T/cmd
    gdb -batch -nx -x $T/cmd $T/$exe > $T/out 2>&1
    while read -r pat; do
        grep -q -- "$pat" $T/out || { echo "FAIL $what: missing '$pat'"; sed 's/^/    /' $T/out | tail -15; fail=1; return; }
    done
}
check "function breakpoint and backtrace" "break area" "run" "bt" "info args" "print *p" "print p->name" <<'P'
Breakpoint 1, area (p=.*, scale=2) at .*dbg.c:8
#1 .* total (n=3) at .*dbg.c:18
#2 .* main (argc=1, argv=.*) at .*dbg.c:26
{x = 1, y = 2, name = "a.*"}
P
check "line breakpoint, locals, step" "break dbg.c:9" "run" "info locals" "next" "print a" "finish" <<'P'
a = 2
10	    return a;
= 4
Value returned is \$.* = 4
P
check "stepping into and over" "break main" "run" "next" "step" "next" "next" "info locals" "print pts[2]" <<'P'
26	    int t = total(3);
total (n=3) at .*dbg.c:15
sum = 0
{x = 5, y = 6, name = "c.*"}
P
check "watch a local, until, up" "break total" "run" "watch sum" "continue" "continue" "up" "print ratio" <<'P'
Old value = 0
New value = 4
= 2.5
P
check "-O2: line breakpoint, backtrace, arguments, next" "break dbg.c:27" "run" "bt" "info args" "next" <<'P'
Breakpoint 1, main (argc=1, argv=0x.*) at .*dbg.c:27
argc = 1
#0 .*main .* at .*dbg.c:27
28	    return t != 88;
P
check "recursive and anonymous records" "ptype walk" "ptype chain1" "print chain1.next->v" "ptype anon" <<'P'
type = int (struct node \*)
    struct node \*next;
= 2
type = struct {
P
rm -rf $T
[ $fail = 0 ] && echo "avcc gdb tests: ok"
[ $fail = 0 ]
