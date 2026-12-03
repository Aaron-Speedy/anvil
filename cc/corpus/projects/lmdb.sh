url=https://github.com/LMDB/lmdb/archive/refs/tags/LMDB_0.9.31.tar.gz
# mtest seeds rand() with the time: a fixed seed, so outputs compare
build() { cd libraries/liblmdb && sed -i "s/srand(time(NULL))/srand(1)/" mtest*.c && make -j${J:-4} CC="$CC" OPT="$CFLAGS" W= mtest mtest2 mtest3 mtest4 mtest5 mdb_stat; }
check() { cd libraries/liblmdb && rm -rf testdb && mkdir testdb && ok=0; for t in mtest mtest2 mtest3 mtest4 mtest5; do ./$t > /dev/null 2>&1 && ok=$((ok+1)); done; echo $ok/5; }
work() { cd libraries/liblmdb && rm -rf testdb && mkdir testdb && ./mtest > /dev/null 2>&1; ./mdb_stat testdb | grep -v "page\|Page"; }
bench() { cd libraries/liblmdb && for i in 1 2 3 4 5; do rm -rf testdb && mkdir testdb && ./mtest > /dev/null && ./mtest2 > /dev/null; done; }
