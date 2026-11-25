url=https://github.com/DaveGamble/cJSON/archive/refs/tags/v1.7.18.tar.gz
# the tests include cJSON.c themselves (tests/common.h)
tests() { for t in tests/*.c; do case $t in *unity*) continue;; esac; echo ${t%.c}; done; }
build() { for t in $(tests); do $CC $CFLAGS -I. -Itests/unity/src -o $t $t.c cJSON_Utils.c tests/unity/src/unity.c -lm || return 1; done; }
check() { ok=0; n=0; for t in $(tests); do n=$((n+1)); (cd tests && ../$t > /dev/null 2>&1) && ok=$((ok+1)); done; echo $ok/$n; }
work() { for t in $(tests); do (cd tests && ../$t 2>&1); done; }
bench() { for i in 1 2 3 4 5 6 7 8 9 10; do for t in parse_examples print_value json_patch_tests; do (cd tests && ../tests/$t > /dev/null); done; done; }
