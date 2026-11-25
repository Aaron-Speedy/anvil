url=https://github.com/eembc/coremark/archive/refs/heads/main.tar.gz
build() { $CC $CFLAGS -Iposix -I. -DPERFORMANCE_RUN=1 -DFLAGS_STR="\"$CFLAGS\"" -o coremark core_list_join.c core_main.c core_matrix.c core_state.c core_util.c posix/core_portme.c -lrt; }
# seeds as in the official performance run; a fixed iteration count
check() { ./coremark 0x0 0x0 0x66 2000 > c.out 2>&1; grep -q "crcfinal" c.out && ! grep -i "error" c.out | grep -qv "Must execute\|Errors detected" && echo 1/1 || echo 0/1; }
work() { ./coremark 0x0 0x0 0x66 2000 | grep -i "crc\|validated"; }
bench() { ./coremark 0x0 0x0 0x66 20000; }
jitwork() { $CC $CFLAGS -Iposix -I. -DPERFORMANCE_RUN=1 -DFLAGS_STR="\"$CFLAGS\"" core_list_join.c core_matrix.c core_state.c core_util.c posix/core_portme.c -run core_main.c 0x0 0x0 0x66 2000 | grep -i "crc\|validated"; }
