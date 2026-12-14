// a64so: AArch64 shared libraries (tests/a64.sh). Built freestanding with
// tests/a64rt.c into a static program that loads a library made by
// `avcc -target aarch64 -shared` as a dynamic loader does (bionic's,
// glibc's): maps its PT_LOAD segments, binds its relocations
// (R_AARCH64_RELATIVE, GLOB_DAT, JUMP_SLOT, ABS64; anything else is a
// failure), its imports from the table below, runs DT_INIT_ARRAY, finds
// lib_main by DT_HASH and calls it.
//   a64so lib.so     prints what lib_main prints, then its result
// The library half (A64SO_LIB): a64.sh compiles this file again with it.
typedef unsigned long u64;
typedef unsigned int u32;
int printf(char const *, ...);

#ifdef A64SO_LIB
extern int host_val;                  // data import: through the GOT
int host_add(int, int);               // function import: through a PLT stub
int counter = 5;                      // exported data
static int sq(int x) { return x * x; }
static int (*table[])(int) = {sq};    // local addresses in data: RELATIVE
static char const *names[] = {"one", "two"};
int *pv = &host_val;                  // an import's address in data: ABS64
int (*pf)(int, int) = host_add;
static int inited;
__attribute__((constructor)) static void init(void) { inited = 42; }
int twice(int x) { return 2 * x; }    // exported, called inside: preemptible
int lib_main(int k)
{
    printf("%s %s %d\n", names[0], names[1], table[0](7));
    printf("%d %d %d %d\n", host_add(2, 3), *pv, pf(10, 20), twice(k));
    counter += host_val;
    printf("%d %d\n", counter, inited);
    return counter + k;
}
#else
static long sys6(long n, long a, long b, long c, long d, long e, long f)
{
    register long x8 __asm__("x8") = n;
    register long x0 __asm__("x0") = a;
    register long x1 __asm__("x1") = b;
    register long x2 __asm__("x2") = c;
    register long x3 __asm__("x3") = d;
    register long x4 __asm__("x4") = e;
    register long x5 __asm__("x5") = f;
    __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
    return x0;
}
void exit(int);
static int fail(char const *what) { printf("a64so: %s\n", what); exit(1); return 1; }
static int streq(char const *a, char const *b) { while (*a && *a == *b) a++, b++; return *a == *b; }

int host_val = 7;
int host_add(int a, int b) { return a + b; }
static struct { char const *name; void *addr; } const host[] = {
    {"host_val", &host_val}, {"host_add", (void *)host_add}, {"printf", (void *)printf},
};

typedef struct { u32 name; unsigned char info, other; unsigned short shndx; u64 value, size; } Sym;

int main(int argc, char **argv)
{
    if (argc < 2) return fail("usage: a64so lib.so");
    long fd = sys6(56, -100, (long)argv[1], 0, 0, 0, 0);   // openat
    if (fd < 0) return fail("cannot open the library");
    unsigned char *f = (unsigned char *)sys6(222, 0, 1 << 24, 3, 0x22, -1, 0);   // mmap rw, anonymous
    long n = 0, k;
    while ((k = sys6(63, fd, (long)f + n, (1 << 24) - n, 0, 0, 0)) > 0) n += k;   // read
    if (n < 64 || f[0] != 0x7f || f[1] != 'E' || f[16] != 3 || f[18] != 183) return fail("not an aarch64 ELF shared object");
    u64 phoff = *(u64 *)(f + 32);
    int phnum = *(unsigned short *)(f + 56);
    u64 top = 0, dyn = 0;
    for (int i = 0; i < phnum; i++) {
        unsigned char *ph = f + phoff + 56 * (u64)i;
        u32 type = *(u32 *)ph;
        u64 va = *(u64 *)(ph + 16), mem = *(u64 *)(ph + 40), al = *(u64 *)(ph + 48);
        if (type == 1 && al < 0x4000) return fail("a segment aligned to less than 16 KiB");
        if (type == 1 && (*(u32 *)(ph + 4) & 3) == 3) return fail("a writable and executable segment");
        if (type == 1 && va + mem > top) top = va + mem;
        if (type == 2) dyn = va;
    }
    if (!dyn) return fail("no PT_DYNAMIC");
    unsigned char *b = (unsigned char *)sys6(222, 0, (long)top, 7, 0x22, -1, 0);   // rwx: the test's own
    for (int i = 0; i < phnum; i++) {
        unsigned char *ph = f + phoff + 56 * (u64)i;
        if (*(u32 *)ph != 1) continue;
        u64 off = *(u64 *)(ph + 8), va = *(u64 *)(ph + 16), fsz = *(u64 *)(ph + 32);
        for (u64 j = 0; j < fsz; j++) b[va + j] = f[off + j];
    }
    u64 rela = 0, relasz = 0, symtab = 0, strtab = 0, hash = 0, init = 0, initsz = 0, flags = 0, soname = 0;
    int needed = 0;
    for (u64 *d = (u64 *)(b + dyn); d[0]; d += 2) {
        switch (d[0]) {
        case 1: needed++; break;
        case 7: rela = d[1]; break;
        case 8: relasz = d[1]; break;
        case 6: symtab = d[1]; break;
        case 5: strtab = d[1]; break;
        case 4: hash = d[1]; break;
        case 25: init = d[1]; break;
        case 27: initsz = d[1]; break;
        case 30: flags = d[1]; break;
        case 14: soname = d[1]; break;
        case 22: return fail("DT_TEXTREL");
        case 23: return fail("DT_JMPREL (lazy binding)");
        }
    }
    if (!symtab || !strtab || !hash || !soname) return fail("no symbol table, string table, hash or soname");
    if (!(flags & 8)) return fail("not DF_BIND_NOW");
    Sym *syms = (Sym *)(b + symtab);
    char const *str = (char const *)(b + strtab);
    int counts[4] = {0, 0, 0, 0};
    for (u64 off = 0; off < relasz; off += 24) {
        u64 *r = (u64 *)(b + rela + off);
        u64 *at = (u64 *)(b + r[0]);
        u32 type = (u32)r[1], si = (u32)(r[1] >> 32);
        long add = (long)r[2];
        u64 s = 0;
        if (si) {
            Sym *y = &syms[si];
            if (y->shndx) s = (u64)b + y->value;
            else {
                for (unsigned h = 0; h < sizeof host / sizeof host[0] && !s; h++)
                    if (streq(host[h].name, str + y->name)) s = (u64)host[h].addr;
                if (!s) return fail("an import the host does not define");
            }
        }
        if (type == 1027) *at = (u64)b + (u64)add, counts[0]++;            // RELATIVE
        else if (type == 1025 || type == 1026) *at = s + (u64)add, counts[1 + (type == 1026)]++;
        else if (type == 257) *at = s + (u64)add, counts[3]++;             // ABS64
        else return fail("an unexpected dynamic relocation");
    }
    for (u64 i = 0; i < initsz / 8; i++) ((void (*)(void))((u64 *)(b + init))[i])();
    u32 *ht = (u32 *)(b + hash), nb = ht[0];
    char const *want = "lib_main";
    u32 h = 0;
    for (char const *p = want; *p; p++) { h = (h << 4) + (unsigned char)*p; u32 g = h & 0xf0000000u; if (g) h ^= g >> 24; h &= ~g; }
    u32 i = ht[2 + h % nb];
    while (i && !streq(str + syms[i].name, want)) i = ht[2 + nb + i];
    if (!i || !syms[i].shndx) return fail("lib_main not found by DT_HASH");
    int (*lm)(int) = (int (*)(int))(b + syms[i].value);
    int r = lm(4);
    printf("%d; needed %d; relative %d, glob_dat %d, jump_slot %d, abs64 %d\n", r, needed,
           counts[0], counts[1], counts[2], counts[3]);
    return 0;
}
#endif
