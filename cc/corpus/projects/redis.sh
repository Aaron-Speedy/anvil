url=https://download.redis.io/releases/redis-7.2.6.tar.gz
# one make in src/ for the three programs (three top-level goals run three
# makes at once, which race building deps/: lua's library went missing)
build() { make -j${J:-4} -C src CC="$CC" OPTIMIZATION="$CFLAGS" MALLOC=libc USE_JEMALLOC=no BUILD_TLS=no redis-server redis-cli redis-benchmark > /dev/null 2>&1; }
# a part of its own test suite (tcl): the data types, expiry, keyspace, sort
check() { ./runtest --clients 2 --baseport 21111 --single unit/type/incr --single unit/type/hash --single unit/type/list --single unit/type/set --single unit/type/string --single unit/type/zset --single unit/expire --single unit/keyspace --single unit/sort > t.out 2>&1; ok=$(grep -c '\[.*ok.*\]:' t.out); err=$(grep -c '\[.*err.*\]:' t.out); echo $ok/$((ok + err)); }
work() { (src/redis-server --port 16398 --save '' > rs2.log 2>&1 &); for t in $(seq 50); do src/redis-cli -p 16398 ping > /dev/null 2>&1 && break; sleep 0.2; done; for i in $(seq 1 200); do echo "RPUSH l $i"; echo "INCRBY c $i"; done | src/redis-cli -p 16398 > /dev/null; src/redis-cli -p 16398 lrange l 0 4 | tr '\n' ' '; src/redis-cli -p 16398 get c; src/redis-cli -p 16398 shutdown nosave > /dev/null 2>&1; }
bench() { (src/redis-server --port 16397 --save '' > rs3.log 2>&1 &); sleep 1; src/redis-benchmark -p 16397 -q -n 100000 -t set,get,lpush,incr > /dev/null; src/redis-cli -p 16397 shutdown nosave > /dev/null 2>&1; }
