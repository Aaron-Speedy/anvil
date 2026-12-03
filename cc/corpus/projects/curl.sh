url=https://curl.se/download/curl-8.10.1.tar.xz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --without-ssl --without-libpsl --without-zstd --without-brotli --without-nghttp2 --without-libidn2 --disable-ldap --disable-shared > /dev/null && make -j${J:-4} > /dev/null; }
# perl 5.44 rejects one line of runtests.pl (a precedence warning made fatal)
check() { make -C tests -j${J:-4} > /dev/null 2>&1; sed -i 's/if(!$cmdtype eq "perl")/if($cmdtype ne "perl")/' tests/runtests.pl; cd tests && perl runtests.pl -a -j${J:-4} 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20 > ../t.out 2>&1; cd ..; sed -n 's/^TESTDONE: \([0-9]*\) tests out of \([0-9]*\) reported OK.*/\1\/\2/p' t.out; }
work() { src/curl --version | head -1 | cut -d' ' -f1-2; echo 'hello' > in.txt; src/curl -s file://$PWD/in.txt; src/curl -s "file://$PWD/in.txt" -w '%{size_download}\n' -o /dev/null; }
bench() { seq 1 2000000 > big.txt; for i in 1 2 3; do src/curl -s file://$PWD/big.txt -o /dev/null; done; }
