url=https://github.com/mruby/mruby/archive/refs/tags/3.3.0.tar.gz
build() { CC="$CC" LD="$CC" CFLAGS="$CFLAGS" rake -m -j4 > /dev/null 2>&1; }
check() { CC="$CC" LD="$CC" rake test > t.out 2>&1; t=$(grep -o "Total: *[0-9]*" t.out | tail -1 | grep -o "[0-9]*$"); ok=$(grep -o " OK: *[0-9]*" t.out | tail -1 | grep -o "[0-9]*$"); echo ${ok:-0}/${t:-0}; }
work() { bin/mruby -e 'a = (1..2000).map { |i| i * i % 97 }; puts a.sum, a.sort.uniq.size, "abc".upcase * 2, 2**70'; }
bench() { bin/mruby -e 'def fib(n) n < 2 ? n : fib(n-1) + fib(n-2) end; puts fib(27); h = {}; 300000.times { |i| h[i % 1000] = i.to_s }; puts h.size'; }
