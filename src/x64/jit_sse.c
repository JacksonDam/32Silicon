#include "jit.h"

/* SSE to SSE4.2. FPCR follows Intel's rules in translated code (AH, NEP), so one arm64 instruction does what one of
   these does, the rest of the register included. In light blocks, and without FEAT_AFP in all of them, it does not:
   there the rest of the register is put back, and the interpreter does what has no number for a result. */

enum { P_NONE, P_66, P_F3, P_F2 };

static unsigned prefix(const struct xinsn *i) { return i->pfx & PFX_F3 ? P_F3 : i->pfx & PFX_F2 ? P_F2 : i->pfx & PFX_66 ? P_66 : P_NONE; }

/* 1: calculates with fractions */
int x64_uses_fp(const struct xinsn *i)
{
    unsigned p = prefix(i);
    switch (i->op) {
    case 0x12a: case 0x12c: case 0x12d: return p == P_F3 || p == P_F2;
    case 0x12e: case 0x12f: return p < P_F3;
    case 0x151: case 0x158 ... 0x15f: case 0x1c2: return 1;
    case 0x17c: case 0x17d: case 0x1d0: return p == P_66 || p == P_F2;
    case 0x1e6: return p != P_NONE;
    case 0x308 ... 0x30b: case 0x340: case 0x341: return p == P_66;
    }
    return 0;
}

/* a register with the operand */
static unsigned from(struct jit *j, const struct xinsn *i, unsigned sz, unsigned t)
{
    if (i->mod == 3) return VX(i->rm);
    j_vload(j, sz, t, i);
    return t;
}

#define ZIP1 0x4e003800u
#define ZIP2 0x4e007800u
#define UZP1 0x4e001800u
#define UZP2 0x4e005800u
#define TRN1 0x4e002800u
#define TRN2 0x4e006800u
#define V_AND 0x4e201c00u
#define V_BIC 0x4e601c00u
#define V_ORR 0x4ea01c00u
#define V_EOR 0x6e201c00u
#define V_BIT 0x6ea01c00u
#define V_NOT 0x6e205800u
#define V_TBL 0x4e000000u
#define V_ADDP 0x4e20bc00u

static const struct jthree plain[256] = {
    [0x60] = {ZIP1, 0}, [0x61] = {ZIP1, 1}, [0x62] = {ZIP1, 2}, [0x6c] = {ZIP1, 3}, [0x68] = {ZIP2, 0}, [0x69] = {ZIP2, 1}, [0x6a] = {ZIP2, 2}, [0x6d] = {ZIP2, 3},
    [0x64] = {0x4e203400, 0}, [0x65] = {0x4e203400, 1}, [0x66] = {0x4e203400, 2}, [0x74] = {0x6e208c00, 0}, [0x75] = {0x6e208c00, 1}, [0x76] = {0x6e208c00, 2},
    [0xd4] = {0x4e208400, 3}, [0xfc] = {0x4e208400, 0}, [0xfd] = {0x4e208400, 1}, [0xfe] = {0x4e208400, 2},
    [0xf8] = {0x6e208400, 0}, [0xf9] = {0x6e208400, 1}, [0xfa] = {0x6e208400, 2}, [0xfb] = {0x6e208400, 3},
    [0xdc] = {0x6e200c00, 0}, [0xdd] = {0x6e200c00, 1}, [0xec] = {0x4e200c00, 0}, [0xed] = {0x4e200c00, 1},
    [0xd8] = {0x6e202c00, 0}, [0xd9] = {0x6e202c00, 1}, [0xe8] = {0x4e202c00, 0}, [0xe9] = {0x4e202c00, 1},
    [0xda] = {0x6e206c00, 0}, [0xde] = {0x6e206400, 0}, [0xea] = {0x4e206c00, 1}, [0xee] = {0x4e206400, 1},
    [0xe0] = {0x6e201400, 0}, [0xe3] = {0x6e201400, 1}, [0xd5] = {0x4e209c00, 1}, [0xdb] = {V_AND, 0}, [0xeb] = {V_ORR, 0}, [0xef] = {V_EOR, 0},
};

static const struct jthree plain38[0x42] = {
    [0x01] = {V_ADDP, 1}, [0x02] = {V_ADDP, 2}, [0x29] = {0x6e208c00, 3}, [0x37] = {0x4e203400, 3},
    [0x38] = {0x4e206c00, 0}, [0x39] = {0x4e206c00, 2}, [0x3a] = {0x6e206c00, 1}, [0x3b] = {0x6e206c00, 2},
    [0x3c] = {0x4e206400, 0}, [0x3d] = {0x4e206400, 2}, [0x3e] = {0x6e206400, 1}, [0x3f] = {0x6e206400, 2}, [0x40] = {0x4e209c00, 2},
};

struct jthree j_plain(unsigned op) { return op < 0x200 ? plain[op & 0xff] : op < 0x203 ? plain38[op & 0xff] : (struct jthree){0, 0}; }

/* the lanes of 4 bytes of s in the order of an immediate */
static void shuffle(struct jit *j, unsigned d, unsigned s, unsigned imm)
{
    switch (imm) {
    case 0x00: case 0x55: case 0xaa: case 0xff: o(j, a_dupe(4, d, s, imm & 3)); return;
    case 0xe4: if (d != s) o(j, a_vmov(d, s)); return;
    case 0x39: o(j, a_ext(d, s, s, 4)); return;
    case 0x4e: o(j, a_ext(d, s, s, 8)); return;
    case 0x93: o(j, a_ext(d, s, s, 12)); return;
    case 0xb1: o(j, V2(0x4e200800u, 2, d, s)); return; /* rev64 */
    case 0x44: o(j, a_dupe(8, d, s, 0)); return;
    case 0xee: o(j, a_dupe(8, d, s, 1)); return;
    case 0x50: o(j, V3(ZIP1, 2, d, s, s)); return;
    case 0xfa: o(j, V3(ZIP2, 2, d, s, s)); return;
    case 0xa0: o(j, V3(TRN1, 2, d, s, s)); return;
    case 0xf5: o(j, V3(TRN2, 2, d, s, s)); return;
    case 0x88: o(j, V3(UZP1, 2, d, s, s)); return;
    case 0xdd: o(j, V3(UZP2, 2, d, s, s)); return;
    }
    uint32_t w[4];
    for (unsigned k = 0; k < 4; ++k) w[k] = 0x03020100u + 0x04040404u * (imm >> (2 * k) & 3);
    j_vconst(j, V7, w[0] | (uint64_t)w[1] << 32, w[2] | (uint64_t)w[3] << 32);
    o(j, V3(V_TBL, 0, d, s, V7));
}

static void shuffle_half(struct jit *j, unsigned d, unsigned s, unsigned imm, int high)
{
    uint64_t same = high ? 0x0706050403020100ull : 0x0f0e0d0c0b0a0908ull, moved = 0;
    for (unsigned k = 0; k < 4; ++k) moved |= (uint64_t)(((high ? 0x0908 : 0x0100) + 0x0202 * (imm >> (2 * k) & 3)) & 0xffff) << (16 * k);
    j_vconst(j, V7, high ? same : moved, high ? moved : same);
    o(j, V3(V_TBL, 0, d, s, V7));
}

static void shuffle_two(struct jit *j, unsigned d, unsigned s, unsigned imm)
{
    if (d == s) {
        shuffle(j, d, s, imm);
        return;
    }
    switch (imm) {
    case 0x44: o(j, V3(ZIP1, 3, d, d, s)); return;
    case 0xee: o(j, V3(ZIP2, 3, d, d, s)); return;
    case 0x88: o(j, V3(UZP1, 2, d, d, s)); return;
    case 0xdd: o(j, V3(UZP2, 2, d, d, s)); return;
    case 0x4e: o(j, a_ext(d, d, s, 8)); return;
    case 0xe4: o(j, a_ins(8, d, 1, s, 1)); return;
    }
    if ((imm & 15) != 4) shuffle(j, V0, d, (imm & 15) * 0x11);
    else o(j, a_vmov(V0, d));
    if (imm >> 4 == 14) {
        o(j, a_ins(8, V0, 1, s, 1));
    } else if (imm >> 4 == 4) {
        o(j, a_ins(8, V0, 1, s, 0));
    } else {
        o(j, a_ins(4, V0, 2, s, imm >> 4 & 3));
        o(j, a_ins(4, V0, 3, s, imm >> 6 & 3));
    }
    o(j, a_vmov(d, V0));
}

/* right: 0 left, 1 with zeros, 2 with the sign; size 1 to 3 */
static void shift_by(struct jit *j, unsigned d, unsigned size, int right, unsigned n)
{
    unsigned bits = 8u << size;
    if (n >= bits) {
        if (right != 2) {
            o(j, a_vzero(d));
            return;
        }
        n = bits;
    }
    if (!n) return;
    if (right) o(j, (right == 1 ? 0x6f000400u : 0x4f000400u) | (2 * bits - n) << 16 | d << 5 | d);
    else o(j, 0x4f005400u | (bits + n) << 16 | d << 5 | d);
}

void j_vshift(struct jit *j, unsigned d, unsigned size, int right, unsigned count, int half)
{
    unsigned live = j_live(j);
    o(j, a_fmov_from(1, T0, count));
    if (live) o(j, a_mrs_nzcv(T1));
    o(j, a_movz(0, T2, 127, 0));
    o(j, a_addi(1, 1, 1, ZR, T0, 127, 0));
    o(j, a_csel(1, CSEL, T0, T0, T2, C_LS));
    if (live) o(j, a_msr_nzcv(T1));
    if (right) o(j, a_add(0, 1, 0, T0, ZR, T0, LSL, 0));
    o(j, a_dupg(1u << size, V7, T0));
    uint32_t base = right == 2 ? 0x4e204400u : 0x6e204400u; /* sshl, ushl */
    if (half) base = size == 3 ? base | 0x10000000u : base & ~0x40000000u;
    o(j, V3(base, size, d, d, V7));
}

/* d times the sign of s, 0 for 0 */
void j_vsign(struct jit *j, unsigned d, unsigned s, unsigned size, int half)
{
    uint32_t q = half ? 0x40000000u : 0;
    o(j, V2(0x4e20a800u ^ q, size, V5, s)); /* cmlt #0 */
    o(j, V2(0x4e209800u ^ q, size, V6, s)); /* cmeq #0 */
    o(j, V2(0x6e20b800u ^ q, size, V7, d)); /* neg */
    o(j, V3(V_BIT ^ q, 0, d, V7, V5));
    o(j, V3(V_BIC ^ q, 0, d, d, V6));
}

static void byte_mask(struct jit *j, unsigned d, unsigned s)
{
    j_vconst(j, V7, 0x8040201008040201ull, 0x8040201008040201ull);
    o(j, V2(0x4e20a800u, 0, V0, s)); /* cmlt #0 */
    o(j, V3(V_AND, 0, V0, V0, V7));
    o(j, a_ext(V1, V0, V0, 8));
    o(j, V3(ZIP1, 0, V0, V0, V1));
    o(j, V2(0x4e31b800u, 1, V0, V0)); /* addv h */
    o(j, a_umov(2, d, V0, 0));
}

static void extend(struct jit *j, const struct xinsn *i, unsigned d, int is_signed)
{
    static const uint8_t first[6] = {0, 0, 0, 1, 1, 2}, steps[6] = {1, 2, 3, 1, 2, 1}, bytes[6] = {8, 4, 2, 8, 4, 8};
    unsigned k = i->op & 7, s;
    if (i->mod == 3) {
        s = VX(i->rm);
    } else if (bytes[k] == 2) {
        j_load(j, 2, T0, j_mem(j, i, 2));
        o(j, a_fmov_to(0, V0, T0));
        s = V0;
    } else {
        s = from(j, i, bytes[k], V0);
    }
    for (unsigned n = 0; n < steps[k]; ++n) {
        o(j, (is_signed ? 0x0f00a400u : 0x2f00a400u) | (8u << (first[k] + n)) << 16 | s << 5 | d);
        s = d;
    }
}

static void insert(struct jit *j, const struct xinsn *i, unsigned d, unsigned sz, unsigned lane)
{
    if (i->mod == 3) {
        o(j, a_insr(sz, d, lane, G(i->rm)));
        return;
    }
    j_load(j, sz, T0, j_mem(j, i, sz));
    o(j, a_insr(sz, d, lane, T0));
}

static void extract(struct jit *j, const struct xinsn *i, unsigned s, unsigned sz, unsigned lane)
{
    if (i->mod == 3) {
        o(j, a_umov(sz, rw(j, i->rm), s, lane));
        return;
    }
    o(j, a_umov(sz, T0, s, lane));
    j_store(j, sz, T0, j_mem(j, i, sz));
}

static void compare(struct jit *j, unsigned d, unsigned a, unsigned b, unsigned how, int dbl)
{
    unsigned s = (unsigned)dbl;
    switch (how & 3) {
    case 0: o(j, V3(0x4e20e400u, s, d, a, b)); break;
    case 1: o(j, V3(0x6ea0e400u, s, d, b, a)); break;
    case 2: o(j, V3(0x6e20e400u, s, d, b, a)); break;
    default:
        o(j, V3(0x4e20e400u, s, V6, a, a));
        o(j, V3(0x4e20e400u, s, V7, b, b));
        o(j, V3(V_AND, 0, d, V6, V7)); /* neither is NaN */
        how ^= 4;
    }
    if (how & 4) o(j, V2(V_NOT, 0, d, d));
}

/* the arithmetic of the 0f 5x row: base for vectors, for scalars */
/* rcp and rsqrt: a table as in cpu_sse.c. Zeros, the largest and the smallest numbers and those that are none go to the
   interpreter; bit 31 of T3 says so. */
static int estimate(struct jit *j, const struct xinsn *i, unsigned p, unsigned d, int root)
{
    if (p == P_66 || p == P_F2) return 0;
    unsigned lanes = p == P_F3 ? 1 : 4, s = from(j, i, p == P_F3 ? 4 : 16, V0), slow = j_label(j), back = j_label(j);
    if (j_live(j)) j_common(j, j_live(j));
    j_const(j, T4, (uint64_t)(root ? x64_rsqrt_table : x64_rcp_table));
    o(j, a_movz(0, T5, root ? 254 : 253, 0));
    if (root) o(j, a_movz(0, T6, 190, 0));
    for (unsigned n = 0; n < lanes; ++n) {
        o(j, a_umov(4, T0, s, n));
        o(j, a_bfm(0, UBFM, T1, T0, 23, 30));
        o(j, a_addi(0, 1, 0, T2, T1, 1, 0));
        o(j, n ? a_logic(0, L_ORR, 0, T3, T3, T2, LSL, 0) : a_mov(0, T3, T2));
        o(j, a_add(0, 1, 0, T2, T5, T1, LSL, 0));
        if (root) {
            o(j, a_logic(0, L_ORR, 0, T3, T3, T2, LSL, 0));
            o(j, a_logic(0, L_ORR, 0, T3, T3, T0, LSL, 0));
            o(j, a_addi(0, 0, 0, T1, T1, 1, 0));
            o(j, a_add(0, 1, 0, T2, T6, T1, LSR, 1));
            o(j, a_bfm(0, UBFM, T1, T0, 13, 23));
            o(j, a_logici(0, L_EOR, T1, T1, a_bitmask(0, 0x400)));
        } else {
            o(j, a_addi(0, 1, 0, T1, T2, 1, 0));
            o(j, a_logic(0, L_ORR, 0, T3, T3, T1, LSL, 0));
            o(j, a_bfm(0, UBFM, T1, T0, 12, 22));
            o(j, a_lsri(0, T0, T0, 31));
        }
        o(j, a_ldrhx(T1, T4, T1));
        o(j, a_lsli(0, T1, T1, 11));
        o(j, a_bfm(0, BFM, T1, T2, 9, 7));
        if (!root) o(j, a_bfm(0, BFM, T1, T0, 1, 0));
        o(j, a_insr(4, V1, n, T1));
    }
    o(j, a_lsri(0, T3, T3, 31));
    j_branch(j, a_cbz(0, 1, T3, 0), slow);
    o(j, lanes == 1 ? a_ins(4, d, 0, V1, 0) : a_vmov(d, V1));
    j_interpret_cold(j, i, slow, back);
    j_place(j, back);
    return 1;
}

#define V_BSL 0x6e601c00u
#define V_BIF 0x6ee01c00u
#define V_FCMGT 0x6ea0e400u
#define V_FCMEQ 0x4e20e400u

/* the rest of the register is 0, and so an arm64 instruction may clear it */
static int alone(const struct jit *j, const struct xinsn *i, int dbl) { return (dbl ? j->only8 : j->only4) >> i->reg & 1; }

/* to the interpreter when there is a NaN among the results in v, 1 or all; the operands are still what they were */
static void only_numbers(struct jit *j, const struct xinsn *i, unsigned v, int dbl, int scalar, int whole)
{
    unsigned slow = j_label(j), back = j_label(j), one = v;
    struct jea known[2];
    if (j_live(j)) j_common(j, j_live(j));
    if (!scalar && !x64_afp && !j_live(j)) o(j, (dbl ? 0x7e70f800u : 0x6e30f800u) | v << 5 | (one = V6)); /* fmaxp, fmaxv */
    if ((scalar || one != v) && !j_live(j)) {
        o(j, 0x1e202000u | (uint32_t)dbl << 22 | one << 16 | one << 5);
        j_branch(j, a_bcond(C_VS, 0), slow);
    } else {
        o(j, V3(V_FCMEQ, dbl, V6, v, v));
        if (!scalar) o(j, V2(0x6eb1a800u, 0, V6, V6)); /* uminv */
        o(j, a_fmov_from(0, T0, V6));
        j_branch(j, a_cbz(0, 0, T0, 0), slow);
    }
    memcpy(known, j->ea, sizeof(known));
    j_interpret_cold(j, i, slow, back);
    memcpy(j->ea, known, sizeof(known)); /* only stub_exec was there */
    o(j, whole ? a_vmov(VX(i->reg), v) : a_ins(dbl ? 8 : 4, VX(i->reg), 0, v, 0));
    j_place(j, back);
}

static int calculate_light(struct jit *j, const struct xinsn *i, unsigned p, unsigned d, uint32_t vector, uint32_t scalar)
{
    unsigned k = i->op & 15, s;
    int dbl = p == P_66 || p == P_F2, one = p >= P_F3;
    s = from(j, i, !one ? 16 : dbl ? 8 : 4, V0);
    if (k == 13 || k == 15) {
        o(j, V3(V_FCMGT, dbl, V1, k == 13 ? s : d, k == 13 ? d : s));
        o(j, V3(V_BSL, 0, V1, d, s));
        if (!j->light) { /* the modes may ask for zeros instead of the smallest numbers */
            o(j, dbl ? 0x6f03f600u | V2 : 0x4f03f600u | V2); /* 1.0 */
            o(j, V3(0x6e20dc00u, dbl, V2, V1, V2));
            o(j, V3(V_FCMEQ, dbl, V3, V1, V1));
            o(j, V3(V_BIT, 0, V1, V2, V3));
        }
        o(j, one ? a_ins(dbl ? 8 : 4, d, 0, V1, 0) : a_vmov(d, V1));
        return 1;
    }
    if (one) o(j, k == 1 ? a_f1(scalar, dbl, V1, s) : a_f2(scalar, dbl, V1, d, s));
    else o(j, k == 1 ? V2(vector, dbl, V1, s) : V3(vector, dbl, V1, d, s));
    only_numbers(j, i, V1, dbl, one, !one || (alone(j, i, dbl) && (k != 1 || !x64_afp)));
    return 1;
}

static int calculate(struct jit *j, const struct xinsn *i, unsigned p, unsigned d)
{
    static const uint32_t vector[16] = {[1] = 0x6ea1f800, [8] = 0x4e20d400, [9] = 0x6e20dc00, [12] = 0x4ea0d400, [13] = 0x4ea0f400, [14] = 0x6e20fc00, [15] = 0x4e20f400};
    static const uint32_t scalar[16] = {[1] = 0x1e21c000, [8] = 0x1e202800, [9] = 0x1e200800, [12] = 0x1e203800, [13] = 0x1e205800, [14] = 0x1e201800, [15] = 0x1e204800};
    unsigned k = i->op & 15;
    int dbl = p == P_66 || p == P_F2;
    if (!j_afp(j)) return calculate_light(j, i, p, d, vector[k], scalar[k]);
    if (p < P_F3) {
        unsigned s = from(j, i, 16, V0);
        o(j, k == 1 ? V2(vector[k], dbl, d, s) : V3(vector[k], dbl, d, d, s));
    } else {
        unsigned s = from(j, i, dbl ? 8 : 4, V0);
        o(j, k == 1 ? a_f1(scalar[k], dbl, d, s) : a_f2(scalar[k], dbl, d, d, s));
    }
    return 1;
}

static int convert(struct jit *j, const struct xinsn *i, unsigned p, unsigned d)
{
    unsigned op = i->op, s;
    int x = i->osz == 8, dbl = p == P_F2, zero, direct;
    switch (op) {
    case 0x12a:
        if (p < P_F3) return 0;
        if (i->mod == 3) {
            s = G(i->rm);
        } else {
            j_load(j, x ? 8 : 4, T0, j_mem(j, i, 8));
            s = T0;
        }
        direct = j_afp(j) || alone(j, i, dbl);
        o(j, 0x1e220000u | (uint32_t)x << 31 | (uint32_t)dbl << 22 | s << 5 | (direct ? d : V1));
        if (!direct) o(j, a_ins(dbl ? 8 : 4, d, 0, V1, 0));
        return 1;
    case 0x12c:
    case 0x12d:
        if (p < P_F3) return 0;
        s = from(j, i, dbl ? 8 : 4, V0);
        zero = op == 0x12c;
        o(j, a_f1((x ? 0x1e294000u : 0x1e284000u) | (zero ? 0 : 0x8000u), dbl, V1, s)); /* frint32z and its like: what does not fit becomes the smallest */
        o(j, a_f1(0x1e380000u | (uint32_t)x << 31, dbl, rw(j, i->reg), V1));
        return 1;
    case 0x15a:
        direct = j_afp(j) || p < P_F3 || alone(j, i, p == P_F3);
        if (p == P_NONE) o(j, V2(0x0e217800u, 1, d, from(j, i, 8, V0)));
        else if (p == P_66) o(j, V2(0x0e216800u, 1, d, from(j, i, 16, V0)));
        else o(j, (p == P_F3 ? 0x1e22c000u : 0x1e624000u) | from(j, i, p == P_F3 ? 4 : 8, V0) << 5 | (direct ? d : V1));
        if (!direct) o(j, a_ins(p == P_F3 ? 8 : 4, d, 0, V1, 0));
        return 1;
    case 0x15b:
        if (p == P_F2) return 0;
        s = from(j, i, 16, V0);
        if (p == P_NONE) {
            o(j, V2(0x4e21d800u, 0, d, s));
        } else {
            o(j, (p == P_F3 ? 0x4e21e800u : 0x6e21e800u) | s << 5 | V1);
            o(j, V2(0x4ea1b800u, 0, d, V1));
        }
        return 1;
    case 0x1e6:
        if (p == P_F3) {
            o(j, 0x0f20a400u | from(j, i, 8, V0) << 5 | V1);
            o(j, V2(0x4e21d800u, 1, d, V1));
        } else {
            s = from(j, i, 16, V0);
            o(j, (p == P_66 ? 0x4e61e800u : 0x6e61e800u) | s << 5 | V1);
            o(j, V2(0x4ea1b800u, 1, V1, V1));
            o(j, 0x0ea12800u | V1 << 5 | d);
        }
        return 1;
    }
    return 0;
}

static int move(struct jit *j, const struct xinsn *i, unsigned p, unsigned d)
{
    unsigned op = i->op, sz = p == P_F3 ? 4 : 8, s;
    switch (op) {
    case 0x110:
        if (p < P_F3) goto load;
        if (i->mod == 3) o(j, a_ins(sz, d, 0, VX(i->rm), 0));
        else j_vload(j, sz, d, i);
        return 1;
    case 0x111:
        if (p < P_F3) goto store;
        if (i->mod == 3) o(j, a_ins(sz, VX(i->rm), 0, d, 0));
        else j_vstore(j, sz, d, i);
        return 1;
    case 0x112:
        if (p == P_F2) {
            if (i->mod == 3) o(j, a_dupe(8, d, VX(i->rm), 0));
            else o(j, a_dupe(8, d, from(j, i, 8, V0), 0));
            return 1;
        }
        if (p == P_F3) {
            s = from(j, i, 16, V0);
            o(j, V3(TRN1, 2, d, s, s));
            return 1;
        }
        if (i->mod == 3) {
            if (p) return 0;
            o(j, a_ins(8, d, 0, VX(i->rm), 1));
        } else {
            o(j, a_ins(8, d, 0, from(j, i, 8, V0), 0));
        }
        return 1;
    case 0x113:
        if (i->mod == 3 || p > P_66) return 0;
        j_vstore(j, 8, d, i);
        return 1;
    case 0x116:
        if (p == P_F2) return 0;
        if (p == P_F3) {
            s = from(j, i, 16, V0);
            o(j, V3(TRN2, 2, d, s, s));
            return 1;
        }
        if (i->mod == 3 && p) return 0;
        o(j, a_ins(8, d, 1, from(j, i, 8, V0), 0));
        return 1;
    case 0x117:
        if (i->mod == 3 || p > P_66) return 0;
        o(j, a_dupe(8, V0, d, 1));
        j_vstore(j, 8, V0, i);
        return 1;
    case 0x128:
        if (p > P_66) return 0;
        goto load;
    case 0x129: case 0x12b:
        if (p > P_66 || (op == 0x12b && i->mod == 3)) return 0;
        goto store;
    case 0x16f:
        if (p == P_NONE || p == P_F2) return 0;
        goto load;
    case 0x17f:
        if (p == P_NONE || p == P_F2) return 0;
        goto store;
    case 0x1e7:
        if (p != P_66 || i->mod == 3) return 0;
        goto store;
    case 0x1f0:
        if (p != P_F2 || i->mod == 3) return 0;
        goto load;
    case 0x22a:
        if (p != P_66 || i->mod == 3) return 0;
        goto load;
    case 0x16e:
        if (p != P_66) return 0;
        if (i->mod == 3) o(j, a_fmov_to(i->osz == 8, d, G(i->rm)));
        else j_vload(j, i->osz == 8 ? 8 : 4, d, i);
        return 1;
    case 0x17e:
        if (p == P_F3) {
            if (i->mod == 3) o(j, 0x5e080400u | VX(i->rm) << 5 | d); /* mov d, v.d[0] */
            else j_vload(j, 8, d, i);
            return 1;
        }
        if (p != P_66) return 0;
        if (i->mod == 3) o(j, a_fmov_from(i->osz == 8, rw(j, i->rm), d));
        else j_vstore(j, i->osz == 8 ? 8 : 4, d, i);
        return 1;
    case 0x1d6:
        if (p != P_66) return 0;
        if (i->mod == 3) o(j, 0x5e080400u | d << 5 | VX(i->rm));
        else j_vstore(j, 8, d, i);
        return 1;
    }
    return 0;
load:
    if (i->mod != 3) j_vload(j, 16, d, i);
    else if (d != VX(i->rm)) o(j, a_vmov(d, VX(i->rm)));
    return 1;
store:
    if (i->mod != 3) j_vstore(j, 16, d, i);
    else if (d != VX(i->rm)) o(j, a_vmov(VX(i->rm), d));
    return 1;
}

/* two halves: base for the lower ones, with bit 30 for the upper ones */
static void halves(struct jit *j, uint32_t base, unsigned a, unsigned b)
{
    o(j, V3(base, 0, V1, a, b));
    o(j, V3(base | 0x40000000u, 0, V2, a, b));
}

static int integers(struct jit *j, const struct xinsn *i, unsigned d)
{
    unsigned op = i->op & 0xff, s, imm = (unsigned)i->imm & 0xff;
    if (plain[op].base) {
        s = from(j, i, 16, V0);
        if (op == 0xef && s == d) o(j, a_vzero(d));
        else o(j, V3(plain[op].base, plain[op].size, d, d, s));
        return 1;
    }
    switch (op) {
    case 0x63: case 0x67: case 0x6b: {
        uint32_t base = op == 0x63 ? 0x0e214800u : op == 0x67 ? 0x2e212800u : 0x0e614800u;
        s = from(j, i, 16, V0);
        o(j, base | d << 5 | V1);
        o(j, base | 0x40000000u | s << 5 | V1);
        o(j, a_vmov(d, V1));
        return 1;
    }
    case 0x70: shuffle(j, d, from(j, i, 16, V0), imm); return 1;
    case 0x71: case 0x72: case 0x73: {
        unsigned g = i->reg & 7, size = op - 0x70;
        s = VX(i->rm);
        if (i->mod != 3) return 0;
        if (op == 0x73 && (g == 3 || g == 7)) {
            if (!imm) return 1;
            if (imm > 15) {
                o(j, a_vzero(s));
                return 1;
            }
            o(j, a_vzero(V7));
            o(j, g == 3 ? a_ext(s, s, V7, imm) : a_ext(s, V7, s, 16 - imm));
            return 1;
        }
        if ((g != 2 && g != 4 && g != 6) || (g == 4 && size == 3)) return 0;
        shift_by(j, s, size, g == 2 ? 1 : g == 4 ? 2 : 0, imm);
        return 1;
    }
    case 0xd1: case 0xd2: case 0xd3: j_vshift(j, d, op & 3, 1, from(j, i, 16, V0), 0); return 1;
    case 0xe1: case 0xe2: j_vshift(j, d, op & 3, 2, from(j, i, 16, V0), 0); return 1;
    case 0xf1: case 0xf2: case 0xf3: j_vshift(j, d, op & 3, 0, from(j, i, 16, V0), 0); return 1;
    case 0xc4:
        insert(j, i, d, 2, imm & 7);
        return 1;
    case 0xc5:
        if (i->mod != 3) return 0;
        o(j, a_umov(2, rw(j, i->reg), VX(i->rm), imm & 7));
        return 1;
    case 0xd7:
        if (i->mod != 3) return 0;
        byte_mask(j, rw(j, i->reg), VX(i->rm));
        return 1;
    case 0xdf:
        s = from(j, i, 16, V0);
        o(j, V3(V_BIC, 0, d, s, d));
        return 1;
    case 0xe4: case 0xe5:
        s = from(j, i, 16, V0);
        halves(j, op == 0xe5 ? 0x0e60c000u : 0x2e60c000u, d, s);
        o(j, V3(UZP2, 1, d, V1, V2));
        return 1;
    case 0xf5:
        s = from(j, i, 16, V0);
        halves(j, 0x0e60c000u, d, s);
        o(j, V3(V_ADDP, 2, d, V1, V2));
        return 1;
    case 0xf4:
        s = from(j, i, 16, V0);
        o(j, V3(UZP1, 2, V1, d, d));
        o(j, V3(UZP1, 2, V2, s, s));
        o(j, V3(0x2ea0c000u, 0, d, V1, V2));
        return 1;
    case 0xf6:
        s = from(j, i, 16, V0);
        o(j, V3(0x6e207400u, 0, V1, d, s));
        o(j, V2(0x6e202800u, 0, V1, V1));
        o(j, V2(0x6e202800u, 1, V1, V1));
        o(j, V2(0x6e202800u, 2, d, V1));
        return 1;
    }
    return 0;
}

static int later(struct jit *j, const struct xinsn *i, unsigned d)
{
    unsigned op = i->op, s, imm = (unsigned)i->imm & 0xff, k;
    if (op < 0x242 && plain38[op & 0xff].base) {
        s = from(j, i, 16, V0);
        o(j, V3(plain38[op & 0xff].base, plain38[op & 0xff].size, d, d, s));
        return 1;
    }
    switch (op) {
    case 0x200:
        s = from(j, i, 16, V0);
        o(j, 0x4f04e5e0u | V7); /* movi #0x8f */
        o(j, V3(V_AND, 0, V7, V7, s));
        o(j, V3(V_TBL, 0, d, d, V7));
        return 1;
    case 0x203: case 0x205: case 0x206: case 0x207:
        s = from(j, i, 16, V0);
        k = op == 0x206 ? 2 : 1;
        o(j, V3(UZP1, k, V1, d, s));
        o(j, V3(UZP2, k, V2, d, s));
        o(j, V3(op == 0x203 ? 0x4e200c00u : op == 0x207 ? 0x4e202c00u : 0x6e208400u, k, d, V1, V2));
        return 1;
    case 0x204:
        s = from(j, i, 16, V0);
        o(j, 0x2f08a400u | d << 5 | V1); /* the unsigned bytes, the signed ones, and the same of the upper halves */
        o(j, 0x0f08a400u | s << 5 | V2);
        o(j, 0x6f08a400u | d << 5 | V3);
        o(j, 0x4f08a400u | s << 5 | V4);
        o(j, V3(0x4e209c00u, 1, V1, V1, V2));
        o(j, V3(0x4e209c00u, 1, V3, V3, V4));
        o(j, V3(UZP1, 1, V2, V1, V3));
        o(j, V3(UZP2, 1, V4, V1, V3));
        o(j, V3(0x4e200c00u, 1, d, V2, V4));
        return 1;
    case 0x208: case 0x209: case 0x20a:
        j_vsign(j, d, from(j, i, 16, V0), op & 3, 0);
        return 1;
    case 0x20b:
        s = from(j, i, 16, V0);
        halves(j, 0x0e60c000u, d, s);
        o(j, 0x0f118c00u | V1 << 5 | d);
        o(j, 0x4f118c00u | V2 << 5 | d);
        return 1;
    case 0x210: case 0x214: case 0x215:
        s = from(j, i, 16, V0);
        k = op == 0x210 ? 8 : op == 0x214 ? 32 : 64;
        o(j, 0x4f000400u | (2 * k - (k - 1)) << 16 | VX(0) << 5 | V7);
        o(j, V3(V_BIT, 0, d, s, V7));
        return 1;
    case 0x217: {
        unsigned live = j_live(j);
        s = from(j, i, 16, V0);
        if (live & LV_C) {
            o(j, V3(V_BIC, 0, V1, s, d));
            o(j, V3(0x6ea0a400u, 0, V1, V1, V1));
            o(j, a_fmov_from(1, T1, V1));
            o(j, a_addi(1, 1, 1, ZR, T1, 0, 0));
            o(j, a_cset(T1, C_EQ));
        }
        o(j, V3(V_AND, 0, V1, d, s));
        o(j, V3(0x6ea0a400u, 0, V1, V1, V1));
        o(j, a_fmov_from(1, T0, V1));
        if (live & (LV_S | LV_O)) {
            o(j, a_addi(1, 1, 1, ZR, T0, 0, 0));
            o(j, a_cset(T0, C_NE));
        }
        if (live & LV_NZCV) {
            o(j, a_addi(1, 1, 1, ZR, T0, 0, 0));
            j->fk = FK_SUB;
        }
        if (live & LV_P) o(j, a_movz(0, R_PF, 1, 0));
        if (live & LV_A) o(j, a_str(8, ZR, R_CPU, AT_J(JS_AF)));
        if (live & LV_C) {
            o(j, a_rmif(T1, 63, 2));
            j->fk = FK_ADD;
        }
        return 1;
    }
    case 0x21c: case 0x21d: case 0x21e:
        o(j, V2(0x4e20b800u, op & 3, d, from(j, i, 16, V0)));
        return 1;
    case 0x220 ... 0x225: extend(j, i, d, 1); return 1;
    case 0x230 ... 0x235: extend(j, i, d, 0); return 1;
    case 0x228:
        s = from(j, i, 16, V0);
        o(j, V3(UZP1, 2, V1, d, d));
        o(j, V3(UZP1, 2, V2, s, s));
        o(j, V3(0x0ea0c000u, 0, d, V1, V2));
        return 1;
    case 0x241: /* the smallest of eight and its number */
        s = from(j, i, 16, V0);
        o(j, V2(0x6e31a800u, 1, V1, s)); /* uminv */
        o(j, V2(0x4e020400u, 0, V2, V1)); /* dup */
        o(j, V3(0x6e208c00u, 1, V2, V2, s));
        o(j, V2(0x0e212800u, 0, V2, V2)); /* xtn */
        o(j, a_fmov_from(1, T0, V2));
        o(j, a_rbit(1, T0, T0));
        o(j, a_clz(1, T0, T0));
        o(j, a_umov(2, T1, V1, 0));
        o(j, a_logic(0, L_ORR, 0, T0, T1, T0, LSL, 13));
        o(j, a_fmov_to(0, d, T0));
        return 1;
    case 0x22b:
        s = from(j, i, 16, V0);
        o(j, 0x2e612800u | d << 5 | V1);
        o(j, 0x6e612800u | s << 5 | V1);
        o(j, a_vmov(d, V1));
        return 1;
    case 0x308 ... 0x30b: {
        static const uint32_t vector[4] = {0x4e218800, 0x4e219800, 0x4ea18800, 0x4ea19800}, scalar[4] = {0x1e244000, 0x1e254000, 0x1e24c000, 0x1e25c000};
        int dbl = op & 1;
        j_need_fp(j);
        if (op < 0x30a) {
            o(j, V2(imm & 4 ? 0x6ea19800u : vector[imm & 3], dbl, d, from(j, i, 16, V0)));
        } else {
            int direct = j_afp(j) || alone(j, i, dbl);
            o(j, a_f1(imm & 4 ? 0x1e27c000u : scalar[imm & 3], dbl, direct ? d : V1, from(j, i, dbl ? 8 : 4, V0)));
            if (!direct) o(j, a_ins(dbl ? 8 : 4, d, 0, V1, 0));
        }
        return 1;
    }
    case 0x340: case 0x341: {
        int dbl = op & 1;
        uint64_t v[2] = {0, 0};
        if (!j_afp(j)) return 0;
        j_need_fp(j);
        s = from(j, i, 16, V0);
        o(j, V3(0x6e20dc00u, dbl, V1, d, s));
        for (k = 0; k < (dbl ? 2u : 4u); ++k) if (imm >> (4 + k) & 1) v[dbl ? k : k / 2] |= dbl ? ~0ull : 0xffffffffull << (32 * (k & 1));
        if (~v[0] || ~v[1]) {
            j_vconst(j, V7, v[0], v[1]);
            o(j, V3(V_AND, 0, V1, V1, V7));
        }
        o(j, V3(0x6e20d400u, dbl, V1, V1, V1)); /* faddp */
        if (!dbl) o(j, V3(0x6e20d400u, 0, V1, V1, V1));
        v[0] = v[1] = 0;
        for (k = 0; k < (dbl ? 2u : 4u); ++k) if (imm >> k & 1) v[dbl ? k : k / 2] |= dbl ? ~0ull : 0xffffffffull << (32 * (k & 1));
        if (~v[0] || ~v[1]) {
            j_vconst(j, V7, v[0], v[1]);
            o(j, V3(V_AND, 0, V1, V1, V7));
        }
        o(j, a_vmov(d, V1));
        return 1;
    }
    case 0x30c: case 0x30d: case 0x30e: {
        unsigned lanes = op == 0x30c ? 4 : op == 0x30d ? 2 : 8, sz = 16 / lanes;
        s = from(j, i, 16, V0);
        imm &= (1u << lanes) - 1;
        if (__builtin_popcount(imm) > 2 && imm != (1u << lanes) - 1) {
            uint8_t mask[16];
            uint64_t v[2];
            for (k = 0; k < 16; ++k) mask[k] = imm >> (k / sz) & 1 ? 0xff : 0;
            memcpy(v, mask, 16);
            j_vconst(j, V7, v[0], v[1]);
            o(j, V3(V_BIT, 0, d, s, V7));
        } else if (imm == (1u << lanes) - 1) {
            if (d != s) o(j, a_vmov(d, s));
        } else {
            for (k = 0; k < lanes; ++k) if (imm >> k & 1) o(j, a_ins(sz, d, k, s, k));
        }
        return 1;
    }
    case 0x30f:
        s = from(j, i, 16, V0);
        if (imm < 16) {
            o(j, a_ext(d, s, d, imm));
        } else if (imm < 32) {
            o(j, a_vzero(V7));
            o(j, a_ext(d, d, V7, imm - 16));
        } else {
            o(j, a_vzero(d));
        }
        return 1;
    case 0x314: extract(j, i, d, 1, imm & 15); return 1;
    case 0x315: extract(j, i, d, 2, imm & 7); return 1;
    case 0x316: extract(j, i, d, i->osz == 8 ? 8 : 4, imm & (i->osz == 8 ? 1 : 3)); return 1;
    case 0x317: extract(j, i, d, 4, imm & 3); return 1;
    case 0x320: insert(j, i, d, 1, imm & 15); return 1;
    case 0x322: insert(j, i, d, i->osz == 8 ? 8 : 4, imm & (i->osz == 8 ? 1 : 3)); return 1;
    case 0x321:
        if (i->mod == 3) {
            if (imm & 15) {
                o(j, a_vmov(V0, d));
                o(j, a_ins(4, V0, imm >> 4 & 3, VX(i->rm), imm >> 6));
                for (k = 0; k < 4; ++k) if (imm >> k & 1) o(j, a_insr(4, V0, k, ZR));
                o(j, a_vmov(d, V0));
            } else {
                o(j, a_ins(4, d, imm >> 4 & 3, VX(i->rm), imm >> 6));
            }
        } else {
            o(j, a_ins(4, d, imm >> 4 & 3, from(j, i, 4, V0), 0));
            for (k = 0; k < 4; ++k) if (imm >> k & 1) o(j, a_insr(4, d, k, ZR));
        }
        return 1;
    }
    return 0;
}

int j_sse(struct jit *j, const struct xinsn *i)
{
    unsigned op = i->op, p = prefix(i), d = VX(i->reg), s;
    int fp = x64_uses_fp(i), dbl;
    if (i->pfx & PFX_LOCK) return 0;
    if (op >= 0x200 && p == P_66) return later(j, i, d);
    if (op >= 0x200) return p == P_NONE && (op < 0x220 || op == 0x30f) ? j_mmx(j, i) : 0;
    if ((p == P_NONE && ((op >= 0x160 && op <= 0x17f) || (op >= 0x1d1 && op != 0x1e6 && op != 0x1f7) || op == 0x1c4 || op == 0x1c5)) || (op == 0x1d6 && p != P_66))
        return j_mmx(j, i);
    if (fp) j_need_fp(j);
    switch (op) {
    case 0x110 ... 0x113: case 0x116: case 0x117: case 0x128: case 0x129: case 0x12b: case 0x16f: case 0x17f: case 0x1e7: case 0x1f0:
    case 0x16e: case 0x17e: case 0x1d6:
        return move(j, i, p, d);
    case 0x114: case 0x115:
        if (p > P_66) return 0;
        s = from(j, i, 16, V0);
        o(j, V3(op & 1 ? ZIP2 : ZIP1, p ? 3 : 2, d, d, s));
        return 1;
    case 0x12a: case 0x12c: case 0x12d: case 0x15a: case 0x15b: case 0x1e6:
        return convert(j, i, p, d);
    case 0x12e: case 0x12f: {
        unsigned live = j_live(j);
        if (p > P_66) return 0;
        s = from(j, i, p ? 8 : 4, V0);
        o(j, 0x1e202000u | p << 22 | s << 16 | d << 5);
        j->fk = FK_FCMP;
        if (live & LV_A) o(j, a_str(8, ZR, R_CPU, AT_J(JS_AF)));
        return 1;
    }
    case 0x150:
        if (i->mod != 3 || p > P_66) return 0;
        s = VX(i->rm);
        if (p) {
            o(j, 0x6f410400u | s << 5 | V0); /* ushr .2d #63 */
            o(j, a_umov(8, T0, V0, 0));
            o(j, a_umov(8, T1, V0, 1));
            o(j, a_logic(0, L_ORR, 0, rw(j, i->reg), T0, T1, LSL, 1));
        } else {
            j_vconst(j, V7, 0x0000000200000001ull, 0x0000000800000004ull);
            o(j, V2(0x4e20a800u, 2, V0, s));
            o(j, V3(V_AND, 0, V0, V0, V7));
            o(j, V2(0x4e31b800u, 2, V0, V0));
            o(j, a_fmov_from(0, rw(j, i->reg), V0));
        }
        return 1;
    case 0x154: case 0x155: case 0x156: case 0x157:
        if (p > P_66) return 0;
        s = from(j, i, 16, V0);
        if (op == 0x157 && s == d) o(j, a_vzero(d));
        else if (op == 0x155) o(j, V3(V_BIC, 0, d, s, d));
        else o(j, V3(op == 0x154 ? V_AND : op == 0x156 ? V_ORR : V_EOR, 0, d, d, s));
        return 1;
    case 0x151: case 0x158: case 0x159: case 0x15c ... 0x15f: return calculate(j, i, p, d);
    case 0x152: return estimate(j, i, p, d, 1);
    case 0x153: return estimate(j, i, p, d, 0);
    case 0x17c:
        if (p != P_66 && p != P_F2) return 0;
        s = from(j, i, 16, V0);
        o(j, V3(0x6e20d400u, p == P_66, j_afp(j) ? d : V1, d, s));
        if (!j_afp(j)) only_numbers(j, i, V1, p == P_66, 0, 1);
        return 1;
    case 0x17d:
        if (p != P_66 && p != P_F2) return 0;
        s = from(j, i, 16, V0);
        dbl = p == P_66;
        o(j, V3(UZP1, dbl ? 3 : 2, V1, d, s));
        o(j, V3(UZP2, dbl ? 3 : 2, V2, d, s));
        o(j, V3(0x4ea0d400u, dbl, j_afp(j) ? d : V1, V1, V2));
        if (!j_afp(j)) only_numbers(j, i, V1, dbl, 0, 1);
        return 1;
    case 0x1d0:
        if (p != P_66 && p != P_F2) return 0;
        s = from(j, i, 16, V0);
        dbl = p == P_66;
        o(j, V3(0x4ea0d400u, dbl, V1, d, s));
        o(j, V3(0x4e20d400u, dbl, V2, d, s));
        o(j, a_ins(dbl ? 8 : 4, V2, 0, V1, 0));
        if (!dbl) o(j, a_ins(4, V2, 2, V1, 2));
        if (j_afp(j)) o(j, a_vmov(d, V2));
        else only_numbers(j, i, V2, dbl, 0, 1);
        return 1;
    case 0x1c2: {
        unsigned how = (unsigned)i->imm & 7;
        dbl = p == P_66 || p == P_F2;
        s = from(j, i, p < P_F3 ? 16 : dbl ? 8 : 4, V0);
        if (p < P_F3) {
            compare(j, V1, d, s, how, dbl);
            o(j, a_vmov(d, V1));
        } else {
            compare(j, V1, d, s, how, dbl);
            o(j, a_ins(dbl ? 8 : 4, d, 0, V1, 0));
        }
        return 1;
    }
    case 0x1c6:
        if (p > P_66) return 0;
        s = from(j, i, 16, V0);
        if (!p) {
            if (s == V0 && !(((i->imm & 0xff) == 0x44) || ((i->imm & 0xff) == 0xee))) {
                o(j, a_vmov(V2, V0));
                s = V2;
            }
            shuffle_two(j, d, s, (unsigned)i->imm & 0xff);
            return 1;
        }
        switch (i->imm & 3) {
        case 0: o(j, V3(ZIP1, 3, d, d, s)); break;
        case 1: o(j, a_ext(d, d, s, 8)); break;
        case 2: o(j, a_ins(8, d, 1, s, 1)); break;
        default: o(j, V3(ZIP2, 3, d, d, s));
        }
        return 1;
    case 0x170:
        if (p == P_66) return integers(j, i, d);
        if (p == P_NONE) return 0;
        shuffle_half(j, d, from(j, i, 16, V0), (unsigned)i->imm & 0xff, p == P_F3);
        return 1;
    }
    return p == P_66 ? integers(j, i, d) : 0;
}

void j_narrow(struct jit *j, const struct xinsn *i, uint32_t only8, uint32_t only4)
{
    unsigned op = i->op, p = prefix(i);
    uint32_t reg = 1u << i->reg, rm = i->mod == 3 ? 1u << i->rm : 0, to = reg;
    int one = p >= P_F3, keeps8 = 0, keeps4 = 0, new8 = 0, new4 = 0;
    if ((p == P_NONE && op >= 0x160) || (p != P_66 && op == 0x1d6)) op = 0; /* MMX */
    switch (op) {
    case 0x110:
        if (one) {
            keeps8 = 1;
            keeps4 = p == P_F3;
            if (i->mod != 3) new8 = 1, new4 = keeps4;
            break;
        }
        goto copy;
    case 0x111:
        if (i->mod != 3) return;
        to = rm;
        if (one) keeps8 = 1, keeps4 = p == P_F3;
        break;
    case 0x128: case 0x16f:
    copy:
        if (i->mod == 3) {
            new8 = only8 >> i->rm & 1;
            new4 = only4 >> i->rm & 1;
        }
        break;
    case 0x113: case 0x117: case 0x129: case 0x12b: case 0x17f: case 0x1e7:
        if (i->mod != 3) return;
        to = rm;
        break;
    case 0x12c: case 0x12d: case 0x12e: case 0x12f: case 0x150: return;
    case 0x12a: case 0x151: case 0x158: case 0x159: case 0x15c ... 0x15f:
        keeps8 = one;
        keeps4 = p == P_F3;
        break;
    case 0x15a:
        keeps8 = one;
        keeps4 = p == P_F2;
        break;
    case 0x30a: keeps8 = keeps4 = 1; break;
    case 0x30b: case 0x154: case 0x1db: keeps8 = 1; break;
    case 0x157: case 0x1ef: new8 = new4 = rm == reg && p < P_F3; break;
    case 0x16e:
        new8 = 1;
        new4 = i->osz != 8;
        break;
    case 0x17e:
        if (p != P_F3) return;
        new8 = 1;
        break;
    case 0x1d6:
        if (i->mod != 3) return;
        to = rm;
        new8 = 1;
        break;
    default: to = reg | rm;
    }
    j->only8 = (only8 & (keeps8 ? ~0u : ~to)) | (new8 ? to : 0);
    j->only4 = (only4 & (keeps4 ? ~0u : ~to)) | (new4 ? to : 0);
}
