url=https://ftp.gnu.org/gnu/bash/bash-5.2.37.tar.gz
# pre-C23 code: () declarations without prototypes
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS -std=gnu17" --disable-nls --without-bash-malloc > /dev/null && make -j${J:-4} > /dev/null; }
check() { make tests > t.out 2>&1; t=$(grep -c "^run-" t.out); d=$(grep -c "^[<>]" t.out); echo "$t scripts, $d diff lines"; }
work() { ./bash -c 'f() { local s=0; for ((i=0;i<20000;i++)); do s=$(( (s*31+i) % 1000003 )); done; echo $s; }; f; a=(3 1 2); echo ${a[@]/2/x} ${#a[@]} "${BASH_VERSINFO[0]}"; printf "%05.2f\n" 3.14159'; }
bench() { ./bash -c 'for ((i=0;i<600000;i++)); do x=$((i*7%13)); s="$s$x"; [ ${#s} -gt 100 ] && s=; done; echo $x'; }
