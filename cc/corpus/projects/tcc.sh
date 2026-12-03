url=https://github.com/TinyCC/tinycc/archive/refs/heads/mob.tar.gz
build() { ./configure --cc="$CC" --extra-cflags="$CFLAGS" > /dev/null && make -j${J:-4} > /dev/null; }
check() { make -C tests/tests2 -k > t.out 2>&1; t=$(grep -c "^Test:" t.out); f=$(grep -ci "^Test:.*fail" t.out); echo $((t-f))/$t; }
work() { printf '#include <stdio.h>\nint main(void){int s=0;for(int i=0;i<1000;i++)s+=i*i%%7;printf("%%d\\n",s);return 0;}\n' > w.c; ./tcc -B. -I./include -run w.c; }
bench() { for i in 1 2 3 4 5; do ./tcc -B. -I./include -c tcc.c -o /dev/null -DONE_SOURCE=1 2>/dev/null; done; }
