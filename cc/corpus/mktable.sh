#!/bin/sh
# The corpus table, from results/*.txt, for cc/CORPUS.md.
HERE=$(cd "$(dirname "$0")" && pwd)
echo "| project | opt | build | own tests (avcc) | output = gcc | JIT = gcc | compile time vs gcc -O0 | run time: avcc | gcc -O0 | gcc -O2 | clang -O2 |"
echo "|---|---|---|---|---|---|---|---|---|---|---|"
for f in $HERE/results/*.txt; do
    n=$(basename $f .txt); p=${n%-O*}; o=${n#$p}
    g() { sed -n "s/^$1=//p" $f; }
    ca=$(g ctime_avcc); cg=$(g ctime_gcc0)
    ratio=-; [ -n "$ca" ] && [ -n "$cg" ] && [ "$cg" -gt 0 ] && ratio=$(awk "BEGIN{printf \"%.2fx\", $ca/$cg}")
    ra=$(g rtime_avcc)
    rel() { [ -n "$1" ] && [ -n "$ra" ] && [ "$1" -gt 0 ] && awk "BEGIN{printf \"%.2fx\", $ra/$1}" || echo -; }
    echo "| $p | $o | $(g build_avcc) | $(g tests) | $(g agree) | $(g jit) | $ratio | ${ra:--} ms | $(rel $(g rtime_gcc0)) | $(rel $(g rtime_gcc2)) | $(rel $(g rtime_clang2)) |"
done
