#!/bin/sh
# build.sh NAME COMPILER: kernels by COMPILER -O2, the driver by gcc -O2
cd "$(dirname "$0")" || exit 1
$2 -O2 -c -o k-$1.o anvil-opt.c && $2 -O2 -c -o c-$1.o ck2.c && gcc -O2 -o b-$1 bench.c k-$1.o c-$1.o
