url=https://ftp.gnu.org/gnu/gawk/gawk-5.3.1.tar.xz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --disable-nls --disable-mpfr --disable-extensions > /dev/null && make -j${J:-4} > /dev/null; }
check() { make check > t.out 2>&1; if grep -q "ALL TESTS PASSED" t.out; then echo ok; else grep -o "[0-9]* TESTS* FAILED" t.out | tail -1; fi; }
work() { ./gawk 'BEGIN { for (i = 1; i <= 20000; i++) { s += i * i % 7; a[i % 97] += i } n = asort(a); printf "%d %d %s %.6f\n", s, n, toupper(substr("hello world", 2, 5)), atan2(1, 2) }'; }
bench() { ./gawk 'BEGIN { for (i = 0; i < 3000000; i++) { x = x + i % 13; s = s sprintf("%d", i % 10) } print x, length(s) }'; }
