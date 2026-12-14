#!/bin/sh
# Parts (docs/parts.md): tests/parts.sh path/to/avcc
#   tests/parts.c       the API: a server part (JIT) and a client part
#                       (wasm32 under node) calling each other, the encoding
#                       of every type that crosses, refused messages, errors
#   examples/parts      built by avcc -part, run under node (tests/parts/app.mjs)
#                       and in headless Chromium, Firefox and WebKit
#                       (tests/parts/browser.mjs): JSPI, a Worker, posts only
#   tests/parts/bad.c   avcc's errors for what cannot cross; the manifest
# Needs node. The browser runs need chromium (CHROMIUM=path), firefox
# (FIREFOX=path, else on the PATH, else Playwright's), WebKitGTK's
# MiniBrowser and broadwayd (MINIBROWSER=path); each is left out, and
# said so, without its browser.
cd "$(dirname "$0")/.." || exit 1
AVCC=$(cd "$(dirname "$1")" && pwd)/$(basename "$1")
command -v ${NODE:-node} > /dev/null || { echo "parts tests: skipped (no node)"; exit 0; }
T=$(mktemp -d "${TMPDIR:-/tmp}/parts.XXXXXX")
trap 'rm -rf "$T"' EXIT
pass=0 fail=0
ok() { pass=$((pass + 1)); }
bad() { fail=$((fail + 1)); echo "FAIL $*"; }

if cc -std=c99 -O1 -g -w -o $T/parts tests/parts.c -lm; then
    ANVIL_DIR=$PWD timeout 120 $T/parts $T > $T/out 2>&1 && ok || { bad "tests/parts.c"; tail -20 $T/out; }
else
    bad "tests/parts.c (build)"
fi

E=$T/ex
mkdir -p $E
if $AVCC -part server -O2 -o $E/server examples/parts/app.c examples/parts/serve.c &&
   $AVCC -part client -target wasm32-wasi -nostdlib -shared -O2 -o $E/client.wasm -manifest $E/parts.json examples/parts/app.c; then
    ok
    timeout 60 ${NODE:-node} tests/parts/app.mjs $E > $T/out 2>&1 && ok || { bad "examples/parts under node"; cat $T/out; }
    command -v ${FIREFOX:-firefox} > /dev/null || FIREFOX=$(ls -d "$HOME"/.cache/ms-playwright/firefox-*/firefox/firefox 2> /dev/null | tail -1)
    for b in chromium firefox webkit; do
        case $b in
        chromium) have=$(command -v ${CHROMIUM:-chromium});;
        firefox) have=$(command -v ${FIREFOX:-firefox});;
        webkit) have=$(command -v broadwayd > /dev/null && command -v ${MINIBROWSER:-/usr/lib/webkit2gtk-4.1/MiniBrowser});;
        esac
        [ "$have" ] || { echo "(no $b: its run is left out)"; continue; }
        echo "$b: $have"
        FIREFOX=$FIREFOX timeout 150 ${NODE:-node} tests/parts/browser.mjs $E $PWD $b > $T/out 2>&1 && ok || { bad "examples/parts in $b"; cat $T/out; }
    done
else
    bad "examples/parts (avcc -part)"
fi

# what cannot cross, from avcc: function and line
$AVCC -part client -target wasm32-wasi -nostdlib -shared -o $T/bad.wasm tests/parts/bad.c > $T/err 2>&1 && bad "bad.c (client) compiled"
grep -q "peek: @[0-9]*, #[0-9]* (tests/parts/bad.c:9): calls secret, which runs on part server and is not a boundary function" $T/err && ok || { bad "a call to a non-boundary function"; cat $T/err; }
grep -q "pokes: @[0-9]*, #[0-9]* (tests/parts/bad.c:15): calls boundary function poke on part server: poke: parameter 1 is a pointer" $T/err && ok || { bad "a pointer across, the caller"; cat $T/err; }
$AVCC -part server -c -o $T/bad.o tests/parts/bad.c > $T/err 2>&1 && bad "bad.c (server) compiled"
grep -q "poke: @0, #0 (tests/parts/bad.c:5): boundary function: poke: parameter 1 is a pointer" $T/err && ok || { bad "a pointer across, the callee"; cat $T/err; }
$AVCC -c -o $T/bad.o tests/parts/bad.c > $T/err 2>&1 && ok || { bad "without -part: one native program"; cat $T/err; }
printf '#include "%s/parts/parts.h"\n__boundary__ int f(void) { return 1; }\n__client__ __server__ int g(void) { return 1; }\n' "$PWD" > $T/bad2.c
$AVCC -part server -c -o $T/bad2.o $T/bad2.c > $T/err 2>&1 && bad "bad2.c compiled"
grep -q "error: boundary function 'f' has no part" $T/err && grep -q "error: 'g' is marked both client and server" $T/err && ok || { bad "placement errors"; cat $T/err; }

# -part without -g: no debug info (the files and lines are for the errors)
$AVCC -part server -c -o $T/app.o examples/parts/app.c && ! readelf -S $T/app.o | grep -q debug_info && ok || bad "-part without -g has debug info"
# the manifest: every file compiled; a function two files declare differently
printf '#include "%s/parts/parts.h"\n__client__ __boundary__ void fa(int32_t n) { (void)n; }\n' "$PWD" > $T/ma.c
printf '#include "%s/parts/parts.h"\n__client__ __boundary__ int64_t fb(int64_t n) { return n; }\n__client__ __boundary__ void fa(int32_t n);\n' "$PWD" > $T/mb.c
printf '#include "%s/parts/parts.h"\n__client__ __boundary__ void fa(int64_t n) { (void)n; }\n' "$PWD" > $T/mc.c
if $AVCC -part client -target wasm32-wasi -nostdlib -shared -o $T/m.wasm -manifest $T/m.json $T/ma.c $T/mb.c &&
   ${NODE:-node} -e 'const m = JSON.parse(require("fs").readFileSync(process.argv[1], "utf8")); if (m.functions.map(f => f.sig).join() !== "fa(i32),fb(i64)->i64") process.exit(1)' $T/m.json; then ok
else bad "the manifest of two files"; cat $T/m.json; fi
$AVCC -part client -target wasm32-wasi -nostdlib -shared -o $T/m.wasm -manifest $T/m.json $T/ma.c $T/mc.c > $T/err 2>&1 && bad "manifest: fa declared two ways"
grep -q "avcc: boundary function fa differs between $T/ma.c and $T/mc.c" $T/err && ok || { bad "manifest: fa declared two ways"; cat $T/err; }

echo "parts tests: $pass passed, $fail failed"
