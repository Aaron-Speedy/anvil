url=https://github.com/wren-lang/wren/archive/refs/tags/0.4.0.tar.gz
build() { mkdir -p bin && $CC $CFLAGS -Isrc/include -Isrc/vm -Isrc/optional -Itest -o bin/wren_test src/vm/*.c src/optional/*.c test/main.c test/test.c test/api/*.c -lm; }
check() { python3 -I util/test.py 2>&1 | sed 's/\x1b\[[0-9;]*[A-Za-z]//g' | tr '\r' '\n' > t.out; t=$(grep -o 'Passed: [0-9]* Failed: [0-9]*' t.out | tail -1); p=${t#Passed: }; p=${p%% *}; f=${t##* }; grep -q 'All [0-9]* tests passed' t.out && p=$((p+1)); echo "$p/$((p+f))"; }
work() { for b in fib binary_trees method_call map_string string_equals; do ./bin/wren_test test/benchmark/$b.wren | grep -v elapsed; done; }
bench() { for b in fib binary_trees method_call delta_blue; do ./bin/wren_test test/benchmark/$b.wren; done; }
jitwork() { for b in fib binary_trees method_call map_string string_equals; do $CC $CFLAGS -Isrc/include -Isrc/vm -Isrc/optional -Itest src/vm/*.c src/optional/*.c test/test.c test/api/*.c -run test/main.c test/benchmark/$b.wren | grep -v elapsed; done; }
