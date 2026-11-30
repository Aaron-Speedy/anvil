// a64rt: a freestanding runtime for AArch64 test programs (no libc here):
// clang --target=aarch64-linux-gnu -ffreestanding -c. write through the
// syscall; printf of integers, strings and characters with flags, widths
// and size modifiers (%f %g %e print the bits of a double: the tests
// compare runs of one target), puts, putchar, memcpy, memmove, memset,
// strlen, a malloc that never frees, exit. Programs start at anvil's built-in _start (or _start below with
// -DA64RT_START, for other linkers).
typedef unsigned long size_t;
typedef __builtin_va_list va_list;

static long sys3(long n, long a, long b, long c)
{
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2) : "memory");
    return x0;
}

static char buf[4096];
static int nbuf;
static void flush(void)
{
    if (nbuf) sys3(64, 1, (long)buf, nbuf);
    nbuf = 0;
}
static void out(char c)
{
    if (nbuf == (int)sizeof(buf)) flush();
    buf[nbuf++] = c;
    if (c == '\n') flush();
}

// u in base, at least minw digits, padded to width (left: on the right)
static void outnum(char const *sign, unsigned long long u, unsigned base, int prec, int width, int left, char pad)
{
    char t[24];
    int n = 0;
    do t[n++] = "0123456789abcdef"[u % base]; while (u /= base);
    while (n < prec) t[n++] = '0';
    int len = n + (sign[0] != 0);
    if (pad == '0' && !left && sign[0]) out(sign[0]);
    for (int k = len; k < width && !left; k++) out(pad);
    if (pad != '0' && sign[0]) out(sign[0]);
    while (n) out(t[--n]);
    for (int k = len; k < width && left; k++) out(' ');
}

int printf(char const *f, ...)
{
    va_list ap;
    __builtin_va_start(ap, f);
    for (; *f; f++) {
        if (*f != '%') { out(*f); continue; }
        f++;
        int left = 0, width = 0, prec = -1, l = 0;
        char pad = ' ', plus = 0;
        for (;; f++) {
            if (*f == '-') left = 1;
            else if (*f == '0') pad = '0';
            else if (*f == '+') plus = '+';
            else if (*f == ' ') plus = plus ? plus : ' ';
            else break;
        }
        if (*f == '*') { width = __builtin_va_arg(ap, int); f++; }
        while (*f >= '0' && *f <= '9') width = width*10 + *f++ - '0';
        if (*f == '.') {
            prec = 0;
            f++;
            if (*f == '*') { prec = __builtin_va_arg(ap, int); f++; }
            while (*f >= '0' && *f <= '9') prec = prec*10 + *f++ - '0';
        }
        for (;; f++) {
            if (*f == 'l' || *f == 'j' || *f == 'z' || *f == 't') l++;
            else if (*f != 'h') break;
        }
        if (prec >= 0) pad = ' ';
        switch (*f) {
        case 'd': case 'i': {
            long long v = l ? __builtin_va_arg(ap, long long) : __builtin_va_arg(ap, int);
            char sg[2] = {v < 0 ? '-' : plus, 0};
            outnum(sg, v < 0 ? 0ull - (unsigned long long)v : (unsigned long long)v, 10, prec, width, left, pad);
        } break;
        case 'u': case 'x': case 'o': {
            unsigned long long u = l ? __builtin_va_arg(ap, unsigned long long) : __builtin_va_arg(ap, unsigned);
            outnum("", u, *f == 'u' ? 10 : *f == 'x' ? 16 : 8, prec, width, left, pad);
        } break;
        case 'p': outnum("", (unsigned long long)__builtin_va_arg(ap, void *), 16, 0, 0, 0, ' '); break;
        case 'c': out((char)__builtin_va_arg(ap, int)); break;
        case 's': {
            char const *s = __builtin_va_arg(ap, char const *);
            int n = 0;
            while (s[n] && (prec < 0 || n < prec)) n++;
            for (int k = n; k < width && !left; k++) out(' ');
            for (int k = 0; k < n; k++) out(s[k]);
            for (int k = n; k < width && left; k++) out(' ');
        } break;
        case 'f': case 'g': case 'e': case 'a': {
            double d = __builtin_va_arg(ap, double);
            unsigned long long u;
            __builtin_memcpy(&u, &d, 8);
            out('#');
            outnum("", u, 16, 16, 0, 0, ' ');
        } break;
        case '%': out('%'); break;
        default: out(*f); break;
        }
    }
    __builtin_va_end(ap);
    return 0;
}

int putchar(int c)
{
    out((char)c);
    return c;
}

int puts(char const *s)
{
    while (*s) out(*s++);
    out('\n');
    return 0;
}

void *memcpy(void *d, void const *s, size_t n)
{
    char *p = d;
    char const *q = s;
    while (n--) *p++ = *q++;
    return d;
}

void *memmove(void *d, void const *s, size_t n)
{
    char *p = d;
    char const *q = s;
    if (p < q) while (n--) *p++ = *q++;
    else while (n--) p[n] = q[n];
    return d;
}

size_t strlen(char const *s)
{
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

// memory that is never given back
static _Alignas(16) char heap[1 << 22];
static size_t heapused;
void *malloc(size_t n)
{
    n = (n + 15) & ~(size_t)15;
    if (n > sizeof(heap) - heapused) return 0;
    heapused += n;
    return heap + heapused - n;
}
void *calloc(size_t n, size_t k) { return malloc(n * k); }
void free(void *p) { (void)p; }

void *memset(void *d, int c, size_t n)
{
    char *p = d;
    while (n--) *p++ = (char)c;
    return d;
}

void exit(int c)
{
    flush();
    sys3(94, c, 0, 0);
    for (;;) {}
}

// for anvil-built test programs: a thread-local, printing without varargs
_Thread_local long rt_tls = 5;
void rt_print(long long v) { printf("%lld\n", v); }
void rt_printd(double v) { printf("%g\n", v); }

#ifdef A64RT_START
int main(void);
void _start(void) { exit(main()); }
#endif
