// asmfuzz: check the encoder against the GNU assembler
//
//   asmfuzz SEED COUNT out.s out.bin
//
// Encodes COUNT random instructions (the forms the code generator uses,
// with every register and addressing mode) into out.bin and writes the
// same instructions in AT&T syntax to out.s. Assemble out.s with "as" and
// compare the .text bytes with out.bin; fuzz/asm.sh does that.
#define ANVIL_IMPLEMENTATION
#include "../anvil.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned long long rng;
static unsigned rnd(unsigned n)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return (unsigned)((rng >> 11) % n);
}

static char const *r64[] = {"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
                            "r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"};
static char const *r32[] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
                            "r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
static char const *r16[] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
                            "r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"};
static char const *r8[] = {"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
                           "r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"};

static char const *reg(int sz, int r)
{
    return sz == 8 ? r64[r] : sz == 4 ? r32[r] : sz == 2 ? r16[r] : r8[r];
}

static char txt[256];

// a random memory operand and its AT&T text
static av_rm randmem(char *buf)
{
    int base = (int)rnd(17) - 1;   // -1: none
    int index = rnd(3) ? -1 : (int)rnd(16);
    if (index == 4) index = -1;    // rsp cannot be an index
    int scale = 1 << rnd(4);
    int disp;
    switch (rnd(4)) {
    case 0: disp = 0; break;
    case 1: disp = (int)rnd(256) - 128; break;
    case 2: disp = (int)rnd(65536) - 32768; break;
    default: disp = (int)(rnd(1u << 31)) - (1 << 30); break;
    }
    if (base < 0 && index < 0) base = (int)rnd(16);
    av_rm x = av_M_(base < 0 ? NOREG : base, disp);
    x.index = (int8_t)(index < 0 ? NOREG : index);
    x.scale = (uint8_t)(index < 0 ? 1 : scale);
    char *p = buf;
    p += sprintf(p, "%d(", disp);
    if (base >= 0) p += sprintf(p, "%%%s", r64[base]);
    if (index >= 0) p += sprintf(p, ",%%%s,%d", r64[index], scale);
    else if (base < 0) p += sprintf(p, ",1");
    sprintf(p, ")");
    if (base < 0 && index < 0) abort();
    return x;
}

static char const *cc[] = {"o", "no", "b", "ae", "e", "ne", "be", "a", "s", "ns", "p", "np",
                           "l", "ge", "le", "g"};
static char const sfx[] = {0, 'b', 'w', 0, 'l', 0, 0, 0, 'q'};

// The inline assembler's SSE, AVX and x87 instructions: text in, bytes out.
static av_cg *cg;
static char const *const s2[] = {   // xmm/m, xmm; VEX: also ymm (ymm: those before "|")
    "paddb", "paddw", "paddd", "paddq", "psubb", "psubw", "psubd", "psubq", "pand", "pandn", "por",
    "pxor", "pcmpeqb", "pcmpeqw", "pcmpeqd", "pcmpgtb", "pcmpgtw", "pcmpgtd", "pcmpeqq", "pcmpgtq",
    "pmullw", "pmulld", "pmaxub", "pminub", "pmaxsw", "pminsw", "pminsb", "pminsd", "pminuw", "pminud",
    "pmaxsb", "pmaxsd", "pmaxuw", "pmaxud", "punpcklbw", "punpcklwd", "punpckldq", "punpcklqdq",
    "punpckhbw", "punpckhwd", "punpckhdq", "punpckhqdq", "addps", "addpd", "subps", "subpd", "mulps",
    "mulpd", "divps", "divpd", "andps", "andpd", "andnps", "andnpd", "orps", "orpd", "xorps", "xorpd",
    "unpcklps", "unpckhps", "unpcklpd", "unpckhpd", "minps", "maxps", "minpd", "maxpd", "packsswb",
    "packssdw", "packuswb", "packusdw", "pavgb", "pavgw", "pmulhuw", "pmulhw", "pmuludq", "pmuldq",
    "pmaddwd", "pmaddubsw", "pmulhrsw", "psadbw", "paddsb", "paddsw", "paddusb", "paddusw", "psubsb",
    "psubsw", "psubusb", "psubusw", "addsubps", "addsubpd", "haddps", "haddpd", "hsubps", "hsubpd",
    "phaddw", "phaddd", "phaddsw", "phsubw", "phsubd", "phsubsw", "pshufb", "psignb", "psignw", "psignd",
    "|", "addss", "addsd", "subss", "mulsd", "divss", "minss", "maxsd", "sqrtss", "sqrtsd", "cvtss2sd",
    "cvtsd2ss", "rcpss", "rsqrtss", "aesenc", "aesenclast", "aesdec", "aesdeclast",
};
static char const *const s1[] = {   // one source: xmm/m, xmm; VEX ymm too (before "|")
    "sqrtps", "sqrtpd", "rcpps", "rsqrtps", "pabsb", "pabsw", "pabsd", "cvtps2dq", "cvtdq2ps",
    "cvttps2dq", "ptest", "|", "pmovsxbw", "pmovzxwd", "pmovsxdq", "phminposuw", "aesimc", "ucomiss",
    "comisd", "cvtdq2pd", "cvtps2pd",
};
static char const *const si[] = {   // $imm, xmm/m, xmm (VEX: three registers); ymm before "|"
    "shufps", "shufpd", "palignr", "pblendw", "blendps", "blendpd", "cmpps", "cmppd", "dpps", "mpsadbw",
    "|", "insertps", "pclmulqdq", "roundss", "roundsd", "cmpss", "dppd",
};
static char const *const sh[] = {"psllw", "pslld", "psllq", "psrlw", "psrld", "psrlq", "psraw", "psrad"};
static char const *const mv[] = {"movdqa", "movdqu", "movaps", "movups", "movapd", "movupd"};
static char const *const x0[] = {"fsqrt", "fabs", "fchs", "fsin", "fcos", "fptan", "fpatan", "fyl2x",
    "f2xm1", "fscale", "frndint", "fprem", "fld1", "fldz", "fldpi", "fxam", "ftst", "fninit", "fucompp"};
static char const *const xm[] = {"flds", "fldl", "fldt", "fstps", "fstpl", "fstpt", "fildl", "fildll",
    "fistpl", "fistpll", "fisttpll", "fadds", "fmull", "fsubs", "fdivl"};

static int pick(char const *const *l, int n, int ymm)   // an index; ymm: one before "|"
{
    int bar = n;
    for (int i = 0; i < n; i++) if (l[i][0] == '|') bar = i;
    for (;;) {
        int i = (int)rnd((unsigned)(ymm ? bar : n));
        if (l[i][0] != '|') return i;
    }
}

static void asmtext(av_asm *a, FILE *o)
{
    char m[96], t[256];
    int x = (int)rnd(16), y = (int)rnd(16), z = (int)rnd(16), vex = (int)rnd(2), ymm = vex && rnd(2);
    int imm = (int)rnd(256), r = (int)rnd(16);
    char const *xr = ymm ? "ymm" : "xmm";
    randmem(m);
    switch (rnd(9)) {
    case 0: {
        int i = pick(s2, (int)(sizeof s2 / sizeof *s2), ymm);
        if (vex && rnd(2)) sprintf(t, "v%s %s, %%%s%d, %%%s%d", s2[i], m, xr, y, xr, z);
        else if (vex) sprintf(t, "v%s %%%s%d, %%%s%d, %%%s%d", s2[i], xr, x, xr, y, xr, z);
        else sprintf(t, "%s %s, %%xmm%d", s2[i], rnd(2) ? m : (sprintf(m, "%%xmm%d", x), m), z);
    } break;
    case 1: {
        int i = pick(s1, (int)(sizeof s1 / sizeof *s1), ymm);
        if (ymm && !strcmp(s1[i], "ptest")) ymm = 1;
        sprintf(t, "%s%s %s, %%%s%d", vex ? "v" : "", s1[i], rnd(2) ? m : (sprintf(m, "%%%s%d", xr, x), m), xr, z);
    } break;
    case 2: {
        int i = pick(si, (int)(sizeof si / sizeof *si), ymm);
        if ((!strcmp(si[i], "cmpps") || !strcmp(si[i], "cmppd") || !strcmp(si[i], "cmpss")) && !vex) imm &= 7;
        if (!strcmp(si[i], "cmpps") || !strcmp(si[i], "cmppd") || !strcmp(si[i], "cmpss")) imm &= 31;
        if (!strcmp(si[i], "roundss") || !strcmp(si[i], "roundsd")) imm &= 15;
        if (vex) sprintf(t, "v%s $%d, %s, %%%s%d, %%%s%d", si[i], imm, rnd(2) ? m : (sprintf(m, "%%%s%d", xr, x), m), xr, y, xr, z);
        else sprintf(t, "%s $%d, %s, %%xmm%d", si[i], imm, rnd(2) ? m : (sprintf(m, "%%xmm%d", x), m), z);
    } break;
    case 3: {
        int i = (int)rnd(8);
        if (rnd(2)) {
            if (vex) sprintf(t, "v%s $%d, %%%s%d, %%%s%d", sh[i], imm, xr, y, xr, z);
            else sprintf(t, "%s $%d, %%xmm%d", sh[i], imm, z);
        } else if (vex) sprintf(t, "v%s %%xmm%d, %%%s%d, %%%s%d", sh[i], x, xr, y, xr, z);
        else sprintf(t, "%s %%xmm%d, %%xmm%d", sh[i], x, z);
    } break;
    case 4: {
        int i = (int)rnd(6);
        int k = (int)rnd(3);
        if (k == 0) sprintf(t, "%s%s %s, %%%s%d", vex ? "v" : "", mv[i], m, xr, z);
        else if (k == 1) sprintf(t, "%s%s %%%s%d, %s", vex ? "v" : "", mv[i], xr, z, m);
        else sprintf(t, "%s%s %%%s%d, %%%s%d", vex ? "v" : "", mv[i], xr, x, xr, z);
    } break;
    case 5: {   // integer registers
        char const *v = vex ? "v" : "";
        switch (rnd(9)) {
        case 7: sprintf(t, "p%s %%%s, %%%s, %%%s", rnd(2) ? "dep" : "ext", r64[x], r64[y], r64[r]); break;
        case 8: {
            int k = (int)rnd(4), sz = 1 << k;
            sprintf(t, "crc32%c %%%s, %%%s", "bwlq"[k], reg(sz, x), sz == 8 ? r64[r] : r32[r]);
        } break;
        case 0: sprintf(t, "%spmovmskb %%xmm%d, %%%s", v, x, r32[r]); break;
        case 1: sprintf(t, "%spextrd $%d, %%xmm%d, %%%s", v, imm & 3, x, r32[r]); break;
        case 2: sprintf(t, "%spinsrq $%d, %%%s, %%xmm%d%s", v, imm & 1, r64[r], x, vex ? ", %xmm3" : ""); break;
        case 3: sprintf(t, "%smovd %%%s, %%xmm%d", v, r32[r], x); break;
        case 4: sprintf(t, "%smovq %%xmm%d, %%%s", v, x, r64[r]); break;
        case 5: sprintf(t, "%scvtsi2sdq %%%s, %%xmm%d%s", v, r64[r], x, vex ? ", %xmm2" : ""); break;
        default: sprintf(t, "%scvttss2si %%xmm%d, %%%s", v, x, r64[r]); break;
        }
    } break;
    case 6: sprintf(t, "%s", x0[rnd((unsigned)(sizeof x0 / sizeof *x0))]); break;
    case 7: sprintf(t, "%s %s", xm[rnd((unsigned)(sizeof xm / sizeof *xm))], m); break;
    default: {
        static char const *const r2[] = {"faddp", "fmulp", "fsubp", "fsubrp", "fdivp", "fdivrp"};
        switch (rnd(4)) {
        case 0: sprintf(t, "fld %%st(%d)", x & 7); break;
        case 1: sprintf(t, "fstp %%st(%d)", x & 7); break;
        case 2: sprintf(t, "fxch %%st(%d)", x & 7); break;
        default: sprintf(t, "%s %%st, %%st(%d)", r2[rnd(6)], (x & 7) | 1); break;
        }
    } break;
    }
    if (!av_assemble_(cg, (av_str){t, (ptrdiff_t)strlen(t)}, -1)) {
        fprintf(stderr, "not assembled: %s\n", t);
        exit(1);
    }
    fprintf(o, "%s\n", t);
    (void)a;
}

static void one(av_asm *a, FILE *o)
{
    if (cg && rnd(3) == 0) {
        asmtext(a, o);
        return;
    }
    char m[96];
    int sz = 1 << rnd(4);   // 1, 2, 4, 8
    int r = (int)rnd(16), q = (int)rnd(16);
    int x = (int)rnd(16), y = (int)rnd(16);
    switch (rnd(30)) {
    case 0:   // mov r, r
        if (r == q && sz == 8) return;
        av_mov_rr_(a, sz, r, q);
        fprintf(o, "mov %%%s, %%%s\n", reg(sz, q), reg(sz, r));
        break;
    case 1: { av_rm x_ = randmem(m); av_load_(a, sz, r, x_); fprintf(o, "mov%c %s, %%%s\n", sfx[sz], m, reg(sz, r)); } break;
    case 2: { av_rm x_ = randmem(m); av_store_(a, sz, x_, r); fprintf(o, "mov%c %%%s, %s\n", sfx[sz], reg(sz, r), m); } break;
    case 3: { av_rm x_ = randmem(m); av_lea_(a, r, x_); fprintf(o, "lea %s, %%%s\n", m, r64[r]); } break;
    case 4: {
        long long v;
        switch (rnd(4)) {
        case 0: v = (long long)rnd(256) - 128; break;
        case 1: v = (long long)rnd(1u << 31); break;
        case 2: v = -(long long)rnd(1u << 31); break;
        default: v = (long long)(((unsigned long long)rnd(1u << 31) << 33) | rnd(1u << 31)); break;
        }
        int s = rnd(2) ? 8 : 4;
        av_movi_(a, s, r, v);
        if (s == 4) fprintf(o, "movl $%d, %%%s\n", (int)v, r32[r]);
        else if (v < 0 && v >= INT32_MIN) fprintf(o, "movq $%lld, %%%s\n", v, r64[r]);
        else if (v >= 0 && v <= 0xffffffffLL) fprintf(o, "movl $%lld, %%%s\n", v, r32[r]);
        else fprintf(o, "movabs $%lld, %%%s\n", v, r64[r]);
    } break;
    case 5: case 6: {   // alu r, r/m
        static const int ops[] = {0, 1, 4, 5, 6, 7};
        static char const *nm[] = {"add", "or", 0, 0, "and", "sub", "xor", "cmp"};
        int op = ops[rnd(6)];
        int s = rnd(2) ? 8 : 4;
        if (rnd(2)) {
            av_alu_(a, op, s, r, av_R_(q));
            fprintf(o, "{load} %s%c %%%s, %%%s\n", nm[op], sfx[s], reg(s, q), reg(s, r));
        } else {
            av_rm x_ = randmem(m);
            av_alu_(a, op, s, r, x_);
            fprintf(o, "%s%c %s, %%%s\n", nm[op], sfx[s], m, reg(s, r));
        }
    } break;
    case 7: {   // alu imm
        static const int ops[] = {0, 1, 4, 5, 6, 7};
        static char const *nm[] = {"add", "or", 0, 0, "and", "sub", "xor", "cmp"};
        int op = ops[rnd(6)];
        int s = rnd(2) ? 8 : 4;
        long long v = rnd(2) ? (long long)rnd(256) - 128 : (long long)rnd(1u << 31) - (1 << 30);
        if (rnd(2)) {
            av_alui_(a, op, s, av_R_(r), v);
            fprintf(o, "%s%c $%lld, %%%s\n", nm[op], sfx[s], v, reg(s, r));
        } else {
            av_rm x_ = randmem(m);
            av_alui_(a, op, s, x_, v);
            fprintf(o, "%s%c $%lld, %s\n", nm[op], sfx[s], v, m);
        }
    } break;
    case 8: {
        int s = rnd(2) ? 8 : 4;
        if (rnd(2)) {
            av_imul_(a, s, r, av_R_(q));
            fprintf(o, "imul %%%s, %%%s\n", reg(s, q), reg(s, r));
        } else {   // imul r, r/m, imm (as the code generator emits it)
            long long v = rnd(2) ? (long long)rnd(256) - 128 : (long long)rnd(1u << 31) - (1 << 30);
            av_rm src = rnd(2) ? av_R_(q) : randmem(m);
            int i8 = v >= -128 && v <= 127;
            av_enc_(a, 0, s == 8, 0, i8 ? 0x6b : 0x69, r, src, i8 ? 1 : 4);
            if (i8) av_e1_(a, v); else av_e4_(a, v);
            fprintf(o, "imul $%lld, %s%s, %%%s\n", v, src.isreg ? "%" : "",
                    src.isreg ? reg(s, q) : m, reg(s, r));
        }
    } break;
    case 9: {
        static char const *nm[] = {0, 0, "not", "neg", "mul", "imul", "div", "idiv"};
        int op = 2 + (int)rnd(6);
        int s = rnd(2) ? 8 : 4;
        av_f7_(a, op, s, av_R_(r));
        fprintf(o, "%s%c %%%s\n", nm[op], sfx[s], reg(s, r));
    } break;
    case 10: {
        static char const *nm[] = {0, 0, 0, 0, "shl", "shr", 0, "sar"};
        static const int ops[] = {4, 5, 7};
        int op = ops[rnd(3)];
        int s = rnd(2) ? 8 : 4;
        if (rnd(2)) {
            av_shcl_(a, op, s, av_R_(r));
            fprintf(o, "%s%c %%cl, %%%s\n", nm[op], sfx[s], reg(s, r));
        } else {
            int n = (int)rnd(s == 8 ? 64 : 32);
            av_shi_(a, op, s, av_R_(r), n);
            fprintf(o, "%s%c $%d, %%%s\n", nm[op], sfx[s], n, reg(s, r));
        }
    } break;
    case 11: {
        int c = (int)rnd(16);
        av_setcc_(a, c, r);
        fprintf(o, "set%s %%%s\n", cc[c], r8[r]);
    } break;
    case 12: {   // movsx / movzx
        int sign = (int)rnd(2), from = rnd(2) ? 1 : 2, w = (int)rnd(2);
        int memop = (int)rnd(2);
        av_rm src = memop ? randmem(m) : av_R_(q);
        av_movx_(a, sign, from, w, r, src);
        fprintf(o, "mov%c%c%c %s%s, %%%s\n", sign ? 's' : 'z', from == 1 ? 'b' : 'w', w ? 'q' : 'l',
                memop ? "" : "%", memop ? m : reg(from, q), w ? r64[r] : r32[r]);
    } break;
    case 13: {
        av_movsxd_(a, r, av_R_(q));
        fprintf(o, "movslq %%%s, %%%s\n", r32[q], r64[r]);
    } break;
    case 14: {   // movss/sd load, store, reg
        int dbl = (int)rnd(2);
        int k = (int)rnd(3);
        if (k == 0) {
            av_rm x_ = randmem(m);
            av_movf_(a, dbl, XMM0 + x, x_);
            fprintf(o, "movs%c %s, %%xmm%d\n", dbl ? 'd' : 's', m, x);
        } else if (k == 1) {
            av_rm x_ = randmem(m);
            av_stf_(a, dbl, x_, XMM0 + x);
            fprintf(o, "movs%c %%xmm%d, %s\n", dbl ? 'd' : 's', x, m);
        } else {
            av_movf_(a, dbl, XMM0 + x, av_R_(XMM0 + y));
            fprintf(o, "{load} movs%c %%xmm%d, %%xmm%d\n", dbl ? 'd' : 's', y, x);
        }
    } break;
    case 15: case 16: {   // sse arithmetic
        static const uint32_t opc[] = {0x0f58, 0x0f5c, 0x0f59, 0x0f5e, 0x0f51};
        static char const *nm[] = {"add", "sub", "mul", "div", "sqrt"};
        int k = (int)rnd(5), dbl = (int)rnd(2);
        if (rnd(2)) {
            av_sse_(a, dbl ? 0xf2 : 0xf3, 0, opc[k], XMM0 + x, av_R_(XMM0 + y));
            fprintf(o, "%ss%c %%xmm%d, %%xmm%d\n", nm[k], dbl ? 'd' : 's', y, x);
        } else {
            av_rm x_ = randmem(m);
            av_sse_(a, dbl ? 0xf2 : 0xf3, 0, opc[k], XMM0 + x, x_);
            fprintf(o, "%ss%c %s, %%xmm%d\n", nm[k], dbl ? 'd' : 's', m, x);
        }
    } break;
    case 17: {
        int dbl = (int)rnd(2);
        av_sse_(a, dbl ? 0xf2 : 0xf3, 0, 0x0f5a, XMM0 + x, av_R_(XMM0 + y));
        fprintf(o, "%s %%xmm%d, %%xmm%d\n", dbl ? "cvtsd2ss" : "cvtss2sd", y, x);
    } break;
    case 18: {
        int dbl = (int)rnd(2), w = (int)rnd(2);
        av_sse_(a, dbl ? 0xf2 : 0xf3, w, 0x0f2a, XMM0 + x, av_R_(r));
        fprintf(o, "cvtsi2s%c%c %%%s, %%xmm%d\n", dbl ? 'd' : 's', w ? 'q' : 'l', w ? r64[r] : r32[r], x);
    } break;
    case 19: {
        int dbl = (int)rnd(2), w = (int)rnd(2);
        av_sse_(a, dbl ? 0xf2 : 0xf3, w, 0x0f2c, r, av_R_(XMM0 + x));
        fprintf(o, "cvtts%c2si %%xmm%d, %%%s\n", dbl ? 'd' : 's', x, w ? r64[r] : r32[r]);
    } break;
    case 20: {
        int dbl = (int)rnd(2);
        if (rnd(2)) {
            av_sse_(a, dbl ? 0x66 : 0, 0, 0x0f2e, XMM0 + x, av_R_(XMM0 + y));
            fprintf(o, "ucomis%c %%xmm%d, %%xmm%d\n", dbl ? 'd' : 's', y, x);
        } else {
            av_rm x_ = randmem(m);
            av_sse_(a, dbl ? 0x66 : 0, 0, 0x0f2e, XMM0 + x, x_);
            fprintf(o, "ucomis%c %s, %%xmm%d\n", dbl ? 'd' : 's', m, x);
        }
    } break;
    case 21: {
        int w = (int)rnd(2);
        if (rnd(2)) {
            av_movqx_(a, w, XMM0 + x, av_R_(r));
            fprintf(o, "mov%c %%%s, %%xmm%d\n", w ? 'q' : 'd', w ? r64[r] : r32[r], x);
        } else {
            av_movqr_(a, w, av_R_(r), XMM0 + x);
            fprintf(o, "mov%c %%xmm%d, %%%s\n", w ? 'q' : 'd', x, w ? r64[r] : r32[r]);
        }
    } break;
    case 22:
        if (x == y) return;
        av_movaps_(a, XMM0 + x, XMM0 + y);
        fprintf(o, "movaps %%xmm%d, %%xmm%d\n", y, x);
        break;
    case 23:
        av_sse_(a, 0, 0, 0x0f57, XMM0 + x, av_R_(XMM0 + y));
        fprintf(o, "xorps %%xmm%d, %%xmm%d\n", y, x);
        break;
    case 24:
        if (rnd(2)) { av_push_(a, r); fprintf(o, "push %%%s\n", r64[r]); }
        else { av_pop_(a, r); fprintf(o, "pop %%%s\n", r64[r]); }
        break;
    case 25: {
        int s = 1 << rnd(4);
        av_test_(a, s, av_R_(r), q);
        fprintf(o, "test %%%s, %%%s\n", reg(s, q), reg(s, r));
    } break;
    case 26: {   // mov imm to memory
        av_rm x_ = randmem(m);
        long long v = sz == 1 ? (long long)rnd(256) - 128 : sz == 2 ? (long long)rnd(65536) - 32768
                    : (long long)rnd(1u << 31) - (1 << 30);
        av_movmi_(a, sz, x_, v);
        fprintf(o, "mov%c $%lld, %s\n", sfx[sz], v, m);
    } break;
    case 27: {   // alu reg, reg for 8-bit and/or used by float compares
        av_xop_(a, 1, 0x20, 0x20, q, av_R_(r), 0);
        fprintf(o, "and %%%s, %%%s\n", r8[q], r8[r]);
    } break;
    case 28: {   // call/jmp through a register
        av_enc_(a, 0, 0, 0, 0xff, 2, av_R_(r), 0);
        fprintf(o, "call *%%%s\n", r64[r]);
    } break;
    default: {   // fs-relative load (thread pointer)
        av_rm fs0 = av_M_(NOREG, 0);
        fs0.seg = 0x64;
        av_load_(a, 8, r, fs0);
        fprintf(o, "mov %%fs:0, %%%s\n", r64[r]);
    } break;
    }
}

int main(int argc, char **argv)
{
    if (argc < 5) {
        fprintf(stderr, "usage: asmfuzz SEED COUNT out.s out.bin\n");
        return 2;
    }
    rng = strtoull(argv[1], 0, 10) * 0x9e3779b97f4a7c15ull + 1;
    int count = atoi(argv[2]);
    static char mem[1 << 24];
    av_arena ar = {mem, mem + sizeof(mem), 0, 0, 0, 0};
    av_module *m = av_new(&ar);
    if (setjmp(m->jb)) return 3;
    av_osec sec = {0};
    av_asm a = {m, &sec.b, &sec};
    av_cg g = {0};
    g.m = m;
    g.f = av_func(m, AV_S("f"), AV_VOID);
    g.a = a;
    cg = &g;
    FILE *o = fopen(argv[3], "w");
    if (!o) return 1;
    fprintf(o, ".text\n");
    for (int i = 0; i < count; i++) {
        ptrdiff_t before = sec.b.len;
        one(&a, o);
        if (sec.b.len != before) fprintf(o, "# %ld\n", (long)before);
    }
    fclose(o);
    FILE *b = fopen(argv[4], "wb");
    if (!b) return 1;
    fwrite(sec.b.data, 1, (size_t)sec.b.len, b);
    return fclose(b) != 0;
}
