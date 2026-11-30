#!/bin/sh
# The corpus tables for cc/CORPUS.md, from results/*.txt (see run.sh):
# correctness per avcc level, then run and compile times against gcc and
# clang at the matching levels.
HERE=$(cd "$(dirname "$0")" && pwd)
: ${RESULTS:=$HERE/results}
g() { sed -n "s/^$1=//p" $f; }
ms() { [ -n "$1" ] && echo "$1" || echo -; }
ratio() { [ -n "$1" ] && [ -n "$2" ] && [ "$2" -gt 0 ] && awk "BEGIN{printf \"%.2f\", $1/$2}" || echo -; }

echo "### Speed against gcc -O2 (CPU counters)"
echo
echo "Millions of instructions and of cycles (fewest of three runs) of each"
echo "benchmark, from bench.sh. The mark compares avcc -O2's cycles with gcc"
echo "-O2's: at target when no more, below target otherwise."
echo
echo "| project | avcc O2 ins | gcc O1 ins | gcc O2 ins | clang O2 ins | ins vs gcc O2 | avcc O2 cyc | gcc O2 cyc | cyc vs gcc O2 | |"
echo "|---|---|---|---|---|---|---|---|---|---|"
for f in $RESULTS/*.txt; do
    p=$(basename $f .txt)
    ai=$(g ins_avcc2); [ -n "$ai" ] || continue
    ac=$(g cyc_avcc2); gc=$(g cyc_gcc2)
    mark=-
    [ -n "$ac" ] && [ -n "$gc" ] && { [ "$ac" -le "$gc" ] && mark="at target" || mark="below target"; }
    echo "| $p | $ai | $(ms "$(g ins_gcc1)") | $(ms "$(g ins_gcc2)") | $(ms "$(g ins_clang2)") | $(ratio "$ai" "$(g ins_gcc2)") | $(ms "$ac") | $(ms "$gc") | $(ratio "$ac" "$gc") | $mark |"
done
echo
echo "### Correctness"
echo
echo "Own tests are the project's test suite built by avcc (passed/total);"
echo "output and JIT compare a fixed workload with the gcc -O0 build."
echo
echo "| project | build O0/O1/O2 | own tests O0 | O1 | O2 | output = gcc O0/O1/O2 | JIT = gcc O0/O1/O2 |"
echo "|---|---|---|---|---|---|---|"
for f in $RESULTS/*.txt; do
    p=$(basename $f .txt)
    b="$(g build_avcc0)/$(g build_avcc1)/$(g build_avcc2)"
    a="$(g agree_avcc0)/$(g agree_avcc1)/$(g agree_avcc2)"
    j="$(g jit_avcc0)/$(g jit_avcc1)/$(g jit_avcc2)"
    [ "$j" = "//" ] && j="-"
    echo "| $p | $b | $(ms "$(g tests_avcc0)") | $(ms "$(g tests_avcc1)") | $(ms "$(g tests_avcc2)") | $a | $j |"
done
echo
echo "### Run time"
echo
echo "Milliseconds of the project's benchmark (best of 3), then avcc's time"
echo "divided by the other compiler's at the matching level (below 1: avcc"
echo "is faster)."
echo
echo "| project | avcc O0 | O1 | O2 | vs gcc O0 | vs gcc O1 | vs gcc O2 | vs clang O1 | vs clang O2 | avcc O2/O1 |"
echo "|---|---|---|---|---|---|---|---|---|---|"
for f in $RESULTS/*.txt; do
    p=$(basename $f .txt)
    a0=$(g rtime_avcc0); a1=$(g rtime_avcc1); a2=$(g rtime_avcc2)
    echo "| $p | $(ms $a0) | $(ms $a1) | $(ms $a2) | $(ratio "$a0" "$(g rtime_gcc0)") | $(ratio "$a1" "$(g rtime_gcc1)") | $(ratio "$a2" "$(g rtime_gcc2)") | $(ratio "$a1" "$(g rtime_clang1)") | $(ratio "$a2" "$(g rtime_clang2)") | $(ratio "$a2" "$a1") |"
done
echo
echo "### Compile time"
echo
echo "Milliseconds to build the project (configure included where it has"
echo "one), then avcc's time divided by gcc's and clang's at the same level."
echo
echo "| project | avcc O0 | O1 | O2 | vs gcc O0 | vs gcc O1 | vs gcc O2 | vs clang O1 | vs clang O2 |"
echo "|---|---|---|---|---|---|---|---|---|"
for f in $RESULTS/*.txt; do
    p=$(basename $f .txt)
    a0=$(g ctime_avcc0); a1=$(g ctime_avcc1); a2=$(g ctime_avcc2)
    echo "| $p | $(ms $a0) | $(ms $a1) | $(ms $a2) | $(ratio "$a0" "$(g ctime_gcc0)") | $(ratio "$a1" "$(g ctime_gcc1)") | $(ratio "$a2" "$(g ctime_gcc2)") | $(ratio "$a1" "$(g ctime_clang1)") | $(ratio "$a2" "$(g ctime_clang2)") |"
done
