#!/bin/sh
# Instructions and cycles of a project's benchmark, from the CPU's
# counters (steadier than wall time on a busy machine):
#   AVCC=./avcc DL=downloads WORK=trees cc/corpus/bench.sh VARIANT project...
# VARIANT is avcc0..2, gcc0..2, clang1, clang2. The project is built as
# run.sh builds it (into WORK/PROJECT-VARIANT, kept for profiling, built
# again only for avcc), then its bench runs three times: instructions,
# and the fewest cycles. Results replace ins_VARIANT and cyc_VARIANT (in
# millions) in $RESULTS/PROJECT.txt (default results/ here); mktable.sh
# puts them in CORPUS.md. It takes run.sh's lock on WORK.
HERE=$(cd "$(dirname "$0")" && pwd)
: ${DL:?} ${WORK:?} ${RESULTS:=$HERE/results}
mkdir -p $WORK $RESULTS
exec 9> $WORK/.corpus.lock
flock -n 9 || { echo "another corpus run holds $WORK/.corpus.lock"; exit 1; }
PMU=$WORK/pmu
[ -x $PMU ] || cc -O2 -o $PMU $HERE/pmu.c || exit 1
v=$1; shift
for p in "$@"; do
    unset url; unset -f data jitwork; . $HERE/projects/$p.sh
    d=$WORK/$p-$v
    case $v in
    avcc*)  CC=${AVCC:?};;
    gcc*)   CC=gcc;;
    clang*) CC=clang;;
    esac
    CFLAGS="-O${v#${v%?}} -w"
    export CC CFLAGS
    mkdir -p $DL/$p
    [ -f $DL/$p/src.tar ] || curl -fsSL -o $DL/$p/src.tar "$url" || { echo "$p: download failed"; continue; }
    if [ "${v#avcc}" != "$v" ] || [ ! -f $d/.built ]; then
        rm -rf $d && mkdir -p $d && tar xf $DL/$p/src.tar -C $d --strip-components=1
        (cd $d && build) > $d.log 2>&1 || { echo "$p $v: build FAILED"; continue; }
        touch $d/.built
    fi
    best= ins=
    for i in 1 2 3; do
        r=$(cd $d && $PMU stat sh -c ". $HERE/projects/$p.sh; bench" 2>&1 | tail -1)
        c=$(echo $r | awk '{printf "%d", $1}'); ins=$(echo $r | awk '{printf "%d", $3}')
        [ -z "$best" ] || [ $c -lt $best ] && best=$c
    done
    R=$RESULTS/$p.txt
    touch $R
    sed -i "/^ins_$v=/d; /^cyc_$v=/d" $R
    echo "ins_$v=$ins" >> $R
    echo "cyc_$v=$best" >> $R
    echo "$p $v ${ins} Mins ${best} Mcyc"
done
