url=https://ftp.gnu.org/gnu/make/make-4.4.1.tar.gz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --disable-nls > /dev/null && make -j${J:-4} > /dev/null; }
check() { make check > t.out 2>&1; p=$(grep -c "\.\.\. *ok" t.out); f=$(grep -c "FAILED (" t.out); echo $p/$((p+f)); }
work() { printf 'all: a b\n\t@echo $^ $(words x y z) $(patsubst %%.c,%%.o,a.c b.c)\na b:\n\t@echo $@\n' > w.mk; ./make -f w.mk; }
bench() { for i in 1 2 3 4 5 6 7 8; do ./make -s -f w.mk > /dev/null; done; printf 'X := $(foreach i,$(shell seq 1 3000),$(words $(wordlist 1,$(i),$(shell seq 1 50))))\nall:\n\t@echo $(words $(X))\n' > b.mk; ./make -s -f b.mk; }
