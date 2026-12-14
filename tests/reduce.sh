#!/bin/sh
# Reduce a failing progen seed: tests/reduce.sh SEED
# Mutes statements one at a time while the mismatch remains; prints the
# muted list. Then: PROGEN_MUTE=list progen SEED c out.c
cd "$(dirname "$0")/.." || exit 1
seed=$1
T=${TMPDIR:-/tmp}/anvil-reduce.$$
mkdir -p $T
. tests/lib.sh
cc -std=c99 -O1 -w -o $T/progen tests/progen.c $(anvil_o -O1) || exit 1
bad() {
    PROGEN_MUTE=$1 $T/progen $seed c $T/c.c && PROGEN_MUTE=$1 $T/progen $seed o $T/a.o &&
    cc -w -o $T/x $T/c.c $T/a.o && ! timeout 10 $T/x > /dev/null
}
bad "" || { echo "seed $seed does not fail"; exit 1; }
n=$(grep -c . $T/c.c)
mute=""
k=0
while [ $k -lt 400 ]; do
    try="$mute${mute:+,}$k"
    if bad "$try"; then mute=$try; fi
    k=$((k+1))
done
echo "PROGEN_MUTE=$mute"
PROGEN_MUTE=$mute $T/progen $seed c $T/c.c
cp $T/c.c ${TMPDIR:-/tmp}/reduced-$seed.c
echo "reduced C in ${TMPDIR:-/tmp}/reduced-$seed.c"
rm -rf $T
