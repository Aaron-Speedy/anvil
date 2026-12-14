#!/bin/sh
# The JVM (AV_JVM): tests/jvm.sh [AVCC]
# tests/jvmapi.c's jars (a library whose exports Java code calls, with an
# import of java.lang.Math, and memory read and written from Java; a program as class
# file version 49; the error for a method over 64 KiB); avcc's language
# tests that are not about x86, threads, setjmp, long double or LP64,
# built by avcc -target jvm at -O0 and -O2 and run by java -Xverify:all,
# their output compared with gcc -m32's (ILP32 as the JVM's C, SSE math)
# or NAME.out; one built with -g, its LineNumberTable and
# LocalVariableTable checked with javap; files (tests/jvmfiles.c) as
# gcc's build has them. Needs java, javac and javap
# (OpenJDK); skips without them.
cd "$(dirname "$0")/.." || exit 1
AVCC=${1:-$PWD/avcc}
for t in java javac javap; do
    command -v $t > /dev/null || { echo "jvm tests: skipped (no $t)"; exit 0; }
done
T=${TMPDIR:-/tmp}/anvil-jvm.$$
mkdir -p $T
. tests/lib.sh
J="java -Xverify:all -XX:TieredStopAtLevel=1"
# avcc's C library for the JVM, compiled once
$AVCC -target jvm -O2 -c -o $T/libc.o cc/jvm/libc.c || { echo "jvm tests: cc/jvm/libc.c does not compile"; exit 1; }
export AVCC_JVMLIBC=$T/libc.o
pass=0 fail=0
note() { echo "$1"; fail=$((fail+1)); }
# the API
cat > $T/Use.java <<'JAVA'
public class Use {
    public static void main(String[] a) {
        int p = Lib.greeting();
        Lib.putDouble(64, -2.5);
        Lib.putShort(71, (short)-3);   // across two words
        System.out.println(Lib.fact(20) + " " + Lib.indirect(1) + " " + Lib.indirect(3) + " " + Lib.indirect(9) + " "
            + Lib.dist(3, 4) + " " + Lib.bump() + " " + Lib.bump() + " " + Lib.getString(p) + " " + Lib.getShort(71)
            + " " + Lib.getByte(72) + " " + Lib.getInt(p + 3));
    }
}
JAVA
if cc -std=c99 -w -I. -o $T/api tests/jvmapi.c $(anvil_o -O0) -lm && (cd $T && ./api) > $T/err 2>&1 && grep -q "too large for the JVM" $T/err; then
    (cd $T && for o in 0 2; do javac -cp lib$o.jar -d u$o Use.java && $J -cp lib$o.jar:u$o Use; $J -jar prog$o.jar; echo "exit $?"; done) > $T/got 2>&1
    cat > $T/want <<'OUT'
2432902008176640000 10 20 -1 5.0 42 43 hi from C -3 -1 1836020326
hello from anvil
exit 41
2432902008176640000 10 20 -1 5.0 42 43 hi from C -3 -1 1836020326
hello from anvil
exit 41
OUT
    cmp -s $T/want $T/got && pass=$((pass+1)) || { note "API: differs"; diff $T/want $T/got | head; }
    [ "$(unzip -p $T/prog0.jar Prog.class | od -An -j6 -N2 -tu1 | tr -d ' ')" = "049" ] || note "API: not version 49"
else note "API: $(head -c 300 $T/err)"; fi
# language tests
for f in cc/tests/lang/*.c; do
    n=$(basename $f .c)
    case $n in asm*|avx|sse|x87union|msasm|msvc|vector|threadasm|tls|unwind|atomics|frameaddr|builtin_setjmp|setjmp|hasbuiltin|nested|sockets|attrs|vaargpack|mathops|bitint|int128|switch) continue;; esac
    if head -1 $f | grep -q avcc-only; then cp cc/tests/lang/$n.out $T/want
    else gcc -m32 -msse2 -mfpmath=sse -std=gnu23 -w -o $T/g $f -lm 2> /dev/null && $T/g > $T/want 2>&1 || { note "$n: gcc -m32 failed"; continue; }; fi
    r=""
    for o in 0 2; do
        $AVCC -target jvm -O$o -o $T/a.jar $f 2> $T/err && (cd $T && timeout 120 $J -jar a.jar) > $T/got 2>&1 && cmp -s $T/want $T/got || r="$r O$o"
    done
    [ -z "$r" ] && pass=$((pass+1)) || note "$n:$r"
done
lang=$((pass - 1))
# debug information: lines and named locals for jdb
cat > $T/dbg.c <<'C'
static int square(int x)
{
    int y = x * x;
    return y;
}
int main(void) { int total = 0; for (int i = 1; i <= 3; i++) total += square(i); return total == 14 ? 0 : 1; }
C
if $AVCC -g -target jvm -O0 -c -o $T/dbg.class $T/dbg.c && javap -l -p $T/dbg.class > $T/l 2>&1 &&
   grep -q "line 3: " $T/l && grep -q "x   I" $T/l && grep -q "y   I" $T/l && grep -q "total   I" $T/l &&
   javap -v $T/dbg.class | grep -q 'SourceFile: "dbg.c"'; then pass=$((pass+1))
else note "debug information: $(head -c 300 $T/l)"; fi
# files: stdio and POSIX I/O in a scratch directory, against gcc's build
mkdir -p $T/fg $T/fj
if gcc -w -o $T/fg/g tests/jvmfiles.c && (cd $T/fg && ./g) > $T/want 2>&1 &&
   $AVCC -target jvm -O1 -o $T/fj/f.jar tests/jvmfiles.c && (cd $T/fj && $J -jar f.jar) > $T/got 2>&1 &&
   cmp -s $T/want $T/got && [ -z "$(ls $T/fj | grep -v f.jar)" ]; then pass=$((pass+1))
else note "files: $(diff $T/want $T/got | head -5)"; fi
rm -rf $T
echo "jvm tests: $pass passed ($lang language), $fail failed"
[ $fail = 0 ]
