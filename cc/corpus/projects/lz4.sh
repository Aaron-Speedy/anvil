url=https://github.com/lz4/lz4/archive/refs/tags/v1.10.0.tar.gz
build() { make -j${J:-4} -C programs lz4 CC="$CC" CFLAGS="$CFLAGS" MOREFLAGS=; }
data() { cat lib/*.c lib/*.c lib/*.c programs/*.c > data; }
check() { data; ok=0; for l in 1 9 12; do programs/lz4 -q -$l -c data | programs/lz4 -q -d -c | cmp -s - data && ok=$((ok+1)); done; echo $ok/3; }
work() { data; for l in 1 9; do programs/lz4 -q -$l -c data | md5sum; done; }
bench() { data; for i in 1 2 3 4 5 6 7 8; do programs/lz4 -q -1 -c data | programs/lz4 -q -d -c > /dev/null; done; programs/lz4 -q -9 -c data > /dev/null; }
