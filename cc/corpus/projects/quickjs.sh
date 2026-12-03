url=https://bellard.org/quickjs/quickjs-2024-01-13.tar.xz
build() { o=$CFLAGS; env -u CFLAGS make -j${J:-4} qjs CC="$CC" HOST_CC="$CC" CONFIG_LTO= CFLAGS_OPT="\$(CFLAGS) $o"; }
check() { ok=0; n=0; for t in "tests/test_closure.js" "tests/test_language.js" "tests/test_builtin.js" "tests/test_loop.js" "tests/test_std.js" "tests/test_worker.js" "--bignum tests/test_op_overloading.js" "--bignum tests/test_bignum.js" "--qjscalc tests/test_qjscalc.js"; do n=$((n+1)); ./qjs $t > /dev/null 2>&1 && ok=$((ok+1)); done; echo $ok/$n; }
work() { ./qjs -e 'let s=0; for (let i=0;i<100000;i++) s=(s*31+i)%1000003; let a=[]; for (let i=0;i<1000;i++) a.push((i*7919)%1009); a.sort((x,y)=>x-y); console.log(s, a.slice(0,5).join(","), JSON.stringify({x:[1,2,{y:"z"}]}), Math.sqrt(2).toFixed(12), (2n**100n).toString())'; }
bench() { ./qjs tests/microbench.js > /dev/null 2>&1 || ./qjs -e 'function fib(n){return n<2?n:fib(n-1)+fib(n-2)} console.log(fib(27))'; }
