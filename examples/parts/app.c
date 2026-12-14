// app.c: one program in two parts. The server keeps a tally; the browser
// adds to it and shows it, and learns who signed it.
//
//   avcc -part server -o server app.c serve.c
//   avcc -part client -target wasm32-wasi -nostdlib -shared -o client.wasm \
//        -manifest parts.json app.c
#include "../../parts/parts.h"

// the page: the browser's JavaScript defines it (a wasm import)
void page_set(char const *id, char const *text, size_t len);

// shared: compiled into each part that uses it (here, both)
static int clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static size_t decimal(char *out, int64_t v)
{
    char t[24];
    size_t n = 0, k = 0;
    uint64_t u = v < 0 ? -(uint64_t)v : (uint64_t)v;
    do t[n++] = (char)('0' + u % 10); while (u /= 10);
    if (v < 0) out[k++] = '-';
    while (n) out[k++] = t[--n];
    return k;
}

// ---- the server
static int64_t total;
static char signer[32];

__client__ __boundary__ void signed_by(av_bytes name, int64_t total);

__server__ __boundary__ int64_t add(int32_t n)   // a call: the caller waits for the total
{
    total += clamp(n, -100, 100);
    return total;
}

__server__ __boundary__ void sign(av_bytes name)   // a post: the caller goes on
{
    size_t n = name.len < sizeof signer ? name.len : sizeof signer;
    for (size_t i = 0; i < n; i++) signer[i] = name.data[i];
    signed_by((av_bytes){signer, n}, total);         // a post back to the browser
}

// ---- the browser
__client__ __boundary__ void clicked(int32_t n)   // the page's button
{
    char b[24];
    int64_t t = add(clamp(n, -10, 10));              // waits for the server
    page_set("total", b, decimal(b, t));
}

__client__ __boundary__ void signin(av_bytes name)
{
    sign(name);
}

__client__ __boundary__ void signed_by(av_bytes name, int64_t t)
{
    char b[64];
    size_t k = 0;
    for (size_t i = 0; i < name.len && k < 32; i++) b[k++] = name.data[i];
    b[k++] = ' ';
    b[k++] = '@';
    k += decimal(b + k, t);
    page_set("who", b, k);
}
