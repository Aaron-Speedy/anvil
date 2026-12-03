url=https://github.com/facebook/zstd/releases/download/v1.5.6/zstd-1.5.6.tar.gz
build() { make -j${J:-4} -C programs zstd CC="$CC" CFLAGS="$CFLAGS" MOREFLAGS= ; }
data() { { cat lib/*/*.c; cat lib/*/*.c lib/*/*.h programs/*.c; } > data; }
check() { data; ok=0; for l in 1 3 9 19; do programs/zstd -q -$l -c data | programs/zstd -q -d -c | cmp -s - data && ok=$((ok+1)); done; echo $ok/4; }
work() { data; for l in 1 5 12; do programs/zstd -q -$l -c data | md5sum; done; }
bench() { data; programs/zstd -q -3 -c data > d.zst; for i in 1 2 3; do programs/zstd -q -d -c d.zst > /dev/null; done; programs/zstd -q -9 -c data > /dev/null; }
