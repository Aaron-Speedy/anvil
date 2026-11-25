url=https://download.gnome.org/sources/libxml2/2.13/libxml2-2.13.4.tar.xz
build() { ./configure -q CC="$CC" CFLAGS="$CFLAGS" --without-python --without-lzma --without-zlib --without-icu --disable-shared > /dev/null && make -j4 > /dev/null; }
check() { make -j4 check > t.out 2>&1; p=$(grep -c "^PASS:" t.out); f=$(grep -c "^FAIL:" t.out); echo $p/$((p+f)); }
work() { ./xmllint --format test/valid/REC-xml-19980210.xml 2>/dev/null | md5sum; ./xmllint --noout --valid test/valid/xhtml1.xhtml 2>&1 | md5sum; }
bench() { for i in 1 2 3 4 5 6 7 8; do ./xmllint --noout --valid test/valid/REC-xml-19980210.xml; ./xmllint --format test/valid/xhtml1.xhtml > /dev/null; done; }
