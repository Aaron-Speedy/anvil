#!/bin/sh
# The LLVM target (AV_LLVM, AV_LLVM_AARCH64): tests/llvm.sh AVCC [quick]
# Needs opt and clang (lli, gdb, qemu-aarch64-static: their parts are
# skipped without them).
# - each cc/tests/lang/*.c through avcc -target llvm -S at -O0 and at
#   -O2 -g: opt -passes=verify, then clang -O0 and -O2, run: output equal
#   to gcc's (NAME.out for avcc-only tests). A test that needs what the
#   target lacks (vectors, x86 intrinsics, __builtin_setjmp) is counted
#   as skipped when avcc says so. By design: hasbuiltin is skipped (it lists
#   the x86 target's builtins, those the LLVM target lacks among them), and
#   unwind and vector run at clang -O0 only (unwind counts frames, and at
#   -O2 LLVM makes a tail call a jump, as for clang's own C; vector prints
#   a NaN's sign, which LLVM's folding of 0.0/0.0 does not keep: IEEE
#   leaves it open, x86 gives -nan).
# - $LPROGS random programs (tests/progen.c) and $LABI calling-convention
#   tests (tests/abigen.c, all four pairings of C and anvil) as LLVM IR,
#   anvil at -O0 and -O2, clang at -O0 and -O2, against gcc's C
# - AArch64 (qemu-aarch64-static): the same programs and ABI tests as
#   AV_LLVM_AARCH64 IR, against clang's C for AArch64 (tests/a64rt.c)
# - lli (its JIT) runs a few language tests' IR
# - gdb on the -g program cc/tests/dbg.c: lines, functions, arguments,
#   locals, records
AVCC=$(realpath "$1")
cd "$(dirname "$0")/.." || exit 1
R=$PWD
if ! command -v opt > /dev/null || ! command -v clang > /dev/null; then
    echo "LLVM target: skipped (needs opt and clang)"
    exit 0
fi
T=${TMPDIR:-/tmp}/anvil-llvm.$$
mkdir -p $T
. tests/lib.sh
[ "$2" = quick ] && { LPROGS=${LPROGS:-20}; LABI=${LABI:-20}; }
LPROGS=${LPROGS:-60} LABI=${LABI:-60}
pass=0 fail=0 skip=0
bad() { echo "$1"; fail=$((fail+1)); }

# language tests
cd cc/tests/lang
for f in *.c; do
    n=${f%.c}
    if [ $n = hasbuiltin ]; then skip=$((skip+1)); echo "$n: skipped (the x86 target's builtins)"; continue; fi
    if head -1 $f | grep -q "avcc-only"; then
        cp $n.out $T/want
    else
        gcc -std=gnu23 -w -pthread -o $T/g $f -lm && timeout 60 $T/g > $T/want 2>&1 || { bad "$n: gcc failed"; continue; }
    fi
    r=""
    for o in 0 2; do
        if ! $AVCC -target llvm -O$o $([ $o = 2 ] && echo -g) -S -o $T/$n.ll $f 2> $T/err; then
            if grep -q "not supported" $T/err; then r=skip; break; fi
            r="$r O$o:avcc"; head -3 $T/err; continue
        fi
        opt -passes=verify -disable-output $T/$n.ll 2> $T/err || { r="$r O$o:verify"; head -3 $T/err; continue; }
        for c in 0 2; do
            case $n$c in unwind2|vector2) continue;; esac
            clang -w -O$c -pthread -o $T/a $T/$n.ll -lm 2> $T/err || { r="$r O$o:clang$c"; head -3 $T/err; continue; }
            timeout 60 $T/a > $T/got 2>&1 && cmp -s $T/want $T/got || r="$r O$o:run$c"
        done
    done
    if [ "$r" = skip ]; then skip=$((skip+1)); echo "$n: skipped ($(grep -m1 'not supported' $T/err | cut -c1-110))"
    elif [ -n "$r" ]; then bad "$n:$r"; else pass=$((pass+1)); fi
done
# lli: the JIT runs IR as it is (with the process's C library)
if command -v lli > /dev/null; then
    for n in switch bitops complex overflow int128 fconst; do
        gcc -std=gnu23 -w -o $T/g $n.c -lm && $T/g > $T/want 2>&1 &&
        $AVCC -target llvm -O2 -S -o $T/l.ll $n.c && timeout 60 lli $T/l.ll > $T/got 2>&1 && cmp -s $T/want $T/got &&
            pass=$((pass+1)) || bad "lli $n"
    done
fi
cd $R

# random programs and calling conventions against gcc (x86-64)
cc -std=c99 -O1 -w -o $T/progen tests/progen.c $(anvil_o -O1) && cc -std=c99 -O1 -w -o $T/abigen tests/abigen.c $(anvil_o -O1) || exit 1
prog() {   # prog SEED TARGET CC LLC RUN: progen's C half by CC, the IR by LLC
    r=""
    ANVIL_TARGET=$2 $T/progen $1 c $T/m.c && $3 -std=c99 -w -Wno-psabi -O1 -c -o $T/m.o $T/m.c || { echo " gen"; return; }
    for o in 0 2; do
        ANVIL_TARGET=$2 ANVIL_OPT=$o $T/progen $1 o $T/p.ll && opt -passes=verify -disable-output $T/p.ll || { r="$r O$o:gen"; continue; }
        for c in 0 2; do
            $4 -w -O$c -c -o $T/p.o $T/p.ll && $5 $T/m.o $T/p.o > $T/got 2>&1 && tail -1 $T/got | grep -q same || r="$r O$o:run$c"
        done
    done
    echo "$r"
}
abi() {   # abi SEED TARGET CC LLC RUN: all four pairings agree
    r=""
    ANVIL_TARGET=$2 $T/abigen $1 c $T/c.c && $3 -std=c99 -w -Wno-psabi -c -o $T/c.o $T/c.c || { echo " gen"; return; }
    for o in 0 2; do
        ANVIL_TARGET=$2 ANVIL_OPT=$o $T/abigen $1 o $T/a.ll && opt -passes=verify -disable-output $T/a.ll || { r="$r O$o:gen"; continue; }
        for c in 0 2; do
            $4 -w -O$c -c -o $T/a.o $T/a.ll && $5 $T/c.o $T/a.o > $T/out 2>&1 || { r="$r O$o:run$c"; continue; }
            awk -v d=$T 'BEGIN {n = 1} /^--$/ {n++; next} {print > (d "/part" n)}' $T/out
            for k in 2 3 4; do cmp -s $T/part1 $T/part$k || r="$r O$o.$c:mismatch$k"; done
            rm -f $T/part*
        done
    done
    echo "$r"
}
runx() { gcc -o $T/x "$@" -lm && timeout 10 $T/x; }
for i in $(seq 1 $LPROGS); do r=$(prog $i llvm gcc clang runx); [ -n "$r" ] && bad "progen $i:$r" || pass=$((pass+1)); done
for i in $(seq 1 $LABI); do r=$(abi $i llvm gcc clang runx); [ -n "$r" ] && bad "abigen $i:$r" || pass=$((pass+1)); done

# AArch64 under qemu: clang's C for it, a freestanding runtime (tests/a64rt.c)
Q=qemu-aarch64-static
CL="clang --target=aarch64-linux-gnu -ffreestanding -fno-builtin -fno-stack-protector -nostdlib -ffp-contract=off"
if command -v $Q > /dev/null && command -v ld.lld > /dev/null && echo 'int x;' | $CL -x c -c -o /dev/null - 2>/dev/null &&
   $CL -w -O1 -DA64RT_START -c -o $T/rt.o tests/a64rt.c; then
    clx() { $CL "$@"; }
    runa() { ld.lld -static -o $T/xa "$@" $T/rt.o && timeout 20 $Q $T/xa; }
    n=$((LPROGS / 2)); k=$((LABI / 2))
    for i in $(seq 1 $n); do r=$(prog $i llvm-aarch64 clx clx runa); [ -n "$r" ] && bad "aarch64 progen $i:$r" || pass=$((pass+1)); done
    for i in $(seq 1 $k); do r=$(abi $i llvm-aarch64 clx clx runa); [ -n "$r" ] && bad "aarch64 abigen $i:$r" || pass=$((pass+1)); done
else
    echo "aarch64: skipped (needs $Q, ld.lld and clang for aarch64)"
fi

# gdb on the compiled IR: lines, functions, arguments, locals and records
if command -v gdb > /dev/null; then
    cp cc/tests/dbg.c $T/ && (cd $T && $AVCC -target llvm -g -O0 -o dbg dbg.c) || bad "gdb: build"
    check() {
        what=$1; shift
        printf 'set debuginfod enabled off\n%s\n' "$@" > $T/cmd
        (cd $T && gdb -batch -nx -x cmd dbg > gout 2>&1)
        while read -r pat; do
            grep -q -- "$pat" $T/gout || { bad "gdb $what: missing '$pat'"; sed 's/^/    /' $T/gout | tail -15; return; }
        done
        pass=$((pass+1))
    }
    check "breakpoint, backtrace" "break area" "run" "bt" "info args" "print *p" "print p->name" <<'P'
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
    check "watch a local, up" "break total" "run" "watch sum" "continue" "continue" "up" "print ratio" <<'P'
Old value = 0
New value = 4
= 2.5
P
    check "records" "ptype walk" "ptype chain1" "print chain1.next->v" "ptype anon" <<'P'
type = int (struct node \*)
    struct node \*next;
= 2
type = struct {
P
fi
rm -rf $T
echo "LLVM target ($(clang --version | head -1 | sed 's/.*version \([0-9.]*\).*/clang \1/')): $pass passed, $fail failed, $skip skipped"
[ $fail = 0 ]
