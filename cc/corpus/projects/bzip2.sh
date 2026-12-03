url=https://sourceware.org/pub/bzip2/bzip2-1.0.8.tar.gz
build() { make -j${J:-4} bzip2 CC="$CC" CFLAGS="$CFLAGS -D_FILE_OFFSET_BITS=64"; }
check() { make test CC="$CC" CFLAGS="$CFLAGS" > t.out 2>&1; n=$(grep -c "cmp" Makefile); echo $(( 6 - $(grep -c differ t.out) ))/6; }
work() { cat *.c > data; ./bzip2 -c data | md5sum; ./bzip2 -c data | ./bzip2 -dc | cmp - data && echo same; }
bench() { cat *.c *.c *.c *.c > data; for i in 1 2; do ./bzip2 -c data > d.bz2; ./bzip2 -dc d.bz2 > /dev/null; done; }
