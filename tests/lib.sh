# Sourced by the test scripts, from the repository's top directory.
#
# anvil_o FLAGS: the path of anvil's implementation (ANVIL_HOSTED)
# compiled by cc with FLAGS (-O1, -O1 -g -fsanitize=thread, ...); a test
# program is compiled without ANVIL_IMPLEMENTATION and linked with it, as
#     cc -std=c99 -O1 -w -o $T/progen tests/progen.c $(anvil_o -O1)
# Each object is compiled once, into $ANVIL_OBJS: tests/run.sh shares one
# directory among all the scripts it runs; a script run alone uses its own
# $T. flock makes scripts running at once wait for one compile.
ANVIL_H=$PWD/anvil.h
anvil_o() {
    ao=${ANVIL_OBJS:-$T}/anvil$(printf '%s' "$*" | tr -cs 'A-Za-z0-9' -)-$(printf '%s' "$*" | cksum | cut -d' ' -f1).o
    [ -f "$ao" ] || flock "$ao.lock" sh -c "[ -f '$ao' ] || { cc -std=c99 -w $* -c -x c -DANVIL_IMPLEMENTATION -DANVIL_HOSTED -o '$ao.tmp' '$ANVIL_H' && mv '$ao.tmp' '$ao'; }" >&2 || return 1
    echo "$ao"
}
