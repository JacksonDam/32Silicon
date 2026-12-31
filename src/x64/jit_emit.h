#ifndef S32_X64_JIT_EMIT_H
#define S32_X64_JIT_EMIT_H

#include <stdint.h>

/* arm64 instructions. x: 64 bits; sz: bytes */

enum { ZR = 31, SP = 31 };
enum { C_EQ, C_NE, C_CS, C_CC, C_MI, C_PL, C_VS, C_VC, C_HI, C_LS, C_GE, C_LT, C_GT, C_LE };
enum { LSL, LSR, ASR, ROR };

#define A static inline uint32_t

static inline unsigned a_log2(unsigned sz) { return sz == 1 ? 0 : sz == 2 ? 1 : sz == 4 ? 2 : sz == 8 ? 3 : 4; }

A a_movz(int x, unsigned d, unsigned imm, unsigned hw) { return 0x52800000u | (uint32_t)x << 31 | hw << 21 | (imm & 0xffff) << 5 | d; }
A a_movn(int x, unsigned d, unsigned imm, unsigned hw) { return 0x12800000u | (uint32_t)x << 31 | hw << 21 | (imm & 0xffff) << 5 | d; }
A a_movk(int x, unsigned d, unsigned imm, unsigned hw) { return 0x72800000u | (uint32_t)x << 31 | hw << 21 | (imm & 0xffff) << 5 | d; }

/* sub 1: subtract, s: set flags */
A a_addi(int x, int sub, int s, unsigned d, unsigned n, unsigned imm12, int shift12)
{
    return 0x11000000u | (uint32_t)x << 31 | (uint32_t)sub << 30 | (uint32_t)s << 29 | (uint32_t)shift12 << 22 | (imm12 & 0xfff) << 10 | n << 5 | d;
}
A a_add(int x, int sub, int s, unsigned d, unsigned n, unsigned m, unsigned how, unsigned by)
{
    return 0x0b000000u | (uint32_t)x << 31 | (uint32_t)sub << 30 | (uint32_t)s << 29 | how << 22 | m << 16 | by << 10 | n << 5 | d;
}
/* extend: 0 uxtb, 1 uxth, 2 uxtw, 3 uxtx, 4 sxtb, 5 sxth, 6 sxtw */
A a_addx(int x, int sub, int s, unsigned d, unsigned n, unsigned m, unsigned extend, unsigned by)
{
    return 0x0b200000u | (uint32_t)x << 31 | (uint32_t)sub << 30 | (uint32_t)s << 29 | m << 16 | extend << 13 | by << 10 | n << 5 | d;
}
A a_adc(int x, int sub, int s, unsigned d, unsigned n, unsigned m)
{
    return 0x1a000000u | (uint32_t)x << 31 | (uint32_t)sub << 30 | (uint32_t)s << 29 | m << 16 | n << 5 | d;
}

enum { L_AND, L_ORR, L_EOR, L_ANDS };
A a_logic(int x, unsigned op, int invert, unsigned d, unsigned n, unsigned m, unsigned how, unsigned by)
{
    return 0x0a000000u | (uint32_t)x << 31 | op << 29 | how << 22 | (uint32_t)invert << 21 | m << 16 | by << 10 | n << 5 | d;
}
A a_mov(int x, unsigned d, unsigned m) { return a_logic(x, L_ORR, 0, d, ZR, m, LSL, 0); }

/* the immediate field of a logical instruction, or 0 when there is none for this value */
static inline uint32_t a_bitmask(int x, uint64_t v)
{
    if (!x) v = (uint32_t)v | v << 32;
    if (!v || !~v) return 0;
    unsigned e = 64;
    while (e > 2) {
        unsigned h = e / 2;
        uint64_t m = (1ull << h) - 1;
        if ((v & m) != (v >> h & m)) break;
        e = h;
    }
    uint64_t m = e == 64 ? ~0ull : (1ull << e) - 1, p = v & m;
    unsigned ones = (unsigned)__builtin_popcountll(p), r;
    uint64_t want = (1ull << ones) - 1;
    for (r = 0; r < e; ++r)
        if ((r ? (p << r | p >> (e - r)) & m : p) == want) break;
    if (r == e) return 0;
    return (e == 64 ? 1u << 22 : 0) | r << 16 | (((~(2 * e - 1) & 0x3f) | (ones - 1)) & 0x3f) << 10;
}
A a_logici(int x, unsigned op, unsigned d, unsigned n, uint32_t mask) { return 0x12000000u | (uint32_t)x << 31 | op << 29 | mask | n << 5 | d; }

enum { SBFM, BFM, UBFM };
A a_bfm(int x, unsigned op, unsigned d, unsigned n, unsigned r, unsigned s)
{
    return 0x13000000u | (uint32_t)x << 31 | op << 29 | (uint32_t)x << 22 | r << 16 | s << 10 | n << 5 | d;
}
A a_ubfx(int x, unsigned d, unsigned n, unsigned low, unsigned width) { return a_bfm(x, UBFM, d, n, low, low + width - 1); }
A a_sbfx(int x, unsigned d, unsigned n, unsigned low, unsigned width) { return a_bfm(x, SBFM, d, n, low, low + width - 1); }
A a_bfi(int x, unsigned d, unsigned n, unsigned low, unsigned width) { return a_bfm(x, BFM, d, n, -low & (x ? 63 : 31), width - 1); }
A a_lsli(int x, unsigned d, unsigned n, unsigned by) { return a_bfm(x, UBFM, d, n, -by & (x ? 63 : 31), (x ? 63 : 31) - by); }
A a_lsri(int x, unsigned d, unsigned n, unsigned by) { return a_bfm(x, UBFM, d, n, by, x ? 63 : 31); }
A a_asri(int x, unsigned d, unsigned n, unsigned by) { return a_bfm(x, SBFM, d, n, by, x ? 63 : 31); }
A a_extr(int x, unsigned d, unsigned n, unsigned m, unsigned low) { return 0x13800000u | (uint32_t)x << 31 | (uint32_t)x << 22 | m << 16 | low << 10 | n << 5 | d; }
A a_shift(int x, unsigned how, unsigned d, unsigned n, unsigned m) { return 0x1ac02000u | (uint32_t)x << 31 | m << 16 | how << 10 | n << 5 | d; }

A a_madd(int x, int sub, unsigned d, unsigned n, unsigned m, unsigned a) { return 0x1b000000u | (uint32_t)x << 31 | m << 16 | (uint32_t)sub << 15 | a << 10 | n << 5 | d; }
A a_mull(int is_signed, unsigned d, unsigned n, unsigned m) { return (is_signed ? 0x9b207c00u : 0x9ba07c00u) | m << 16 | n << 5 | d; }
A a_mulh(int is_signed, unsigned d, unsigned n, unsigned m) { return (is_signed ? 0x9b407c00u : 0x9bc07c00u) | m << 16 | n << 5 | d; }
A a_div(int x, int is_signed, unsigned d, unsigned n, unsigned m) { return (is_signed ? 0x1ac00c00u : 0x1ac00800u) | (uint32_t)x << 31 | m << 16 | n << 5 | d; }
A a_rev(int x, unsigned d, unsigned n) { return (x ? 0xdac00c00u : 0x5ac00800u) | n << 5 | d; }
A a_rev16(unsigned d, unsigned n) { return 0x5ac00400u | n << 5 | d; }
A a_rbit(int x, unsigned d, unsigned n) { return 0x5ac00000u | (uint32_t)x << 31 | n << 5 | d; }
A a_clz(int x, unsigned d, unsigned n) { return 0x5ac01000u | (uint32_t)x << 31 | n << 5 | d; }
A a_crc32c(unsigned sz, unsigned d, unsigned n, unsigned m) { return 0x1ac05000u | (uint32_t)(sz == 8) << 31 | m << 16 | a_log2(sz) << 10 | n << 5 | d; }

enum { CSEL, CSINC, CSINV, CSNEG };
A a_csel(int x, unsigned op, unsigned d, unsigned n, unsigned m, unsigned cond)
{
    return 0x1a800000u | (uint32_t)x << 31 | (op & 2) << 29 | m << 16 | cond << 12 | (op & 1) << 10 | n << 5 | d;
}
A a_cset(unsigned d, unsigned cond) { return a_csel(0, CSINC, d, ZR, ZR, cond ^ 1); }

#define A_CFINV 0xd500401fu
#define A_AXFLAG 0xd500405fu
#define A_NOP 0xd503201fu
#define A_DMB_ISH 0xd5033bbfu
#define A_DMB_ISHLD 0xd50339bfu
/* bits of n, turned right by r, to NZCV as far as mask says */
A a_rmif(unsigned n, unsigned r, unsigned mask) { return 0xba000400u | (r & 63) << 15 | n << 5 | mask; }
/* N, Z and V as an operation of 8 or 16 bits has them that was done with 32: V is the bit above the sign xor the sign */
A a_setf(int halfword, unsigned n) { return (halfword ? 0x3a00480du : 0x3a00080du) | n << 5; }
A a_mrs_nzcv(unsigned d) { return 0xd53b4200u | d; }
A a_msr_nzcv(unsigned n) { return 0xd51b4200u | n; }
A a_mrs_threads(unsigned d) { return 0xd53bd060u | d; } /* tpidrro_el0 */
A a_mrs_fpcr(unsigned d) { return 0xd53b4400u | d; }
A a_msr_fpcr(unsigned n) { return 0xd51b4400u | n; }

A a_b(int64_t words) { return 0x14000000u | ((uint32_t)words & 0x3ffffff); }
A a_bl(int64_t words) { return 0x94000000u | ((uint32_t)words & 0x3ffffff); }
A a_bcond(unsigned cond, int64_t words) { return 0x54000000u | ((uint32_t)words & 0x7ffff) << 5 | cond; }
A a_cbz(int x, int nz, unsigned t, int64_t words) { return 0x34000000u | (uint32_t)x << 31 | (uint32_t)nz << 24 | ((uint32_t)words & 0x7ffff) << 5 | t; }
A a_tbz(int nz, unsigned t, unsigned bit, int64_t words) { return 0x36000000u | (bit >> 5) << 31 | (uint32_t)nz << 24 | (bit & 31) << 19 | ((uint32_t)words & 0x3fff) << 5 | t; }
A a_br(unsigned n) { return 0xd61f0000u | n << 5; }
A a_blr(unsigned n) { return 0xd63f0000u | n << 5; }
A a_ret(unsigned n) { return 0xd65f0000u | n << 5; }
A a_brk(unsigned imm) { return 0xd4200000u | imm << 5; }

/* memory. The displacement of an ordered access or a u form is -256 to 255. */
A a_load_ordered(unsigned sz, unsigned t, unsigned n, int disp) { return 0x19400000u | a_log2(sz) << 30 | ((uint32_t)disp & 0x1ff) << 12 | n << 5 | t; }
A a_store_ordered(unsigned sz, unsigned t, unsigned n, int disp) { return 0x19000000u | a_log2(sz) << 30 | ((uint32_t)disp & 0x1ff) << 12 | n << 5 | t; }
/* extended to 64 bits, or to 32 */
A a_loads_ordered(unsigned sz, int x, unsigned t, unsigned n, int disp) { return (x ? 0x19800000u : 0x19c00000u) | a_log2(sz) << 30 | ((uint32_t)disp & 0x1ff) << 12 | n << 5 | t; }
#define A_PLAIN 0x21000000u /* an ordered form turns into its plain one by xor */
A a_ldur(unsigned sz, unsigned t, unsigned n, int disp) { return a_load_ordered(sz, t, n, disp) ^ A_PLAIN; }
A a_stur(unsigned sz, unsigned t, unsigned n, int disp) { return a_store_ordered(sz, t, n, disp) ^ A_PLAIN; }
A a_ldr(unsigned sz, unsigned t, unsigned n, unsigned disp) { return 0x39400000u | a_log2(sz) << 30 | (disp >> a_log2(sz)) << 10 | n << 5 | t; }
A a_str(unsigned sz, unsigned t, unsigned n, unsigned disp) { return 0x39000000u | a_log2(sz) << 30 | (disp >> a_log2(sz)) << 10 | n << 5 | t; }
A a_str_pre(unsigned t, unsigned n, int disp) { return 0xf8000c00u | ((uint32_t)disp & 0x1ff) << 12 | n << 5 | t; }
A a_ldrx(unsigned t, unsigned n, unsigned m, unsigned scaled) { return 0xf8606800u | m << 16 | scaled << 12 | n << 5 | t; }
A a_ldrhx(unsigned t, unsigned n, unsigned m) { return 0x78607800u | m << 16 | n << 5 | t; } /* m counts halfwords */
A a_ldr_post(unsigned t, unsigned n, int disp) { return 0xf8400400u | ((uint32_t)disp & 0x1ff) << 12 | n << 5 | t; }
A a_ldp(unsigned t, unsigned t2, unsigned n, int disp) { return 0xa9400000u | ((uint32_t)(disp / 8) & 0x7f) << 15 | t2 << 10 | n << 5 | t; }
A a_stp(unsigned t, unsigned t2, unsigned n, int disp) { return 0xa9000000u | ((uint32_t)(disp / 8) & 0x7f) << 15 | t2 << 10 | n << 5 | t; }
A a_stp_pre(unsigned t, unsigned t2, unsigned n, int disp) { return 0xa9800000u | ((uint32_t)(disp / 8) & 0x7f) << 15 | t2 << 10 | n << 5 | t; }
A a_ldp_post(unsigned t, unsigned t2, unsigned n, int disp) { return 0xa8c00000u | ((uint32_t)(disp / 8) & 0x7f) << 15 | t2 << 10 | n << 5 | t; }
A a_ldrlit(unsigned t, int64_t words) { return 0x58000000u | ((uint32_t)words & 0x7ffff) << 5 | t; }
A a_adr(unsigned d, int64_t bytes) { return 0x10000000u | ((uint32_t)bytes & 3) << 29 | ((uint32_t)(bytes >> 2) & 0x7ffff) << 5 | d; }
A a_adrp(unsigned d, int64_t pages) { return 0x90000000u | ((uint32_t)pages & 3) << 29 | ((uint32_t)(pages >> 2) & 0x7ffff) << 5 | d; }

enum { AT_ADD, AT_CLR, AT_EOR, AT_SET, AT_SWP = 8 };
A a_atomic(unsigned op, unsigned sz, unsigned s, unsigned t, unsigned n) { return 0x38e00000u | a_log2(sz) << 30 | s << 16 | op << 12 | n << 5 | t; }
A a_casal(unsigned sz, unsigned s, unsigned t, unsigned n) { return 0x08e0fc00u | a_log2(sz) << 30 | s << 16 | n << 5 | t; }
A a_caspal(unsigned s, unsigned t, unsigned n) { return 0x4860fc00u | s << 16 | n << 5 | t; }

/* vectors: sz 4, 8 or 16 */
static inline uint32_t a_vsize(unsigned sz) { return sz == 16 ? 0x00800000u : a_log2(sz) << 30; }
A a_vldur(unsigned sz, unsigned t, unsigned n, int disp) { return 0x3c400000u | a_vsize(sz) | ((uint32_t)disp & 0x1ff) << 12 | n << 5 | t; }
A a_vstur(unsigned sz, unsigned t, unsigned n, int disp) { return 0x3c000000u | a_vsize(sz) | ((uint32_t)disp & 0x1ff) << 12 | n << 5 | t; }
A a_vldr(unsigned sz, unsigned t, unsigned n, unsigned disp) { return 0x3d400000u | a_vsize(sz) | (disp >> a_log2(sz)) << 10 | n << 5 | t; }
A a_vstr(unsigned sz, unsigned t, unsigned n, unsigned disp) { return 0x3d000000u | a_vsize(sz) | (disp >> a_log2(sz)) << 10 | n << 5 | t; }
A a_vldrx(unsigned sz, unsigned t, unsigned n, unsigned m, int scaled) { return 0x3c606800u | a_vsize(sz) | m << 16 | (uint32_t)scaled << 12 | n << 5 | t; }
A a_vstrx(unsigned sz, unsigned t, unsigned n, unsigned m, int scaled) { return 0x3c206800u | a_vsize(sz) | m << 16 | (uint32_t)scaled << 12 | n << 5 | t; }
A a_vldp(unsigned t, unsigned t2, unsigned n, int disp) { return 0xad400000u | ((uint32_t)(disp / 16) & 0x7f) << 15 | t2 << 10 | n << 5 | t; }
A a_vstp(unsigned t, unsigned t2, unsigned n, int disp) { return 0xad000000u | ((uint32_t)(disp / 16) & 0x7f) << 15 | t2 << 10 | n << 5 | t; }
A a_vldrlit(unsigned t, int64_t words) { return 0x9c000000u | ((uint32_t)words & 0x7ffff) << 5 | t; }

/* a three-register vector instruction given by its .16b form or its smallest one; size 0 to 3 */
#define V3(base, size, d, n, m) ((uint32_t)(base) | (uint32_t)(size) << 22 | (uint32_t)(m) << 16 | (uint32_t)(n) << 5 | (uint32_t)(d))
#define V2(base, size, d, n) ((uint32_t)(base) | (uint32_t)(size) << 22 | (uint32_t)(n) << 5 | (uint32_t)(d))
A a_vmov(unsigned d, unsigned n) { return V3(0x4ea01c00u, 0, d, n, n); }
A a_vzero(unsigned d) { return 0x6f00e400u | d; }
/* lanes: size in bytes */
A a_ins(unsigned sz, unsigned d, unsigned to, unsigned n, unsigned from) { return 0x6e000400u | ((to * 2 + 1) << a_log2(sz)) << 16 | (from << a_log2(sz)) << 11 | n << 5 | d; }
A a_insr(unsigned sz, unsigned d, unsigned to, unsigned n) { return 0x4e001c00u | ((to * 2 + 1) << a_log2(sz)) << 16 | n << 5 | d; }
A a_veor(unsigned d, unsigned n, unsigned m) { return 0x6e201c00u | m << 16 | n << 5 | d; }
A a_vorr(unsigned d, unsigned n, unsigned m) { return 0x4ea01c00u | m << 16 | n << 5 | d; }
A a_umaxv(unsigned d, unsigned n) { return 0x6eb0a800u | n << 5 | d; } /* of the four words */
A a_umov(unsigned sz, unsigned d, unsigned n, unsigned from) { return (sz == 8 ? 0x4e003c00u : 0x0e003c00u) | ((from * 2 + 1) << a_log2(sz)) << 16 | n << 5 | d; }
A a_dupe(unsigned sz, unsigned d, unsigned n, unsigned from) { return 0x4e000400u | ((from * 2 + 1) << a_log2(sz)) << 16 | n << 5 | d; }
A a_dupg(unsigned sz, unsigned d, unsigned n) { return 0x4e000c00u | (1u << a_log2(sz)) << 16 | n << 5 | d; }
A a_ext(unsigned d, unsigned n, unsigned m, unsigned bytes) { return 0x6e000000u | m << 16 | bytes << 11 | n << 5 | d; }
/* between general and vector registers, upper parts cleared */
A a_fmov_to(int x, unsigned d, unsigned n) { return (x ? 0x9e670000u : 0x1e270000u) | n << 5 | d; }
A a_fmov_from(int x, unsigned d, unsigned n) { return (x ? 0x9e660000u : 0x1e260000u) | n << 5 | d; }
/* two scalars; dbl 1: double */
A a_f2(uint32_t base, int dbl, unsigned d, unsigned n, unsigned m) { return base | (uint32_t)dbl << 22 | m << 16 | n << 5 | d; }
A a_f1(uint32_t base, int dbl, unsigned d, unsigned n) { return base | (uint32_t)dbl << 22 | n << 5 | d; }

#undef A
#endif
