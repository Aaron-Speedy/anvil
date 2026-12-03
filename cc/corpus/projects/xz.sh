url=https://github.com/tukaani-project/xz/releases/download/v5.6.3/xz-5.6.3.tar.gz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --disable-nls --disable-shared --disable-doc > /dev/null && make -j${J:-4} > /dev/null; }
check() { make -j${J:-4} check > t.out 2>&1; p=$(grep -c "^PASS:" t.out); f=$(grep -c "^FAIL:" t.out); echo $p/$((p+f)); }
work() { cat src/liblzma/*/*.c | src/xz/xz -6 -c | src/xz/xz -dc | md5sum; cat src/liblzma/*/*.c | src/xz/xz -3 -c | wc -c; }
bench() { cat src/liblzma/*/*.c src/liblzma/*/*.c src/liblzma/*/*.c > in.dat; src/xz/xz -6 -c in.dat > in.xz; src/xz/xz -dc in.xz > /dev/null; }
