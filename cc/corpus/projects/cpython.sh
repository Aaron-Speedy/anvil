url=https://www.python.org/ftp/python/3.12.7/Python-3.12.7.tar.xz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" OPT="" --without-pymalloc --disable-test-modules > /dev/null && make -j4 python > /dev/null 2>&1; }
check() { ./python -m test -q test_int test_list test_dict test_string test_re test_math test_json test_bisect test_heapq test_struct test_unicode test_set test_tuple test_bytes test_float > t.out 2>&1; p=$(grep -o "[0-9]* tests* OK" t.out | grep -o "^[0-9]*"); echo "${p:-0}/15"; }
work() { ./python -c "import json, re; d = {str(i): i*i for i in range(2000)}; print(sum(d.values()), len(json.dumps(d)), re.sub(r'(\d)(\d)', r'\2\1', '12345678'), sorted(d)[:3], 2**200 % 1000007, round(3.14159 ** 2.5, 8))"; }
bench() { ./python -c "
def fib(n): return n if n < 2 else fib(n-1) + fib(n-2)
print(fib(25)); print(len(sorted(str(i * 7919 % 100003) for i in range(300000))))"; }
