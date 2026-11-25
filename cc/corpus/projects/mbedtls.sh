url=https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.2/mbedtls-3.6.2.tar.bz2
# AES-NI is inline assembly with SSE instructions, which avcc does not
# assemble: off for every compiler
build() { python3 scripts/config.py unset MBEDTLS_AESNI_C && make -j4 CC="$CC" CFLAGS="$CFLAGS -I../include" lib programs > /dev/null 2>&1 && make -j4 CC="$CC" CFLAGS="$CFLAGS" -C tests test_suite_aes.ecb test_suite_aes.cbc test_suite_ecp test_suite_gcm.aes128_en test_suite_md test_suite_ccm test_suite_chacha20 test_suite_bignum.misc > /dev/null 2>&1; }
check() { ok=0; n=0; cd tests; for t in test_suite_aes.ecb test_suite_aes.cbc test_suite_ecp test_suite_gcm.aes128_en test_suite_md test_suite_ccm test_suite_chacha20 test_suite_bignum.misc; do n=$((n+1)); [ -x $t ] && ./$t > /dev/null 2>&1 && ok=$((ok+1)); done; echo $ok/$n; }
work() { programs/hash/generic_sum SHA256 library/aes.c library/bignum.c | cut -c1-64; programs/test/selftest 2>&1 | grep -c passed; }
bench() { programs/test/benchmark sha256 aes_cbc rsa ecdh > /dev/null 2>&1; }
