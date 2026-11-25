url=https://www.sqlite.org/2025/sqlite-autoconf-3490100.tar.gz
build() { $CC $CFLAGS -o sqlite3 shell.c sqlite3.c -lm; }
check() { ./sqlite3 < $HERE/../tests/sqlwork.sql > w.out && grep -q '^ok$' w.out && echo 1/1 || echo 0/1; }
work() { ./sqlite3 < $HERE/../tests/sqlwork.sql; }
bench() { ./sqlite3 < $HERE/../tests/sqlwork.sql; ./sqlite3 :memory: "with recursive n(i) as (select 1 union all select i+1 from n where i < 400000) select count(*), sum(i*i % 977), max(printf('%08d', i)) from n;"; }
jitwork() { $CC $CFLAGS sqlite3.c -run shell.c < $HERE/../tests/sqlwork.sql; }
