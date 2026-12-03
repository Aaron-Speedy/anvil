url=https://github.com/rui314/chibicc/archive/refs/heads/main.tar.gz
build() { make -j${J:-4} chibicc CC="$CC" CFLAGS="$CFLAGS -std=c11 -g -fno-common"; }
check() { n=$(ls test/*.c | wc -l); if make test CC="${AVCC:-cc}" > t.out 2>&1; then echo $n/$n; else echo $(grep -c "^OK$" t.out)/$n; fi; }
work() { for f in test/arith.c test/struct.c test/function.c; do ./chibicc -Iinclude -Itest -S -o - $f | md5sum; done; }
bench() { for i in 1 2 3 4 5; do for f in test/*.c; do ./chibicc -Iinclude -Itest -S -o /dev/null $f; done; done; }
