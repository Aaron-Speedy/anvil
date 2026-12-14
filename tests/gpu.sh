#!/bin/sh
# GPU tests: tests/gpu.sh AVCC [seeds]
# The kernels and draw stages of tests/gpu (and a seed's random kernels,
# tests/gpu/kgen.c) built by avcc for Vulkan, WebGPU, WebGL2 and the CPU;
# run on Vulkan and the CPU device and compared, with the hand-written
# GLSL references (tests/gpu/ref, through glslangValidator) run alike;
# every SPIR-V module through spirv-val; the WGSL and GLSL replayed in
# headless Chromium (tests/gpu/web.mjs). Parts without their tool (a
# Vulkan device, spirv-val, glslangValidator, node, chromium) are skipped
# and said so. GPU_TIME=1 also prints the timing table.
AVCC=$(realpath "$1")
cd "$(dirname "$0")/.." || exit 1
seeds=${2:-1}
T=${TMPDIR:-/tmp}/anvil-gpu.$$
mkdir -p $T/web $T/dump $T/ref
fail=0
say() { echo "$1"; case "$1" in *FAIL*) fail=1;; esac; }
cc -std=c99 -O1 -w -o $T/kgen tests/gpu/kgen.c || exit 1
$AVCC -O2 -c tests/gpu/kernels.c -o $T/kernels.o || { echo "gpu tests: FAIL (kernels.c)"; exit 1; }
ref=
if command -v glslangValidator > /dev/null; then
    for f in saxpy.comp reduce.comp histogram.comp blur.comp simulate.comp sphere.vert sphere.frag; do
        glslangValidator -V --target-env vulkan1.1 -o $T/ref/${f%.comp}.spv tests/gpu/ref/$f > $T/glslang 2>&1 ||
            { say "glslangValidator $f: FAIL"; cat $T/glslang; }
    done
    ref="-ref $T/ref"
else say "GLSL references: skipped (no glslangValidator)"; fi
s=1
while [ $s -le $seeds ]; do
    $T/kgen $s 12 > $T/rk.c && $AVCC -O2 -Igpu -c $T/rk.c -o $T/rk.o || { say "seed $s: FAIL (build)"; s=$((s+1)); continue; }
    cc -std=c99 -O2 -o $T/main tests/gpu/main.c $T/kernels.o $T/rk.o -ldl -lpthread -lm || exit 1
    web=; [ $s = 1 ] && web="-web $T/web"
    tm=; [ $s = 1 ] && [ -n "$GPU_TIME" ] && tm=-time
    rm -f $T/dump/*.spv
    timeout 900 $T/main -dump $T/dump $web $ref $tm > $T/out 2>&1
    grep -v "^device\|^gpu tests\|^[a-z_0-9]*: \(WebGPU\|WebGL2\|Vulkan\): " $T/out | sed "s/^/seed $s: /"
    r=$(grep "^gpu tests" $T/out); [ -z "$r" ] && r="gpu tests: FAIL (crashed)"
    case "$r" in *" 0 failed") ;; *) fail=1;; esac
    [ $s = 1 ] && grep "^device" $T/out
    echo "seed $s: $r"
    if command -v spirv-val > /dev/null; then
        n=0; bad=0
        for m in $T/dump/*.spv $T/ref/*.spv; do
            [ -f "$m" ] || continue
            n=$((n+1)); spirv-val --target-env vulkan1.1 "$m" > $T/val 2>&1 || { bad=$((bad+1)); echo "spirv-val $(basename $m): FAIL"; head -5 $T/val; }
        done
        [ $bad = 0 ] || fail=1
        echo "seed $s: spirv-val: $n modules, $bad failed"
    elif [ $s = 1 ]; then echo "spirv-val: skipped (none)"; fi
    s=$((s+1))
done
if command -v node > /dev/null && command -v ${CHROMIUM:-chromium} > /dev/null; then
    timeout 600 node tests/gpu/web.mjs $T/web > $T/webout 2>&1
    grep -v ": ok$" $T/webout
    r=$(tail -1 $T/webout); case "$r" in *" 0 failed"|*skipped*) ;; *) fail=1;; esac
else echo "web tests: skipped (no node or chromium)"; fi
rm -rf $T
[ $fail = 0 ] && echo "gpu: all ok" || echo "gpu: FAIL"
exit $fail
