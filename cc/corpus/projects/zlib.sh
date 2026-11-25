url=https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
L="adler32.c compress.c crc32.c deflate.c gzclose.c gzlib.c gzread.c gzwrite.c infback.c inffast.c inflate.c inftrees.c trees.c uncompr.c zutil.c"
build() { $CC $CFLAGS -include unistd.h -I. -o example test/example.c $L && $CC $CFLAGS -include unistd.h -I. -o minigzip test/minigzip.c $L; }
data() { cat *.c *.h test/*.c *.c *.c *.c *.c *.c > data; }
check() { ./example > ex.out && grep -q "inflate with dictionary" ex.out && echo 1/1 || echo 0/1; }
work() { data .; ./minigzip < data | ./minigzip -d | cmp - data && ./minigzip < data | md5sum; }
bench() { data .; for i in 1 2 3 4 5; do ./minigzip < data > d.gz; ./minigzip -d < d.gz > /dev/null; done; }
