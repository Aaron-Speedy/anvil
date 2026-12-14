#!/bin/sh
# Debug info under gdb: breakpoints by line and function, backtraces,
# stepping, arguments, locals and a struct, for an executable linked by
# anvil, the same object linked by cc, and the code run in the JIT; and
# calls inlined at -O1 (DW_TAG_inlined_subroutine): a breakpoint in a
# function inlined twice over, the backtrace through both calls' lines.
cd "$(dirname "$0")/.." || exit 1
command -v gdb > /dev/null || { echo "gdb tests: skipped (no gdb)"; exit 0; }
T=${TMPDIR:-/tmp}/anvil-gdb.$$
mkdir -p $T
. tests/lib.sh
cc -std=c99 -w -o $T/mk tests/dbg.c $(anvil_o -O0) && $T/mk $T || { echo "gdb tests: build failed"; exit 1; }
cc -o $T/dbg-cc $T/dbg.o || exit 1
cc -o $T/inl-cc $T/inl.o || exit 1
cc -std=c99 -w -DDBG_JIT -o $T/dbg-jit tests/dbg.c $(anvil_o -O0) || exit 1
fail=0
check() {   # exe, description, gdb commands; expected patterns on stdin
    exe=$1; what=$2; shift 2
    printf 'set debuginfod enabled off\nset pagination off\nset breakpoint pending on\nset args %s\n' "$T" > $T/cmd
    printf '%s\n' "$@" >> $T/cmd
    gdb -batch -nx -x $T/cmd $exe > $T/out 2>&1
    while read -r pat; do
        if ! grep -q -- "$pat" $T/out; then
            echo "FAIL $what ($(basename $exe)): missing '$pat'"
            sed 's/^/    /' $T/out | grep -v "^    \(warning\|Download\)" | head -20
            fail=1
            return
        fi
    done
}
for exe in $T/dbg $T/dbg-cc $T/dbg-jit; do
check $exe "break by function, backtrace, args" "break square" "run" "bt" "info locals" <<'P'
Breakpoint 1, square (x=0) at .*dbg.c:3
#1 .* sum (n=4) at .*dbg.c:11
#2 .* main () at .*dbg.c:20
y = 
P
check $exe "break by line, locals" "break dbg.c:12" "run" "print s" "info locals" <<'P'
dbg.c:12
\$1 = 14
s = 14
i = 4
P
check $exe "step into, finish, next" "break dbg.c:20" "run" "step" "bt 1" "step" "step" "step" "finish" "next" <<'P'
sum (n=4) at .*dbg.c:9
square (x=0) at .*dbg.c:3
in sum (n=4) at .*dbg.c:11
Value returned is \$1 = 0
P
check $exe "next over calls, struct local" "break main" "run" "next" "next" "print p" "print p.f1" "next" "next" <<'P'
main () at .*dbg.c:19
20	    int r = sum(4);
{f0 = 1.5, f1 = 2.5}
= 2.5
21	    printf
22	    return !big(r);
P
check $exe "a mangled symbol's name, a _Bool" "break dbg.c:3" "run" "info symbol \$pc" "delete 1" "break big" "continue" "finish" "info line nolines" <<'P'
square (x=0) at .*dbg.c:3
dbg.square
No line number information available for address .* <nolines>
big (r=14) at .*dbg.c:16
Value returned is \$[0-9]* = true
P
check $exe "tbreak, until and frame info" "tbreak sum" "run" "up" "info frame" "down" "until 12" "print s" <<'P'
#1 .* main () at .*dbg.c:20
caller of frame
sum (n=4) at .*dbg.c:12
= 14
P
done
for exe in $T/inl $T/inl-cc; do
check $exe "inlined calls: break in one, backtrace" "break twice" "run" "bt" <<'P'
#0 .*twice .*at .*inl.c:3
#1 .*thrice .*at .*inl.c:7
#2 .*main .*at .*inl.c:11
P
done
rm -rf $T
[ $fail = 0 ] && echo "gdb tests: ok"
[ $fail = 0 ]
