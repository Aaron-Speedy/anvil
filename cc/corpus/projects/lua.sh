url=https://www.lua.org/ftp/lua-5.4.7.tar.gz
tests=https://www.lua.org/tests/lua-5.4.7-tests.tar.gz
build() { cd src && $CC $CFLAGS -DLUA_USE_LINUX -o lua $(ls *.c | grep -v luac.c) -lm; }
check() {
    [ -f $DL/lua/tests.tar ] || curl -fsSL -o $DL/lua/tests.tar $tests
    mkdir -p t && tar xf $DL/lua/tests.tar -C t --strip-components=1
    (cd t && ../src/lua -e"_U=true" all.lua > ../t.out 2>&1); grep -q "final OK" t.out && echo 1/1 || echo 0/1
}
work() { cat > w.lua <<'L'
local t = {} for i = 1, 20000 do t[i] = (i * 7919) % 10007 end table.sort(t)
local s = 0 for i, v in ipairs(t) do s = (s * 31 + v) % 1000000007 end
local w = {} for x in ("the quick brown fox jumps over the lazy dog"):gmatch("%a+") do w[#w+1] = x:upper() end
print(s, table.concat(w, ","), string.format("%.10f %g", math.sin(1.5), 2^0.5), #t)
L
src/lua w.lua; }
bench() { cat > b.lua <<'L'
local function fib(n) if n < 2 then return n end return fib(n-1) + fib(n-2) end
local t = {} for i = 1, 300000 do t[i] = tostring(i) .. "x" end
local s = 0 for k = 1, 30 do for i = 1, #t, 7 do s = s + #t[i] end end
print(fib(30), s)
L
src/lua b.lua; }
jitwork() { cd src && $CC $CFLAGS -DLUA_USE_LINUX $(ls *.c | grep -v -e luac.c -e lua.c) -run lua.c ../w.lua; }
