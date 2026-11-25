url=https://download.savannah.gnu.org/releases/tinycc/tcc-0.9.27.tar.bz2
build() { ./configure --cc="$CC" --extra-cflags="$CFLAGS" > /dev/null && make -j4 tcc libtcc1.a > /dev/null; }
check() { make -C tests -k tests2-dir > t.out 2>&1; p=$(grep -c "^Test:.*\.\.\.\s*$\|^Test: " t.out); f=$(grep -c "FAIL\|Error" t.out); echo $((p-f))/$p; }
work() { printf '#include <stdio.h>\nint main(void){int s=0;for(int i=0;i<1000;i++)s+=i*i%%7;printf("%%d\\n",s);return 0;}\n' > w.c; ./tcc -B. -I./include -run w.c; }
bench() { for i in 1 2 3 4 5; do ./tcc -B. -I./include -c tcc.c -o /dev/null -DONE_SOURCE=1 2>/dev/null; done; }
