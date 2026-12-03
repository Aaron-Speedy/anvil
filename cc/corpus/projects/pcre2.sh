url=https://github.com/PCRE2Project/pcre2/releases/download/pcre2-10.44/pcre2-10.44.tar.gz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --disable-shared --disable-jit > /dev/null && make -j${J:-4} > /dev/null; }
check() { make -j${J:-4} check > t.out 2>&1; p=$(grep -c "^PASS:" t.out); f=$(grep -c "^FAIL:" t.out); echo $p/$((p+f)); }
work() { ./pcre2test testdata/testinput1 2>&1 | md5sum; }
bench() { for i in 1 2 3; do ./pcre2test testdata/testinput2 > /dev/null 2>&1; ./pcre2test testdata/testinput1 > /dev/null 2>&1; done; }
