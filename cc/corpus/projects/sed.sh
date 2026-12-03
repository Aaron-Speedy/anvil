url=https://ftp.gnu.org/gnu/sed/sed-4.9.tar.xz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --disable-nls > /dev/null && make -j${J:-4} > /dev/null; }
check() { make -j${J:-4} check > t.out 2>&1; p=$(grep -c "^PASS:" t.out); f=$(grep -c "^FAIL:" t.out); echo $p/$((p+f)); }
work() { seq 1 2000 | sed/sed -n -e 's/\(1\)\(2\)*/<\2\1>/gp' -e '/7$/{s/7/seven/;p}' | md5sum; }
bench() { seq 1 400000 > in.txt; for i in 1 2 3; do sed/sed -e 's/\([0-9]\)\([0-9]\)/\2\1/g' -e '/5/d' in.txt > /dev/null; done; }
