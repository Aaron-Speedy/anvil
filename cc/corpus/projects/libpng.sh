url=https://download.sourceforge.net/libpng/libpng-1.6.44.tar.xz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --disable-shared > /dev/null && make -j${J:-4} > /dev/null; }
check() { make -j${J:-4} check > t.out 2>&1; p=$(grep -c "^PASS:" t.out); f=$(grep -c "^FAIL:" t.out); echo $p/$((p+f)); }
work() { ./pngtest pngtest.png out.png > /dev/null 2>&1; md5sum < out.png; ./pngimage --exhaustive contrib/pngsuite/basn0g01.png 2>&1 | tail -1; }
bench() { for i in $(seq 1 20); do ./pngtest pngtest.png out.png > /dev/null 2>&1; done; ./pngvalid --size > /dev/null 2>&1; }
