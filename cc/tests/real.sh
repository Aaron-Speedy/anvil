#!/bin/sh
# Real programs built by avcc, checked against their own tests and gcc:
#   cc/tests/real.sh AVCC SRCDIR [LUATESTS]
# SRCDIR holds zlib-1.3.1, lua-5.4.7 and sqlite-amalgamation-3490100
# (cparse's corpus/src has them); LUATESTS is lua-5.4.7-tests.
AVCC=$(realpath "$1"); SRC=$(realpath "$2"); LT=$3
HERE=$(cd "$(dirname "$0")" && pwd)
T=${TMPDIR:-/tmp}/avcc-real.$$
mkdir -p $T
fail=0
note() { printf '%-28s %s\n' "$1" "$2"; [ "$2" = ok ] || fail=1; }

# zlib: its example test, and minigzip output equal to a gcc build's
cp -r $SRC/zlib-1.3.1 $T/z && cd $T/z
L="adler32.c compress.c crc32.c deflate.c gzclose.c gzlib.c gzread.c gzwrite.c infback.c inffast.c inflate.c inftrees.c trees.c uncompr.c zutil.c"
if $AVCC -o example test/example.c $L -I. && ./example > out.txt && grep -q "inflate with dictionary: hello, hello!" out.txt; then
    note "zlib example" ok; else note "zlib example" FAIL; fi
$AVCC -include unistd.h -o minigzip test/minigzip.c $L -I. && gcc -w -include unistd.h -o mg test/minigzip.c $L -I.
head -c 3000000 $AVCC > in.bin; cat $SRC/*/*.c >> in.bin 2>/dev/null
if ./minigzip < in.bin > a.gz && ./mg < in.bin > g.gz && cmp -s a.gz g.gz && ./minigzip -d < a.gz | cmp -s - in.bin; then
    note "zlib minigzip" ok; else note "zlib minigzip" FAIL; fi

# Lua: its test suite
cp -r $SRC/lua-5.4.7 $T/l && cd $T/l/src
if $AVCC -DLUA_USE_LINUX -o lua $(ls *.c | grep -v luac.c); then
    if [ -n "$LT" ]; then
        (cd $LT && $T/l/src/lua -e"_U=true" all.lua > $T/lua.out 2>&1)
        grep -q "final OK" $T/lua.out && note "lua test suite" ok || note "lua test suite" FAIL
    else
        echo 'print(string.format("%d %s", 6*7, "ok"))' | ./lua - | grep -q "42 ok" && note "lua" ok || note "lua" FAIL
    fi
else note "lua build" FAIL; fi

# SQLite: a workload, compared with a gcc build; and the same in the JIT
cp -r $SRC/sqlite-amalgamation-3490100 $T/s && cd $T/s
gcc -w -o sq-gcc shell.c sqlite3.c -lm && ./sq-gcc < $HERE/sqlwork.sql > g.txt
if $AVCC -o sq shell.c sqlite3.c && ./sq < $HERE/sqlwork.sql > a.txt && cmp -s a.txt g.txt; then
    note "sqlite shell" ok; else note "sqlite shell" FAIL; fi
if $AVCC sqlite3.c -run shell.c < $HERE/sqlwork.sql > j.txt && cmp -s j.txt g.txt; then
    note "sqlite shell (JIT)" ok; else note "sqlite shell (JIT)" FAIL; fi
rm -rf $T
exit $fail
