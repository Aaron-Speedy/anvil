#!/bin/sh
# Debug info under lldb, as tests/gdb.sh does it under gdb: a breakpoint by
# function and by line, the backtrace, arguments and locals, for the
# executable anvil links and for the code run in the JIT (lldb reads it
# through the GDB JIT interface: plugin.jit-loader.gdb.enable). Then avcc's
# -g code (cc/tests/dbg.c) when AVCC is given: blocks and an enum.
# Written without an lldb at hand (none was installed): patterns follow
# lldb's documented formats; adjust them on first contact.
cd "$(dirname "$0")/.." || exit 1
command -v lldb > /dev/null || { echo "lldb tests: skipped (no lldb)"; exit 0; }
T=${TMPDIR:-/tmp}/anvil-lldb.$$
mkdir -p $T
cc -std=c99 -w -o $T/mk tests/dbg.c && $T/mk $T || { echo "lldb tests: build failed"; exit 1; }
cc -std=c99 -w -DDBG_JIT -o $T/dbg-jit tests/dbg.c || exit 1
fail=0
check() {   # exe, description, lldb commands; expected patterns on stdin
    exe=$1; what=$2; shift 2
    { echo 'settings set plugin.jit-loader.gdb.enable on'; printf '%s\n' "$@"; } > $T/cmd
    lldb --no-lldbinit -b -s $T/cmd -- $exe $T > $T/out 2>&1
    while read -r pat; do
        grep -q -- "$pat" $T/out || { echo "FAIL $what ($(basename $exe)): missing '$pat'"; head -30 $T/out | sed 's/^/    /'; fail=1; return; }
    done
}
for exe in $T/dbg $T/dbg-jit; do
check $exe "break by function, backtrace, args" "b square" "run" "bt" "frame variable" <<'P'
stop reason = breakpoint 1
square(x=0) at dbg.c:3
sum(n=4) at dbg.c:11
main.* at .*dbg.c:20
(int) y =
P
check $exe "break by line, locals" "b dbg.c:12" "run" "frame variable s i" <<'P'
dbg.c:12
(int) s = 14
(int) i = 4
P
done
if [ -n "$AVCC" ]; then
    cp cc/tests/dbg.c $T/c.c && (cd $T && AVCC_OPT=0 $AVCC -g -o c c.c) || { echo "lldb tests: avcc build failed"; exit 1; }
    check $T/c "avcc: blocks, enum, const char *" "b c.c:60" "run" "frame variable x c msg" <<'P'
(int) x = 2
(color) c = GREEN
"hi"
P
fi
rm -rf $T
[ $fail = 0 ] && echo "lldb tests: ok"
[ $fail = 0 ]
