// parts.h: a C program in parts, built by avcc -part (docs/parts.md).
//
//   __server__ __boundary__ int64_t add(int32_t n);   // runs on the server; the client may call it
//   __client__ void draw(void);                        // runs in the browser only
//   static int clamp(int v);                           // shared: in each part that uses it
//
// avcc -part server builds the server's functions and the shared ones;
// avcc -part client (with -target wasm32-wasi) the client's. A call
// across parts goes through the transport: av_part_post and av_part_call
// are the host's, av_part_recv anvil's. Under other compilers, and avcc
// without -part, the markers mean nothing: one native program.
#ifndef PARTS_H
#define PARTS_H
#include <stddef.h>
#include <stdint.h>

// Bytes that cross parts (a string, say): data and length. Received, data
// points into the message, valid until the function returns.
typedef struct av_bytes { char const *data; size_t len; } av_bytes;

#ifdef __AVCC__
#define __client__   __attribute__((client))
#define __server__   __attribute__((server))
#define __boundary__ __attribute__((boundary))
#else
#define __client__
#define __server__
#define __boundary__
#endif

// The transport, which the host defines (in JavaScript for a wasm32 part):
// send a message given as pieces; send one and wait for the reply, which
// goes to reply (cap bytes of room), returning its length.
void    av_part_post(av_bytes const *pieces, int32_t n);
int32_t av_part_call(av_bytes const *pieces, int32_t n, void *reply, int32_t cap);
// Run a message that arrived: the reply's length (0 for a post), or -1.
int32_t av_part_recv(void const *msg, int32_t len, void *reply, int32_t cap);

#endif
