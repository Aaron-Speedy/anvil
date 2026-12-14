// serve.c: the server part's transport, frames on stdin and stdout (a
// relay carries them to the browser: tests/parts/browser.mjs):
// u32 length (of what follows), u8 'M' (a message) or 'R' (a reply), the
// bytes. Shared code, so in the server part only (the home).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../../parts/parts.h"

static int readall(void *p, size_t n)
{
    for (char *c = p; n;) {
        ssize_t k = read(0, c, n);
        if (k <= 0) return 0;
        c += k;
        n -= (size_t)k;
    }
    return 1;
}

static void frame(char type, av_bytes const *pieces, int32_t n)
{
    size_t len = 1;
    for (int32_t k = 0; k < n; k++) len += pieces[k].len;
    unsigned char h[5] = {(unsigned char)len, (unsigned char)(len >> 8), (unsigned char)(len >> 16),
                          (unsigned char)(len >> 24), (unsigned char)type};
    fwrite(h, 1, 5, stdout);
    for (int32_t k = 0; k < n; k++) fwrite(pieces[k].data, 1, pieces[k].len, stdout);
    fflush(stdout);
}

enum { ROOM = 1 << 16 };

// the next frame into buf: its type, or 0 at the end
static int next(unsigned char *buf, uint32_t *len)
{
    unsigned char h[5];
    if (!readall(h, 5)) return 0;
    *len = (uint32_t)h[0] | (uint32_t)h[1] << 8 | (uint32_t)h[2] << 16 | (uint32_t)h[3] << 24;
    if (*len - 1 > ROOM || !readall(buf, --*len)) return 0;
    return h[4];
}

// run a message (its bytes arguments point into msg while it runs)
static void run(unsigned char *msg, uint32_t len)
{
    static unsigned char out[ROOM];
    int32_t r = av_part_recv(msg, (int32_t)len, out, ROOM);
    if (r < 0) fprintf(stderr, "serve: a message refused\n");
    else if (msg[1] == 2) frame('R', &(av_bytes){(char *)out, (size_t)r}, 1);
}

void av_part_post(av_bytes const *pieces, int32_t n) { frame('M', pieces, n); }

// send, then run what arrives until the reply (into a buffer of its own:
// the message being run may still use the one it came in)
int32_t av_part_call(av_bytes const *pieces, int32_t n, void *reply, int32_t cap)
{
    unsigned char *buf = malloc(ROOM);
    frame('M', pieces, n);
    for (uint32_t len; buf;) {
        int t = next(buf, &len);
        if (!t || (t == 'R' && len > (uint32_t)cap)) break;
        if (t == 'R') {
            memcpy(reply, buf, len);
            free(buf);
            return (int32_t)len;
        }
        run(buf, len);
    }
    exit(1);   // the client went away: there is no reply to return
}

int main(void)
{
    static unsigned char msg[ROOM];
    for (uint32_t len; next(msg, &len) == 'M';) run(msg, len);
    return 0;
}
