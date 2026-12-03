#!/bin/sh
# Build real projects with avcc at -O0, -O1 and -O2, and with gcc (-O0,
# -O1, -O2) and clang (-O1, -O2) for comparison:
#   cc/corpus/run.sh project...
# Each project script in projects/ defines:
#   url           source tarball (official, https)
#   build         build in the current directory with $CC and $CFLAGS
#   check         run the project's tests; print "PASSED/TOTAL"
#   work          a deterministic workload; its output is compared
#   bench         a benchmark command (timed)
#   jitwork       optional: the workload compiled into memory (avcc -run)
# Results go to $RESULTS/PROJECT.txt (key=value; RESULTS defaults to
# results/ here); mktable.sh makes the tables in cc/CORPUS.md. Needs AVCC,
# and DL (downloads) and WORK (build trees, deleted after) directories.
# One run at a time per WORK (a lock there), since runs share its trees.
# J: make's parallel jobs in the project builds (default 4).
HERE=$(cd "$(dirname "$0")" && pwd)
: ${AVCC:?} ${DL:?} ${WORK:?} ${RESULTS:=$HERE/results}
mkdir -p $WORK $RESULTS
exec 9> $WORK/.corpus.lock
flock -n 9 || { echo "another corpus run holds $WORK/.corpus.lock"; exit 1; }
: ${VARIANTS:="avcc0 avcc1 avcc2 gcc0 gcc1 gcc2 clang1 clang2"}   # a subset for checking (gcc0 makes the reference output)
ms() { echo $(( ($(date +%s%N) - $1) / 1000000 )); }
for p in "$@"; do
    unset url; unset -f jitwork; . $HERE/projects/$p.sh
    mkdir -p $DL/$p
    [ -f $DL/$p/src.tar ] || curl -fsSL -o $DL/$p/src.tar "$url" || { echo "$p: download failed"; continue; }
    R=$RESULTS/$p.txt
    : > $R
    rec() { echo "$1=$2" >> $R; }
    for v in $VARIANTS; do
        d=$WORK/$p-$v
        rm -rf $d && mkdir -p $d && tar xf $DL/$p/src.tar -C $d --strip-components=1
        case $v in
        avcc*)  CC=$AVCC;;
        gcc*)   CC=gcc;;
        clang*) CC=clang;;
        esac
        CFLAGS="-O${v#${v%?}} -w"
        export CC CFLAGS
        t=$(date +%s%N)
        if (cd $d && build) > $d.log 2>&1; then rec build_$v ok; else rec build_$v FAIL; fi
        rec ctime_$v $(ms $t)
    done
    unset CC CFLAGS
    if grep -q build_gcc0=ok $R; then
        (cd $WORK/$p-gcc0 && work) > $WORK/$p.want 2>&1
    fi
    for v in avcc0 avcc1 avcc2; do
        if ! grep -q build_$v=ok $R; then
            tail -20 $WORK/$p-$v.log | sed "s/^/    $v: /"
            continue
        fi
        rec tests_$v "$(cd $WORK/$p-$v && CC=$AVCC CFLAGS=-O${v#avcc} check 2>&1 | tail -1)"
        (cd $WORK/$p-$v && work) > $WORK/$p.$v.out 2>&1
        cmp -s $WORK/$p.$v.out $WORK/$p.want && rec agree_$v yes || rec agree_$v NO
        if type jitwork > /dev/null 2>&1; then   # the same workload, compiled into memory
            (cd $WORK/$p-$v && CC=$AVCC CFLAGS=-O${v#avcc} jitwork) > $WORK/$p.$v.jit 2>&1
            cmp -s $WORK/$p.$v.jit $WORK/$p.want && rec jit_$v yes || rec jit_$v NO
        fi
    done
    for v in $VARIANTS; do
        grep -q build_$v=ok $R || continue
        best=
        for i in 1 2 3; do
            t=$(date +%s%N); (cd $WORK/$p-$v && bench) > /dev/null 2>&1; e=$(ms $t)
            [ -z "$best" ] || [ $e -lt $best ] && best=$e
        done
        rec rtime_$v $best
    done
    echo "$p: $(tr '\n' ' ' < $R)"
    [ -n "$KEEP" ] || rm -rf $WORK/$p-* $WORK/$p.*
done
