#!/bin/sh
# Make the corpus table from results/*.txt: cc/corpus/mktable.sh > table.md
HERE=$(cd "$(dirname "$0")" && pwd)
echo "| project | opt | build | tests (avcc) | agrees with gcc | compile vs gcc -O0 | run: avcc | gcc -O2 | clang -O2 |"
echo "|---|---|---|---|---|---|---|---|---|"
for f in $HERE/results/*.txt; do
    n=$(basename $f .txt); p=${n%-O*}; o=${n#$p}
    g() { sed -n "s/^$1=//p" $f; }
    ca=$(g ctime_avcc); cg=$(g ctime_gcc0)
    ratio=-; [ -n "$ca" ] && [ -n "$cg" ] && [ "$cg" -gt 0 ] && ratio=$(awk "BEGIN{printf \"%.2fx\", $ca/$cg}")
    ra=$(g rtime_avcc); r2=$(g rtime_gcc2); r3=$(g rtime_clang2)
    rel() { [ -n "$1" ] && [ -n "$ra" ] && [ "$1" -gt 0 ] && awk "BEGIN{printf \"%d ms (%.1fx)\", $1, $ra/$1}" || echo -; }
    echo "| $p | $o | $(g build_avcc) | $(g tests) | $(g agree) | $ratio ($ca/$cg ms) | ${ra:--} ms | $(rel $r2) | $(rel $r3) |"
done
