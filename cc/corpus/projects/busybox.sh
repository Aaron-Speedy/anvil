url=https://busybox.net/downloads/busybox-1.36.1.tar.bz2
build() { make defconfig > /dev/null 2>&1 && sed -i 's/^CONFIG_TC=y/# CONFIG_TC is not set/' .config && make -j4 CC="$CC" HOSTCC=gcc EXTRA_CFLAGS="$CFLAGS" busybox > /dev/null 2>&1; }
check() { ok=0; n=0; for c in "echo hi" "seq 3" "sort -r" "md5sum" "wc -l" "sed s/a/b/" "awk {print\$1}" "tr a-z A-Z" "expr 6 \* 7" "grep -c 1"; do n=$((n+1)); printf 'a b\n1 2\n' | ./busybox $c > /dev/null 2>&1 && ok=$((ok+1)); done; echo $ok/$n; }
work() { seq 1 2000 | ./busybox awk '{s+=$1*$1%7} END{print s}'; seq 1 500 | ./busybox sort -r | ./busybox md5sum; echo hello | ./busybox sed 's/l/L/g'; ./busybox expr 123456789 \* 3; }
bench() { seq 1 300000 > in.txt; for i in 1 2 3; do ./busybox sort -n -r in.txt | ./busybox md5sum > /dev/null; ./busybox awk '{s+=$1} END{print s}' in.txt > /dev/null; ./busybox gzip -c in.txt | ./busybox gunzip | ./busybox wc -l > /dev/null; done; }
