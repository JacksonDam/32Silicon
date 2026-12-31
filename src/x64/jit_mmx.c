#include "jit.h"

/* The MMX registers are the fractions of the x87 ones, in memory. ENGINE holds the address of the engine's part. */
enum { ENGINE = T4 };

#define AT_E(member) ((unsigned)offsetof(struct xengine, member))
#define AT_MM(n) (AT_E(st) + 16 * ((n) & 7))
#define HALF_OF(base) ((base) & ~0x40000000u)

static void begin(struct jit *j) { o(j, a_ldr(8, ENGINE, R_CPU, offsetof(struct x64_cpu, engine))); }

/* after the last access that may fault */
static void enter(struct jit *j)
{
    if (j->mmx) return;
    o(j, a_str(1, ZR, ENGINE, AT_E(top)));
    o(j, a_str(1, ZR, ENGINE, AT_E(empty)));
    j->mmx = 1u << 8;
}

static void put(struct jit *j, unsigned n, unsigned v)
{
    enter(j);
    o(j, a_vstr(8, v, ENGINE, AT_MM(n)));
    if (j->mmx >> (n & 7) & 1) return;
    o(j, a_movn(0, T0, 0, 0));
    o(j, a_str(2, T0, ENGINE, AT_MM(n) + 8));
    j->mmx |= 1u << (n & 7);
}

/* fldcw, fnstcw and fnstsw, which functions put around conversions; the rest of x87 is left to the interpreter */
int j_x87(struct jit *j, const struct xinsn *i)
{
    unsigned g = i->reg & 7, slow, back;
    if (i->op == 0xdf && i->mod == 3 && g == 4 && !(i->rm & 7)) {
        begin(j);
        o(j, a_ldr(2, T0, ENGINE, AT_E(sw)));
        o(j, a_ldr(1, T1, ENGINE, AT_E(top)));
        o(j, a_bfm(0, BFM, T0, T1, 21, 2));
        o(j, a_bfm(1, BFM, rw(j, X_RAX), T0, 0, 15));
        return 1;
    }
    if (i->mod == 3 || i->op != 0xd9 || (g != 5 && g != 7)) return 0;
    if (g == 7) {
        struct jmem m = j_mem(j, i, 2);
        begin(j);
        o(j, a_ldr(2, T0, ENGINE, AT_E(cw)));
        j_store(j, 2, T0, m);
        return 1;
    }
    slow = j_label(j);
    back = j_label(j);
    j_load(j, 2, T0, j_mem(j, i, 2));
    o(j, a_logici(0, L_AND, T1, T0, a_bitmask(0, 0x3f)));
    o(j, a_addi(0, 1, 0, T1, T1, 0x3f, 0));
    j_branch(j, a_cbz(0, 1, T1, 0), slow); /* an exception that is not masked */
    begin(j);
    o(j, a_logici(0, L_AND, T0, T0, a_bitmask(0, 0x1fff)));
    o(j, a_logici(0, L_AND, T0, T0, a_bitmask(0, ~0xc0u)));
    o(j, a_logici(0, L_ORR, T0, T0, a_bitmask(0, 0x40)));
    o(j, a_str(2, T0, ENGINE, AT_E(cw)));
    o(j, a_ldr(2, T0, ENGINE, AT_E(sw)));
    o(j, a_logici(0, L_AND, T0, T0, a_bitmask(0, ~0x00800080u)));
    o(j, a_logici(0, L_AND, T0, T0, a_bitmask(0, 0x7fff)));
    o(j, a_str(2, T0, ENGINE, AT_E(sw)));
    j_interpret_cold(j, i, slow, back);
    j_place(j, back);
    return 1;
}

static unsigned get(struct jit *j, unsigned n, unsigned v)
{
    o(j, a_vldr(8, v, ENGINE, AT_MM(n)));
    return v;
}

static unsigned operand(struct jit *j, const struct xinsn *i, unsigned sz, unsigned v)
{
    if (i->mod == 3) return get(j, i->rm, v);
    j_vload(j, sz, v, i);
    return v;
}

static int shift(struct jit *j, const struct xinsn *i, unsigned size, int right, int by_register)
{
    unsigned bits = 8u << size, n = (unsigned)i->imm & 0xff, r = by_register ? i->reg : i->rm;
    if (by_register) {
        operand(j, i, 8, V1);
        get(j, r, V0);
        j_vshift(j, V0, size, right, V1, 1);
    } else {
        get(j, r, V0);
        if (n >= bits && right != 2) {
            o(j, a_vzero(V0));
        } else if (n) {
            if (n > bits) n = bits;
            uint32_t base = right == 1 ? 0x2f000400u : right == 2 ? 0x0f000400u : 0x0f005400u;
            if (size == 3) base |= 0x50000000u;
            o(j, base | (right ? 2 * bits - n : bits + n) << 16 | V0 << 5 | V0);
        }
    }
    put(j, r, V0);
    return 1;
}

int j_mmx(struct jit *j, const struct xinsn *i)
{
    unsigned op = i->op, sz = i->osz == 8 ? 8 : 4, imm = (unsigned)i->imm & 0xff, k;
    int swap = i->pfx & PFX_F3, back = i->pfx & PFX_F2;
    struct jthree t;
    if (i->pfx & PFX_LOCK) return 0;
    if (swap || back) {
        if (op != 0x1d6 || i->mod != 3 || (swap && back)) return 0;
        begin(j);
        if (swap) {
            get(j, i->rm, VX(i->reg));
            enter(j);
        } else {
            put(j, i->reg, VX(i->rm));
        }
        return 1;
    }
    switch (op) {
    case 0x16f:
        begin(j);
        put(j, i->reg, operand(j, i, 8, V0));
        return 1;
    case 0x17f: case 0x1e7:
        if (op == 0x1e7 && i->mod == 3) return 0;
        begin(j);
        get(j, i->reg, V0);
        if (i->mod == 3) {
            put(j, i->rm, V0);
        } else {
            j_vstore(j, 8, V0, i);
            enter(j);
        }
        return 1;
    case 0x16e:
        if (i->mod != 3) j_vload(j, sz, V0, i);
        else o(j, a_fmov_to(sz == 8, V0, G(i->rm)));
        begin(j);
        put(j, i->reg, V0);
        return 1;
    case 0x17e:
        begin(j);
        get(j, i->reg, V0);
        if (i->mod != 3) j_vstore(j, sz, V0, i);
        else o(j, a_fmov_from(sz == 8, rw(j, i->rm), V0));
        enter(j);
        return 1;
    case 0x177:
        begin(j);
        o(j, a_movz(0, T0, 0xff, 0));
        o(j, a_str(1, T0, ENGINE, AT_E(empty)));
        j->mmx = 0;
        return 1;
    case 0x171: case 0x172: case 0x173: {
        unsigned g = i->reg & 7;
        if (i->mod != 3 || (g != 2 && g != 4 && g != 6) || (g == 4 && op == 0x173)) return 0;
        begin(j);
        return shift(j, i, op & 3, g == 2 ? 1 : g == 4 ? 2 : 0, 0);
    }
    case 0x1d1: case 0x1d2: case 0x1d3: begin(j); return shift(j, i, op & 3, 1, 1);
    case 0x1e1: case 0x1e2: begin(j); return shift(j, i, op & 3, 2, 1);
    case 0x1f1: case 0x1f2: case 0x1f3: begin(j); return shift(j, i, op & 3, 0, 1);
    case 0x1c5: case 0x1d7:
        if (i->mod != 3) return 0;
        begin(j);
        get(j, i->rm, V0);
        if (op == 0x1c5) {
            o(j, a_umov(2, rw(j, i->reg), V0, imm & 3));
        } else {
            j_vconst(j, V7, 0x8040201008040201ull, 0x8040201008040201ull);
            o(j, V2(0x0e20a800u, 0, V0, V0));
            o(j, V3(0x0e201c00u, 0, V0, V0, V7));
            o(j, V2(0x0e31b800u, 0, V0, V0));
            o(j, a_fmov_from(0, rw(j, i->reg), V0));
        }
        enter(j);
        return 1;
    case 0x1c4:
        if (i->mod != 3) j_load(j, 2, T1, j_mem(j, i, 2));
        begin(j);
        get(j, i->reg, V0);
        o(j, a_insr(2, V0, imm & 3, i->mod == 3 ? G(i->rm) : T1));
        put(j, i->reg, V0);
        return 1;
    }

    /* the others: a register and an operand of 8 bytes, or of 4 for the lower halves */
    t = j_plain(op);
    switch (op) {
    case 0x16c: case 0x16d: return 0;
    case 0x163: case 0x167: case 0x16b: case 0x170: case 0x1df: case 0x1e4: case 0x1e5: case 0x1f4 ... 0x1f6: case 0x200: case 0x203 ... 0x20b:
    case 0x21c ... 0x21e: case 0x30f:
        break;
    default: if (!t.base) return 0;
    }
    begin(j);
    operand(j, i, op >= 0x160 && op <= 0x162 ? 4 : 8, V1);
    get(j, i->reg, V0);
    if (t.base) {
        if (t.size == 3) o(j, (t.base | 0x50000000u) | 3u << 22 | V1 << 16 | V0 << 5 | V0);
        else o(j, V3(HALF_OF(t.base), t.size, V0, V0, V1));
        put(j, i->reg, V0);
        return 1;
    }
    switch (op) {
    case 0x163: case 0x167: case 0x16b:
        o(j, a_ins(8, V0, 1, V1, 0));
        o(j, (op == 0x163 ? 0x0e214800u : op == 0x167 ? 0x2e212800u : 0x0e614800u) | V0 << 5 | V0);
        break;
    case 0x170: {
        uint64_t v = 0;
        for (k = 0; k < 4; ++k) v |= (uint64_t)(0x0100 + 0x0202 * (imm >> (2 * k) & 3)) << (16 * k);
        j_vconst(j, V7, v, 0);
        o(j, V3(0x0e000000u, 0, V0, V1, V7));
        break;
    }
    case 0x1df: o(j, V3(0x0e601c00u, 0, V0, V1, V0)); break;
    case 0x1e4: case 0x1e5:
        o(j, V3(op == 0x1e5 ? 0x0e60c000u : 0x2e60c000u, 0, V0, V0, V1));
        o(j, V3(0x4e005800u, 1, V0, V0, V0));
        break;
    case 0x1f5:
        o(j, V3(0x0e60c000u, 0, V0, V0, V1));
        o(j, V3(0x4e20bc00u, 2, V0, V0, V0));
        break;
    case 0x1f4: o(j, V3(0x2ea0c000u, 0, V0, V0, V1)); break;
    case 0x1f6:
        o(j, V3(0x2e207400u, 0, V0, V0, V1));
        o(j, 0x2e303800u | V0 << 5 | V0);
        break;
    case 0x200:
        o(j, 0x0f04e4e0u | V7); /* movi #0x87 */
        o(j, V3(0x0e201c00u, 0, V7, V7, V1));
        o(j, V3(0x0e000000u, 0, V0, V0, V7));
        break;
    case 0x203: case 0x205: case 0x206: case 0x207:
        k = op == 0x206 ? 2 : 1;
        o(j, V3(0x0e001800u, k, V2, V0, V1));
        o(j, V3(0x0e005800u, k, V3, V0, V1));
        o(j, V3(op == 0x203 ? 0x0e200c00u : op == 0x207 ? 0x0e202c00u : 0x2e208400u, k, V0, V2, V3));
        break;
    case 0x204:
        o(j, 0x2f08a400u | V0 << 5 | V0);
        o(j, 0x0f08a400u | V1 << 5 | V1);
        o(j, V3(0x4e209c00u, 1, V0, V0, V1));
        o(j, V3(0x4e001800u, 1, V1, V0, V0));
        o(j, V3(0x4e005800u, 1, V2, V0, V0));
        o(j, V3(0x0e200c00u, 1, V0, V1, V2));
        break;
    case 0x208: case 0x209: case 0x20a: j_vsign(j, V0, V1, op & 3, 1); break;
    case 0x20b:
        o(j, V3(0x0e60c000u, 0, V0, V0, V1));
        o(j, 0x0f118c00u | V0 << 5 | V0);
        break;
    case 0x21c: case 0x21d: case 0x21e: o(j, V2(0x0e20b800u, op & 3, V0, V1)); break;
    case 0x30f:
        if (imm < 8) {
            o(j, 0x2e000000u | V0 << 16 | imm << 11 | V1 << 5 | V0);
        } else if (imm < 16) {
            o(j, a_vzero(V7));
            o(j, 0x2e000000u | V7 << 16 | (imm - 8) << 11 | V0 << 5 | V0);
        } else {
            o(j, a_vzero(V0));
        }
        break;
    }
    put(j, i->reg, V0);
    return 1;
}
