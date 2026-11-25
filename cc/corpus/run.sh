#!/bin/sh
# Build real projects with avcc and compare with gcc and clang:
#   cc/corpus/run.sh [-O level] project...
# Each project script in projects/ defines:
#   url           source tarball (official, https)
#   build DIR     build in DIR with $CC and $CFLAGS
#   check DIR     run the project's tests; print "PASSED/TOTAL"
#   work DIR      a deterministic workload; its output is compared
#   bench DIR     a benchmark command (timed)
# Results go to results/PROJECT.txt (key=value); mktable.sh makes the
# table in cc/CORPUS.md. Needs AVCC, and DL (downloads) and WORK (build
# trees, deleted after) directories.
HERE=$(cd "$(dirname "$0")" && pwd)
: ${AVCC:?} ${DL:?} ${WORK:?}
OPT=-O0
[ "$1" = -O ] && { OPT=-O$2; shift 2; }
ms() { echo $(( ($(date +%s%N) - $1) / 1000000 )); }
for p in "$@"; do
    unset url; unset -f jitwork; . $HERE/projects/$p.sh
    mkdir -p $DL/$p
    [ -f $DL/$p/src.tar ] || curl -fsSL -o $DL/$p/src.tar "$url" || { echo "$p: download failed"; continue; }
    R=$HERE/results/$p$OPT.txt
    : > $R
    rec() { echo "$1=$2" >> $R; }
    for v in avcc gcc0 gcc2 clang2; do
        d=$WORK/$p-$v
        rm -rf $d && mkdir -p $d && tar xf $DL/$p/src.tar -C $d --strip-components=1
        case $v in
        avcc)   CC=$AVCC CFLAGS="$OPT";;
        gcc0)   CC=gcc CFLAGS="-O0 -w";;
        gcc2)   CC=gcc CFLAGS="-O2 -w";;
        clang2) CC=clang CFLAGS="-O2 -w";;
        esac
        export CC CFLAGS
        t=$(date +%s%N)
        if (cd $d && build $d) > $d.log 2>&1; then rec build_$v ok; else rec build_$v FAIL; fi
        rec ctime_$v $(ms $t)
    done
    unset CC CFLAGS
    if grep -q build_avcc=ok $R; then
        r=$(cd $WORK/$p-avcc && check $WORK/$p-avcc 2>&1 | tail -1); rec tests "$r"
        (cd $WORK/$p-avcc && work $WORK/$p-avcc) > $WORK/$p.a.out 2>&1
        (cd $WORK/$p-gcc0 && work $WORK/$p-gcc0) > $WORK/$p.g.out 2>&1
        cmp -s $WORK/$p.a.out $WORK/$p.g.out && rec agree yes || rec agree NO
        if type jitwork > /dev/null 2>&1; then   # the same workload, compiled into memory
            (cd $WORK/$p-avcc && CC=$AVCC CFLAGS=$OPT jitwork) > $WORK/$p.j.out 2>&1
            cmp -s $WORK/$p.j.out $WORK/$p.g.out && rec jit yes || rec jit NO
        fi
        for v in avcc gcc0 gcc2 clang2; do
            grep -q build_$v=ok $R || continue
            best=
            for i in 1 2 3; do
                t=$(date +%s%N); (cd $WORK/$p-$v && bench $WORK/$p-$v) > /dev/null 2>&1; e=$(ms $t)
                [ -z "$best" ] || [ $e -lt $best ] && best=$e
            done
            rec rtime_$v $best
        done
    else
        tail -20 $WORK/$p-avcc.log | sed 's/^/    /'
    fi
    echo "$p$OPT: $(tr '\n' ' ' < $R)"
    [ -n "$KEEP" ] || rm -rf $WORK/$p-* $WORK/$p.*.out
done
