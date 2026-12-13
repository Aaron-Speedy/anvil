// A small C library for avcc -target jvm: compiled C in the program's
// memory, against glibc's headers (32-bit), its only ties to the host the
// main class's imports (__jvm_write, __jvm_read, __jvm_exit, the clocks,
// __jvm_strtod, __jvm_memmove, and for files __jvm_open, __jvm_close,
// __jvm_seek, __jvm_remove, __jvm_rename), which a host may replace
// (av_wasmimport).
// stdio, string, stdlib (malloc, qsort, strtol, strtod, glibc's rand),
// ctype (glibc's tables), the math functions java.lang.Math lacks, time.
// Files through java.io.RandomAccessFile (stdio's and open, read, write,
// lseek, close; no stat, directories or tmpfile); no setjmp, signals or
// threads.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <float.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <time.h>
#include <sys/time.h>
#include <unistd.h>
#include <assert.h>
#include <signal.h>
#include <fcntl.h>
#include <complex.h>

#undef memchr   // (C23 glibc: const-preserving macros)
#undef memrchr
#undef strchr
#undef strrchr
#undef strstr
#undef strpbrk
#undef bsearch

int __jvm_write(int fd, void const *p, int n);
int __jvm_read(int fd, void *p, int n);
void __jvm_exit(int code) __attribute__((noreturn));
long long __jvm_nanotime(void);
long long __jvm_millis(void);
double __jvm_strtod(char const *p, int n);
void __jvm_memmove(void *d, void const *s, int n);
int __jvm_open(char const *p, int n, int flags);   // flags: 1 write, 2 create, 4 truncate, 8 exclusive; -2: it exists
int __jvm_close(int fd);
long long __jvm_seek(int fd, long long off, int whence);
int __jvm_remove(char const *p, int n);
int __jvm_rename(char const *p, int n, char const *q, int k);

// ---------------------------------------------------------------- errno

static int errno_;
int *__errno_location(void) { return &errno_; }

// ---------------------------------------------------------------- string

// Memory is the main class's long[]: whole aligned words move with
// System.arraycopy (__jvm_memmove), so copies align both ends when they can.
void *memcpy(void *d, void const *s, size_t n)
{
    char *p = d;
    char const *q = s;
    if (n >= 16 && !(((uintptr_t)p ^ (uintptr_t)q) & 7)) {
        while ((uintptr_t)p & 7) { *p++ = *q++; n--; }
        size_t w = n & ~(size_t)7;
        __jvm_memmove(p, q, (int)w);
        p += w;
        q += w;
        n -= w;
    }
    while (n >= 8) { uint64_t x; __builtin_memcpy(&x, q, 8); __builtin_memcpy(p, &x, 8); p += 8; q += 8; n -= 8; }
    if (n >= 4) { uint32_t x; __builtin_memcpy(&x, q, 4); __builtin_memcpy(p, &x, 4); p += 4; q += 4; n -= 4; }
    while (n--) *p++ = *q++;
    return d;
}
void *memmove(void *d, void const *s, size_t n)
{
    if ((char *)d + n <= (char const *)s || (char const *)s + n <= (char *)d) return memcpy(d, s, n);
    if (n) __jvm_memmove(d, s, (int)n);
    return d;
}
void *mempcpy(void *d, void const *s, size_t n) { return (char *)memcpy(d, s, n) + n; }
void *memset(void *d, int c, size_t n)
{
    unsigned char *p = d;
    while (n && ((uintptr_t)p & 7)) { *p++ = (unsigned char)c; n--; }
    uint64_t w = (unsigned char)c * 0x0101010101010101ull;
    for (; n >= 8; n -= 8, p += 8) *(uint64_t *)p = w;
    while (n--) *p++ = (unsigned char)c;
    return d;
}
int memcmp(void const *a, void const *b, size_t n)
{
    unsigned char const *p = a, *q = b;
    for (; n; n--, p++, q++) if (*p != *q) return *p - *q;
    return 0;
}
void *memchr(void const *s, int c, size_t n)
{
    unsigned char const *p = s;
    for (; n; n--, p++) if (*p == (unsigned char)c) return (void *)p;
    return 0;
}
void *memrchr(void const *s, int c, size_t n)
{
    unsigned char const *p = s;
    while (n--) if (p[n] == (unsigned char)c) return (void *)(p + n);
    return 0;
}
size_t strlen(char const *s) { char const *p = s; while (*p) p++; return (size_t)(p - s); }
size_t strnlen(char const *s, size_t n) { size_t k = 0; while (k < n && s[k]) k++; return k; }
char *strcpy(char *d, char const *s) { char *r = d; while ((*d++ = *s++)); return r; }
char *stpcpy(char *d, char const *s) { while ((*d = *s++)) d++; return d; }
char *strncpy(char *d, char const *s, size_t n)
{
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}
char *strcat(char *d, char const *s) { strcpy(d + strlen(d), s); return d; }
char *strncat(char *d, char const *s, size_t n)
{
    char *p = d + strlen(d);
    while (n-- && *s) *p++ = *s++;
    *p = 0;
    return d;
}
int strcmp(char const *a, char const *b)
{
    while (*a && *a == *b) a++, b++;
    return (unsigned char)*a - (unsigned char)*b;
}
int strncmp(char const *a, char const *b, size_t n)
{
    for (; n; n--, a++, b++) {
        if (*a != *b) return (unsigned char)*a - (unsigned char)*b;
        if (!*a) return 0;
    }
    return 0;
}
int strcoll(char const *a, char const *b) { return strcmp(a, b); }
size_t strxfrm(char *d, char const *s, size_t n) { size_t l = strlen(s); if (l < n) strcpy(d, s); return l; }
int strcasecmp(char const *a, char const *b)
{
    while (*a && tolower((unsigned char)*a) == tolower((unsigned char)*b)) a++, b++;
    return tolower((unsigned char)*a) - tolower((unsigned char)*b);
}
int strncasecmp(char const *a, char const *b, size_t n)
{
    for (; n; n--, a++, b++) {
        int x = tolower((unsigned char)*a), y = tolower((unsigned char)*b);
        if (x != y) return x - y;
        if (!x) return 0;
    }
    return 0;
}
char *strchr(char const *s, int c)
{
    for (;; s++) {
        if (*s == (char)c) return (char *)s;
        if (!*s) return 0;
    }
}
char *strchrnul(char const *s, int c) { while (*s && *s != (char)c) s++; return (char *)s; }
char *strrchr(char const *s, int c)
{
    char const *r = 0;
    for (;; s++) {
        if (*s == (char)c) r = s;
        if (!*s) return (char *)r;
    }
}
char *strstr(char const *h, char const *n)
{
    size_t k = strlen(n);
    if (!k) return (char *)h;
    for (; *h; h++) if (*h == *n && !strncmp(h, n, k)) return (char *)h;
    return 0;
}
size_t strspn(char const *s, char const *a) { size_t n = 0; while (s[n] && strchr(a, s[n])) n++; return n; }
size_t strcspn(char const *s, char const *a) { size_t n = 0; while (s[n] && !strchr(a, s[n])) n++; return n; }
char *strpbrk(char const *s, char const *a) { s += strcspn(s, a); return *s ? (char *)s : 0; }
char *strtok_r(char *s, char const *d, char **save)
{
    if (!s) s = *save;
    s += strspn(s, d);
    if (!*s) { *save = s; return 0; }
    char *e = s + strcspn(s, d);
    if (*e) *e++ = 0;
    *save = e;
    return s;
}
char *strtok(char *s, char const *d) { static char *save; return strtok_r(s, d, &save); }
char *strsep(char **sp, char const *d)
{
    char *s = *sp;
    if (!s) return 0;
    char *e = s + strcspn(s, d);
    if (*e) *e++ = 0; else e = 0;
    *sp = e;
    return s;
}
char *strdup(char const *s) { size_t n = strlen(s) + 1; char *p = malloc(n); if (p) memcpy(p, s, n); return p; }
char *strndup(char const *s, size_t n)
{
    n = strnlen(s, n);
    char *p = malloc(n + 1);
    if (p) { memcpy(p, s, n); p[n] = 0; }
    return p;
}
char *strerror(int e)
{
    switch (e) {
    case 0: return "Success";
    case EPERM: return "Operation not permitted";
    case ENOENT: return "No such file or directory";
    case EIO: return "Input/output error";
    case EBADF: return "Bad file descriptor";
    case ENOMEM: return "Cannot allocate memory";
    case EACCES: return "Permission denied";
    case EEXIST: return "File exists";
    case EINVAL: return "Invalid argument";
    case ENOSPC: return "No space left on device";
    case ERANGE: return "Numerical result out of range";
    case EDOM: return "Numerical argument out of domain";
    case ENOSYS: return "Function not implemented";
    default: return "Unknown error";
    }
}

// ---------------------------------------------------------------- memory

extern char __heap_base[];
static char *brk_;
void *sbrk(intptr_t n)
{
    if (!brk_) brk_ = __heap_base;
    char *old = brk_;
    uintptr_t end = (uintptr_t)brk_ + (uintptr_t)n;
    uintptr_t have = (uintptr_t)__builtin_wasm_memory_size(0) << 16;
    if (n > 0 && end > have) {
        uintptr_t pages = (end - have + 65535) >> 16;
        uintptr_t more = have >> 16 > pages ? have >> 16 : pages;   // at least double
        if (more + (have >> 16) > 32767) more = pages;
        if (__builtin_wasm_memory_grow(0, more) < 0) { errno = ENOMEM; return (void *)-1; }
    }
    brk_ = (char *)end;
    return old;
}

// Size classes of powers of two (16 bytes and up), a free list each; the
// class in the 8-byte header before the block.
static void *freel[32];
static int sizeclass(size_t n)
{
    int c = 4;
    while (((size_t)1 << c) < n + 8) c++;
    return c;
}
void *malloc(size_t n)
{
    if (n > 0x7ff00000) { errno = ENOMEM; return 0; }
    int c = sizeclass(n);
    unsigned *h;
    if (freel[c]) {
        h = freel[c];
        freel[c] = *(void **)(h + 2);
    } else {
        h = sbrk((intptr_t)1 << c);
        if (h == (void *)-1) return 0;
    }
    h[0] = (unsigned)c;
    h[1] = 0xa11ca7ed;
    return h + 2;
}
void free(void *p)
{
    if (!p) return;
    unsigned *h = (unsigned *)p - 2;
    if (h[1] != 0xa11ca7ed) { static char const m[] = "free(): invalid pointer\n"; __jvm_write(2, m, sizeof m - 1); abort(); }
    h[1] = 0;
    int c = (int)h[0];
    *(void **)p = freel[c];
    freel[c] = h;
}
void *calloc(size_t n, size_t k)
{
    if (k && n > 0x7ff00000 / k) { errno = ENOMEM; return 0; }
    void *p = malloc(n * k);
    if (p) memset(p, 0, n * k);
    return p;
}
void *realloc(void *p, size_t n)
{
    if (!p) return malloc(n);
    unsigned *h = (unsigned *)p - 2;
    size_t have = ((size_t)1 << h[0]) - 8;
    if (n <= have) return p;
    void *q = malloc(n);
    if (!q) return 0;
    memcpy(q, p, have);
    free(p);
    return q;
}
void *reallocarray(void *p, size_t n, size_t k) { return k && n > 0x7ff00000 / k ? 0 : realloc(p, n * k); }
size_t malloc_usable_size(void *p) { return p ? ((size_t)1 << ((unsigned *)p - 2)[0]) - 8 : 0; }
int posix_memalign(void **r, size_t al, size_t n)
{
    if (al <= 8) { *r = malloc(n); return *r ? 0 : ENOMEM; }
    char *p = malloc(n + al + 8);   // never freed by free()
    if (!p) return ENOMEM;
    *r = (void *)(((uintptr_t)p + al - 1) & ~(uintptr_t)(al - 1));
    return 0;
}
void *aligned_alloc(size_t al, size_t n) { void *r; return posix_memalign(&r, al, n) ? 0 : r; }
void *memalign(size_t al, size_t n) { return aligned_alloc(al, n); }

// ---------------------------------------------------------------- exit

static void (*atexits[64])(void);
static int natexit;
int atexit(void (*f)(void)) { if (natexit == 64) return -1; atexits[natexit++] = f; return 0; }
int __cxa_atexit(void (*f)(void *), void *a, void *d) { (void)a; (void)d; return atexit((void (*)(void))f); }
void exit(int code)
{
    while (natexit) atexits[--natexit]();
    fflush(0);
    __jvm_exit(code);
}
void _exit(int code) { __jvm_exit(code); }
void _Exit(int code) { __jvm_exit(code); }
void quick_exit(int code) { __jvm_exit(code); }
void abort(void) { fflush(0); __jvm_exit(134); }
void __assert_fail(char const *e, char const *file, unsigned line, char const *fn)
{
    fprintf(stderr, "%s:%u: %s: Assertion `%s' failed.\n", file, line, fn, e);
    abort();
}
void __stack_chk_fail(void) { abort(); }
char *getenv(char const *n) { (void)n; return 0; }
int setenv(char const *n, char const *v, int o) { (void)n; (void)v; (void)o; return 0; }
int unsetenv(char const *n) { (void)n; return 0; }
int system(char const *c) { return c ? -1 : 0; }
__sighandler_t signal(int s, __sighandler_t h) { (void)s; (void)h; return SIG_DFL; }
int raise(int s) { if (s == SIGABRT) abort(); return 0; }

// ---------------------------------------------------------------- ctype (glibc's tables)

#define B(x) ((unsigned short)(x))
static unsigned short ctab[384];
static int lowtab[384], uptab[384];
static unsigned short const *ctabp;
static int const *lowp, *upp;
static void ctinit(void)
{
    for (int c = -128; c < 256; c++) {
        unsigned short v = 0;
        int u = c & 255;
        if (c >= 0 && c < 128) {
            if (u >= 'A' && u <= 'Z') v |= _ISupper | _ISalpha | _ISalnum | _ISgraph | _ISprint;
            if (u >= 'a' && u <= 'z') v |= _ISlower | _ISalpha | _ISalnum | _ISgraph | _ISprint;
            if (u >= '0' && u <= '9') v |= _ISdigit | _ISalnum | _ISgraph | _ISprint | _ISxdigit;
            if ((u >= 'a' && u <= 'f') || (u >= 'A' && u <= 'F')) v |= _ISxdigit;
            if (u == ' ' || (u >= 9 && u <= 13)) v |= _ISspace;
            if (u == ' ' || u == '\t') v |= _ISblank;
            if (u < 32 || u == 127) v |= _IScntrl;
            if (u > 32 && u < 127 && !(v & _ISalnum)) v |= _ISpunct | _ISgraph | _ISprint;
            if (u == ' ') v |= _ISprint;
        }
        ctab[c + 128] = B(v);
        lowtab[c + 128] = c >= 'A' && c <= 'Z' ? c + 32 : c;
        uptab[c + 128] = c >= 'a' && c <= 'z' ? c - 32 : c;
    }
    ctabp = ctab + 128;
    lowp = lowtab + 128;
    upp = uptab + 128;
}
unsigned short const **__ctype_b_loc(void) { if (!ctabp) ctinit(); return &ctabp; }
int const **__ctype_tolower_loc(void) { if (!ctabp) ctinit(); return &lowp; }
int const **__ctype_toupper_loc(void) { if (!ctabp) ctinit(); return &upp; }
#undef isalpha
#undef isdigit
#undef isalnum
#undef isspace
#undef isupper
#undef islower
#undef isxdigit
#undef isprint
#undef isgraph
#undef ispunct
#undef iscntrl
#undef isblank
#undef tolower
#undef toupper
#undef isascii
#undef toascii
#define CT(name, bit) int name(int c) { if (!ctabp) ctinit(); return c >= -128 && c < 256 ? ctabp[c] & (bit) : 0; }
CT(isalpha, _ISalpha) CT(isdigit, _ISdigit) CT(isalnum, _ISalnum) CT(isspace, _ISspace) CT(isupper, _ISupper)
CT(islower, _ISlower) CT(isxdigit, _ISxdigit) CT(isprint, _ISprint) CT(isgraph, _ISgraph) CT(ispunct, _ISpunct)
CT(iscntrl, _IScntrl) CT(isblank, _ISblank)
int tolower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }
int toupper(int c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }
int isascii(int c) { return !(c & ~0x7f); }
int toascii(int c) { return c & 0x7f; }

// ---------------------------------------------------------------- numbers

static unsigned long long strtoux(char const *s, char **end, int base, int *neg, int *over, unsigned long long max)
{
    char const *p = s;
    while (isspace((unsigned char)*p)) p++;
    *neg = 0;
    *over = 0;
    if (*p == '-' || *p == '+') *neg = *p++ == '-';
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] | 32) == 'x' && isxdigit((unsigned char)p[2])) { p += 2; base = 16; }
    else if ((base == 0 || base == 2) && p[0] == '0' && (p[1] | 32) == 'b' && (p[2] == '0' || p[2] == '1')) { p += 2; base = 2; }
    else if (base == 0) base = *p == '0' ? 8 : 10;
    unsigned long long v = 0;
    char const *d = p;
    for (;; p++) {
        int c = (unsigned char)*p, x = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'z' ? (c | 32) - 'a' + 10 : 99;
        if (x >= base) break;
        if (v > (max - (unsigned)x) / (unsigned)base) *over = 1;
        else v = v * (unsigned)base + (unsigned)x;
    }
    if (p == d) { if (end) *end = (char *)s; return 0; }
    if (end) *end = (char *)p;
    return v;
}
long long strtoll(char const *s, char **e, int b)
{
    int neg, over;
    unsigned long long v = strtoux(s, e, b, &neg, &over, ULLONG_MAX);
    if (over || v > (unsigned long long)LLONG_MAX + neg) { errno = ERANGE; return neg ? LLONG_MIN : LLONG_MAX; }
    return neg ? (long long)(0 - v) : (long long)v;
}
unsigned long long strtoull(char const *s, char **e, int b)
{
    int neg, over;
    unsigned long long v = strtoux(s, e, b, &neg, &over, ULLONG_MAX);
    if (over) { errno = ERANGE; return ULLONG_MAX; }
    return neg ? 0 - v : v;
}
long strtol(char const *s, char **e, int b)
{
    int neg, over;
    unsigned long long v = strtoux(s, e, b, &neg, &over, ULLONG_MAX);
    if (over || v > (unsigned long long)LONG_MAX + neg) { errno = ERANGE; return neg ? LONG_MIN : LONG_MAX; }
    return neg ? (long)(0 - v) : (long)v;
}
unsigned long strtoul(char const *s, char **e, int b)
{
    int neg, over;
    unsigned long long v = strtoux(s, e, b, &neg, &over, ULLONG_MAX);
    if (over || v > ULONG_MAX) { errno = ERANGE; return ULONG_MAX; }
    return neg ? (unsigned long)(0 - v) : (unsigned long)v;
}
long long strtoimax(char const *s, char **e, int b) { return strtoll(s, e, b); }
unsigned long long strtoumax(char const *s, char **e, int b) { return strtoull(s, e, b); }
// (glibc's C23 headers name these __isoc23_strtol and the like, so they
// are defined under those names; older programs call the plain ones)
long long strtoll_(char const *, char **, int) __asm__("strtoll") __attribute__((alias("__isoc23_strtoll")));
unsigned long long strtoull_(char const *, char **, int) __asm__("strtoull") __attribute__((alias("__isoc23_strtoull")));
long strtol_(char const *, char **, int) __asm__("strtol") __attribute__((alias("__isoc23_strtol")));
unsigned long strtoul_(char const *, char **, int) __asm__("strtoul") __attribute__((alias("__isoc23_strtoul")));
int atoi(char const *s) { return (int)strtol(s, 0, 10); }
long atol(char const *s) { return strtol(s, 0, 10); }
long long atoll(char const *s) { return strtoll(s, 0, 10); }

// The valid prefix of a C float (as strtod reads it), parsed by Java
// (Double.parseDouble rounds correctly).
double strtod(char const *s, char **end)
{
    char const *p = s;
    while (isspace((unsigned char)*p)) p++;
    char const *st = p;
    int neg = *p == '-';
    if (*p == '-' || *p == '+') p++;
    if (!strncasecmp(p, "inf", 3)) {
        p += strncasecmp(p, "infinity", 8) ? 3 : 8;
        if (end) *end = (char *)p;
        return neg ? -HUGE_VAL : HUGE_VAL;
    }
    if (!strncasecmp(p, "nan", 3)) {
        p += 3;
        if (*p == '(') { char const *q = p + 1; while (isalnum((unsigned char)*q) || *q == '_') q++; if (*q == ')') p = q + 1; }
        if (end) *end = (char *)p;
        return neg ? -NAN : NAN;
    }
    char buf[512];
    int n = 0, hex = p[0] == '0' && (p[1] | 32) == 'x', digits = 0;
    for (char const *q = st; q < p; q++) buf[n++] = *q;
    if (hex) { buf[n++] = '0'; buf[n++] = 'x'; p += 2; }
    for (; hex ? isxdigit((unsigned char)*p) : isdigit((unsigned char)*p); p++, digits++) if (n < 500) buf[n++] = *p;
    if (*p == '.') {
        if (n < 500) buf[n++] = '.';
        for (p++; hex ? isxdigit((unsigned char)*p) : isdigit((unsigned char)*p); p++, digits++) if (n < 500) buf[n++] = *p;
    }
    if (!digits) { if (end) *end = (char *)s; return 0; }
    char const *e = p;
    if ((*e | 32) == (hex ? 'p' : 'e')) {
        char const *q = e + 1;
        if (*q == '-' || *q == '+') q++;
        if (isdigit((unsigned char)*q)) {
            buf[n++] = hex ? 'p' : 'e';
            if (e[1] == '-' || e[1] == '+') buf[n++] = e[1];
            int k = 0;
            for (; isdigit((unsigned char)*q); q++) if (k++ < 6) buf[n++] = *q;
            p = q;
        }
    }
    if (hex && !memchr(buf, 'p', (size_t)n)) { buf[n++] = 'p'; buf[n++] = '0'; }
    if (end) *end = (char *)p;
    double v = __jvm_strtod(buf, n);
    if (v == HUGE_VAL || v == -HUGE_VAL || (v == 0 && digits)) {
        int nz = 0;   // underflow to zero: some digit not 0
        for (int k = 0; k < n && (buf[k] | 32) != (hex ? 'p' : 'e'); k++) nz |= (hex ? isxdigit((unsigned char)buf[k]) && buf[k] != '0' && (k > 1 || !hex) : buf[k] >= '1' && buf[k] <= '9');
        if (v != 0 || nz) errno = ERANGE;
    }
    return v;
}
float strtof(char const *s, char **e) { return (float)strtod(s, e); }
long double strtold(char const *s, char **e) { return strtod(s, e); }
double atof(char const *s) { return strtod(s, 0); }

int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
long long llabs(long long x) { return x < 0 ? -x : x; }
div_t div(int a, int b) { div_t r = {a / b, a % b}; return r; }
ldiv_t ldiv(long a, long b) { ldiv_t r = {a / b, a % b}; return r; }
lldiv_t lldiv(long long a, long long b) { lldiv_t r = {a / b, a % b}; return r; }

// glibc's rand: TYPE_3, x[i] = x[i-3] + x[i-31], seeded by 16807 * x mod 2^31-1
static int32_t rstate[31];
static int rf = 3, rr = 0, rseeded;
void srand(unsigned seed)
{
    if (!seed) seed = 1;
    rstate[0] = (int32_t)seed;
    long word = (int32_t)seed;
    for (int i = 1; i < 31; i++) {
        long hi = word / 127773, lo = word % 127773;
        word = 16807 * lo - 2836 * hi;
        if (word < 0) word += 2147483647;
        rstate[i] = (int32_t)word;
    }
    rf = 3;
    rr = 0;
    rseeded = 1;
    for (int i = 0; i < 310; i++) rand();
}
int rand(void)
{
    if (!rseeded) srand(1);
    rstate[rf] = (int32_t)((uint32_t)rstate[rf] + (uint32_t)rstate[rr]);
    int r = (int)(((uint32_t)rstate[rf] >> 1) & 0x7fffffff);
    if (++rf >= 31) { rf = 0; ++rr; }
    else if (++rr >= 31) rr = 0;
    return r;
}
long random(void) { return rand(); }
void srandom(unsigned s) { srand(s); }

// qsort: a stable merge sort, as glibc's (insertion below 8)
static void msort(char *b, size_t n, size_t sz, int (*cmp)(void const *, void const *), char *t)
{
    if (n < 8) {
        for (size_t i = 1; i < n; i++) {
            size_t j = i;
            memcpy(t, b + i * sz, sz);
            while (j > 0 && cmp(b + (j - 1) * sz, t) > 0) { memcpy(b + j * sz, b + (j - 1) * sz, sz); j--; }
            memcpy(b + j * sz, t, sz);
        }
        return;
    }
    size_t h = n / 2;
    msort(b, h, sz, cmp, t);
    msort(b + h * sz, n - h, sz, cmp, t);
    size_t i = 0, j = h, k = 0;
    while (i < h && j < n) {
        if (cmp(b + i * sz, b + j * sz) <= 0) memcpy(t + k++ * sz, b + i++ * sz, sz);
        else memcpy(t + k++ * sz, b + j++ * sz, sz);
    }
    while (i < h) memcpy(t + k++ * sz, b + i++ * sz, sz);
    memcpy(b, t, k * sz);
}
void qsort(void *b, size_t n, size_t sz, int (*cmp)(void const *, void const *))
{
    if (n < 2 || !sz) return;
    char *t = malloc(n * sz + sz);
    if (!t) return;
    msort(b, n, sz, cmp, t);
    free(t);
}
void *bsearch(void const *k, void const *b, size_t n, size_t sz, int (*cmp)(void const *, void const *))
{
    char const *p = b;
    while (n) {
        size_t h = n / 2;
        int c = cmp(k, p + h * sz);
        if (!c) return (void *)(p + h * sz);
        if (c > 0) { p += (h + 1) * sz; n -= h + 1; } else n = h;
    }
    return 0;
}

// ---------------------------------------------------------------- math (what Math lacks)

static uint64_t dbits(double x) { uint64_t u; memcpy(&u, &x, 8); return u; }
static double bitsd(uint64_t u) { double x; memcpy(&x, &u, 8); return x; }
double frexp(double x, int *e)
{
    uint64_t u = dbits(x);
    int ex = (int)(u >> 52 & 0x7ff);
    if (!ex) {
        if (x == 0) { *e = 0; return x; }
        x = frexp(x * 0x1p64, e);
        *e -= 64;
        return x;
    }
    if (ex == 0x7ff) { *e = 0; return x; }
    *e = ex - 1022;
    return bitsd((u & 0x800fffffffffffffull) | 0x3fe0000000000000ull);
}
double scalbn(double x, int n)
{
    if (n > 1023) { x *= 0x1p1023; n -= 1023; if (n > 1023) { x *= 0x1p1023; n -= 1023; if (n > 1023) n = 1023; } }
    else if (n < -1022) { x *= 0x1p-1022 * 0x1p53; n += 1022 - 53; if (n < -1022) { x *= 0x1p-1022 * 0x1p53; n += 1022 - 53; if (n < -1022) n = -1022; } }
    return x * bitsd((uint64_t)(0x3ff + n) << 52);
}
double ldexp(double x, int n) { return scalbn(x, n); }
double scalbln(double x, long n) { return scalbn(x, n > INT_MAX ? INT_MAX : n < INT_MIN ? INT_MIN : (int)n); }
double modf(double x, double *ip)
{
    double t = __builtin_trunc(x);
    *ip = t;
    if (isinf(x)) return copysign(0.0, x);
    return copysign(x - t, x);
}
double fabs(double x) { return __builtin_fabs(x); }
double trunc(double x) { return __builtin_trunc(x); }
double round(double x) { return __builtin_round(x); }
double nearbyint(double x) { return __builtin_rint(x); }
long lround(double x) { return (long)__builtin_round(x); }
long long llround(double x) { return (long long)__builtin_round(x); }
long lrint(double x) { return (long)__builtin_rint(x); }
long long llrint(double x) { return (long long)__builtin_rint(x); }
double copysign(double x, double y) { return __builtin_copysign(x, y); }
double fmin(double x, double y) { return __builtin_fmin(x, y); }
double fmax(double x, double y) { return __builtin_fmax(x, y); }
double fdim(double x, double y) { return x > y ? x - y : isnan(x) || isnan(y) ? x + y : 0; }
double nan(char const *s) { (void)s; return NAN; }
double exp2(double x) { return pow(2, x); }
double log2(double x)
{
    int e;
    double m = frexp(x, &e);
    if (x > 0 && m == 0.5) return e - 1;
    return log(x) / 0.69314718055994530942;
}
double logb(double x) { int e; if (x == 0) return -HUGE_VAL; if (!isfinite(x)) return x * x; frexp(x, &e); return e - 1; }
int ilogb(double x) { int e; if (x == 0) return FP_ILOGB0; frexp(x, &e); return e - 1; }
double remainder(double x, double y) { return x - __builtin_rint(x / y) * y; }
double asinh(double x) { return x < 0 ? -asinh(-x) : log(x + sqrt(x * x + 1)); }
double acosh(double x) { return log(x + sqrt(x * x - 1)); }
double atanh(double x) { return 0.5 * log1p(2 * x / (1 - x)); }
double fma(double x, double y, double z) { return x * y + z; }   // (not fused)
double erf(double x)   // Abramowitz-Stegun 7.1.26 refined: within 1e-7
{
    double t = 1 / (1 + 0.3275911 * fabs(x));
    double y = 1 - (((((1.061405429 * t - 1.453152027) * t) + 1.421413741) * t - 0.284496736) * t + 0.254829592) * t * exp(-x * x);
    return x < 0 ? -y : y;
}
double erfc(double x) { return 1 - erf(x); }
double lgamma(double x)
{
    if (x < 0.5) return log(3.14159265358979323846 / fabs(sin(3.14159265358979323846 * x))) - lgamma(1 - x);
    static double const g[9] = {0.99999999999980993, 676.5203681218851, -1259.1392167224028, 771.32342877765313,
        -176.61503916999185, 12.507343278686905, -0.13857109526572012, 9.9843695780195716e-6, 1.5056327351493116e-7};
    x -= 1;
    double a = g[0], t = x + 7.5;
    for (int i = 1; i < 9; i++) a += g[i] / (x + i);
    return 0.5 * log(2 * 3.14159265358979323846) + (x + 0.5) * log(t) - t + log(a);
}
double tgamma(double x)
{
    if (x < 0.5) return 3.14159265358979323846 / (sin(3.14159265358979323846 * x) * tgamma(1 - x));
    return exp(lgamma(x));
}
#define F1(name) float name##f(float x) { return (float)name((double)x); }
#define F2(name) float name##f(float x, float y) { return (float)name((double)x, (double)y); }
F1(sin) F1(cos) F1(tan) F1(asin) F1(acos) F1(atan) F1(exp) F1(log) F1(log10) F1(log2) F1(exp2) F1(sqrt) F1(cbrt)
F1(sinh) F1(cosh) F1(tanh) F1(asinh) F1(acosh) F1(atanh) F1(expm1) F1(log1p) F1(floor) F1(ceil) F1(trunc) F1(round)
F1(rint) F1(nearbyint) F1(fabs) F1(erf) F1(erfc) F1(lgamma) F1(tgamma) F1(logb)
F2(atan2) F2(pow) F2(hypot) F2(fmin) F2(fmax) F2(copysign) F2(fdim) F2(remainder)
float frexpf(float x, int *e) { return (float)frexp(x, e); }
float ldexpf(float x, int n) { return (float)scalbn(x, n); }
float scalbnf(float x, int n) { return (float)scalbn(x, n); }
float modff(float x, float *ip) { double i; double r = modf(x, &i); *ip = (float)i; return (float)r; }
long lroundf(float x) { return lround(x); }
long lrintf(float x) { return lrint(x); }
float nanf(char const *s) { (void)s; return NAN; }
float fmaf(float x, float y, float z) { return (float)((double)x * y + z); }
void sincos(double x, double *s, double *c) { *s = sin(x); *c = cos(x); }
#define L1(name) long double name##l(long double x) { return name((double)x); }
#define L2(name) long double name##l(long double x, long double y) { return name((double)x, (double)y); }
L1(sin) L1(cos) L1(tan) L1(exp) L1(log) L1(sqrt) L1(floor) L1(ceil) L1(fabs) L1(trunc) L1(round) L1(log10) L1(log2)
L2(pow) L2(atan2) L2(fmod) L2(hypot) L2(copysign) L1(atan) L1(asin) L1(acos) L1(cbrt) L1(exp2) L1(expm1) L1(log1p)
long double frexpl(long double x, int *e) { return frexp(x, e); }
long double ldexpl(long double x, int n) { return scalbn(x, n); }
long double modfl(long double x, long double *ip) { double i; double r = modf(x, &i); *ip = i; return r; }
int __fpclassify(double x)
{
    uint64_t u = dbits(x);
    int e = (int)(u >> 52 & 0x7ff);
    return !e ? (u << 1 ? FP_SUBNORMAL : FP_ZERO) : e == 0x7ff ? (u << 12 ? FP_NAN : FP_INFINITE) : FP_NORMAL;
}
int __fpclassifyf(float x) { return __fpclassify(x); }
int __signbit(double x) { return (int)(dbits(x) >> 63); }
int __signbitf(float x) { return __signbit(x); }
int __isnan(double x) { return x != x; }
int __isinf(double x) { return isinf(x) ? (x < 0 ? -1 : 1) : 0; }
int __finite(double x) { return isfinite(x); }
int __isnanf(float x) { return x != x; }
int __isinff(float x) { return __isinf(x); }
int __finitef(float x) { return isfinite(x); }



// ---------------------------------------------------------------- __int128 division

static unsigned __int128 udivmod128(unsigned __int128 n, unsigned __int128 d, unsigned __int128 *rem)
{
    if (!d) { volatile int z = 0; z = 1 / z; }
    if ((n >> 64) == 0 && (d >> 64) == 0) {
        unsigned long long a = (unsigned long long)n, b = (unsigned long long)d;
        if (rem) *rem = a % b;
        return a / b;
    }
    unsigned __int128 q = 0, r = 0;
    int top = 127;
    while (top >= 0 && !((n >> top) & 1)) top--;
    for (int i = top; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= (unsigned __int128)1 << i; }
    }
    if (rem) *rem = r;
    return q;
}
unsigned __int128 __udivti3(unsigned __int128 a, unsigned __int128 b) { return udivmod128(a, b, 0); }
unsigned __int128 __umodti3(unsigned __int128 a, unsigned __int128 b) { unsigned __int128 r; udivmod128(a, b, &r); return r; }
__int128 __divti3(__int128 a, __int128 b)
{
    unsigned __int128 q = udivmod128(a < 0 ? -(unsigned __int128)a : (unsigned __int128)a, b < 0 ? -(unsigned __int128)b : (unsigned __int128)b, 0);
    return (a < 0) != (b < 0) ? -(__int128)q : (__int128)q;
}
__int128 __modti3(__int128 a, __int128 b)
{
    unsigned __int128 r;
    udivmod128(a < 0 ? -(unsigned __int128)a : (unsigned __int128)a, b < 0 ? -(unsigned __int128)b : (unsigned __int128)b, &r);
    return a < 0 ? -(__int128)r : (__int128)r;
}
double __floatuntidf(unsigned __int128 a)
{
    if (!(a >> 64)) return (double)(unsigned long long)a;
    int sh = 64;   // keep 64 bits and a sticky bit, then one rounding
    while (sh > 0 && !(a >> (64 + sh - 1))) sh--;
    unsigned long long hi = (unsigned long long)(a >> sh) | ((a & (((unsigned __int128)1 << sh) - 1)) != 0);
    if (hi >> 63) hi = (hi >> 1) | (hi & 1), sh++;
    return scalbn((double)(long long)hi, sh);
}
double __floattidf(__int128 a) { return a < 0 ? -__floatuntidf(-(unsigned __int128)a) : __floatuntidf((unsigned __int128)a); }
float __floatuntisf(unsigned __int128 a)
{
    if (!(a >> 64)) return (float)(unsigned long long)a;
    int sh = 64;
    while (sh > 0 && !(a >> (64 + sh - 1))) sh--;
    unsigned long long hi = (unsigned long long)(a >> sh) | ((a & (((unsigned __int128)1 << sh) - 1)) != 0);
    if (hi >> 63) hi = (hi >> 1) | (hi & 1), sh++;
    return (float)scalbn((float)(long long)hi, sh);
}
float __floattisf(__int128 a) { return a < 0 ? -__floatuntisf(-(unsigned __int128)a) : __floatuntisf((unsigned __int128)a); }
unsigned __int128 __fixunsdfti(double x)
{
    if (!(x >= 1)) return 0;
    if (x >= 0x1p128) return ~(unsigned __int128)0;
    int e;
    double m = frexp(x, &e);   // x = m 2^e, m in [0.5, 1)
    unsigned long long k = (unsigned long long)scalbn(m, 64 > e ? e : 64);
    return e > 64 ? (unsigned __int128)k << (e - 64) : k;
}
__int128 __fixdfti(double x)
{
    if (x != x) return 0;
    if (x >= 0x1p127) return (__int128)(~(unsigned __int128)0 >> 1);
    if (x <= -0x1p127) return -(__int128)(~(unsigned __int128)0 >> 1) - 1;
    return x < 0 ? -(__int128)__fixunsdfti(-x) : (__int128)__fixunsdfti(x);
}
unsigned __int128 __fixunssfti(float x) { return __fixunsdfti(x); }
__int128 __fixsfti(float x) { return __fixdfti(x); }

// ---------------------------------------------------------------- complex

// the compilers' multiplication and division (C Annex G: infinities
// recovered from NaN results), as compiler-rt has them
double _Complex __muldc3(double a, double b, double c, double d)
{
    double ac = a * c, bd = b * d, ad = a * d, bc = b * c;
    double x = ac - bd, y = ad + bc;
    if (isnan(x) && isnan(y)) {
        int re = 0;
        if (isinf(a) || isinf(b)) { a = copysign(isinf(a) ? 1 : 0, a); b = copysign(isinf(b) ? 1 : 0, b); if (isnan(c)) c = copysign(0, c); if (isnan(d)) d = copysign(0, d); re = 1; }
        if (isinf(c) || isinf(d)) { c = copysign(isinf(c) ? 1 : 0, c); d = copysign(isinf(d) ? 1 : 0, d); if (isnan(a)) a = copysign(0, a); if (isnan(b)) b = copysign(0, b); re = 1; }
        if (!re && (isinf(ac) || isinf(bd) || isinf(ad) || isinf(bc))) { if (isnan(a)) a = copysign(0, a); if (isnan(b)) b = copysign(0, b); if (isnan(c)) c = copysign(0, c); if (isnan(d)) d = copysign(0, d); re = 1; }
        if (re) { x = INFINITY * (a * c - b * d); y = INFINITY * (a * d + b * c); }
    }
    double _Complex z;
    __real__ z = x;
    __imag__ z = y;
    return z;
}
double _Complex __divdc3(double a, double b, double c, double d)
{
    int ilogbw = 0;
    double logbw = logb(fmax(fabs(c), fabs(d)));
    if (isfinite(logbw)) { ilogbw = (int)logbw; c = scalbn(c, -ilogbw); d = scalbn(d, -ilogbw); }
    double den = c * c + d * d;
    double x = scalbn((a * c + b * d) / den, -ilogbw), y = scalbn((b * c - a * d) / den, -ilogbw);
    if (isnan(x) && isnan(y)) {
        if (den == 0 && (!isnan(a) || !isnan(b))) { x = copysign(INFINITY, c) * a; y = copysign(INFINITY, c) * b; }
        else if ((isinf(a) || isinf(b)) && isfinite(c) && isfinite(d)) {
            a = copysign(isinf(a) ? 1 : 0, a); b = copysign(isinf(b) ? 1 : 0, b);
            x = INFINITY * (a * c + b * d); y = INFINITY * (b * c - a * d);
        } else if (isinf(logbw) && logbw > 0 && isfinite(a) && isfinite(b)) {
            c = copysign(isinf(c) ? 1 : 0, c); d = copysign(isinf(d) ? 1 : 0, d);
            x = 0 * (a * c + b * d); y = 0 * (b * c - a * d);
        }
    }
    double _Complex z;
    __real__ z = x;
    __imag__ z = y;
    return z;
}
float _Complex __mulsc3(float a, float b, float c, float d)
{
    double _Complex r = __muldc3(a, b, c, d);
    float _Complex z;
    __real__ z = (float)__real__ r;
    __imag__ z = (float)__imag__ r;
    return z;
}
float _Complex __divsc3(float a, float b, float c, float d)
{
    double _Complex r = __divdc3(a, b, c, d);
    float _Complex z;
    __real__ z = (float)__real__ r;
    __imag__ z = (float)__imag__ r;
    return z;
}
static double _Complex mkc(double x, double y) { double _Complex z; __real__ z = x; __imag__ z = y; return z; }
double cabs(double _Complex z) { return hypot(__real__ z, __imag__ z); }
double carg(double _Complex z) { return atan2(__imag__ z, __real__ z); }
double _Complex cexp(double _Complex z) { double e = exp(__real__ z); return mkc(e * cos(__imag__ z), e * sin(__imag__ z)); }
double _Complex clog(double _Complex z) { return mkc(log(cabs(z)), carg(z)); }
double _Complex csqrt(double _Complex z)
{
    double r = cabs(z), x = __real__ z, y = __imag__ z;
    if (r == 0) return mkc(0, y);
    double a = sqrt((r + fabs(x)) / 2);
    return x >= 0 ? mkc(a, y / (2 * a)) : mkc(fabs(y) / (2 * a), copysign(a, y));
}
double _Complex cpow(double _Complex z, double _Complex w)
{
    if (__real__ z == 0 && __imag__ z == 0) return mkc(0, 0);
    double _Complex l = clog(z);
    return cexp(__muldc3(__real__ l, __imag__ l, __real__ w, __imag__ w));
}
double _Complex csin(double _Complex z) { return mkc(sin(__real__ z) * cosh(__imag__ z), cos(__real__ z) * sinh(__imag__ z)); }
double _Complex ccos(double _Complex z) { return mkc(cos(__real__ z) * cosh(__imag__ z), -sin(__real__ z) * sinh(__imag__ z)); }
double _Complex conj(double _Complex z) { return mkc(__real__ z, -__imag__ z); }
double creal(double _Complex z) { return __real__ z; }
double cimag(double _Complex z) { return __imag__ z; }
static float _Complex tof(double _Complex z) { float _Complex r; __real__ r = (float)__real__ z; __imag__ r = (float)__imag__ z; return r; }
static double _Complex tod(float _Complex z) { return mkc(__real__ z, __imag__ z); }
float cabsf(float _Complex z) { return (float)cabs(tod(z)); }
float cargf(float _Complex z) { return (float)carg(tod(z)); }
float _Complex cexpf(float _Complex z) { return tof(cexp(tod(z))); }
float _Complex clogf(float _Complex z) { return tof(clog(tod(z))); }
float _Complex csqrtf(float _Complex z) { return tof(csqrt(tod(z))); }
float _Complex cpowf(float _Complex z, float _Complex w) { return tof(cpow(tod(z), tod(w))); }
float _Complex conjf(float _Complex z) { return tof(conj(tod(z))); }

// ---------------------------------------------------------------- time

time_t time(time_t *t) { time_t r = (time_t)(__jvm_millis() / 1000); if (t) *t = r; return r; }
clock_t clock(void) { return (clock_t)(__jvm_nanotime() / 1000); }
int clock_gettime(clockid_t c, struct timespec *ts)
{
    long long ns = c == CLOCK_REALTIME ? __jvm_millis() * 1000000 : __jvm_nanotime();
    ts->tv_sec = (time_t)(ns / 1000000000);
    ts->tv_nsec = (long)(ns % 1000000000);
    return 0;
}
int gettimeofday(struct timeval *tv, void *tz)
{
    (void)tz;
    long long ms = __jvm_millis();
    tv->tv_sec = (time_t)(ms / 1000);
    tv->tv_usec = (suseconds_t)(ms % 1000 * 1000);
    return 0;
}
static struct tm tmbuf;
struct tm *gmtime_r(time_t const *t, struct tm *tm)
{
    long long s = *t, days = s / 86400, rem = s % 86400;
    if (rem < 0) { rem += 86400; days--; }
    tm->tm_hour = (int)(rem / 3600);
    tm->tm_min = (int)(rem / 60 % 60);
    tm->tm_sec = (int)(rem % 60);
    tm->tm_wday = (int)((4 + days) % 7 + 7) % 7;
    long long z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;   // civil from days (H. Hinnant)
    long long doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int d = (int)(doy - (153 * mp + 2) / 5 + 1), mo = (int)(mp < 10 ? mp + 3 : mp - 9);
    y += mo <= 2;
    tm->tm_year = (int)(y - 1900);
    tm->tm_mon = mo - 1;
    tm->tm_mday = d;
    static int const cum[12] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    int leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    tm->tm_yday = cum[mo - 1] + d - 1 + (leap && mo > 2);
    tm->tm_isdst = 0;
    return tm;
}
struct tm *gmtime(time_t const *t) { return gmtime_r(t, &tmbuf); }
struct tm *localtime(time_t const *t) { return gmtime_r(t, &tmbuf); }
struct tm *localtime_r(time_t const *t, struct tm *tm) { return gmtime_r(t, tm); }
time_t mktime(struct tm *tm)
{
    long long y = tm->tm_year + 1900LL, m = tm->tm_mon + 1;
    y -= m <= 2;
    long long era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    long long doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + tm->tm_mday - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    long long days = era * 146097 + doe - 719468;
    return (time_t)(days * 86400 + tm->tm_hour * 3600 + tm->tm_min * 60 + tm->tm_sec);
}
double difftime(time_t a, time_t b) { return (double)a - (double)b; }
int nanosleep(struct timespec const *r, struct timespec *rem)
{
    long long until = __jvm_nanotime() + r->tv_sec * 1000000000LL + r->tv_nsec;
    while (__jvm_nanotime() < until) {}
    if (rem) rem->tv_sec = 0, rem->tv_nsec = 0;
    return 0;
}
unsigned sleep(unsigned s) { struct timespec t = {(time_t)s, 0}; nanosleep(&t, 0); return 0; }
int usleep(useconds_t u) { struct timespec t = {(time_t)(u / 1000000), (long)(u % 1000000) * 1000}; return nanosleep(&t, 0); }

// ---------------------------------------------------------------- stdio

// glibc's FILE: the read buffer [_IO_read_ptr, _IO_read_end), the write
// one [_IO_write_base, _IO_write_ptr) of [.., _IO_write_end) (so its
// getc and putc macros work), _fileno, _flags: 1 error, 2 eof, 4
// unbuffered, 8 line buffered. A file's (F_FILE) one buffer is for
// reading or, with F_WR, writing; the other side's pointers sit at its
// start, so glibc's getc and putc macros call __uflow and __overflow to
// switch. Open files are a list through _chain.
enum { F_ERR = 1, F_EOF = 2, F_NBF = 4, F_LBF = 8, F_FILE = 16, F_WR = 32, F_APP = 64, F_OWN = 128, F_OBJ = 256 };
static char ibuf[4096], obuf[4096];
static FILE files[3];
FILE *stdin = &files[0], *stdout = &files[1], *stderr = &files[2];
static FILE *openfiles;
static void finit(void)
{
    static int done;
    if (done) return;
    done = 1;
    for (int k = 0; k < 3; k++) files[k]._fileno = k;
    files[0]._IO_buf_base = ibuf;
    files[0]._IO_buf_end = ibuf + sizeof ibuf;
    files[0]._IO_read_ptr = files[0]._IO_read_end = ibuf;
    files[1]._IO_buf_base = files[1]._IO_write_base = files[1]._IO_write_ptr = obuf;
    files[1]._IO_buf_end = files[1]._IO_write_end = obuf + sizeof obuf;
    files[2]._flags = F_NBF;
}
static int fflush1(FILE *f)
{
    char *p = f->_IO_write_base;
    if ((f->_flags & F_APP) && p < f->_IO_write_ptr) __jvm_seek(f->_fileno, 0, SEEK_END);
    while (p < f->_IO_write_ptr) {
        int n = __jvm_write(f->_fileno, p, (int)(f->_IO_write_ptr - p));
        if (n <= 0) { f->_flags |= F_ERR; f->_IO_write_ptr = f->_IO_write_base; return EOF; }
        p += n;
    }
    f->_IO_write_ptr = f->_IO_write_base;
    return 0;
}
int fflush(FILE *f)
{
    finit();
    if (f) return f->_IO_write_base ? fflush1(f) : 0;
    int r = 0;
    for (FILE *g = openfiles; g; g = g->_chain) if (g->_flags & F_WR) r |= fflush1(g);
    return r | fflush1(stdout) | (stderr->_IO_write_base ? fflush1(stderr) : 0);
}
static void toread(FILE *f)   // a file: from writing to reading
{
    if (!(f->_flags & F_WR)) return;
    fflush1(f);
    f->_flags &= ~F_WR;
    f->_IO_write_base = f->_IO_write_ptr = f->_IO_write_end = f->_IO_buf_base;
}
static void towrite(FILE *f)   // and back: what was read ahead is given back
{
    if (f->_flags & F_WR) return;
    long long ahead = f->_IO_read_end - f->_IO_read_ptr;
    if (ahead) __jvm_seek(f->_fileno, -ahead, SEEK_CUR);
    f->_IO_read_ptr = f->_IO_read_end = f->_IO_buf_base;
    f->_IO_write_base = f->_IO_write_ptr = f->_IO_buf_base;
    f->_IO_write_end = f->_IO_buf_end;
    f->_flags |= F_WR;
}
int fflush_unlocked(FILE *f) { return fflush(f); }
static size_t fwrite1(void const *p, size_t n, FILE *f)
{
    finit();
    if (f->_flags & F_FILE) towrite(f);
    if (!f->_IO_write_base || (f->_flags & F_NBF)) {
        if (f->_IO_write_base) fflush1(f);
        char const *c = p;
        size_t left = n;
        while (left) {
            int k = __jvm_write(f->_fileno, c, (int)left);
            if (k <= 0) { f->_flags |= F_ERR; return n - left; }
            c += k;
            left -= (size_t)k;
        }
        return n;
    }
    if ((size_t)(f->_IO_write_end - f->_IO_write_ptr) < n) {
        if (fflush1(f)) return 0;
        if (n >= (size_t)(f->_IO_write_end - f->_IO_write_base)) {
            f->_flags |= F_NBF;
            size_t r = fwrite1(p, n, f);
            f->_flags &= ~F_NBF;
            return r;
        }
    }
    memcpy(f->_IO_write_ptr, p, n);
    f->_IO_write_ptr += n;
    if ((f->_flags & F_LBF) && memchr(p, '\n', n)) fflush1(f);
    return n;
}
size_t fwrite(void const *p, size_t k, size_t n, FILE *f) { return k && n ? fwrite1(p, k * n, f) / k : 0; }
size_t fwrite_unlocked(void const *p, size_t k, size_t n, FILE *f) { return fwrite(p, k, n, f); }
int __overflow(FILE *f, int c)
{
    unsigned char b = (unsigned char)c;
    if (c == EOF) return fflush(f);
    return fwrite1(&b, 1, f) == 1 ? b : EOF;
}
int fputc(int c, FILE *f)
{
    if (f->_IO_write_ptr < f->_IO_write_end && !(f->_flags & (F_NBF | F_LBF))) return (unsigned char)(*f->_IO_write_ptr++ = (char)c);
    return __overflow(f, c);
}
int putc(int c, FILE *f) { return fputc(c, f); }
int _IO_putc(int c, FILE *f) { return fputc(c, f); }
int putc_unlocked(int c, FILE *f) { return fputc(c, f); }
int fputc_unlocked(int c, FILE *f) { return fputc(c, f); }
int putchar(int c) { finit(); return fputc(c, stdout); }
int putchar_unlocked(int c) { return putchar(c); }
int fputs(char const *s, FILE *f) { size_t n = strlen(s); return fwrite1(s, n, f) == n ? 1 : EOF; }
int fputs_unlocked(char const *s, FILE *f) { return fputs(s, f); }
int puts(char const *s) { finit(); return fputs(s, stdout) == EOF || fputc('\n', stdout) == EOF ? EOF : 1; }
int __uflow(FILE *f)
{
    finit();
    if (f->_flags & F_FILE) toread(f);
    if (f->_IO_read_ptr < f->_IO_read_end) return (unsigned char)*f->_IO_read_ptr++;
    if (!f->_IO_buf_base || (f->_flags & F_EOF)) return EOF;
    if (f == stdin) fflush(stdout);
    int n = __jvm_read(f->_fileno, f->_IO_buf_base, (int)(f->_IO_buf_end - f->_IO_buf_base));
    if (n <= 0) { f->_flags |= F_EOF; return EOF; }
    f->_IO_read_ptr = f->_IO_buf_base;
    f->_IO_read_end = f->_IO_buf_base + n;
    return (unsigned char)*f->_IO_read_ptr++;
}
int __underflow(FILE *f)
{
    int c = __uflow(f);
    if (c != EOF) f->_IO_read_ptr--;
    return c;
}
int fgetc(FILE *f) { return __uflow(f); }
int getc(FILE *f) { return __uflow(f); }
int _IO_getc(FILE *f) { return __uflow(f); }
int getc_unlocked(FILE *f) { return __uflow(f); }
int fgetc_unlocked(FILE *f) { return __uflow(f); }
int getchar(void) { finit(); return __uflow(stdin); }
int getchar_unlocked(void) { return getchar(); }
int ungetc(int c, FILE *f)
{
    if (c == EOF || !f->_IO_buf_base) return EOF;
    if (f->_IO_read_ptr > f->_IO_buf_base) *--f->_IO_read_ptr = (char)c;
    else {
        size_t n = (size_t)(f->_IO_read_end - f->_IO_read_ptr);
        if (n >= (size_t)(f->_IO_buf_end - f->_IO_buf_base)) return EOF;
        memmove(f->_IO_buf_base + 1, f->_IO_read_ptr, n);
        f->_IO_read_ptr = f->_IO_buf_base;
        f->_IO_read_end = f->_IO_buf_base + n + 1;
        *f->_IO_read_ptr = (char)c;
    }
    f->_flags &= ~F_EOF;
    return (unsigned char)c;
}
char *fgets(char *s, int n, FILE *f)
{
    int i = 0;
    while (i < n - 1) {
        int c = __uflow(f);
        if (c == EOF) break;
        s[i++] = (char)c;
        if (c == '\n') break;
    }
    if (!i || n <= 0) return 0;
    s[i] = 0;
    return s;
}
char *fgets_unlocked(char *s, int n, FILE *f) { return fgets(s, n, f); }
size_t fread(void *p, size_t k, size_t n, FILE *f)
{
    size_t want = k * n, got = 0;
    char *c = p;
    while (got < want) {
        int x = __uflow(f);
        if (x == EOF) break;
        c[got++] = (char)x;
    }
    return k ? got / k : 0;
}
size_t fread_unlocked(void *p, size_t k, size_t n, FILE *f) { return fread(p, k, n, f); }
ssize_t getdelim(char **lp, size_t *np, int d, FILE *f)
{
    size_t i = 0;
    for (;;) {
        int c = __uflow(f);
        if (c == EOF && !i) return -1;
        if (i + 2 > *np || !*lp) {
            size_t nn = *np ? *np * 2 : 128;
            char *q = realloc(*lp, nn);
            if (!q) return -1;
            *lp = q;
            *np = nn;
        }
        if (c == EOF) break;
        (*lp)[i++] = (char)c;
        if (c == d) break;
    }
    (*lp)[i] = 0;
    return (ssize_t)i;
}
ssize_t getline(char **lp, size_t *np, FILE *f) { return getdelim(lp, np, '\n', f); }
int feof(FILE *f) { return (f->_flags & F_EOF) != 0; }
int ferror(FILE *f) { return (f->_flags & F_ERR) != 0; }
void clearerr(FILE *f) { f->_flags &= ~(F_EOF | F_ERR); }
int fileno(FILE *f) { return f->_fileno; }
int setvbuf(FILE *f, char *b, int mode, size_t n)
{
    (void)b; (void)n;
    finit();
    f->_flags = (f->_flags & ~(F_NBF | F_LBF)) | (mode == _IONBF ? F_NBF : mode == _IOLBF ? F_LBF : 0);
    return 0;
}
void setbuf(FILE *f, char *b) { setvbuf(f, b, b ? _IOFBF : _IONBF, BUFSIZ); }
void setlinebuf(FILE *f) { setvbuf(f, 0, _IOLBF, 0); }
// open's flags for __jvm_open, or -1
static int jflags(int fl)
{
    int acc = fl & O_ACCMODE;
    return (acc != O_RDONLY ? 1 : 0) | (fl & O_CREAT ? 2 : 0) | (fl & O_TRUNC ? 4 : 0) | ((fl & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL) ? 8 : 0);
}
static int jopen(char const *p, int f)
{
    int fd = __jvm_open(p, (int)strlen(p), f);
    if (fd < 0) errno = fd == -2 ? EEXIST : (f & 2) ? EACCES : ENOENT;
    return fd < 0 ? -1 : fd;
}
static void fileinit(FILE *f, int fd, char *b, int fl)
{
    memset(f, 0, sizeof *f);
    f->_fileno = fd;
    f->_flags = F_FILE | fl;
    f->_IO_buf_base = b;
    f->_IO_buf_end = b + BUFSIZ;
    f->_IO_read_ptr = f->_IO_read_end = b;
    f->_IO_write_base = f->_IO_write_ptr = f->_IO_write_end = b;
    f->_chain = openfiles;
    openfiles = f;
}
static FILE *fdopen1(int fd, int app)
{
    FILE *f = malloc(sizeof *f);
    char *b = malloc(BUFSIZ);
    if (!f || !b) { free(f); free(b); errno = ENOMEM; return 0; }
    fileinit(f, fd, b, F_OWN | F_OBJ | (app ? F_APP : 0));
    return f;
}
static int fmode(char const *m, int *app)   // __jvm_open's flags for fopen's mode, or -1
{
    int f = *m == 'r' ? 0 : *m == 'w' ? 1 | 2 | 4 : *m == 'a' ? 1 | 2 : -1;
    *app = *m == 'a';
    if (f < 0) { errno = EINVAL; return -1; }
    for (char const *c = m + 1; *c; c++) f |= *c == '+' ? 1 : *c == 'x' ? 8 : 0;
    return f;
}
FILE *fopen(char const *p, char const *m)
{
    int app, f = fmode(m, &app);
    if (f < 0) return 0;
    int fd = jopen(p, f);
    if (fd < 0) return 0;
    FILE *r = fdopen1(fd, app);
    if (!r) __jvm_close(fd);
    return r;
}
FILE *fopen64(char const *p, char const *m) { return fopen(p, m); }
FILE *fdopen(int fd, char const *m)
{
    finit();
    if (fd >= 0 && fd < 3) return &files[fd];
    return fd < 0 ? 0 : fdopen1(fd, *m == 'a');
}
// flushes and closes f's file, takes it off the list, frees its buffer: not f
static int fclose1(FILE *f)
{
    finit();
    if (!(f->_flags & F_FILE)) return fflush(f);
    int r = (f->_flags & F_WR) ? fflush1(f) : 0;
    if (__jvm_close(f->_fileno)) r = EOF;
    for (FILE **g = &openfiles; *g; g = &(*g)->_chain) if (*g == f) { *g = f->_chain; break; }
    if (f->_flags & F_OWN) free(f->_IO_buf_base);
    return r;
}
int fclose(FILE *f)
{
    int r = fclose1(f);
    if (f->_flags & F_OBJ) free(f);
    return r;
}
FILE *freopen(char const *p, char const *m, FILE *f)
{
    finit();
    if (!p) { errno = EINVAL; return 0; }   // (a new mode for the same file)
    FILE *g = fopen(p, m);
    if (!g) return 0;
    int obj = f->_flags & F_OBJ;
    fclose1(f);
    for (FILE **h = &openfiles; *h; h = &(*h)->_chain) if (*h == g) { *h = g->_chain; break; }
    *f = *g;
    f->_flags = (g->_flags & ~F_OBJ) | obj;
    f->_chain = openfiles;
    openfiles = f;
    free(g);
    return f;
}
FILE *freopen64(char const *p, char const *m, FILE *f) { return freopen(p, m, f); }
FILE *tmpfile(void) { errno = ENOENT; return 0; }
static int fseek1(FILE *f, long long o, int w)
{
    finit();
    if (!(f->_flags & F_FILE)) { errno = ESPIPE; return -1; }
    if (f->_flags & F_WR) { if (fflush1(f)) return -1; }
    else if (w == SEEK_CUR) o -= f->_IO_read_end - f->_IO_read_ptr;
    f->_IO_read_ptr = f->_IO_read_end = f->_IO_buf_base;
    if (__jvm_seek(f->_fileno, o, w) < 0) { errno = EINVAL; return -1; }
    f->_flags &= ~F_EOF;
    return 0;
}
static long long ftell1(FILE *f)
{
    finit();
    if (!(f->_flags & F_FILE)) { errno = ESPIPE; return -1; }
    if ((f->_flags & F_WR) && fflush1(f)) return -1;
    long long p = __jvm_seek(f->_fileno, 0, SEEK_CUR);
    if (p < 0) { errno = EINVAL; return -1; }
    return (f->_flags & F_WR) ? p : p - (f->_IO_read_end - f->_IO_read_ptr);
}
int fseek(FILE *f, long o, int w) { return fseek1(f, o, w); }
int fseeko(FILE *f, off_t o, int w) { return fseek1(f, o, w); }
int fseeko64(FILE *f, off64_t o, int w) { return fseek1(f, o, w); }
long ftell(FILE *f)
{
    long long p = ftell1(f);
    if (p > LONG_MAX) { errno = EOVERFLOW; return -1; }
    return (long)p;
}
off_t ftello(FILE *f) { return ftell(f); }
off64_t ftello64(FILE *f) { return ftell1(f); }
void rewind(FILE *f) { fseek1(f, 0, SEEK_SET); clearerr(f); }
int fgetpos(FILE *f, fpos_t *p) { long long x = ftell1(f); if (x < 0) return -1; p->__pos = (__off_t)x; return 0; }
int fsetpos(FILE *f, fpos_t const *p) { return fseek1(f, p->__pos, SEEK_SET); }
int fgetpos64(FILE *f, fpos64_t *p) { long long x = ftell1(f); if (x < 0) return -1; p->__pos = x; return 0; }
int fsetpos64(FILE *f, fpos64_t const *p) { return fseek1(f, p->__pos, SEEK_SET); }
int remove(char const *p)
{
    if (__jvm_remove(p, (int)strlen(p))) { errno = ENOENT; return -1; }
    return 0;
}
int unlink(char const *p) { return remove(p); }
int rmdir(char const *p) { return remove(p); }
int rename(char const *a, char const *b)
{
    if (__jvm_rename(a, (int)strlen(a), b, (int)strlen(b))) { errno = ENOENT; return -1; }
    return 0;
}
void perror(char const *s)
{
    if (s && *s) fprintf(stderr, "%s: %s\n", s, strerror(errno));
    else fprintf(stderr, "%s\n", strerror(errno));
}
static unsigned char fdapp[256];   // opened with O_APPEND
int open(char const *p, int fl, ...)
{
    int fd = jopen(p, jflags(fl));
    if (fd >= 0 && fd < 256) fdapp[fd] = (fl & O_APPEND) != 0;
    return fd;
}
int open64(char const *p, int fl, ...) { return open(p, fl); }
int creat(char const *p, mode_t m) { (void)m; return open(p, O_WRONLY | O_CREAT | O_TRUNC); }
int access(char const *p, int m)
{
    int fd = jopen(p, (m & W_OK) ? 1 : 0);
    if (fd < 0) return -1;
    __jvm_close(fd);
    return 0;
}
ssize_t write(int fd, void const *p, size_t n)
{
    if (fd >= 3 && fd < 256 && fdapp[fd]) __jvm_seek(fd, 0, SEEK_END);
    int r = __jvm_write(fd, p, (int)n);
    if (r < 0) errno = EBADF;
    return r;
}
ssize_t read(int fd, void *p, size_t n)
{
    int r = __jvm_read(fd, p, (int)n);
    if (r < 0) errno = EBADF;
    return r;
}
static long long lseek1(int fd, long long o, int w)
{
    long long r = __jvm_seek(fd, o, w);
    if (r < 0) errno = fd < 3 ? ESPIPE : EINVAL;
    return r;
}
off_t lseek(int fd, off_t o, int w)
{
    long long r = lseek1(fd, o, w);
    if (r > LONG_MAX) { errno = EOVERFLOW; return -1; }
    return (off_t)r;
}
off64_t lseek64(int fd, off64_t o, int w) { return lseek1(fd, o, w); }
int close(int fd)
{
    if (fd >= 3 && fd < 256) fdapp[fd] = 0;
    if (__jvm_close(fd)) { errno = EBADF; return -1; }
    return 0;
}
int isatty(int fd) { (void)fd; return 0; }
pid_t getpid(void) { return 1; }

// ---- printf

typedef struct { FILE *f; char *s; size_t n, len; } sink;   // a stream, or a buffer of n (len counts all)
static void out(sink *k, char const *p, size_t n)
{
    if (k->f) fwrite1(p, n, k->f);
    else if (k->len < k->n) {
        size_t m = k->n - k->len < n ? k->n - k->len : n;
        memcpy(k->s + k->len, p, m);
    }
    k->len += n;
}
enum { LEFT = 1, PLUS = 2, SPACE = 4, ALT = 8, ZERO = 16 };
static void pad(sink *k, char c, int w, int l, int fl)
{
    char b[64];
    if ((fl & (LEFT | ZERO)) || l >= w) return;
    l = w - l;
    memset(b, c, sizeof b);
    for (; l >= (int)sizeof b; l -= (int)sizeof b) out(k, b, sizeof b);
    out(k, b, (size_t)l);
}
static char *fmtu(unsigned long long x, char *s) { do *--s = (char)('0' + x % 10); while (x /= 10); return s; }

// %e %f %g %a of a double: musl's fmt_fp (MIT licence, Rich Felker and
// contributors), for double: decimal in base 10^9 limbs, exact, then
// rounded as the current rounding mode would round
static int fmtfp(sink *f, double y, int w, int p, int fl, int t)
{
    uint32_t big[(DBL_MANT_DIG + 28) / 29 + 1 + (DBL_MAX_EXP + DBL_MANT_DIG + 28 + 8) / 9];
    uint32_t *a, *d, *r, *z;
    int e2 = 0, e, i, j, l;
    char buf[9 + DBL_MANT_DIG / 4], *s;
    char const *prefix = "-0X+0X 0X-0x+0x 0x";
    int pl;
    char ebuf0[3 * sizeof(int)], *ebuf = &ebuf0[3 * sizeof(int)], *estr = 0;
    pl = 1;
    if (signbit(y)) y = -y;
    else if (fl & PLUS) prefix += 3;
    else if (fl & SPACE) prefix += 6;
    else prefix++, pl = 0;
    if (!isfinite(y)) {
        char const *ss = (t & 32) ? "inf" : "INF";
        if (y != y) ss = (t & 32) ? "nan" : "NAN";
        pad(f, ' ', w, 3 + pl, fl & ~ZERO);
        out(f, prefix, (size_t)pl);
        out(f, ss, 3);
        pad(f, ' ', w, 3 + pl, fl ^ LEFT);
        return w > 3 + pl ? w : 3 + pl;
    }
    y = frexp(y, &e2) * 2;
    if (y) e2--;
    if ((t | 32) == 'a') {
        double round = 8.0;
        int re;
        if (t & 32) prefix += 9;
        pl += 2;
        if (p < 0 || p >= DBL_MANT_DIG / 4 - 1) re = 0;
        else re = DBL_MANT_DIG / 4 - 1 - p;
        if (re) {
            round *= 1 << (DBL_MANT_DIG % 4);
            while (re--) round *= 16;
            if (*prefix == '-') { y = -y; y -= round; y += round; y = -y; }
            else { y += round; y -= round; }
        }
        estr = fmtu((unsigned)(e2 < 0 ? -e2 : e2), ebuf);
        if (estr == ebuf) *--estr = '0';
        *--estr = (char)(e2 < 0 ? '-' : '+');
        *--estr = (char)(t + ('p' - 'a'));
        s = buf;
        do {
            int x = (int)y;
            *s++ = (char)("0123456789ABCDEF"[x] | (t & 32));
            y = 16 * (y - x);
            if (s - buf == 1 && (y || p > 0 || (fl & ALT))) *s++ = '.';
        } while (y);
        if (p > INT_MAX - 2 - (ebuf - estr) - pl) return -1;
        if (p && s - buf - 2 < p) l = (int)((p + 2) + (ebuf - estr));
        else l = (int)((s - buf) + (ebuf - estr));
        pad(f, ' ', w, pl + l, fl);
        out(f, prefix, (size_t)pl);
        pad(f, '0', w, pl + l, fl ^ ZERO);
        out(f, buf, (size_t)(s - buf));
        pad(f, '0', l - (int)(ebuf - estr) - (int)(s - buf), 0, 0);
        out(f, estr, (size_t)(ebuf - estr));
        pad(f, ' ', w, pl + l, fl ^ LEFT);
        return w > pl + l ? w : pl + l;
    }
    if (p < 0) p = 6;
    if (y) y *= 0x1p28, e2 -= 28;
    if (e2 < 0) a = r = z = big;
    else a = r = z = big + sizeof(big) / sizeof(*big) - DBL_MANT_DIG - 1;
    do {
        *z = (uint32_t)y;
        y = 1000000000 * (y - *z);
        z++;
    } while (y);
    while (e2 > 0) {
        uint32_t carry = 0;
        int sh = e2 < 29 ? e2 : 29;
        for (d = z - 1; d >= a; d--) {
            uint64_t x = ((uint64_t)*d << sh) + carry;
            *d = (uint32_t)(x % 1000000000);
            carry = (uint32_t)(x / 1000000000);
        }
        if (carry) *--a = carry;
        while (z > a && !z[-1]) z--;
        e2 -= sh;
    }
    while (e2 < 0) {
        uint32_t carry = 0, *b;
        int sh = -e2 < 9 ? -e2 : 9, need = 1 + (p + DBL_MANT_DIG / 3 + 8) / 9;
        for (d = a; d < z; d++) {
            uint32_t rm = *d & ((1u << sh) - 1);
            *d = (*d >> sh) + carry;
            carry = (1000000000u >> sh) * rm;
        }
        if (!*a) a++;
        if (carry) *z++ = carry;
        b = (t | 32) == 'f' ? r : a;
        if (z - b > need) z = b + need;
        e2 += sh;
    }
    if (a < z) for (i = 10, e = (int)(9 * (r - a)); *a >= (uint32_t)i; i *= 10, e++);
    else e = 0;
    j = p - ((t | 32) != 'f') * e - ((t | 32) == 'g' && p);
    if (j < 9 * (z - r - 1)) {
        uint32_t x;
        d = r + 1 + ((j + 9 * DBL_MAX_EXP) / 9 - DBL_MAX_EXP);
        j += 9 * DBL_MAX_EXP;
        j %= 9;
        for (i = 10, j++; j < 9; i *= 10, j++);
        x = *d % (uint32_t)i;
        if (x || d + 1 != z) {
            double round = 2 / DBL_EPSILON;
            double small;
            if ((*d / (uint32_t)i & 1) || (i == 1000000000 && d > a && (d[-1] & 1))) round += 2;
            if (x < (uint32_t)i / 2) small = 0x0.8p0;
            else if (x == (uint32_t)i / 2 && d + 1 == z) small = 0x1.0p0;
            else small = 0x1.8p0;
            if (pl && *prefix == '-') round *= -1, small *= -1;
            *d -= x;
            if (round + small != round) {
                *d = *d + (uint32_t)i;
                while (*d > 999999999) {
                    *d-- = 0;
                    if (d < a) *--a = 0;
                    (*d)++;
                }
                for (i = 10, e = (int)(9 * (r - a)); *a >= (uint32_t)i; i *= 10, e++);
            }
        }
        if (z > d + 1) z = d + 1;
    }
    for (; z > a && !z[-1]; z--);
    if ((t | 32) == 'g') {
        if (!p) p++;
        if (p > e && e >= -4) { t--; p -= e + 1; }
        else { t -= 2; p--; }
        if (!(fl & ALT)) {
            if (z > a && z[-1]) for (i = 10, j = 0; z[-1] % (uint32_t)i == 0; i *= 10, j++);
            else j = 9;
            if ((t | 32) == 'f') { long q = 9 * (z - r - 1) - j; if (q < 0) q = 0; if (p > q) p = (int)q; }
            else { long q = 9 * (z - r - 1) + e - j; if (q < 0) q = 0; if (p > q) p = (int)q; }
        }
    }
    if (p > INT_MAX - 1 - (p || (fl & ALT))) return -1;
    l = 1 + p + (p || (fl & ALT));
    if ((t | 32) == 'f') {
        if (e > INT_MAX - l) return -1;
        if (e > 0) l += e;
    } else {
        estr = fmtu((unsigned)(e < 0 ? -e : e), ebuf);
        while (ebuf - estr < 2) *--estr = '0';
        *--estr = (char)(e < 0 ? '-' : '+');
        *--estr = (char)t;
        if (ebuf - estr > INT_MAX - l) return -1;
        l += (int)(ebuf - estr);
    }
    if (l > INT_MAX - pl) return -1;
    pad(f, ' ', w, pl + l, fl);
    out(f, prefix, (size_t)pl);
    pad(f, '0', w, pl + l, fl ^ ZERO);
    if ((t | 32) == 'f') {
        if (a > r) a = r;
        for (d = a; d <= r; d++) {
            char *ss = fmtu(*d, buf + 9);
            if (d != a) while (ss > buf) *--ss = '0';
            else if (ss == buf + 9) *--ss = '0';
            out(f, ss, (size_t)(buf + 9 - ss));
        }
        if (p || (fl & ALT)) out(f, ".", 1);
        for (; d < z && p > 0; d++, p -= 9) {
            char *ss = fmtu(*d, buf + 9);
            while (ss > buf) *--ss = '0';
            out(f, ss, (size_t)(p < 9 ? p : 9));
        }
        pad(f, '0', p + 9, 9, 0);
    } else {
        if (z <= a) z = a + 1;
        for (d = a; d < z && p >= 0; d++) {
            char *ss = fmtu(*d, buf + 9);
            if (ss == buf + 9) *--ss = '0';
            if (d != a) while (ss > buf) *--ss = '0';
            else {
                out(f, ss++, 1);
                if (p > 0 || (fl & ALT)) out(f, ".", 1);
            }
            out(f, ss, (size_t)(buf + 9 - ss < p ? buf + 9 - ss : p));
            p -= (int)(buf + 9 - ss);
        }
        pad(f, '0', p + 18, 18, 0);
        out(f, estr, (size_t)(ebuf - estr));
    }
    pad(f, ' ', w, pl + l, fl ^ LEFT);
    return w > pl + l ? w : pl + l;
}

static int vfmt(sink *k, char const *fmt, va_list ap)
{
    for (char const *p = fmt; *p; p++) {
        if (*p != '%') {
            char const *q = p;
            while (q[1] && q[1] != '%') q++;
            out(k, p, (size_t)(q - p + 1));
            p = q;
            continue;
        }
        p++;
        if (*p == '%') { out(k, "%", 1); continue; }
        int fl = 0, w = 0, prec = -1;
        for (;; p++) {
            if (*p == '-') fl |= LEFT;
            else if (*p == '+') fl |= PLUS;
            else if (*p == ' ') fl |= SPACE;
            else if (*p == '#') fl |= ALT;
            else if (*p == '0') fl |= ZERO;
            else if (*p == '\'') {}
            else break;
        }
        if (*p == '*') { w = va_arg(ap, int); if (w < 0) { fl |= LEFT; w = -w; } p++; }
        else while (*p >= '0' && *p <= '9') w = w * 10 + *p++ - '0';
        if (*p == '.') {
            p++;
            prec = 0;
            if (*p == '*') { prec = va_arg(ap, int); p++; }
            else while (*p >= '0' && *p <= '9') prec = prec * 10 + *p++ - '0';
        }
        int len = 0;   // 1 h, 2 hh, 3 l, 4 ll, 5 j/z/t (32 bits), 6 L
        for (;; p++) {
            if (*p == 'h') len = len == 1 ? 2 : 1;
            else if (*p == 'l') len = len == 3 ? 4 : 3;
            else if (*p == 'q') len = 4;
            else if (*p == 'j') len = 4;
            else if (*p == 'z' || *p == 't') len = 5;
            else if (*p == 'L') len = 6;
            else break;
        }
        char tmp[80], *e = tmp + sizeof tmp, *s = e;
        char const *pre = "";
        int c = *p;
        switch (c) {
        case 'd': case 'i': case 'u': case 'x': case 'X': case 'o': case 'b': case 'p': {
            unsigned long long v;
            int neg = 0;
            if (c == 'p') { v = (uintptr_t)va_arg(ap, void *); if (!v) { s = "(nil)"; e = s + 5; prec = -1; fl &= ~ZERO; goto str; } fl |= ALT; }
            else if (len == 4) v = va_arg(ap, unsigned long long);
            else v = va_arg(ap, unsigned);
            if (c == 'd' || c == 'i') {
                long long x = len == 4 ? (long long)v : len == 2 ? (signed char)v : len == 1 ? (short)v : (int)v;
                neg = x < 0;
                v = neg ? 0 - (unsigned long long)x : (unsigned long long)x;
                pre = neg ? "-" : fl & PLUS ? "+" : fl & SPACE ? " " : "";
            } else if (len == 2) v = (unsigned char)v;
            else if (len == 1) v = (unsigned short)v;
            if (c == 'x' || c == 'X' || c == 'p') {
                char const *dg = c == 'X' ? "0123456789ABCDEF" : "0123456789abcdef";
                for (unsigned long long x = v; x; x >>= 4) *--s = dg[x & 15];
                if ((fl & ALT) && v) pre = c == 'X' ? "0X" : "0x";
            } else if (c == 'o') {
                for (unsigned long long x = v; x; x >>= 3) *--s = (char)('0' + (x & 7));
                if ((fl & ALT) && (prec <= (int)(e - s))) prec = (int)(e - s) + 1;
            } else if (c == 'b') {
                for (unsigned long long x = v; x; x >>= 1) *--s = (char)('0' + (x & 1));
            } else {
                s = v ? fmtu(v, e) : e;
            }
            if (prec >= 0) fl &= ~ZERO;
            if (!v && prec < 0) *--s = '0';
            int n = (int)(e - s), zeros = prec > n ? prec - n : 0, pl = (int)strlen(pre), tot = pl + zeros + n;
            pad(k, ' ', w, tot, fl);
            out(k, pre, (size_t)pl);
            pad(k, '0', w, tot, fl ^ ZERO);
            for (int z = 0; z < zeros; z++) out(k, "0", 1);
            out(k, s, (size_t)n);
            pad(k, ' ', w, tot, fl ^ LEFT);
            continue;
        }
        case 'c':
            tmp[0] = (char)va_arg(ap, int);
            s = tmp;
            e = tmp + 1;
            prec = -1;
            goto str;
        case 's':
            s = va_arg(ap, char *);
            if (!s) s = "(null)";
            e = s + (prec >= 0 ? strnlen(s, (size_t)prec) : strlen(s));
        str: {
            int n = (int)(e - s);
            fl &= ~ZERO;
            pad(k, ' ', w, n, fl);
            out(k, s, (size_t)n);
            pad(k, ' ', w, n, fl ^ LEFT);
            continue;
        }
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A':
            fmtfp(k, va_arg(ap, double), w, prec, fl, c);
            continue;
        case 'n':
            *va_arg(ap, int *) = (int)k->len;
            continue;
        case 'm': {
            char const *m = strerror(errno);
            out(k, m, strlen(m));
            continue;
        }
        default:
            out(k, p - 1, 2);
            if (!*p) return (int)k->len;
            continue;
        }
    }
    return (int)k->len;
}
int vfprintf(FILE *f, char const *fmt, va_list ap)
{
    finit();
    sink k = {f, 0, 0, 0};
    return vfmt(&k, fmt, ap);
}
int vprintf(char const *fmt, va_list ap) { finit(); return vfprintf(stdout, fmt, ap); }
int vsnprintf(char *s, size_t n, char const *fmt, va_list ap)
{
    sink k = {0, s, n ? n - 1 : 0, 0};
    int r = vfmt(&k, fmt, ap);
    if (n) s[k.len < n - 1 ? k.len : n - 1] = 0;
    return r;
}
int vsprintf(char *s, char const *fmt, va_list ap) { return vsnprintf(s, 0x7fffffff, fmt, ap); }
int vasprintf(char **r, char const *fmt, va_list ap)
{
    va_list aq;
    va_copy(aq, ap);
    int n = vsnprintf(0, 0, fmt, aq);
    va_end(aq);
    *r = malloc((size_t)n + 1);
    if (!*r) return -1;
    return vsnprintf(*r, (size_t)n + 1, fmt, ap);
}
int vdprintf(int fd, char const *fmt, va_list ap)
{
    char *s;
    int n = vasprintf(&s, fmt, ap);
    if (n > 0) __jvm_write(fd, s, n);
    free(s);
    return n;
}
#define VA(call) { va_list ap; va_start(ap, fmt); int r = call; va_end(ap); return r; }
int printf(char const *fmt, ...) VA(vprintf(fmt, ap))
int fprintf(FILE *f, char const *fmt, ...) VA(vfprintf(f, fmt, ap))
int sprintf(char *s, char const *fmt, ...) VA(vsprintf(s, fmt, ap))
int snprintf(char *s, size_t n, char const *fmt, ...) VA(vsnprintf(s, n, fmt, ap))
int asprintf(char **s, char const *fmt, ...) VA(vasprintf(s, fmt, ap))
int dprintf(int fd, char const *fmt, ...) VA(vdprintf(fd, fmt, ap))

// ---- scanf: integers, floats, strings, characters, sets, %n

typedef struct { FILE *f; char const *s; int got; } src;
static int sget(src *x) { int c = x->f ? __uflow(x->f) : *x->s ? (unsigned char)*x->s++ : EOF; if (c != EOF) x->got++; return c; }
static void sunget(src *x, int c) { if (c == EOF) return; x->got--; if (x->f) ungetc(c, x->f); else x->s--; }
static int vscan(src *x, char const *fmt, va_list ap)
{
    int n = 0, c;
    for (char const *p = fmt; *p; p++) {
        if (isspace((unsigned char)*p)) {
            while (isspace(c = sget(x))) {}
            sunget(x, c);
            continue;
        }
        if (*p != '%' || p[1] == '%') {
            if (*p == '%') p++;
            c = sget(x);
            if (c != (unsigned char)*p) { sunget(x, c); return n ? n : c == EOF ? EOF : 0; }
            continue;
        }
        p++;
        int skip = *p == '*', w = 0, len = 0;
        if (skip) p++;
        while (isdigit((unsigned char)*p)) w = w * 10 + *p++ - '0';
        for (;; p++) {
            if (*p == 'h') len = len == 1 ? 2 : 1;
            else if (*p == 'l') len = len == 3 ? 4 : 3;
            else if (*p == 'L' || *p == 'q' || *p == 'j') len = 4;
            else if (*p == 'z' || *p == 't') len = 5;
            else break;
        }
        int conv = *p;
        if (conv == 'n') { if (!skip) *va_arg(ap, int *) = x->got; continue; }
        if (conv != 'c' && conv != '[') {
            while (isspace(c = sget(x))) {}
            sunget(x, c);
        }
        if (!w) w = conv == 'c' ? 1 : INT_MAX;
        char buf[512];
        int k = 0;
        if (conv == 'c' || conv == 's' || conv == '[') {
            char set[256] = {0};
            int inv = 0;
            if (conv == '[') {
                p++;
                if (*p == '^') { inv = 1; p++; }
                if (*p == ']') { set[']'] = 1; p++; }
                for (; *p && *p != ']'; p++) {
                    if (p[1] == '-' && p[2] && p[2] != ']') { for (int ch = (unsigned char)*p; ch <= (unsigned char)p[2]; ch++) set[ch] = 1; p += 2; }
                    else set[(unsigned char)*p] = 1;
                }
            }
            char *d = skip ? 0 : va_arg(ap, char *);
            for (; k < w; k++) {
                c = sget(x);
                if (c == EOF) break;
                if ((conv == 's' && isspace(c)) || (conv == '[' && set[c] == inv)) { sunget(x, c); break; }
                if (d) d[k] = (char)c;
            }
            if (!k) return n ? n : c == EOF ? EOF : 0;
            if (d && conv != 'c') d[k] = 0;
            if (d) n++;
            continue;
        }
        int fp = conv == 'f' || conv == 'e' || conv == 'g' || conv == 'a' || conv == 'E' || conv == 'G' || conv == 'F';
        while (k < w && k < 510) {   // the longest prefix that may still be a number
            c = sget(x);
            buf[k] = (char)c;
            buf[k + 1] = 0;
            int ok = c != EOF;
            if (ok && fp) ok = isxdigit(c) || c == '.' || c == '-' || c == '+' || (c | 32) == 'x' || (c | 32) == 'p' || (c | 32) == 'n' || (c | 32) == 'i' || (c | 32) == 'f' || (c | 32) == 't' || (c | 32) == 'y';
            if (ok && !fp) ok = isxdigit(c) || ((c == '-' || c == '+') && !k) || ((c | 32) == 'x' && k <= 2);
            if (!ok) { sunget(x, c); break; }
            k++;
        }
        buf[k] = 0;
        char *end;
        if (fp) {
            double v = strtod(buf, &end);
            if (end == buf) return n ? n : c == EOF && !k ? EOF : 0;
            for (char *q = buf + k; q > end; q--) sunget(x, (unsigned char)q[-1]);
            if (!skip) { if (len == 3 || len == 4) *va_arg(ap, double *) = v; else *va_arg(ap, float *) = (float)v; n++; }
            continue;
        }
        int base = conv == 'd' || conv == 'u' ? 10 : conv == 'x' || conv == 'X' || conv == 'p' ? 16 : conv == 'o' ? 8 : 0;
        unsigned long long v = conv == 'd' || conv == 'i' ? (unsigned long long)strtoll(buf, &end, base) : strtoull(buf, &end, base);
        if (end == buf) return n ? n : c == EOF && !k ? EOF : 0;
        for (char *q = buf + k; q > end; q--) sunget(x, (unsigned char)q[-1]);
        if (skip) continue;
        if (conv == 'p') *va_arg(ap, void **) = (void *)(uintptr_t)v;
        else if (len == 4) *va_arg(ap, long long *) = (long long)v;
        else if (len == 2) *va_arg(ap, char *) = (char)v;
        else if (len == 1) *va_arg(ap, short *) = (short)v;
        else *va_arg(ap, int *) = (int)v;
        n++;
    }
    return n;
}
int vsscanf(char const *s, char const *fmt, va_list ap) { src x = {0, s, 0}; return vscan(&x, fmt, ap); }
int vfscanf(FILE *f, char const *fmt, va_list ap) { finit(); src x = {f, 0, 0}; return vscan(&x, fmt, ap); }
int vscanf(char const *fmt, va_list ap) { finit(); return vfscanf(stdin, fmt, ap); }
int sscanf(char const *s, char const *fmt, ...) VA(vsscanf(s, fmt, ap))
int fscanf(FILE *f, char const *fmt, ...) VA(vfscanf(f, fmt, ap))
int scanf(char const *fmt, ...) VA(vscanf(fmt, ap))
int __isoc99_sscanf(char const *s, char const *fmt, ...) VA(vsscanf(s, fmt, ap))
int __isoc99_fscanf(FILE *f, char const *fmt, ...) VA(vfscanf(f, fmt, ap))
int __isoc99_scanf(char const *fmt, ...) VA(vscanf(fmt, ap))
int __isoc99_vsscanf(char const *s, char const *fmt, va_list ap) { return vsscanf(s, fmt, ap); }
int __isoc99_vfscanf(FILE *f, char const *fmt, va_list ap) { return vfscanf(f, fmt, ap); }
int sscanf_(char const *, char const *, ...) __asm__("sscanf") __attribute__((alias("__isoc23_sscanf")));
int fscanf_(FILE *, char const *, ...) __asm__("fscanf") __attribute__((alias("__isoc23_fscanf")));
int scanf_(char const *, ...) __asm__("scanf") __attribute__((alias("__isoc23_scanf")));
