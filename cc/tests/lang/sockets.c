// glibc's socket calls through GNU C's transparent_union (__SOCKADDR_ARG:
// connect, accept, bind, getsockname take any sockaddr pointer, or 0),
// and a transparent union of one's own; a Unix socket in the abstract
// namespace (no file). Core3's rpc: avcc took such a union argument for
// a struct and refused it.
#define _GNU_SOURCE
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

typedef union { int *ip; long *lp; } num __attribute__((transparent_union));
static int first(num u) { return *u.ip; }

int main(void)
{
    int x = 41;
    struct sockaddr_un a;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    snprintf(a.sun_path + 1, sizeof a.sun_path - 1, "avcc-sockets-%d", (int)getpid());
    socklen_t len = (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + strlen(a.sun_path + 1));
    int l = socket(AF_UNIX, SOCK_STREAM, 0);
    if (l < 0 || bind(l, (struct sockaddr *)&a, len) || listen(l, 2)) return 1;
    int c1 = socket(AF_UNIX, SOCK_STREAM, 0), c2 = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(c1, (struct sockaddr *)&a, len) || connect(c2, (const struct sockaddr *)&a, len)) return 2;
    struct sockaddr_un p;
    socklen_t pl = sizeof p;
    int s1 = accept(l, (struct sockaddr *)&p, &pl);
    int s2 = accept(l, 0, 0);
    char b[8] = {0};
    if (s1 < 0 || s2 < 0 || write(c1, "hi", 2) != 2 || write(c2, "yo", 2) != 2) return 3;
    if (read(s1, b, 2) != 2 || read(s2, b + 2, 2) != 2) return 4;
    struct sockaddr_un q;
    socklen_t ql = sizeof q;
    if (getsockname(l, (struct sockaddr *)&q, &ql)) return 5;
    printf("%s %d %d %d %d\n", b, p.sun_family == AF_UNIX, q.sun_family == AF_UNIX, ql == len, first(&x) + 1);
    close(s1); close(s2); close(c1); close(c2); close(l);
    return 0;
}
