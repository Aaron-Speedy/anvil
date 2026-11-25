url=https://prdownloads.sourceforge.net/tcl/tcl8.6.15-src.tar.gz
build() { cd unix && ./configure -q CC="$CC" CFLAGS="$CFLAGS" --disable-shared --disable-threads > /dev/null && make -j4 tclsh > /dev/null; }
check() { cd unix && make test > ../t.out 2>&1; cd ..; t=$(grep "^all.tcl:" t.out | tail -1); tot=$(echo "$t" | sed -n 's/.*Total\s*\([0-9]*\).*/\1/p'); f=$(echo "$t" | sed -n 's/.*Failed\s*\([0-9]*\).*/\1/p'); echo $((tot-f))/$tot; }
work() { echo 'set s 0; for {set i 0} {$i < 20000} {incr i} {incr s [expr {$i * $i % 13}]}; puts $s; puts [lsort -integer {5 3 9 1}]; puts [format %.5f [expr {sqrt(2)}]]; puts [string map {a b} banana]' | unix/tclsh; }
bench() { echo 'proc fib n {expr {$n < 2 ? $n : [fib [expr {$n-1}]] + [fib [expr {$n-2}]]}}; puts [fib 25]; set l {}; for {set i 0} {$i < 200000} {incr i} {lappend l [expr {$i * 7 % 1000}]}; puts [llength [lsort -integer $l]]' | unix/tclsh; }
