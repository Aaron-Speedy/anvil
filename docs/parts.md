# Parts: one program, several places

A program can run in more than one place: a server, and a browser that
runs part of it as WebAssembly. anvil builds such a program from one
source. Each function is placed on a part; a function placed nowhere is
shared and goes into each part that uses it. Code calls a function of
another part only through a boundary function, and anvil writes both
ends of that call: on the caller's side a stub that encodes the arguments
into bytes and hands them to a transport the host provides, on the
callee's side a receiver that decodes them and makes the call. anvil has
no networking: the transport is the host's (a pipe in the tests, HTTP or
a WebSocket in a real program).

Contents:

1. The API
2. A program: a server and a browser part
3. The rules
4. The encoding
5. Waiting: calls and posts, and which browsers
6. Hosts: C and JavaScript
7. How it works
8. The GPU, and Core3

## 1. The API

```c
void    av_part(av_module *, av_str part, int32_t flags);    // AV_PART_HOME
void    av_partfn(av_module *, av_str fn, av_str part, int32_t flags);
                                                     // AV_PART_BOUNDARY
av_type av_partbytes(av_module *);           // bytes: {PTR data, PTR len}
av_str  av_partmanifest(av_arena *, av_module *);   // the boundary, JSON

// the transport, which the host defines (imports from "env" on wasm32):
void    av_part_post(av_bytes const *pieces, int32_t n);
int32_t av_part_call(av_bytes const *pieces, int32_t n,
                     void *reply, int32_t cap);
// the receiver, which anvil makes in a part with boundary functions:
int32_t av_part_recv(void const *msg, int32_t len, void *reply, int32_t cap);
void   *av_part_inbox(void);       // wasm32: AV_PART_INBOX bytes for a host
```

In C, with avcc and `parts/parts.h`:

```c
__server__ __boundary__ int64_t add(int32_t n);   // runs on the server;
                                                  // the client may call it
__client__ void draw(void);                       // runs in the browser
static int clamp(int v, int lo, int hi);          // shared

avcc -part server -o server app.c serve.c
avcc -part client -target wasm32-wasi -nostdlib -shared -o client.wasm \
     -manifest parts.json app.c
```

A part is a module: `av_part` says which part the module is, and the
module is built and output as any other (an object, an executable, a
wasm module). The front end builds the whole program for each part, with
the same placements, and each part keeps its own. Without `-part` avcc
ignores the markers: the program is one native program, and boundary
calls are plain calls.

## 2. A program: a server and a browser part

`examples/parts/app.c`, whole. The server keeps a tally; the browser adds
to it and shows it.

```c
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
```

The server part is `server` (`app.c` and `examples/parts/serve.c`, its
transport: frames on stdin and stdout, 80 lines). It has `add`, `sign`,
`clamp`, the receiver, and stubs for the client's boundary functions. The
client part is `client.wasm`, about 3 KB: `clicked`, `signin`, `signed_by`,
`clamp`, `decimal`, the receiver, and stubs for `add` and `sign`; its
imports are `page_set`, `av_part_post` and `av_part_call`.
`examples/parts/index.html` is the page: it loads `client.wasm` with
`parts/parts.js`, sends messages by `POST /m` (a call's reply is the
response) and receives them on an `EventSource`. `tests/parts/browser.mjs`
is a relay between it and the server program, and runs it in headless
Chromium.

## 3. The rules

- **A function runs where it is placed.** A part keeps the functions
  placed on it. A function or data placed nowhere is shared: in the home
  part (`AV_PART_HOME`, avcc's `server`: the one with `main`) it is the
  part's own, in another part it is compiled where that part's own
  functions reach it, and left out elsewhere. So `clamp` is in both parts
  above, `decimal` only in the client's, and the server's `total` only in
  the server's.
- **Across parts, only boundary functions.** A call (or any use) of a
  function placed on another part is an error unless it is a boundary
  function:

  ```
  peek: @0, #0 (line 9): calls secret, which runs on part server and is
  not a boundary function (only boundary functions are called across parts)
  ```

  Data holding the address of another part's function is an error too.
- **What crosses.** A boundary function's parameters are integers (`i8`
  to `i64`, signed or not), `float`, `double`, structs and arrays of
  those, by value, nested; and `av_bytes`, bytes with their length (a
  string, a buffer: a parameter only). Its result is void or one of those
  but bytes. Pointers never cross: memory is not shared, so a pointer
  would mean nothing on the other side. Unions do not cross (no one
  layout to encode), nor `long double`, `__int128` or vectors. Each is an
  error where the function is defined and where it is called:

  ```
  pokes: @0, #1 (line 15): calls boundary function poke on part server:
  poke: parameter 1 is a pointer, which cannot cross parts (send what it
  points to: av_bytes)
  poke: @0, #0 (line 5): boundary function: poke: parameter 1 is a
  pointer, which cannot cross parts (send what it points to: av_bytes)
  ```

- **A result means a wait; void means a post.** A boundary function with a
  result is a call: the caller waits for the reply. A void one is a
  post: the message goes, the caller goes on, and nothing comes back. To
  return variable-length data, post it back (as `sign` does with
  `signed_by`).
- **Received bytes are borrowed.** An `av_bytes` argument points into the
  message, valid until the function returns: copy what you keep.
- **Layout is each part's own.** A struct crosses field by field, so the
  server's (LP64) and the browser's (ILP32) layouts need not agree; only
  the field types must.

## 4. The encoding

Version 1 (`AV_PART_ENCODING`), little-endian, nothing aligned, no
padding:

```
message = u8 version (1), u8 kind (1 post, 2 call), u16 0, u32 id,
          the arguments in order
reply   = the result
i8 u8 = 1 byte, i16 u16 = 2, i32 f32 = 4, i64 f64 = 8 (IEEE 754 bits)
struct  = its fields in order;  array = its elements in order
bytes   = u32 length, the bytes
```

The id is the 32-bit FNV-1a hash of the function's signature, written
as the manifest writes it:

```
add(i32)->i64
sign(bytes)
s_rec({i8,u8,i16,u16,i32,i64,f32,f64},{{f64,f64},[i16*3]},[i32*20],bytes)->...
```

so two parts built from different declarations of a function do not
understand each other's messages, rather than misread them. A receiver
refuses (returns -1) a message whose version, kind, id or length is not
one of its functions', or whose reply would not fit; no argument is
decoded past the message's end. A transport that frames messages (a
length, a call number) does so around them: that is its own business.

`add(7)` is `01 02 00 00 df 1b b3 2c 07 00 00 00`; its reply, the total
12, is `0c 00 00 00 00 00 00 00`.

The manifest (`av_partmanifest`, `avcc -manifest`) lists the boundary
functions, one a line:

```json
{"encoding": 1, "part": "client", "inbox": 65536, "functions": [
 {"name": "signed_by", "part": "client", "kind": "post", "id": 899029280, "sig": "signed_by(bytes,i64)"},
 {"name": "add", "part": "server", "kind": "call", "id": 749934047, "sig": "add(i32)->i64"},
 ...]}
```

## 5. Waiting: calls and posts, and which browsers

A post never waits: the stub hands the message to `av_part_post` and
returns. That works in every browser, from anywhere.

A call waits inside `av_part_call` until the reply is there. Native code
simply blocks (on a socket, a pipe). WebAssembly in a browser cannot block
the page's thread, so a wasm caller waits in one of two ways, with the
same module:

- **JSPI** (JavaScript Promise Integration): `av_part_call` is a
  suspending import (`WebAssembly.Suspending`) and the receiver a
  promising export (`WebAssembly.promising`), so a `fetch` can carry the
  call and the module resumes when it answers. Chromium has it (Chrome
  137 and later); Safari does not, nor did Firefox by default when this
  was written. `parts.js` uses it where it exists.
- **A Worker**: the module runs in a Worker, whose `av_part_call` blocks
  in `Atomics.wait` on a `SharedArrayBuffer` until the main thread writes
  the reply. Every current browser has it, but a `SharedArrayBuffer`
  needs the page to be cross-origin isolated (COOP and COEP headers),
  which limits what the page may embed. Core3's bridge does this
  (`design/web.md` there); `parts.js` takes a synchronous `call` for it.

So the choice is the program's, function by function, and visible in
the signature: a post works everywhere and costs one message; a call
costs a round trip and, in a browser without JSPI, a Worker. The tests
run both in headless Chromium: the call by JSPI, then the page with JSPI
turned off, where posts go both ways and the call says it needs JSPI.

A message that arrives while a part waits in a call runs at once (that
is how calls nest: a client calls the server, which calls the client
back). Each message runs to its end; a host runs one message at a time
per module (`parts.js` queues them), so a wasm part is never entered
twice from two places.

## 6. Hosts: C and JavaScript

A native host defines `av_part_post` and `av_part_call` and calls
`av_part_recv` for each message that arrives (`examples/parts/serve.c`).
Pieces are `{data, len}` pairs with the C layout of `struct iovec`
(`writev` can send them as they are): the stub encodes the fixed fields
into one buffer on its stack and passes the bytes arguments as pieces of
their own, never copying them. `av_part_call` writes the reply at
`reply` and returns its length; the stub traps if the length is not the
result's (the transport broke its word). A transport that cannot deliver
does not return: it exits, or longjmps, or, in JavaScript, throws.

`parts/parts.js` is the JavaScript side of a wasm32 part:

```js
import { Part } from './parts.js';
const P = new Part(manifest, { post(bytes) { ... }, call(bytes) { ... } });
const { instance } = await WebAssembly.instantiate(wasm, { env: { ...P.imports(), ...mine } });
P.attach(instance);
await P.call('clicked', 5);                     // a boundary function of this part
socket.onmessage = e => P.deliver(new Uint8Array(e.data));
```

`call` returns the reply, or a promise of it (then JSPI is needed).
`P.call(name, ...args)` encodes a call from the manifest's signature, so
JavaScript calls the part's boundary functions as the other part would:
numbers for 32-bit integers and floats, BigInts for 64-bit integers,
Uint8Arrays or strings (as UTF-8) for bytes, arrays for structs and
arrays. `deliver` copies a message into the module's inbox
(`av_part_inbox`, 64 KiB, used as a stack so nested messages do not
overwrite the one running) and runs it.

## 7. How it works

At its first output a part module is resolved (`av_partsresolve_`):

1. From the roots (the functions placed on the part; in the home part
   every function and datum placed nowhere; exports; constructors of the
   part's own functions) the references are followed through function
   bodies and data. A reference to another part's boundary function is
   noted; to another part's other functions, it is an error at that
   instruction.
2. What was not reached is dropped, and the symbols only it used are
   unused again (the client does not import the server's `printf`).
3. For each boundary function of another part, a stub of its name
   (weak, so objects compiled apart may each have one): it builds the
   header and the fixed fields in a stack buffer, the pieces in another,
   and calls `av_part_post` or `av_part_call`, then decodes the reply.
4. For each boundary function of this part, a handler that checks the
   kind, the lengths and the reply's room, decodes the arguments
   (structs into stack slots, field by field; arrays of more than eight
   elements in a loop; bytes as a pointer into the message), calls the
   function and encodes its result; and an entry `{u32 id, handler}` in
   the `av_parts` section. `av_part_recv` (weak) walks that section, from
   `__start_av_parts` to `__stop_av_parts`, so every object of a part
   brings its own functions.

All of it is built with anvil's own API, then optimized and compiled
with the rest of the module.

Costs: a call or post is its encoding (a store per field, no allocation)
and the transport. A receiver finds a function by a linear scan of the
part's boundary functions (a compare each). The client part carries the
stubs of the boundary functions it calls and the receiver of its own;
the inbox is 64 KiB of zeroed memory in the wasm module (not in the
file).

## 8. The GPU, and Core3

**One idea of where a function runs.** The GPU work (`docs/gpu.md` on
its branch) places kernels and shader stages on a device with
attributes too (`__kernel__`, `__vertex__`, `__pixel__`), and calls them
by a launch with an argument pointer. Both are a function placed on a
part; they differ in the boundary. A device shares memory with its
host: its functions are compiled from the host's module (`av_gpu`), with
the host's layout, and a launch passes a pointer. A wasm client does not
share memory: it is a module of its own, and a call passes its arguments
by value, encoded. The two compose: a kernel stays in the part whose
module compiles it (the server's, or the client's when the browser runs
it through WebGPU), and when the GPU branch is merged a device can be
named by the same `av_partfn` placement (a part whose functions are
compiled by `av_gpu` and called by launch), rather than by a second
mechanism.

**Core3.** c3c already builds `client fn`s into a wasm module of their
own (`gen_web`) and carries calls with Stet over its WebSocket. It could
build its client and server modules as parts: `av_part` on each, its
`client fn`s and the server functions they call placed with
`av_partfn`, and anvil's stubs and receivers in place of the hand-written
glue for those calls; `bridge.js` would take the manifest. Stet stays
the encoding where shapes evolve across versions (saved data, calls
between programs of different ages): anvil's encoding is for parts built
together, and its ids refuse a mismatch rather than convert it. c3c's
JSPI-or-Worker choice is the same one described above.
