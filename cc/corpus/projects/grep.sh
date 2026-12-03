url=https://ftp.gnu.org/gnu/grep/grep-3.11.tar.xz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --disable-nls > /dev/null && make -j${J:-4} > /dev/null; }
check() { make -j${J:-4} check > t.out 2>&1; p=$(grep -c "^PASS:" t.out); f=$(grep -c "^FAIL:" t.out); echo $p/$((p+f)); }
work() { seq 1 50000 | src/grep -E '^(1|7)+[0-9]?5$' | md5sum; seq 1 3000 | src/grep -c -P '(\d)\1'; }
bench() { seq 1 2000000 > in.txt; for i in 1 2 3; do src/grep -c -E '([0-9])\1[2-5]+9$' in.txt; src/grep -c -i 'a' in.txt; done; }
