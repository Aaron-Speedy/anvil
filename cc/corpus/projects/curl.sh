url=https://curl.se/download/curl-8.10.1.tar.xz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --without-ssl --without-libpsl --without-zstd --without-brotli --without-nghttp2 --without-libidn2 --disable-ldap --disable-shared > /dev/null && make -j4 > /dev/null; }
check() { make -C tests -j4 > /dev/null 2>&1; cd tests && perl runtests.pl -a -j4 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 > ../t.out 2>&1; cd ..; grep -o "OK ([0-9]* out of [0-9]*" t.out | tail -1 | sed 's/OK (\([0-9]*\) out of \([0-9]*\)/\1\/\2/'; }
work() { src/curl --version | head -1 | cut -d' ' -f1-2; echo 'hello' > in.txt; src/curl -s file://$PWD/in.txt; src/curl -s "file://$PWD/in.txt" -w '%{size_download}\n' -o /dev/null; }
bench() { seq 1 2000000 > big.txt; for i in 1 2 3; do src/curl -s file://$PWD/big.txt -o /dev/null; done; }
