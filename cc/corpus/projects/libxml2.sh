url=https://download.gnome.org/sources/libxml2/2.13/libxml2-2.13.4.tar.xz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --without-python --without-lzma --without-zlib --without-icu --disable-shared > /dev/null && make -j${J:-4} > /dev/null; }
# its test programs (make check stops at testModule, which needs a shared
# library, before counting anything)
check() { make -j${J:-4} runtest testrecurse testapi testchar testdict testparser testThreads > /dev/null 2>&1; ok=0; for t in runtest testrecurse testapi testchar testdict testparser testThreads; do ./$t > /dev/null 2>&1 && ok=$((ok+1)); done; echo $ok/7; }
work() { ./xmllint --format test/valid/REC-xml-19980210.xml 2>/dev/null | md5sum; ./xmllint --noout --valid test/valid/xhtml1.xhtml 2>&1 | md5sum; }
bench() { for i in 1 2 3 4 5 6 7 8; do ./xmllint --noout --valid test/valid/REC-xml-19980210.xml; ./xmllint --format test/valid/xhtml1.xhtml > /dev/null; done; }
