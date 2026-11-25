# SQLite's speedtest1 (test/speedtest1.c from the source tree, fetched
# into $DL/speedtest1c) on the amalgamation
url=https://www.sqlite.org/2025/sqlite-autoconf-3490100.tar.gz
build() { $CC $CFLAGS -o st sqlite3.c $DL/speedtest1c/speedtest1.c -lm; }
check() { ./st --size 2 > t.out 2>&1 && grep -q "TOTAL" t.out && echo 1/1 || echo 0/1; }
work() { ./st --size 3 --verify 2>&1 | grep -i "hash"; }
bench() { ./st --size 25 > /dev/null; }
