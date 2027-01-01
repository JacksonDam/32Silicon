/*
 * SSE/MMX unit test. The x86_64 build runs every encoding for real (JIT-emitted
 * bytes, on an Intel Mac or under Rosetta) and compares the complete machine
 * state with sse_exec bit for bit. With --write-digest it records a digest of
 * the hardware results; the native arm64 build checks sse.c against that digest
 * with --check-digest, regenerating the same cases from the same seeds.
 *
 *   make unit        (arm64, against tests/reference/sse.digest)
 *   make unit-live   (x86_64 against the processor)
 */
#include <fenv.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../src/interp/interp.h"

#ifdef __x86_64__
#include <sys/mman.h>
#include <unistd.h>
#include <xmmintrin.h>
#endif

uint8_t *gmem_base;

struct x87_pointers x87_pointers(const struct icpu *c) { return (struct x87_pointers){c->x87_ip, c->x87_data, 0, 0, 0}; }

static sigjmp_buf emu_jb;

void interp_raise(struct icpu *c, int exception, uint32_t info)
{
    c->exc = exception;
    c->exc_info = info;
    siglongjmp(emu_jb, 1);
}

double f80_to_double(const uint8_t b[10])
{
    uint64_t m, u;
    uint16_t se;
    double v;
    memcpy(&m, b, 8);
    memcpy(&se, b + 8, 2);
    int e = se & 0x7fff;
    if (e == 0x7fff) {
        if ((m << 1) == 0) u = 0x7ff0000000000000ull;
        else u = 0x7ff8000000000000ull | ((m >> 11) & 0x000fffffffffffffull);
        memcpy(&v, &u, 8);
    } else if (m == 0) {
        v = 0;
    } else {
        v = ldexp((double)m, e - 16383 - 63);
    }
    memcpy(&u, &v, 8);
    u |= (uint64_t)(se >> 15) << 63;
    memcpy(&v, &u, 8);
    return v;
}

void double_to_f80(double v, uint8_t b[10])
{
    uint64_t u, m;
    memcpy(&u, &v, 8);
    uint16_t se = (uint16_t)((u >> 48) & 0x8000);
    int e = (int)((u >> 52) & 0x7ff);
    uint64_t f = u & 0x000fffffffffffffull;
    if (e == 0x7ff) {
        se |= 0x7fff;
        m = 0x8000000000000000ull | (f << 11);
    } else if (e == 0) {
        if (f == 0) {
            m = 0;
        } else {
            int s = __builtin_clzll(f);
            m = f << s;
            se |= (uint16_t)(15372 - s);
        }
    } else {
        se |= (uint16_t)(e - 1023 + 16383);
        m = 0x8000000000000000ull | (f << 11);
    }
    memcpy(b, &m, 8);
    memcpy(b + 8, &se, 2);
}

enum { K_X, K_M, K_G };
enum { FR = 1, FM = 2, FRM = 3, FNONE = 4 };
enum { SP_NONE, SP_FXSAVE, SP_FXRSTOR, SP_LDMXCSR };

struct tdef {
    const char *name;
    uint16_t op;
    uint8_t pfx;
    uint8_t regk;
    int8_t regfix;
    uint8_t rmk;
    uint8_t forms;
    uint8_t imm;
    uint8_t special;
};

#define NP 0
#define P66 PFX_66
#define PF2 PFX_F2
#define PF3 PFX_F3
#define XX(n, o, p) { n, o, p, K_X, -1, K_X, FRM, 0, 0 },
#define XI(n, o, p) { n, o, p, K_X, -1, K_X, FRM, 1, 0 },
#define DF(n, o, p, rk, mk, f, im) { n, o, p, rk, -1, mk, f, im, 0 },
#define GR(n, o, p, g, mk, f) { n, o, p, K_X, g, mk, f, 1, 0 },
#define GN(n, o, g, f) { n, o, NP, K_X, g, K_X, f, 0, 0 },
#define MX(n, o) { n " mm", o, NP, K_M, -1, K_M, FRM, 0, 0 }, { n " xmm", o, P66, K_X, -1, K_X, FRM, 0, 0 },
#define MXI(n, o) { n " mm", o, NP, K_M, -1, K_M, FRM, 1, 0 }, { n " xmm", o, P66, K_X, -1, K_X, FRM, 1, 0 },
#define FP4(a, b, c, d, o) XX(a, o, NP) XX(b, o, P66) XX(c, o, PF3) XX(d, o, PF2)

static const struct tdef defs[] = {
    FP4("movups", "movupd", "movss", "movsd", 0x110)
    FP4("movups st", "movupd st", "movss st", "movsd st", 0x111)
    XX("movlps/movhlps", 0x112, NP) XX("movlpd", 0x112, P66) XX("movddup", 0x112, PF2) XX("movsldup", 0x112, PF3)
    XX("movlps st", 0x113, NP) XX("movlpd st", 0x113, P66)
    XX("unpcklps", 0x114, NP) XX("unpcklpd", 0x114, P66) XX("unpckhps", 0x115, NP) XX("unpckhpd", 0x115, P66)
    XX("movhps/movlhps", 0x116, NP) XX("movhpd", 0x116, P66) XX("movshdup", 0x116, PF3)
    XX("movhps st", 0x117, NP) XX("movhpd st", 0x117, P66)
    GN("prefetchnta", 0x118, 0, FM) GN("prefetcht0", 0x118, 1, FM)
    GN("prefetcht1", 0x118, 2, FM) GN("prefetcht2", 0x118, 3, FM)
    GN("prefetchw", 0x10d, 1, FM)
    XX("movaps", 0x128, NP) XX("movapd", 0x128, P66) XX("movaps st", 0x129, NP) XX("movapd st", 0x129, P66)
    DF("cvtpi2ps", 0x12a, NP, K_X, K_M, FRM, 0) DF("cvtpi2pd", 0x12a, P66, K_X, K_M, FRM, 0)
    DF("cvtsi2ss", 0x12a, PF3, K_X, K_G, FRM, 0) DF("cvtsi2sd", 0x12a, PF2, K_X, K_G, FRM, 0)
    XX("movntps", 0x12b, NP) XX("movntpd", 0x12b, P66)
    DF("cvttps2pi", 0x12c, NP, K_M, K_X, FRM, 0) DF("cvttpd2pi", 0x12c, P66, K_M, K_X, FRM, 0)
    DF("cvttss2si", 0x12c, PF3, K_G, K_X, FRM, 0) DF("cvttsd2si", 0x12c, PF2, K_G, K_X, FRM, 0)
    DF("cvtps2pi", 0x12d, NP, K_M, K_X, FRM, 0) DF("cvtpd2pi", 0x12d, P66, K_M, K_X, FRM, 0)
    DF("cvtss2si", 0x12d, PF3, K_G, K_X, FRM, 0) DF("cvtsd2si", 0x12d, PF2, K_G, K_X, FRM, 0)
    XX("ucomiss", 0x12e, NP) XX("ucomisd", 0x12e, P66) XX("comiss", 0x12f, NP) XX("comisd", 0x12f, P66)
    DF("movmskps", 0x150, NP, K_G, K_X, FRM, 0) DF("movmskpd", 0x150, P66, K_G, K_X, FRM, 0)
    FP4("sqrtps", "sqrtpd", "sqrtss", "sqrtsd", 0x151)
    XX("rsqrtps", 0x152, NP) XX("rsqrtss", 0x152, PF3) XX("rcpps", 0x153, NP) XX("rcpss", 0x153, PF3)
    XX("andps", 0x154, NP) XX("andpd", 0x154, P66) XX("andnps", 0x155, NP) XX("andnpd", 0x155, P66)
    XX("orps", 0x156, NP) XX("orpd", 0x156, P66) XX("xorps", 0x157, NP) XX("xorpd", 0x157, P66)
    FP4("addps", "addpd", "addss", "addsd", 0x158)
    FP4("mulps", "mulpd", "mulss", "mulsd", 0x159)
    FP4("cvtps2pd", "cvtpd2ps", "cvtss2sd", "cvtsd2ss", 0x15a)
    XX("cvtdq2ps", 0x15b, NP) XX("cvtps2dq", 0x15b, P66) XX("cvttps2dq", 0x15b, PF3)
    FP4("subps", "subpd", "subss", "subsd", 0x15c)
    FP4("minps", "minpd", "minss", "minsd", 0x15d)
    FP4("divps", "divpd", "divss", "divsd", 0x15e)
    FP4("maxps", "maxpd", "maxss", "maxsd", 0x15f)
    MX("punpcklbw", 0x160) MX("punpcklwd", 0x161) MX("punpckldq", 0x162) MX("packsswb", 0x163)
    MX("pcmpgtb", 0x164) MX("pcmpgtw", 0x165) MX("pcmpgtd", 0x166) MX("packuswb", 0x167)
    MX("punpckhbw", 0x168) MX("punpckhwd", 0x169) MX("punpckhdq", 0x16a) MX("packssdw", 0x16b)
    XX("punpcklqdq", 0x16c, P66) XX("punpckhqdq", 0x16d, P66)
    DF("movd mm,r/m32", 0x16e, NP, K_M, K_G, FRM, 0) DF("movd xmm,r/m32", 0x16e, P66, K_X, K_G, FRM, 0)
    DF("movq mm,mm/m64", 0x16f, NP, K_M, K_M, FRM, 0) XX("movdqa", 0x16f, P66) XX("movdqu", 0x16f, PF3)
    DF("pshufw", 0x170, NP, K_M, K_M, FRM, 1) XI("pshufd", 0x170, P66) XI("pshuflw", 0x170, PF2) XI("pshufhw", 0x170, PF3)
    GR("psrlw imm mm", 0x171, NP, 2, K_M, FR) GR("psraw imm mm", 0x171, NP, 4, K_M, FR) GR("psllw imm mm", 0x171, NP, 6, K_M, FR)
    GR("psrlw imm", 0x171, P66, 2, K_X, FR) GR("psraw imm", 0x171, P66, 4, K_X, FR) GR("psllw imm", 0x171, P66, 6, K_X, FR)
    GR("psrld imm mm", 0x172, NP, 2, K_M, FR) GR("psrad imm mm", 0x172, NP, 4, K_M, FR) GR("pslld imm mm", 0x172, NP, 6, K_M, FR)
    GR("psrld imm", 0x172, P66, 2, K_X, FR) GR("psrad imm", 0x172, P66, 4, K_X, FR) GR("pslld imm", 0x172, P66, 6, K_X, FR)
    GR("psrlq imm mm", 0x173, NP, 2, K_M, FR) GR("psllq imm mm", 0x173, NP, 6, K_M, FR)
    GR("psrlq imm", 0x173, P66, 2, K_X, FR) GR("psllq imm", 0x173, P66, 6, K_X, FR)
    GR("psrldq", 0x173, P66, 3, K_X, FR) GR("pslldq", 0x173, P66, 7, K_X, FR)
    GR("grp12 /0 (ud)", 0x171, P66, 0, K_X, FRM) GR("grp14 /3 mm (ud)", 0x173, NP, 3, K_M, FR)
    MX("pcmpeqb", 0x174) MX("pcmpeqw", 0x175) MX("pcmpeqd", 0x176)
    { "emms", 0x177, NP, K_X, -1, K_X, FNONE, 0, 0 },
    XX("haddpd", 0x17c, P66) XX("haddps", 0x17c, PF2) XX("hsubpd", 0x17d, P66) XX("hsubps", 0x17d, PF2)
    DF("movd r/m32,mm", 0x17e, NP, K_M, K_G, FRM, 0) DF("movd r/m32,xmm", 0x17e, P66, K_X, K_G, FRM, 0)
    XX("movq xmm,xmm/m64", 0x17e, PF3)
    DF("movq mm/m64,mm", 0x17f, NP, K_M, K_M, FRM, 0) XX("movdqa st", 0x17f, P66) XX("movdqu st", 0x17f, PF3)
    { "fxsave", 0x1ae, NP, K_X, 0, K_X, FM, 0, SP_FXSAVE },
    { "fxrstor", 0x1ae, NP, K_X, 1, K_X, FM, 0, SP_FXRSTOR },
    { "ldmxcsr", 0x1ae, NP, K_X, 2, K_X, FM, 0, SP_LDMXCSR },
    { "stmxcsr", 0x1ae, NP, K_X, 3, K_X, FM, 0, 0 },
    { "lfence", 0x1ae, NP, K_X, 5, K_X, FR, 0, 0 },
    { "mfence", 0x1ae, NP, K_X, 6, K_X, FR, 0, 0 },
    { "sfence/clflush", 0x1ae, NP, K_X, 7, K_X, FRM, 0, 0 },
    XI("cmpps", 0x1c2, NP) XI("cmppd", 0x1c2, P66) XI("cmpss", 0x1c2, PF3) XI("cmpsd", 0x1c2, PF2)
    DF("movnti", 0x1c3, NP, K_G, K_G, FRM, 0)
    DF("pinsrw mm", 0x1c4, NP, K_M, K_G, FRM, 1) DF("pinsrw xmm", 0x1c4, P66, K_X, K_G, FRM, 1)
    DF("pextrw mm", 0x1c5, NP, K_G, K_M, FRM, 1) DF("pextrw xmm", 0x1c5, P66, K_G, K_X, FRM, 1)
    XI("shufps", 0x1c6, NP) XI("shufpd", 0x1c6, P66)
    XX("addsubpd", 0x1d0, P66) XX("addsubps", 0x1d0, PF2)
    MX("psrlw", 0x1d1) MX("psrld", 0x1d2) MX("psrlq", 0x1d3) MX("paddq", 0x1d4) MX("pmullw", 0x1d5)
    XX("movq xmm/m64,xmm", 0x1d6, P66)
    DF("movq2dq", 0x1d6, PF3, K_X, K_M, FRM, 0) DF("movdq2q", 0x1d6, PF2, K_M, K_X, FRM, 0)
    DF("pmovmskb mm", 0x1d7, NP, K_G, K_M, FRM, 0) DF("pmovmskb xmm", 0x1d7, P66, K_G, K_X, FRM, 0)
    MX("psubusb", 0x1d8) MX("psubusw", 0x1d9) MX("pminub", 0x1da) MX("pand", 0x1db)
    MX("paddusb", 0x1dc) MX("paddusw", 0x1dd) MX("pmaxub", 0x1de) MX("pandn", 0x1df)
    MX("pavgb", 0x1e0) MX("psraw", 0x1e1) MX("psrad", 0x1e2) MX("pavgw", 0x1e3) MX("pmulhuw", 0x1e4) MX("pmulhw", 0x1e5)
    XX("cvttpd2dq", 0x1e6, P66) XX("cvtpd2dq", 0x1e6, PF2) XX("cvtdq2pd", 0x1e6, PF3)
    DF("movntq", 0x1e7, NP, K_M, K_M, FRM, 0) XX("movntdq", 0x1e7, P66)
    MX("psubsb", 0x1e8) MX("psubsw", 0x1e9) MX("pminsw", 0x1ea) MX("por", 0x1eb)
    MX("paddsb", 0x1ec) MX("paddsw", 0x1ed) MX("pmaxsw", 0x1ee) MX("pxor", 0x1ef)
    XX("lddqu", 0x1f0, PF2)
    MX("psllw", 0x1f1) MX("pslld", 0x1f2) MX("psllq", 0x1f3) MX("pmuludq", 0x1f4) MX("pmaddwd", 0x1f5) MX("psadbw", 0x1f6)
    DF("maskmovq", 0x1f7, NP, K_M, K_M, FR, 0) DF("maskmovdqu", 0x1f7, P66, K_X, K_X, FR, 0)
    MX("psubb", 0x1f8) MX("psubw", 0x1f9) MX("psubd", 0x1fa) MX("psubq", 0x1fb)
    MX("paddb", 0x1fc) MX("paddw", 0x1fd) MX("paddd", 0x1fe)
    MX("pshufb", 0x200) MX("phaddw", 0x201) MX("phaddd", 0x202) MX("phaddsw", 0x203)
    MX("pmaddubsw", 0x204) MX("phsubw", 0x205) MX("phsubd", 0x206) MX("phsubsw", 0x207)
    MX("psignb", 0x208) MX("psignw", 0x209) MX("psignd", 0x20a) MX("pmulhrsw", 0x20b)
    MX("pabsb", 0x21c) MX("pabsw", 0x21d) MX("pabsd", 0x21e)
    MXI("palignr", 0x30f)
    XX("66+F3 movss", 0x110, P66 | PF3) XX("66+F2 addsd", 0x158, P66 | PF2) XX("66+F3 movdqu", 0x16f, P66 | PF3)
    XX("66+F3 cvtdq2pd", 0x1e6, P66 | PF3) XX("66+F2 cvtpd2dq", 0x1e6, P66 | PF2) XI("66+F3 pshufhw", 0x170, P66 | PF3)
    DF("66+F3 cvttss2si", 0x12c, P66 | PF3, K_G, K_X, FRM, 0) XX("66+F2 haddps", 0x17c, P66 | PF2)
};
#define NDEFS ((int)(sizeof defs / sizeof defs[0]))

#define MEMW 640
#define OPOFF 64
#define DIOFF 16
#define FXSZ 288
#define TC_SEPARATE_MMX 1

struct tcase {
    uint32_t magic;
    uint16_t def;
    uint16_t op;
    uint8_t pfx, has_modrm, mod, reg, rm, imm, mis, mis2;
    uint8_t flags, pad[3];
};

struct tin {
    uint8_t fx[FXSZ];
    uint64_t mm[8];
    uint32_t gpr[8];
    uint32_t eflags;
    uint8_t mem[MEMW];
};

struct tout {
    uint8_t fx[FXSZ];
    uint64_t mm[8];
    uint32_t gpr[8];
    uint32_t eflags;
    int32_t fault;
    uint8_t mem[MEMW];
};

struct rec {
    struct tcase tc;
    struct tin in;
    struct tout out;
};

#define REC_MAGIC 0x53534532u

/* Which memory forms need a 16-byte aligned operand on hardware (legacy SSE
   m128 operands, SDM exception types 1/2/4), written independently of sse.c. */
static int needs_align(const struct tdef *d)
{
    unsigned b = d->op & 0xff, map = d->op >> 8;
    int p = (d->pfx & PFX_F3) ? 3 : (d->pfx & PFX_F2) ? 2 : (d->pfx & PFX_66) ? 1 : 0;
    if (map != 1) return p == 1;
    switch (b) {
    case 0x12: case 0x16:
        return p == 3;
    case 0x14: case 0x15: case 0x28: case 0x29: case 0x2b: case 0x54: case 0x55: case 0x56:
    case 0x57: case 0x5b: case 0x7c: case 0x7d: case 0xc6: case 0xd0:
        return 1;
    case 0x2c: case 0x2d: case 0x5a: case 0x6f: case 0x7f:
        return p == 1;
    case 0x51: case 0x52: case 0x53: case 0x58: case 0x59: case 0x5c: case 0x5d: case 0x5e:
    case 0x5f: case 0xc2:
        return p <= 1;
    case 0x6e: case 0x7e: case 0xc3: case 0xc4: case 0xc5: case 0xd6: case 0xd7: case 0xf0: case 0xf7:
        return 0;
    case 0x70:
        return p != 0;
    case 0xe6:
        return p == 1 || p == 2;
    case 0xae:
        return d->regfix == 0 || d->regfix == 1;
    }
    if ((b >= 0x60 && b <= 0x7f) || b >= 0xd0) return p == 1;
    return 0;
}

static int mmx_class(const struct tdef *d, const struct tcase *tc)
{
    if (d->op == 0x12a && tc->mod != 3) return 0;
    return d->regk == K_M || d->rmk == K_M;
}

static struct insn mk_insn(const struct tcase *tc)
{
    struct insn i;
    memset(&i, 0, sizeof i);
    i.op = tc->op;
    i.pfx = tc->pfx;
    i.has_modrm = tc->has_modrm;
    i.mod = tc->mod;
    i.reg = tc->reg;
    i.rm = tc->rm;
    i.modrm = (uint8_t)(tc->mod << 6 | tc->reg << 3 | tc->rm);
    i.base = tc->mod == 3 ? 0xff : R_ESI;
    i.index = 0xff;
    i.seg = S_NONE;
    i.imm = tc->imm;
    i.imm_size = defs[tc->def].imm;
    return i;
}

static struct insn mk_op(uint16_t op, uint8_t pfx, unsigned reg, unsigned rm, int mem, uint32_t addr)
{
    struct insn i;
    memset(&i, 0, sizeof i);
    i.op = op;
    i.pfx = pfx;
    i.has_modrm = 1;
    i.mod = mem ? 0 : 3;
    i.reg = (uint8_t)reg;
    i.rm = (uint8_t)(mem ? 5 : rm);
    i.base = 0xff;
    i.index = 0xff;
    i.seg = S_NONE;
    i.disp = (int32_t)addr;
    return i;
}

#define GWIN 0x10000u
#define GFX 0x20000u
#define GSIZE 0x40000u

static int emu_round_leak;

static void emu_run(const struct tcase *tc, const struct tin *in, struct tout *out)
{
    static struct icpu cpu;
    struct icpu *c = &cpu;
    struct insn fx;
    memset(c, 0, sizeof *c);
    c->mxcsr = 0x1f80;
    memcpy(gmem_base + GFX, in->fx, FXSZ);
    fx = mk_op(0x1ae, 0, 1, 0, 1, GFX);
    if (!sse_exec(c, &fx)) abort();
    if (tc->flags & TC_SEPARATE_MMX) memcpy(c->mm, in->mm, sizeof c->mm);
    memcpy(c->r, in->gpr, sizeof c->r);
    c->r[R_ESP] = 0x8000;
    c->r[R_ESI] = GWIN + OPOFF + tc->mis;
    c->r[R_EDI] = GWIN + DIOFF + tc->mis2;
    c->eflags = in->eflags;
    memcpy(gmem_base + GWIN, in->mem, MEMW);
    struct insn ins = mk_insn(tc);
    out->fault = 0;
    if (sigsetjmp(emu_jb, 0) == 0) {
        if (!sse_exec(c, &ins)) out->fault = 1;
    } else {
        out->fault = c->exc == EXC_GP ? 2 : 3;
    }
    if (fegetround() != FE_TONEAREST) {
        emu_round_leak++;
        fesetround(FE_TONEAREST);
    }
    fx = mk_op(0x1ae, 0, 0, 0, 1, GFX);
    if (!sse_exec(c, &fx)) abort();
    memcpy(out->fx, gmem_base + GFX, FXSZ);
    memcpy(out->mm, c->mm, sizeof out->mm);
    memcpy(out->gpr, c->r, sizeof out->gpr);
    out->eflags = c->eflags;
    memcpy(out->mem, gmem_base + GWIN, MEMW);
}

static void hex(char *buf, size_t n, const uint8_t *p, int len)
{
    size_t o = 0;
    for (int k = len - 1; k >= 0 && o + 3 < n; k--) {
        o += (size_t)snprintf(buf + o, n - o, "%02x", p[k]);
        if (k && (k % 4) == 0 && o + 2 < n) buf[o++] = '_';
    }
    buf[o < n ? o : n - 1] = 0;
}

static int fx_ignored(int off)
{
    return off == 5 || (off >= 6 && off < 24) || (off >= 32 && off < 160 && (off - 32) % 16 >= 10);
}

enum { CMP_OK, CMP_SDM, CMP_BAD };

static uint32_t mem_mxcsr(const struct tcase *tc, const struct tin *in)
{
    const struct tdef *d = &defs[tc->def];
    uint32_t v = 0;
    if (d->special == SP_LDMXCSR) memcpy(&v, in->mem + OPOFF + tc->mis, 4);
    else if (d->special == SP_FXRSTOR) memcpy(&v, in->mem + OPOFF + tc->mis + 24, 4);
    return v;
}

static int compare(const struct tcase *tc, const struct tin *in, const struct tout *a, const struct tout *b, int verbose)
{
    const struct tdef *d = &defs[tc->def];
    int bad = 0, sep = tc->flags & TC_SEPARATE_MMX;
    char h1[80], h2[80], h3[80];
    uint32_t mx;
    memcpy(&mx, in->fx + 24, 4);
#define REPORT(...) do { if (verbose) { if (!bad) fprintf(stderr, "MISMATCH %s: mod=%u reg=%u rm=%u imm=0x%02x mis=%u mxcsr=%08x\n", d->name, tc->mod, tc->reg, tc->rm, tc->imm, tc->mis, mx); fprintf(stderr, "  " __VA_ARGS__); } bad = 1; } while (0)
    if (a->fault == 1 && b->fault == 1) return CMP_OK;
    if (sep && tc->mod != 3 && tc->mis && needs_align(d) && a->fault == 0) {
        if (b->fault == 2) return CMP_SDM;
        REPORT("misaligned operand should raise #GP, emu fault=%d\n", b->fault);
        return CMP_BAD;
    }
    if (sep && (mem_mxcsr(tc, in) & ~0xffffu) && a->fault == 0) {
        if (b->fault == 2) return CMP_SDM;
        REPORT("reserved MXCSR bits should raise #GP, emu fault=%d\n", b->fault);
        return CMP_BAD;
    }
    if (a->fault != b->fault) {
        REPORT("fault ref=%d emu=%d\n", a->fault, b->fault);
        return CMP_BAD;
    }
    if (a->fault) return CMP_OK;
    int skip_x87 = sep && mmx_class(d, tc);
    int loads_mx = d->special == SP_LDMXCSR || d->special == SP_FXRSTOR;
    for (int k = 0; k < 8; k++) {
        const uint8_t *x = a->fx + 160 + 16 * k, *y = b->fx + 160 + 16 * k;
        if (memcmp(x, y, 16)) {
            hex(h1, sizeof h1, in->fx + 160 + 16 * k, 16);
            hex(h2, sizeof h2, x, 16);
            hex(h3, sizeof h3, y, 16);
            REPORT("xmm%d in=%s ref=%s emu=%s\n", k, h1, h2, h3);
        }
    }
    if (!(sep && d->special == SP_FXRSTOR))
        for (int k = 0; k < 8; k++)
            if (a->mm[k] != b->mm[k])
                REPORT("mm%d in=%016llx ref=%016llx emu=%016llx\n", k, (unsigned long long)in->mm[k],
                       (unsigned long long)a->mm[k], (unsigned long long)b->mm[k]);
    for (int j = 0; j < 8 && !skip_x87; j++) {
        const uint8_t *x = a->fx + 32 + 16 * j, *y = b->fx + 32 + 16 * j;
        if (memcmp(x, y, 10)) {
            hex(h1, sizeof h1, in->fx + 32 + 16 * j, 10);
            hex(h2, sizeof h2, x, 10);
            hex(h3, sizeof h3, y, 10);
            REPORT("st%d in=%s ref=%s emu=%s\n", j, h1, h2, h3);
        }
    }
    for (int off = 0; off < 32; off++) {
        if (fx_ignored(off)) continue;
        uint8_t x = a->fx[off], y = b->fx[off];
        if (off == 24) { x &= 0xc0; y &= 0xc0; }
        if (sep && loads_mx && off == 24) { x &= 0x40; y &= 0x40; }
        if (sep && loads_mx && off == 25) { x &= 0xe0; y &= 0xe0; }
        if (skip_x87 && off == 3) { x &= 0xc7; y &= 0xc7; }
        if (skip_x87 && off == 4) continue;
        if (x != y) REPORT("fx[%d] ref=%02x emu=%02x (in %02x)\n", off, a->fx[off], b->fx[off], in->fx[off]);
    }
    static const int gl[] = { 0, 1, 2, 3, 5 };
    for (int k = 0; k < 5; k++)
        if (a->gpr[gl[k]] != b->gpr[gl[k]])
            REPORT("r%d in=%08x ref=%08x emu=%08x\n", gl[k], in->gpr[gl[k]], a->gpr[gl[k]], b->gpr[gl[k]]);
    if ((a->eflags ^ b->eflags) & F_ARITH)
        REPORT("eflags in=%03x ref=%03x emu=%03x\n", in->eflags & F_ARITH, a->eflags & F_ARITH, b->eflags & F_ARITH);
    for (int off = 0; off < MEMW; off++) {
        int rel = off - (OPOFF + tc->mis);
        uint8_t x = a->mem[off], y = b->mem[off];
        if (d->special == SP_FXSAVE && rel >= 0 && rel < 512) {
            if (rel >= FXSZ || fx_ignored(rel)) continue;
            if (rel == 24) { x &= 0xc0; y &= 0xc0; }
        }
        if (x != y) {
            REPORT("mem[%d] (op%+d) in=%02x ref=%02x emu=%02x\n", off, rel, in->mem[off], a->mem[off], b->mem[off]);
            break;
        }
    }
#undef REPORT
    return bad ? CMP_BAD : CMP_OK;
}

struct stats {
    long cases, faults, bad, align;
    int printed;
};

static struct stats st[NDEFS];

static void tally(const struct rec *r, const struct tout *emu)
{
    struct stats *s = &st[r->tc.def];
    s->cases++;
    int res = compare(&r->tc, &r->in, &r->out, emu, s->printed < 3);
    if (res == CMP_SDM) s->align++;
    else if (r->out.fault) s->faults++;
    if (res == CMP_BAD) {
        s->bad++;
        s->printed++;
    }
}

static int summary(const char *who)
{
    long cases = 0, bad = 0, faults = 0, align = 0;
    int badd = 0;
    for (int k = 0; k < NDEFS; k++) {
        cases += st[k].cases;
        bad += st[k].bad;
        faults += st[k].faults;
        align += st[k].align;
        if (st[k].bad) {
            badd++;
            fprintf(stderr, "  %-22s %ld/%ld mismatches\n", defs[k].name, st[k].bad, st[k].cases);
        }
    }
    fprintf(stderr, "[%s] %d encodings, %ld cases, %ld mismatches in %d encodings%s\n", who, NDEFS, cases, bad, badd,
            emu_round_leak ? ", HOST ROUNDING MODE LEAKED" : "");
    fprintf(stderr, "  (%ld cases fault identically on both; %ld #GPs the reference does not model - misaligned m128, reserved MXCSR bits - checked against SDM rules only)\n",
            faults, align);
    return bad || emu_round_leak;
}

static int expect(const char *what, uint64_t got, uint64_t want)
{
    if (got == want) return 0;
    fprintf(stderr, "  selftest %s: got %llx want %llx\n", what, (unsigned long long)got, (unsigned long long)want);
    return 1;
}

/* MMX/x87 aliasing as the SDM describes it; Rosetta keeps the files apart,
   so these expectations are hand-written rather than measured. */
static int selftest(void)
{
    static struct icpu cpu;
    struct icpu *c = &cpu;
    struct insn i;
    uint8_t *fx = gmem_base + GFX;
    int bad = 0;
    uint64_t q;
    memset(c, 0, sizeof *c);
    c->mxcsr = 0x1f80;
    c->fpu.top = 5;
    c->fpu.empty = 0xe0;
    for (int k = 0; k < 8; k++) c->fpu.st[k] = 1.5 + k;
    c->mm[1] = 0x0102030405060708ull;
    c->mm[2] = 0x1010101010101010ull;
    i = mk_op(0x1fc, 0, 1, 2, 0, 0);
    bad |= expect("paddb handled", (uint64_t)sse_exec(c, &i), 1);
    bad |= expect("paddb mm1", c->mm[1], 0x1112131415161718ull);
    bad |= expect("mmx sets top 0", c->fpu.top, 0);
    bad |= expect("mmx tags valid", c->fpu.empty, 0);
    i = mk_op(0x1ae, 0, 0, 0, 1, GFX);
    sse_exec(c, &i);
    memcpy(&q, fx + 32 + 16 * 1, 8);
    bad |= expect("fxsave mm1 mantissa", q, 0x1112131415161718ull);
    bad |= expect("fxsave mm1 exponent", (uint64_t)(fx[40 + 16] | fx[41 + 16] << 8), 0xffff);
    bad |= expect("fxsave untouched st0", (uint64_t)(fx[40] | fx[41] << 8), 0x3fff);
    bad |= expect("fxsave ftw", fx[4], 0xff);
    bad |= expect("fxsave top", (uint64_t)((fx[3] >> 3) & 7), 0);
    i = mk_op(0x177, 0, 0, 0, 0, 0);
    sse_exec(c, &i);
    bad |= expect("emms tags empty", c->fpu.empty, 0xff);
    bad |= expect("emms keeps top", c->fpu.top, 0);
    memset(fx, 0, 512);
    fx[3] = 2 << 3;
    fx[4] = 0x0f;
    q = 0x8877665544332211ull;
    memcpy(fx + 32 + 16 * 1, &q, 8);
    fx[40 + 16] = fx[41 + 16] = 0xff;
    double_to_f80(-2.25, fx + 32);
    i = mk_op(0x1ae, 0, 1, 0, 1, GFX);
    sse_exec(c, &i);
    bad |= expect("fxrstor top", c->fpu.top, 2);
    bad |= expect("fxrstor empty", c->fpu.empty, 0xf0);
    bad |= expect("fxrstor mm3 from slot1", c->mm[3], q);
    bad |= expect("fxrstor st0 value", (uint64_t)(c->fpu.st[2] == -2.25), 1);
    memset(fx + 32, 0xaa, 32);
    i = mk_op(0x1ae, 0, 0, 0, 1, GFX);
    sse_exec(c, &i);
    memcpy(&q, fx + 32 + 16, 8);
    bad |= expect("fxsave round-trips mmx slot", q, 0x8877665544332211ull);
    bad |= expect("fxsave round-trips mmx exponent", (uint64_t)(fx[40 + 16] | fx[41 + 16] << 8), 0xffff);
    uint8_t want[10];
    double_to_f80(-2.25, want);
    bad |= expect("fxsave round-trips st0", (uint64_t)memcmp(fx + 32, want, 10), 0);
    c->fpu.top = 4;
    c->fpu.empty = 0xf0;
    memset(gmem_base + GWIN, 0, 8);
    i = mk_op(0x12a, 0, 0, 0, 1, GWIN);
    sse_exec(c, &i);
    bad |= expect("cvtpi2ps m64 keeps top", c->fpu.top, 4);
    bad |= expect("cvtpi2ps m64 keeps tags", c->fpu.empty, 0xf0);
    i = mk_op(0x12a, 0, 0, 1, 0, 0);
    sse_exec(c, &i);
    bad |= expect("cvtpi2ps mm sets top", c->fpu.top, 0);
    bad |= expect("cvtpi2ps mm sets tags", c->fpu.empty, 0);
    c->fpu.top = 6;
    c->fpu.empty = 0xff;
    i = mk_op(0x17f, 0, 3, 0, 1, GWIN);
    sse_exec(c, &i);
    bad |= expect("movq m64,mm transitions", (uint64_t)c->fpu.top << 8 | c->fpu.empty, 0);
    i = mk_op(0x1d6, PFX_66, 1, 0, 1, GWIN + 1);
    bad |= expect("movq m64,xmm unaligned ok", (uint64_t)sse_exec(c, &i), 1);
    i = mk_op(0x1ae, 0, 2, 0, 1, GWIN);
    uint32_t badmx = 0x11f80;
    memcpy(gmem_base + GWIN, &badmx, 4);
    c->exc = 0;
    if (sigsetjmp(emu_jb, 0) == 0) sse_exec(c, &i);
    bad |= expect("ldmxcsr reserved bit #GP", (uint64_t)c->exc, EXC_GP);
    i = mk_op(0x1fc, PFX_66, 0, 0, 1, GWIN + 8);
    c->exc = 0;
    if (sigsetjmp(emu_jb, 0) == 0) sse_exec(c, &i);
    bad |= expect("paddb xmm,m128 misaligned #GP", (uint64_t)c->exc, EXC_GP);
    i = mk_op(0x1fc, PFX_66 | PFX_LOCK, 0, 0, 0, 0);
    bad |= expect("lock prefix #UD", (uint64_t)sse_exec(c, &i), 0);
    fprintf(stderr, "[selftest] MMX/x87 aliasing, fault and prefix rules: %s\n", bad ? "FAILED" : "ok");
    return bad;
}

static int replay(void)
{
    static struct rec r;
    struct tout emu;
    long n = 0;
    while (fread(&r, sizeof r, 1, stdin) == 1) {
        if (r.tc.magic != REC_MAGIC || r.tc.def >= NDEFS) {
            fprintf(stderr, "bad record %ld\n", n);
            return 2;
        }
        emu_run(&r.tc, &r.in, &emu);
        tally(&r, &emu);
        n++;
    }
    if (!n) {
        fprintf(stderr, "no records\n");
        return 2;
    }
#if defined(__aarch64__)
    return summary("arm64 replay of the reference stream");
#else
    return summary("replay");
#endif
}

static int separate_mmx;

static uint64_t rs = 0x243f6a8885a308d3ull;

static uint64_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return rs;
}

static unsigned rn(unsigned n) { return (unsigned)(rnd() % n); }

static const uint32_t f32_sp[] = {
    0x00000000, 0x80000000, 0x7f800000, 0xff800000, 0x7fc00000, 0xffc00000, 0x7fc12345, 0xffd00001,
    0x7f800001, 0xff812345, 0x7fbfffff, 0x00000001, 0x80000001, 0x007fffff, 0x807fffff, 0x00400000,
    0x00800000, 0x80800000, 0x00800001, 0x7f7fffff, 0xff7fffff, 0x3f800000, 0xbf800000, 0x3f000000,
    0x3fc00000, 0x40200000, 0xc0200000, 0x40600000, 0x3eaaaaab, 0x4f000000, 0xcf000000, 0x4effffff,
    0xceffffff, 0xcf000001, 0x4f800000, 0x5f000000, 0x7e800000, 0x01000000, 0x0c000000, 0x34000000,
    0x33800000, 0x1f800000, 0x20000000, 0x3f7fffff, 0xbf000000, 0x3effffff, 0x4b000000, 0x4b7fffff,
};

static const uint64_t f64_sp[] = {
    0x0000000000000000ull, 0x8000000000000000ull, 0x7ff0000000000000ull, 0xfff0000000000000ull,
    0x7ff8000000000000ull, 0xfff8000000000000ull, 0x7ff8000012345678ull, 0x7ff0000000000001ull,
    0xfff4000000000000ull, 0x0000000000000001ull, 0x800fffffffffffffull, 0x0010000000000000ull,
    0x8010000000000000ull, 0x7fefffffffffffffull, 0xffefffffffffffffull, 0x3ff0000000000000ull,
    0xbff0000000000000ull, 0x3fe0000000000000ull, 0x3ff8000000000000ull, 0x4004000000000000ull,
    0x41dfffffffe00000ull, 0x41dfffffffc00000ull, 0x41dfffffffd9999aull, 0x41e0000000000000ull,
    0xc1e0000000000000ull, 0xc1e0000000100000ull, 0xc1e00000001fffffull, 0xc1e0000000200000ull,
    0x41f0000000000000ull, 0x3810000000000000ull, 0x380fffffffffffffull, 0x380ffffff0000000ull,
    0x380fffffe0000000ull, 0x380ffffff8000000ull, 0x36a0000000000000ull, 0x3690000000000000ull,
    0x47efffffe0000000ull, 0x47efffffefffffffull, 0x47effffff0000000ull, 0x47f0000000000000ull,
    0x3fefffffffffffffull, 0x4330000000000000ull, 0x2000000000000000ull, 0x1ff0000000000000ull,
    0x3670000000000000ull, 0x37a0000000000000ull,
};

#define NSP32 (sizeof f32_sp / sizeof f32_sp[0])
#define NSP64 (sizeof f64_sp / sizeof f64_sp[0])

static uint32_t pool32[4];
static uint64_t pool64[4];

static uint32_t gen_f32(void)
{
    uint32_t s = rn(2) << 31, m = (uint32_t)rnd() & 0x7fffff;
    switch (rn(10)) {
    case 0: case 1: return f32_sp[rn(NSP32)];
    case 2: return (uint32_t)rnd();
    case 3: case 4: return s | ((103 + rn(49)) << 23) | m;
    case 5: return s | ((56 + rn(16)) << 23) | m;
    case 6: return s | (rn(4) << 23) | (rn(2) ? m : m & 0x7ff000);
    case 7: {
        float f = (float)((int32_t)rn(2000001) - 1000000) / (rn(2) ? 1.0f : 2.0f);
        uint32_t u;
        memcpy(&u, &f, 4);
        return u;
    }
    case 8: return s | ((150 + rn(105)) << 23) | (rn(2) ? m : m & 0x7fff00);
    default: return pool32[rn(4)] ^ (rn(4) ? 0 : 0x80000000u);
    }
}

static uint64_t gen_f64(void)
{
    uint64_t s = (uint64_t)rn(2) << 63, m = rnd() & 0x000fffffffffffffull;
    switch (rn(10)) {
    case 0: case 1: return f64_sp[rn(NSP64)];
    case 2: return rnd();
    case 3: case 4: return s | ((uint64_t)(1023 - 30 + rn(61)) << 52) | m;
    case 5: return s | ((uint64_t)(500 + rn(24)) << 52) | m;
    case 6: return s | ((uint64_t)rn(4) << 52) | (rn(2) ? m : m & 0x000ffffff0000000ull);
    case 7: {
        double f = (double)((int64_t)(rnd() % 8000000001ull) - 4000000000ll) / (rn(2) ? 1.0 : 2.0);
        uint64_t u;
        memcpy(&u, &f, 8);
        return u;
    }
    case 8:
        if (rn(2)) return s | 0x380fffffc0000000ull | (rnd() & 0x3fffffffull);
        return s | ((uint64_t)(0x380 - 40 + rn(80)) << 52) | (rn(2) ? m : m & 0x000fffffe0000000ull);
    default: return pool64[rn(4)] ^ (rn(4) ? 0 : 0x8000000000000000ull);
    }
}

static void gen_vec(uint8_t *p, int n)
{
    for (int off = 0; off < n; off += 16) {
        int len = n - off < 16 ? n - off : 16;
        uint8_t t[16];
        switch (rn(8)) {
        case 0:
            for (int k = 0; k < 16; k++) t[k] = (uint8_t)rnd();
            break;
        case 1: case 2:
            for (int k = 0; k < 4; k++) { uint32_t u = gen_f32(); memcpy(t + 4 * k, &u, 4); }
            break;
        case 3: case 4:
            for (int k = 0; k < 2; k++) { uint64_t u = gen_f64(); memcpy(t + 8 * k, &u, 8); }
            break;
        case 5: {
            static const uint16_t w[] = { 0, 1, 0xffff, 0x7fff, 0x8000, 0x7f, 0x80, 0xff, 0x100, 0x8001, 0x4000, 0xc000 };
            for (int k = 0; k < 8; k++) {
                uint16_t x = rn(2) ? w[rn(12)] : (uint16_t)rnd();
                memcpy(t + 2 * k, &x, 2);
            }
            break;
        }
        case 6: {
            static const uint8_t bb[] = { 0, 1, 0x7f, 0x80, 0xff, 0xfe, 0x81, 0x40 };
            for (int k = 0; k < 16; k++) t[k] = rn(2) ? bb[rn(8)] : (uint8_t)rnd();
            break;
        }
        default: {
            uint64_t q0 = rn(3) ? rn(80) : rnd(), q1 = rn(2) ? rn(80) : rnd();
            memcpy(t, &q0, 8);
            memcpy(t + 8, &q1, 8);
            break;
        }
        }
        memcpy(p + off, t, (size_t)len);
    }
}

static uint32_t gen_gpr(void)
{
    static const uint32_t sp[] = { 0, 1, 0xffffffffu, 0x80000000u, 0x7fffffffu, 0xffff, 0x8000, 0x7fff, 2, 3 };
    switch (rn(3)) {
    case 0: return sp[rn(10)];
    case 1: return (uint32_t)(int32_t)((int)rn(200001) - 100000);
    default: return (uint32_t)rnd();
    }
}

static void gen_fx(uint8_t *fx, int any_mxcsr, int mmx_slots)
{
    memset(fx, 0, FXSZ);
    unsigned top = rn(8);
    uint16_t cw = 0x037f, sw = (uint16_t)((rnd() & 0x4700) | (top << 11));
    uint32_t mx = 0x1f80 | (rn(2) ? rn(4) << 13 : 0) | (rn(4) ? 0 : 0x40) | (rn(4) ? 0 : 0x8000) | (uint32_t)(rnd() & 0x3f);
    if (any_mxcsr) mx = (uint32_t)rnd() & 0xffff;
    memcpy(fx, &cw, 2);
    memcpy(fx + 2, &sw, 2);
    fx[4] = (uint8_t)rnd();
    memcpy(fx + 24, &mx, 4);
    uint32_t mask = 0xffff;
    memcpy(fx + 28, &mask, 4);
    for (int j = 0; j < 8; j++) {
        uint8_t *slot = fx + 32 + 16 * j;
        if (mmx_slots && rn(2)) {
            uint64_t m = rnd();
            memcpy(slot, &m, 8);
            slot[8] = slot[9] = 0xff;
        } else {
            uint64_t u;
            double v;
            do u = gen_f64(); while ((u & 0x7ff0000000000000ull) == 0x7ff0000000000000ull);
            memcpy(&v, &u, 8);
            double_to_f80(v, slot);
        }
    }
    gen_vec(fx + 160, 128);
}

static uint8_t *mm_bytes(const struct tcase *tc, struct tin *in, int k)
{
    if (tc->flags & TC_SEPARATE_MMX) return (uint8_t *)&in->mm[k];
    unsigned top = (unsigned)(in->fx[3] >> 3) & 7;
    return in->fx + 32 + 16 * (int)((k - top) & 7);
}

static void inject_equal(const struct tcase *tc, const struct tdef *d, struct tin *in)
{
    uint8_t *dst, *src;
    int n;
    if (d->regk == K_G || tc->has_modrm == 0) return;
    if (d->regk == K_M) { dst = mm_bytes(tc, in, tc->reg); n = 8; }
    else { dst = in->fx + 160 + 16 * tc->reg; n = 16; }
    if (tc->mod != 3) src = in->mem + OPOFF + tc->mis;
    else if (d->rmk == K_M) src = mm_bytes(tc, in, tc->rm);
    else if (d->rmk == K_X) src = in->fx + 160 + 16 * tc->rm;
    else return;
    int lane = rn(2) ? 4 : 8;
    for (int off = 0; off < n; off += lane) {
        if (rn(2)) continue;
        if (rn(2)) memcpy(dst + off, src + off, (size_t)lane);
        else memcpy(src + off, dst + off, (size_t)lane);
        if (!rn(4)) dst[off + lane - 1] ^= 0x80;
    }
}

static int fp_lane_op(const struct tdef *d)
{
    unsigned b = d->op & 0xff;
    if (d->op >> 8 != 1) return 0;
    return b == 0x51 || (b >= 0x58 && b <= 0x5f && b != 0x5b) || b == 0xc2 || b == 0x2e || b == 0x2f;
}

static void inject_edge(const struct tcase *tc, const struct tdef *d, struct tin *in)
{
    uint8_t *dst = in->fx + 160 + 16 * tc->reg, *src;
    if (tc->mod != 3) src = in->mem + OPOFF + tc->mis;
    else src = in->fx + 160 + 16 * tc->rm;
    int dbl = d->pfx & (PFX_66 | PFX_F2);
    int mode = (int)rn(3);
    for (int off = 0; off < 16; off += dbl ? 8 : 4) {
        int steps = (int)rn(7) - 3;
        if (dbl) {
            double x, y;
            memcpy(&x, dst + off, 8);
            if (!isfinite(x) || x == 0) continue;
            y = mode == 0 ? 0x1p-1022 / x : mode == 1 ? x * 0x1p1022 : -x;
            if (!isfinite(y)) continue;
            for (int s = 0; s < (steps < 0 ? -steps : steps); s++) y = nextafter(y, steps < 0 ? 0.0 : INFINITY);
            if (mode == 2 && rn(2)) y = nextafter(y, rn(2) ? INFINITY : -INFINITY);
            memcpy(src + off, &y, 8);
        } else {
            float x, y;
            memcpy(&x, dst + off, 4);
            if (!isfinite(x) || x == 0) continue;
            y = mode == 0 ? (float)(0x1p-126 / (double)x) : mode == 1 ? (float)((double)x * 0x1p126) : -x;
            if (!isfinite(y)) continue;
            for (int s = 0; s < (steps < 0 ? -steps : steps); s++) y = nextafterf(y, steps < 0 ? 0.0f : INFINITY);
            if (mode == 2 && rn(2)) y = nextafterf(y, rn(2) ? INFINITY : -INFINITY);
            memcpy(src + off, &y, 4);
        }
    }
}

static void gen_input(const struct tcase *tc, struct tin *in)
{
    const struct tdef *d = &defs[tc->def];
    int sep = tc->flags & TC_SEPARATE_MMX;
    for (int k = 0; k < 4; k++) {
        pool32[k] = f32_sp[rn(NSP32)];
        pool64[k] = f64_sp[rn(NSP64)];
        if (rn(2)) {
            pool32[k] = (uint32_t)((103 + rn(49)) << 23) | ((uint32_t)rnd() & 0x7fffff);
            pool64[k] = ((uint64_t)(1000 + rn(48)) << 52) | (rnd() & 0x000fffffffffffffull);
        }
    }
    gen_fx(in->fx, 0, !sep);
    if (sep) {
        gen_vec((uint8_t *)in->mm, 64);
    } else {
        for (int k = 0; k < 8; k++) memcpy(&in->mm[k], mm_bytes(tc, in, k), 8);
    }
    for (int k = 0; k < 8; k++) in->gpr[k] = gen_gpr();
    in->eflags = 0x202 | ((uint32_t)rnd() & F_ARITH);
    gen_vec(in->mem, MEMW);
    if (!rn(4)) inject_equal(tc, d, in);
    else if (fp_lane_op(d) && !rn(3)) inject_edge(tc, d, in);
    uint8_t *op = in->mem + OPOFF + tc->mis;
    if (d->special == SP_FXRSTOR) {
        gen_fx(op, 1, 1);
        if (!rn(16)) op[24 + 2 + rn(2)] |= (uint8_t)(1u << rn(8));
    } else if (d->special == SP_LDMXCSR) {
        uint32_t v = (uint32_t)rnd() & 0xffff;
        if (!rn(16)) v |= 1u << (16 + rn(16));
        memcpy(op, &v, 4);
    }
}

#ifdef __x86_64__

struct refctx {
    uint8_t fxin[512];
    uint8_t fxout[512];
    uint8_t fxhost[512];
    uint64_t gpr[8];
    uint64_t flags;
    uint64_t code;
    uint64_t mmin[8];
    uint64_t mmout[8];
} __attribute__((aligned(64)));

_Static_assert(__builtin_offsetof(struct refctx, gpr) == 1536, "refctx layout");
_Static_assert(__builtin_offsetof(struct refctx, flags) == 1600, "refctx layout");
_Static_assert(__builtin_offsetof(struct refctx, code) == 1608, "refctx layout");
_Static_assert(__builtin_offsetof(struct refctx, mmin) == 1616, "refctx layout");
_Static_assert(__builtin_offsetof(struct refctx, mmout) == 1680, "refctx layout");

#define MMLOAD                                                                                     \
    "  movq 1616(%r15), %mm0\n  movq 1624(%r15), %mm1\n  movq 1632(%r15), %mm2\n"                  \
    "  movq 1640(%r15), %mm3\n  movq 1648(%r15), %mm4\n  movq 1656(%r15), %mm5\n"                  \
    "  movq 1664(%r15), %mm6\n  movq 1672(%r15), %mm7\n"
#define MMSTORE                                                                                    \
    "  movq %mm0, 1680(%r15)\n  movq %mm1, 1688(%r15)\n  movq %mm2, 1696(%r15)\n"                  \
    "  movq %mm3, 1704(%r15)\n  movq %mm4, 1712(%r15)\n  movq %mm5, 1720(%r15)\n"                  \
    "  movq %mm6, 1728(%r15)\n  movq %mm7, 1736(%r15)\n"
#define TRAMP(name, pre, post)                                                                     \
    __asm__(".text\n.globl _" name "\n.p2align 4\n_" name ":\n"                                    \
            "  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n" \
            "  subq $8, %rsp\n  movq %rdi, %r15\n  fxsave 1024(%r15)\n  fxrstor 0(%r15)\n" pre      \
            "  movq 1608(%r15), %r14\n  pushq 1600(%r15)\n  popfq\n"                              \
            "  movq 1536(%r15), %rax\n  movq 1544(%r15), %rcx\n  movq 1552(%r15), %rdx\n"          \
            "  movq 1560(%r15), %rbx\n  movq 1576(%r15), %rbp\n  movq 1584(%r15), %rsi\n"          \
            "  movq 1592(%r15), %rdi\n  callq *%r14\n  pushfq\n  popq 1600(%r15)\n"                \
            "  movq %rax, 1536(%r15)\n  movq %rcx, 1544(%r15)\n  movq %rdx, 1552(%r15)\n"          \
            "  movq %rbx, 1560(%r15)\n  movq %rbp, 1576(%r15)\n" post                              \
            "  fxsave 512(%r15)\n  fxrstor 1024(%r15)\n  addq $8, %rsp\n"                          \
            "  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n  retq\n")

void ref_tramp(struct refctx *ctx);
void ref_tramp_mm(struct refctx *ctx);
TRAMP("ref_tramp", "", "");
TRAMP("ref_tramp_mm", MMLOAD, MMSTORE);

static struct refctx ctx;
static uint8_t refwin[MEMW + 64] __attribute__((aligned(64)));
static sigjmp_buf ref_jb;
static volatile sig_atomic_t in_ref;
static uint8_t *jit;
static size_t jit_used, jit_cap;

static void on_signal(int sig, siginfo_t *si, void *uc)
{
    (void)uc;
    uint8_t *a = si->si_addr;
    if (!in_ref && a >= jit && a < jit + jit_cap) {
        uint8_t *pg = jit + (((size_t)(a - jit)) & ~(size_t)0xfff);
        if (mprotect(pg, 0x1000, PROT_READ | PROT_WRITE | PROT_EXEC) == 0) return;
    }
    if (!in_ref) {
        signal(sig, SIG_DFL);
        raise(sig);
        return;
    }
    in_ref = 0;
    siglongjmp(ref_jb, sig);
}

static uint8_t *emit_bytes(unsigned map, unsigned b, uint8_t pfx, int has_modrm, uint8_t modrm, int has_imm, uint8_t imm)
{
    if (jit_used + 32 > jit_cap) {
        fprintf(stderr, "jit full\n");
        exit(2);
    }
    uint8_t *p = jit + jit_used, *q = p;
    if (pfx & PFX_66) *q++ = 0x66;
    if (pfx & PFX_F2) *q++ = 0xf2;
    if (pfx & PFX_F3) *q++ = 0xf3;
    *q++ = 0x0f;
    if (map == 2) *q++ = 0x38;
    if (map == 3) *q++ = 0x3a;
    *q++ = (uint8_t)b;
    if (has_modrm) *q++ = modrm;
    if (has_imm) *q++ = imm;
    *q++ = 0xc3;
    jit_used += 32;
    return p;
}

static uint8_t *emit(const struct tcase *tc)
{
    return emit_bytes(tc->op >> 8, tc->op & 0xff, tc->pfx, tc->has_modrm,
                      (uint8_t)(tc->mod << 6 | tc->reg << 3 | tc->rm), defs[tc->def].imm, tc->imm);
}

static void ref_run(const struct tcase *tc, const struct tin *in, struct tout *out, uint8_t *code)
{
    int sep = tc->flags & TC_SEPARATE_MMX;
    memset(ctx.fxin, 0, sizeof ctx.fxin);
    memcpy(ctx.fxin, in->fx, FXSZ);
    memset(ctx.fxout, 0, sizeof ctx.fxout);
    memcpy(ctx.mmin, in->mm, sizeof ctx.mmin);
    memcpy(refwin, in->mem, MEMW);
    for (int k = 0; k < 8; k++) ctx.gpr[k] = in->gpr[k];
    ctx.gpr[R_ESI] = (uint64_t)(uintptr_t)(refwin + OPOFF + tc->mis);
    ctx.gpr[R_EDI] = (uint64_t)(uintptr_t)(refwin + DIOFF + tc->mis2);
    ctx.flags = in->eflags;
    ctx.code = (uint64_t)(uintptr_t)code;
    int sig = sigsetjmp(ref_jb, 1);
    if (sig == 0) {
        in_ref = 1;
        if (sep) ref_tramp_mm(&ctx);
        else ref_tramp(&ctx);
        in_ref = 0;
        out->fault = 0;
    } else {
        __asm__ volatile("fxrstor %0" : : "m"(ctx.fxhost));
        out->fault = sig == SIGILL ? 1 : (sig == SIGSEGV || sig == SIGBUS) ? 2 : sig == SIGALRM ? 4 : 3;
    }
    memcpy(out->fx, ctx.fxout, FXSZ);
    if (sep) {
        memcpy(out->mm, ctx.mmout, sizeof out->mm);
    } else {
        unsigned top = (unsigned)(ctx.fxout[3] >> 3) & 7;
        for (int k = 0; k < 8; k++) memcpy(&out->mm[k], ctx.fxout + 32 + 16 * ((k - top) & 7), 8);
    }
    for (int k = 0; k < 8; k++) out->gpr[k] = (uint32_t)ctx.gpr[k];
    out->eflags = (uint32_t)ctx.flags;
    memcpy(out->mem, refwin, MEMW);
}

static int detect_separate_mmx(void)
{
    static uint8_t img[512] __attribute__((aligned(16)));
    uint64_t v = 0, want = 0x8123456789abcdefull;
    __asm__ volatile("fxsave %0" : "=m"(img));
    img[2] = 0;
    img[3] = 0;
    img[4] = 0xff;
    memcpy(img + 32, &want, 8);
    img[40] = 0x00;
    img[41] = 0x40;
    __asm__ volatile("fxrstor %1\n\tmovq %%mm0, %0\n\temms" : "=m"(v) : "m"(img));
    return v != want;
}

#endif

static unsigned pick_reg(int kind)
{
    static const unsigned g[] = { 0, 1, 2, 3, 5 };
    return kind == K_G ? g[rn(5)] : rn(8);
}

static void pick_variant(int di, int v, struct tcase *tc)
{
    const struct tdef *d = &defs[di];
    memset(tc, 0, sizeof *tc);
    tc->magic = REC_MAGIC;
    tc->def = (uint16_t)di;
    tc->op = d->op;
    tc->pfx = d->pfx;
    tc->flags = separate_mmx ? TC_SEPARATE_MMX : 0;
    tc->has_modrm = d->forms != FNONE;
    int mem = d->forms == FM || (d->forms == FRM && (v & 1));
    if (tc->has_modrm) {
        tc->mod = mem ? 0 : 3;
        tc->reg = (uint8_t)(d->regfix >= 0 ? (unsigned)d->regfix : pick_reg(d->regk));
        tc->rm = (uint8_t)(mem ? 6 : pick_reg(d->rmk));
    }
    if (d->imm) {
        unsigned b = d->op & 0xff;
        if ((d->op >> 8) == 1 && b >= 0x71 && b <= 0x73) tc->imm = (uint8_t)(rn(3) ? rn(72) : rn(256));
        else if (d->op == 0x30f) tc->imm = (uint8_t)(rn(4) ? rn(40) : rn(256));
        else if (d->op == 0x1c2 && (d->pfx & (PFX_F2 | PFX_F3))) tc->imm = (uint8_t)(rn(256) & 0xe7);
        else tc->imm = (uint8_t)rn(256);
    }
    tc->mis = (uint8_t)(mem && v % 6 == 5 ? 1 + rn(15) : 0);
    tc->mis2 = (uint8_t)rn(16);
}

struct digest {
    uint64_t hash;
    long cases;
};

static struct digest digests[NDEFS];

static uint64_t fnv64(uint64_t h, const void *bytes, size_t n)
{
    const uint8_t *p = bytes;
    for (size_t k = 0; k < n; k++) h = (h ^ p[k]) * 1099511628211ull;
    return h;
}

static size_t canon(const struct tcase *tc, const struct tin *in, const struct tout *o, int reference, uint8_t *buf)
{
    const struct tdef *d = &defs[tc->def];
    int sep = tc->flags & TC_SEPARATE_MMX;
    size_t n = 0;
    int32_t fault = o->fault;
    if (reference && fault == 0 && sep &&
        ((tc->mod != 3 && tc->mis && needs_align(d)) || (mem_mxcsr(tc, in) & ~0xffffu)))
        fault = 2;
    memcpy(buf, &fault, 4);
    n = 4;
    if (fault) return n;
    int skip_x87 = sep && mmx_class(d, tc);
    int loads_mx = d->special == SP_LDMXCSR || d->special == SP_FXRSTOR;
    memcpy(buf + n, o->fx + 160, 128);
    n += 128;
    if (!(sep && d->special == SP_FXRSTOR)) {
        memcpy(buf + n, o->mm, 64);
        n += 64;
    }
    for (int j = 0; j < 8 && !skip_x87; j++) {
        memcpy(buf + n, o->fx + 32 + 16 * j, 10);
        n += 10;
    }
    for (int off = 0; off < 32; off++) {
        if (fx_ignored(off)) continue;
        uint8_t x = o->fx[off];
        if (off == 24) x &= 0xc0;
        if (sep && loads_mx && off == 24) x &= 0x40;
        if (sep && loads_mx && off == 25) x &= 0xe0;
        if (skip_x87 && off == 3) x &= 0xc7;
        if (skip_x87 && off == 4) continue;
        buf[n++] = x;
    }
    static const int gl[] = { 0, 1, 2, 3, 5 };
    for (int k = 0; k < 5; k++) {
        memcpy(buf + n, &o->gpr[gl[k]], 4);
        n += 4;
    }
    uint32_t flags = o->eflags & F_ARITH;
    memcpy(buf + n, &flags, 4);
    n += 4;
    for (int off = 0; off < MEMW; off++) {
        int rel = off - (OPOFF + tc->mis);
        uint8_t x = o->mem[off];
        if (d->special == SP_FXSAVE && rel >= 0 && rel < 512) {
            if (rel >= FXSZ || fx_ignored(rel)) continue;
            if (rel == 24) x &= 0xc0;
        }
        buf[n++] = x;
    }
    return n;
}

static uint64_t canon_hash(const struct tcase *tc, const struct tin *in, const struct tout *o, int reference)
{
    static uint8_t buf[4096];
    size_t n = canon(tc, in, o, reference, buf);
    return fnv64(1469598103934665603ull, buf, n);
}

static void digest_add(int def, uint64_t h)
{
    if (!digests[def].cases) digests[def].hash = 1469598103934665603ull;
    digests[def].hash = fnv64(digests[def].hash, &h, 8);
    digests[def].cases++;
}

static uint64_t rcp_digest[3];
static char decode_bits[8192];
static long decode_count;

static int decode_hint(unsigned map, unsigned b)
{
    return map == 1 && (b == 0x0d || b == 0x18);
}

static int variant_count(const struct tdef *d)
{
    return d->imm ? 96 : 24;
}

static long iteration_count(const struct tdef *d, long scale)
{
    long iters = (d->imm ? 48 : 192) * scale;
    if (d->special == SP_FXSAVE || d->special == SP_FXRSTOR) iters /= 4;
    return iters;
}

static uint32_t emu_unary(uint16_t op, uint8_t pfx, uint32_t a, uint32_t mx)
{
    static struct icpu c;
    struct insn i = mk_op(op, pfx, 0, 1, 0, 0);
    c.mxcsr = mx;
    c.xmm[1].d[0] = a;
    sse_exec(&c, &i);
    return c.xmm[0].d[0];
}

#ifdef __x86_64__
static void ref_run(const struct tcase *tc, const struct tin *in, struct tout *out, uint8_t *code);
static uint8_t *emit_bytes(unsigned map, unsigned b, uint8_t pfx, int has_modrm, uint8_t modrm, int has_imm, uint8_t imm);
#endif

static int sweep_decode(const char *stored)
{
    static struct rec r;
    struct tout emu;
    long n = 0, accepted_bad = 0, rejected_ok = 0, hints = 0;
    static const uint8_t pf[4] = { 0, PFX_66, PFX_F3, PFX_F2 };
    int show = getenv("SSE_SHOW_REJECTED") != NULL;
    for (unsigned map = 1; map <= 3; map++) {
        for (unsigned b = 0; b < 256; b++) {
            if (map != 1 && b >= 0x80) continue;
            if (map == 1 && !((b >= 0x10 && b <= 0x17) || (b >= 0x28 && b <= 0x2f) || (b >= 0x50 && b <= 0x7f) ||
                              (b >= 0xc2 && b <= 0xc6) || b >= 0xd0 || b == 0x0d || b == 0x18 || b == 0xae))
                continue;
            int grp = map == 1 && (b == 0x71 || b == 0x72 || b == 0x73 || b == 0x18 || b == 0xae || b == 0x0d);
            int imm = map == 3 || (map == 1 && ((b >= 0x70 && b <= 0x73) || (b >= 0xc2 && b <= 0xc6)));
            for (int p = 0; p < 4; p++) {
                if (map == 1 && b == 0xae && (pf[p] & (PFX_F2 | PFX_F3))) continue;
                for (int form = 0; form < 2; form++) {
                    for (unsigned g = 0; g < 8; g++) {
                        if (!grp && g != 0 && g != 5) continue;
                        if (map == 1 && b == 0xae && form == 1 && g >= 4 && g <= 6) continue;
                        memset(&r.tc, 0, sizeof r.tc);
                        r.tc.magic = REC_MAGIC;
                        r.tc.flags = separate_mmx ? TC_SEPARATE_MMX : 0;
                        r.tc.op = (uint16_t)(map << 8 | b);
                        r.tc.pfx = pf[p];
                        r.tc.has_modrm = !(map == 1 && b == 0x77);
                        r.tc.mod = form ? 0 : 3;
                        r.tc.reg = (uint8_t)(grp ? g : g == 5 ? 5 : 1);
                        r.tc.rm = form ? 6 : 2;
                        r.tc.imm = 3;
                        gen_input(&r.tc, &r.in);
                        memset(r.in.mem + OPOFF, 0, 64);
                        uint32_t mx = 0x1f80;
                        memcpy(r.in.fx + 24, &mx, 4);
                        int ref_ok;
                        if (stored) {
                            if (!stored[n]) {
                                fprintf(stderr, "stored decode sweep is shorter than this build's\n");
                                return 1;
                            }
                            ref_ok = stored[n] == '1';
                        } else {
#ifdef __x86_64__
                            struct tout ref;
                            uint8_t *code = emit_bytes(map, b, pf[p], r.tc.has_modrm,
                                                       (uint8_t)(r.tc.mod << 6 | r.tc.reg << 3 | r.tc.rm), imm, r.tc.imm);
                            alarm(10);
                            ref_run(&r.tc, &r.in, &ref, code);
                            ref_ok = ref.fault != 1;
                            if (decode_count < (long)sizeof decode_bits - 1) decode_bits[decode_count++] = ref_ok ? '1' : '0';
#else
                            (void)imm;
                            ref_ok = 1;
#endif
                        }
                        emu_run(&r.tc, &r.in, &emu);
                        n++;
                        int emu_ok = emu.fault != 1;
                        if (emu_ok && !ref_ok) {
                            if (decode_hint(map, b)) {
                                hints++;
                            } else {
                                accepted_bad++;
                                fprintf(stderr, "  emu accepts, ref #UD: map%u %02x pfx=%x mod=%u reg=%u\n", map, b, pf[p], r.tc.mod, r.tc.reg);
                            }
                        } else if (!emu_ok && ref_ok) {
                            rejected_ok++;
                            if (show) fprintf(stderr, "  emu #UD, ref runs: map%u %02x pfx=%x mod=%u reg=%u\n", map, b, pf[p], r.tc.mod, r.tc.reg);
                        }
                    }
                }
            }
        }
    }
#ifdef __x86_64__
    alarm(0);
#endif
    if (stored && stored[n]) {
        fprintf(stderr, "stored decode sweep is longer than this build's\n");
        return 1;
    }
    fprintf(stderr, "[decode sweep%s] %ld encodings: %ld accepted by emu but #UD on the reference (plus %ld 0F 0D/0F 18 hint-NOP forms the reference rejects), "
            "%ld rejected by emu but run by the reference (SSE4+ etc.; SSE_SHOW_REJECTED=1 lists them)\n",
            stored ? " against the recorded reference" : "", n, accepted_bad, hints, rejected_ok);
    return accepted_bad != 0;
}

static int check_rcp(const uint64_t want[3])
{
    static const uint32_t mxs[] = { 0x1f80, 0x9fc0, 0x7f80 };
    int bad = 0;
    long n = 0;
    for (int m = 0; m < 3; m++) {
        uint64_t h = 1469598103934665603ull;
        for (uint64_t u = (uint64_t)m; u <= 0xffffffffull; u += 0x7ff) {
            uint32_t a = (uint32_t)u;
            uint32_t g1 = emu_unary(0x153, PFX_F3, a, mxs[m]), g2 = emu_unary(0x152, PFX_F3, a, mxs[m]);
            h = fnv64(h, &g1, 4);
            h = fnv64(h, &g2, 4);
            n += 2;
        }
        if (h != want[m]) {
            fprintf(stderr, "  rcp/rsqrt results with mxcsr %04x differ from the recorded reference\n", mxs[m]);
            bad = 1;
        }
    }
    fprintf(stderr, "[rcp/rsqrt sweep against the recorded reference] %ld inputs, %s\n", n, bad ? "MISMATCH" : "0 mismatches");
    return bad;
}

static int check_digest(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) {
        perror(path);
        return 2;
    }
    int version = 0, sep = 0;
    long scale = 0;
    if (fscanf(f, "sse-digest %d separate_mmx=%d scale=%ld\n", &version, &sep, &scale) != 3 || version != 1) {
        fprintf(stderr, "%s is not an sse digest file\n", path);
        return 2;
    }
    separate_mmx = sep;
    static struct digest want[NDEFS];
    for (int k = 0; k < NDEFS; k++) {
        int index;
        unsigned long long hash;
        char name[64];
        if (fscanf(f, "def %d %llx %ld %63[^\n]\n", &index, &hash, &want[k].cases, name) != 4 || index != k ||
            strcmp(name, defs[k].name)) {
            fprintf(stderr, "digest entry %d does not match this build's encoding table\n", k);
            return 2;
        }
        want[k].hash = hash;
    }
    uint64_t rcp[3];
    for (int m = 0; m < 3; m++) {
        int index;
        unsigned long long hash;
        if (fscanf(f, "rcp %d %llx\n", &index, &hash) != 2 || index != m) return 2;
        rcp[m] = hash;
    }
    static char stored[8192];
    long count;
    if (fscanf(f, "decode %ld %8191s", &count, stored) != 2) return 2;
    fclose(f);

    static struct rec r;
    struct tout emu;
    long cases = 0, bad = 0;
    for (int di = 0; di < NDEFS; di++) {
        const struct tdef *d = &defs[di];
        long iters = iteration_count(d, scale);
        for (int v = 0; v < variant_count(d); v++) {
            pick_variant(di, v, &r.tc);
            long n = r.tc.mis && needs_align(d) ? 4 : iters;
            for (long it = 0; it < n; it++) {
                gen_input(&r.tc, &r.in);
                emu_run(&r.tc, &r.in, &emu);
                digest_add(di, canon_hash(&r.tc, &r.in, &emu, 0));
            }
        }
        cases += digests[di].cases;
        if (digests[di].cases != want[di].cases || digests[di].hash != want[di].hash) {
            bad++;
            fprintf(stderr, "  %-22s differs from the recorded reference (%ld cases)\n", d->name, digests[di].cases);
        }
    }
    fprintf(stderr, "[arm64 against the recorded reference] %d encodings, %ld cases, %ld encodings differ\n", NDEFS, cases,
            bad);
    int rc = bad != 0 || emu_round_leak;
    rc |= check_rcp(rcp);
    rc |= sweep_decode(stored);
    return rc;
}

__attribute__((unused)) static int write_digest(const char *path, long scale)
{
    FILE *f = fopen(path, "w");
    if (!f) {
        perror(path);
        return 2;
    }
    fprintf(f, "sse-digest 1 separate_mmx=%d scale=%ld\n", separate_mmx, scale);
    for (int k = 0; k < NDEFS; k++)
        fprintf(f, "def %d %016llx %ld %s\n", k, (unsigned long long)digests[k].hash, digests[k].cases, defs[k].name);
    for (int m = 0; m < 3; m++) fprintf(f, "rcp %d %016llx\n", m, (unsigned long long)rcp_digest[m]);
    decode_bits[decode_count] = 0;
    fprintf(f, "decode %ld %s\n", decode_count, decode_bits);
    return fclose(f) ? 2 : 0;
}


#ifdef __x86_64__

static long total_cases;
static long canon_inconsistent;

static void run_all(int emit_stream, long scale)
{
    static struct rec r;
    struct tout emu;
    for (int di = 0; di < NDEFS; di++) {
        const struct tdef *d = &defs[di];
        int variants = variant_count(d);
        long iters = iteration_count(d, scale);
        for (int v = 0; v < variants; v++) {
            pick_variant(di, v, &r.tc);
            uint8_t *code = emit(&r.tc);
            long n = r.tc.mis && needs_align(d) ? 4 : iters;
            alarm(10);
            for (long it = 0; it < n; it++) {
                gen_input(&r.tc, &r.in);
                ref_run(&r.tc, &r.in, &r.out, code);
                emu_run(&r.tc, &r.in, &emu);
                tally(&r, &emu);
                uint64_t want = canon_hash(&r.tc, &r.in, &r.out, 1);
                digest_add(di, want);
                if (compare(&r.tc, &r.in, &r.out, &emu, 0) != CMP_BAD && canon_hash(&r.tc, &r.in, &emu, 0) != want) {
                    fprintf(stderr, "digest disagrees with compare for %s case %ld\n", d->name, it);
                    canon_inconsistent++;
                }
                total_cases++;
                if (emit_stream && fwrite(&r, sizeof r, 1, stdout) != 1) {
                    perror("write");
                    exit(2);
                }
            }
        }
    }
    alarm(0);
}

static int sweep_rcp(int exhaustive)
{
    long n = 0, bad = 0;
    uint64_t step = exhaustive ? 1 : 0x7ff;
    static const uint32_t mxs[] = { 0x1f80, 0x9fc0, 0x7f80 };
    for (int m = 0; m < 3; m++) {
        uint32_t mx = mxs[m];
        _mm_setcsr(mx);
        for (uint64_t u = (uint64_t)m; u <= 0xffffffffull; u += step) {
            uint32_t a = (uint32_t)u, e1, e2;
            float x, r1, r2;
            memcpy(&x, &a, 4);
            r1 = _mm_cvtss_f32(_mm_rcp_ss(_mm_set_ss(x)));
            r2 = _mm_cvtss_f32(_mm_rsqrt_ss(_mm_set_ss(x)));
            memcpy(&e1, &r1, 4);
            memcpy(&e2, &r2, 4);
            if (!exhaustive) {
                if (!rcp_digest[m]) rcp_digest[m] = 1469598103934665603ull;
                rcp_digest[m] = fnv64(rcp_digest[m], &e1, 4);
                rcp_digest[m] = fnv64(rcp_digest[m], &e2, 4);
            }
            _mm_setcsr(0x1f80);
            uint32_t g1 = emu_unary(0x153, PFX_F3, a, mx), g2 = emu_unary(0x152, PFX_F3, a, mx);
            _mm_setcsr(mx);
            n += 2;
            if ((e1 != g1 || e2 != g2) && bad++ < 10)
                fprintf(stderr, "rcp/rsqrt %08x mxcsr %04x: rcp ref=%08x emu=%08x rsqrt ref=%08x emu=%08x\n", a, mx, e1, g1, e2, g2);
        }
        _mm_setcsr(0x1f80);
        if (exhaustive) break;
    }
    fprintf(stderr, "[rcp/rsqrt sweep] %ld inputs (%s), %ld mismatches\n", n,
            exhaustive ? "all 2^32" : "stride 0x7ff, 3 MXCSR settings", bad);
    return bad != 0;
}

#endif

static int list_forms(void)
{
    for (int di = 0; di < NDEFS; di++) {
        const struct tdef *d = &defs[di];
        for (int mem = 0; mem < 2; mem++) {
            if ((d->forms == FNONE || d->forms == FR) && mem) continue;
            if (d->forms == FM && !mem) continue;
            if (d->pfx & PFX_66) printf("66");
            if (d->pfx & PFX_F2) printf("f2");
            if (d->pfx & PFX_F3) printf("f3");
            printf("0f%s%02x", (d->op >> 8) == 2 ? "38" : (d->op >> 8) == 3 ? "3a" : "", d->op & 0xff);
            if (d->forms != FNONE) {
                unsigned reg = d->regfix >= 0 ? (unsigned)d->regfix : 1;
                printf("%02x", mem ? reg << 3 | 6 : 0xc0 | reg << 3 | 2);
            }
            if (d->imm) printf("00");
            printf("\n");
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    int do_emit = 0, do_replay = 0, exhaustive = 0;
    const char *digest_out = NULL, *digest_in = NULL;
    long scale = 1;
    for (int k = 1; k < argc; k++) {
        if (!strcmp(argv[k], "--list-forms")) return list_forms();
        if (!strcmp(argv[k], "--emit")) do_emit = 1;
        else if (!strcmp(argv[k], "--replay")) do_replay = 1;
        else if (!strcmp(argv[k], "--write-digest") && k + 1 < argc) digest_out = argv[++k];
        else if (!strcmp(argv[k], "--check-digest") && k + 1 < argc) digest_in = argv[++k];
        else if (!strcmp(argv[k], "--rcp-exhaustive")) exhaustive = 1;
        else if (!strncmp(argv[k], "--scale=", 8)) scale = atol(argv[k] + 8);
        else {
            fprintf(stderr, "usage: %s [--emit] [--replay] [--write-digest FILE] [--check-digest FILE] [--scale=N] [--rcp-exhaustive] [--list-forms]\n", argv[0]);
            return 2;
        }
    }
    gmem_base = calloc(1, GSIZE);
    if (!gmem_base) return 2;
    int rc = selftest();
    if (do_replay) return replay() | rc;
    if (digest_in) return check_digest(digest_in) | rc;
#ifdef __x86_64__
    separate_mmx = detect_separate_mmx();
    fprintf(stderr, "[reference] MMX registers %s the x87 stack\n", separate_mmx ? "are separate from (Rosetta model)" : "alias");
    jit_cap = 4u << 20;
    jit = mmap(NULL, jit_cap, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (jit == MAP_FAILED) {
        perror("mmap");
        return 2;
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGILL, &sa, NULL);
    sigaction(SIGSEGV, &sa, NULL);
    sigaction(SIGBUS, &sa, NULL);
    sigaction(SIGFPE, &sa, NULL);
    sigaction(SIGALRM, &sa, NULL);
    run_all(do_emit, scale);
    rc |= summary("x86_64 build vs reference, in process");
    if (canon_inconsistent) {
        fprintf(stderr, "%ld cases where the digest disagrees with compare()\n", canon_inconsistent);
        rc |= 1;
    }
    rc |= sweep_rcp(exhaustive);
    rc |= sweep_decode(NULL);
    if (digest_out) rc |= write_digest(digest_out, scale);
    if (do_emit) fflush(stdout);
    return rc;
#else
    (void)do_emit;
    (void)exhaustive;
    (void)scale;
    (void)digest_out;
    fprintf(stderr, "this build checks against a recording: --check-digest tests/reference/sse.digest, or --replay a stream\n");
    return 2;
#endif
}
