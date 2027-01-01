/* The arm64 block translator. interp.c includes this file once, after the uop handlers. */

#include "../bridge/bridge.h"

#include <dlfcn.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <sys/sysctl.h>
#include <unwind.h>

enum {
    JIT_SIZE = 64u << 20,
    JIT_STUB_BYTES = 4096,
    JIT_SITE_BYTES = 32,
    /* A block's straight code goes to the first part of a piece of the code memory, its slow paths, exits and constants
       to the other part: what runs all the time is then closer together, and conditional branches reach both. */
    JIT_PIECE = 1u << 20,
    JIT_PIECE_HOT = 640u << 10,
    JIT_MAX_LITS = 512,
    JIT_MAX_EXITS = 160,
};

#define JG(r) (19u + (unsigned)(r))
enum { JX = 27, JMB = 28, JZR = 31 };

enum { CEQ, CNE, CHS, CLO, CMI, CPL, CVS, CVC, CHI, CLS, CGE, CLT, CGT, CLE };
enum { JC_NONE = -1, JC_ALWAYS = 14, JC_NEVER = 16, JC_REG = 17 };

enum { FK_UNKNOWN, FK_ADD, FK_ADC, FK_SUB, FK_SBB, FK_LOGIC, FK_INC, FK_DEC, FK_SZP, FK_FCMP, FK_EFL, FK_ANY };

_Static_assert(offsetof(struct icpu, lf_op) == offsetof(struct icpu, lf_word) &&
                   offsetof(struct icpu, lf_size) == offsetof(struct icpu, lf_word) + 1 &&
                   offsetof(struct icpu, lf_res) == offsetof(struct icpu, lf_word) + 4 &&
                   offsetof(struct icpu, lf_a) == offsetof(struct icpu, lf_res) + 4 &&
                   offsetof(struct icpu, lf_cin) == offsetof(struct icpu, lf_a) + 4,
               "lazy flag layout");

/* A translation. Its two parts are given from jit_base, what lies in the arena from there (0: none), and the places in
   the code in instructions, counted through the first part, then the other. */
struct jmap {
    uint32_t code, cold_code;
    uint32_t block;
    uint32_t older;       /* the translation this one replaced */
    uint32_t fx;
    uint16_t len;         /* of both parts */
    uint16_t cold;        /* where the slow paths begin */
    uint16_t entry;       /* where branches enter that leave the xmm registers of wide in full in v8+r */
    uint16_t post;        /* the third place besides the start and entry that code goes to, or 0 */
    uint16_t stale[2];    /* where the start, and the other two, go when the guest code changes */
    uint16_t miss;        /* where it goes for another state of the x87 stack */
    uint16_t check_xmm;
    uint8_t need, wide;   /* the ones whose high half the block reads before it writes them, and what wide holds of them */
    uint8_t tries : 7;
    uint8_t poly : 1;     /* entered for one state of the x87 stack only: see jit_fx_version */
    uint8_t n;
    uint8_t spots[];      /* see jmap_pack */
};

/* the guest instruction that the code from off on belongs to, and the xmm registers held there */
struct jspot {
    uint16_t off, xmm;
    uint32_t eip;
};

/* Where the x87 stack and the mm registers are at one point of a translation (jit_fx.h). Bit masks are by physical
   stack slot, or by mm register for mm (held in v24+r) and mmd (and newer than memory). */
struct jfx {
    uint8_t tags;          /* whether top and empty are known (FX_KNOWN), expected (FX_GUESS) or only in memory (FX_ASK) */
    uint8_t top, empty;
    uint8_t ftags;         /* memory is known to hold ftop and fempty */
    uint8_t ftop, fempty;
    uint8_t c1, c1reg;     /* the C1 status bit: C1_* */
    uint8_t cwk;           /* the control word is cw (1), or rounds to nearest with cw's precision (2) */
    uint8_t dirty, quiet;  /* held slots newer than memory; never a signalling NaN */
    uint8_t mm, mmd;
    uint8_t marks, fmark;  /* slots an MMX instruction wrote: MMX_MARK is still to be stored, or is in memory */
    uint8_t pad;
    uint16_t cw;
    uint8_t reg[8];        /* the v register that holds a slot, or 0 */
};
enum { FX_ASK, FX_GUESS, FX_KNOWN };
/* C1 is right in memory, is zero there, is zero but not yet there, or follows from rounding c1reg */
enum { C1_FILE, C1_ZERO, C1_CLEAR, C1_F32, C1_ROUND };

struct jfxmap {
    struct fx_entry entry;
    uint32_t n;
    struct { uint32_t off; struct jfx fx; } e[];
};

static int jit_enabled;
static uint32_t jit_threshold;
static FILE *jit_dump;
static FILE *jit_map;
static uint32_t jit_dump_eip;
/* With FEAT_AFP, translated SSE arithmetic runs with FPCR.AH (x86 NaN, min/max and tininess rules), FZ for FTZ,
   FIZ for DAZ and RMode for RC, indexed by RC | FTZ << 2 | DAZ << 3 (S32_JIT_MXCSR=lazy: only in blocks translated
   while MXCSR is not in its default mode).
   The M1 and M2 have no FEAT_AFP (S32_JIT_MXCSR=noafp: act like them), and FZ flushes operands and results
   there. It stands for FTZ and for FTZ with DAZ, so with FTZ alone denormal operands are flushed too, and so are
   results that x86 rounds up to the smallest normal number. Blocks are translated for this mode when they meet it.
   NaN results and DAZ alone are left to the interpreter. */
static int jit_mxg;
static int jit_ah;
static int jit_glazy;
static uint32_t jit_fpcr_tab[16];
enum { JMX_G = 0x80, JMX_TRIED = 0x40, JMX_COUNT = 0x3f, JMX_RETRANSLATE = 2 };
enum { JFX_ASK = 0x80, JFX_NOLOOP = 0x40, JFX_POLY = 0x20, JFX_COUNT = 0x0f, JFX_RETRANSLATE = 2, JFX_GIVE_UP = 8 };
enum { JCOLD_MX = 1, JCOLD_NAN = 2, JCOLD_FX = 3, JCOLD_FXMID = 4, JCOLD_FXLOOP = 5, JCOLD_FXVALUE = 6 };
static pthread_mutex_t jit_dump_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t jit_stub_glue, jit_stub_glue_any, jit_stub_pure, jit_stub_enter, jit_stub_restore, jit_stub_exit, jit_stub_direct,
    jit_stub_indirect, jit_stub_keep, jit_stub_slot, jit_stub_stale, jit_stub_bridge, jit_stub_bridge_ok, jit_stub_lookup,
    jit_stub_leaf_signal, jit_stubs_end, jit_cr_lo, jit_cr_hi;

typedef void jit_enter_fn(struct icpu *c, uint8_t *m, void *code);

static uint32_t arena_at(const struct ithread *t, const void *p) { return p ? (uint32_t)((const uint8_t *)p - t->arena) : 0; }
static struct jmap *jmap_in(const struct ithread *t, uint32_t at) { return at ? (struct jmap *)(void *)(t->arena + at) : NULL; }
static struct jfxmap *jmap_fx(const struct ithread *t, const struct jmap *map) { return map->fx ? (struct jfxmap *)(void *)(t->arena + map->fx) : NULL; }
static struct block *jmap_block(const struct ithread *t, const struct jmap *map) { return (struct block *)(void *)(t->arena + map->block); }
static uint32_t *jmap_code(const struct ithread *t, const struct jmap *map) { return (uint32_t *)(void *)(t->jit_base + map->code); }

/* the offset of a pc in a translation, in instructions, or ~0 if it is not in it */
static uint32_t jmap_off(const struct ithread *t, const struct jmap *map, uintptr_t pc)
{
    uintptr_t off = (pc - (uintptr_t)t->jit_base - map->code) / 4;
    if (off < map->cold) return (uint32_t)off;
    off = (pc - (uintptr_t)t->jit_base - map->cold_code) / 4;
    return off < (uintptr_t)map->len - map->cold ? map->cold + (uint32_t)off : ~0u;
}

static uint32_t *jmap_at(const struct ithread *t, const struct jmap *map, uint32_t off)
{
    return (uint32_t *)(void *)(t->jit_base + (off < map->cold ? map->code : map->cold_code - 4 * (uint32_t)map->cold)) + off;
}

/* A spot is kept as its distance from the one before, mostly in one byte: the guest's in the low four bits, or 15 with
   the address after it; the host's in the high four, or 13 or 14 with one or two bytes after it. 15 there comes before
   a spot at which other xmm registers are held, with these in two bytes. */
enum { JSPOT_MOST = 10 };

static uint8_t *jmap_pack(uint8_t *p, const struct jspot *s, unsigned n, struct jspot last)
{
    for (; n--; last = *s++) {
        uint32_t eip = s->eip - last.eip, off = (uint16_t)(s->off - last.off);
        if (s->xmm != last.xmm) {
            *p++ = 0xf0;
            memcpy(p, &s->xmm, 2);
            p += 2;
        }
        *p++ = (uint8_t)((off < 13 ? off : off < 256 ? 13 : 14) << 4 | (eip < 15 ? eip : 15));
        if (off >= 13) *p++ = (uint8_t)off;
        if (off >= 256) *p++ = (uint8_t)(off >> 8);
        if (eip < 15) continue;
        memcpy(p, &s->eip, 4);
        p += 4;
    }
    return p;
}

struct jwalk {
    const uint8_t *p;
    unsigned left;
    struct jspot at; /* first how a translation starts */
};

static struct jwalk jmap_walk(const struct ithread *t, const struct jmap *map)
{
    return (struct jwalk){map->spots, map->n, {0, map->check_xmm, jmap_block(t, map)->start}};
}

static int jmap_next(struct jwalk *w)
{
    if (!w->left) return 0;
    --w->left;
    if (*w->p == 0xf0) {
        memcpy(&w->at.xmm, w->p + 1, 2);
        w->p += 3;
    }
    unsigned off = *w->p >> 4, eip = *w->p & 15;
    ++w->p;
    if (off >= 13) {
        int wide = off == 14;
        off = *w->p++;
        if (wide) off |= (unsigned)*w->p++ << 8;
    }
    w->at.off = (uint16_t)(w->at.off + off);
    w->at.eip += eip;
    if (eip == 15) {
        memcpy(&w->at.eip, w->p, 4);
        w->p += 4;
    }
    return 1;
}

static size_t jmap_size(const struct ithread *t, const struct jmap *map)
{
    struct jwalk w = jmap_walk(t, map);
    while (jmap_next(&w)) {}
    return (size_t)(w.p - (const uint8_t *)map);
}

/* the last spot at or before instruction off; returns how many there are up to there. next, if any, is the one after them. */
static unsigned jmap_find(const struct ithread *t, const struct jmap *map, uint32_t off, struct jspot *found, struct jspot *next)
{
    struct jwalk w = jmap_walk(t, map);
    unsigned k = 0;
    if (next) next->eip = 0;
    for (*found = w.at; jmap_next(&w); *found = w.at, ++k) {
        if (w.at.off <= off) continue;
        if (next) *next = w.at;
        break;
    }
    return k;
}

/* ---- encoders ---- */

static inline uint32_t a_movw(int x, unsigned opc, unsigned rd, unsigned imm, unsigned hw)
{
    static const uint32_t base[3] = {0x12800000u, 0x52800000u, 0x72800000u};
    return base[opc] | (x ? 0x80000000u : 0) | hw << 21 | (imm & 0xffffu) << 5 | rd;
}
#define A_MOVN 0
#define A_MOVZ 1
#define A_MOVK 2

static inline uint32_t a_addi(int x, unsigned op, unsigned rd, unsigned rn, unsigned imm12, unsigned sh)
{
    static const uint32_t base[4] = {0x11000000u, 0x31000000u, 0x51000000u, 0x71000000u};
    return base[op] | (x ? 0x80000000u : 0) | sh << 22 | (imm12 & 0xfffu) << 10 | rn << 5 | rd;
}
enum { AS_ADD, AS_ADDS, AS_SUB, AS_SUBS };

static inline uint32_t a_addr(int x, unsigned op, unsigned rd, unsigned rn, unsigned rm, unsigned sh, unsigned amt)
{
    static const uint32_t base[4] = {0x0B000000u, 0x2B000000u, 0x4B000000u, 0x6B000000u};
    return base[op] | (x ? 0x80000000u : 0) | sh << 22 | rm << 16 | (amt & 63u) << 10 | rn << 5 | rd;
}
enum { SH_LSL, SH_LSR, SH_ASR };

static inline uint32_t a_logr(int x, unsigned op, int inv, unsigned rd, unsigned rn, unsigned rm, unsigned sh, unsigned amt)
{
    static const uint32_t base[4] = {0x0A000000u, 0x2A000000u, 0x4A000000u, 0x6A000000u};
    return base[op] | (x ? 0x80000000u : 0) | (inv ? 0x00200000u : 0) | sh << 22 | rm << 16 | (amt & 63u) << 10 |
           rn << 5 | rd;
}
enum { LG_AND, LG_ORR, LG_EOR, LG_ANDS };

static inline uint32_t a_logi(int x, unsigned op, unsigned rd, unsigned rn, uint32_t enc)
{
    static const uint32_t base[4] = {0x12000000u, 0x32000000u, 0x52000000u, 0x72000000u};
    return base[op] | (x ? 0x80000000u : 0) | enc | rn << 5 | rd;
}

static int bitmask_enc(uint64_t v, int x, uint32_t *enc)
{
    if (!x) v = (v & 0xffffffffu) | (v << 32);
    if (v == 0 || v == ~UINT64_C(0)) return 0;
    unsigned e = 64;
    while (e > 2) {
        unsigned h = e / 2;
        uint64_t mask = (UINT64_C(1) << h) - 1;
        if ((v & mask) != ((v >> h) & mask)) break;
        e = h;
    }
    uint64_t emask = e == 64 ? ~UINT64_C(0) : (UINT64_C(1) << e) - 1;
    uint64_t p = v & emask;
    unsigned k = (unsigned)__builtin_popcountll(p);
    uint64_t ones = k == 64 ? ~UINT64_C(0) : (UINT64_C(1) << k) - 1;
    for (unsigned r = 0; r < e; ++r) {
        uint64_t rot = r ? (((p << r) | (p >> (e - r))) & emask) : p;
        if (rot == ones) {
            unsigned n = e == 64;
            if (!x && n) return 0;
            unsigned imms = ((~(2 * e - 1)) & 0x3fu) | (k - 1);
            if (e == 64) imms = k - 1;
            *enc = n << 22 | r << 16 | imms << 10;
            return 1;
        }
    }
    return 0;
}

static inline uint32_t a_bfm(int x, unsigned op, unsigned rd, unsigned rn, unsigned immr, unsigned imms)
{
    static const uint32_t base[3] = {0x13000000u, 0x33000000u, 0x53000000u};
    return base[op] | (x ? 0x80400000u : 0) | immr << 16 | imms << 10 | rn << 5 | rd;
}
enum { BF_SBFM, BF_BFM, BF_UBFM };

static inline uint32_t a_shv(int x, unsigned op, unsigned rd, unsigned rn, unsigned rm)
{
    return 0x1AC02000u | (x ? 0x80000000u : 0) | rm << 16 | op << 10 | rn << 5 | rd;
}

static inline uint32_t a_madd(int x, int sub, unsigned rd, unsigned rn, unsigned rm, unsigned ra)
{
    return 0x1B000000u | (x ? 0x80000000u : 0) | (sub ? 0x8000u : 0) | rm << 16 | ra << 10 | rn << 5 | rd;
}

static inline uint32_t a_mull(int is_signed, unsigned rd, unsigned rn, unsigned rm)
{
    return (is_signed ? 0x9B200000u : 0x9BA00000u) | rm << 16 | 31u << 10 | rn << 5 | rd;
}

static inline uint32_t a_div(int x, int is_signed, unsigned rd, unsigned rn, unsigned rm)
{
    return (is_signed ? 0x1AC00C00u : 0x1AC00800u) | (x ? 0x80000000u : 0) | rm << 16 | rn << 5 | rd;
}

static inline uint32_t a_csel(int x, unsigned op, unsigned rd, unsigned rn, unsigned rm, unsigned cond)
{
    static const uint32_t base[4] = {0x1A800000u, 0x1A800400u, 0x5A800000u, 0x5A800400u};
    return base[op] | (x ? 0x80000000u : 0) | rm << 16 | cond << 12 | rn << 5 | rd;
}

static inline uint32_t a_ccmp(int x, unsigned rn, unsigned rm, unsigned nzcv, unsigned cond)
{
    return 0x7A400000u | (x ? 0x80000000u : 0) | rm << 16 | cond << 12 | rn << 5 | nzcv;
}

static inline uint32_t a_ccmpi(int x, unsigned rn, unsigned imm5, unsigned nzcv, unsigned cond)
{
    return 0x7A400800u | (x ? 0x80000000u : 0) | (imm5 & 31u) << 16 | cond << 12 | rn << 5 | nzcv;
}

static inline uint32_t a_adc(int x, unsigned op, unsigned rd, unsigned rn, unsigned rm)
{
    static const uint32_t base[4] = {0x1A000000u, 0x3A000000u, 0x5A000000u, 0x7A000000u};
    return base[op] | (x ? 0x80000000u : 0) | rm << 16 | rn << 5 | rd;
}
enum { AC_ADC, AC_ADCS, AC_SBC, AC_SBCS };

#define A_CFINV 0xD500401Fu
#define A_DMB_ISH 0xD5033BBFu
#define A_DMB_ISHLD 0xD50339BFu

/* size: 0 byte, 1 half, 2 word, 3 double; op: 0 store, 1 load, 2 signed load to w */
static inline uint32_t a_ldst(unsigned size, unsigned op, unsigned rt, unsigned rn, unsigned off)
{
    static const uint32_t base[4] = {0x39000000u, 0x79000000u, 0xB9000000u, 0xF9000000u};
    static const uint32_t opc[3] = {0, 0x00400000u, 0x00C00000u};
    return base[size] | opc[op] | ((off >> size) & 0xfffu) << 10 | rn << 5 | rt;
}

static inline uint32_t a_ldstr(unsigned size, unsigned op, unsigned rt, unsigned rn, unsigned rm)
{
    static const uint32_t base[4] = {0x38204800u, 0x78204800u, 0xB8204800u, 0xF8204800u};
    static const uint32_t opc[3] = {0, 0x00400000u, 0x00C00000u};
    return base[size] | opc[op] | rm << 16 | rn << 5 | rt;
}

/* [xn, wm, uxtw #size] */
static inline uint32_t a_ldstr_s(unsigned size, unsigned op, unsigned rt, unsigned rn, unsigned rm)
{
    return a_ldstr(size, op, rt, rn, rm) | 0x1000u;
}

static inline uint32_t a_ldur(unsigned size, unsigned op, unsigned rt, unsigned rn, int off)
{
    static const uint32_t base[4] = {0x38000000u, 0x78000000u, 0xB8000000u, 0xF8000000u};
    static const uint32_t opc[3] = {0, 0x00400000u, 0x00C00000u};
    return base[size] | opc[op] | ((uint32_t)off & 0x1ffu) << 12 | rn << 5 | rt;
}

/* ldapur (acquire) and stlur (release), with a_ldur's operands */
static inline uint32_t a_ldord(unsigned size, unsigned op, unsigned rt, unsigned rn, int off)
{
    return a_ldur(size, op, rt, rn, off) ^ 0x21000000u;
}
static inline int a_is_ldord(uint32_t insn) { return (insn & 0x3F200C00u) == 0x19000000u; }

static inline uint32_t a_ldp(int x, int load, unsigned rt, unsigned rt2, unsigned rn, int off)
{
    uint32_t base = x ? (load ? 0xA9400000u : 0xA9000000u) : (load ? 0x29400000u : 0x29000000u);
    int scale = x ? 8 : 4;
    return base | ((uint32_t)(off / scale) & 0x7fu) << 15 | rt2 << 10 | rn << 5 | rt;
}

static inline uint32_t a_b(int32_t off) { return 0x14000000u | ((uint32_t)(off >> 2) & 0x3ffffffu); }
static inline uint32_t a_bl(int32_t off) { return 0x94000000u | ((uint32_t)(off >> 2) & 0x3ffffffu); }
static inline uint32_t a_bcond(int32_t off, unsigned cond) { return 0x54000000u | ((uint32_t)(off >> 2) & 0x7ffffu) << 5 | cond; }
static inline uint32_t a_cbz(int nz, int32_t off, unsigned rt) { return (nz ? 0x35000000u : 0x34000000u) | ((uint32_t)(off >> 2) & 0x7ffffu) << 5 | rt; }
static inline uint32_t a_br(unsigned rn) { return 0xD61F0000u | rn << 5; }
static inline uint32_t a_blr(unsigned rn) { return 0xD63F0000u | rn << 5; }
static inline uint32_t a_ret(void) { return 0xD65F03C0u; }
static inline uint32_t a_adr(int32_t off, unsigned rd) { return 0x10000000u | ((uint32_t)off & 3u) << 29 | ((uint32_t)(off >> 2) & 0x7ffffu) << 5 | rd; }
static inline uint32_t a_adrp(int32_t pages, unsigned rd) { return 0x90000000u | ((uint32_t)pages & 3u) << 29 | ((uint32_t)(pages >> 2) & 0x7ffffu) << 5 | rd; }
static inline uint32_t a_cmp_uxtw(unsigned rn, unsigned rm) { return 0xEB204000u | rm << 16 | rn << 5 | 31u; }
static inline uint32_t a_ldrlit(int x, int32_t off, unsigned rt) { return (x ? 0x58000000u : 0x18000000u) | ((uint32_t)(off >> 2) & 0x7ffffu) << 5 | rt; }
/* a branch of any kind but tbz, aimed at another distance; and whether it reaches that far */
static inline uint32_t a_retarget(uint32_t insn, int32_t off)
{
    if ((insn & 0x7C000000u) == 0x14000000u) return (insn & 0xFC000000u) | ((uint32_t)(off >> 2) & 0x3ffffffu);
    return (insn & 0xFF00001Fu) | ((uint32_t)(off >> 2) & 0x7ffffu) << 5;
}
static inline int a_reaches(uint32_t insn, int32_t off) { return (insn & 0x7C000000u) == 0x14000000u || (off >= -(1 << 20) && off < 1 << 20); }
static inline uint32_t a_mov(int x, unsigned rd, unsigned rm) { return a_logr(x, LG_ORR, 0, rd, JZR, rm, 0, 0); }

/* FP/SIMD; vsz: 2 single, 3 double, 4 quad */
static inline uint32_t a_vldst(unsigned vsz, int load, unsigned rt, unsigned rn, unsigned off)
{
    static const uint32_t base[5] = {0, 0, 0xBD000000u, 0xFD000000u, 0x3D800000u};
    return base[vsz] | (load ? 0x00400000u : 0) | ((off >> vsz) & 0xfffu) << 10 | rn << 5 | rt;
}

/* a pair of q registers; off in bytes */
static inline uint32_t a_vldpq(int load, unsigned rt, unsigned rt2, unsigned rn, int off)
{
    return (load ? 0xAD400000u : 0xAD000000u) | ((uint32_t)(off / 16) & 0x7fu) << 15 | rt2 << 10 | rn << 5 | rt;
}
static inline uint32_t a_vldstr(unsigned vsz, int load, unsigned rt, unsigned rn, unsigned rm)
{
    static const uint32_t base[5] = {0, 0, 0xBC204800u, 0xFC204800u, 0x3CA04800u};
    return base[vsz] | (load ? 0x00400000u : 0) | rm << 16 | rn << 5 | rt;
}

/* op: 0 mul, 1 div, 2 add, 3 sub */
static inline uint32_t a_farith(int dbl, unsigned op, unsigned rd, unsigned rn, unsigned rm)
{
    return 0x1E200800u | (dbl ? 0x00400000u : 0) | op << 12 | rm << 16 | rn << 5 | rd;
}

static inline uint32_t a_fcmp(int dbl, unsigned rn, unsigned rm)
{
    return 0x1E202000u | (dbl ? 0x00400000u : 0) | rm << 16 | rn << 5;
}

static inline uint32_t a_scvtf(int dbl, unsigned rd, unsigned rn) { return (dbl ? 0x1E620000u : 0x1E220000u) | rn << 5 | rd; }
static inline uint32_t a_fcvtzs64(int dbl, unsigned rd, unsigned rn) { return (dbl ? 0x9E780000u : 0x9E380000u) | rn << 5 | rd; }
static inline uint32_t a_fcvt(int to_dbl, unsigned rd, unsigned rn) { return (to_dbl ? 0x1E22C000u : 0x1E624000u) | rn << 5 | rd; }
static inline uint32_t a_fmov_sw(unsigned rd, unsigned rn) { return 0x1E270000u | rn << 5 | rd; }

/* op: 0 and, 1 bic, 2 orr, 3 eor */
static inline uint32_t a_vlogic(unsigned op, unsigned rd, unsigned rn, unsigned rm)
{
    static const uint32_t base[4] = {0x4E201C00u, 0x4E601C00u, 0x4EA01C00u, 0x6E201C00u};
    return base[op] | rm << 16 | rn << 5 | rd;
}

static inline uint32_t a_cmp_sxtw(unsigned rn, unsigned rm) { return 0xEB20C000u | rm << 16 | rn << 5 | 31u; }
static inline uint32_t a_stp_pre(unsigned rt, unsigned rt2, unsigned rn, int off)
{
    return 0xA9800000u | ((uint32_t)(off / 8) & 0x7fu) << 15 | rt2 << 10 | rn << 5 | rt;
}

static inline uint32_t a_ldp_post(unsigned rt, unsigned rt2, unsigned rn, int off)
{
    return 0xA8C00000u | ((uint32_t)(off / 8) & 0x7fu) << 15 | rt2 << 10 | rn << 5 | rt;
}

static inline uint32_t a_fpp(int load, unsigned rt, unsigned rt2, unsigned rn, int off)
{
    return (load ? 0x6D400000u : 0x6D000000u) | ((uint32_t)(off / 8) & 0x7fu) << 15 | rt2 << 10 | rn << 5 | rt;
}


static inline uint32_t a_ins_d0(unsigned vd, unsigned vn) { return 0x6E080400u | vn << 5 | vd; }
static inline uint32_t a_ins_s0(unsigned vd, unsigned vn) { return 0x6E040400u | vn << 5 | vd; }
/* a_vmov is renamed away, this takes as long as an addition */
static inline uint32_t a_fmov_dd(unsigned vd, unsigned vn) { return 0x1E604000u | vn << 5 | vd; }
static inline uint32_t a_fmov_ss(unsigned vd, unsigned vn) { return 0x1E204000u | vn << 5 | vd; }
static inline uint32_t a_vmov(unsigned vd, unsigned vn) { return 0x4EA01C00u | vn << 16 | vn << 5 | vd; }
static inline uint32_t a_movi0(unsigned vd) { return 0x6F00E400u | vd; }
static inline uint32_t a_fmov_ws(unsigned rd, unsigned vn) { return 0x1E260000u | vn << 5 | rd; }
static inline uint32_t a_fmov_dx(unsigned vd, unsigned rn) { return 0x9E670000u | rn << 5 | vd; }
static inline uint32_t a_fmov_xd(unsigned rd, unsigned vn) { return 0x9E660000u | vn << 5 | rd; }
static inline uint32_t a_fabs_d(unsigned vd, unsigned vn) { return 0x1E60C000u | vn << 5 | vd; }
static inline uint32_t a_ld1_d1(unsigned vt, unsigned rn) { return 0x4D408400u | rn << 5 | vt; }
static inline uint32_t a_fcsel(int dbl, unsigned rd, unsigned rn, unsigned rm, unsigned cond)
{
    return 0x1E200C00u | (dbl ? 0x00400000u : 0) | rm << 16 | cond << 12 | rn << 5 | rd;
}
static inline uint32_t a_fsqrt(int dbl, unsigned rd, unsigned rn) { return (dbl ? 0x1E61C000u : 0x1E21C000u) | rn << 5 | rd; }
static inline uint32_t a_add_uxtw(unsigned rd, unsigned rn, unsigned rm) { return 0x8B204000u | rm << 16 | rn << 5 | rd; }
/* x rd = x rn + (w rm, sign- or zero-extended) << amt */
static inline uint32_t a_add_xw(int sign, unsigned rd, unsigned rn, unsigned rm, unsigned amt) { return 0x8B204000u | (sign ? 0x8000u : 0u) | rm << 16 | amt << 10 | rn << 5 | rd; }
static inline uint32_t a_rbit(unsigned rd, unsigned rn) { return 0x5AC00000u | rn << 5 | rd; }
static inline uint32_t a_clz(unsigned rd, unsigned rn) { return 0x5AC01000u | rn << 5 | rd; }
static inline uint32_t a_mrs_fpcr(unsigned rt) { return 0xD53B4400u | rt; }
static inline uint32_t a_msr_nzcv(unsigned rt) { return 0xD51B4200u | rt; }
static inline uint32_t a_rmif(unsigned rn, unsigned shift, unsigned mask) { return 0xBA000400u | shift << 15 | rn << 5 | mask; }
static inline uint32_t a_msr_fpcr(unsigned rt) { return 0xD51B4400u | rt; }

/* ---- translation context ---- */

struct jexit {
    uint32_t *site;
    uint32_t target;
    void *code;
    uint8_t full;
};

/* a guest register's value: value id plus off; id 0 is the constant zero */
struct jvn {
    uint32_t id, off;
};

/* what x8+k caches: x28 + uxtw(b + (i << s) + d) of the values b and i; on is 2 when part of d was added after the
   uxtw */
struct jbc {
    uint32_t b, i, d;
    uint8_t s, on;
};

/* the same from registers, 8 for none */
struct jbr {
    uint8_t on, b, i, s;
    uint32_t d;
};

struct jctx {
    _Alignas(16) uint8_t work[sizeof(struct block) + (BLOCK_INSNS + 1) * sizeof(struct uop)]; /* b, with all its uops */
    struct ithread *t;
    struct block *b;
    uint32_t *base;
    uint32_t *p;
    uint32_t *limit;
    uint8_t *data;
    uint8_t *data_end;
    int fail;
    int fk;
    unsigned fsz;
    struct jvn fres; /* the result, for flags of a 32-bit one, while a register may hold it */
    unsigned from;   /* a register to use for the first operand, which a move just before was to copy */
    int nzcv;
    int mx_ok;
    int fcw_ok, fsingle; /* the control word was tested, and is for single precision */
    int gmode;
    int solo;
    int wp;
    int fps;
    int fpz_used;
    unsigned uop_index;
    unsigned nlit;
    uint64_t lit[JIT_MAX_LITS];
    unsigned nlfix;
    struct { uint32_t *at; unsigned idx; int adr; } lfix[JIT_MAX_LITS];
    unsigned nex;
    struct jexit ex[JIT_MAX_EXITS];
    unsigned nfb;
    uop_fn *fb[16];
    uint32_t fbeip[16];
    unsigned ncold;
    struct jcold {
        uint32_t *site[4];
        unsigned nsite;
        const struct uop *u;
        uop_fn *fn;
        uint32_t *resume;
        int term;
        int fix;
        uint8_t mx;
        uint8_t fps_after;
        uint8_t xs_at[8];
        uint8_t xs_after[8];
        struct jbr bc_after[7];
        struct jfx fx_at;
        struct jfx fx_after;
    } cold[JIT_MAX_EXITS];
    struct jfx fx;
    struct jfx fx_first;
    struct jfx fx_end;
    struct jfx fx_loop;
    int fx_poly;
    struct jfxmap *fxmap;
    unsigned fxmap_cap;
    uint16_t fx_cw;
    int fx_cwset;
    int fx_c1set;
    int fx_calls;
    int fx_asked;
    uint8_t xs[8];
    uint8_t xs_end[8];
    uint8_t xs_loop[8];
    uint8_t xwide[8];
    uint8_t xz[8];
    struct jbc bc[7];
    struct jvn vn[9];
    uint32_t vn_next;
    uint8_t bc_aligned[7];
    uint32_t bc_used[7];
    uint32_t bc_clock;
    uint8_t bc_uop[7];
    uint8_t bc_pin;
    uint8_t bc_pin_regs;
    uint8_t bc_scratch;
    uint8_t bc_need;
    uint8_t gwrites;
    uint8_t hot_calls;
    unsigned nkc;
    struct { uint32_t v; uint16_t n; uint8_t host; } kc[8];
    unsigned nkb;
    struct { int32_t off; uint8_t g; uint8_t n; uint8_t host; } kb[8];
    unsigned indexed;
    uint8_t ga[8], ga_base, ga_low;
    int loop;
    int self_loop;
    int in_cold;
    uint32_t *cold_base;
    int stores;
    int calls;
    int mx_used;
    int mx_ops;                        /* operations whose results depend on g-mode */
    int fcw_used;
    uop_fn *fail_fn;
    uint32_t *loop_head;
    uint32_t *post_check;
    uint32_t leaf_stub; /* called without looking at its bytes */
    uint8_t need, hi_set;
    struct jspot spot[BLOCK_INSNS + 9];
    unsigned nspot;
    uint32_t cold_off;
    _Alignas(struct jfxmap) uint8_t fxwork[sizeof(struct jfxmap) + (BLOCK_INSNS + 9) * sizeof(((struct jfxmap *)0)->e[0])];
    unsigned merged;
    int lz_cur;
    int lz_emit;
    int lz_redo;
    int flags_seen;                    /* a guest fault handler has run: it may look at flags the program never reads */
    uint16_t lout;
    uint8_t lz_skip[BLOCK_INSNS + 1];
    uint8_t ld_plain[BLOCK_INSNS + 1]; /* loads that need no acquire: see j_dep_plan */
    int dep_exit;                      /* 1: the branch's target needs a barrier for one of them, 2: its other way */
    uint32_t look_lo, look_hi;         /* static code outside the block that the translation relies on */
    uint32_t look_gen;
    int look;                          /* the block is dropped when that code changes, so it may be relied on */
    uint16_t lv[BLOCK_INSNS + 1];
};

/* a skipped lazy store turned out to be read: the block is translated again with it */
static void j_lz_use(struct jctx *j)
{
    if (j->lz_cur < 0) return;
    j->lz_skip[j->lz_cur] = 0;
    j->lz_redo = 1;
    j->lz_cur = -1;
}

/* the flags read from uop k on before something writes them */
static uint16_t j_live_from(const struct jctx *j, unsigned k)
{
    if (j->flags_seen) return F_ARITH;
    return k < j->b->nuop ? j->lv[k] : j->lout;
}

static uint16_t j_live_after(const struct jctx *j)
{
    return j_live_from(j, j->uop_index + 1);
}

/* a C call, slow path or possibly faulting guest access sees the lazy fields while flags are live */
static void j_lz_obs(struct jctx *j)
{
    if (j->lz_cur >= 0 && !j->in_cold && j->lz_cur != (int)j->uop_index && j_live_from(j, j->uop_index)) j_lz_use(j);
}

/* x8..x14 cache the host addresses of memory operands within a block, so a second access near one is one load or
   store. They are named by the values the operand's registers hold, not by the registers: any write gives a register
   a new value, and the uops that copy one or add a constant to it say so with j_vn_is.
   A block that loops to itself without calls keeps some there from before the loop on (bc_pin): the bases of registers
   it does not write, base + displacement of operands (kb), and constants it needs in a register (kc). */
enum { JBC_FIRST = 8, JBC_COUNT = 7, JBC_ALL = (1 << JBC_COUNT) - 1 };

static void j_vn_new(struct jctx *j, unsigned g)
{
    j->vn[g].id = ++j->vn_next;
    j->vn[g].off = 0;
}

static struct jvn j_vn(const struct jctx *j, unsigned g, uint32_t add)
{
    struct jvn v = j->vn[g];
    v.off += add;
    return v;
}

static void j_vn_is(struct jctx *j, unsigned g, struct jvn v)
{
    j->vn[g] = v;
}

static void j_bc_clear(struct jctx *j)
{
    for (unsigned k = 0; k < JBC_COUNT; ++k) j->bc[k].on = 0;
    memset(j->ga, 0, sizeof(j->ga));
    for (unsigned g = 0; g < 8; ++g) j_vn_new(j, g);
}

static void j_bc_call(struct jctx *j)
{
    if (!j->in_cold) {
        j->hot_calls = 1;
        if (j->bc_pin) j->fail = 1;
    }
    j_bc_clear(j);
}

static inline void j_bc_kill(struct jctx *j, unsigned r)
{
    if (r >= 19 && r <= 26) {
        j->ga[r - 19] = 0;
        j_vn_new(j, r - 19);
        if (j->in_cold) return;
        j->gwrites |= (uint8_t)(1u << (r - 19));
        if ((j->bc_pin_regs >> (r - 19)) & 1) j->fail = 1;
    } else if (r >= JBC_FIRST && r < JBC_FIRST + JBC_COUNT) {
        j->bc[r - JBC_FIRST].on = 0;
        if (j->in_cold) return;
        j->bc_scratch |= (uint8_t)(1u << (r - JBC_FIRST));
        if ((j->bc_pin >> (r - JBC_FIRST)) & 1) j->fail = 1;
    }
}

/* a register that holds value id, 8 for none, 9 when there is no such register */
static unsigned j_vn_reg(const struct jctx *j, uint32_t id)
{
    if (!id) return 8;
    for (unsigned g = 0; g < 8; ++g)
        if (j->vn[g].id == id) return g;
    return 9;
}

/* how to compute entry k from the registers again; an entry no register can give is dropped, and one that
   j_pin_values gives is left to it */
static struct jbr j_bc_recipe(struct jctx *j, unsigned k)
{
    struct jbc *c = &j->bc[k];
    struct jbr r = {0, 8, 8, c->s, 0};
    if (!c->on || c->on == 3) return r;
    unsigned b = j_vn_reg(j, c->b), i = j_vn_reg(j, c->i);
    if (b > 8 || i > 8) {
        c->on = 0;
        return r;
    }
    r.on = 1;
    r.b = (uint8_t)b;
    r.i = (uint8_t)i;
    r.d = c->d - j->vn[b].off - (j->vn[i].off << c->s);
    return r;
}

/* the general registers an instruction may write, over-approximated */
static void j_bc_watch(struct jctx *j, uint32_t insn)
{
    unsigned rt = insn & 31u, rn = (insn >> 5) & 31u;
    if ((insn & 0x7C000000u) == 0x14000000u) {
        if (insn & 0x80000000u) j_bc_call(j);
        return;
    }
    if ((insn & 0x1C000000u) == 0x14000000u) {
        if ((insn & 0xFFFFFC1Fu) == 0xD63F0000u) j_bc_call(j);
        else if ((insn & 0xFFF00000u) == 0xD5300000u) j_bc_kill(j, rt);
        return;
    }
    if ((insn & 0x0E000000u) == 0x0E000000u) {
        if ((insn & 0x5F20FC00u) == 0x1E200000u) {
            unsigned opc = (insn >> 16) & 7u;
            if (opc != 2 && opc != 3 && opc != 7) j_bc_kill(j, rt);
        } else if ((insn & 0x9FE0FC00u) == 0x0E002C00u || (insn & 0x9FE0FC00u) == 0x0E003C00u) {
            j_bc_kill(j, rt);
        }
        return;
    }
    if ((insn & 0x0A000000u) != 0x08000000u) {
        j_bc_kill(j, rt);
        return;
    }
    int vec = (insn & 0x04000000u) != 0;
    if ((insn & 0x3A000000u) == 0x38000000u) {
        if (!vec && ((insn & 0x00C00000u) || (insn & 0x01200000u) == 0x00200000u)) j_bc_kill(j, rt);
        if (!(insn & 0x01200000u) && (insn & 0x400u)) j_bc_kill(j, rn);
        return;
    }
    if ((insn & 0x3A000000u) == 0x28000000u) {
        if ((insn & 0x00400000u) && !vec) {
            j_bc_kill(j, rt);
            j_bc_kill(j, (insn >> 10) & 31u);
        }
        if (insn & 0x00800000u) j_bc_kill(j, rn);
        return;
    }
    if (a_is_ldord(insn)) {
        if (insn & 0x00C00000u) j_bc_kill(j, rt);
        return;
    }
    if ((insn & 0x3B000000u) == 0x18000000u) {
        if (!vec) j_bc_kill(j, rt);
        return;
    }
    if ((insn & 0xBE000000u) == 0x0C000000u) {
        if (insn & 0x00800000u) j_bc_kill(j, rn);
        return;
    }
    j_bc_kill(j, rt);
    j_bc_kill(j, rn);
    j_bc_kill(j, (insn >> 10) & 31u);
    j_bc_kill(j, (insn >> 16) & 31u);
}

#include "jit_solo.h"
#include "jit_private.h"

static inline void jw(struct jctx *j, uint32_t insn)
{
    if ((insn & 0x3B200C00u) == 0x38200800u) {
        unsigned rn = (insn >> 5) & 31u;
        if (!(insn & 0x00400000u) && (rn == JMB || rn == 17)) j->stores = 1;
    } else if ((insn & 0x3F200C00u) == 0x38200000u || (insn & 0x3FA07C00u) == 0x08A07C00u ||
               (insn & 0x3FE00C00u) == 0x19000000u) {
        j->stores = 1;
    }
    if (j->lz_cur >= 0 && (insn & 0x0a000000u) == 0x08000000u) {
        unsigned rn = (insn >> 5) & 31u;
        if (rn == JMB || rn == 16 || (rn >= JBC_FIRST && rn < JBC_FIRST + JBC_COUNT) || a_is_ldord(insn)) j_lz_obs(j);
    }
    j_bc_watch(j, insn);
    if (j->solo && a_is_ldord(insn) && j->p < j->limit) {
        jit_solo_mark(j->t, j->p);
        insn ^= 0x21000000u;
    }
    if (j->p < j->limit) *j->p++ = insn;
    else j->fail = 1;
}

static inline int32_t jdist(const uint32_t *from, const void *to)
{
    return (int32_t)((const uint8_t *)to - (const uint8_t *)from);
}

static void *jdata(struct jctx *j, size_t size)
{
    size = (size + 15) & ~(size_t)15;
    if ((size_t)(j->data_end - j->data) < size) {
        j->fail = 1;
        return NULL;
    }
    void *p = j->data;
    j->data += size;
    return p;
}

static unsigned jlit(struct jctx *j, uint64_t value)
{
    for (unsigned k = 0; k < j->nlit; ++k)
        if (j->lit[k] == value) return k;
    if (j->nlit >= JIT_MAX_LITS) {
        j->fail = 1;
        return 0;
    }
    j->lit[j->nlit] = value;
    return j->nlit++;
}

static void j_ldlit(struct jctx *j, unsigned rt, uint64_t value)
{
    unsigned idx = jlit(j, value);
    if (j->nlfix >= JIT_MAX_LITS) {
        j->fail = 1;
        return;
    }
    j->lfix[j->nlfix].at = j->p;
    j->lfix[j->nlfix].idx = idx;
    j->lfix[j->nlfix].adr = 0;
    j->nlfix++;
    jw(j, a_ldrlit(1, 0, rt));
}

/* q vt = the 128-bit literal hi:lo, from two consecutive pool entries */
static void j_ldlit_q(struct jctx *j, unsigned vt, uint64_t lo, uint64_t hi)
{
    unsigned idx = j->nlit;
    for (unsigned k = 0; k + 1 < j->nlit; ++k)
        if (j->lit[k] == lo && j->lit[k + 1] == hi) {
            idx = k;
            break;
        }
    if (idx == j->nlit) {
        if (j->nlit + 2 > JIT_MAX_LITS) {
            j->fail = 1;
            return;
        }
        j->lit[j->nlit++] = lo;
        j->lit[j->nlit++] = hi;
    }
    if (j->nlfix >= JIT_MAX_LITS) {
        j->fail = 1;
        return;
    }
    j->lfix[j->nlfix].at = j->p;
    j->lfix[j->nlfix].idx = idx;
    j->lfix[j->nlfix].adr = 2;
    j->nlfix++;
    jw(j, 0x9C000000u | vt);
}

/* rd = rn + v as one instruction, setting NZCV when setf, or 0 if there is none. Adding v and subtracting -v set the
   same flags unless v is zero, which is done as a subtraction. */
static uint32_t a_addsub_imm(int setf, unsigned rd, unsigned rn, uint32_t v)
{
    uint32_t n = 0u - v;
    unsigned add = setf ? AS_ADDS : AS_ADD, sub = setf ? AS_SUBS : AS_SUB;
    if (n < 4096) return a_addi(0, sub, rd, rn, n, 0);
    if (v < 4096) return a_addi(0, add, rd, rn, v, 0);
    if (!(n & 0xfffu) && n < (1u << 24)) return a_addi(0, sub, rd, rn, n >> 12, 1);
    if (!(v & 0xfffu) && v < (1u << 24)) return a_addi(0, add, rd, rn, v >> 12, 1);
    return 0;
}

static void j_mov32(struct jctx *j, unsigned rd, uint32_t v)
{
    uint32_t enc;
    if (!(v >> 16)) jw(j, a_movw(0, A_MOVZ, rd, v, 0));
    else if (!(v & 0xffffu)) jw(j, a_movw(0, A_MOVZ, rd, v >> 16, 1));
    else if ((v >> 16) == 0xffffu) jw(j, a_movw(0, A_MOVN, rd, ~v & 0xffffu, 0));
    else if ((v & 0xffffu) == 0xffffu) jw(j, a_movw(0, A_MOVN, rd, (~v >> 16) & 0xffffu, 1));
    else if (bitmask_enc(v, 0, &enc)) jw(j, a_logi(0, LG_ORR, rd, JZR, enc));
    else {
        jw(j, a_movw(0, A_MOVZ, rd, v & 0xffffu, 0));
        jw(j, a_movw(0, A_MOVK, rd, v >> 16, 1));
    }
}

/* rd = rn + v (32-bit); w17 is the scratch, so neither may be 17 when v is large */
static void j_add32(struct jctx *j, unsigned rd, unsigned rn, uint32_t v)
{
    uint32_t n = 0u - v;
    if (!v) {
        if (rd != rn) jw(j, a_mov(0, rd, rn));
    } else if (v < 4096) {
        jw(j, a_addi(0, AS_ADD, rd, rn, v, 0));
    } else if (n < 4096) {
        jw(j, a_addi(0, AS_SUB, rd, rn, n, 0));
    } else if (v < (1u << 24)) {
        jw(j, a_addi(0, AS_ADD, rd, rn, v >> 12, 1));
        if (v & 0xfffu) jw(j, a_addi(0, AS_ADD, rd, rd, v & 0xfffu, 0));
    } else if (n < (1u << 24)) {
        jw(j, a_addi(0, AS_SUB, rd, rn, n >> 12, 1));
        if (n & 0xfffu) jw(j, a_addi(0, AS_SUB, rd, rd, n & 0xfffu, 0));
    } else {
        j_mov32(j, 17, v);
        jw(j, a_addr(0, AS_ADD, rd, rn, 17, 0, 0));
    }
}

#define OFS(field) ((unsigned)offsetof(struct ithread, field))
#define COFS(field) ((unsigned)offsetof(struct icpu, field))
#define XOFS(r) (COFS(xmm) + 16u * (unsigned)(r))
#define XV(r) (8u + (unsigned)(r))

/* Within a block, xmm r may be held in v8+r: its low 64 bits (callee-saved across calls) or all 128. XS_FULL_HI: held
   in full, and only the low half may be newer than memory. */
enum { XS_NONE, XS_LO, XS_LO_DIRTY, XS_FULL, XS_FULL_HI, XS_FULL_DIRTY };

/* the guest address of a uop's memory operand, in a w register */
static unsigned j_ea(struct jctx *j, const struct uop *u)
{
    unsigned bx = u->bx, ix = u->ix, sc = u->sc;
    uint32_t disp = (uint32_t)u->disp;
    if (bx == 8 && ix == 8) {
        j_mov32(j, 16, disp);
        return 16;
    }
    if (ix == 8) {
        if (!disp) return JG(bx);
        j_add32(j, 16, JG(bx), disp);
        return 16;
    }
    jw(j, a_addr(0, AS_ADD, 16, bx == 8 ? JZR : JG(bx), JG(ix), SH_LSL, sc));
    if (disp) j_add32(j, 16, 16, disp);
    return 16;
}

/* Guest integer loads and stores are acquire and release accesses, which keep x86's order between threads, and so are
   64-bit x87 loads and stores and movhps (j_vldf_ord). Other SSE, MMX and x87 accesses, stack push/pop and rep string
   accesses are plain: each still stays on its side of the ordered store after it and the ordered load before it. x16 =
   the host address, and w16 stays the guest address, since the window is 4 GB aligned. */

static void j_ld(struct jctx *j, unsigned size, unsigned op, unsigned rt, unsigned ea)
{
    if (!jit_order) {
        jw(j, a_ldstr(size, op, rt, JMB, ea));
        return;
    }
    jw(j, a_add_uxtw(16, JMB, ea));
    jw(j, a_ldord(size, op, rt, 16, 0));
}

static inline void j_st(struct jctx *j, unsigned size, unsigned rt, unsigned ea)
{
    j_ld(j, size, 0, rt, ea);
}

static inline void j_ld_plain(struct jctx *j, unsigned size, unsigned op, unsigned rt, unsigned ea)
{
    jw(j, a_ldstr(size, op, rt, JMB, ea));
}

static inline void j_st_plain(struct jctx *j, unsigned size, unsigned rt, unsigned ea)
{
    jw(j, a_ldstr(size, 0, rt, JMB, ea));
}

/* A memory operand: a w register to index x28 with, or (folded) a cached address, an index register (1 + its number,
   0 for none) and a displacement. The index is taken as signed (uns: unsigned). c names reg + the index. Folded
   accesses can leave the 4 GB window; its guards are wide enough for that, and jit_wrap_fault makes such an access
   wrap as x86 does. */
enum { JEA_FAR = 1 << 24 };

struct jea {
    unsigned reg;
    int32_t off;
    int folded;
    unsigned index, scale, uns;
    struct jbc c;
    int own; /* a stack slot of this thread alone: a plain access will do (jit_private.h) */
};

static int jit_fold = 1;

/* whether one access reaches that far from its base register; a near one is what ordered accesses and ldur can hold */
static int j_fold_fits(int32_t off, unsigned bytes, int near_only)
{
    return (off >= -256 && off < 256) || (!near_only && off > 0 && !(off & (int32_t)(bytes - 1)) && (uint32_t)off / bytes < 4096);
}

static void j_bc_make(struct jctx *j, unsigned k, struct jbr c)
{
    unsigned h = JBC_FIRST + k, w = h;
    if (c.i != 8) {
        /* the index comes last: it is most often the value computed last */
        if (c.d && c.b != 8) j_add32(j, h, JG(c.b), c.d);
        else if (c.d) j_mov32(j, h, c.d);
        jw(j, a_addr(0, AS_ADD, h, c.d ? h : c.b == 8 ? JZR : JG(c.b), JG(c.i), SH_LSL, c.s));
    } else if (c.b == 8) {
        j_mov32(j, h, c.d);
    } else if (c.d) {
        j_add32(j, h, JG(c.b), c.d);
    } else {
        w = JG(c.b);
    }
    jw(j, a_add_uxtw(h, JMB, w));
}

/* the name of the sum of two values, the same either way round */
static struct jbc j_bc_name(struct jvn b, struct jvn i, unsigned s)
{
    struct jbc c = {b.id, i.id, b.off + (i.off << s), (uint8_t)s, 1};
    if (!s && c.b < c.i) {
        c.b = i.id;
        c.i = b.id;
    }
    return c;
}

/* the entry an access to want reaches, of those named as c, or JBC_COUNT */
static unsigned j_bc_find(const struct jctx *j, const struct jbc *c, uint32_t want, unsigned bytes, unsigned align, int near_only)
{
    unsigned k = 0;
    for (; k < JBC_COUNT; ++k) {
        const struct jbc *o = &j->bc[k];
        if (!o->on || o->b != c->b || o->i != c->i || o->s != c->s) continue;
        int32_t off = (int32_t)(want - o->d);
        if (!(align && (off & (int32_t)(align - 1))) && j_fold_fits(off, bytes, near_only)) break;
    }
    return k;
}

/* the one of them closest to want, of those less than far away */
static unsigned j_bc_closest(const struct jctx *j, const struct jbc *c, uint32_t want, unsigned align, int32_t far)
{
    unsigned at = JBC_COUNT;
    for (unsigned k = 0; k < JBC_COUNT; ++k) {
        const struct jbc *o = &j->bc[k];
        if (!o->on || o->b != c->b || o->i != c->i || o->s != c->s) continue;
        int32_t off = (int32_t)(want - o->d);
        if ((align && (off & (int32_t)(align - 1))) || off <= -far || off >= far) continue;
        off = off < 0 ? -off : off;
        if ((o->on == 2 && off >= 4096) || (o->on == 3 && off >= JEA_FAR / 2)) continue;
        if (at == JBC_COUNT || off < far) at = k, far = off;
        if (!off) break;
    }
    return at;
}

/* a place for another entry: none that a loop keeps or this uop has used, or JBC_COUNT */
static unsigned j_bc_pick(const struct jctx *j)
{
    unsigned at = JBC_COUNT;
    for (unsigned k = 0; k < JBC_COUNT; ++k) {
        if ((j->bc_pin >> k) & 1) continue;
        if (!j->bc[k].on) return k;
        if (j->bc_uop[k] != j->uop_index + 1 && (at == JBC_COUNT || j->bc_used[k] < j->bc_used[at])) at = k;
    }
    return at;
}

static void j_bc_use(struct jctx *j, unsigned k)
{
    j->bc_used[k] = ++j->bc_clock;
    j->bc_uop[k] = (uint8_t)(j->uop_index + 1);
}

static void j_bc_put(struct jctx *j, unsigned k, struct jbc c, uint8_t scratch)
{
    j->bc[k] = c;
    j->bc_aligned[k] = 0;
    j->bc_scratch = scratch;
    j_bc_use(j, k);
}

static struct jea j_ea_at(struct jctx *j, unsigned k, struct jbc c, uint32_t want)
{
    struct jea e = {JBC_FIRST + k, (int32_t)(want - j->bc[k].d), 1, 0, 0, 0, c, 0};
    e.c.d = j->bc[k].d;
    j_bc_use(j, k);
    return e;
}

/* a register that holds v: one a loop keeps it in, or else rd, set here */
static unsigned j_imm(struct jctx *j, unsigned rd, uint32_t v)
{
    unsigned k = 0;
    while (k < j->nkc && j->kc[k].v != v) ++k;
    if (!j->in_cold && k < sizeof(j->kc) / sizeof(j->kc[0])) {
        if (k == j->nkc) {
            j->kc[k].v = v;
            j->kc[k].n = 0;
            j->kc[k].host = 0;
            j->nkc++;
        }
        if (j->kc[k].host) return j->kc[k].host;
        const uint32_t *from = j->p;
        j_mov32(j, rd, v);
        j->kc[k].n += (uint16_t)(j->p - from);
        return rd;
    }
    j_mov32(j, rd, v);
    return rd;
}

/* counts that a loop had use for x28 + g (8: nothing) + off in a register */
static void j_kb_note(struct jctx *j, unsigned g, int32_t off)
{
    unsigned k = 0;
    while (k < j->nkb && (j->kb[k].g != g || j->kb[k].off != off)) ++k;
    if (k == sizeof(j->kb) / sizeof(j->kb[0]) || off <= -JEA_FAR || (g != 8 && off >= JEA_FAR)) return;
    if (k == j->nkb) {
        j->kb[k].g = (uint8_t)g;
        j->kb[k].off = off;
        j->kb[k].n = 0;
        j->kb[k].host = 0;
        j->nkb++;
    }
    if (!j->kb[k].host && j->kb[k].n < 200) j->kb[k].n = (uint8_t)(j->kb[k].n + (g == 8 ? 3 : off >= 4096 || off <= -4096 ? 2 : 1));
}

/* What the loop just translated keeps in x8-x14: of what it used and does not change, that which took the most
   instructions. False if there is nothing. */
static int j_pin_plan(struct jctx *j, uint8_t bases[JBC_COUNT])
{
    memset(bases, 0, JBC_COUNT);
    for (unsigned k = 0; k < j->nkc; ++k) j->kc[k].host = 0;
    for (unsigned k = 0; k < j->nkb; ++k) j->kb[k].host = 0;
    j->bc_pin = 0;
    j->bc_pin_regs = 0;
    if (j->hot_calls) return 0;
    unsigned still = j->bc_need & ~j->gwrites & 0xffu, room = JBC_COUNT;
    if (j->bc_need & j->gwrites) room -= 2;
    for (unsigned h = 0; h < room; ++h) {
        if ((j->bc_scratch >> h) & 1) continue;
        if (j->bc_pin == JBC_ALL >> 1 && (still & (still - 1))) break;
        unsigned most = 0, kind = 0, which = 0;
        for (unsigned k = 0; k < j->nkb; ++k)
            if (!j->kb[k].host && (j->kb[k].g == 8 || !((j->gwrites >> j->kb[k].g) & 1)) && j->kb[k].n > most) most = j->kb[k].n, kind = 1, which = k;
        for (unsigned k = 0; k < j->nkc; ++k)
            if (!j->kc[k].host && j->kc[k].n > most) most = j->kc[k].n, kind = 2, which = k;
        if (most < 2 && still) kind = 0, which = (unsigned)__builtin_ctz(still), most = 1;
        else if (!most) break;
        if (kind == 1) j->kb[which].host = (uint8_t)(JBC_FIRST + h);
        else if (kind == 2) j->kc[which].host = (uint8_t)(JBC_FIRST + h);
        else bases[h] = (uint8_t)(which + 1), still &= still - 1;
        j->bc_pin |= (uint8_t)(1u << h);
    }
    return j->bc_pin != 0;
}

/* all of that but the bases, which are ordinary entries */
static void j_pin_values(struct jctx *j)
{
    for (unsigned k = 0; k < j->nkc; ++k)
        if (j->kc[k].host) j_mov32(j, j->kc[k].host, j->kc[k].v);
    for (unsigned k = 0; k < j->nkb; ++k) {
        unsigned h = j->kb[k].host, g = j->kb[k].g;
        uint32_t off = (uint32_t)j->kb[k].off, far = j->kb[k].off < 0 ? 0u - off : off;
        if (!h) continue;
        if (g == 8) {
            j_mov32(j, h, off);
            jw(j, a_add_uxtw(h, JMB, h));
            continue;
        }
        unsigned op = j->kb[k].off < 0 ? AS_SUB : AS_ADD;
        jw(j, a_add_uxtw(h, JMB, JG(g)));
        if (far >> 12) jw(j, a_addi(1, op, h, h, far >> 12, 1));
        if (far & 0xfffu) jw(j, a_addi(1, op, h, h, far & 0xfffu, 0));
    }
}

/* before a loop: what j_pin_plan chose */
static void j_pin_load(struct jctx *j, const uint8_t bases[JBC_COUNT])
{
    uint8_t pin = j->bc_pin;
    j->bc_pin = 0;
    j_pin_values(j);
    for (unsigned k = 0; k < j->nkb; ++k) {
        unsigned h = j->kb[k].host, g = j->kb[k].g;
        if (!h) continue;
        j->bc[h - JBC_FIRST] = (struct jbc){j->vn[g].id, 0, j->vn[g].off + (uint32_t)j->kb[k].off, 0, 3};
        j->bc_aligned[h - JBC_FIRST] = 0;
        if (g != 8) j->bc_pin_regs |= (uint8_t)(1u << g);
    }
    for (unsigned h = 0; h < JBC_COUNT; ++h) {
        if (!bases[h]) continue;
        unsigned g = bases[h] - 1u;
        jw(j, a_add_uxtw(JBC_FIRST + h, JMB, JG(g)));
        j->bc[h] = (struct jbc){j->vn[g].id, 0, j->vn[g].off, 0, 1};
        j->bc_aligned[h] = 0;
        j->bc_pin_regs |= (uint8_t)(1u << g);
    }
    j->bc_pin = pin;
}

/* A folded operand as a base register and a displacement that one access reaches. The sum is a new entry, or x16 when
   there is no place for one. */
static struct jea j_ea_sum(struct jctx *j, struct jea e, unsigned bytes, int near_only)
{
    if (!e.index && j_fold_fits(e.off, bytes, near_only)) return e;
    unsigned k = j_bc_pick(j), to = k < JBC_COUNT ? JBC_FIRST + k : 16;
    uint8_t scratch = j->bc_scratch;
    if (e.index) {
        jw(j, a_add_xw(!e.uns, to, e.reg, JG(e.index - 1), e.scale));
        e.reg = to;
        e.index = 0;
    }
    if (!j_fold_fits(e.off, bytes, near_only)) {
        unsigned op = e.off < 0 ? AS_SUB : AS_ADD;
        int32_t far = e.off < 0 ? -e.off : e.off, low = far & 0xfff, sign = e.off < 0 ? -1 : 1;
        if (far >> 12) {
            jw(j, a_addi(1, op, to, e.reg, (unsigned)far >> 12, 1));
            e.reg = to;
        }
        if (!j_fold_fits(sign * low, bytes, near_only)) {
            jw(j, a_addi(1, op, to, e.reg, (unsigned)low, 0));
            e.reg = to;
            low = 0;
        }
        e.c.d += (uint32_t)(e.off - sign * low);
        e.off = sign * low;
    }
    e.c.on = 2;
    if (k < JBC_COUNT) j_bc_put(j, k, e.c, scratch);
    return e;
}

static struct jea j_ea_near(struct jctx *j, struct jea e, unsigned bytes, int near_only)
{
    if (!e.folded || (!e.index && j_fold_fits(e.off, bytes, near_only))) return e;
    uint32_t want = e.c.d + (uint32_t)e.off;
    unsigned k = j_bc_find(j, &e.c, want, bytes, 0, near_only);
    struct jea near = k < JBC_COUNT ? j_ea_at(j, k, e.c, want) : j_ea_sum(j, e, bytes, near_only);
    near.own = e.own;
    return near;
}

/* base (8: none) + index (8: none) * 2^scale + off as a folded operand, by what the registers hold now: false if it
   leaves the window, whose 32-bit address wraps around, either way the index can be extended. A register the block has
   written is taken for a pointer or a small index. */
static int j_ea_fits(const struct jctx *j, struct jea *e, unsigned bx, unsigned ix, unsigned sc, int32_t off)
{
    const uint32_t *r = j->t->cpu.r;
    int64_t at = bx == 8 ? (int64_t)(uint32_t)off : (int64_t)r[bx] + off;
    e->index = ix == 8 ? 0 : ix + 1;
    e->scale = sc;
    e->uns = 0;
    if ((bx != 8 && ((j->gwrites >> bx) & 1)) || (ix != 8 && ((j->gwrites >> ix) & 1))) return 1;
    if (ix == 8) return !(at >> 32);
    if (!((at + ((int64_t)(int32_t)r[ix] << sc)) >> 32)) return 1;
    e->uns = sc < 3 && !((at + ((int64_t)r[ix] << sc)) >> 32);
    return (int)e->uns;
}

/* an operand with an index as a cached base and that index, c being its name: false when its address is better made in
   32 bits */
static int j_ea_indexed(struct jctx *j, const struct uop *u, unsigned bytes, unsigned align, struct jbc c, struct jea *out)
{
    unsigned bx = u->bx, ix = u->ix;
    int32_t off = u->disp;
    struct jea e = {0}, turned = {0};
    if ((bx != 8 && (off <= -JEA_FAR || off >= JEA_FAR)) || (align && (off & (int32_t)(align - 1)))) return 0;
    /* either register can be the base when the index is not scaled */
    int turn = bx != 8 && !u->sc && j_ea_fits(j, &turned, ix, bx, 0, off);
    if (!j_ea_fits(j, &e, bx, ix, u->sc, off)) {
        if (!turn) return 0;
        turn = 0;
        bx = ix;
        e = turned;
    }
    struct jbc base = {j->vn[bx].id, 0, 0, 0, 1};
    uint32_t want = j->vn[bx].off + (uint32_t)off;
    unsigned k = j_bc_closest(j, &base, want, align, bx == 8 ? 1 : JEA_FAR);
    if (k == JBC_COUNT && turn) {
        struct jbc other = {j->vn[ix].id, 0, 0, 0, 1};
        uint32_t want2 = j->vn[ix].off + (uint32_t)off;
        unsigned k2 = j_bc_closest(j, &other, want2, align, JEA_FAR);
        if (k2 != JBC_COUNT) k = k2, bx = ix, e = turned, want = want2;
    }
    if (!j->in_cold && (k == JBC_COUNT || want != j->bc[k].d) && (bx == 8 || (off && (j->solo || off < -256 || off >= 256)))) j_kb_note(j, bx, off);
    if (k == JBC_COUNT) {
        if (bx == 8) return 0;
        j->bc_need |= (uint8_t)(1u << bx);
        /* a plain access with nothing cached is shorter through x28 */
        if ((bytes > 4 && !off) || (k = j_bc_pick(j)) == JBC_COUNT) return 0;
        uint8_t scratch = j->bc_scratch;
        jw(j, a_add_uxtw(JBC_FIRST + k, JMB, JG(bx)));
        base.d = j->vn[bx].off;
        j_bc_put(j, k, base, scratch);
    }
    j_bc_use(j, k);
    e.reg = JBC_FIRST + k;
    e.off = (int32_t)(want - j->bc[k].d);
    e.folded = 1;
    e.c = c;
    e.c.d += (uint32_t)(off - e.off);
    *out = align ? j_ea_sum(j, e, bytes, 0) : e;
    return 1;
}

/* ga[g]: the low four bits of guest register g + 1, once an alignment check has told them; ga_base and ga_low: what they
   must be for the operand at hand */
static int j_aligned(const struct jctx *j) { return j->ga_base != 8 && j->ga[j->ga_base] == j->ga_low; }

/* whether the current instruction's access to that operand is to a stack slot that no other thread can reach */
static int j_own(const struct jctx *j, const struct uop *u)
{
    return u->ix == 8 && (u->bx == R_EBP || u->bx == R_ESP) && pv_own(j->b->uops[j->uop_index].eip, u->bx, u->disp);
}

/* the memory operand of a uop for accesses of `bytes` (and alignment `align` checked on it, or 0) */
static struct jea j_eaf_in(struct jctx *j, const struct uop *u, unsigned bytes, unsigned align, int near_only)
{
    struct jea e = {0};
    uint32_t disp = (uint32_t)u->disp;
    j->ga_base = align && u->ix == 8 ? u->bx : 8;
    j->ga_low = (uint8_t)(1 + ((0u - disp) & 15));
    if (align && j_aligned(j)) align = 0;
    if (!jit_fold || j->in_cold || (!jit_order && (u->ix != 8 || !disp))) {
        e.reg = j_ea(j, u);
        return e;
    }
    struct jbc c = j_bc_name(j->vn[u->bx], j->vn[u->ix], u->ix == 8 ? 0 : u->sc);
    uint32_t want = c.d + disp;
    unsigned k = j_bc_find(j, &c, want, bytes, align, near_only);
    if (k != JBC_COUNT) return j_ea_at(j, k, c, want);
    if (u->ix != 8 && j_ea_indexed(j, u, bytes, align, c, &e)) return e;
    int fits = (u->bx != 8 || u->ix != 8) && j_fold_fits(u->disp, bytes, near_only) && !(align && (disp & (align - 1)));
    if (u->ix == 8) {
        if (!fits) j_kb_note(j, u->bx, u->disp);
        if (u->bx != 8) j->bc_need |= (uint8_t)(1u << u->bx);
    }
    if (near_only || (disp && bytes >= 8) || (fits && u->ix == 8)) {
        if (!fits && (k = j_bc_closest(j, &c, want, align, u->ix == 8 ? JEA_FAR : 4096)) != JBC_COUNT)
            return j_ea_sum(j, j_ea_at(j, k, c, want), bytes, near_only);
        if ((k = j_bc_pick(j)) != JBC_COUNT) {
            struct jbr make = {1, u->bx, u->ix, c.s, fits ? 0 : disp};
            uint8_t scratch = j->bc_scratch;
            j_bc_make(j, k, make);
            c.d += make.d;
            j_bc_put(j, k, c, scratch);
            return j_ea_at(j, k, c, want);
        }
    }
    e.reg = j_ea(j, u);
    return e;
}

static struct jea j_eaf(struct jctx *j, const struct uop *u, unsigned bytes, unsigned align)
{
    int own = jit_order && j_own(j, u);
    struct jea e = j_eaf_in(j, u, bytes, align, jit_order && !own && bytes <= 4);
    e.own = own;
    return e;
}

/* the stack slot at register g + off */
static struct jea j_slot(struct jctx *j, unsigned g, int32_t off)
{
    struct uop u;
    u.bx = (uint8_t)g;
    u.ix = 8;
    u.sc = 0;
    u.disp = off;
    return j_eaf_in(j, &u, 4, 0, 1);
}

/* pushes and pops are plain accesses */
static void j_slot_ldst(struct jctx *j, int32_t off, unsigned op, unsigned rt)
{
    struct jea e = j_slot(j, R_ESP, off);
    if (!op) j->stores = 1;
    if (e.folded) jw(j, a_ldur(2, op, rt, e.reg, e.off));
    else jw(j, a_ldstr(2, op, rt, JMB, e.reg));
}

static void j_esp_add(struct jctx *j, int32_t n)
{
    struct jvn v = j_vn(j, R_ESP, (uint32_t)n);
    j_add32(j, JG(R_ESP), JG(R_ESP), (uint32_t)n);
    j_vn_is(j, R_ESP, v);
}

/* An access with an index register is plain. In a loop translated while the program has one thread that is what every
   access is; jit_share sends it through a stub that orders it. */
static int j_ea_direct(const struct jctx *j, struct jea e, unsigned size)
{
    return j->solo && j->loop && j->wp && !j->in_cold && e.index && !e.off && (!e.scale || e.scale == size);
}

static void j_ldf(struct jctx *j, struct jea e, unsigned size, unsigned op, unsigned rt)
{
    int order = jit_order && !e.own;
    if (!e.folded) {
        if (order) j_ld(j, size, op, rt, e.reg);
        else j_ld_plain(j, size, op, rt, e.reg);
        return;
    }
    if (!op) j->stores = 1;
    if (j_ea_direct(j, e, size)) {
        j->indexed++;
        if (j->p < j->limit) jit_solo_mark(j->t, j->p);
        jw(j, a_ldstr(size, op, rt, e.reg, JG(e.index - 1)) | (e.uns ? 0u : 0x8000u) | (e.scale ? 0x1000u : 0u));
        return;
    }
    e = j_ea_near(j, e, 1u << size, order);
    if (order && op && j->ld_plain[j->uop_index]) jw(j, a_ldur(size, op, rt, e.reg, e.off));
    else if (order) jw(j, a_ldord(size, op, rt, e.reg, e.off));
    else if (e.off >= 0 && !(e.off & ((1 << size) - 1))) jw(j, a_ldst(size, op, rt, e.reg, (unsigned)e.off));
    else jw(j, a_ldur(size, op, rt, e.reg, e.off));
}

static inline void j_stf(struct jctx *j, struct jea e, unsigned size, unsigned rt)
{
    j_ldf(j, e, size, 0, rt);
}

/* vsz: 2 single, 3 double, 4 quad */
static void j_vldf(struct jctx *j, struct jea e, unsigned vsz, int load, unsigned vt)
{
    if (!e.folded) {
        jw(j, a_vldstr(vsz, load, vt, JMB, e.reg));
        return;
    }
    if (!load) j->stores = 1;
    if (e.index && !e.off && (!e.scale || e.scale == vsz)) {
        jw(j, a_vldstr(vsz, load, vt, e.reg, JG(e.index - 1)) | (e.uns ? 0u : 0x8000u) | (e.scale ? 0x1000u : 0u));
        return;
    }
    e = j_ea_near(j, e, 1u << vsz, 0);
    if (e.off >= 0 && !(e.off & ((1 << vsz) - 1))) jw(j, a_vldst(vsz, load, vt, e.reg, (unsigned)e.off));
    else jw(j, (a_vldst(vsz, load, vt, e.reg, 0) & ~0x01000000u) | ((uint32_t)e.off & 0x1ffu) << 12);
}

/* a double moved by a load or a store that keeps x86's order; uses x0 */
static void j_vldf_ord(struct jctx *j, struct jea e, int load, unsigned vt)
{
    if (!jit_order || e.own) {
        j_vldf(j, e, 3, load, vt);
    } else if (load) {
        j_ldf(j, e, 3, 1, 0);
        jw(j, a_fmov_dx(vt, 0));
    } else {
        jw(j, a_fmov_xd(0, vt));
        j_stf(j, e, 3, 0);
    }
}

static unsigned j_cold(struct jctx *j, const struct uop *u, uop_fn *fn, int term);
static void j_cold_br(struct jctx *j, unsigned idx, unsigned cond);

/* the operand's address tested against 16-byte alignment, unless an earlier test of its base register tells; the
   interpreter raises the fault of one that is not aligned */
static void j_alignf(struct jctx *j, const struct uop *u, struct jea e)
{
    uint32_t enc = 0;
    if (j_aligned(j)) return;
    int cached = e.folded && e.reg != 16;
    if (cached && j->bc_aligned[e.reg - JBC_FIRST]) return;
    unsigned idx = j_cold(j, u, NULL, 3);
    bitmask_enc(15, e.folded, &enc);
    jw(j, a_logi(e.folded, LG_ANDS, JZR, e.reg, enc));
    j_cold_br(j, idx, CNE);
    j->nzcv = 0;
    if (cached) j->bc_aligned[e.reg - JBC_FIRST] = 1;
    if (j->ga_base != 8) j->ga[j->ga_base] = j->ga_low;
}

static struct jea j_eaf_insn(struct jctx *j, const struct insn *in, unsigned bytes, unsigned align)
{
    struct uop tmp;
    tmp.bx = in->base == 0xff ? 8 : in->base;
    tmp.ix = in->index == 0xff ? 8 : in->index;
    tmp.sc = in->scale;
    tmp.disp = in->disp;
    return j_eaf(j, &tmp, bytes, align);
}

/* byte register at r8off offset o */
static void j_rbget(struct jctx *j, unsigned rd, unsigned o)
{
    unsigned r = o >> 2;
    if (o & 1) jw(j, a_bfm(0, BF_UBFM, rd, JG(r), 8, 15));
    else jw(j, a_bfm(0, BF_UBFM, rd, JG(r), 0, 7));
}

static void j_rbset(struct jctx *j, unsigned o, unsigned rs)
{
    unsigned r = o >> 2;
    if (o & 1) jw(j, a_bfm(0, BF_BFM, JG(r), rs, 24, 7));
    else jw(j, a_bfm(0, BF_BFM, JG(r), rs, 0, 7));
}

/* The lazy flag fields, as lazy() stores them: j_lazy_on starts a flag-setting uop's store (or skips it), j_lazy_a
   stores the first operand (with the carry in w15) and may come before the operation overwrites it, j_lazy_res the
   result. */
static int j_lazy_on(struct jctx *j)
{
    j->fres.id = 0;
    j->lz_emit = j->in_cold || !j->lz_skip[j->uop_index];
    j->lz_cur = j->lz_emit ? -1 : (int)j->uop_index;
    if (!j->lz_emit) JSTAT_EV(15);
    return j->lz_emit;
}

static void j_lazy_a(struct jctx *j, unsigned a, int carry)
{
    if (!j->lz_emit) return;
    jw(j, carry ? a_ldp(0, 0, a, 15, JX, (int)COFS(lf_a)) : a_ldst(2, 0, a, JX, COFS(lf_a)));
}

static void j_lazy_res(struct jctx *j, unsigned op, unsigned sz, unsigned res)
{
    if (!j->lz_emit) return;
    jw(j, a_movw(0, A_MOVZ, 17, op | sz << 8, 0));
    jw(j, a_ldp(0, 0, 17, res, JX, (int)COFS(lf_word)));
}

/* the current uop's lazy store is expected to be skipped (j_lazy_on will skip it) */
static int j_lz_skipped(const struct jctx *j)
{
    return !j->in_cold && j->lz_skip[j->uop_index];
}

static void j_lazy(struct jctx *j, unsigned op, unsigned sz, unsigned res, unsigned a)
{
    j_lazy_on(j);
    if (op != LF_LOGIC) j_lazy_a(j, a, 0);
    j_lazy_res(j, op, sz, res);
}

static void jx_call(struct jctx *j);
static void jx_flush_all(struct jctx *j);
static void jx_exit(struct jctx *j);
static void jx_forget(struct jctx *j);
static void jx_reconcile(struct jctx *j);
static void fx_sync(struct jctx *j);
static void fx_sync_c1(struct jctx *j);
static void fx_drop(struct jctx *j);
static void fx_called(struct jctx *j, uint32_t eip);
static void fx_keep_before(struct jctx *j);
static void fx_keep_after(struct jctx *j);
static void fx_reconcile(struct jctx *j);
static void fx_note(struct jctx *j);
static int fx_pending(const struct jfx *f);
static void j_count_helper(struct jctx *j, unsigned which);

static inline int j_ah(const struct jctx *j) { return j->gmode && jit_ah; }

/* What FPCR holds at this point of the translation. G-mode SSE code runs with jit_fpcr_tab's value for
   the guest's MXCSR, which always has the mark: AH, or without FEAT_AFP FZ16, which only half-precision code minds.
   Host code runs with FPCR zero and x87 code with zero or the mark alone (JFP_X87); elsewhere it may hold either.
   A nonzero FPCR with the mark is always the value for the current MXCSR. In a thread with jit_rz set, x87 code whose
   control word rounds toward zero runs with that rounding mode alone (JFP_RZ) and leaves it to whatever comes next. */
enum { JFP_UNK, JFP_ZERO, JFP_G, JFP_X87, JFP_RZ };

static inline uint32_t a_tbz(int nz, unsigned bit, int32_t off, unsigned rt)
{
    return (nz ? 0x37000000u : 0x36000000u) | (bit >> 5) << 31 | (bit & 31u) << 19 | ((uint32_t)(off >> 2) & 0x3fffu) << 5 | rt;
}

static int jit_mark(void) { return jit_ah ? 1 : 19; }

static int jit_mx_known(uint32_t mxcsr) { return jit_ah || (mxcsr & 0x8040u) != 0x0040u; }

/* cold: where to go when the current MXCSR has no FPCR value */
static void j_fpg_emit(struct jctx *j, unsigned cold)
{
    jw(j, a_mrs_fpcr(0));
    uint32_t *done = j->p;
    jw(j, a_tbz(1, 1, 0, 0));
    jw(j, a_ldst(2, 1, 0, JX, COFS(mxcsr)));
    jw(j, a_bfm(0, BF_UBFM, 1, 0, 13, 15));
    jw(j, a_bfm(0, BF_UBFM, 0, 0, 6, 6));
    jw(j, a_logr(0, LG_ORR, 0, 1, 1, 0, SH_LSL, 3));
    j_ldlit(j, 2, (uint64_t)(uintptr_t)jit_fpcr_tab);
    jw(j, a_ldstr_s(2, 1, 1, 2, 1));
    if (!jit_ah && cold != ~0u) {
        jw(j, a_addi(0, AS_SUBS, JZR, 1, 0, 0));
        j_cold_br(j, cold, CEQ);
    }
    jw(j, a_msr_fpcr(1));
    if (!j->fail) *done = a_tbz(1, (unsigned)jit_mark(), jdist(done, j->p), 0);
}

static void j_fpg(struct jctx *j)
{
    j->mx_used = 1;
    if (j->fps == JFP_G) return;
    if (j->fxmap) fx_sync_c1(j);
    unsigned k = ~0u;
    if (!jit_ah) {
        k = j_cold(j, &j->b->uops[j->uop_index], NULL, 3);
        j->nzcv = 0;
    }
    j_fpg_emit(j, k);
    j->fps = JFP_G;
}

/* x87 code gives the same results with FPCR zero or the mark alone: it runs its handler on NaN results and changes
   signs with integer operations */
static void j_fpz_x87(struct jctx *j, unsigned rt)
{
    if (j->fps == JFP_ZERO || j->fps == JFP_X87) return;
    uint32_t enc = 0;
    bitmask_enc(~(UINT64_C(1) << jit_mark()), 1, &enc);
    jw(j, a_mrs_fpcr(rt));
    jw(j, a_logi(1, LG_AND, rt, rt, enc));
    jw(j, a_cbz(0, 8, rt));
    jw(j, a_msr_fpcr(JZR));
    j->fps = JFP_X87;
    j->fpz_used = 1;
}

static void j_fprz_emit(struct jctx *j)
{
    uint32_t enc = 0;
    bitmask_enc(3u << 22, 0, &enc);
    jw(j, a_mrs_fpcr(16));
    jw(j, a_logi(0, LG_EOR, 16, 16, enc));
    jw(j, a_cbz(0, 12, 16));
    jw(j, a_movw(0, A_MOVZ, 17, 3u << 6, 1));
    jw(j, a_msr_fpcr(17));
}

static void j_fprz(struct jctx *j)
{
    if (j->fps == JFP_RZ) return;
    if (j->fxmap) fx_sync_c1(j);
    j_fprz_emit(j);
    j->fps = JFP_RZ;
    j->fpz_used = 1;
}

static void j_glue_raw(struct jctx *j, uint32_t stub, uint64_t fn)
{
    j_lz_obs(j);
    j_ldlit(j, 16, fn);
    jw(j, a_bl(jdist(j->p, j->t->jit_base + stub)));
    j->nzcv = 0;
    if (stub != jit_stub_pure) j->fps = JFP_ZERO;
}

static void j_glue(struct jctx *j, uint32_t stub, uint64_t fn)
{
    jx_call(j);
    j_glue_raw(j, stub, fn);
}

static void jx_keep_before(struct jctx *j);
static void jx_keep_after(struct jctx *j);

/* a call that leaves the register cache as it was */
static void j_glue_keep(struct jctx *j, uint32_t stub, uint64_t fn)
{
    jx_keep_before(j);
    j_glue_raw(j, stub, fn);
    jx_keep_after(j);
}

static int jit_cond_helper(struct icpu *c, unsigned cc)
{
    int r = cond_quick(c, cc);
    return r < 0 ? cond(c, cc) : r;
}

static uint32_t jit_cf_helper(struct icpu *c)
{
    return get_cf(c);
}

/* condition maps from x86 cc to arm64 conditions, per kind of the NZCV producer */
static const int8_t cmap_sub[16] = {CVS, CVC, CLO, CHS, CEQ, CNE, CLS, CHI, CMI, CPL, JC_NONE, JC_NONE, CLT, CGE, CLE, CGT};
static const int8_t cmap_add[16] = {CVS, CVC, CHS, CLO, CEQ, CNE, JC_NONE, JC_NONE, CMI, CPL, JC_NONE, JC_NONE, CLT, CGE, CLE, CGT};
static const int8_t cmap_logic[16] = {JC_NEVER, JC_ALWAYS, JC_NEVER, JC_ALWAYS, CEQ, CNE, CEQ, CNE, CMI, CPL, JC_NONE, JC_NONE, CLT, CGE, CLE, CGT};
static const int8_t cmap_incdec[16] = {CVS, CVC, JC_NONE, JC_NONE, CEQ, CNE, JC_NONE, JC_NONE, CMI, CPL, JC_NONE, JC_NONE, CLT, CGE, CLE, CGT};
static const int8_t cmap_fcmp[16] = {JC_NEVER, JC_ALWAYS, CLT, CGE, JC_NONE, JC_NONE, CLE, CGT, JC_NEVER, JC_ALWAYS, CVS, CVC, JC_NEVER, JC_ALWAYS, JC_NONE, JC_NONE};

static const int8_t cmap_szp[16] = {JC_NONE, JC_NONE, JC_NONE, JC_NONE, CEQ, CNE, JC_NONE, JC_NONE, CMI, CPL, JC_NONE, JC_NONE, JC_NONE, JC_NONE, JC_NONE, JC_NONE};

static int cmap(int fk, unsigned cc)
{
    switch (fk) {
    case FK_SUB: case FK_SBB: case FK_ANY: return cmap_sub[cc];
    case FK_ADD: case FK_ADC: return cmap_add[cc];
    case FK_LOGIC: return cmap_logic[cc];
    case FK_INC: case FK_DEC: return cmap_incdec[cc];
    case FK_SZP: return cmap_szp[cc];
    case FK_FCMP: return cmap_fcmp[cc];
    default: return JC_NONE;
    }
}

static uint32_t jit_nzcv_helper(struct icpu *c)
{
    uint32_t f = interp_flags(c);
    return (f & (F_SF | F_ZF)) << 24 | (~f & F_CF) << 29 | (f & F_OF) << 17;
}

/* NZCV as a 32-bit compare would leave it, from the lazy state of an earlier block. Narrower operands are compared at the
   top of a register. A logic result counts as compared with zero, which clears carry and overflow; flags that lie in
   eflags are moved over; other kinds are left to C. */
static void j_nzcv_lazy(struct jctx *j)
{
    uint32_t enc = 0;
    jw(j, a_ldp(0, 1, 0, 3, JX, (int)COFS(lf_word)));
    jw(j, a_ldst(2, 1, 2, JX, COFS(lf_a)));
    jw(j, a_bfm(0, BF_UBFM, 1, 0, 8, 15));
    jw(j, a_addr(0, AS_SUB, 1, JZR, 1, SH_LSL, 3));
    jw(j, a_shv(0, 0, 3, 3, 1));
    jw(j, a_shv(0, 0, 2, 2, 1));
    jw(j, a_bfm(0, BF_UBFM, 0, 0, 0, 7));
    jw(j, a_addi(0, AS_SUB, 0, 0, LF_SUB, 0));
    jw(j, a_addi(0, AS_SUBS, JZR, 0, LF_LOGIC - LF_SUB, 0));
    jw(j, a_csel(0, 0, 2, 3, 2, CEQ));
    jw(j, a_ccmpi(0, 0, 0, 4, CNE));
    uint32_t *common = j->p;
    jw(j, a_bcond(0, CEQ));
    jw(j, a_ldst(0, 1, 0, JX, COFS(lf_op)));
    uint32_t *other = j->p;
    jw(j, a_cbz(1, 0, 0));
    jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
    bitmask_enc(F_CF, 0, &enc);
    jw(j, a_logi(0, LG_EOR, 0, 0, enc));
    jw(j, a_rmif(0, 4, 12));
    jw(j, a_rmif(0, 63, 2));
    jw(j, a_rmif(0, 11, 1));
    uint32_t *folded = j->p;
    jw(j, a_b(0));
    *other = a_cbz(1, jdist(other, j->p), 0);
    j_count_helper(j, 1);
    j_glue_keep(j, jit_stub_pure, (uint64_t)(uintptr_t)jit_nzcv_helper);
    jw(j, a_msr_nzcv(0));
    uint32_t *helped = j->p;
    jw(j, a_b(0));
    *common = a_bcond(jdist(common, j->p), CEQ);
    jw(j, a_addr(0, AS_SUB, 3, 2, 3, 0, 0));
    jw(j, a_addr(0, AS_SUBS, JZR, 2, 3, 0, 0));
    *folded = a_b(jdist(folded, j->p));
    *helped = a_b(jdist(helped, j->p));
    j->fk = FK_ANY;
    j->nzcv = 1;
}

/* Only N and Z of the same: every lazy kind keeps them in its result. */
static void j_nz_lazy(struct jctx *j)
{
    jw(j, a_ldp(0, 1, 0, 3, JX, (int)COFS(lf_word)));
    jw(j, a_bfm(0, BF_UBFM, 1, 0, 8, 15));
    jw(j, a_addr(0, AS_SUB, 1, JZR, 1, SH_LSL, 3));
    jw(j, a_shv(0, 0, 3, 3, 1));
    jw(j, a_bfm(0, BF_UBFM, 0, 0, 0, 7));
    uint32_t *lazy_kind = j->p;
    jw(j, a_cbz(1, 0, 0));
    jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
    jw(j, a_rmif(0, 4, 12));
    uint32_t *done = j->p;
    jw(j, a_b(0));
    *lazy_kind = a_cbz(1, jdist(lazy_kind, j->p), 0);
    jw(j, a_logr(0, LG_ANDS, 0, JZR, 3, 3, 0, 0));
    *done = a_b(jdist(done, j->p));
    j->nzcv = 0;
}

/* Rebuilds NZCV from the lazy fields an earlier uop of this block stored. */
static int j_renzcv(struct jctx *j)
{
    if (j->fk == FK_ANY) {
        j_nzcv_lazy(j);
        return 1;
    }
    unsigned sh = 32 - 8 * j->fsz, g;
    if ((j->fk == FK_LOGIC || j->fk == FK_SZP) && (g = j_vn_reg(j, j->fres.id)) < 8 && j->vn[g].off == j->fres.off) {
        jw(j, a_logr(0, LG_ANDS, 0, JZR, JG(g), JG(g), 0, 0));
        j->nzcv = 1;
        return 1;
    }
    if (j->fk == FK_SZP || j->fk == FK_SUB || j->fk == FK_ADD || j->fk == FK_LOGIC || j->fk == FK_INC || j->fk == FK_DEC) j_lz_use(j);
    switch (j->fk) {
    case FK_SUB:
    case FK_ADD:
        jw(j, a_ldp(0, 1, 1, 0, JX, (int)COFS(lf_res)));
        if (j->fk == FK_SUB) jw(j, a_addr(0, AS_SUB, 1, 0, 1, 0, 0));
        else jw(j, a_addr(0, AS_SUB, 1, 1, 0, 0, 0));
        if (sh) jw(j, a_bfm(0, BF_UBFM, 0, 0, 32 - sh, 31 - sh));
        jw(j, a_addr(0, j->fk == FK_SUB ? AS_SUBS : AS_ADDS, JZR, 0, 1, SH_LSL, sh));
        break;
    case FK_LOGIC:
    case FK_SZP:
        jw(j, a_ldst(2, 1, 0, JX, COFS(lf_res)));
        if (sh) jw(j, a_bfm(0, BF_UBFM, 0, 0, 32 - sh, 31 - sh));
        jw(j, a_logr(0, LG_ANDS, 0, JZR, 0, 0, 0, 0));
        break;
    case FK_INC:
    case FK_DEC:
        jw(j, a_ldst(2, 1, 0, JX, COFS(lf_a)));
        if (sh) {
            jw(j, a_bfm(0, BF_UBFM, 0, 0, 32 - sh, 31 - sh));
            j_mov32(j, 1, 1u << sh);
            jw(j, a_addr(0, j->fk == FK_INC ? AS_ADDS : AS_SUBS, JZR, 0, 1, 0, 0));
        } else {
            jw(j, a_addi(0, j->fk == FK_INC ? AS_ADDS : AS_SUBS, JZR, 0, 1, 0));
        }
        break;
    default:
        return 0;
    }
    j->nzcv = 1;
    return 1;
}

/* condition cc from eflags in memory (lf_op is LF_NONE): an arm64 condition */
static int j_cond_efl(struct jctx *j, unsigned cc)
{
    static const uint16_t bit[6] = {F_OF, F_CF, F_ZF, F_CF | F_ZF, F_SF, F_PF};
    uint32_t enc = 0;
    j_lz_use(j);
    jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
    unsigned g = cc >> 1;
    if (g < 6) {
        if (bitmask_enc(bit[g], 0, &enc)) {
            jw(j, a_logi(0, LG_ANDS, JZR, 0, enc));
        } else {
            j_mov32(j, 1, bit[g]);
            jw(j, a_logr(0, LG_ANDS, 0, JZR, 0, 1, 0, 0));
        }
    } else {
        jw(j, a_logr(0, LG_EOR, 0, 1, 0, 0, SH_LSR, 4));
        bitmask_enc(F_SF, 0, &enc);
        jw(j, a_logi(0, LG_AND, 1, 1, enc));
        if (g == 7) {
            bitmask_enc(F_ZF, 0, &enc);
            jw(j, a_logi(0, LG_AND, 2, 0, enc));
            jw(j, a_logr(0, LG_ORR, 0, 1, 1, 2, 0, 0));
        }
        jw(j, a_addi(0, AS_SUBS, JZR, 1, 0, 0));
    }
    j->nzcv = 0;
    return (cc & 1) ? CEQ : CNE;
}

/* Evaluates condition cc: returns an arm64 condition, JC_ALWAYS, JC_NEVER, or JC_REG with the result in w0. */
static int j_cond(struct jctx *j, unsigned cc)
{
    int r;
    if (j->fk == FK_EFL) return j_cond_efl(j, cc);
    if (j->fk == FK_SZP && (cc >> 1) == 1) {
        uint32_t enc = 0;
        j_lz_use(j);
        bitmask_enc(F_CF, 0, &enc);
        jw(j, a_ldst(2, 1, 0, JX, COFS(lf_a)));
        jw(j, a_logi(0, LG_ANDS, JZR, 0, enc));
        j->nzcv = 0;
        return (cc & 1) ? CEQ : CNE;
    }
    if (j->nzcv && (r = cmap(j->fk, cc)) != JC_NONE) return r;
    if (!j->nzcv && cmap(j->fk, cc) != JC_NONE && j_renzcv(j)) return cmap(j->fk, cc);
    j_lz_use(j);
    if ((cc >> 1) == 5 && j->fk != FK_UNKNOWN && j->fk != FK_ANY && j->fk != FK_FCMP) {
        uint32_t enc = 0;
        bitmask_enc(1, 0, &enc);
        jw(j, a_ldst(0, 1, 0, JX, COFS(lf_res)));
        jw(j, a_logr(0, LG_EOR, 0, 0, 0, 0, SH_LSR, 4));
        jw(j, a_logr(0, LG_EOR, 0, 0, 0, 0, SH_LSR, 2));
        jw(j, a_logr(0, LG_EOR, 0, 0, 0, 0, SH_LSR, 1));
        jw(j, a_logi(0, LG_ANDS, JZR, 0, enc));
        j->nzcv = 0;
        return (cc & 1) ? CNE : CEQ;
    }
    if (j->fk == FK_UNKNOWN && ((cc >> 1) == 2 || (cc >> 1) == 4)) {
        j_nz_lazy(j);
        return cmap_sub[cc];
    }
    if (j->fk == FK_UNKNOWN && cmap_sub[cc] != JC_NONE) {
        j_nzcv_lazy(j);
        return cmap_sub[cc];
    }
    uint32_t *stored = NULL, *done = NULL;
    if ((cc >> 1) == 5 && (j->fk == FK_UNKNOWN || j->fk == FK_ANY)) {
        jw(j, a_ldst(0, 1, 0, JX, COFS(lf_op)));
        stored = j->p;
        jw(j, a_cbz(1, 0, 0));
        jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
        jw(j, a_bfm(0, BF_UBFM, 0, 0, 2, 2));
        if (cc & 1) {
            uint32_t enc = 0;
            bitmask_enc(1, 0, &enc);
            jw(j, a_logi(0, LG_EOR, 0, 0, enc));
        }
        done = j->p;
        jw(j, a_b(0));
        *stored = a_cbz(1, jdist(stored, j->p), 0);
    }
    jw(j, a_movw(0, A_MOVZ, 1, cc, 0));
    j_count_helper(j, 1);
    j_glue_keep(j, jit_stub_pure, (uint64_t)(uintptr_t)jit_cond_helper);
    if (done) *done = a_b(jdist(done, j->p));
    return JC_REG;
}

static void j_getcf(struct jctx *j, unsigned rd)
{
    if (j->nzcv) {
        switch (j->fk) {
        case FK_SUB: case FK_SBB: case FK_ANY: jw(j, a_csel(0, 1, rd, JZR, JZR, CHS)); return;
        case FK_ADD: case FK_ADC: jw(j, a_csel(0, 1, rd, JZR, JZR, CLO)); return;
        default: break;
        }
    }
    if (j->fk != FK_LOGIC) j_lz_use(j);
    switch (j->fk) {
    case FK_EFL: {
        uint32_t enc = 0;
        bitmask_enc(1, 0, &enc);
        jw(j, a_ldst(2, 1, rd, JX, COFS(eflags)));
        jw(j, a_logi(0, LG_AND, rd, rd, enc));
        return;
    }
    case FK_SZP: {
        uint32_t enc = 0;
        bitmask_enc(F_CF, 0, &enc);
        jw(j, a_ldst(2, 1, rd, JX, COFS(lf_a)));
        jw(j, a_logi(0, LG_AND, rd, rd, enc));
        return;
    }
    case FK_LOGIC:
        jw(j, a_movw(0, A_MOVZ, rd, 0, 0));
        return;
    case FK_INC:
    case FK_DEC:
        jw(j, a_ldst(2, 1, rd, JX, COFS(lf_cin)));
        return;
    case FK_SUB:
        jw(j, a_ldp(0, 1, 0, 1, JX, (int)COFS(lf_res)));
        jw(j, a_addr(0, AS_SUBS, JZR, 1, 0, 0, 0));
        jw(j, a_csel(0, 1, rd, JZR, JZR, CHS));
        j->nzcv = 0;
        return;
    case FK_ADD:
        jw(j, a_ldp(0, 1, 0, 1, JX, (int)COFS(lf_res)));
        jw(j, a_addr(0, AS_SUBS, JZR, 0, 1, 0, 0));
        jw(j, a_csel(0, 1, rd, JZR, JZR, CHS));
        j->nzcv = 0;
        return;
    default:
        break;
    }
    /* the lazy state an earlier block left: the common kinds inline, the rest in C */
    uint32_t *done[5];
    unsigned nd = 0;
    uint32_t enc = 0;
    jw(j, a_ldst(0, 1, 0, JX, COFS(lf_op)));
    jw(j, a_addi(0, AS_SUBS, JZR, 0, LF_INC, 0));
    jw(j, a_ccmpi(0, 0, LF_DEC, 4, CNE));
    uint32_t *not_incdec = j->p;
    jw(j, a_bcond(0, CNE));
    jw(j, a_ldst(2, 1, rd, JX, COFS(lf_cin)));
    done[nd++] = j->p;
    jw(j, a_b(0));
    *not_incdec = a_bcond(jdist(not_incdec, j->p), CNE);
    jw(j, a_addi(0, AS_SUBS, JZR, 0, LF_SUB, 0));
    uint32_t *not_sub = j->p;
    jw(j, a_bcond(0, CNE));
    jw(j, a_ldp(0, 1, 1, 2, JX, (int)COFS(lf_res)));
    jw(j, a_addr(0, AS_SUBS, JZR, 2, 1, 0, 0));
    jw(j, a_csel(0, 1, rd, JZR, JZR, CHS));
    done[nd++] = j->p;
    jw(j, a_b(0));
    *not_sub = a_bcond(jdist(not_sub, j->p), CNE);
    uint32_t *not_none = j->p;
    jw(j, a_cbz(1, 0, 0));
    jw(j, a_ldst(2, 1, rd, JX, COFS(eflags)));
    bitmask_enc(1, 0, &enc);
    jw(j, a_logi(0, LG_AND, rd, rd, enc));
    done[nd++] = j->p;
    jw(j, a_b(0));
    *not_none = a_cbz(1, jdist(not_none, j->p), 0);
    jw(j, a_addi(0, AS_SUBS, JZR, 0, LF_LOGIC, 0));
    uint32_t *not_logic = j->p;
    jw(j, a_bcond(0, CNE));
    jw(j, a_movw(0, A_MOVZ, rd, 0, 0));
    done[nd++] = j->p;
    jw(j, a_b(0));
    *not_logic = a_bcond(jdist(not_logic, j->p), CNE);
    jw(j, a_addi(0, AS_SUBS, JZR, 0, LF_ADD, 0));
    uint32_t *not_add = j->p;
    jw(j, a_bcond(0, CNE));
    jw(j, a_ldp(0, 1, 1, 2, JX, (int)COFS(lf_res)));
    jw(j, a_addr(0, AS_SUBS, JZR, 1, 2, 0, 0));
    jw(j, a_csel(0, 1, rd, JZR, JZR, CHS));
    done[nd++] = j->p;
    jw(j, a_b(0));
    *not_add = a_bcond(jdist(not_add, j->p), CNE);
    j_count_helper(j, 2);
    j_glue_keep(j, jit_stub_pure, (uint64_t)(uintptr_t)jit_cf_helper);
    if (rd) jw(j, a_mov(0, rd, 0));
    for (unsigned k = 0; k < nd; ++k) *done[k] = a_b(jdist(done[k], j->p));
    j->nzcv = 0;
}

/* ---- exits ---- */

enum { JIT_WIDE_TRIES = 2 };

static unsigned jx_which(const uint8_t xs[8], unsigned from)
{
    unsigned which = 0;
    for (unsigned r = 0; r < 8; ++r) which |= (unsigned)(xs[r] >= from) << r;
    return which;
}

/* the xmm registers that are in v8+r in full where the translation is now */
static unsigned jx_whole(const struct jctx *j) { return jx_which(j->xs, XS_FULL); }

/* where a branch that leaves with these registers in full enters a translation */
static void *jit_entry(const struct block *b, unsigned full)
{
    const struct jmap *m = b->jmap;
    if (!m->wide || (m->wide & ~full)) return b->jit;
    JSTAT_EV(17);
    return (uint32_t *)b->jit + m->entry;
}

/* whether b should be translated again for a branch to it that leaves with these registers in full */
static int jit_widens(const struct block *b, unsigned full, int back)
{
    const struct jmap *m = b->jmap;
    return (m->need & full) && (!m->wide || ((m->wide & ~full) && back)) && m->tries < JIT_WIDE_TRIES;
}

/* the code for a branch to eip, or NULL if it is to be linked when it is first taken */
static void *jit_lookup(struct jctx *j, uint32_t eip)
{
    unsigned full = jx_whole(j);
    for (struct block *b = *hash_at(j->t, eip); b; b = b->hnext)
        if (b->start == eip && b->jit && !__atomic_load_n(&b->wp_dead, __ATOMIC_ACQUIRE))
            return jit_widens(b, full, eip <= j->b->start) ? NULL : jit_entry(b, full);
    return NULL;
}

/* An unconditional branch to the translation of guest address target, linked now or at its first use. */
static void j_goto_raw(struct jctx *j, uint32_t target);

static void j_goto(struct jctx *j, uint32_t target)
{
    uint8_t saved[8];
    struct jfx fx = j->fx;
    memcpy(saved, j->xs, sizeof(saved));
    if (target == j->b->start && !(j->in_cold && j->bc_pin)) {
        j->self_loop = 1;
        if (j->loop) {
            jx_reconcile(j);
            fx_reconcile(j);
            jw(j, a_b(jdist(j->p, (j->stores || j->calls) ? j->loop_head : j->post_check)));
            memcpy(j->xs, saved, sizeof(saved));
            j->fx = fx;
            return;
        }
        if (!j->stores && !j->calls && !j->in_cold && !j->fx_poly) {
            jx_exit(j);
            jw(j, a_b(jdist(j->p, j->post_check)));
            memcpy(j->xs, saved, sizeof(saved));
            j->fx = fx;
            return;
        }
    }
    jx_exit(j);
    j_goto_raw(j, target);
    memcpy(j->xs, saved, sizeof(saved));
    j->fx = fx;
}

/* the branch insn (b, bl, b.cond, cbz or cbnz) to the translation of target, straight or through a stub below the block */
static void j_branch_raw(struct jctx *j, uint32_t insn, uint32_t target)
{
    void *code = target == j->b->start ? j->base : jit_lookup(j, target);
    if (code && a_reaches(insn, jdist(j->p, code))) {
        jw(j, a_retarget(insn, jdist(j->p, code)));
        return;
    }
    if (j->nex >= JIT_MAX_EXITS) {
        j->fail = 1;
        return;
    }
    j->ex[j->nex].site = j->p;
    j->ex[j->nex].target = target;
    j->ex[j->nex].code = code;
    j->ex[j->nex].full = (uint8_t)jx_whole(j);
    j->nex++;
    jw(j, insn);
}

static void j_goto_raw(struct jctx *j, uint32_t target)
{
    if (target >= STUB_BASE) {
        int bridge = target < STUB_END && !((target - STUB_BASE) & (STUB_SIZE - 1));
        j_mov32(j, 0, target);
        jw(j, a_b(jdist(j->p, j->t->jit_base + (bridge ? jit_stub_bridge_ok : jit_stub_indirect))));
        return;
    }
    j_branch_raw(j, a_b(0), target);
}

/* Whether j_goto(target) would be a single branch. */
static int j_goto_plain(const struct jctx *j, uint32_t target)
{
    if (target >= STUB_BASE) return 0;
    int own = target == j->b->start && j->loop && !(j->in_cold && j->bc_pin);
    if (j->fxmap && (own ? memcmp(&j->fx, &j->fx_loop, sizeof(j->fx)) != 0 : fx_pending(&j->fx))) return 0;
    for (unsigned r = 0; r < 8; ++r) {
        uint8_t have = j->xs[r];
        if (have == XS_NONE) return 0;
        if (own ? (j->xs_loop[r] == XS_FULL_DIRTY) != (have >= XS_FULL) : have == XS_FULL_DIRTY) return 0;
    }
    return 1;
}

/* The conditional branch insn to target, then what the other way needs is the caller's to emit. */
static uint32_t *j_goto_if(struct jctx *j, uint32_t insn, uint32_t target)
{
    uint32_t *site = j->p;
    if (!j_goto_plain(j, target)) {
        jw(j, insn);
        return site;
    }
    if (target == j->b->start && !(j->in_cold && j->bc_pin)) {
        j->self_loop = 1;
        uint32_t *to = j->loop ? (j->stores || j->calls) ? j->loop_head : j->post_check
                               : !j->stores && !j->calls && !j->in_cold && !j->fx_poly ? j->post_check : j->base;
        jw(j, a_retarget(insn, jdist(j->p, to)));
        return NULL;
    }
    j_branch_raw(j, insn, target);
    return NULL;
}

static uint32_t jjc_index(unsigned from, unsigned bits) { return a_bfm(1, BF_BFM, 2, from, 60, bits - 1); }
static uint32_t jjc_load(void) { return a_ldp(1, 1, 3, 16, 2, 0); }

/* x16 = the target cache's code for the guest address in w(eip), and NE when it has none; w2, w3 and w6 are used. The table
   is aligned to its size, so its address and the index make the entry's address with one bitfield insert. */
static void j_jjc_find(struct jctx *j, unsigned eip)
{
    int64_t pages = ((int64_t)(uintptr_t)j->t->jjc >> 12) - ((int64_t)(uintptr_t)j->p >> 12);
    jw(j, a_logr(0, LG_EOR, 0, 6, eip, eip, SH_LSR, 10));
    if (pages >= -(1 << 20) && pages < (1 << 20)) {
        jw(j, a_adrp((int32_t)pages, 2));
    } else {
        jw(j, a_movw(1, A_MOVZ, 2, (unsigned)((uintptr_t)j->t->jjc >> 16) & 0xffffu, 1));
        jw(j, a_movw(1, A_MOVK, 2, (unsigned)((uintptr_t)j->t->jjc >> 32) & 0xffffu, 2));
    }
    jw(j, jjc_index(6, j->t->jjc_bits));
    jw(j, jjc_load());
    jw(j, a_cmp_uxtw(3, eip));
    j->nzcv = 0;
}

/* where a called function returns to: only the low halves are in v8+r */
static void j_goto_ret(struct jctx *j, uint32_t target)
{
    uint8_t saved[8];
    memcpy(saved, j->xs, sizeof(saved));
    memset(j->xs, XS_LO, sizeof(j->xs));
    j_goto_raw(j, target);
    memcpy(j->xs, saved, sizeof(saved));
}

/* An indirect branch to the guest address in w(eip), through the thread's target cache. */
static void j_indirect(struct jctx *j, unsigned eip)
{
    uint8_t saved[8];
    struct jfx fx = j->fx;
    memcpy(saved, j->xs, sizeof(saved));
    jx_exit(j);
    memcpy(j->xs, saved, sizeof(saved));
    j->fx = fx;
    j_jjc_find(j, eip);
    jw(j, a_bcond(8, CNE));
    jw(j, a_br(16));
    if (eip) jw(j, a_mov(0, 0, eip));
    jw(j, a_b(jdist(j->p, j->t->jit_base + jit_stub_bridge)));
}

static void j_dep_goto(struct jctx *j, int way, uint32_t target)
{
    if (j->dep_exit == way) jw(j, A_DMB_ISHLD);
    j_goto(j, target);
}

static void j_branch2_on(struct jctx *j, uint32_t insn, uint32_t target, uint32_t next)
{
    uint32_t *far = j->p;
    if (j->dep_exit == 1) jw(j, insn);
    else far = j_goto_if(j, insn, target);
    j_dep_goto(j, 2, next);
    if (!far) return;
    *far = a_retarget(insn, jdist(far, j->p));
    j_dep_goto(j, 1, target);
}

/* Branches to target when the condition holds, else to next. */
static void j_branch2(struct jctx *j, int cond, uint32_t target, uint32_t next)
{
    if (cond == JC_ALWAYS) {
        j_dep_goto(j, 1, target);
        return;
    }
    if (cond == JC_NEVER) {
        j_dep_goto(j, 2, next);
        return;
    }
    j_branch2_on(j, cond == JC_REG ? a_cbz(1, 0, 0) : a_bcond(0, (unsigned)cond), target, next);
}

/* the return-stack entry for a return address stored at the guest esp, loaded or stored: entries are indexed by esp,
   so a call and its return find the same one without a stack pointer of their own. An entry whose eip has bit 63 set
   holds a slot with the code to go on at; one without, the address after a host bl or blr. */
_Static_assert(OFS(jras) <= 504 && !(OFS(jras) & 7), "jras reach");
static void j_ras_ldst(struct jctx *j, int load, unsigned eip, unsigned at)
{
    uint32_t enc = 0;
    bitmask_enc((JRAS_SIZE - 1) << 2, 0, &enc);
    jw(j, a_logi(0, LG_AND, 2, JG(R_ESP), enc));
    jw(j, a_addr(1, AS_ADD, 3, JX, 2, SH_LSL, 2));
    jw(j, a_ldp(1, load, eip, at, 3, OFS(jras)));
}

static void j_ras_slot(struct jctx *j, void **slot)
{
    uint32_t enc = 0;
    bitmask_enc(UINT64_C(1) << 63, 1, &enc);
    jw(j, a_logi(1, LG_ORR, 1, 1, enc));
    j_ldlit(j, 4, (uint64_t)(uintptr_t)slot);
    j_ras_ldst(j, 0, 1, 4);
}

/* after the call's push; w1 holds next when have_next */
static void j_ras_push(struct jctx *j, uint32_t next, int have_next)
{
    void **slot = jdata(j, sizeof(void *));
    if (!slot) return;
    *slot = j->t->jit_base + jit_stub_slot;
    if (!have_next) j_mov32(j, 1, next);
    j_ras_slot(j, slot);
}

static int jit_native_ret = 1;

/* A direct call as a host bl, so the host return predictor sees the guest's call and return: the return-stack
   entry holds the address just after the bl, where the call continues to next */
static int j_native_call(struct jctx *j, const struct uop *u)
{
    uint32_t target = u->br.target;
    if (!jit_native_ret || target >= STUB_BASE || j->in_cold) return 0;
    uint8_t saved[8];
    struct jfx fx = j->fx;
    memcpy(saved, j->xs, sizeof(saved));
    uint32_t *adr = j->p;
    jw(j, a_adr(0, 4));
    j_ras_ldst(j, 0, 1, 4);
    jx_exit(j);
    j_branch_raw(j, a_bl(0), target);
    *adr = a_adr(jdist(adr, j->p), 4);
    j_goto_ret(j, u->next);
    memcpy(j->xs, saved, sizeof(saved));
    j->fx = fx;
    return 1;
}

/* An indirect call to the guest address in w5 as a host blr when the target cache has it; otherwise the slot
   entry and the plain indirect path, so every host return matches a host call */
static int j_native_icall(struct jctx *j, const struct uop *u)
{
    if (!jit_native_ret || j->in_cold) return 0;
    void **slot = jdata(j, sizeof(void *));
    if (!slot) return 0;
    *slot = j->t->jit_base + jit_stub_slot;
    uint8_t saved[8];
    struct jfx fx = j->fx;
    memcpy(saved, j->xs, sizeof(saved));
    jx_exit(j);
    memcpy(j->xs, saved, sizeof(saved));
    j->fx = fx;
    j_jjc_find(j, 5);
    uint32_t *miss = j->p;
    jw(j, a_bcond(0, CNE));
    uint32_t *adr = j->p;
    jw(j, a_adr(0, 4));
    j_ras_ldst(j, 0, 1, 4);
    jw(j, a_blr(16));
    *adr = a_adr(jdist(adr, j->p), 4);
    j_goto_ret(j, u->next);
    *miss = a_bcond(jdist(miss, j->p), CNE);
    j_ras_slot(j, slot);
    jw(j, a_mov(0, 0, 5));
    jw(j, a_b(jdist(j->p, j->t->jit_base + jit_stub_bridge)));
    j->nzcv = 0;
    return 1;
}

static unsigned jx_held(const struct jctx *j)
{
    unsigned held = 0;
    for (unsigned r = 0; r < 8; ++r)
        held |= (j->xs[r] == XS_NONE ? 0u : j->xs[r] >= XS_FULL ? 3u : 1u) << (2 * r);
    return held;
}

/* where the translation is, as jmap_off counts */
static uint32_t j_off(const struct jctx *j)
{
    return j->in_cold ? j->cold_off + (uint32_t)(j->p - j->cold_base) : (uint32_t)(j->p - j->base);
}

/* the guest address samples and faults report for the code emitted from here on */
static void j_map(struct jctx *j, uint32_t eip)
{
    fx_note(j);
    if (j->nspot < (unsigned)j->b->nuop + 8) j->spot[j->nspot++] = (struct jspot){(uint16_t)j_off(j), (uint16_t)jx_held(j), eip};
}

static void j_push_next(struct jctx *j, uint32_t next)
{
    j_mov32(j, 1, next);
    j_slot_ldst(j, -4, 0, 1);
    j_esp_add(j, -4);
}

static int jit_is_stub(uint32_t a)
{
    return a >= STUB_BASE && a < STUB_END && !((a - STUB_BASE) & (STUB_SIZE - 1));
}

#include "jit_leaf.h"

/* The host address of the guest stack pointer after the push stays in x17. */
static void j_push_leaf(struct jctx *j, uint32_t next)
{
    jw(j, a_addi(0, AS_SUB, 0, JG(R_ESP), 4, 0));
    jw(j, a_add_uxtw(17, JMB, 0));
    j_mov32(j, 1, next);
    jw(j, a_ldst(2, 0, 1, 17, 0));
    jw(j, a_mov(0, JG(R_ESP), 0));
}

/* The leaf bridge's fast path, without a gcall. insn_eip says which bridge a fault is in. The x87 unit's rounding toward
   zero is not for the GL calls that multiply matrices. */
static void j_leaf_call(struct jctx *j, uint64_t leaf, int wide, uint32_t stub, uint32_t next)
{
    for (unsigned k = 0; k < 4; ++k) jw(j, a_ldp(0, 0, JG(2 * k), JG(2 * k + 1), JX, (int)(8 * k)));
    jw(j, a_ldst(3, 0, JZR, JX, OFS(cur)));
    j_mov32(j, 0, stub);
    jw(j, a_ldst(2, 0, 0, JX, COFS(insn_eip)));
    jw(j, a_addi(1, AS_ADD, 0, 17, 4, 0));
    if (j->t->jit_rz && (j->fps == JFP_UNK || j->fps == JFP_RZ)) {
        uint32_t enc = 0;
        bitmask_enc(3u << 22, 0, &enc);
        jw(j, a_mrs_fpcr(16));
        jw(j, a_logi(0, LG_EOR, 16, 16, enc));
        jw(j, a_cbz(1, 8, 16));
        jw(j, a_msr_fpcr(JZR));
        if (j->fps == JFP_RZ) j->fps = JFP_ZERO;
    }
    j_ldlit(j, 16, leaf);
    jw(j, a_blr(16));
    j_map(j, next);
    jw(j, a_mov(0, JG(R_EAX), 0));
    jw(j, wide ? a_bfm(1, BF_UBFM, JG(R_EDX), 0, 32, 63) : a_mov(0, JG(R_EDX), JZR));
    j_mov32(j, 1, next);
    jw(j, a_ldst(2, 0, 1, JX, COFS(insn_eip)));
}

/* after a leaf bridge: pops the return address and lets a waiting signal in */
static void j_leaf_return(struct jctx *j, uint32_t next)
{
    jw(j, a_ldst(3, 1, 2, JX, OFS(owner)));
    jw(j, a_addi(0, AS_ADD, JG(R_ESP), JG(R_ESP), 4, 0));
    jw(j, a_ldst(2, 1, 2, 2, (unsigned)offsetof(struct gthread, sig_pending)));
    uint32_t *signal = j->p;
    jw(j, a_cbz(1, 0, 2));
    j_goto(j, next);
    *signal = a_cbz(1, jdist(signal, j->p), 2);
    j_mov32(j, 1, next);
    jw(j, a_b(jdist(j->p, j->t->jit_base + jit_stub_leaf_signal)));
}

static int jwp_stub(uint32_t stub);

/* A direct call to a leaf bridge's stub, or to an import stub (jmp rel32 or jmp *[cell]) that leads to one. The
   import stub's bytes (and cell) are checked as its own block would check them. A program may write a jump over the
   bridge's stub: its page is protected, or else its bytes are checked too. */
static int j_bridge_call(struct jctx *j, const struct uop *u)
{
    uint32_t target = u->br.target, next = u->next, stub = target, cell = 0, len = 0;
    const uint8_t *p = NULL;
    if (target < STUB_BASE) {
        if (!gmem_is_mapped(target, 6)) return 0;
        p = g2code(target);
        if (p[0] == 0xe9) {
            int32_t rel;
            memcpy(&rel, p + 1, 4);
            stub = target + 5 + (uint32_t)rel;
            len = 5;
        } else if (p[0] == 0xff && p[1] == 0x25) {
            memcpy(&cell, p + 2, 4);
            if (!gmem_is_mapped(cell, 4)) return 0;
            stub = mr32(cell);
            len = 6;
        } else {
            return 0;
        }
    }
    if (!jit_is_stub(stub) || stub_patched(stub)) return 0;
    uint32_t id = (stub - STUB_BASE) / STUB_SIZE;
    uint64_t narrow = (uint64_t)(uintptr_t)bridge_leaf(id), leaf = narrow ? narrow : (uint64_t)(uintptr_t)bridge_wide_leaf(id);
    if (!leaf) return 0;
    jx_exit(j);
    fx_drop(j);
    for (unsigned r = 0; r < 8; ++r)
        if (j->xs[r] >= XS_FULL) j->xs[r] = XS_LO_DIRTY;
    j->calls = 1;
    j_push_leaf(j, next);
    uint32_t *guard[3];
    unsigned nguard = 0;
    if (len) {
        j_map(j, target);
        int32_t toff = (target & 0xfff) <= 0x1000 - 8 ? 0 : (int32_t)len - 8;
        unsigned spare = 64 - 8 * len;
        j_mov32(j, 16, target + (uint32_t)toff);
        jw(j, a_ldstr(3, 1, 0, JMB, 16));
        j_ldlit(j, 1, toff ? raw64(p + toff) >> spare : raw64(p) << spare);
        jw(j, a_addr(1, AS_SUBS, JZR, 1, 0, toff ? SH_LSR : SH_LSL, spare));
        guard[nguard++] = j->p;
        jw(j, a_bcond(0, CNE));
        if (cell) {
            j_mov32(j, 16, cell);
            jw(j, a_ldstr(2, 1, 0, JMB, 16));
            j_mov32(j, 1, stub);
            jw(j, a_addr(0, AS_SUBS, JZR, 0, 1, 0, 0));
            guard[nguard++] = j->p;
            jw(j, a_bcond(0, CNE));
        }
    }
    if (jwp_stub(stub)) {
        j->leaf_stub = stub;
    } else {
        j_mov32(j, 16, stub);
        jw(j, a_ldstr(2, 1, 0, JMB, 16));
        j_mov32(j, 1, STUB_FILL);
        jw(j, a_addr(0, AS_SUBS, JZR, 0, 1, 0, 0));
        guard[nguard++] = j->p;
        jw(j, a_bcond(0, CNE));
    }
    j_map(j, stub);
    struct jlabel slow = {{0}, 0};
    if (j_leaf_inline(j, bridge_code(id), &slow, &leaf)) {
        j_leaf_return(j, next);
        j_map(j, stub);
        j_here(j, &slow);
    }
    j_leaf_call(j, leaf, !narrow, stub, next);
    j_leaf_return(j, next);
    if (nguard) {
        for (unsigned k = 0; k < nguard; ++k) *guard[k] = a_bcond(jdist(guard[k], j->p), CNE);
        j_map(j, u->eip);
        j_ras_push(j, next, 0);
        j_goto(j, target);
    } else {
        j_map(j, u->eip);
    }
    j->nzcv = 0;
    j->fk = FK_UNKNOWN;
    return 1;
}

/* ---- the uop table ---- */

enum {
    K_NONE,
    K_MOV4RR, K_MOV4RI, K_MOV4RM, K_MOV4MR, K_MOV4MI,
    K_MOV2RM, K_MOV2MR, K_MOV2MI,
    K_MOV1RR, K_MOV1RI, K_MOV1RM, K_MOV1MR, K_MOV1MI,
    K_LEA, K_MOVZB_RR, K_MOVZB_RM, K_MOVZW_RR, K_MOVZW_RM, K_MOVSB_RR, K_MOVSB_RM, K_MOVSW_RR, K_MOVSW_RM,
    K_XCHG, K_CDQ, K_CWDE, K_PUSHR, K_PUSHI, K_PUSHM, K_POPR, K_LEAVE,
    K_NOT, K_NEG, K_NEG_NF, K_INCR, K_DECR, K_INCR_NF, K_DECR_NF, K_INCM, K_DECM, K_INCM_NF, K_DECM_NF,
    K_ALU, K_TEST, K_SHIFT_NF, K_IMUL_NF, K_MUL1_NF, K_SHIFT, K_IMUL, K_MUL1, K_DIV,
    K_SETCC, K_CMOVRR, K_CMOVRM,
    K_JMP, K_EXIT, K_JCC, K_FC, K_CALL, K_CALLR, K_CALLM, K_JMPR, K_JMPM, K_RET, K_JECXZ, K_LOOP,
    K_GEND, K_FCOMIS,
    K_XMOVRR, K_XLD, K_XST, K_MOVSD_RR, K_MOVSD_RM, K_MOVSD_MR, K_MOVSS_RR, K_MOVSS_RM, K_MOVSS_MR,
    K_MOVQ_XR, K_MOVD_XR, K_MOVD_RX, K_SARITH, K_COMIS, K_CVTSI2, K_CVTT2SI, K_CVTSD2SS, K_CVTSS2SD, K_XLOGIC,
    K_VUOP, K_VINT, K_VSSE,
    K_XFREE, K_X87, K_GENERIC,
};

struct jdesc {
    uop_fn *fn;
    uint8_t kind, a, b, c;
};

enum { JD_BITS = 12, JD_SIZE = 1u << JD_BITS };
static struct jdesc jdescs[JD_SIZE];

static inline unsigned jd_hash(uop_fn *fn)
{
    uint64_t v = (uint64_t)(uintptr_t)fn;
    return (unsigned)((v * 0x9e3779b97f4a7c15ull) >> (64 - JD_BITS));
}

static void jd_add(uop_fn *fn, unsigned kind, unsigned a, unsigned b, unsigned c)
{
    unsigned h = jd_hash(fn);
    while (jdescs[h].fn && jdescs[h].fn != fn) h = (h + 1) & (JD_SIZE - 1);
    jdescs[h].fn = fn;
    jdescs[h].kind = (uint8_t)kind;
    jdescs[h].a = (uint8_t)a;
    jdescs[h].b = (uint8_t)b;
    jdescs[h].c = (uint8_t)c;
}

static const struct jdesc *jd_find(uop_fn *fn)
{
    unsigned h = jd_hash(fn);
    while (jdescs[h].fn) {
        if (jdescs[h].fn == fn) return &jdescs[h];
        h = (h + 1) & (JD_SIZE - 1);
    }
    return NULL;
}

static void jv_init(void);

static void jd_init(void)
{
    for (unsigned z = 0; z < 2; ++z)
        for (unsigned form = 0; form < 5; ++form)
            for (unsigned k = 0; k < 8; ++k)
                for (unsigned nf = 0; nf < 2; ++nf)
                    jd_add(alu_table[z][form][k][nf], K_ALU, k, z ? 1 : 4, form | nf << 3);
    static uop_fn *const tests[2][4] = {{test4rr, test4ri, test4mr, test4mi}, {test1rr, test1ri, test1mr, test1mi}};
    for (unsigned z = 0; z < 2; ++z)
        for (unsigned form = 0; form < 4; ++form) jd_add(tests[z][form], K_TEST, 0, z ? 1 : 4, form);
    for (unsigned f = 0; f < 18; ++f)
        for (unsigned cc = 0; cc < 16; ++cc) jd_add(fused_table[f][cc], K_FC, f, cc, 0);
    for (unsigned f = 0; f < 4; ++f)
        for (unsigned cc = 0; cc < 16; ++cc) jd_add(fused_comis[f][cc], K_FCOMIS, f, cc, 0);
    jd_add(xmov_rr, K_XMOVRR, 0, 0, 0);
    jd_add(xld_u, K_XLD, 0, 0, 0);
    jd_add(xld_a, K_XLD, 1, 0, 0);
    jd_add(xst_u, K_XST, 0, 0, 0);
    jd_add(xst_a, K_XST, 1, 0, 0);
    jd_add(movsd_rr, K_MOVSD_RR, 0, 0, 0);
    jd_add(movsd_rm, K_MOVSD_RM, 0, 0, 0);
    jd_add(movsd_mr, K_MOVSD_MR, 0, 0, 0);
    jd_add(movq_xm, K_MOVSD_RM, 0, 0, 0);
    jd_add(movq_mx, K_MOVSD_MR, 0, 0, 0);
    jd_add(movss_rr, K_MOVSS_RR, 0, 0, 0);
    jd_add(movss_rm, K_MOVSS_RM, 0, 0, 0);
    jd_add(movss_mr, K_MOVSS_MR, 0, 0, 0);
    jd_add(movd_xm, K_MOVSS_RM, 0, 0, 0);
    jd_add(movd_mx, K_MOVSS_MR, 0, 0, 0);
    jd_add(movq_xr, K_MOVQ_XR, 0, 0, 0);
    jd_add(movd_xr, K_MOVD_XR, 0, 0, 0);
    jd_add(movd_rx, K_MOVD_RX, 0, 0, 0);
    {
        static uop_fn *const ar[2][4][4] = {
            {{addss_rr, addss_rm, maddss_rr, maddss_rm}, {subss_rr, subss_rm, msubss_rr, msubss_rm},
             {mulss_rr, mulss_rm, mmulss_rr, mmulss_rm}, {divss_rr, divss_rm, mdivss_rr, mdivss_rm}},
            {{addsd_rr, addsd_rm, maddsd_rr, maddsd_rm}, {subsd_rr, subsd_rm, msubsd_rr, msubsd_rm},
             {mulsd_rr, mulsd_rm, mmulsd_rr, mmulsd_rm}, {divsd_rr, divsd_rm, mdivsd_rr, mdivsd_rm}},
        };
        for (unsigned dbl = 0; dbl < 2; ++dbl)
            for (unsigned op = 0; op < 4; ++op)
                for (unsigned form = 0; form < 4; ++form) jd_add(ar[dbl][op][form], K_SARITH, op, dbl, form);
    }
    jd_add(comiss_rr, K_COMIS, 0, 0, 0);
    jd_add(comiss_rm, K_COMIS, 0, 0, 1);
    jd_add(comisd_rr, K_COMIS, 0, 1, 0);
    jd_add(comisd_rm, K_COMIS, 0, 1, 1);
    jd_add(cvtsi2ss_rr, K_CVTSI2, 0, 0, 0);
    jd_add(cvtsi2ss_rm, K_CVTSI2, 0, 0, 1);
    jd_add(cvtsi2sd_rr, K_CVTSI2, 0, 1, 0);
    jd_add(cvtsi2sd_rm, K_CVTSI2, 0, 1, 1);
    jd_add(cvttss2si_rr, K_CVTT2SI, 0, 0, 0);
    jd_add(cvttss2si_rm, K_CVTT2SI, 0, 0, 1);
    jd_add(cvttsd2si_rr, K_CVTT2SI, 0, 1, 0);
    jd_add(cvttsd2si_rm, K_CVTT2SI, 0, 1, 1);
    jd_add(cvtsd2ss_rr, K_CVTSD2SS, 0, 0, 0);
    jd_add(cvtsd2ss_rm, K_CVTSD2SS, 0, 0, 1);
    jd_add(cvtss2sd_rr, K_CVTSS2SD, 0, 0, 0);
    jd_add(cvtss2sd_rm, K_CVTSS2SD, 0, 0, 1);
    jd_add(xand_rr, K_XLOGIC, 0, 0, 0);
    jd_add(xand_rm, K_XLOGIC, 0, 0, 1);
    jd_add(xandn_rr, K_XLOGIC, 1, 0, 0);
    jd_add(xandn_rm, K_XLOGIC, 1, 0, 1);
    jd_add(xor__rr, K_XLOGIC, 2, 0, 0);
    jd_add(xor__rm, K_XLOGIC, 2, 0, 1);
    jd_add(xxor_rr, K_XLOGIC, 3, 0, 0);
    jd_add(xxor_rm, K_XLOGIC, 3, 0, 1);
    {
        static const struct { uop_fn *rr, *rm; uint8_t op, p; } vu[] = {
            {addps_rr, addps_rm, 0x58, 0}, {addpd_rr, addpd_rm, 0x58, 1}, {mulps_rr, mulps_rm, 0x59, 0},
            {mulpd_rr, mulpd_rm, 0x59, 1}, {subps_rr, subps_rm, 0x5c, 0}, {subpd_rr, subpd_rm, 0x5c, 1},
            {divps_rr, divps_rm, 0x5e, 0}, {divpd_rr, divpd_rm, 0x5e, 1}, {shufps_rr, shufps_rm, 0xc6, 0},
            {shufpd_rr, shufpd_rm, 0xc6, 1}, {pshufd_rr, pshufd_rm, 0x70, 1}, {pshuflw_rr, pshuflw_rm, 0x70, 2},
            {pshufhw_rr, pshufhw_rm, 0x70, 3}, {cvtdq2ps_rr, cvtdq2ps_rm, 0x5b, 0}, {cvttps2dq_rr, cvttps2dq_rm, 0x5b, 3},
        };
        for (unsigned k = 0; k < sizeof(vu) / sizeof(vu[0]); ++k) {
            jd_add(vu[k].rr, K_VUOP, vu[k].op, vu[k].p, 0);
            jd_add(vu[k].rm, K_VUOP, vu[k].op, vu[k].p, 1);
        }
        jd_add(vint_rr, K_VINT, 0, 0, 0);
        jd_add(vint_rm, K_VINT, 0, 0, 1);
        jd_add(op_sse, K_VSSE, 0, 0, 0);
        jv_init();
    }
    for (unsigned cc = 0; cc < 16; ++cc) {
        jd_add(jcc_table[cc], K_JCC, 0, cc, 0);
        jd_add(setcc_table[cc], K_SETCC, 0, cc, 0);
        jd_add(cmovrr_table[cc], K_CMOVRR, 0, cc, 0);
        jd_add(cmovrm_table[cc], K_CMOVRM, 0, cc, 0);
    }
    jd_add(mov4rr, K_MOV4RR, 0, 0, 0);
    jd_add(mov4ri, K_MOV4RI, 0, 0, 0);
    jd_add(mov4rm, K_MOV4RM, 0, 0, 0);
    jd_add(mov4mr, K_MOV4MR, 0, 0, 0);
    jd_add(mov4mi, K_MOV4MI, 0, 0, 0);
    jd_add(mov2rm, K_MOV2RM, 0, 0, 0);
    jd_add(mov2mr, K_MOV2MR, 0, 0, 0);
    jd_add(mov2mi, K_MOV2MI, 0, 0, 0);
    jd_add(mov1rr, K_MOV1RR, 0, 0, 0);
    jd_add(mov1ri, K_MOV1RI, 0, 0, 0);
    jd_add(mov1rm, K_MOV1RM, 0, 0, 0);
    jd_add(mov1mr, K_MOV1MR, 0, 0, 0);
    jd_add(mov1mi, K_MOV1MI, 0, 0, 0);
    jd_add(lea4, K_LEA, 0, 0, 0);
    jd_add(movzb4rr, K_MOVZB_RR, 0, 0, 0);
    jd_add(movzb4rm, K_MOVZB_RM, 0, 0, 0);
    jd_add(movzw4rr, K_MOVZW_RR, 0, 0, 0);
    jd_add(movzw4rm, K_MOVZW_RM, 0, 0, 0);
    jd_add(movsb4rr, K_MOVSB_RR, 0, 0, 0);
    jd_add(movsb4rm, K_MOVSB_RM, 0, 0, 0);
    jd_add(movsw4rr, K_MOVSW_RR, 0, 0, 0);
    jd_add(movsw4rm, K_MOVSW_RM, 0, 0, 0);
    jd_add(xchg4rr, K_XCHG, 0, 0, 0);
    jd_add(op_cdq, K_CDQ, 0, 0, 0);
    jd_add(op_cwde, K_CWDE, 0, 0, 0);
    jd_add(push4r, K_PUSHR, 0, 0, 0);
    jd_add(push4i, K_PUSHI, 0, 0, 0);
    jd_add(push4m, K_PUSHM, 0, 0, 0);
    jd_add(pop4r, K_POPR, 0, 0, 0);
    jd_add(op_leave, K_LEAVE, 0, 0, 0);
    jd_add(not4r, K_NOT, 0, 0, 0);
    jd_add(neg4r, K_NEG, 0, 0, 0);
    jd_add(neg4r_nf, K_NEG_NF, 0, 0, 0);
    jd_add(inc4r, K_INCR, 0, 0, 0);
    jd_add(dec4r, K_DECR, 0, 0, 0);
    jd_add(inc4r_nf, K_INCR_NF, 0, 0, 0);
    jd_add(dec4r_nf, K_DECR_NF, 0, 0, 0);
    jd_add(inc4m, K_INCM, 0, 0, 0);
    jd_add(dec4m, K_DECM, 0, 0, 0);
    jd_add(inc4m_nf, K_INCM_NF, 0, 0, 0);
    jd_add(dec4m_nf, K_DECM_NF, 0, 0, 0);
    jd_add(shl4ri_nf, K_SHIFT_NF, 0, 0, 0);
    jd_add(shr4ri_nf, K_SHIFT_NF, 1, 0, 0);
    jd_add(sar4ri_nf, K_SHIFT_NF, 2, 0, 0);
    jd_add(shl4rc_nf, K_SHIFT_NF, 0, 1, 0);
    jd_add(shr4rc_nf, K_SHIFT_NF, 1, 1, 0);
    jd_add(sar4rc_nf, K_SHIFT_NF, 2, 1, 0);
    jd_add(imul4rr_nf, K_IMUL_NF, 0, 0, 0);
    jd_add(imul4rri_nf, K_IMUL_NF, 1, 0, 0);
    jd_add(imul4rm_nf, K_IMUL_NF, 2, 0, 0);
    jd_add(imul4rmi_nf, K_IMUL_NF, 3, 0, 0);
    jd_add(mul14r_nf, K_MUL1_NF, 0, 0, 0);
    jd_add(mul14m_nf, K_MUL1_NF, 0, 1, 0);
    jd_add(imul14r_nf, K_MUL1_NF, 1, 0, 0);
    jd_add(imul14m_nf, K_MUL1_NF, 1, 1, 0);
    jd_add(op_jmp, K_JMP, 0, 0, 0);
    jd_add(op_exit, K_EXIT, 0, 0, 0);
    jd_add(op_call, K_CALL, 0, 0, 0);
    jd_add(op_callr, K_CALLR, 0, 0, 0);
    jd_add(op_callm, K_CALLM, 0, 0, 0);
    jd_add(op_jmpr, K_JMPR, 0, 0, 0);
    jd_add(op_jmpm, K_JMPM, 0, 0, 0);
    jd_add(op_ret, K_RET, 0, 0, 0);
    jd_add(op_jecxz, K_JECXZ, 0, 0, 0);
    jd_add(op_loop, K_LOOP, 0, 0, 0);
    jd_add(op_generic_end, K_GEND, 0, 0, 0);
    jd_add(shl4ri, K_SHIFT, 0, 0, 0);
    jd_add(shr4ri, K_SHIFT, 1, 0, 0);
    jd_add(sar4ri, K_SHIFT, 2, 0, 0);
    jd_add(shl4rc, K_SHIFT, 0, 1, 0);
    jd_add(shr4rc, K_SHIFT, 1, 1, 0);
    jd_add(sar4rc, K_SHIFT, 2, 1, 0);
    jd_add(imul4rr, K_IMUL, 0, 0, 0);
    jd_add(imul4rri, K_IMUL, 1, 0, 0);
    jd_add(imul4rm, K_IMUL, 2, 0, 0);
    jd_add(imul4rmi, K_IMUL, 3, 0, 0);
    jd_add(mul14r, K_MUL1, 0, 0, 0);
    jd_add(mul14m, K_MUL1, 0, 1, 0);
    jd_add(imul14r, K_MUL1, 1, 0, 0);
    jd_add(imul14m, K_MUL1, 1, 1, 0);
    jd_add(div4r, K_DIV, 0, 0, 0);
    jd_add(div4m, K_DIV, 0, 1, 0);
    jd_add(idiv4r, K_DIV, 1, 0, 0);
    jd_add(idiv4m, K_DIV, 1, 1, 0);
    jd_add(op_x87, K_X87, 0, 0, 0);
    jd_add(op_generic, K_GENERIC, 0, 0, 0);
    static uop_fn *const xfree[] = {setcc_slow, cmovrr_slow, cmovrm_slow};
    for (unsigned k = 0; k < sizeof(xfree) / sizeof(xfree[0]); ++k) jd_add(xfree[k], K_XFREE, 0, 0, 0);
}

/* ---- fallback through the uop handlers ---- */

#define BLOCK_OF(u) ((struct block *)(void *)((uint8_t *)(u) - offsetof(struct block, uops)))

HANDLER(op_jit_count)
{
    struct block *b = BLOCK_OF(u);
    if (++b->hits >= jit_threshold) {
        c->eip = b->start;
        return 0;
    }
    uop_fn *f = b->first;
    __attribute__((musttail)) return f(c, u, m);
}

HANDLER(op_jit_enter)
{
    c->eip = BLOCK_OF(u)->start;
    return 0;
}

HANDLER(op_jit_taken) { return 1; }
HANDLER(op_jit_fall) { return 2; }
HANDLER(op_jit_resume) { return 3; }

static _Alignas(64) uint8_t jit_fake[2][192];

static struct block *jit_fake_block(int which)
{
    return (struct block *)(void *)(jit_fake[which] + 64);
}

static void jit_fake_init(void)
{
    for (int k = 0; k < 2; ++k) {
        struct block *b = jit_fake_block(k);
        memset(jit_fake[k], 0, sizeof(jit_fake[k]));
        b->start = STUB_BASE;
        b->nsnap = 1;
        b->toff = 0;
        b->tmask = 0;
        b->uops[0].fn = k ? op_jit_fall : op_jit_taken;
    }
}

/* ---- S32_JIT_STATS: how often each fallback runs ---- */

enum { JSTAT_SIZE = 1u << 14, JSTAT_COLD = 1u << 31, JSTAT_RESUME = 1u << 30, JSTAT_INTERP = 1u << 29, JSTAT_HELPER = 1u << 28 };

struct jstat {
    uint64_t count;
    uop_fn *fn;
    uint32_t key;
    uint32_t eip;
};

static struct jstat *jstats;
static const char *jstats_path;

static pthread_mutex_t jstats_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t jstats_spill;

static uint32_t jstat_key(const struct uop *u, uop_fn *fn)
{
    if (fn != op_sse && fn != op_generic && fn != op_generic_end && fn != op_x87) return 0;
    const struct insn *in = &u->in;
    return (uint32_t)in->op | (uint32_t)(in->pfx & 0x0f) << 12 | (uint32_t)in->reg << 16 | (uint32_t)(in->mod == 3) << 19 |
           (uint32_t)(in->mod == 3 ? in->rm : 0) << 20;
}

static uint64_t *jstat_slot(uop_fn *fn, uint32_t key, uint32_t eip)
{
    uint64_t h = ((uint64_t)(uintptr_t)fn ^ (uint64_t)key * 0x9e3779b97f4a7c15ull) * 0xff51afd7ed558ccdull;
    unsigned i = (unsigned)(h >> 50) & (JSTAT_SIZE - 1);
    pthread_mutex_lock(&jstats_lock);
    for (unsigned n = 0; n < JSTAT_SIZE; ++n, i = (i + 1) & (JSTAT_SIZE - 1)) {
        struct jstat *s = &jstats[i];
        if (s->eip && s->fn == fn && s->key == key) break;
        if (!s->eip) {
            s->fn = fn;
            s->key = key;
            s->eip = eip | 1u;
            break;
        }
    }
    struct jstat *s = &jstats[i];
    pthread_mutex_unlock(&jstats_lock);
    return (s->eip && s->fn == fn && s->key == key) ? &s->count : &jstats_spill;
}

static void j_count(struct jctx *j, uop_fn *fn, uint32_t key, uint32_t eip)
{
    if (!jstats) return;
    j_ldlit(j, 17, (uint64_t)(uintptr_t)jstat_slot(fn, key, eip));
    jw(j, a_movw(1, A_MOVZ, 16, 1, 0));
    jw(j, 0xF8200000u | 16u << 16 | 17u << 5 | 31u);
}

/* a helper call on behalf of the current uop: which kind, counted under the uop's handler */
static void j_count_helper(struct jctx *j, unsigned which)
{
    if (!jstats) return;
    const struct uop *u = &j->b->uops[j->uop_index];
    uop_fn *fn = j->uop_index == 0 ? j->b->first : u->fn;
    j_count(j, fn, JSTAT_HELPER | which << 24 | jstat_key(u, fn), u->eip);
}

static int jstat_cmp(const void *a, const void *b)
{
    uint64_t x = ((const struct jstat *)a)->count, y = ((const struct jstat *)b)->count;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void jstats_dump(void)
{
    struct jstat *copy = malloc(JSTAT_SIZE * sizeof(*copy));
    if (!copy) return;
    memcpy(copy, jstats, JSTAT_SIZE * sizeof(*copy));
    qsort(copy, JSTAT_SIZE, sizeof(*copy), jstat_cmp);
    uint64_t total = jstats_spill;
    for (unsigned k = 0; k < JSTAT_SIZE; ++k) total += copy[k].count;
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s.tmp", jstats_path);
    FILE *f = fopen(tmp, "w");
    if (f) {
        fprintf(f, "total %llu spill %llu\n", (unsigned long long)total, (unsigned long long)jstats_spill);
        fprintf(f, "dispatch: fast %llu linking %llu stale %llu jjc-miss %llu; compiled %llu built %llu resets %llu replaced %llu\n",
                (unsigned long long)jstats_ev[0], (unsigned long long)jstats_ev[1], (unsigned long long)jstats_ev[2],
                (unsigned long long)jstats_ev[3], (unsigned long long)jstats_ev[4], (unsigned long long)jstats_ev[5],
                (unsigned long long)jstats_ev[6], (unsigned long long)jstats_ev[7]);
        fprintf(f, "bytes: blocks %llu code %llu data %llu; code nearly full %llu\n", (unsigned long long)jstats_ev[8],
                (unsigned long long)jstats_ev[9], (unsigned long long)jstats_ev[10], (unsigned long long)jstats_ev[11]);
        fprintf(f, "mxcsr: g-mode blocks %llu retranslated %llu\n", (unsigned long long)jstats_ev[12],
                (unsigned long long)jstats_ev[13]);
        fprintf(f, "xmm: blocks with an entry for whole registers %llu, branches linked to one %llu\n",
                (unsigned long long)jstats_ev[16], (unsigned long long)jstats_ev[17]);
        fprintf(f, "lazy flags: stores skipped %llu, blocks translated again %llu\n", (unsigned long long)jstats_ev[15],
                (unsigned long long)jstats_ev[14]);
        for (unsigned k = 0; k < 300 && copy[k].count; ++k) {
            const struct jstat *s = &copy[k];
            Dl_info info;
            const char *name = s->fn && dladdr((void *)s->fn, &info) && info.dli_sname ? info.dli_sname : "-";
            static const char *const helpers[4] = {"helper", "helper-cond", "helper-cf", "helper-flags"};
            const char *what = (s->key & JSTAT_RESUME) ? "mxcsr-resume" : (s->key & JSTAT_INTERP) ? "untranslated"
                               : (s->key & JSTAT_COLD) ? "cold" : (s->key & JSTAT_HELPER) ? helpers[(s->key >> 24) & 3] : "hot";
            uint32_t key = s->key & 0x00ffffffu;
            fprintf(f, "%12llu %5.1f%%  %-13s %-22s", (unsigned long long)s->count, 100.0 * (double)s->count / (double)(total ? total : 1),
                    what, name);
            if (key) fprintf(f, " op=%03x pfx=%x reg=%u %s rm=%u", key & 0xfff, (key >> 12) & 15, (key >> 16) & 7,
                             (key >> 19) & 1 ? "r" : "m", (key >> 20) & 7);
            fprintf(f, "  eip=%08x\n", s->eip & ~1u);
        }
        fclose(f);
        rename(tmp, jstats_path);
    }
    free(copy);
}

static void *jstats_thread(void *arg)
{
    (void)arg;
    for (;;) {
        sleep(2);
        jstats_dump();
    }
    return NULL;
}

static void *jcost_thread(void *arg)
{
    FILE *f = arg;
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    for (unsigned k = 0;; ++k) {
        fprintf(f, "%.1f", k * 0.5);
        for (unsigned i = 0; i < JCOST_KINDS; ++i)
            fprintf(f, " %llu %.3f %llu", (unsigned long long)jcost_sum[i].count,
                    (double)jcost_sum[i].ticks * tb.numer / tb.denom / 1e6, (unsigned long long)jcost_sum[i].bytes);
        fprintf(f, "\n");
        fflush(f);
        usleep(500000);
    }
    return NULL;
}

static void jcost_init(void)
{
    const char *path = getenv("S32_JIT_COST");
    FILE *f = path && *path ? fopen(path, "w") : NULL;
    if (!f) return;
    void *seen = mmap(NULL, 512u << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (seen == MAP_FAILED) return;
    jcost = seen;
    pthread_t th;
    if (!pthread_create(&th, NULL, jcost_thread, f)) pthread_detach(th);
}

static void jstats_init(void)
{
    const char *path = getenv("S32_JIT_STATS");
    if (!path || !*path) return;
    jstats = calloc(JSTAT_SIZE, sizeof(*jstats));
    if (!jstats) return;
    static char full[1024];
    char cwd[900];
    if (path[0] != '/' && getcwd(cwd, sizeof(cwd))) {
        snprintf(full, sizeof(full), "%s/%s", cwd, path);
        path = full;
    }
    jstats_path = path;
    jstats_on = 1;
    s32_at_exit(jstats_dump);
    pthread_t th;
    if (!pthread_create(&th, NULL, jstats_thread, NULL)) pthread_detach(th);
}

/* Calls the uop's own handler on a copy that is followed by a uop returning to the translation. */
static int jit_insn_sse(uint32_t eip)
{
    if (!gmem_is_mapped(eip, 16)) return 1;
    const uint8_t *p = g2code(eip);
    unsigned k = 0;
    while (k < 14 && (p[k] == 0x66 || p[k] == 0xf2 || p[k] == 0xf3 || p[k] == 0xf0 || p[k] == 0x67 ||
                      p[k] == 0x26 || p[k] == 0x2e || p[k] == 0x36 || p[k] == 0x3e || p[k] == 0x64 || p[k] == 0x65))
        ++k;
    if (p[k] != 0x0f) return 0;
    unsigned b = p[k + 1];
    return b == 0x38 || b == 0x3a || (b >= 0x10 && b <= 0x17) || (b >= 0x28 && b <= 0x2f) ||
           (b >= 0x50 && b <= 0x7f) || b == 0xae || b == 0xc2 || (b >= 0xc4 && b <= 0xc6) || b >= 0xd0;
}

/* ldmxcsr, fxrstor and xrstor */
static int jit_insn_mxwrite(uint32_t eip)
{
    if (!gmem_is_mapped(eip, 16)) return 1;
    const uint8_t *p = g2code(eip);
    unsigned k = 0;
    while (k < 14 && (p[k] == 0x66 || p[k] == 0xf2 || p[k] == 0xf3 || p[k] == 0xf0 || p[k] == 0x67 ||
                      p[k] == 0x26 || p[k] == 0x2e || p[k] == 0x36 || p[k] == 0x3e || p[k] == 0x64 || p[k] == 0x65))
        ++k;
    if (p[k] != 0x0f || p[k + 1] != 0xae) return 0;
    unsigned reg = (p[k + 2] >> 3) & 7;
    return (p[k + 2] >> 6) != 3 && (reg == 1 || reg == 2 || reg == 5);
}

static void j_fallback(struct jctx *j, const struct uop *u, uop_fn *fn, int term)
{
    struct uop *copy = jdata(j, 2 * sizeof(struct uop));
    if (!copy) return;
    j_count(j, fn, jstat_key(u, fn) | (j->in_cold ? JSTAT_COLD : 0), u->eip);
    j->calls = 1;
    copy[0] = *u;
    copy[0].fn = fn;
    memset(&copy[1], 0, sizeof(copy[1]));
    copy[1].fn = op_jit_resume;
    copy[1].eip = u->next;
    if (term == 2) {
        copy[0].br.chain[0] = jit_fake_block(0);
        copy[0].br.chain[1] = jit_fake_block(1);
    }
    const struct jdesc *d = jd_find(fn);
    int xfree = (d && (d->kind == K_XFREE || d->kind == K_X87 || d->kind == K_GENERIC)) || !jit_insn_sse(u->eip);
    if (j->nfb < 16) {
        j->fbeip[j->nfb] = u->eip;
        j->fb[j->nfb++] = fn;
    }
    if (!xfree) jx_flush_all(j);
    fx_sync(j);
    fx_drop(j);
    j_ldlit(j, 1, (uint64_t)(uintptr_t)copy);
    if (xfree) {
        int dirty = 0;
        for (unsigned r = 0; r < 8; ++r) dirty |= j->xs[r] == XS_LO_DIRTY || j->xs[r] == XS_FULL_HI;
        if (dirty) copy[1].imm = jx_held(j) & (0x5555u | (jx_held(j) & 0x5555u) << 1);
        j_glue_keep(j, dirty ? jit_stub_keep : jit_stub_glue, (uint64_t)(uintptr_t)fn);
    }
    else j_glue(j, jit_stub_glue, (uint64_t)(uintptr_t)fn);
    j->fk = FK_UNKNOWN;
    j->fcw_ok = 0;
    if (!j->in_cold) fx_called(j, u->eip);
    if (!xfree) {
        jx_forget(j);
        j->mx_ok = 0;
    }
    if (jit_mxg && !j->in_cold && !j->gmode && jit_insn_mxwrite(u->eip)) j->gmode = 1;
}

/* ---- uop translation ---- */

/* add/or/adc/sbb/and/sub/xor/cmp in every form */
static int j_alu8_direct(struct jctx *j, const struct uop *u, unsigned k, int imm_b)
{
    unsigned D = JG(u->d >> 2), sh = (u->d & 1) ? 8 : 0;
    uint32_t lane = 0xffu << sh, enc = 0;
    if (imm_b) {
        uint32_t v = (u->imm & 0xffu) << sh;
        if (k == 1 || k == 6) {
            if (!bitmask_enc(v, 0, &enc)) return 0;
            jw(j, a_logi(0, k == 1 ? LG_ORR : LG_EOR, D, D, enc));
            return 1;
        }
        if (k == 4) {
            if (!bitmask_enc(v | ~lane, 0, &enc)) return 0;
            jw(j, a_logi(0, LG_AND, D, D, enc));
            return 1;
        }
        if (sh || (u->imm & 0xffu) == 0) return 0;
        jw(j, a_addi(0, k == 0 ? AS_ADD : AS_SUB, 2, D, u->imm & 0xffu, 0));
        jw(j, a_bfm(0, BF_BFM, D, 2, 0, 7));
        return 1;
    }
    unsigned S = JG(u->s >> 2), ssh = (u->s & 1) ? 8 : 0;
    if (ssh != sh || (k != 1 && k != 4 && k != 6)) return 0;
    if (k == 4) {
        bitmask_enc(~lane, 0, &enc);
        jw(j, a_logi(0, LG_ORR, 1, S, enc));
        jw(j, a_logr(0, LG_AND, 0, D, D, 1, 0, 0));
    } else {
        bitmask_enc(lane, 0, &enc);
        jw(j, a_logi(0, LG_AND, 1, S, enc));
        jw(j, a_logr(0, k == 1 ? LG_ORR : LG_EOR, 0, D, D, 1, 0, 0));
    }
    return 1;
}

static void j_alu(struct jctx *j, const struct uop *u, unsigned k, unsigned sz, unsigned form, int fl)
{
    int mem_a = form == FM_MR || form == FM_MI;
    int mem_b = form == FM_RM;
    int imm_b = form == FM_RI || form == FM_MI;
    int carry = k == 2 || k == 3;
    struct jea e = {0};
    if (fl && !j_live_after(j)) fl = 0;
    /* a carry that is still in NZCV stays there: C as it is, or inverted after a subtraction */
    int inv = j->fk == FK_SUB || j->fk == FK_SBB;
    int nc = carry && sz == 4 && j->nzcv && (inv || j->fk == FK_ADD || j->fk == FK_ADC);
    if (carry && (!nc || (fl && !j_lz_skipped(j)))) j_getcf(j, 15);
    if (mem_a || mem_b) e = j_eaf(j, u, sz, 0);
    if (mem_a && k != 7) e = j_ea_near(j, e, sz, jit_order && !e.own);

    if (sz == 1 && !fl && !mem_a && !mem_b && k != 2 && k != 3 && k != 7 && j_alu8_direct(j, u, k, imm_b)) return;
    if (sz == 1) {
        if (mem_a) j_ldf(j, e, 0, 1, 0);
        else j_rbget(j, 0, u->d);
        if (k == 7 && !fl) {
            if (mem_b) j_ldf(j, e, 0, 1, JZR);
            return;
        }
        if (mem_b) j_ldf(j, e, 0, 1, 1);
        else if (imm_b) j_mov32(j, 1, u->imm & 0xffu);
        else j_rbget(j, 1, u->s);
        if ((k == 5 || k == 7) && j_lz_skipped(j)) {
            jw(j, a_bfm(0, BF_UBFM, 3, 0, 8, 7));
            jw(j, a_addr(0, AS_SUBS, k == 5 ? 3 : JZR, 3, 1, SH_LSL, 24));
            j_lazy(j, LF_SUB, 1, 2, 0);
            j->fk = FK_SUB;
            j->fsz = 1;
            j->nzcv = 1;
            if (k == 7) return;
            jw(j, a_bfm(0, BF_UBFM, 2, 3, 24, 31));
            if (mem_a) j_stf(j, e, 0, 2);
            else j_rbset(j, u->d, 2);
            return;
        }
        switch (k) {
        case 0: jw(j, a_addr(0, AS_ADD, 2, 0, 1, 0, 0)); break;
        case 1: jw(j, a_logr(0, LG_ORR, 0, 2, 0, 1, 0, 0)); break;
        case 2: jw(j, a_addr(0, AS_ADD, 2, 0, 1, 0, 0)); jw(j, a_addr(0, AS_ADD, 2, 2, 15, 0, 0)); break;
        case 3: jw(j, a_addr(0, AS_SUB, 2, 0, 1, 0, 0)); jw(j, a_addr(0, AS_SUB, 2, 2, 15, 0, 0)); break;
        case 4: jw(j, a_logr(0, LG_AND, 0, 2, 0, 1, 0, 0)); break;
        case 6: jw(j, a_logr(0, LG_EOR, 0, 2, 0, 1, 0, 0)); break;
        default: jw(j, a_addr(0, AS_SUB, 2, 0, 1, 0, 0)); break;
        }
        if (k == 0 || k == 2 || k == 3 || k == 5 || k == 7) jw(j, a_bfm(0, BF_UBFM, 2, 2, 0, 7));
        if (mem_a && k != 7) j_stf(j, e, 0, 2);
        if (fl) {
            switch (k) {
            case 0: j_lazy(j, LF_ADD, 1, 2, 0); j->fk = FK_ADD; break;
            case 2:
            case 3:
                j_lazy_on(j);
                j_lazy_a(j, 0, 1);
                j_lazy_res(j, k == 2 ? LF_ADC : LF_SBB, 1, 2);
                j->fk = k == 2 ? FK_ADC : FK_SBB;
                break;
            case 5: case 7: j_lazy(j, LF_SUB, 1, 2, 0); j->fk = FK_SUB; break;
            default:
                j_lazy(j, LF_LOGIC, 1, 2, 0);
                j->fk = FK_LOGIC;
                break;
            }
            j->fsz = 1;
            j->nzcv = 0;
        }
        if (k != 7 && !mem_a) j_rbset(j, u->d, 2);
        return;
    }

    unsigned A = mem_a ? 0 : j->from ? j->from : JG(u->d), B = 1;
    struct jvn sum = {0, 0};
    j->from = 0;
    if (form == FM_RI && (k == 0 || k == 5)) sum = j_vn(j, u->d, k == 0 ? u->imm : 0u - u->imm);
    if (mem_a) j_ldf(j, e, 2, 1, 0);
    if (k == 7 && !fl) {
        if (mem_b) j_ldf(j, e, 2, 1, JZR);
        return;
    }
    if (mem_b) j_ldf(j, e, 2, 1, 1);
    else if (!imm_b) B = JG(u->s);
    static const uint8_t lops[8] = {LF_ADD, LF_LOGIC, LF_ADC, LF_SBB, LF_LOGIC, LF_SUB, LF_LOGIC, LF_SUB};
    static const uint8_t fks[8] = {FK_ADD, FK_LOGIC, FK_ADC, FK_SBB, FK_LOGIC, FK_SUB, FK_LOGIC, FK_SUB};
    unsigned R = (mem_a || k == 7) ? 2 : JG(u->d);
    uint32_t imm = u->imm, enc, op = 0;
    if (imm_b) {
        if ((k == 0 && (!fl || imm)) || k == 5 || k == 7) op = a_addsub_imm(fl, R, A, k == 0 ? imm : 0u - imm);
        else if ((k == 1 || k == 4 || k == 6) && bitmask_enc(imm, 0, &enc))
            op = a_logi(0, k == 1 ? LG_ORR : k == 6 ? LG_EOR : fl ? LG_ANDS : LG_AND, R, A, enc);
        if (!op && carry && !imm) B = JZR;
        else if (!op) B = j_imm(j, 1, imm);
    } else if (form == FM_RR && u->s == u->d && (k == 6 || (k == 5 && !fl))) {
        op = a_movw(0, A_MOVZ, R, 0, 0);
    }
    if (fl && !mem_a && j_lazy_on(j) && lops[k] != LF_LOGIC) j_lazy_a(j, A, carry);
    if (op) {
        jw(j, op);
    } else {
        switch (k) {
        case 0: jw(j, a_addr(0, fl ? AS_ADDS : AS_ADD, R, A, B, 0, 0)); break;
        case 1: jw(j, a_logr(0, LG_ORR, 0, R, A, B, 0, 0)); break;
        case 2:
            if (!nc) jw(j, a_addi(0, AS_SUBS, JZR, 15, 1, 0));
            else if (inv) jw(j, A_CFINV);
            jw(j, a_adc(0, fl ? AC_ADCS : AC_ADC, R, A, B));
            break;
        case 3:
            if (!nc) jw(j, a_addr(0, AS_SUBS, JZR, JZR, 15, 0, 0));
            else if (!inv) jw(j, A_CFINV);
            jw(j, a_adc(0, fl ? AC_SBCS : AC_SBC, R, A, B));
            break;
        case 4: jw(j, a_logr(0, fl ? LG_ANDS : LG_AND, 0, R, A, B, 0, 0)); break;
        case 5: jw(j, a_addr(0, fl ? AS_SUBS : AS_SUB, R, A, B, 0, 0)); break;
        case 6: jw(j, a_logr(0, LG_EOR, 0, R, A, B, 0, 0)); break;
        default: jw(j, a_addr(0, AS_SUBS, R, A, B, 0, 0)); break;
        }
    }
    if (carry) j->nzcv = 0;
    if (mem_a && k != 7) j_stf(j, e, 2, 2);
    if (fl) {
        if (mem_a && j_lazy_on(j) && lops[k] != LF_LOGIC) j_lazy_a(j, A, carry);
        j_lazy_res(j, lops[k], 4, R);
        j->fk = fks[k];
        j->fsz = 4;
        j->nzcv = k != 1 && k != 6;
        if (!mem_a && lops[k] == LF_LOGIC) j->fres = j->vn[u->d];
    }
    if (k != 7 && sum.id) j_vn_is(j, u->d, sum);
}

/* test and the cmp/test + jcc pairs: the operands into A and B (imm_b 2: not the immediate) */
static void j_operands(struct jctx *j, const struct uop *u, unsigned sz, int mem_a, int mem_b, int imm_b,
                       unsigned *A, unsigned *B)
{
    struct jea e = {0};
    if (mem_a || mem_b) e = j_eaf(j, u, sz, 0);
    if (sz == 4) {
        if (mem_a) {
            j_ldf(j, e, 2, 1, 0);
            *A = 0;
        } else {
            *A = JG(u->d);
        }
        if (mem_b) {
            j_ldf(j, e, 2, 1, 1);
            *B = 1;
        } else if (imm_b) {
            *B = j_imm(j, 1, u->imm);
        } else {
            *B = JG(u->s);
        }
        return;
    }
    if (mem_a) j_ldf(j, e, 0, 1, 0);
    else j_rbget(j, 0, u->d);
    if (mem_b) j_ldf(j, e, 0, 1, 1);
    else if (imm_b == 1) j_mov32(j, 1, u->imm & 0xffu);
    else if (!imm_b) j_rbget(j, 1, u->s);
    *A = 0;
    *B = 1;
}

/* test of a byte register with itself or an immediate: the byte at the top of w3 for SF, or a direct ands */
static void j_test8(struct jctx *j, const struct uop *u, int imm_b, int zonly)
{
    unsigned R = JG(u->d >> 2), hi = u->d & 1, fix;
    uint32_t imm = imm_b ? (u->imm & 0xffu) : 0xffu, enc = 0;
    if ((!(imm & 0x80) || zonly) && bitmask_enc(imm << (hi ? 8 : 0), 0, &enc)) {
        jw(j, a_logi(0, LG_ANDS, 2, R, enc));
        fix = hi;
    } else {
        if (hi) {
            jw(j, a_bfm(0, BF_UBFM, 3, R, 8, 15));
            jw(j, a_bfm(0, BF_UBFM, 3, 3, 8, 7));
        } else {
            jw(j, a_bfm(0, BF_UBFM, 3, R, 8, 7));
        }
        if (imm == 0xff) {
            jw(j, a_logr(0, LG_ANDS, 0, JZR, 3, 3, 0, 0));
        } else if (bitmask_enc(imm << 24, 0, &enc)) {
            jw(j, a_logi(0, LG_ANDS, JZR, 3, enc));
        } else {
            j_mov32(j, 1, imm << 24);
            jw(j, a_logr(0, LG_ANDS, 0, JZR, 3, 1, 0, 0));
        }
        fix = 2;
    }
    j->nzcv = 1;
    if (j_lazy_on(j)) {
        if (fix == 1) {
            jw(j, a_bfm(0, BF_UBFM, 2, 2, 8, 15));
        } else if (fix == 2) {
            jw(j, a_bfm(0, BF_UBFM, 2, 3, 24, 31));
            if (imm != 0xff) {
                j_mov32(j, 1, imm);
                jw(j, a_logr(0, LG_AND, 0, 2, 2, 1, 0, 0));
            }
        }
        j_lazy_res(j, LF_LOGIC, 1, 2);
    }
    j->fk = FK_LOGIC;
    j->fsz = 1;
}

static void j_test(struct jctx *j, const struct uop *u, unsigned sz, int mem_a, int imm_b, int zonly)
{
    unsigned A, B;
    uint32_t enc = 0;
    if (sz == 1 && !mem_a && (imm_b || u->s == u->d)) {
        j_test8(j, u, imm_b, zonly);
        return;
    }
    if (sz == 4 && imm_b && bitmask_enc(u->imm, 0, &enc)) {
        A = JG(u->d);
        if (mem_a) {
            j_ldf(j, j_eaf(j, u, 4, 0), 2, 1, 0);
            A = 0;
        }
        jw(j, a_logi(0, LG_ANDS, 2, A, enc));
        j->nzcv = 1;
        j_lazy(j, LF_LOGIC, 4, 2, 0);
        j->fk = FK_LOGIC;
        j->fsz = 4;
        return;
    }
    j_operands(j, u, sz, mem_a, 0, imm_b, &A, &B);
    if (sz == 4 || zonly) {
        jw(j, a_logr(0, LG_ANDS, 0, 2, A, B, 0, 0));
        j->nzcv = 1;
    } else {
        jw(j, a_logr(0, LG_AND, 0, 2, A, B, 0, 0));
        jw(j, a_bfm(0, BF_UBFM, 3, 2, 8, 7));
        jw(j, a_logr(0, LG_ANDS, 0, JZR, 3, 3, 0, 0));
        j->nzcv = 1;
    }
    j_lazy(j, LF_LOGIC, sz, 2, 0);
    j->fk = FK_LOGIC;
    j->fsz = sz;
}

/* cmp producing NZCV for size sz and the lazy fields */
static void j_cmp(struct jctx *j, const struct uop *u, unsigned sz, int mem_a, int mem_b, int imm_b, int zconly)
{
    unsigned A, B;
    uint32_t imm = u->imm;
    uint32_t op;
    if (sz == 4 && imm_b && (op = a_addsub_imm(1, 2, mem_a ? 0 : JG(u->d), 0u - imm))) {
        A = JG(u->d);
        if (mem_a) {
            j_ldf(j, j_eaf(j, u, 4, 0), 2, 1, 0);
            A = 0;
        }
        jw(j, op);
        j->nzcv = 1;
        j_lazy(j, LF_SUB, 4, 2, A);
        j->fk = FK_SUB;
        j->fsz = 4;
        return;
    }
    j_operands(j, u, sz, mem_a, mem_b, imm_b && sz == 1 && zconly ? 2 : imm_b, &A, &B);
    if (sz == 4) {
        jw(j, a_addr(0, AS_SUBS, 2, A, B, 0, 0));
    } else if (zconly) {
        jw(j, imm_b ? a_addi(0, AS_SUBS, 2, A, imm & 0xffu, 0) : a_addr(0, AS_SUBS, 2, A, B, 0, 0));
        if (!j_lz_skipped(j)) jw(j, a_bfm(0, BF_UBFM, 2, 2, 0, 7));
    } else {
        jw(j, a_addr(0, AS_SUB, 2, A, B, 0, 0));
        jw(j, a_bfm(0, BF_UBFM, 2, 2, 0, 7));
        jw(j, a_bfm(0, BF_UBFM, 3, A, 8, 7));
        jw(j, a_addr(0, AS_SUBS, JZR, 3, B, SH_LSL, 24));
    }
    j->nzcv = 1;
    j_lazy(j, LF_SUB, sz, 2, A);
    j->fk = FK_SUB;
    j->fsz = sz;
}

/* a cmp whose flags only the jump behind it reads: bytes compared as they are, and with 0 a cbz or cbnz */
static int j_fc_only(struct jctx *j, const struct uop *u, unsigned form, unsigned sz, unsigned cc)
{
    int imm_b = form == FM_RI || form == FM_MI, zero = imm_b && !(sz == 4 ? u->imm : u->imm & 0xffu) && (cc | 1) == 5;
    unsigned A, B;
    if (!j_lz_skipped(j) || !(zero || (sz == 1 && cc >= 2 && cc <= 7))) return 0;
    if (imm_b) {
        A = 0;
        if (form == FM_MI) j_ldf(j, j_eaf(j, u, sz, 0), sz == 4 ? 2 : 0, 1, 0);
        else if (sz == 1) j_rbget(j, 0, u->d);
        else A = JG(u->d);
        j_lazy_on(j);
        if (zero) {
            j_branch2_on(j, a_cbz(cc & 1, 0, A), u->br.target, u->next);
            return 1;
        }
        jw(j, a_addi(0, AS_SUBS, JZR, A, u->imm & 0xffu, 0));
    } else {
        j_operands(j, u, sz, form == FM_MR, form == FM_RM, 0, &A, &B);
        j_lazy_on(j);
        jw(j, a_addr(0, AS_SUBS, JZR, A, B, 0, 0));
    }
    j->nzcv = 1;
    j->fk = FK_SUB;
    j->fsz = sz;
    j_branch2(j, j_cond(j, cc), u->br.target, u->next);
    return 1;
}

static void j_incdec(struct jctx *j, const struct uop *u, int dec, int mem, int fl)
{
    unsigned A;
    struct jea e = {0};
    if (fl && !j_live_after(j)) fl = 0;
    if (fl && !j_lz_skipped(j)) j_getcf(j, 15);
    struct jvn sum = {0, 0};
    if (mem) {
        e = j_eaf(j, u, 4, 0);
        e = j_ea_near(j, e, 4, jit_order && !e.own);
        j_ldf(j, e, 2, 1, 0);
        A = 0;
    } else {
        A = j->from ? j->from : JG(u->d);
        j->from = 0;
        sum = j_vn(j, u->d, dec ? ~0u : 1u);
    }
    if (!fl) {
        unsigned R = mem ? 0 : JG(u->d);
        jw(j, a_addi(0, dec ? AS_SUB : AS_ADD, R, A, 1, 0));
        if (mem) j_stf(j, e, 2, 0);
        else j_vn_is(j, u->d, sum);
        return;
    }
    unsigned R = mem ? 2 : JG(u->d);
    if (mem) {
        jw(j, a_addi(0, dec ? AS_SUBS : AS_ADDS, R, A, 1, 0));
        j_stf(j, e, 2, R);
    }
    j_lazy_on(j);
    j_lazy_a(j, A, 1);
    if (!mem) jw(j, a_addi(0, dec ? AS_SUBS : AS_ADDS, R, A, 1, 0));
    j_lazy_res(j, dec ? LF_DEC : LF_INC, 4, R);
    j->fk = dec ? FK_DEC : FK_INC;
    j->fsz = 4;
    j->nzcv = 1;
    if (!mem) j_vn_is(j, u->d, sum);
}

/* ---- SSE ---- */


static void jx_flush(struct jctx *j, unsigned r)
{
    switch (j->xs[r]) {
    case XS_LO_DIRTY:
        jw(j, a_vldst(3, 0, XV(r), JX, XOFS(r)));
        j->xs[r] = XS_LO;
        break;
    case XS_FULL_HI:
        jw(j, a_vldst(3, 0, XV(r), JX, XOFS(r)));
        j->xs[r] = XS_FULL;
        break;
    case XS_FULL_DIRTY:
        jw(j, a_vldst(4, 0, XV(r), JX, XOFS(r)));
        j->xs[r] = XS_FULL;
        break;
    default:
        break;
    }
}

/* the xmm registers in need to or from the register file, in pairs where full ones are neighbours */
static void jx_file(struct jctx *j, int load, unsigned need, unsigned full)
{
    for (unsigned r = 0; r < 8; ++r) {
        unsigned two = need >> r & 3;
        if (two && (full >> r & 3) == 3 && (two == 3 || !load)) {
            jw(j, a_vldpq(load, XV(r), XV(r + 1), JX, (int)XOFS(r)));
            ++r;
        } else if (two & 1) {
            jw(j, a_vldst(4, load, XV(r), JX, XOFS(r)));
        }
    }
}

/* the registers held in full that are newer than memory, stored */
static void jx_store(struct jctx *j)
{
    jx_file(j, 0, jx_which(j->xs, XS_FULL_DIRTY), jx_whole(j));
}

/* reloads what state xs holds, memory being current */
static void jx_load(struct jctx *j, const uint8_t xs[8])
{
    unsigned full = jx_which(xs, XS_FULL);
    jx_file(j, 1, full, full);
}

static void jx_flush_all(struct jctx *j)
{
    jx_store(j);
    for (unsigned r = 0; r < 8; ++r) {
        if (j->xs[r] == XS_FULL_DIRTY) j->xs[r] = XS_FULL;
        else jx_flush(j, r);
    }
}

static void jx_load_hi(struct jctx *j, unsigned r)
{
    jw(j, a_addi(1, AS_ADD, 17, JX, XOFS(r) + 8, 0));
    jw(j, a_ld1_d1(XV(r), 17));
}

/* around a call on one path: full registers are written back and reloaded, so the state is kept */
static void jx_keep_before(struct jctx *j)
{
    jx_store(j);
    fx_keep_before(j);
}

static void jx_keep_after(struct jctx *j)
{
    uint8_t xs[8];
    memcpy(xs, j->xs, sizeof(xs));
    for (unsigned r = 0; r < 8; ++r)
        if (xs[r] == XS_FULL_HI) xs[r] = XS_LO_DIRTY;
    jx_load(j, xs);
    for (unsigned r = 0; r < 8; ++r)
        if (j->xs[r] == XS_FULL_HI) jx_load_hi(j, r);
    fx_keep_after(j);
}

/* before a call: memory current, and only the low halves survive */
static void jx_call(struct jctx *j)
{
    jx_flush_all(j);
    for (unsigned r = 0; r < 8; ++r)
        if (j->xs[r] == XS_FULL) j->xs[r] = XS_LO;
    fx_sync(j);
    fx_drop(j);
}

static void jx_forget(struct jctx *j)
{
    memset(j->xs, XS_NONE, sizeof(j->xs));
}

/* Between blocks the low half of every xmm r is in d8+r and its high half in the register file. */
static void jx_entry(struct jctx *j)
{
    memset(j->xs, XS_LO_DIRTY, sizeof(j->xs));
}

static void jx_exit(struct jctx *j)
{
    jx_store(j);
    for (unsigned r = 0; r < 8; ++r) {
        if (j->xs[r] == XS_FULL_DIRTY) {
            j->xs[r] = XS_FULL;
        } else if (j->xs[r] == XS_NONE) {
            jw(j, a_vldst(3, 1, XV(r), JX, XOFS(r)));
            j->xs[r] = XS_LO;
        }
    }
    fx_sync(j);
}

static void jx_lo(struct jctx *j, unsigned r)
{
    if (j->xs[r] == XS_NONE) {
        jw(j, a_vldst(3, 1, XV(r), JX, XOFS(r)));
        j->xs[r] = XS_LO;
    }
}

static void jx_full(struct jctx *j, unsigned r)
{
    if (j->xs[r] < XS_FULL && !j->calls && !j->in_cold) j->need |= (uint8_t)(1u << r) & (uint8_t)~j->hi_set;
    switch (j->xs[r]) {
    case XS_NONE:
        jw(j, a_vldst(4, 1, XV(r), JX, XOFS(r)));
        j->xs[r] = XS_FULL;
        break;
    case XS_LO:
    case XS_LO_DIRTY:
        jx_load_hi(j, r);
        j->xs[r] = j->xs[r] == XS_LO ? XS_FULL : XS_FULL_HI;
        break;
    default:
        break;
    }
}

/* the v register to read all of xmm r from, or its low half */
static unsigned jx_reg(struct jctx *j, unsigned r)
{
    jx_full(j, r);
    return XV(r);
}

static unsigned jx_reg_lo(struct jctx *j, unsigned r)
{
    jx_lo(j, r);
    return XV(r);
}

static int jx_has_full(struct jctx *j, unsigned r) { return j->xs[r] >= XS_FULL; }

/* the low half of xmm r was written */
static void jx_put_lo(struct jctx *j, unsigned r)
{
    if (j->xs[r] != XS_FULL_DIRTY) j->xs[r] = jx_has_full(j, r) ? XS_FULL_HI : XS_LO_DIRTY;
}

/* lane 0 (64 bits) of xmm r becomes v2's */
static void jx_put_d(struct jctx *j, unsigned r, unsigned v)
{
    jw(j, jx_has_full(j, r) ? a_ins_d0(XV(r), v) : a_vmov(XV(r), v));
    jx_put_lo(j, r);
}

/* the low 32 bits of xmm r become v's */
static void jx_put_s(struct jctx *j, unsigned r, unsigned v)
{
    jx_lo(j, r);
    jw(j, a_ins_s0(XV(r), v));
    jx_put_lo(j, r);
}

/* xmm r is v8+r in full, written */
static void jx_put_full(struct jctx *j, unsigned r)
{
    j->xs[r] = XS_FULL_DIRTY;
}

/* xz: the bits of xmm r above 32 (1) or above 64 (2) are known zero. A scalar result may then be written by an
   arm64 scalar operation straight into v8+r, which zeroes the bits above it; so may a double while only the low
   half is held. */
static int jx_direct(struct jctx *j, unsigned r, int dbl)
{
    if (dbl) return (j->xz[r] & 2) || !jx_has_full(j, r);
    return j->xz[r] & 1;
}

/* xmm d's high half becomes s's through memory, outside loops when s's is not in v8+s */
static int jx_copy_hi(struct jctx *j, unsigned d, unsigned s)
{
    j->xwide[d] = j->xwide[s] = 1;
    if (j->loop || jx_has_full(j, s)) return 0;
    jx_lo(j, s);
    jw(j, a_ldst(3, 1, 17, JX, XOFS(s) + 8));
    jw(j, a_ldst(3, 0, 17, JX, XOFS(d) + 8));
    if (jx_has_full(j, d)) j->xs[d] = XS_LO_DIRTY;
    j->hi_set |= (uint8_t)(1u << d);
    return 1;
}

/* on a block's branch to itself: bring the cache to the state the loop body starts from */
static void jx_reconcile(struct jctx *j)
{
    for (unsigned r = 0; r < 8; ++r) {
        uint8_t want = j->xs_loop[r], have = j->xs[r];
        if (want == XS_NONE) {
            jx_flush(j, r);
        } else if (want == XS_LO_DIRTY) {
            if (have == XS_NONE) jw(j, a_vldst(3, 1, XV(r), JX, XOFS(r)));
            else if (have == XS_FULL_DIRTY) jw(j, a_vldst(4, 0, XV(r), JX, XOFS(r)));
        } else if (have == XS_NONE) {
            jw(j, a_vldst(4, 1, XV(r), JX, XOFS(r)));
        } else if (have == XS_LO || have == XS_LO_DIRTY) {
            jx_load_hi(j, r);
        }
        j->xs[r] = want;
    }
}

static unsigned j_cold(struct jctx *j, const struct uop *u, uop_fn *fn, int term)
{
    j_lz_obs(j);
    if (j->ncold >= JIT_MAX_EXITS) {
        j->fail = 1;
        return 0;
    }
    struct jcold *k = &j->cold[j->ncold];
    k->nsite = 0;
    k->u = u;
    k->fn = fn;
    k->resume = NULL;
    k->term = term;
    k->fix = 0;
    k->mx = 0;
    k->fps_after = JFP_UNK;
    memcpy(k->xs_at, j->xs, sizeof(k->xs_at));
    k->fx_at = j->fx;
    memset(k->bc_after, 0, sizeof(k->bc_after));
    return j->ncold++;
}

static void j_cold_resume(struct jctx *j, unsigned idx)
{
    j->cold[idx].resume = j->p;
    j->cold[idx].fps_after = (uint8_t)j->fps;
    memcpy(j->cold[idx].xs_after, j->xs, sizeof(j->xs));
    for (unsigned k = 0; k < JBC_COUNT; ++k) j->cold[idx].bc_after[k] = j_bc_recipe(j, k);
    j->cold[idx].fx_after = j->fx;
}

static void j_cold_br(struct jctx *j, unsigned idx, unsigned cond)
{
    struct jcold *k = &j->cold[idx];
    if (j->fail || k->nsite >= 4) {
        j->fail = 1;
        return;
    }
    k->site[k->nsite++] = j->p;
    jw(j, a_bcond(0, cond));
}

/* The SSE fast paths need MXCSR in its default mode. It is tested once per block, and again after
   any handler call that might have changed it; otherwise the rest of the block runs on the interpreter.
   G-mode translations set FPCR from MXCSR instead and run in any mode. */
static void j_mxcheck(struct jctx *j)
{
    if (j->gmode) {
        ++j->mx_ops;
        j_fpg(j);
        return;
    }
    if (j->t->jit_rz) j_fpz_x87(j, 16);
    if (j->mx_ok) return;
    j->mx_used = 1;
    unsigned k = j_cold(j, &j->b->uops[j->uop_index], NULL, 3);
    if (!j->fail) j->cold[k].mx = JCOLD_MX;
    jw(j, a_ldst(2, 1, 0, JX, COFS(mxcsr)));
    j_mov32(j, 1, 0xe040u);
    jw(j, a_logr(0, LG_ANDS, 0, JZR, 0, 1, 0, 0));
    j_cold_br(j, k, CNE);
    j->nzcv = 0;
    j->mx_ok = 1;
}

/* for comparisons and truncations, which g-mode makes no shorter */
static void j_mxcheck_same(struct jctx *j)
{
    int ops = j->mx_ops;
    j_mxcheck(j);
    j->mx_ops = ops;
}

static void j_comis_flags(struct jctx *j)
{
    jw(j, a_csel(0, 1, 1, JZR, JZR, CGE));
    jw(j, a_csel(0, 1, 2, JZR, JZR, CVC));
    jw(j, a_logr(0, LG_ORR, 0, 1, 1, 2, SH_LSL, 2));
    jw(j, a_csel(0, 1, 2, JZR, JZR, CNE));
    jw(j, a_csel(0, 1, 2, 2, JZR, CVC));
    jw(j, a_logr(0, LG_ORR, 0, 1, 1, 2, SH_LSL, 6));
    jw(j, a_ldst(2, 1, 3, JX, COFS(eflags)));
    j_mov32(j, 4, F_ARITH);
    jw(j, a_logr(0, LG_AND, 1, 3, 3, 4, 0, 0));
    jw(j, a_logr(0, LG_ORR, 0, 3, 3, 1, 0, 0));
    jw(j, a_ldst(2, 0, 3, JX, COFS(eflags)));
    jw(j, a_ldst(2, 0, JZR, JX, COFS(lf_word)));
}

/* NZCV as fcmp would leave it, from the ZF/PF/CF fcomi stored in eflags */
static void j_nzcv_from_fcomi(struct jctx *j)
{
    jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
    jw(j, a_bfm(0, BF_UBFM, 1, 0, 0, 0));
    jw(j, a_bfm(0, BF_UBFM, 2, 0, 6, 6));
    jw(j, a_bfm(0, BF_UBFM, 3, 0, 2, 2));
    jw(j, a_logr(0, LG_AND, 1, 1, 1, 2, 0, 0));
    jw(j, a_logr(0, LG_AND, 1, 2, 2, 3, 0, 0));
    jw(j, a_movw(0, A_MOVZ, 4, 1, 0));
    jw(j, a_logr(0, LG_EOR, 0, 4, 4, 1, 0, 0));
    jw(j, a_logr(0, LG_ORR, 0, 3, JZR, 3, SH_LSL, 28));
    jw(j, a_logr(0, LG_ORR, 0, 3, 3, 4, SH_LSL, 29));
    jw(j, a_logr(0, LG_ORR, 0, 3, 3, 2, SH_LSL, 30));
    jw(j, a_logr(0, LG_ORR, 0, 3, 3, 1, SH_LSL, 31));
    jw(j, 0xD51B4200u | 3u);
}

/* the scalar source of an rr/rm uop: a v register holding lane 0 */
static unsigned j_xsrc(struct jctx *j, const struct uop *u, int rm, int dbl)
{
    if (rm) {
        j_vldf(j, j_eaf(j, u, dbl ? 8 : 4, 0), dbl ? 3 : 2, 1, 1);
        return 1;
    }
    return jx_reg_lo(j, u->s);
}

static int j_sse(struct jctx *j, const struct uop *u, uop_fn *fn, const struct jdesc *d)
{
    unsigned k = 0;
    struct jea e;
    switch (d->kind) {
    case K_XMOVRR:
        if (u->d == u->s) return 1;
        j->xz[u->d] = j->xz[u->s];
        if (!j->loop && !jx_has_full(j, u->s)) {
            jx_lo(j, u->s);
            jw(j, a_vmov(XV(u->d), XV(u->s)));
            jx_copy_hi(j, u->d, u->s);
            j->xs[u->d] = XS_LO_DIRTY;
            return 1;
        }
        jx_full(j, u->s);
        jw(j, a_vmov(XV(u->d), XV(u->s)));
        jx_put_full(j, u->d);
        return 1;
    case K_XLD:
        j->xz[u->d] = 0;
        e = j_eaf(j, u, 16, d->a ? 16 : 0);
        if (d->a) j_alignf(j, u, e);
        j_vldf(j, e, 4, 1, XV(u->d));
        jx_put_full(j, u->d);
        return 1;
    case K_XST:
        e = j_eaf(j, u, 16, d->a ? 16 : 0);
        if (d->a) j_alignf(j, u, e);
        j_vldf(j, e, 4, 0, jx_reg(j, u->s));
        return 1;
    case K_MOVSD_RR:
        if (u->d != u->s) jx_put_d(j, u->d, jx_reg_lo(j, u->s));
        j->xz[u->d] &= 2;
        return 1;
    case K_MOVSD_RM:
        j_vldf(j, j_eaf(j, u, 8, 0), 3, 1, XV(u->d));
        jx_put_full(j, u->d);
        j->xz[u->d] = 2;
        return 1;
    case K_MOVSD_MR:
        e = j_eaf(j, u, 8, 0);
        j_vldf(j, e, 3, 0, jx_reg_lo(j, u->s));
        return 1;
    case K_MOVSS_RR: {
        if (u->d == u->s) return 1;
        unsigned src = jx_reg_lo(j, u->s);
        if (jx_direct(j, u->d, 0)) {
            jw(j, a_fmov_ss(XV(u->d), src));
            jx_put_lo(j, u->d);
        } else {
            jx_put_s(j, u->d, src);
        }
        return 1;
    }
    case K_MOVSS_RM:
        j_vldf(j, j_eaf(j, u, 4, 0), 2, 1, XV(u->d));
        jx_put_full(j, u->d);
        j->xz[u->d] = 3;
        return 1;
    case K_MOVSS_MR:
        e = j_eaf(j, u, 4, 0);
        j_vldf(j, e, 2, 0, jx_reg_lo(j, u->s));
        return 1;
    case K_MOVQ_XR:
        jw(j, a_fmov_dd(XV(u->d), jx_reg_lo(j, u->s)));
        jx_put_full(j, u->d);
        j->xz[u->d] = 2;
        return 1;
    case K_MOVD_XR:
        jw(j, a_fmov_sw(XV(u->d), JG(u->s)));
        jx_put_full(j, u->d);
        j->xz[u->d] = 3;
        return 1;
    case K_MOVD_RX:
        jw(j, a_fmov_ws(JG(u->d), jx_reg_lo(j, u->s)));
        return 1;
    case K_SARITH: {
        static const unsigned fop[4] = {2, 3, 0, 1};
        int dbl = d->b, rm = d->c & 1, fused = (d->c & 2) != 0;
        unsigned a = fused ? u->t : u->d;
        if (a == u->d) fused = 0;
        j_mxcheck(j);
        k = j_cold(j, u, fn, 0);
        int wide = fused && (j->loop || jx_has_full(j, a));
        if (wide) jx_full(j, a);
        else jx_lo(j, a);
        unsigned src = j_xsrc(j, u, rm, dbl);
        int direct = j_ah(j) && (fused ? (dbl && !wide) || (j->xz[a] & (dbl ? 2 : 1)) : jx_direct(j, u->d, dbl));
        jw(j, a_farith(dbl, fop[d->a], direct ? XV(u->d) : 2, XV(a), src));
        if (!j_ah(j)) {
            jw(j, a_fcmp(dbl, 2, 2));
            j_cold_br(j, k, CVS);
        }
        if (fused) j->xz[u->d] = j->xz[a];
        if (fused && direct) {
            if (wide) j->xwide[a] = j->xwide[u->d] = 1;
            else jx_copy_hi(j, u->d, a);
            j->xs[u->d] = wide ? XS_FULL_DIRTY : XS_LO_DIRTY;
        } else if (fused && !wide) {
            jx_copy_hi(j, u->d, a);
            if (!dbl) jw(j, a_vmov(XV(u->d), XV(a)));
            j->xs[u->d] = XS_LO_DIRTY;
        } else if (fused) {
            j->xwide[a] = j->xwide[u->d] = 1;
            jw(j, a_vmov(XV(u->d), XV(a)));
            jx_put_full(j, u->d);
        }
        if (!direct && dbl) jx_put_d(j, u->d, 2);
        else if (!direct) jx_put_s(j, u->d, 2);
        else if (!fused) jx_put_lo(j, u->d);
        if (dbl) j->xz[u->d] &= 2;
        j->nzcv = 0;
        j_cold_resume(j, k);
        return 1;
    }
    case K_COMIS:
    case K_FCOMIS: {
        int dbl, rm;
        if (d->kind == K_COMIS) {
            dbl = d->b;
            rm = d->c;
        } else {
            dbl = d->a < 2;
            rm = d->a & 1;
        }
        j_mxcheck_same(j);
        k = j_cold(j, u, fn, d->kind == K_FCOMIS ? 2 : 0);
        unsigned a = jx_reg_lo(j, u->d);
        unsigned src = j_xsrc(j, u, rm, dbl);
        jw(j, a_fcmp(dbl, a, src));
        if (j_live_after(j)) {
            j_comis_flags(j);
        } else if (d->kind == K_FCOMIS && cmap_fcmp[d->b] == JC_NONE) {
            jw(j, a_csel(0, 1, 2, JZR, JZR, CNE));
            jw(j, a_csel(0, 1, 2, 2, JZR, CVC));
        }
        if (d->kind == K_COMIS) {
            j_cold_resume(j, k);
            j->nzcv = 0;
            j->fk = FK_EFL;
            return 1;
        }
        j->fk = FK_FCMP;
        j->nzcv = 1;
        unsigned cc = d->b;
        int cond = cmap_fcmp[cc];
        if (cond == JC_NONE) {
            uint32_t enc = 0;
            bitmask_enc(1, 0, &enc);
            if (cc & 1) jw(j, a_logi(0, LG_EOR, 0, 2, enc));
            else jw(j, a_mov(0, 0, 2));
            cond = JC_REG;
        }
        j_branch2(j, cond, u->br.target, u->next);
        return 1;
    }
    case K_CVTSI2: {
        int dbl = d->b, rm = d->c;
        unsigned src = JG(u->s);
        if (!dbl) j_mxcheck(j);
        if (rm) {
            j_ldf(j, j_eaf(j, u, 4, 0), 2, 1, 1);
            src = 1;
        }
        if (jx_direct(j, u->d, dbl)) {
            jw(j, a_scvtf(dbl, XV(u->d), src));
            jx_put_lo(j, u->d);
        } else {
            jw(j, a_scvtf(dbl, 2, src));
            if (dbl) jx_put_d(j, u->d, 2);
            else jx_put_s(j, u->d, 2);
        }
        if (dbl) j->xz[u->d] &= 2;
        return 1;
    }
    case K_CVTT2SI: {
        int dbl = d->b, rm = d->c;
        j_mxcheck_same(j);
        unsigned src = j_xsrc(j, u, rm, dbl);
        jw(j, a_fcvtzs64(dbl, 0, src));
        jw(j, a_cmp_sxtw(0, 0));
        j_mov32(j, 2, 0x80000000u);
        jw(j, a_csel(0, 0, 0, 0, 2, CEQ));
        jw(j, a_fcmp(dbl, src, src));
        jw(j, a_csel(0, 0, JG(u->d), 0, 2, CVC));
        j->nzcv = 0;
        return 1;
    }
    case K_CVTSD2SS:
    case K_CVTSS2SD: {
        int to_dbl = d->kind == K_CVTSS2SD, rm = d->c;
        j_mxcheck(j);
        k = j_cold(j, u, fn, 0);
        unsigned src = j_xsrc(j, u, rm, !to_dbl);
        if (!j_ah(j)) {
            jw(j, a_fcmp(!to_dbl, src, src));
            j_cold_br(j, k, CVS);
        }
        if (j_ah(j) && jx_direct(j, u->d, to_dbl)) {
            jw(j, a_fcvt(to_dbl, XV(u->d), src));
            jx_put_lo(j, u->d);
        } else {
            jw(j, a_fcvt(to_dbl, 2, src));
            if (to_dbl) jx_put_d(j, u->d, 2);
            else jx_put_s(j, u->d, 2);
        }
        if (to_dbl) j->xz[u->d] &= 2;
        j->nzcv = 0;
        j_cold_resume(j, k);
        return 1;
    }
    case K_XLOGIC: {
        int rm = d->c;
        if (!rm && d->a == 3 && u->d == u->s) {
            jw(j, a_movi0(XV(u->d)));
            jx_put_full(j, u->d);
            j->xz[u->d] = 3;
            return 1;
        }
        j->xz[u->d] = 0;
        unsigned src;
        if (rm) {
            e = j_eaf(j, u, 16, 16);
            j_alignf(j, u, e);
            j_vldf(j, e, 4, 1, 1);
            src = 1;
        } else {
            src = jx_reg(j, u->s);
        }
        unsigned a = jx_reg(j, u->d);
        if (d->a == 1) jw(j, a_vlogic(1, XV(u->d), src, a));
        else jw(j, a_vlogic(d->a, XV(u->d), a, src));
        jx_put_full(j, u->d);
        return 1;
    }
    default:
        return 0;
    }
}

/* the flags of w2, a result of sz bytes, with CF, OF and AF as they are in w3 */
static void j_szp_sz(struct jctx *j, unsigned sz)
{
    j_lazy_on(j);
    j_lazy_a(j, 3, 0);
    j_lazy_res(j, LF_SZP, sz, 2);
    j->fk = FK_SZP;
    j->fsz = sz;
    j->nzcv = 0;
}

static void j_szp(struct jctx *j)
{
    j_szp_sz(j, 4);
}

/* shl/shr/sar of a 32-bit value with the flags: register A, or (ea set) the value in w0 stored back to memory */
static void j_shift_val(struct jctx *j, unsigned A, unsigned kind, int by_cl, unsigned n, int mem, unsigned ea);
static unsigned j_ea_insn(struct jctx *j, const struct insn *in);

static void j_shift(struct jctx *j, const struct uop *u, unsigned kind, int by_cl)
{
    j_shift_val(j, JG(u->d), kind, by_cl, u->imm & 31, 0, 0);
}

static void j_shift_val(struct jctx *j, unsigned A, unsigned kind, int by_cl, unsigned n, int mem, unsigned ea)
{
    uint32_t *skip = NULL;
    uint32_t enc = 0;
    if (by_cl) {
        bitmask_enc(31, 0, &enc);
        jw(j, a_logi(0, LG_AND, 5, JG(R_ECX), enc));
        skip = j->p;
        jw(j, a_cbz(0, 0, 5));
        if (kind == 0) {
            jw(j, a_shv(0, 0, 2, A, 5));
            jw(j, a_movw(0, A_MOVZ, 6, 32, 0));
            jw(j, a_addr(0, AS_SUB, 6, 6, 5, 0, 0));
        } else {
            jw(j, a_shv(0, kind == 1 ? 1 : 2, 2, A, 5));
            jw(j, a_addi(0, AS_SUB, 6, 5, 1, 0));
        }
        jw(j, a_shv(0, 1, 3, A, 6));
        bitmask_enc(1, 0, &enc);
        jw(j, a_logi(0, LG_AND, 3, 3, enc));
    } else {
        if (kind == 0) {
            jw(j, a_bfm(0, BF_UBFM, 2, A, (32 - n) & 31, 31 - n));
            jw(j, a_bfm(0, BF_UBFM, 3, A, 32 - n, 32 - n));
        } else {
            if (kind == 1) jw(j, a_bfm(0, BF_UBFM, 2, A, n, 31));
            else jw(j, a_bfm(0, BF_SBFM, 2, A, n, 31));
            jw(j, a_bfm(0, BF_UBFM, 3, A, n - 1, n - 1));
        }
    }
    if (kind == 0) jw(j, a_logr(0, LG_EOR, 0, 4, 3, 2, SH_LSR, 31));
    else if (kind == 1) jw(j, a_bfm(0, BF_UBFM, 4, A, 31, 31));
    if (kind != 2) jw(j, a_logr(0, LG_ORR, 0, 3, 3, 4, SH_LSL, 11));
    if (by_cl) j->lz_skip[j->uop_index] = 0;
    if (mem) j_st(j, 2, 2, ea);
    j_szp(j);
    if (!mem) jw(j, a_mov(0, A, 2));
    if (skip) {
        *skip = a_cbz(0, jdist(skip, j->p), 5);
        j->fk = FK_UNKNOWN;
    }
}

static uint32_t jit_flags_helper(struct icpu *c)
{
    return interp_flags(c);
}

/* 32-bit shifts of memory and rotates by an immediate, which exec() runs */
static int j_generic_shift(struct jctx *j, const struct uop *u)
{
    const struct insn *in = &u->in;
    unsigned op = in->op;
    int mem = in->mod != 3;
    if ((op != 0xc1 && op != 0xd1 && op != 0xd3) || (in->pfx & (PFX_66 | PFX_LOCK))) return 0;
    if (mem && (in->seg == S_FS || in->seg == S_GS)) return 0;
    unsigned r = in->reg;
    if (r >= 4 && mem) {
        unsigned kind = r == 5 ? 1 : r == 7 ? 2 : 0;
        unsigned n = (op == 0xc1 ? in->imm : 1) & 31;
        if (op != 0xd3 && !n) {
            unsigned ea = j_ea_insn(j, in);
            j_ld(j, 2, 1, JZR, ea);
            return 1;
        }
        unsigned ea = j_ea_insn(j, in);
        j_ld(j, 2, 1, 0, ea);
        j_shift_val(j, 0, kind, op == 0xd3, n, 1, ea);
        return 1;
    }
    if (r > 1 || op == 0xd3) return 0;
    unsigned n = (op == 0xc1 ? in->imm : 1) & 31, ea = 0;
    if (!n) {
        if (mem) j_ld(j, 2, 1, JZR, j_ea_insn(j, in));
        return 1;
    }
    uint16_t after = j_live_after(j);
    if (!after) {
        unsigned A = JG(in->rm);
        if (mem) {
            ea = j_ea_insn(j, in);
            j_ld(j, 2, 1, 0, ea);
            A = 0;
        }
        unsigned rot = r == 0 ? (32 - n) & 31 : n;
        jw(j, 0x13800000u | A << 16 | rot << 10 | A << 5 | 2u);
        if (mem) j_st(j, 2, 2, ea);
        else jw(j, a_mov(0, A, 2));
        return 1;
    }
    int own = !(after & ~(F_CF | F_OF));
    if (own) {
        jw(j, a_ldst(2, 1, 7, JX, COFS(eflags)));
    } else {
        j_count_helper(j, 3);
        j_glue_keep(j, jit_stub_pure, (uint64_t)(uintptr_t)jit_flags_helper);
        jw(j, a_mov(0, 7, 0));
    }
    unsigned A = JG(in->rm);
    if (mem) {
        ea = j_ea_insn(j, in);
        j_ld(j, 2, 1, 0, ea);
        A = 0;
    }
    unsigned rot = r == 0 ? (32 - n) & 31 : n;
    jw(j, 0x13800000u | A << 16 | rot << 10 | A << 5 | 2u);
    if (r == 0) {
        jw(j, a_bfm(0, BF_UBFM, 3, 2, 0, 0));
        jw(j, a_logr(0, LG_EOR, 0, 4, 3, 2, SH_LSR, 31));
    } else {
        jw(j, a_bfm(0, BF_UBFM, 3, 2, 31, 31));
        jw(j, a_logr(0, LG_EOR, 0, 4, 3, 2, SH_LSR, 30));
        jw(j, a_bfm(0, BF_UBFM, 4, 4, 0, 0));
    }
    if (mem) j_st(j, 2, 2, ea);
    j_mov32(j, 6, F_CF | F_OF);
    jw(j, a_logr(0, LG_AND, 1, 7, 7, 6, 0, 0));
    jw(j, a_logr(0, LG_ORR, 0, 7, 7, 3, 0, 0));
    jw(j, a_logr(0, LG_ORR, 0, 7, 7, 4, SH_LSL, 11));
    jw(j, a_ldst(2, 0, 7, JX, COFS(eflags)));
    if (own) jw(j, a_ldst(2, 0, JZR, JX, COFS(lf_word)));
    if (!mem) jw(j, a_mov(0, A, 2));
    j->fk = FK_EFL;
    j->nzcv = 0;
    return 1;
}

/* x86 sets CF and OF when the product does not fit in its low half */
static void j_over_flags(struct jctx *j)
{
    jw(j, a_csel(0, 1, 3, JZR, JZR, CEQ));
    jw(j, a_logr(0, LG_ORR, 0, 3, 3, 3, SH_LSL, 11));
}

static void j_imul(struct jctx *j, const struct uop *u, unsigned form)
{
    unsigned A, B;
    if (form >= 2) {
        struct jea e = j_eaf(j, u, 4, 0);
        j_ldf(j, e, 2, 1, 0);
    }
    switch (form) {
    case 0: A = JG(u->d); B = JG(u->s); break;
    case 1: A = JG(u->s); B = j_imm(j, 1, u->imm); break;
    case 2: A = JG(u->d); B = 0; break;
    default: A = 0; B = j_imm(j, 1, u->imm); break;
    }
    jw(j, a_mull(1, 2, A, B));
    jw(j, a_cmp_sxtw(2, 2));
    j_over_flags(j);
    j_szp(j);
    jw(j, a_mov(0, JG(u->d), 2));
}

static void j_mul1(struct jctx *j, const struct uop *u, int is_signed, int mem)
{
    unsigned S = JG(u->s);
    if (mem) {
        struct jea e = j_eaf(j, u, 4, 0);
        j_ldf(j, e, 2, 1, 0);
        S = 0;
    }
    jw(j, a_mull(is_signed, 1, JG(R_EAX), S));
    if (is_signed) jw(j, a_cmp_sxtw(1, 1));
    else jw(j, a_addr(1, AS_SUBS, JZR, JZR, 1, SH_LSR, 32));
    j_over_flags(j);
    jw(j, a_mov(0, 2, 1));
    jw(j, a_mov(0, JG(R_EAX), 1));
    jw(j, a_bfm(1, BF_UBFM, JG(R_EDX), 1, 32, 63));
    j_szp(j);
}

/* div/idiv edx:eax; divide errors run the uop's handler, which raises #DE */
static void j_div(struct jctx *j, const struct uop *u, uop_fn *fn, int is_signed, int mem)
{
    unsigned k = j_cold(j, u, fn, 0);
    if (mem) {
        struct jea e = j_eaf(j, u, 4, 0);
        j_ldf(j, e, 2, 1, 1);
    } else {
        jw(j, a_mov(0, 1, JG(u->s)));
    }
    jw(j, a_addi(0, AS_SUBS, JZR, 1, 0, 0));
    j_cold_br(j, k, CEQ);
    jw(j, a_mov(0, 3, JG(R_EAX)));
    jw(j, a_logr(1, LG_ORR, 0, 2, 3, JG(R_EDX), SH_LSL, 32));
    if (!is_signed) {
        jw(j, a_addr(0, AS_SUBS, JZR, JG(R_EDX), 1, 0, 0));
        j_cold_br(j, k, CHS);
        jw(j, a_div(1, 0, 4, 2, 1));
        jw(j, a_madd(1, 1, 5, 4, 1, 2));
    } else {
        jw(j, a_bfm(1, BF_SBFM, 6, 1, 0, 31));
        jw(j, a_div(1, 1, 4, 2, 6));
        jw(j, a_cmp_sxtw(4, 4));
        j_cold_br(j, k, CNE);
        jw(j, a_madd(1, 1, 5, 4, 6, 2));
    }
    jw(j, a_mov(0, JG(R_EAX), 4));
    jw(j, a_mov(0, JG(R_EDX), 5));
    j->nzcv = 0;
    j_cold_resume(j, k);
}

/* ---- x87: loads, stores and stack moves; arithmetic stays in x87.c ---- */

#define FOFS(field) (COFS(fpu) + (unsigned)offsetof(struct x87_state, field))

static unsigned j_ea_insn(struct jctx *j, const struct insn *in)
{
    struct uop tmp;
    tmp.bx = in->base == 0xff ? 8 : in->base;
    tmp.ix = in->index == 0xff ? 8 : in->index;
    tmp.sc = in->scale;
    tmp.disp = in->disp;
    return j_ea(j, &tmp);
}

/* w1 = top, w2 = empty bits */
static void j_fpu_load(struct jctx *j)
{
    jw(j, a_ldst(0, 1, 1, JX, FOFS(top)));
    jw(j, a_ldst(0, 1, 2, JX, FOFS(empty)));
}

static void j_fpu_clear_c1(struct jctx *j)
{
    jw(j, a_ldst(1, 1, 4, JX, FOFS(sw)));
    jw(j, a_bfm(0, BF_BFM, 4, JZR, 23, 0));
    jw(j, a_ldst(1, 0, 4, JX, FOFS(sw)));
}

/* the physical register of st(i) into w3, its value into x0; slow path if it is empty */
static void j_fpu_get(struct jctx *j, unsigned idx, unsigned i)
{
    uint32_t enc = 0;
    bitmask_enc(7, 0, &enc);
    jw(j, a_addi(0, AS_ADD, 3, 1, i, 0));
    jw(j, a_logi(0, LG_AND, 3, 3, enc));
    jw(j, a_shv(0, 1, 4, 2, 3));
    bitmask_enc(1, 0, &enc);
    jw(j, a_logi(0, LG_ANDS, JZR, 4, enc));
    j_cold_br(j, idx, CNE);
    jw(j, a_addi(1, AS_ADD, 5, JX, FOFS(st), 0));
    jw(j, a_ldstr_s(3, 1, 0, 5, 3));
}

/* push x0: slow path if the new top is not empty */
static void j_fpu_push(struct jctx *j, unsigned idx)
{
    uint32_t enc = 0;
    jw(j, a_addi(0, AS_SUB, 3, 1, 1, 0));
    bitmask_enc(7, 0, &enc);
    jw(j, a_logi(0, LG_AND, 3, 3, enc));
    jw(j, a_shv(0, 1, 4, 2, 3));
    bitmask_enc(1, 0, &enc);
    jw(j, a_logi(0, LG_ANDS, JZR, 4, enc));
    j_cold_br(j, idx, CEQ);
    jw(j, a_addi(1, AS_ADD, 5, JX, FOFS(st), 0));
    jw(j, a_ldstr_s(3, 0, 0, 5, 3));
    jw(j, a_movw(0, A_MOVZ, 4, 1, 0));
    jw(j, a_shv(0, 0, 4, 4, 3));
    jw(j, a_logr(0, LG_AND, 1, 2, 2, 4, 0, 0));
    jw(j, a_ldst(0, 0, 2, JX, FOFS(empty)));
    jw(j, a_ldst(0, 0, 3, JX, FOFS(top)));
}

static void j_fpu_pop(struct jctx *j)
{
    uint32_t enc = 0;
    jw(j, a_movw(0, A_MOVZ, 4, 1, 0));
    jw(j, a_shv(0, 0, 4, 4, 1));
    jw(j, a_logr(0, LG_ORR, 0, 2, 2, 4, 0, 0));
    jw(j, a_ldst(0, 0, 2, JX, FOFS(empty)));
    jw(j, a_addi(0, AS_ADD, 1, 1, 1, 0));
    bitmask_enc(7, 0, &enc);
    jw(j, a_logi(0, LG_AND, 1, 1, enc));
    jw(j, a_ldst(0, 0, 1, JX, FOFS(top)));
}

/* NaN in x0 (as a double) goes to the slow path */
static void j_nan_check_x0(struct jctx *j, unsigned idx)
{
    jw(j, a_fmov_dx(6, 0));
    jw(j, a_fcmp(1, 6, 6));
    j_cold_br(j, idx, CVS);
}

#include "jit_x87.h"
#include "jit_fx.h"

/* x87_ip and x87_data, when this is the last x87 instruction of the block or the next one stores them */
static void j_x87_note(struct jctx *j, const struct uop *u)
{
    const struct insn *in = &u->in;
    int ip = !x87_controls(in), data = ip && in->mod != 3, shown = 0;
    if (in->op == 0xdb && in->mod == 3 && in->reg == 4 && in->rm == 3) { /* fninit */
        jw(j, a_ldst(2, 0, JZR, JX, COFS(x87_ip)));
        jw(j, a_ldst(2, 0, JZR, JX, COFS(x87_data)));
    }
    if (in->seg == S_FS || in->seg == S_GS) return;
    for (unsigned k = j->uop_index + 1; k < j->b->nuop && (ip || data) && !shown; ++k) {
        const struct uop *v = &j->b->uops[k];
        if (v->fn != op_x87 && v->fn != op_sse) continue;
        if (x87_shows_pointers(&v->in)) shown = 1;
        else if (v->fn == op_x87 && !x87_controls(&v->in)) {
            ip = 0;
            if (v->in.mod != 3) data = 0;
        }
    }
    if (!shown && !j->t->x87_kept) return;
    if (data) jw(j, a_ldst(2, 0, j_ea_insn(j, in), JX, COFS(x87_data)));
    if (!ip) return;
    j_mov32(j, 1, u->eip);
    jw(j, a_ldst(2, 0, 1, JX, COFS(x87_ip)));
}

static int j_x87(struct jctx *j, const struct uop *u, uop_fn *fn)
{
    j_x87_note(j, u);
    const struct insn *in = &u->in;
    unsigned op = in->op, reg = in->reg, rm = in->rm, ea = 0, k;
    int mem = in->mod != 3;
    if (mem && (in->seg == S_FS || in->seg == S_GS)) return 0;
    int done = fx_x87(j, u, fn);
    if (done >= 0) return done;
    j_fpz_x87(j, 16);
    int kind;
    if (mem) {
        if (op == 0xdd && reg == 0) kind = 1;
        else if (op == 0xd9 && reg == 0) kind = 2;
        else if (op == 0xdb && reg == 0) kind = 3;
        else if (op == 0xdd && (reg == 2 || reg == 3)) kind = 4;
        else if (op == 0xd9 && (reg == 2 || reg == 3)) kind = 5;
        else return j_x87_more(j, u, fn);
    } else {
        if (op == 0xd9 && reg == 0) kind = 6;
        else if ((op == 0xdd && reg == 3) || (op == 0xd9 && reg == 3) || (op == 0xdd && reg == 2)) kind = 7;
        else if ((op == 0xd9 || op == 0xdd || op == 0xdf) && reg == 1) kind = 8;
        else return j_x87_more(j, u, fn);
    }
    k = j_cold(j, u, fn, 0);
    j->nzcv = 0;
    switch (kind) {
    case 1:
    case 2:
    case 3:
        ea = j_ea_insn(j, in);
        if (kind == 1) {
            j_ld(j, 3, 1, 0, ea);
            j_nan_check_x0(j, k);
        } else if (kind == 2) {
            jw(j, a_vldstr(2, 1, 6, JMB, ea));
            jw(j, a_fcmp(0, 6, 6));
            j_cold_br(j, k, CVS);
            jw(j, a_fcvt(1, 6, 6));
            jw(j, a_fmov_xd(0, 6));
        } else {
            j_ld(j, 2, 1, 0, ea);
            jw(j, a_scvtf(1, 6, 0));
            jw(j, a_fmov_xd(0, 6));
        }
        j_fpu_load(j);
        j_fpu_push(j, k);
        j_fpu_clear_c1(j);
        break;
    case 4:
    case 5:
        ea = j_ea_insn(j, in);
        j_fpu_load(j);
        j_fpu_get(j, k, 0);
        j_nan_check_x0(j, k);
        if (kind == 4) {
            j_st(j, 3, 0, ea);
            j_fpu_clear_c1(j);
        } else {
            jw(j, a_ldst(1, 1, 4, JX, FOFS(cw)));
            uint32_t enc = 0;
            bitmask_enc(0xc00, 0, &enc);
            jw(j, a_logi(0, LG_ANDS, JZR, 4, enc));
            j_cold_br(j, k, CNE);
            jw(j, a_fcvt(0, 7, 6));
            jw(j, a_vldstr(2, 0, 7, JMB, ea));
            jw(j, a_fcvt(1, 7, 7));
            jw(j, a_fabs_d(7, 7));
            jw(j, a_fabs_d(6, 6));
            jw(j, a_fcmp(1, 7, 6));
            jw(j, a_csel(0, 1, 5, JZR, JZR, CLE));
            jw(j, a_ldst(1, 1, 4, JX, FOFS(sw)));
            jw(j, a_bfm(0, BF_BFM, 4, 5, 23, 0));
            jw(j, a_ldst(1, 0, 4, JX, FOFS(sw)));
        }
        if (reg == 3) j_fpu_pop(j);
        break;
    case 6:
        j_fpu_load(j);
        j_fpu_get(j, k, rm);
        j_fpu_push(j, k);
        j_fpu_clear_c1(j);
        break;
    case 7:
        j_fpu_load(j);
        j_fpu_get(j, k, 0);
        if (rm) {
            uint32_t enc = 0;
            bitmask_enc(7, 0, &enc);
            jw(j, a_addi(0, AS_ADD, 3, 1, rm, 0));
            jw(j, a_logi(0, LG_AND, 3, 3, enc));
            jw(j, a_ldstr_s(3, 0, 0, 5, 3));
            jw(j, a_movw(0, A_MOVZ, 4, 1, 0));
            jw(j, a_shv(0, 0, 4, 4, 3));
            jw(j, a_logr(0, LG_AND, 1, 2, 2, 4, 0, 0));
        }
        if (reg == 3 || op != 0xdd) j_fpu_pop(j);
        else if (rm) jw(j, a_ldst(0, 0, 2, JX, FOFS(empty)));
        j_fpu_clear_c1(j);
        break;
    default:
        j_fpu_load(j);
        j_fpu_get(j, k, rm);
        jw(j, a_mov(1, 6, 0));
        jw(j, a_mov(0, 7, 3));
        j_fpu_get(j, k, 0);
        jw(j, a_ldstr_s(3, 0, 6, 5, 3));
        jw(j, a_ldstr_s(3, 0, 0, 5, 7));
        j_fpu_clear_c1(j);
        break;
    }
    j_cold_resume(j, k);
    return 1;
}

#include "jit_simd.h"

/* x86 register k of size sz into w(dst), zero-extended */
static void j_greg(struct jctx *j, unsigned dst, unsigned k, unsigned sz)
{
    if (sz == 1) j_rbget(j, dst, r8off(k));
    else if (sz == 2) jw(j, a_bfm(0, BF_UBFM, dst, JG(k), 0, 15));
    else jw(j, a_mov(0, dst, JG(k)));
}

static void j_sreg(struct jctx *j, unsigned k, unsigned sz, unsigned src)
{
    if (sz == 1) j_rbset(j, r8off(k), src);
    else if (sz == 2) jw(j, a_bfm(0, BF_BFM, JG(k), src, 0, 15));
    else jw(j, a_mov(0, JG(k), src));
}

/* ALU, test and inc/dec forms exec() runs for 16-bit operands and 8-bit inc/dec */
static int j_generic_alu(struct jctx *j, const struct uop *u)
{
    const struct insn *in = &u->in;
    unsigned op = in->op, osz = (in->pfx & PFX_66) ? 2 : 4;
    int mem = in->has_modrm && in->mod != 3;
    unsigned kind, sz, a_form;
    uint32_t imm = 0;
    int incdec = 0;
    if (in->pfx & PFX_LOCK) return 0;
    if (mem && (in->seg == S_FS || in->seg == S_GS)) return 0;
    if (op < 0x40 && (op & 7) < 6) {
        kind = op >> 3;
        a_form = op & 7;
        sz = (a_form & 1) ? osz : 1;
        if (a_form >= 4) imm = a_form == 4 ? (in->imm & 0xff) : in->imm & MASK(osz);
    } else if (op >= 0x80 && op <= 0x83) {
        kind = in->reg;
        sz = (op == 0x81 || op == 0x83) ? osz : 1;
        a_form = 6;
        imm = op == 0x83 ? sext8(in->imm) & MASK(sz) : in->imm & MASK(sz);
    } else if (op == 0x84 || op == 0x85) {
        kind = 4 | 8;
        sz = op == 0x85 ? osz : 1;
        a_form = 0;
    } else if (op == 0xa9) {
        kind = 4 | 8;
        sz = osz;
        a_form = 5;
        imm = in->imm & MASK(osz);
    } else if ((op == 0xf6 || op == 0xf7) && in->reg == 0) {
        kind = 4 | 8;
        sz = op == 0xf7 ? osz : 1;
        a_form = 6;
        imm = in->imm & MASK(sz);
    } else if (op >= 0x40 && op <= 0x4f) {
        incdec = op < 0x48 ? 1 : 2;
        sz = osz;
        a_form = 7;
        kind = 0;
    } else if ((op == 0xfe || op == 0xff) && in->reg <= 1) {
        incdec = in->reg ? 2 : 1;
        sz = op == 0xff ? osz : 1;
        a_form = 8;
        kind = 0;
    } else {
        return 0;
    }
    if (sz == 4) return 0;
    unsigned k7 = kind & 7, ea = 0;
    int test = (kind & 8) != 0, carry = !incdec && (k7 == 2 || k7 == 3);
    if (carry || incdec) j_getcf(j, 15);
    if (mem && a_form != 4 && a_form != 5) ea = j_ea_insn(j, in);
    unsigned msz = sz == 2 ? 1 : 0;
    /* w0 = a (destination value), w1 = b */
    switch (a_form) {
    case 0: case 1: case 6: case 8:
        if (mem) j_ld(j, msz, 1, 0, ea);
        else j_greg(j, 0, in->rm, sz);
        if (a_form <= 1) j_greg(j, 1, in->reg, sz);
        else if (a_form == 6) j_mov32(j, 1, imm);
        break;
    case 2: case 3:
        j_greg(j, 0, in->reg, sz);
        if (mem) j_ld(j, msz, 1, 1, ea);
        else j_greg(j, 1, in->rm, sz);
        break;
    case 4: case 5:
        j_greg(j, 0, R_EAX, sz);
        j_mov32(j, 1, imm);
        break;
    default:
        j_greg(j, 0, op & 7, sz);
        break;
    }
    uint32_t enc = 0;
    bitmask_enc(MASK(sz), 0, &enc);
    unsigned lop;
    if (!incdec && (test || k7 == 7)) {
        unsigned sh = 32 - 8 * sz;
        if (test) jw(j, a_logr(0, LG_AND, 0, 2, 0, 1, 0, 0));
        if (j_lazy_on(j)) {
            if (!test) {
                jw(j, a_addr(0, AS_SUB, 2, 0, 1, 0, 0));
                jw(j, a_logi(0, LG_AND, 2, 2, enc));
                j_lazy_a(j, 0, 0);
            }
            j_lazy_res(j, test ? LF_LOGIC : LF_SUB, sz, 2);
        }
        jw(j, a_bfm(0, BF_UBFM, 3, test ? 2 : 0, 32 - sh, 31 - sh));
        if (test) jw(j, a_logr(0, LG_ANDS, 0, JZR, 3, 3, 0, 0));
        else jw(j, a_addr(0, AS_SUBS, JZR, 3, 1, SH_LSL, sh));
        j->fk = test ? FK_LOGIC : FK_SUB;
        j->fsz = sz;
        j->nzcv = 1;
        return 1;
    }
    if (incdec) {
        jw(j, a_addi(0, incdec == 1 ? AS_ADD : AS_SUB, 2, 0, 1, 0));
        jw(j, a_logi(0, LG_AND, 2, 2, enc));
        if (a_form == 8 && mem) j_st(j, msz, 2, ea);
        lop = incdec == 1 ? LF_INC : LF_DEC;
        j_lazy_on(j);
        j_lazy_a(j, 0, 1);
        j_lazy_res(j, lop, sz, 2);
        j->fk = incdec == 1 ? FK_INC : FK_DEC;
    } else {
        switch (k7) {
        case 0: jw(j, a_addr(0, AS_ADD, 2, 0, 1, 0, 0)); break;
        case 1: jw(j, a_logr(0, LG_ORR, 0, 2, 0, 1, 0, 0)); break;
        case 2: jw(j, a_addr(0, AS_ADD, 2, 0, 1, 0, 0)); jw(j, a_addr(0, AS_ADD, 2, 2, 15, 0, 0)); break;
        case 3: jw(j, a_addr(0, AS_SUB, 2, 0, 1, 0, 0)); jw(j, a_addr(0, AS_SUB, 2, 2, 15, 0, 0)); break;
        case 4: jw(j, a_logr(0, LG_AND, 0, 2, 0, 1, 0, 0)); break;
        case 6: jw(j, a_logr(0, LG_EOR, 0, 2, 0, 1, 0, 0)); break;
        default: jw(j, a_addr(0, AS_SUB, 2, 0, 1, 0, 0)); break;
        }
        jw(j, a_logi(0, LG_AND, 2, 2, enc));
        if (mem && (a_form <= 1 || a_form == 6)) j_st(j, msz, 2, ea);
        static const uint8_t lops[8] = {LF_ADD, LF_LOGIC, LF_ADC, LF_SBB, LF_LOGIC, LF_SUB, LF_LOGIC, LF_SUB};
        static const uint8_t fks[8] = {FK_ADD, FK_LOGIC, FK_ADC, FK_SBB, FK_LOGIC, FK_SUB, FK_LOGIC, FK_SUB};
        lop = lops[k7];
        j_lazy_on(j);
        if (lop != LF_LOGIC) j_lazy_a(j, 0, carry);
        j_lazy_res(j, lop, sz, 2);
        j->fk = fks[k7];
    }
    j->fsz = sz;
    j->nzcv = 0;
    switch (a_form) {
    case 0: case 1: case 6: case 8:
        if (!mem) j_sreg(j, in->rm, sz, 2);
        break;
    case 2: case 3:
        j_sreg(j, in->reg, sz, 2);
        break;
    case 4: case 5:
        j_sreg(j, R_EAX, sz, 2);
        break;
    default:
        j_sreg(j, op & 7, sz, 2);
        break;
    }
    return 1;
}

#include "jit_int.h"

/* a few instructions the decoder leaves to exec() */
static int j_generic(struct jctx *j, const struct uop *u, uop_fn *fn)
{
    const struct insn *in = &u->in;
    unsigned op = in->op;
    uint32_t enc = 0;
    if (in->pfx & PFX_LOCK) return j_generic_lock(j, u, fn);
    if ((in->pfx & PFX_F3) && (op == 0xa4 || op == 0xa5 || op == 0xaa || op == 0xab)) return j_rep(j, u, fn);
    if ((in->pfx & (PFX_F2 | PFX_F3)) && (op == 0xa6 || op == 0xa7 || op == 0xae || op == 0xaf)) return j_rep_compare(j, u, fn);
    if (in->pfx & (PFX_F2 | PFX_F3)) return 0;
    if (j_generic_more(j, u, fn)) return 1;
    if (op == 0xfc || op == 0xfd) {
        jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
        if (op == 0xfc) {
            bitmask_enc(~F_DF, 0, &enc);
            jw(j, a_logi(0, LG_AND, 0, 0, enc));
        } else {
            bitmask_enc(F_DF, 0, &enc);
            jw(j, a_logi(0, LG_ORR, 0, 0, enc));
        }
        jw(j, a_ldst(2, 0, 0, JX, COFS(eflags)));
        return 1;
    }
    if (op >= 0x1c8 && op <= 0x1cf) {
        jw(j, 0x5AC00800u | JG(op & 7) << 5 | JG(op & 7));
        return 1;
    }
    if (op >= 0x190 && op <= 0x19f && in->mod != 3) {
        if (in->seg == S_FS || in->seg == S_GS) return 0;
        int cond = j_cond(j, op & 15);
        if (cond == JC_ALWAYS || cond == JC_NEVER) jw(j, a_movw(0, A_MOVZ, 0, cond == JC_ALWAYS, 0));
        else if (cond != JC_REG) jw(j, a_csel(0, 1, 0, JZR, JZR, (unsigned)cond ^ 1));
        unsigned ea = j_ea_insn(j, in);
        j_st(j, 0, 0, ea);
        return 1;
    }
    if ((op == 0xaa || op == 0xab) && !(in->pfx & PFX_66)) {
        unsigned k = j_cold(j, u, fn, 0);
        jw(j, a_ldst(2, 1, 0, JX, COFS(eflags)));
        bitmask_enc(F_DF, 0, &enc);
        jw(j, a_logi(0, LG_ANDS, JZR, 0, enc));
        j_cold_br(j, k, CNE);
        j->nzcv = 0;
        j_st(j, op == 0xab ? 2 : 0, JG(R_EAX), JG(R_EDI));
        jw(j, a_addi(0, AS_ADD, JG(R_EDI), JG(R_EDI), op == 0xab ? 4 : 1, 0));
        j_cold_resume(j, k);
        return 1;
    }
    if (j_generic_shift(j, u)) return 1;
    return j_generic_alu(j, u);
}

/* the uops after the current one that are pushes (or pops) of registers other than esp, up to 7 */
static unsigned j_stack_run(struct jctx *j, unsigned kind)
{
    const struct block *b = j->b;
    unsigned cnt = 1, seen = 1u << (kind == K_POPR ? b->uops[j->uop_index].d : 8);
    while (cnt < 8 && j->uop_index + cnt + 1 < b->nuop) {
        const struct uop *v = &b->uops[j->uop_index + cnt];
        const struct jdesc *e = jd_find(v->fn);
        if (!e || e->kind != kind) break;
        unsigned r = kind == K_POPR ? v->d : v->s;
        if (r == R_ESP || (kind == K_POPR && (seen & 1u << r))) break;
        seen |= 1u << r;
        ++cnt;
    }
    return cnt;
}

/* the lowest of cnt stack slots, for load and store pairs */
static struct jea j_slot_run(struct jctx *j, int32_t off, unsigned cnt)
{
    struct jea e = j_slot(j, R_ESP, off);
    if (e.folded && !(e.off & 3) && e.off + 4 * (int)cnt < 256) return e;
    if (e.folded) jw(j, a_addi(1, e.off < 0 ? AS_SUB : AS_ADD, 16, e.reg, (unsigned)(e.off < 0 ? -e.off : e.off), 0));
    else jw(j, a_add_uxtw(16, JMB, e.reg));
    e.reg = 16;
    e.off = 0;
    return e;
}

/* consecutive pushes as paired stores below esp, esp moved once after them (a fault restarts at the first) */
static int j_push_run(struct jctx *j)
{
    const struct uop *u = &j->b->uops[j->uop_index];
    unsigned cnt = j_stack_run(j, K_PUSHR);
    if (cnt < 2) return 0;
    j_lz_obs(j);
    j->stores = 1;
    struct jea e = j_slot_run(j, -4 * (int)cnt, cnt);
    for (unsigned k = 0; k + 1 < cnt; k += 2)
        jw(j, a_ldp(0, 0, JG(u[k + 1].s), JG(u[k].s), e.reg, e.off + 4 * (int)(cnt - k - 2)));
    if (cnt & 1) jw(j, a_ldur(2, 0, JG(u[cnt - 1].s), e.reg, e.off));
    j_esp_add(j, -4 * (int)cnt);
    j->merged = cnt - 1;
    return 1;
}

static int j_pop_run(struct jctx *j)
{
    const struct uop *u = &j->b->uops[j->uop_index];
    unsigned cnt = j_stack_run(j, K_POPR);
    if (cnt < 2) return 0;
    j_lz_obs(j);
    struct jea e = j_slot_run(j, 0, cnt);
    for (unsigned k = 0; k + 1 < cnt; k += 2) jw(j, a_ldp(0, 1, JG(u[k].d), JG(u[k + 1].d), e.reg, e.off + 4 * (int)k));
    if (cnt & 1) jw(j, a_ldur(2, 1, JG(u[cnt - 1].d), e.reg, e.off + 4 * (int)(cnt - 1)));
    j_esp_add(j, 4 * (int)cnt);
    j->merged = cnt - 1;
    return 1;
}

static int j_shift_nf(struct jctx *j, const struct uop *u, unsigned kind, int by_cl)
{
    unsigned D = JG(u->d), n = u->imm & 31, A = j->from ? j->from : D;
    j->from = 0;
    if (by_cl) jw(j, a_shv(0, kind, D, A, JG(R_ECX)));
    else if (kind == 0) jw(j, a_bfm(0, BF_UBFM, D, A, (32 - n) & 31, 31 - n));
    else jw(j, a_bfm(0, kind == 1 ? BF_UBFM : BF_SBFM, D, A, n, 31));
    return 1;
}

static int j_imul_nf(struct jctx *j, const struct uop *u, unsigned form)
{
    unsigned D = JG(u->d), S = JG(u->s);
    if (form >= 2) {
        j_ldf(j, j_eaf(j, u, 4, 0), 2, 1, 0);
        S = 0;
    }
    jw(j, a_madd(0, 0, D, S, form & 1 ? j_imm(j, 1, u->imm) : D, JZR));
    return 1;
}

static int j_mul1_nf(struct jctx *j, const struct uop *u, int is_signed, int mem)
{
    unsigned S = JG(u->s);
    if (mem) {
        j_ldf(j, j_eaf(j, u, 4, 0), 2, 1, 0);
        S = 0;
    }
    jw(j, a_mull(is_signed, 1, JG(R_EAX), S));
    jw(j, a_mov(0, JG(R_EAX), 1));
    /* a shr of edx after it, as a division by a constant has, is part of taking the high half */
    unsigned k = j->uop_index + 1, n = 0;
    if (k < j->b->nuop) {
        const struct uop *v = &j->b->uops[k];
        const struct jdesc *d = jd_find(v->fn);
        int dead = d && (d->kind == K_SHIFT_NF || (d->kind == K_SHIFT && !j_live_from(j, k + 1)));
        if (dead && d->a == 1 && !d->b && v->d == R_EDX) n = v->imm & 31, j->merged = 1;
    }
    jw(j, a_bfm(1, BF_UBFM, JG(R_EDX), 1, 32 + n, 63));
    return 1;
}

/* whether the uop after a register move is an operation on its target that can read the move's source instead */
static int j_mov_fuses(const struct jctx *j, const struct uop *u)
{
    unsigned k = j->uop_index + 1;
    if (k >= j->b->nuop) return 0;
    const struct uop *v = &j->b->uops[k];
    const struct jdesc *d = jd_find(v->fn);
    if (!d || v->d != u->d) return 0;
    switch (d->kind) {
    case K_ALU: return d->b == 4 && d->a != 7 && ((d->c & 7) == FM_RI || ((d->c & 7) == FM_RR && v->s != u->d));
    case K_SHIFT_NF: return !d->b || u->d != R_ECX;
    case K_SHIFT: return !j_live_from(j, k + 1) && (!d->b || u->d != R_ECX);
    case K_INCR: case K_DECR: case K_INCR_NF: case K_DECR_NF: return 1;
    default: return 0;
    }
}

static int j_uop(struct jctx *j, const struct uop *u, uop_fn *fn, const struct jdesc *d)
{
    struct jea e;
    switch (d->kind) {
    case K_MOV4RR:
        if (u->d != u->s) {
            if (j_mov_fuses(j, u)) j->from = JG(u->s);
            else jw(j, a_mov(0, JG(u->d), JG(u->s)));
            j_vn_is(j, u->d, j->vn[u->s]);
        }
        return 1;
    case K_MOV4RI:
        j_mov32(j, JG(u->d), u->imm);
        return 1;
    case K_MOV4RM:
        e = j_eaf(j, u, 4, 0);
        j_ldf(j, e, 2, 1, JG(u->d));
        return 1;
    case K_MOV4MR:
        e = j_eaf(j, u, 4, 0);
        j_stf(j, e, 2, JG(u->s));
        return 1;
    case K_MOV4MI:
        e = j_eaf(j, u, 4, 0);
        j_stf(j, e, 2, u->imm ? j_imm(j, 17, u->imm) : JZR);
        return 1;
    case K_MOV2RM:
        e = j_eaf(j, u, 2, 0);
        j_ldf(j, e, 1, 1, 0);
        jw(j, a_bfm(0, BF_BFM, JG(u->d), 0, 0, 15));
        return 1;
    case K_MOV2MR:
        e = j_eaf(j, u, 2, 0);
        j_stf(j, e, 1, JG(u->s));
        return 1;
    case K_MOV2MI:
        e = j_eaf(j, u, 2, 0);
        j_stf(j, e, 1, (u->imm & 0xffffu) ? j_imm(j, 17, u->imm & 0xffffu) : JZR);
        return 1;
    case K_MOV1RR:
        if ((u->s & 1) && !(u->d & 1)) {
            jw(j, a_bfm(0, BF_BFM, JG(u->d >> 2), JG(u->s >> 2), 8, 15));
        } else if (u->s & 1) {
            j_rbget(j, 0, u->s);
            j_rbset(j, u->d, 0);
        } else {
            j_rbset(j, u->d, JG(u->s >> 2));
        }
        return 1;
    case K_MOV1RI:
        j_mov32(j, 0, u->imm & 0xffu);
        j_rbset(j, u->d, 0);
        return 1;
    case K_MOV1RM:
        e = j_eaf(j, u, 1, 0);
        j_ldf(j, e, 0, 1, 0);
        j_rbset(j, u->d, 0);
        return 1;
    case K_MOV1MR:
        e = j_eaf(j, u, 1, 0);
        if (u->s & 1) {
            j_rbget(j, 0, u->s);
            j_stf(j, e, 0, 0);
        } else {
            j_stf(j, e, 0, JG(u->s >> 2));
        }
        return 1;
    case K_MOV1MI:
        e = j_eaf(j, u, 1, 0);
        j_stf(j, e, 0, (u->imm & 0xffu) ? j_imm(j, 17, u->imm & 0xffu) : JZR);
        return 1;
    case K_LEA: {
        unsigned bx = u->bx, ix = u->ix, D = JG(u->d);
        uint32_t disp = (uint32_t)u->disp;
        if (bx == 8 && ix == 8) {
            j_mov32(j, D, disp);
        } else if (ix == 8) {
            struct jvn v = j_vn(j, bx, disp);
            j_add32(j, D, JG(bx), disp);
            j_vn_is(j, u->d, v);
        } else {
            jw(j, a_addr(0, AS_ADD, D, bx == 8 ? JZR : JG(bx), JG(ix), SH_LSL, u->sc));
            if (disp) j_add32(j, D, D, disp);
        }
        return 1;
    }
    case K_MOVZB_RR:
        if (u->s & 1) jw(j, a_bfm(0, BF_UBFM, JG(u->d), JG(u->s >> 2), 8, 15));
        else jw(j, a_bfm(0, BF_UBFM, JG(u->d), JG(u->s >> 2), 0, 7));
        return 1;
    case K_MOVZB_RM:
        e = j_eaf(j, u, 1, 0);
        j_ldf(j, e, 0, 1, JG(u->d));
        return 1;
    case K_MOVZW_RR:
        jw(j, a_bfm(0, BF_UBFM, JG(u->d), JG(u->s), 0, 15));
        return 1;
    case K_MOVZW_RM:
        e = j_eaf(j, u, 2, 0);
        j_ldf(j, e, 1, 1, JG(u->d));
        return 1;
    case K_MOVSB_RR:
        if (u->s & 1) jw(j, a_bfm(0, BF_SBFM, JG(u->d), JG(u->s >> 2), 8, 15));
        else jw(j, a_bfm(0, BF_SBFM, JG(u->d), JG(u->s >> 2), 0, 7));
        return 1;
    case K_MOVSB_RM:
        e = j_eaf(j, u, 1, 0);
        j_ldf(j, e, 0, 2, JG(u->d));
        return 1;
    case K_MOVSW_RR:
        jw(j, a_bfm(0, BF_SBFM, JG(u->d), JG(u->s), 0, 15));
        return 1;
    case K_MOVSW_RM:
        e = j_eaf(j, u, 2, 0);
        j_ldf(j, e, 1, 2, JG(u->d));
        return 1;
    case K_XCHG:
        if (u->d != u->s) {
            jw(j, a_mov(0, 0, JG(u->d)));
            jw(j, a_mov(0, JG(u->d), JG(u->s)));
            jw(j, a_mov(0, JG(u->s), 0));
        }
        return 1;
    case K_CDQ:
        jw(j, a_bfm(0, BF_SBFM, JG(R_EDX), JG(R_EAX), 31, 31));
        return 1;
    case K_CWDE:
        jw(j, a_bfm(0, BF_SBFM, JG(R_EAX), JG(R_EAX), 0, 15));
        return 1;
    case K_PUSHR:
        if (u->s != R_ESP && j_push_run(j)) return 1;
        j_slot_ldst(j, -4, 0, JG(u->s));
        j_esp_add(j, -4);
        return 1;
    case K_PUSHI:
        if (u->imm) j_mov32(j, 1, u->imm);
        j_slot_ldst(j, -4, 0, u->imm ? 1 : JZR);
        j_esp_add(j, -4);
        return 1;
    case K_PUSHM:
        e = j_eaf(j, u, 4, 0);
        j_ldf(j, e, 2, 1, 1);
        j_slot_ldst(j, -4, 0, 1);
        j_esp_add(j, -4);
        return 1;
    case K_POPR:
        if (u->d != R_ESP) {
            if (!j_pop_run(j)) {
                j_slot_ldst(j, 0, 1, JG(u->d));
                j_esp_add(j, 4);
            }
            return 1;
        }
        j_ld_plain(j, 2, 1, 0, JG(R_ESP));
        jw(j, a_addi(0, AS_ADD, JG(R_ESP), JG(R_ESP), 4, 0));
        jw(j, a_mov(0, JG(u->d), 0));
        return 1;
    case K_LEAVE: {
        struct jvn v = j_vn(j, R_EBP, 4);
        e = j_slot(j, R_EBP, 0);
        jw(j, e.folded ? a_ldur(2, 1, 0, e.reg, e.off) : a_ldstr(2, 1, 0, JMB, e.reg));
        jw(j, a_addi(0, AS_ADD, JG(R_ESP), JG(R_EBP), 4, 0));
        j_vn_is(j, R_ESP, v);
        jw(j, a_mov(0, JG(R_EBP), 0));
        return 1;
    }
    case K_NOT:
        jw(j, a_logr(0, LG_ORR, 1, JG(u->d), JZR, JG(u->d), 0, 0));
        return 1;
    case K_NEG_NF:
        jw(j, a_addr(0, AS_SUB, JG(u->d), JZR, JG(u->d), 0, 0));
        return 1;
    case K_NEG:
        jw(j, a_addr(0, AS_SUBS, 2, JZR, JG(u->d), 0, 0));
        j_lazy(j, LF_SUB, 4, 2, JZR);
        jw(j, a_mov(0, JG(u->d), 2));
        j->fk = FK_SUB;
        j->fsz = 4;
        j->nzcv = 1;
        return 1;
    case K_INCR: j_incdec(j, u, 0, 0, 1); return 1;
    case K_DECR: j_incdec(j, u, 1, 0, 1); return 1;
    case K_INCR_NF: j_incdec(j, u, 0, 0, 0); return 1;
    case K_DECR_NF: j_incdec(j, u, 1, 0, 0); return 1;
    case K_INCM: j_incdec(j, u, 0, 1, 1); return 1;
    case K_DECM: j_incdec(j, u, 1, 1, 1); return 1;
    case K_INCM_NF: j_incdec(j, u, 0, 1, 0); return 1;
    case K_DECM_NF: j_incdec(j, u, 1, 1, 0); return 1;
    case K_ALU:
        j_alu(j, u, d->a, d->b, d->c & 7, !(d->c & 8));
        return 1;
    case K_TEST: {
        unsigned form = d->c;
        j_test(j, u, d->b, form >= 2, form & 1, 0);
        return 1;
    }
    case K_SHIFT_NF:
        return j_shift_nf(j, u, d->a, d->b);
    case K_IMUL_NF:
        return j_imul_nf(j, u, d->a);
    case K_MUL1_NF:
        return j_mul1_nf(j, u, d->a, d->b);
    case K_X87:
        return j_x87(j, u, fn);
    case K_GENERIC:
        return j_generic(j, u, fn);
    case K_SHIFT:
        if (!j_live_after(j)) return j_shift_nf(j, u, d->a, d->b);
        if (j_lz_skipped(j) && !d->b) {
            j_shift_nf(j, u, d->a, 0);
            j_szp(j);
            j->fres = j->vn[u->d];
            return 1;
        }
        j_shift(j, u, d->a, d->b);
        return 1;
    case K_IMUL:
        if (!j_live_after(j)) return j_imul_nf(j, u, d->a);
        if (j_lz_skipped(j)) {
            j_imul_nf(j, u, d->a);
            j_szp(j);
            j->fres = j->vn[u->d];
            return 1;
        }
        j_imul(j, u, d->a);
        return 1;
    case K_MUL1:
        if (!j_live_after(j)) return j_mul1_nf(j, u, d->a, d->b);
        j_mul1(j, u, d->a, d->b);
        return 1;
    case K_DIV:
        j_div(j, u, fn, d->a, d->b);
        return 1;
    case K_SETCC: {
        int cond = j_cond(j, d->b);
        if (cond == JC_ALWAYS || cond == JC_NEVER) jw(j, a_movw(0, A_MOVZ, 0, cond == JC_ALWAYS, 0));
        else if (cond != JC_REG) jw(j, a_csel(0, 1, 0, JZR, JZR, (unsigned)cond ^ 1));
        j_rbset(j, u->d, 0);
        return 1;
    }
    case K_CMOVRR:
    case K_CMOVRM: {
        int cond = j_cond(j, d->b);
        unsigned S = JG(u->s);
        if (cond == JC_REG) jw(j, a_mov(0, 15, 0));
        if (d->kind == K_CMOVRM) {
            e = j_eaf(j, u, 4, 0);
            j_ldf(j, e, 2, 1, 0);
            S = 0;
        }
        if (cond == JC_ALWAYS) {
            jw(j, a_mov(0, JG(u->d), S));
        } else if (cond == JC_REG) {
            jw(j, a_addi(0, AS_SUBS, JZR, 15, 0, 0));
            jw(j, a_csel(0, 0, JG(u->d), S, JG(u->d), CNE));
            j->nzcv = 0;
        } else if (cond != JC_NEVER) {
            jw(j, a_csel(0, 0, JG(u->d), S, JG(u->d), (unsigned)cond));
        }
        return 1;
    }
    case K_JMP:
        j_goto(j, u->br.target);
        return 1;
    case K_EXIT:
        j_goto(j, u->next);
        return 1;
    case K_JCC: {
        int cond = j_cond(j, d->b);
        j_branch2(j, cond, u->br.target, u->next);
        return 1;
    }
    case K_FC: {
        unsigned f = d->a, cc = d->b;
        static const uint8_t form4[5] = {FM_RR, FM_RI, FM_RM, FM_MR, FM_MI};
        static const uint8_t tform[4] = {FM_RR, FM_RI, FM_MR, FM_MI};
        if (f < 10 && j_fc_only(j, u, form4[f % 5], f < 5 ? 4 : 1, cc)) return 1;
        if (f < 10) {
            unsigned form = form4[f % 5], sz = f < 5 ? 4 : 1;
            j_cmp(j, u, sz, form == FM_MR || form == FM_MI, form == FM_RM, form == FM_RI || form == FM_MI,
                  cc >= 2 && cc < 8);
        } else {
            unsigned form = tform[(f - 10) % 4], sz = f < 14 ? 4 : 1;
            j_test(j, u, sz, form == FM_MR || form == FM_MI, form == FM_RI || form == FM_MI, (cc >> 1) == 2);
        }
        j_branch2(j, j_cond(j, cc), u->br.target, u->next);
        return 1;
    }
    case K_CALL:
        if (j_bridge_call(j, u)) return 1;
        j_push_next(j, u->next);
        if (j_native_call(j, u)) return 1;
        j_ras_push(j, u->next, 1);
        j_goto(j, u->br.target);
        return 1;
    case K_CALLR:
    case K_CALLM:
        if (d->kind == K_CALLM) {
            e = j_eaf(j, u, 4, 0);
            j_ldf(j, e, 2, 1, 5);
        } else {
            jw(j, a_mov(0, 5, JG(u->s)));
        }
        j_push_next(j, u->next);
        if (j_native_icall(j, u)) return 1;
        j_ras_push(j, u->next, 1);
        j_indirect(j, 5);
        return 1;
    case K_JMPR:
        j_indirect(j, JG(u->s));
        return 1;
    case K_JMPM:
        e = j_eaf(j, u, 4, 0);
        j_ldf(j, e, 2, 1, 0);
        j_indirect(j, 0);
        return 1;
    case K_RET: {
        j_slot_ldst(j, 0, 1, 0);
        uint32_t enc = 0;
        j_ras_ldst(j, 1, 5, 4);
        j_add32(j, JG(R_ESP), JG(R_ESP), 4 + u->imm);
        jw(j, a_addr(1, AS_SUBS, JZR, 5, 0, 0, 0));
        jw(j, a_bcond(8, CNE));
        jw(j, 0xD65F0000u | 4u << 5);
        bitmask_enc(UINT64_C(1) << 63, 1, &enc);
        jw(j, a_logi(1, LG_EOR, 5, 5, enc));
        jw(j, a_addr(1, AS_SUBS, JZR, 5, 0, 0, 0));
        jw(j, a_bcond(12, CNE));
        jw(j, a_ldst(3, 1, 16, 4, 0));
        jw(j, a_br(16));
        j_indirect(j, 0);
        return 1;
    }
    case K_JECXZ: {
        j_branch2_on(j, a_cbz(0, 0, JG(R_ECX)), u->br.target, u->next);
        return 1;
    }
    case K_LOOP: {
        jw(j, a_addi(0, AS_SUB, JG(R_ECX), JG(R_ECX), 1, 0));
        j_branch2_on(j, a_cbz(1, 0, JG(R_ECX)), u->br.target, u->next);
        return 1;
    }
    case K_GEND:
        j_fallback(j, u, fn, 1);
        jw(j, a_ldst(2, 1, 0, JX, COFS(eip)));
        j_indirect(j, 0);
        return 1;
    case K_FCOMIS:
    case K_XMOVRR: case K_XLD: case K_XST: case K_MOVSD_RR: case K_MOVSD_RM: case K_MOVSD_MR:
    case K_MOVSS_RR: case K_MOVSS_RM: case K_MOVSS_MR: case K_MOVQ_XR: case K_MOVD_XR: case K_MOVD_RX:
    case K_SARITH: case K_COMIS: case K_CVTSI2: case K_CVTT2SI: case K_CVTSD2SS: case K_CVTSS2SD: case K_XLOGIC:
        return j_sse(j, u, fn, d);
    case K_VUOP: case K_VINT: case K_VSSE:
        return j_vuop(j, u, fn, d);
    default:
        return 0;
    }
}

/* ---- buffers, stubs and linking ---- */

static void jit_wx(int writable)
{
    pthread_jit_write_protect_np(writable ? 0 : 1);
}

/* the bits of jit_patch from here on are the registers its branch leaves in full (jx_whole) */
enum { JIT_SITE_FULL = 48 };

static void jit_patch_branch(uint32_t *site, void *target)
{
    uint32_t insn = *site;
    if (!a_reaches(insn, jdist(site, target))) {
        /* it goes on through the stub it points at */
        site += (int32_t)(insn << 8) >> 13;
        insn = a_b(0);
    }
    jit_wx(1);
    *site = a_retarget(insn, jdist(site, target));
    jit_wx(0);
    sys_icache_invalidate(site, 4);
}

/* the first instruction of a translation becomes a branch to another one */
static void jit_replace_code(uint32_t *old, void *target)
{
    jit_wx(1);
    *old = a_b(jdist(old, target));
    jit_wx(0);
    sys_icache_invalidate(old, 4);
}

/* a signal waiting after a leaf bridge that returns to eip */
static uint64_t jit_leaf_signal(struct icpu *c, uint32_t eip)
{
    c->eip = eip;
    s32_host_fpcr();
    signal_before(TH(c));
    c->insn_eip = c->eip;
    return c->eip;
}

enum { LEAF_WIDE = 1, LEAF_NONE = 2 };
static uintptr_t called_leaves[STUB_CAPACITY]; /* 0 until the first call */

static __attribute__((noinline)) uintptr_t find_called_leaf(uint32_t id)
{
    uintptr_t leaf = (uintptr_t)bridge_leaf(id);
    if (!leaf && (leaf = (uintptr_t)bridge_wide_leaf(id))) leaf |= LEAF_WIDE;
    if (!leaf && s32_host) leaf = LEAF_NONE;
    if (leaf) __atomic_store_n(&called_leaves[id], leaf, __ATOMIC_RELAXED);
    return leaf ? leaf : LEAF_NONE;
}

/* A bridge called through a pointer. As in j_leaf_call, one with a leaf form needs no gcall and leaves FPCR as it is. */
static uint64_t jit_bridge_call(struct icpu *c, uint32_t eip)
{
    c->eip = eip;
    if (stub_patched(eip)) {
        c->insn_eip = eip;
        return eip;
    }
    uint32_t id = (eip - STUB_BASE) / STUB_SIZE;
    uintptr_t leaf = __atomic_load_n(&called_leaves[id], __ATOMIC_RELAXED);
    if (!leaf) leaf = find_called_leaf(id);
    if (leaf != LEAF_NONE) {
        struct ithread *t = TH(c);
        uint32_t esp = c->r[R_ESP], next = mr32(esp);
        t->cur = NULL;
        c->insn_eip = eip;
        const uint32_t *args = g2h(esp + 4);
        if (__builtin_expect(t->jit_rz, 0)) {
            uint64_t fpcr;
            __asm__ volatile("mrs %0, fpcr" : "=r"(fpcr));
            if (fpcr == 3u << 22) __asm__ volatile("msr fpcr, xzr");
        }
        uint64_t value = leaf & LEAF_WIDE ? ((uint64_t (*)(const uint32_t *))(leaf & ~(uintptr_t)LEAF_WIDE))(args)
                                          : ((bridge_leaf_fn)leaf)(args);
        c->r[R_EAX] = (uint32_t)value;
        c->r[R_EDX] = (uint32_t)(value >> 32);
        c->r[R_ESP] = esp + 4;
        c->eip = c->insn_eip = next;
        struct ras_entry *e = &t->ras[t->ras_top];
        if (e->eip == next) t->ras_top = (t->ras_top - 1) & (RAS_SIZE - 1);
        if (__builtin_expect(__atomic_load_n(&t->owner->sig_pending, __ATOMIC_RELAXED) != 0, 0)) return jit_leaf_signal(c, next);
        return next;
    }
    s32_host_fpcr();
    interp_bridge_return(mr32(c->r[R_ESP]));
    stub_run(TH(c), eip);
    c->insn_eip = c->eip;
    return c->eip;
}

static void jit_gen_stubs(struct ithread *t)
{
    uint32_t *p = (uint32_t *)(void *)t->jit_base;
#define E(x) (*p++ = (x))
#define HERE() ((uint32_t)((uint8_t *)p - t->jit_base))
#define EB(to) do { int32_t d_ = (int32_t)(to) - (int32_t)HERE(); E(a_b(d_)); } while (0)
#define EBC(to, cc) do { int32_t d_ = (int32_t)(to) - (int32_t)HERE(); E(a_bcond(d_, cc)); } while (0)
#define EBL(to) do { int32_t d_ = (int32_t)(to) - (int32_t)HERE(); E(a_bl(d_)); } while (0)
#define EFN(fn) do { uint64_t f_ = (uint64_t)(uintptr_t)(fn); E(a_movw(1, A_MOVZ, 16, f_ & 0xffffu, 0)); \
        for (unsigned k_ = 1; k_ < 4; ++k_) E(a_movw(1, A_MOVK, 16, (f_ >> (16 * k_)) & 0xffffu, k_)); } while (0)
    /* the low halves of the xmm registers, which stay in v8-v15 during the call, for a fault in it */
    jit_stub_keep = HERE();
    E(a_addi(1, AS_ADD, 17, JX, OFS(low_xmm) >> 12, 1));
    E(a_addi(1, AS_ADD, 17, 17, OFS(low_xmm) & 0xfffu, 0));
    for (unsigned k = 0; k < 4; ++k) E(a_fpp(0, 8 + 2 * k, 9 + 2 * k, 17, (int)(16 * k)));
    E(a_ldst(3, 0, 1, 17, 64));
    jit_stub_glue = HERE();
    E(a_mrs_fpcr(17));
    E(a_cbz(0, 8, 17));
    E(a_msr_fpcr(JZR));
    jit_stub_glue_any = HERE();
    for (unsigned k = 0; k < 4; ++k) E(a_ldp(0, 0, JG(2 * k), JG(2 * k + 1), JX, (int)(8 * k)));
    E(a_stp_pre(29, 30, 31, -16));
    E(a_addi(1, AS_ADD, 29, 31, 0, 0));
    E(a_mov(1, 0, JX));
    E(a_mov(1, 2, JMB));
    E(a_blr(16));
    jit_cr_lo = HERE();
    E(a_ldp_post(29, 30, 31, 16));
    for (unsigned k = 0; k < 8; ++k) E(a_ldst(2, 1, JG(k), JX, 4 * k));
    E(a_ret());
    jit_stub_enter = HERE();
    E(a_stp_pre(29, 30, 31, -160));
    E(a_addi(1, AS_ADD, 29, 31, 0, 0));
    for (unsigned k = 0; k < 5; ++k) E(a_ldp(1, 0, 19 + 2 * k, 20 + 2 * k, 31, (int)(16 + 16 * k)));
    for (unsigned k = 0; k < 4; ++k) E(a_fpp(0, 8 + 2 * k, 9 + 2 * k, 31, (int)(96 + 16 * k)));
    E(a_mov(1, JX, 0));
    E(a_mov(1, JMB, 1));
    E(a_ldst(3, 0, 29, JX, OFS(jit_frame)));
    for (unsigned k = 0; k < 4; ++k) E(a_ldp(0, 1, JG(2 * k), JG(2 * k + 1), JX, (int)(8 * k)));
    for (unsigned r = 0; r < 8; ++r) E(a_vldst(3, 1, XV(r), JX, XOFS(r)));
    E(a_br(2));
    jit_stub_restore = HERE();
    for (unsigned k = 0; k < 5; ++k) E(a_ldp(1, 1, 19 + 2 * k, 20 + 2 * k, 31, (int)(16 + 16 * k)));
    for (unsigned k = 0; k < 4; ++k) E(a_fpp(1, 8 + 2 * k, 9 + 2 * k, 31, (int)(96 + 16 * k)));
    E(a_ldp_post(29, 30, 31, 160));
    E(a_ret());
    jit_cr_hi = HERE();
    jit_stub_exit = HERE();
    E(a_mrs_fpcr(17));
    E(a_cbz(0, 8, 17));
    E(a_msr_fpcr(JZR));
    for (unsigned k = 0; k < 4; ++k) E(a_ldp(0, 0, JG(2 * k), JG(2 * k + 1), JX, (int)(8 * k)));
    for (unsigned r = 0; r < 8; ++r) E(a_vldst(3, 0, XV(r), JX, XOFS(r)));
    E(a_ldst(3, 0, JZR, JX, OFS(jit_frame)));
    EB(jit_stub_restore);
    jit_stub_direct = HERE();
    E(a_ldst(2, 0, 0, JX, COFS(eip)));
    E(a_ldst(3, 0, 1, JX, OFS(jit_patch)));
    EB(jit_stub_exit);
    jit_stub_indirect = HERE();
    E(a_ldst(2, 0, 0, JX, COFS(eip)));
    EB(jit_stub_exit);
    jit_stub_slot = HERE();
    E(a_ldst(3, 0, 4, JX, OFS(jit_slot)));
    EB(jit_stub_indirect);
    jit_stub_stale = HERE();
    E(a_ldst(3, 0, 1, JX, OFS(jit_stale_code)));
    EB(jit_stub_indirect);
    /* the helpers called through here are integer code, so FPCR is left as it is */
    jit_stub_pure = HERE();
    for (unsigned k = 0; k < 4; ++k) E(a_ldp(0, 0, JG(2 * k), JG(2 * k + 1), JX, (int)(8 * k)));
    E(a_stp_pre(29, 30, 31, -16));
    E(a_addi(1, AS_ADD, 29, 31, 0, 0));
    E(a_mov(1, 0, JX));
    E(a_blr(16));
    E(a_ldp_post(29, 30, 31, 16));
    E(a_ret());
    uint32_t enc = 0;
    jit_stub_bridge = HERE();
    bitmask_enc(STUB_BASE, 0, &enc);
    E(a_logi(0, LG_EOR, 1, 0, enc));
    bitmask_enc(~(uint32_t)(STUB_SIZE * (STUB_CAPACITY - 1)), 0, &enc);
    E(a_logi(0, LG_ANDS, JZR, 1, enc));
    EBC(jit_stub_indirect, CNE);
    jit_stub_bridge_ok = HERE();
    E(a_mov(0, 1, 0));
    EFN(jit_bridge_call);
    EBL(jit_stub_glue_any);
    jit_stub_lookup = HERE();
    E(a_logr(0, LG_EOR, 0, 1, 0, 0, SH_LSR, 10));
    E(a_ldst(3, 1, 2, JX, OFS(jjc)));
    E(jjc_index(1, t->jjc_bits));
    E(jjc_load());
    E(a_addr(1, AS_SUBS, JZR, 3, 0, 0, 0));
    E(a_bcond(8, CNE));
    E(a_br(16));
    EB(jit_stub_indirect);
    jit_stub_leaf_signal = HERE();
    EFN(jit_leaf_signal);
    EBL(jit_stub_glue);
    EB(jit_stub_lookup);
    jit_stubs_end = HERE();
#undef E
#undef EB
#undef EBC
#undef EBL
#undef EFN
#undef HERE
}

/* DWARF call frame information for the glue and the bridge stubs, so that a host exception thrown by a bridge
   called from translated code unwinds to the dispatcher's callers as it did when bridges ran from the dispatcher.
   The bridge stubs run in the entry trampoline's frame, which x29 points at. */
struct jit_ehbuf {
    uint8_t *p;
    uint8_t *start;
};

static void jeh_byte(struct jit_ehbuf *e, unsigned v) { *e->p++ = (uint8_t)v; }

static void jeh_uleb(struct jit_ehbuf *e, unsigned v)
{
    do {
        unsigned b = v & 0x7fu;
        v >>= 7;
        jeh_byte(e, b | (v ? 0x80u : 0));
    } while (v);
}

static void jeh_u32(struct jit_ehbuf *e, uint32_t v)
{
    memcpy(e->p, &v, 4);
    e->p += 4;
}

static void jeh_end(struct jit_ehbuf *e, uint8_t *record)
{
    while ((e->p - record) & 7) jeh_byte(e, 0);
    uint32_t length = (uint32_t)(e->p - record - 4);
    memcpy(record, &length, 4);
}

static uint8_t *jeh_fde(struct jit_ehbuf *e, uint8_t *code, uint32_t size)
{
    uint8_t *record = e->p;
    jeh_u32(e, 0);
    jeh_u32(e, (uint32_t)(e->p - e->start));
    int64_t begin = (int64_t)((uintptr_t)code - (uintptr_t)e->p);
    memcpy(e->p, &begin, 8);
    e->p += 8;
    uint64_t range = size;
    memcpy(e->p, &range, 8);
    e->p += 8;
    jeh_uleb(e, 0);
    return record;
}

static void jit_unwind_register(struct ithread *t)
{
    uint8_t *buffer = calloc(1, 512);
    if (!buffer) return;
    struct jit_ehbuf e = {buffer, buffer};
    jeh_u32(&e, 0);
    jeh_u32(&e, 0);
    jeh_byte(&e, 1);
    jeh_byte(&e, 'z');
    jeh_byte(&e, 'R');
    jeh_byte(&e, 0);
    jeh_uleb(&e, 4);
    jeh_byte(&e, 0x78);
    jeh_byte(&e, 30);
    jeh_uleb(&e, 1);
    jeh_byte(&e, 0x1c);
    jeh_byte(&e, 0x0c);
    jeh_uleb(&e, 31);
    jeh_uleb(&e, 0);
    jeh_end(&e, buffer);

    uint8_t *glue = jeh_fde(&e, t->jit_base + jit_stub_glue_any, jit_cr_lo + 40 - jit_stub_glue_any);
    jeh_byte(&e, 0x40 | 5);
    jeh_byte(&e, 0x0e);
    jeh_uleb(&e, 16);
    jeh_byte(&e, 0x80 | 29);
    jeh_uleb(&e, 2);
    jeh_byte(&e, 0x80 | 30);
    jeh_uleb(&e, 1);
    jeh_byte(&e, 0x40 | 1);
    jeh_byte(&e, 0x0d);
    jeh_uleb(&e, 29);
    jeh_byte(&e, 0x40 | ((jit_cr_lo + 4 - jit_stub_glue_any - 24) / 4));
    jeh_byte(&e, 0x0c);
    jeh_uleb(&e, 31);
    jeh_uleb(&e, 0);
    jeh_byte(&e, 0xc0 | 29);
    jeh_byte(&e, 0xc0 | 30);
    jeh_end(&e, glue);

    uint8_t *stubs = jeh_fde(&e, t->jit_base + jit_stub_bridge, jit_stubs_end - jit_stub_bridge);
    jeh_byte(&e, 0x0c);
    jeh_uleb(&e, 29);
    jeh_uleb(&e, 160);
    jeh_byte(&e, 0x80 | 29);
    jeh_uleb(&e, 20);
    jeh_byte(&e, 0x80 | 30);
    jeh_uleb(&e, 19);
    for (unsigned k = 0; k < 10; ++k) {
        jeh_byte(&e, 0x80 | (19 + k));
        jeh_uleb(&e, 18 - k);
    }
    for (unsigned k = 0; k < 8; ++k) {
        jeh_byte(&e, 0x05);
        jeh_uleb(&e, 72 + k);
        jeh_uleb(&e, 8 - k);
    }
    jeh_end(&e, stubs);
    jeh_u32(&e, 0);

    t->jit_eh = buffer;
    t->jit_fde[0] = glue;
    t->jit_fde[1] = stubs;
    __register_frame(glue);
    __register_frame(stubs);
}

/* ---- read-only code ----
   Guest pages of an image's read-only executable segments are static: only a change of their protection or mapping,
   which the guest memory code reports, or an announced change (cpu_flush_code) can change them, so blocks on them are
   translated without the byte check. Host pages that hold nothing writable are mapped read-only as well, which also
   catches stray writes. A page that is written or made writable stays checked for good, and every block that relied
   on it, in every thread, is sent to its stale path. */

enum { JWP_NONE, JWP_CODE, JWP_WRITTEN };
enum { JWP_PROTECTED = 1, JWP_OPENED };

struct jwp_site {
    struct ithread *t;
    const struct jmap *map;
    uint32_t first, last;
};

/* accesses with an index register, of loops translated while the program had one thread, go through stubs from now on
   and their blocks are translated again at the next entry; both with jwp_lock held */
static void jit_share_indexed(struct ithread *t, uint32_t *site);
static void jit_share_retranslate(struct ithread *t);

static uint8_t *jwp_state; /* of each guest page */
static uint8_t *jwp_host;  /* host pages mapped read-only, or opened by a write */
static unsigned jwp_shift;
static uint32_t jwp_gen;
static pthread_mutex_t jwp_lock = PTHREAD_MUTEX_INITIALIZER;
static struct jwp_site *jwp_sites;
static size_t jwp_count, jwp_cap;
/* The program handles memory faults, and a store into its code can be one it expects: only pages where one would be
   noticed, those of host pages mapped read-only, are static. */
static int jwp_strict;

static int jwp_pages_static(uint32_t first, uint32_t last)
{
    for (uint32_t p = first; p <= last; ++p)
        if (jwp_state[p] != JWP_CODE) return 0;
    return 1;
}

static int jwp_static(uint32_t start, uint32_t len)
{
    return jwp_pages_static(start >> 12, (uint32_t)(((uint64_t)start + (len ? len : 1) - 1) >> 12));
}

static void jwp_patch(struct jwp_site *s)
{
    const struct jmap *map = s->map;
    const uint16_t from[3] = {0, map->entry, map->post};
    for (unsigned k = 0; k < 3; ++k) {
        if (k && !from[k]) continue;
        uint32_t *at = jmap_code(s->t, map) + from[k];
        *at = a_b(jdist(at, jmap_at(s->t, map, map->stale[k != 0])));
        sys_icache_invalidate(at, 4);
    }
    __atomic_store_n(&jmap_block(s->t, map)->wp_dead, 1, __ATOMIC_RELEASE);
}

static void jit_share_retranslate(struct ithread *t)
{
    jit_wx(1);
    for (size_t k = 0; k < jwp_count;) {
        struct jwp_site *s = &jwp_sites[k];
        if (s->t != t || !jmap_block(t, s->map)->jindexed) {
            ++k;
            continue;
        }
        jwp_patch(s);
        jwp_sites[k] = jwp_sites[--jwp_count];
    }
    jit_wx(0);
}

/* the first of the entries p to last that is not zero, or last + 1 */
static uint32_t jwp_next(const uint8_t *table, uint32_t p, uint32_t last)
{
    while (p <= last && !table[p]) {
        uint64_t word;
        if (!(p & 7) && p + 7 <= last && (memcpy(&word, table + p, 8), !word)) p += 8;
        else ++p;
    }
    return p;
}

/* the host pages of guest pages first to last */
static void jwp_open_host(uint32_t first, uint32_t last, int state)
{
    first >>= jwp_shift - 12;
    last >>= jwp_shift - 12;
    for (uint32_t p = jwp_next(jwp_host, first, last); p <= last; p = jwp_next(jwp_host, p + 1, last)) {
        if (jwp_host[p] == JWP_PROTECTED) {
            if (!p) gmem_open_low();
            if (mprotect(gmem_base + ((uint64_t)p << jwp_shift), (size_t)1 << jwp_shift, PROT_READ | PROT_WRITE)) continue;
        }
        jwp_host[p] = (uint8_t)state;
    }
}

/* guest pages first to last, with jwp_lock held */
static void jwp_drop(uint32_t first, uint32_t last, int state)
{
    int dropped = 0;
    uint32_t from = first, to = last, others = ((uint32_t)1 << (jwp_shift - 12)) - 1;
    jwp_open_host(first, last, state == JWP_WRITTEN ? JWP_OPENED : 0);
    if (jwp_strict) {
        first &= ~others;
        last |= others;
    }
    for (uint32_t p = jwp_next(jwp_state, first, last); p <= last; p = jwp_next(jwp_state, p + 1, last)) {
        dropped |= jwp_state[p] == JWP_CODE;
        if (p < from || p > to) jwp_state[p] = JWP_WRITTEN;
        else if (jwp_state[p] == JWP_CODE || state == JWP_NONE) jwp_state[p] = (uint8_t)state;
    }
    if (!dropped) return;
    pv_drop(first, last);
    __atomic_fetch_add(&jwp_gen, 1, __ATOMIC_RELEASE);
    jit_wx(1);
    for (size_t k = 0; k < jwp_count;) {
        struct jwp_site *s = &jwp_sites[k];
        if (s->last < first || s->first > last) {
            ++k;
            continue;
        }
        jwp_patch(s);
        jwp_sites[k] = jwp_sites[--jwp_count];
    }
    jit_wx(0);
}

/* code pages of first to last on host pages that are not read-only, with jwp_lock held */
static void jwp_drop_shared(uint32_t first, uint32_t last)
{
    int dropped = 0;
    for (uint32_t p = jwp_next(jwp_state, first, last); p <= last; p = jwp_next(jwp_state, p + 1, last))
        if (jwp_state[p] == JWP_CODE && jwp_host[p >> (jwp_shift - 12)] != JWP_PROTECTED) jwp_state[p] = JWP_WRITTEN, dropped = 1;
    if (!dropped) return;
    __atomic_fetch_add(&jwp_gen, 1, __ATOMIC_RELEASE);
    jit_wx(1);
    for (size_t k = 0; k < jwp_count;) {
        struct jwp_site *s = &jwp_sites[k];
        if (jwp_pages_static(s->first, s->last)) {
            ++k;
            continue;
        }
        jwp_patch(s);
        jwp_sites[k] = jwp_sites[--jwp_count];
    }
    jit_wx(0);
}

/* the pages of an image's read-only executable segment */
static void jit_wp_static(uint32_t address, uint32_t size)
{
    if (!jwp_state || !size) return;
    uint32_t first = address >> 12, last = (uint32_t)(((uint64_t)address + size - 1) >> 12);
    s32_lock(&jwp_lock);
    for (uint32_t p = first; p <= last; ++p) {
        int prot = gmem_page_prot(p << 12);
        if (jwp_state[p] == JWP_NONE && prot >= 0 && !(prot & GPROT_W)) jwp_state[p] = JWP_CODE;
    }
    unsigned per = jwp_shift - 12;
    for (uint32_t p = first >> per; p <= last >> per; ++p) {
        int writable = jwp_host[p] == JWP_PROTECTED;
        for (uint32_t g = p << per; g < (p + 1) << per && !writable; ++g) {
            writable = gmem_page_writable(g << 12) || jwp_state[g] == JWP_WRITTEN;
        }
        if (!writable && !mprotect(gmem_base + ((uint64_t)p << jwp_shift), (size_t)1 << jwp_shift, PROT_READ)) jwp_host[p] = JWP_PROTECTED;
    }
    if (jwp_strict) jwp_drop_shared(first, last);
    s32_unlock(&jwp_lock);
}

static void jit_faults_handled(void)
{
    s32_lock(&jwp_lock);
    if (!jwp_strict) {
        jwp_strict = 1;
        jwp_drop_shared(0, (1u << 20) - 1);
    }
    s32_unlock(&jwp_lock);
}

/* a program may write to a bridge's stub, so only the protection of its host page makes it static */
static int jwp_stub_static(uint32_t stub)
{
    return jwp_static(stub, STUB_SIZE) && jwp_host[stub >> jwp_shift] == JWP_PROTECTED;
}

/* whether a bridge's stub is on a protected page, after trying to protect it */
static int jwp_stub(uint32_t stub)
{
    if (!jwp_state) return 0;
    if (!jwp_stub_static(stub)) jit_wp_static(stub, STUB_SIZE);
    return jwp_stub_static(stub);
}

static void jwp_hook(uint32_t address, uint32_t size, int written)
{
    if (!size) return;
    uint32_t first = address >> 12, last = (uint32_t)(((uint64_t)address + size - 1) >> 12);
    s32_lock(&jwp_lock);
    if (address >= STUB_BASE) {
        /* jwp_stub protects pages while the program runs, but none that it has opened */
        uint32_t others = ((uint32_t)1 << (jwp_shift - 12)) - 1;
        first &= ~others;
        last |= others;
        jwp_drop(first, last, written ? JWP_WRITTEN : JWP_NONE);
        if (written) memset(jwp_state + first, JWP_WRITTEN, last - first + 1);
    } else {
        jwp_drop(first, last, written ? JWP_WRITTEN : JWP_NONE);
    }
    s32_unlock(&jwp_lock);
}

static void jwp_hold(enum gmem_holding step)
{
    if (step == GMEM_HOLD) {
        s32_lock(&jwp_lock);
        s32_lock(&pv_lock);
    } else if (step == GMEM_LET_GO) {
        s32_unlock(&pv_lock);
        s32_unlock(&jwp_lock);
    } else {
        jwp_lock = pv_lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
    }
}

/* A write to a protected host page: it becomes writable, its code is checked from now on, and the store is retried. */
static int jit_wp_fault(void *address)
{
    if (!jwp_state || (uintptr_t)address < (uintptr_t)gmem_base) return 0;
    uint64_t offset = (uintptr_t)address - (uintptr_t)gmem_base;
    if (offset >> 32) return 0;
    uint32_t p = (uint32_t)(offset >> jwp_shift), per = jwp_shift - 12, g = (uint32_t)(offset >> 12);
    s32_lock(&jwp_lock);
    if (jwp_host[p] == JWP_PROTECTED) {
        if (jwp_state[g] == JWP_CODE || jwp_strict || offset >= STUB_BASE) jwp_drop(p << per, ((p + 1) << per) - 1, JWP_WRITTEN);
        else jwp_open_host(g, g, JWP_OPENED);
    } else if (gmem_enforced && jwp_host[p] == JWP_OPENED) {
        gmem_host_writable((uint32_t)offset);
    }
    int retry = jwp_host[p] == JWP_OPENED;
    s32_unlock(&jwp_lock);
    return retry;
}

static int jit_wp_code(uint32_t address)
{
    return address < STUB_BASE && jwp_state && jwp_state[address >> 12] != JWP_NONE;
}

/* After translating b without a check of its own bytes, or of a bridge's stub: keep it if the pages are still static
   and the bytes unchanged. For b itself no page may have been dropped since gen either, so what j_look saw, which lo
   to hi take in, still holds. */
static void jwp_register(struct ithread *t, const struct jmap *map, uint32_t lo, uint32_t hi, uint32_t gen, uint32_t stub)
{
    const struct block *b = jmap_block(t, map);
    struct jwp_site s = {t, map, lo >> 12, hi >> 12};
    s32_lock(&jwp_lock);
    int keep = stub ? jwp_stub_static(stub) && !stub_patched(stub)
                    : jwp_gen == gen && jwp_static(b->start, b->len) && block_ok(b, code_base(b->start));
    if (keep && jwp_count == jwp_cap) {
        size_t cap = jwp_cap ? 2 * jwp_cap : 4096;
        struct jwp_site *grown = realloc(jwp_sites, cap * sizeof(*grown));
        if (grown) {
            jwp_sites = grown;
            jwp_cap = cap;
        } else {
            keep = 0;
        }
    }
    if (keep) {
        jwp_sites[jwp_count++] = s;
    } else {
        jit_wx(1);
        jwp_patch(&s);
        jit_wx(0);
    }
    s32_unlock(&jwp_lock);
}

static void jwp_forget_thread(struct ithread *t)
{
    if (!jwp_state) return;
    s32_lock(&jwp_lock);
    for (size_t k = 0; k < jwp_count;) {
        if (jwp_sites[k].t == t) jwp_sites[k] = jwp_sites[--jwp_count];
        else ++k;
    }
    s32_unlock(&jwp_lock);
}

static void jwp_init(void)
{
    if (getenv("S32_JIT_CHECK_ALL")) return;
    size_t page = (size_t)getpagesize();
    jwp_shift = (unsigned)__builtin_ctzl(page);
    jwp_host = calloc((size_t)1 << (32 - jwp_shift), 1);
    jwp_state = jwp_host ? calloc((size_t)1 << 20, 1) : NULL;
    if (!jwp_state) return;
    gmem_code_hook = jwp_hook;
    gmem_code_hold = jwp_hold;
    gmem_faults_hook = jit_faults_handled;
}

static struct jjc_entry *jit_target(struct ithread *t, uint32_t eip) { return &t->jjc[(eip ^ (eip >> 10)) & ((1u << t->jjc_bits) - 1)]; }

static void jjc_widen(uint32_t *p, uint32_t count, uint32_t old, uint32_t now)
{
    uint32_t *first = NULL, *last = NULL, load = jjc_load();
    for (uint32_t *end = p + count; p + 1 < end; ++p) {
        if (p[0] != old || p[1] != load) continue;
        *p = now;
        if (!first) first = p;
        last = p;
    }
    if (first) sys_icache_invalidate(first, (size_t)((uint8_t *)(last + 1) - (uint8_t *)first));
}

/* The table grows where it is, four times as large, and the code that looks into it takes two more bits of the address.
   An entry stays or goes to where nothing was. */
static __attribute__((noinline)) void jjc_grow(struct ithread *t)
{
    unsigned bits = t->jjc_bits, size = 1u << bits;
    uint32_t old = jjc_index(6, bits), now = jjc_index(6, bits + 2);
    jit_wx(1);
    jjc_widen((uint32_t *)(void *)(t->jit_base + jit_stub_lookup), 8, jjc_index(1, bits), jjc_index(1, bits + 2));
    for (uint32_t k = 0; k < t->njrec; ++k) {
        const struct jmap *map = jmap_in(t, t->jrec[k]);
        jjc_widen(jmap_code(t, map), map->cold, old, now);
        jjc_widen(jmap_at(t, map, map->cold), (uint32_t)map->len - map->cold, old, now);
    }
    jit_wx(0);
    t->jjc_bits = bits + 2;
    t->jjc_filled = 0;
    for (unsigned k = 0; k < size; ++k) {
        struct jjc_entry e = t->jjc[k];
        if (!e.eip || e.eip == ~UINT64_C(0)) continue;
        t->jjc[k].eip = k ? 0 : ~UINT64_C(0);
        t->jjc[k].code = NULL;
        *jit_target(t, (uint32_t)e.eip) = e;
        ++t->jjc_filled;
    }
}

static void jit_target_is(struct ithread *t, uint32_t eip, void *code)
{
    struct jjc_entry *e = jit_target(t, eip);
    if (e->eip != eip && ++t->jjc_filled > 1u << (t->jjc_bits - 3) && t->jjc_bits < JJC_BITS_LAST) {
        jjc_grow(t);
        e = jit_target(t, eip);
    }
    e->eip = eip;
    e->code = code;
}

static void jit_reset(struct ithread *t)
{
    if (!t->jit_base) return;
    jwp_forget_thread(t);
    if (__atomic_load_n(&jit_solo, __ATOMIC_RELAXED) == t) {
        jit_solo_clear(t, t->jit_base, t->jit_top);
        jit_solo_clear(t, t->jit_site, t->jit_end);
    }
    t->jit_indexed = 0;
    t->jit_pos = t->jit_base + JIT_STUB_BYTES;
    t->jit_cold = t->jit_base + JIT_PIECE_HOT;
    t->jit_top = t->jit_base + JIT_PIECE;
    t->jit_site = t->jit_end;
    /* an empty target is all zero, which only address 0 would match; a new thread's table stays untouched memory */
    if (t->njrec) memset(t->jjc, 0, sizeof(*t->jjc) << t->jjc_bits);
    t->jjc[0].eip = ~UINT64_C(0);
    t->jjc_filled = 0;
    t->njrec = 0;
    t->jit_patch = NULL;
    t->jit_slot = NULL;
    t->jit_resume = 0;
    t->jit_stale_code = NULL;
    for (unsigned k = 0; k < JRAS_SIZE; ++k) {
        t->jras[k].eip = ~UINT64_C(0);
        t->jras[k].slot = NULL;
    }
}

static int jit_thread_setup(struct ithread *t)
{
    if (!jit_enabled) return 0;
    void *base = mmap(NULL, JIT_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, S32_VM(S32_VM_TRANSLATED), 0);
    if (base == MAP_FAILED) return 0;
    /* the indirect targets take the end of the arena, aligned to their size */
    size_t table = sizeof(*t->jjc) << JJC_BITS_LAST;
    t->arena_end = (uint8_t *)((uintptr_t)(t->arena_end - table) & ~(uintptr_t)(table - 1));
    t->jjc = (struct jjc_entry *)(void *)t->arena_end;
    t->jjc_bits = JJC_BITS_FIRST;
    t->jit_base = base;
    t->jit_end = t->jit_base + JIT_SIZE;
    jit_wx(1);
    jit_gen_stubs(t);
    jit_wx(0);
    sys_icache_invalidate(t->jit_base, JIT_STUB_BYTES);
    jit_unwind_register(t);
    jit_reset(t);
    jit_solo_begin(t);
    t->jit_on = 1;
    return 1;
}

static void jit_thread_free(struct ithread *t)
{
    jit_solo_end(t);
    jwp_forget_thread(t);
    if (t->jit_eh) {
        __deregister_frame(t->jit_fde[1]);
        __deregister_frame(t->jit_fde[0]);
        free(t->jit_eh);
        t->jit_eh = NULL;
    }
    if (t->jit_base) munmap(t->jit_base, JIT_SIZE);
    if (t->jjc && t->gen == 1)
        for (uint32_t k = 0; k < t->njrec; ++k) *jit_target(t, jmap_block(t, jmap_in(t, t->jrec[k]))->start) = (struct jjc_entry){0, NULL};
    free(t->jrec);
    free(t->jctx);
    t->jit_base = NULL;
    t->jjc = NULL;
    t->jrec = NULL;
}

static pthread_mutex_t reported_lock = PTHREAD_MUTEX_INITIALIZER; /* for what a memory report reads of another thread */

/* room for one more record */
static int jit_records(struct ithread *t)
{
    if (t->njrec < t->capjrec) return 1;
    uint32_t cap = t->capjrec ? 2 * t->capjrec : 256;
    if (s32_memory_reporting) pthread_mutex_lock(&reported_lock);
    uint32_t *r = realloc(t->jrec, cap * sizeof(*r));
    if (r) {
        t->jrec = r;
        t->capjrec = cap;
    }
    if (s32_memory_reporting) pthread_mutex_unlock(&reported_lock);
    return r != NULL;
}

static uintptr_t jit_split_pc(const struct ithread *t, uintptr_t pc);

/* the block a pc belongs to, and the map of the translation it is in */
static struct block *jit_block_at(struct ithread *t, uintptr_t pc, const struct jmap **at)
{
    uint32_t lo = 0, hi = t->njrec;
    uintptr_t off = pc - (uintptr_t)t->jit_base;
    int cold = off % JIT_PIECE >= JIT_PIECE_HOT;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        const struct jmap *m = jmap_in(t, t->jrec[mid]);
        if ((cold ? m->cold_code : m->code) <= off) lo = mid + 1;
        else hi = mid;
    }
    if (!lo) return NULL;
    *at = jmap_in(t, t->jrec[lo - 1]);
    return jmap_off(t, *at, pc) == ~0u ? NULL : jmap_block(t, *at);
}

/* The guest instruction a host pc in translated code belongs to, or 0. */
static uint32_t jit_pc_eip(struct ithread *t, uintptr_t pc)
{
    pc = jit_split_pc(t, pc);
    const struct jmap *map;
    struct block *b = jit_block_at(t, pc, &map);
    if (!b) return 0;
    struct jspot at;
    jmap_find(t, map, jmap_off(t, map, pc), &at, NULL);
    return at.eip;
}

/* Whether the guest registers are in x19-x26 rather than the register file at this pc. */
static int jit_regs_live(const struct ithread *t, uintptr_t pc)
{
    if (!t->jit_base || pc < (uintptr_t)t->jit_base || pc >= (uintptr_t)t->jit_end) return 0;
    uint32_t off = (uint32_t)(pc - (uintptr_t)t->jit_base);
    return !(off >= jit_cr_lo && off < jit_cr_hi);
}

enum { JIT_FAIL = 0, JIT_RETRY = 1 };

static int jlz_simple(const struct jdesc *d)
{
    if (!d) return 0;
    switch (d->kind) {
    case K_MOV4RR: case K_MOV4RI: case K_LEA: case K_MOVZB_RR: case K_MOVZW_RR: case K_MOVSB_RR: case K_MOVSW_RR:
    case K_CDQ: case K_CWDE: case K_MOV1RR: case K_MOV1RI: case K_NOT: case K_NEG_NF: case K_INCR_NF: case K_DECR_NF:
    case K_SHIFT_NF: case K_CMOVRR: case K_SETCC:
        return 1;
    default:
        return 0;
    }
}

/* flags that a program with a fault handler always stores, also at the end of a block */
static int jlz_kept(const struct jdesc *d)
{
    return d && (d->kind == K_SHIFT || d->kind == K_IMUL || d->kind == K_MUL1 || d->kind == K_GENERIC);
}

/* The translation relies on len bytes of static code at eip: a write to them drops it as one to its own bytes does. */
static void j_look(struct jctx *j, uint32_t eip, uint32_t len)
{
    if (eip < j->look_lo) j->look_lo = eip;
    if (eip + len - 1 > j->look_hi) j->look_hi = eip + len - 1;
}

/* the flags the code at eip reads before it writes them, from its static code pages; all of them when unsure */
static uint16_t jit_live_in(struct jctx *j, uint32_t eip, struct stack_look look, int depth)
{
    uint16_t live = 0, written = 0;
    for (unsigned count = 0; count < 16; ++count) {
        if (!j->look || eip >= STUB_BASE || !gmem_is_mapped(eip, 16) || !jwp_static(eip, 16)) break;
        struct insn in;
        if (interp_decode(eip, &in) <= 0) break;
        j_look(j, eip, 16);
        struct uop u;
        struct binfo bi;
        memset(&u, 0, sizeof(u));
        u.eip = eip;
        u.next = in.next;
        int kind = select_uop(&u, &bi, &in);
        if (u.fn == op_ret) u.cc = (uint8_t)stack_marked(&look);
        else stack_note(&look, &in);
        eip = in.next;
        if (kind == SEL_SKIP) continue;
        live |= (uint16_t)(bi.rd & ~written);
        written |= bi.wr;
        if ((written & F_ARITH) == F_ARITH) return live;
        if (kind != SEL_END) continue;
        if (flags_dead_after(&u, u.fn)) return live;
        if (depth < 2 && u.fn == op_jmp) return live | (uint16_t)(jit_live_in(j, u.br.target, look, depth + 1) & ~written);
        if (depth < 2 && bi.jcc)
            return live | (uint16_t)((jit_live_in(j, u.br.target, look, depth + 1) | jit_live_in(j, u.next, look, depth + 1)) & ~written);
        break;
    }
    return live | (uint16_t)(F_ARITH & ~written);
}

/* the flags live before each uop, and which producers' lazy stores nothing is expected to read */
static void jit_lz_plan(struct jctx *j, const struct block *b, unsigned n)
{
    uop_fn *last = n == 1 ? b->first : b->uops[n - 1].fn;
    const struct uop *lu = &b->uops[n - 1];
    const struct jdesc *ld = jd_find(last);
    unsigned lk = ld ? ld->kind : K_NONE;
    struct stack_look look = {0};
    struct insn in;
    for (uint32_t pc = b->start; pc - b->start < b->len && interp_decode(pc, &in) > 0; pc = in.next) stack_note(&look, &in);
    if (flags_dead_after(lu, last)) j->lout = 0;
    else if (lk == K_JCC || lk == K_FC || lk == K_FCOMIS || lk == K_JECXZ || lk == K_LOOP)
        j->lout = jit_live_in(j, lu->br.target, look, 0) | jit_live_in(j, lu->next, look, 0);
    else if (lk == K_JMP) j->lout = jit_live_in(j, lu->br.target, look, 0);
    else if (lk == K_EXIT) j->lout = jit_live_in(j, lu->next, look, 0);
    else j->lout = F_ARITH;
    uint16_t live = j->lout;
    for (unsigned k = n; k-- > 0;) {
        uint8_t code = b->uops[k].pad;
        live = (uint16_t)((live & ~wr_sets[code >> 4]) | rd_sets[code & 15]);
        j->lv[k] = live;
    }
    for (unsigned p = 0; p < n; ++p) {
        int skip = (p == n - 1 ? !j->lout : 1) && !(j->flags_seen && jlz_kept(jd_find(p ? b->uops[p].fn : b->first)));
        for (unsigned x = p + 1; x < n && skip; ++x) {
            if (!j->lv[x]) break;
            if (x == n - 1) {
                if (j->lout & ~wr_sets[b->uops[x].pad >> 4]) skip = 0;
                break;
            }
            const struct jdesc *d = jd_find(b->uops[x].fn);
            if (d && (d->kind == K_ALU || d->kind == K_TEST || d->kind == K_INCR || d->kind == K_DECR || d->kind == K_NEG)) break;
            if (!jlz_simple(d)) skip = 0;
        }
        j->lz_skip[p] = (uint8_t)skip;
    }
}

/* What uop v does for a plain load whose value the registers in *from depend on: DEP_YES, it is an ordered load from
   an address made from that value; DEP_GO, nothing (an ordered store waits for the load by itself), with *from
   brought up to date; DEP_NO, anything else. */
enum { DEP_NO, DEP_GO, DEP_YES };

static int j_dep_step(const struct uop *v, const struct jdesc *d, unsigned *from)
{
    unsigned ea = (v->bx < 8 ? 1u << v->bx : 0) | (v->ix < 8 ? 1u << v->ix : 0), dst = 1u << (v->d & 7), src = 1u << (v->s & 7);
    int hit = (*from & ea) ? DEP_YES : DEP_NO;
    if (!d) return DEP_NO;
    switch (d->kind) {
    case K_MOV4RM: case K_MOVZB_RM: case K_MOVZW_RM: case K_MOVSB_RM: case K_MOVSW_RM: case K_JMPM: case K_CALLM:
        return hit;
    case K_ALU: {
        unsigned form = d->c & 7;
        if (form == FM_MI || form == FM_MR || form == FM_RM) return hit;
        if (d->a == 7) return DEP_GO;
        if (d->b != 4 || d->a == 2 || d->a == 3) return DEP_NO;
        if (form == FM_RR && v->d == v->s) *from &= ~dst;
        else if (form == FM_RR && (*from & src)) *from |= dst;
        return DEP_GO;
    }
    case K_TEST: return d->c >= 2 ? hit : DEP_GO;
    case K_FC: {
        unsigned f = d->a;
        return (f < 10 ? f % 5 >= 2 : (f - 10) % 4 >= 2) ? hit : DEP_GO;
    }
    case K_MOV4MR: case K_MOV4MI: case K_MOV2MR: case K_MOV2MI: case K_MOV1MR: case K_MOV1MI: case K_JCC:
        return DEP_GO;
    case K_MOV4RI:
        *from &= ~dst;
        return DEP_GO;
    case K_MOV4RR:
        *from = (*from & src) ? *from | dst : *from & ~dst;
        return DEP_GO;
    case K_LEA:
        *from = hit == DEP_YES ? *from | dst : *from & ~dst;
        return DEP_GO;
    case K_SHIFT_NF:
        return DEP_GO;
    default:
        return DEP_NO;
    }
}

/* the same for the code at eip, which must be static */
static int j_dep_at(struct jctx *j, uint32_t eip, unsigned from)
{
    for (unsigned count = 0; count < 6; ++count) {
        if (!j->look || eip >= STUB_BASE || !gmem_is_mapped(eip, 16) || !jwp_static(eip, 16)) return 0;
        struct insn in;
        if (interp_decode(eip, &in) <= 0) return 0;
        j_look(j, eip, 16);
        struct uop u;
        struct binfo bi;
        memset(&u, 0, sizeof(u));
        u.eip = eip;
        u.next = in.next;
        int kind = select_uop(&u, &bi, &in);
        eip = in.next;
        if (kind == SEL_SKIP) continue;
        int r = j_dep_step(&u, jd_find(u.fn), &from);
        if (r != DEP_GO || kind == SEL_END) return r == DEP_YES;
    }
    return 0;
}

/* x86 keeps loads in order, which an acquire load gives. A load needs none when the next one is an acquire load from
   an address computed from its value: the address keeps those two in order, and the acquire everything after them. Past
   the end of the block that holds when it does for the code each way goes to; a way it does not hold for, when that is
   the way out of a loop or of a jump table's range check, gets a load barrier instead. */
static void j_dep_plan(struct jctx *j, const struct block *b, unsigned n)
{
    memset(j->ld_plain, 0, sizeof(j->ld_plain));
    j->dep_exit = 0;
    if (!jit_order || !jit_fold) return;
    for (unsigned p = 0; p + 1 < n; ++p) {
        const struct jdesc *d = jd_find(p ? b->uops[p].fn : b->first);
        if (!d || (d->kind != K_MOV4RM && d->kind != K_MOVZB_RM && d->kind != K_MOVZW_RM && d->kind != K_MOVSB_RM && d->kind != K_MOVSW_RM)) continue;
        unsigned from = 1u << b->uops[p].d, x = p + 1;
        int r = DEP_GO;
        for (; x < n && r == DEP_GO; ++x) r = j_dep_step(&b->uops[x], jd_find(b->uops[x].fn), &from);
        if (r == DEP_GO) {
            const struct uop *lu = &b->uops[n - 1];
            const struct jdesc *ld = jd_find(lu->fn);
            if (ld->kind != K_FC && ld->kind != K_JCC) break;
            unsigned cc = ld->b;
            int taken = j_dep_at(j, lu->br.target, from), fall = j_dep_at(j, lu->next, from);
            if (taken && fall) r = DEP_YES;
            else if (fall && (cc == 3 || cc == 7)) r = DEP_YES, j->dep_exit = 1;
            else if (taken && (cc == 2 || cc == 6)) r = DEP_YES, j->dep_exit = 2;
            else if (taken && lu->br.target <= b->start && b->start - lu->br.target < 256) r = DEP_YES, j->dep_exit = 2;
        }
        j->ld_plain[p] = r == DEP_YES;
    }
}

/* Whether the instruction at eip is a direct call (call rel32, or call *[cell]) that reaches a bridge that is not a
   leaf, through an import stub (jmp rel32 or jmp *[cell]) or straight. */
static int jit_calls_bridge(uint32_t eip)
{
    if (eip < 0x1000 || !gmem_is_mapped(eip, 6)) return 0;
    const uint8_t *p = g2code(eip);
    uint32_t target;
    if (p[0] == 0xe8) {
        int32_t rel;
        memcpy(&rel, p + 1, 4);
        target = eip + 5 + (uint32_t)rel;
    } else if (p[0] == 0xff && p[1] == 0x15) {
        uint32_t cell;
        memcpy(&cell, p + 2, 4);
        if (!gmem_is_mapped(cell, 4)) return 0;
        target = mr32(cell);
    } else {
        return 0;
    }
    if (target < STUB_BASE) {
        if (!gmem_is_mapped(target, 6)) return 0;
        const uint8_t *q = g2code(target);
        if (q[0] == 0xe9) {
            int32_t rel;
            memcpy(&rel, q + 1, 4);
            target = target + 5 + (uint32_t)rel;
        } else if (q[0] == 0xff && q[1] == 0x25) {
            uint32_t cell;
            memcpy(&cell, q + 2, 4);
            if (!gmem_is_mapped(cell, 4)) return 0;
            target = mr32(cell);
        } else {
            return 0;
        }
    }
    if (!jit_is_stub(target) || stub_patched(target)) return 0;
    uint32_t id = (target - STUB_BASE) / STUB_SIZE;
    return !bridge_leaf(id) && !bridge_wide_leaf(id);
}

/* A block that ends in a call to a bridge, or that one returns to: the glue runs the bridge with FPCR zero, so
   g-mode code there would write FPCR again (about 8.5 ns a write) where default-mode code needs nothing. */
static int jit_by_bridge(const struct block *b)
{
    const struct uop *lu = &b->uops[b->nuop - 1];
    if ((lu->fn == op_call || lu->fn == op_callm) && jit_calls_bridge(lu->eip)) return 1;
    if ((lu->fn == op_call || lu->fn == op_callm || lu->fn == op_callr) &&
        __atomic_load_n(BRIDGE_RETURN(lu->next), __ATOMIC_RELAXED) == lu->next) return 1;
    if (__atomic_load_n(BRIDGE_RETURN(b->start), __ATOMIC_RELAXED) == b->start) return 1;
    return b->start >= 6 && (jit_calls_bridge(b->start - 5) || jit_calls_bridge(b->start - 6));
}

static void jit_solo_clear_block(struct ithread *t, const struct jctx *j, size_t size)
{
    jit_solo_clear(t, (uint8_t *)j->base, (uint8_t *)j->base + size);
    jit_solo_clear(t, (uint8_t *)j->cold_base, (uint8_t *)j->cold_base + size);
}

/* A translation has copies of the uops that it hands to the interpreter, so of a translated block's only the first one's
   handler, op_jit_enter, is kept. For another translation the block is decoded again, which can give other uops for the
   same code: moves are no longer fused with loads once the program handles faults. */
enum { JIT_KEPT = 8 };
_Static_assert(!offsetof(struct uop, fn) && sizeof(uop_fn *) == JIT_KEPT, "the handler is kept");

static struct block *jit_uops(struct ithread *t, struct jctx *j, struct block *b)
{
    struct block *w = (struct block *)(void *)j->work;
    if (!b->spent) return memcpy(w, b, sizeof(*b) + b->nuop * sizeof(struct uop));
    if (gmem_page_prot(b->start) > 0 && block_ok(b, code_base(b->start))) {
        uint32_t eip = t->cpu.insn_eip, len = b->len;
        unsigned n = block_decode(t, b->start, w->uops, &len);
        t->cpu.insn_eip = eip;
        if (len == b->len && block_ok(b, code_base(b->start))) {
            b->first = w->uops[0].fn;
            b->nuop = (uint8_t)n;
            return memcpy(w, b, sizeof(*b));
        }
    }
    __atomic_store_n(&b->wp_dead, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void jit_uops_back(struct block *b, const struct block *w)
{
    memcpy(b->uops, w->uops, b->nuop * sizeof(struct uop));
    b->spent = 0;
}

/* Translates block b; returns its code, or JIT_FAIL / JIT_RETRY (the arena was reset) cast to a pointer. */
static void *jit_compile_with(struct ithread *t, struct block *b, struct jctx *j)
{
    struct block *w = jit_uops(t, j, b);
    if (!w) return (void *)(uintptr_t)JIT_FAIL;
    unsigned n = b->nuop, fx_uops = 0;
    for (unsigned k = 0; k < n; ++k) {
        uop_fn *fn = k ? w->uops[k].fn : b->first;
        fx_uops += fn == op_x87 || (fn == op_sse && fx_is_mmx(&w->uops[k].in));
    }
    if (b->nsnap + 16 > JIT_MAX_LITS) return (void *)(uintptr_t)JIT_FAIL;
    if (!t->jit_rz && fx_uops && fx_chops(t->fx_seen.cw) && fx_rounds(w)) {
        t->jit_rz = 1;
        arena_reset(t);
        return (void *)(uintptr_t)JIT_RETRY;
    }
    if (!t->flags_kept && __atomic_load_n(&fault_taken, __ATOMIC_ACQUIRE)) {
        t->flags_kept = 1;
        arena_reset(t);
        return (void *)(uintptr_t)JIT_RETRY;
    }
    size_t code_need = 384 * (size_t)n + 512 * (size_t)fx_uops + 2560 + 16 * (size_t)b->nsnap + 8 * JIT_MAX_LITS;
    size_t data_need = 2 * sizeof(struct uop) * (size_t)n + 16 * (size_t)n + sizeof(struct jmap) + JSPOT_MOST * ((size_t)n + 8) + 320 +
                       (fx_uops ? sizeof(struct jfxmap) + sizeof(((struct jfxmap *)0)->e[0]) * ((size_t)n + 8) : 0);
    size_t kept = JIT_SITE_BYTES * ((size_t)t->jit_indexed + 3 * (size_t)n);
    uint8_t *piece = t->jit_top - JIT_PIECE;
    int next = (size_t)(piece + JIT_PIECE_HOT - t->jit_pos) < code_need || (size_t)(t->jit_top - t->jit_cold) < code_need;
    if ((size_t)(t->jit_site - t->jit_top) < kept + (next ? JIT_PIECE : 0) || (size_t)(t->arena_end - t->arena_pos) < data_need) {
        arena_reset(t);
        return (void *)(uintptr_t)JIT_RETRY;
    }
    if (next) {
        t->jit_pos = t->jit_top;
        t->jit_cold = t->jit_top + JIT_PIECE_HOT;
        t->jit_top += JIT_PIECE;
    }
    int in_place = !b->spent && !jit_threshold && t->arena_pos == (uint8_t *)(b->uops + n);
    uint8_t *data = in_place ? (uint8_t *)b->uops + JIT_KEPT : t->arena_pos;
    if (in_place) b->spent = 1;
    uint32_t check_xmm = 0;
    uint32_t *adr_at = NULL;
    uint64_t *pool = NULL;
    int hoist_mx = 0, hoist_fcw = 0, fx_ask = (b->jfx & JFX_ASK) != 0, wide = 0;
    uint8_t pins[JBC_COUNT];
    int g0 = jit_mxg && ((!jit_glazy && !jit_by_bridge(w)) || (b->jmx & JMX_G) ||
                        ((t->cpu.mxcsr & 0xe040u) && jit_mx_known(t->cpu.mxcsr)));
    int wp = jwp_state && jwp_static(b->start, b->len);
    uint32_t *wp_stale = NULL, *wp_stale0 = NULL;
    j->wp = wp;
    j->look = wp;
    j->look_gen = __atomic_load_n(&jwp_gen, __ATOMIC_ACQUIRE);
    j->look_lo = b->start;
    j->look_hi = b->start + b->len - 1;
    j->flags_seen = t->flags_kept;
    unsigned arriving = t->jit_patch ? (unsigned)((uintptr_t)t->jit_patch >> JIT_SITE_FULL) : 0;
    int poly = wp && fx_uops && !fx_ask && (b->jfx & JFX_POLY);
    uint32_t *miss = NULL;
    if (poly) b->jwide = arriving = 0;
    if (wp) pv_function(b->start);
    jit_lz_plan(j, w, n);
    j_dep_plan(j, w, n);
    jit_wx(1);
    for (int pass = 0;; ++pass) {
        j->t = t;
        j->b = w;
        j->base = (uint32_t *)(void *)t->jit_pos;
        j->p = j->base;
        j->cold_base = (uint32_t *)(void *)t->jit_cold;
        j->limit = (uint32_t *)(void *)((uint8_t *)j->base + code_need - 8 * JIT_MAX_LITS - 64);
        j->data = data;
        j->data_end = t->arena_end;
        j->fail = 0;
        j->fk = FK_UNKNOWN;
        j->fsz = 4;
        j->fres.id = 0;
        j->from = 0;
        j->nzcv = 0;
        j->nlit = 0;
        j->nlfix = 0;
        j->nex = 0;
        j->ncold = 0;
        j->nfb = 0;
        j->mx_ok = 0;
        j->fcw_ok = 0;
        j->gmode = g0;
        j->solo = __atomic_load_n(&jit_solo, __ATOMIC_RELAXED) == t;
        if (j->solo) jit_solo_clear_block(t, j, code_need);
        j->fps = JFP_UNK;
        j->fpz_used = 0;
        j->loop = pass == 1;
        j->indexed = 0;
        j->self_loop = 0;
        j->in_cold = 0;
        j->stores = 0;
        j->calls = 0;
        j->leaf_stub = 0;
        j->need = j->hi_set = 0;
        j->mx_used = 0;
        j->mx_ops = 0;
        j->fcw_used = 0;
        j->fail_fn = NULL;
        j->lz_cur = -1;
        j->lz_emit = 1;
        j->lz_redo = 0;
        j->merged = 0;
        jx_entry(j);
        memset(j->xwide, 0, sizeof(j->xwide));
        memset(j->xz, 0, sizeof(j->xz));
        j->vn_next = 0;
        j->vn[8].id = j->vn[8].off = 0;
        j_bc_clear(j);
        memset(j->bc_used, 0, sizeof(j->bc_used));
        memset(j->bc_uop, 0, sizeof(j->bc_uop));
        j->bc_clock = 0;
        if (!j->loop) {
            j->nkc = j->nkb = 0;
            j->bc_pin = j->bc_pin_regs = 0;
        }
        j->nspot = 0;
        fx_begin(j, fx_uops ? (struct jfxmap *)(void *)j->fxwork : NULL, n + 8, fx_ask);
        j->fx_poly = poly && !fx_ask;
        if (j->fx_poly) {
            jw(j, 0xD503201Fu);
            j->uop_index = 0;
            fx_know(j, JCOLD_FX);
        }
        if (j->loop) {
            for (unsigned r = 0; r < 8; ++r)
                if (j->xs_loop[r] == XS_FULL_DIRTY) jx_load_hi(j, r);
            memcpy(j->xs, j->xs_loop, sizeof(j->xs));
            fx_enter_loop(j);
            j_pin_load(j, pins);
        }
        wide = !j->loop && b->jwide;
        for (unsigned r = 0; r < 8 && wide; ++r) {
            if (!(b->jwide >> r & 1)) continue;
            jx_load_hi(j, r);
            j->xs[r] = XS_FULL_HI;
        }
        j->bc_scratch = j->bc_need = j->gwrites = j->hot_calls = 0;
        j->loop_head = j->p;
        fx_note(j);
        check_xmm = jx_held(j);

        /* the guest bytes must still match the block's snapshot */
        uint32_t *stale_branch = NULL;
        adr_at = NULL;
        if (!wp) {
            const uint64_t *snap = (const uint64_t *)(const void *)b - 1;
            adr_at = j->p;
            jw(j, a_adr(0, 16));
            j->lit[j->nlit++] = (uint64_t)(uintptr_t)g2h(b->start);
            for (unsigned k = 1; k < b->nsnap; ++k) j->lit[j->nlit++] = snap[-(int)k];
            j->lit[j->nlit++] = snap[0];
            jw(j, a_ldst(3, 1, 0, 16, 0));
            unsigned words = b->nsnap, k = 0;
            int first_cmp = 1;
            while (k + 1 < words) {
                if (k + 2 < words && 8 * (k + 2) <= 504) {
                    jw(j, a_ldp(1, 1, 1, 3, 16, (int)(8 * (k + 1))));
                    jw(j, a_ldp(1, 1, 2, 4, 0, (int)(8 * k)));
                    jw(j, first_cmp ? a_addr(1, AS_SUBS, JZR, 1, 2, 0, 0) : a_ccmp(1, 1, 2, 0, CEQ));
                    jw(j, a_ccmp(1, 3, 4, 0, CEQ));
                    k += 2;
                } else {
                    jw(j, a_ldst(3, 1, 1, 16, 8 * (k + 1)));
                    jw(j, a_ldst(3, 1, 2, 0, 8 * k));
                    jw(j, first_cmp ? a_addr(1, AS_SUBS, JZR, 1, 2, 0, 0) : a_ccmp(1, 1, 2, 0, CEQ));
                    k += 1;
                }
                first_cmp = 0;
            }
            jw(j, a_ldst(3, 1, 1, 16, 8 * words));
            if (b->toff >= 0 && (b->toff & 7) == 0) {
                jw(j, a_ldst(3, 1, 2, 0, (unsigned)b->toff));
            } else if (b->toff >= -256 && b->toff < 256) {
                jw(j, a_ldur(3, 1, 2, 0, b->toff));
            } else {
                jw(j, a_addi(1, AS_ADD, 3, 0, (unsigned)b->toff, 0));
                jw(j, a_ldst(3, 1, 2, 3, 0));
            }
            if (b->tmask != ~UINT64_C(0)) {
                unsigned mi = jlit(j, b->tmask);
                jw(j, a_ldst(3, 1, 3, 16, 8 * mi));
                jw(j, a_logr(1, LG_AND, 0, 2, 2, 3, 0, 0));
            }
            jw(j, first_cmp ? a_addr(1, AS_SUBS, JZR, 1, 2, 0, 0) : a_ccmp(1, 1, 2, 0, CEQ));
            stale_branch = j->p;
            jw(j, a_bcond(0, CNE));
        }
        if (j->loop) {
            j->uop_index = 0;
            if (hoist_mx) j_mxcheck(j);
            if (hoist_fcw) j_fcwcheck(j);
        }
        j->post_check = j->p;

        for (unsigned k = 0; k < n && !j->fail; ++k) {
            struct uop *u = &w->uops[k];
            uop_fn *fn = k == 0 ? b->first : u->fn;
            int last = k == n - 1;
            j->uop_index = k;
            j_map(j, u->eip);
            const struct jdesc *d = jd_find(fn);
            int is_term = d && d->kind >= K_JMP && d->kind <= K_FCOMIS;
            if (is_term != last) {
                j->fail = 1;
                j->fail_fn = fn;
                break;
            }
            if (last) {
                memcpy(j->xs_end, j->xs, sizeof(j->xs));
                j->fx_end = j->fx;
                if (!j->loop) jx_exit(j);
                if (j->lout & ~wr_sets[u->pad >> 4]) j_lz_use(j);
            }
            if (!d || (d->kind > K_FCOMIS && d->kind != K_X87 && d->kind != K_XFREE && (d->kind < K_XMOVRR || d->kind > K_XLOGIC)))
                memset(j->xz, 0, sizeof(j->xz));
            if (d && j_uop(j, u, fn, d)) {
                k += j->merged;
                j->merged = 0;
                continue;
            }
            if (last) {
                j->fail = 1;
                j->fail_fn = fn;
                break;
            }
            memset(j->xz, 0, sizeof(j->xz));
            j_fallback(j, u, fn, 0);
        }

        j->cold_off = (uint32_t)(j->p - j->base);
        j->in_cold = 1;
        j->p = j->cold_base;
        j->limit = (uint32_t *)(void *)((uint8_t *)j->cold_base + code_need - 8 * JIT_MAX_LITS - 64);
        for (unsigned k = 0; k < j->ncold && !j->fail; ++k) {
            struct jcold *cd = &j->cold[k];
            if (!cd->nsite) continue;
            uint32_t *start = j->p;
            for (unsigned s2 = 0; s2 < cd->nsite; ++s2)
                *cd->site[s2] = a_bcond(jdist(cd->site[s2], start), *cd->site[s2] & 15u);
            if (!k && j->fx_poly) {
                miss = start;
                if (t->fx_chain) {
                    jw(j, a_b(jdist(j->p, jmap_code(t, t->fx_chain) + 1)));
                    continue;
                }
            }
            memcpy(j->xs, cd->xs_at, sizeof(j->xs));
            j->fx = cd->fx_at;
            jx_flush_all(j);
            if (cd->term == 3) {
                jx_exit(j);
                j_count(j, cd->u->fn, JSTAT_RESUME, cd->u->eip);
                if (cd->mx >= JCOLD_FX) {
                    j_ldlit(j, 2, (uint64_t)(uintptr_t)b | cd->mx);
                    jw(j, a_ldst(3, 0, 2, JX, OFS(jit_fxblock)));
                    if (cd->mx >= JCOLD_FXLOOP) {
                        j_mov32(j, 0, b->start);
                        jw(j, a_adr(jdist(j->p, j->base), 1));
                        jw(j, a_b(jdist(j->p, t->jit_base + jit_stub_stale)));
                        continue;
                    }
                } else if (cd->mx && jit_mxg) {
                    j_ldlit(j, 2, (uint64_t)(uintptr_t)b);
                    jw(j, a_ldst(3, 0, 2, JX, OFS(jit_mxblock)));
                }
                jw(j, a_ldst(3, 0, JX, JX, OFS(jit_resume)));
                /* not its eip, which leaves out the move that a uop may have taken in */
                j_mov32(j, 0, cd->u == w->uops ? b->start : cd->u[-1].next);
                jw(j, a_b(jdist(j->p, t->jit_base + jit_stub_indirect)));
                continue;
            }
            if (cd->mx == JCOLD_NAN && jit_ah) {
                j_ldlit(j, 2, (uint64_t)(uintptr_t)b);
                jw(j, a_ldst(3, 0, 2, JX, OFS(jit_mxblock)));
            }
            if (cd->resume) fx_cold_before(j, &cd->fx_at, &cd->fx_after);
            j_fallback(j, cd->u, cd->fn, cd->term);
            if (cd->term == 2) {
                jw(j, a_addi(0, AS_SUBS, JZR, 0, 1, 0));
                uint32_t *b1 = j->p;
                jw(j, a_bcond(0, CEQ));
                j_dep_goto(j, 2, cd->u->next);
                *b1 = a_bcond(jdist(b1, j->p), CEQ);
                j_dep_goto(j, 1, cd->u->br.target);
            } else if (cd->resume) {
                if (cd->fps_after == JFP_G) j_fpg_emit(j, ~0u);
                else if (cd->fps_after == JFP_RZ) j_fprz_emit(j);
                fx_cold_after(j, &cd->fx_at, &cd->fx_after);
                if (cd->fix) j_nzcv_from_fcomi(j);
                jx_load(j, cd->xs_after);
                for (unsigned r = 0; r < 8; ++r)
                    if (cd->xs_after[r] == XS_LO || cd->xs_after[r] == XS_LO_DIRTY) jw(j, a_vldst(3, 1, XV(r), JX, XOFS(r)));
                for (unsigned h = 0; h < JBC_COUNT; ++h)
                    if (cd->bc_after[h].on) j_bc_make(j, h, cd->bc_after[h]);
                j_pin_values(j);
                jw(j, a_b(jdist(j->p, cd->resume)));
            } else {
                j->fail = 1;
            }
        }

        uint32_t *stale = j->p;
        if (j->loop) {
            memcpy(j->xs, j->xs_loop, sizeof(j->xs));
            jx_flush_all(j);
            j->fx = j->fx_loop;
            fx_sync(j);
        }
        j_mov32(j, 0, b->start);
        jw(j, a_adr(jdist(j->p, wide ? j->loop_head : j->base), 1));
        jw(j, a_b(jdist(j->p, t->jit_base + jit_stub_stale)));
        if (!j->fail && stale_branch) *stale_branch = a_bcond(jdist(stale_branch, stale), CNE);
        wp_stale = wp_stale0 = stale;
        if (j->loop || wide) {
            wp_stale0 = j->p;
            j_mov32(j, 0, b->start);
            jw(j, a_adr(jdist(j->p, j->base), 1));
            jw(j, a_b(jdist(j->p, t->jit_base + jit_stub_stale)));
        }

        for (unsigned k = 0; k < j->nex && !j->fail; ++k) {
            uint32_t *site = j->ex[k].site;
            *site = a_retarget(*site, jdist(site, j->p));
            if (j->ex[k].code) {
                jw(j, a_b(jdist(j->p, j->ex[k].code)));
                continue;
            }
            j_mov32(j, 0, j->ex[k].target);
            jw(j, a_adr(jdist(j->p, site), 1));
            if (j->ex[k].full) jw(j, a_movw(1, A_MOVK, 1, j->ex[k].full, JIT_SITE_FULL / 16));
            jw(j, a_b(jdist(j->p, t->jit_base + jit_stub_direct)));
        }

        if (((uintptr_t)j->p & 7) && j->p < j->limit + 16) *j->p++ = 0xD503201Fu;
        pool = (uint64_t *)(void *)j->p;
        if ((uint8_t *)(pool + j->nlit) > (uint8_t *)j->cold_base + code_need) j->fail = 1;
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (j->solo && __atomic_load_n(&jit_solo, __ATOMIC_RELAXED) != t) {
            --pass;
            continue;
        }
        if (j->lz_redo && !j->fail) {
            JSTAT_EV(14);
            --pass;
            continue;
        }
        if (g0 && !j->self_loop && j->mx_used && j->mx_ops <= 1 && !(b->jmx & JMX_G) && !(t->cpu.mxcsr & 0xe040u)) {
            g0 = 0;
            pass = -1;
            continue;
        }
        if (wide && j->self_loop) {
            b->jwide = 0;
            pass = -1;
            continue;
        }
        if (pass == 0 && !j->fail && j->self_loop) {
            int cached = 0;
            for (unsigned r = 0; r < 8; ++r) {
                uint8_t st = j->xs_end[r];
                j->xs_loop[r] = (st >= XS_FULL || j->xwide[r]) ? XS_FULL_DIRTY : XS_LO_DIRTY;
                cached |= st != XS_NONE;
            }
            hoist_mx = j->mx_used && !j->stores && !j->calls && !(j->gmode && j->fpz_used);
            hoist_fcw = j->fcw_used && !j->stores && !j->calls;
            fx_plan_loop(j);
            if (j_pin_plan(j, pins) || cached || hoist_mx || hoist_fcw || fx_holds(&j->fx_loop)) continue;
        }
        if (pass == 1 && j->fail) continue;
        if (!j->fail && !j->self_loop && !b->jwide && (j->need & arriving)) {
            b->jwide = j->need & (uint8_t)arriving;
            pass = -1;
            continue;
        }
        if (j->fail && fx_uops && !fx_ask) {
            fx_ask = 1;
            pass = -1;
            continue;
        }
        break;
    }
    if (j->fail) {
        jit_wx(0);
        if (j->solo) jit_solo_clear_block(t, j, code_need);
        if (in_place) jit_uops_back(b, w);
        if (jstats) b->jstat = jstat_slot(j->fail_fn, JSTAT_INTERP | jstat_key(&w->uops[n - 1], j->fail_fn), b->start);
        return (void *)(uintptr_t)JIT_FAIL;
    }
    if (g0) b->jmx |= JMX_G;
    if (j->gmode) JSTAT_EV(12);
    if (wide) JSTAT_EV(16);
    for (unsigned k = 0; k < j->nlit; ++k) pool[k] = j->lit[k];
    if (adr_at) *adr_at = a_adr(jdist(adr_at, pool), 16);
    for (unsigned k = 0; k < j->nlfix; ++k) {
        uint32_t *at = j->lfix[k].at;
        int32_t dist = jdist(at, pool + j->lfix[k].idx);
        if (j->lfix[k].adr == 3) *at = 0x5C000000u | ((uint32_t)(dist >> 2) & 0x7ffffu) << 5 | (*at & 31u);
        else if (j->lfix[k].adr == 2) *at = 0x9C000000u | ((uint32_t)(dist >> 2) & 0x7ffffu) << 5 | (*at & 31u);
        else *at = a_ldrlit(1, dist, *at & 31u);
    }
    uint8_t *end = (uint8_t *)(pool + j->nlit);
    jit_wx(0);
    sys_icache_invalidate(j->base, 4 * j->cold_off);
    sys_icache_invalidate(j->cold_base, (size_t)(end - (uint8_t *)j->cold_base));

    struct jfxmap *fx = NULL;
    size_t fx_size = sizeof(*fx) + ((struct jfxmap *)(void *)j->fxwork)->n * sizeof(fx->e[0]);
    if (fx_uops && (fx = jdata(j, fx_size))) memcpy(fx, j->fxwork, fx_size);
    struct jmap *map = (struct jmap *)(void *)(((uintptr_t)j->data + 3) & ~(uintptr_t)3);
    if (j->fail || (size_t)(j->data_end - (uint8_t *)map) < sizeof(*map) + JSPOT_MOST * j->nspot || !jit_records(t)) {
        if (in_place) jit_uops_back(b, w);
        return (void *)(uintptr_t)JIT_FAIL;
    }
#define JOFF(at) ((uint16_t)(j->cold_off + ((at) - j->cold_base)))
    *map = (struct jmap){
        .code = (uint32_t)((uint8_t *)j->base - t->jit_base),
        .cold_code = (uint32_t)((uint8_t *)j->cold_base - t->jit_base),
        .block = arena_at(t, b),
        .fx = arena_at(t, fx),
        .len = JOFF((uint32_t *)(void *)end),
        .cold = (uint16_t)j->cold_off,
        .entry = (uint16_t)(j->loop_head - j->base),
        .post = (uint16_t)(j->post_check != j->loop_head ? j->post_check - j->base : 0),
        .stale = {JOFF(wp_stale0), JOFF(wp_stale)},
        .miss = j->fx_poly ? JOFF(miss) : 0,
        .check_xmm = (uint16_t)check_xmm,
        .wide = wide ? b->jwide : 0,
        .tries = j->fx_poly ? JIT_WIDE_TRIES : (unsigned)wide & 127u,
        .poly = j->fx_poly != 0,
        .n = (uint8_t)j->nspot,
    };
#undef JOFF
    map->need = j->self_loop ? 0 : j->need | map->wide;
    j->data = jmap_pack(map->spots, j->spot, j->nspot, (struct jspot){0, map->check_xmm, b->start});
    t->jrec[t->njrec] = arena_at(t, map);
    __atomic_store_n(&t->njrec, t->njrec + 1, __ATOMIC_RELEASE);
    b->jmap = map;
    b->jit = j->base;
    if (jstats_on) {
        __atomic_fetch_add(&jstats_ev[9], 4 * (uint64_t)map->len, __ATOMIC_RELAXED);
        __atomic_fetch_add(&jstats_ev[10], (uint64_t)(j->data - t->arena_pos), __ATOMIC_RELAXED);
        if ((size_t)(t->jit_site - t->jit_top) < kept + JIT_PIECE) __atomic_fetch_add(&jstats_ev[11], 1, __ATOMIC_RELAXED);
    }
    t->jit_pos = (uint8_t *)(j->base + map->cold);
    t->jit_cold = end;
    t->jit_indexed += j->indexed;
    b->jindexed = j->indexed != 0;
    t->arena_pos = j->data;
    b->uops[0].fn = op_jit_enter;
    if (wp || j->leaf_stub) {
        if (wp) jwp_register(t, map, j->look_lo, j->look_hi, j->look_gen, 0);
        if (j->leaf_stub) jwp_register(t, map, j->leaf_stub, j->leaf_stub + STUB_SIZE - 1, 0, j->leaf_stub);
    }
    if (jit_map) {
        pthread_mutex_lock(&jit_dump_lock);
        fprintf(jit_map, "%p %u %08x %u\n%p %u %08x %u\n", b->jit, 4u * map->cold, b->start, b->len, (void *)j->cold_base,
                4u * (map->len - map->cold), b->start, b->len);
        fflush(jit_map);
        pthread_mutex_unlock(&jit_dump_lock);
    }
    if (jit_dump && (!jit_dump_eip || (jit_dump_eip >= b->start && jit_dump_eip < b->start + b->len))) {
        pthread_mutex_lock(&jit_dump_lock);
        fprintf(jit_dump, "block %08x len %u uops %u code %p cold %p size %u\n  guest ", b->start, b->len, n, b->jit,
                (void *)j->cold_base, 4u * map->len);
        for (uint32_t k = 0; k < b->len; ++k) fprintf(jit_dump, "%02x", g2code(b->start)[k]);
        fprintf(jit_dump, "\n  fallback");
        for (unsigned k = 0; k < j->nfb; ++k) fprintf(jit_dump, " %p@%08x", (void *)j->fb[k], j->fbeip[k]);
        fprintf(jit_dump, "\n  map");
        for (struct jwalk at = jmap_walk(t, map); jmap_next(&at);) fprintf(jit_dump, " %x:%08x", 4u * at.at.off, at.at.eip);
        fprintf(jit_dump, "\n  host ");
        for (uint32_t k = 0; k < 4u * map->len; ++k) fprintf(jit_dump, "%02x", ((const uint8_t *)jmap_at(t, map, k / 4))[k % 4]);
        fprintf(jit_dump, "\n");
        fflush(jit_dump);
        pthread_mutex_unlock(&jit_dump_lock);
    }
    return b->jit;
}

static struct jctx *jctx_spare[4];

static void *jit_compile_block(struct ithread *t, struct block *b)
{
    for (unsigned k = 0; k < 4 && !t->jctx; ++k) t->jctx = __atomic_exchange_n(&jctx_spare[k], NULL, __ATOMIC_ACQUIRE);
    if (!t->jctx && !(t->jctx = calloc(1, sizeof(*t->jctx)))) return (void *)(uintptr_t)JIT_FAIL;
    void *code = jit_compile_with(t, b, t->jctx);
    for (unsigned k = 0; k < 4 && t->jctx; ++k) {
        struct jctx *none = NULL;
        if (__atomic_compare_exchange_n(&jctx_spare[k], &none, t->jctx, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) t->jctx = NULL;
    }
    free(t->jctx);
    t->jctx = NULL;
    return code;
}

static void *jit_compile(struct ithread *t, struct block *b)
{
    if (__builtin_expect(!jcost, 1)) return jit_compile_block(t, b);
    uint64_t began = mach_absolute_time();
    void *code = jit_compile_block(t, b);
    int done = (uintptr_t)code != JIT_FAIL && (uintptr_t)code != JIT_RETRY;
    uint8_t bit = (uint8_t)(1u << (b->start & 7)), had = __atomic_fetch_or(&jcost[b->start >> 3], bit, __ATOMIC_RELAXED);
    jcost_add(had & bit ? JCOST_AGAIN : JCOST_FIRST, began, done ? 4 * (uint64_t)b->jmap->len : 0);
    return code;
}

/* the entries of the older translations branch to the new one's, none of them by way of another */
static void jit_replace(struct ithread *t, struct block *b, const struct jmap *map)
{
    b->jmap->older = arena_at(t, map);
    for (; map; map = jmap_in(t, map->older)) {
        jit_replace_code(jmap_code(t, map), b->jit);
        if (map->wide) jit_replace_code(jmap_code(t, map) + map->entry, b->jit);
    }
}

/* A block whose SSE code keeps meeting a non-default MXCSR is translated again in g-mode; the old entry
   branches to the new code. */
static void jit_mx_retranslate(struct ithread *t, struct block *b)
{
    if ((b->jmx & (JMX_G | JMX_TRIED)) || !b->jit || !jit_mx_known(t->cpu.mxcsr)) return;
    if ((++b->jmx & JMX_COUNT) < JMX_RETRANSLATE) return;
    struct jmap *map = b->jmap;
    if (map->fx) t->fx_seen = jmap_fx(t, map)->entry;
    else fx_see(t);
    if (map->poly) b->jfx &= (uint8_t)~(JFX_POLY | JFX_COUNT);
    b->jmx = JMX_G;
    void *code = jit_compile(t, b);
    if (code == (void *)(uintptr_t)JIT_RETRY) return;
    if (!code) {
        b->jmx = JMX_TRIED;
        b->jmap = map;
        return;
    }
    JSTAT_EV(13);
    jit_replace(t, b, map);
    struct jjc_entry *e = jit_target(t, b->start);
    if (e->eip == b->start) e->code = code;
}

/* A version of b for one more state of the x87 stack and the control word. Each starts with a nop, which becomes a branch
   to the newest one, and a check of the state; for another state it goes on to the check of the version before it. */
static void *jit_fx_version(struct ithread *t, struct block *b, const struct jmap *before, struct fx_entry state)
{
    t->fx_seen = state;
    t->fx_chain = before;
    void *code = jit_compile(t, b);
    t->fx_chain = NULL;
    return code;
}

/* A block that found the x87 stack or the control word not as they were when it was translated gets a version for what
   it found, and after a few of these one with the stack in memory, for all others. Entered at its loop, it left through
   jit_stub_stale, and the dispatcher sends the old entry to b->jit. */
static void jit_fx_retranslate(struct ithread *t, struct block *b, unsigned why, struct fx_entry seen)
{
    enum { NEVER = JFX_ASK | JFX_NOLOOP };
    if (!b->jit || ((b->jfx & NEVER) == NEVER && !b->jmap->poly)) return;
    unsigned count = (b->jfx & JFX_COUNT) + 1, gave_up = b->jfx & JFX_ASK;
    if (count > JFX_COUNT) count = JFX_COUNT;
    b->jfx = (uint8_t)((b->jfx & ~JFX_COUNT) | count);
    if (count >= JFX_GIVE_UP) b->jfx |= NEVER;
    else if (why == JCOLD_FXVALUE) b->jfx |= JFX_NOLOOP;
    else if (why == JCOLD_FXMID || (why == JCOLD_FX && count % JFX_RETRANSLATE)) return;
    struct jmap *map = b->jmap;
    void *code;
    if (why == JCOLD_FX && !(b->jfx & (JFX_ASK | JFX_POLY)) && jwp_state && jwp_static(b->start, b->len)) {
        b->jfx |= JFX_POLY;
        code = jit_fx_version(t, b, NULL, jmap_fx(t, map)->entry);
        if (code == (void *)(uintptr_t)JIT_RETRY) return;
        if (code) jit_replace(t, b, map);
        else b->jmap = map;
        map = b->jmap;
    }
    int own = !map->poly && (why == JCOLD_FXMID || why == JCOLD_FXVALUE);
    code = jit_fx_version(t, b, map->poly && !(b->jfx & JFX_ASK) ? map : NULL, own ? jmap_fx(t, map)->entry : seen);
    if (code == (void *)(uintptr_t)JIT_RETRY) return;
    if (!code) {
        b->jmap = map;
        if (why >= JCOLD_FXLOOP) {
            b->jfail = !b->wp_dead;
            b->spent = 1;
            b->jit = NULL;
        }
        return;
    }
    if (map->poly && !b->jmap->poly && !gave_up && why == JCOLD_FX) {
        struct jmap *last = map, *rest = b->jmap;
        for (struct jmap *o = map; o && o->poly; o = jmap_in(t, o->older)) last = o;
        rest->older = map->older;
        map->older = arena_at(t, rest);
        jit_replace_code(jmap_at(t, last, last->miss), code);
        b->jmap = map;
        b->jit = jmap_code(t, map);
        return;
    }
    jit_replace(t, b, map);
    struct jjc_entry *e = jit_target(t, b->start);
    if (e->eip == b->start) e->code = code;
}

/* A branch to b leaves with xmm registers in full whose high halves b reads: b is translated again with an entry that
   takes them from v8+r. Through memory a half takes as long as six additions, once for every block on the way. */
static void *jit_widen(struct ithread *t, struct block *b, unsigned full)
{
    void *old = b->jit;
    struct jmap *map = b->jmap;
    if (map->fx) t->fx_seen = jmap_fx(t, map)->entry;
    else fx_see(t);
    b->jwide = map->need & (uint8_t)full;
    void *code = jit_compile(t, b);
    if (code == (void *)(uintptr_t)JIT_RETRY) return code;
    if (!code) {
        b->jwide = map->wide;
        b->jmap = map;
        map->tries = JIT_WIDE_TRIES;
        return old;
    }
    b->jmap->tries = (uint8_t)(map->tries + 1);
    jit_replace(t, b, map);
    return code;
}

static void jit_unlink(struct ithread *t)
{
    t->jit_patch = NULL;
    t->jit_slot = NULL;
    t->jit_stale_code = NULL;
}

/* leaves the translated code that entered at frame, as jit_stub_exit does, wherever in it the host is */
__attribute__((noreturn)) static void jit_leave(struct ithread *t, void *frame)
{
    void *restore = t->jit_base + jit_stub_restore;
    __asm__ volatile("msr fpcr, xzr\n mov sp, %0\n br %1" : : "r"(frame), "r"(restore));
    __builtin_unreachable();
}

/* an instruction that translated code left to the interpreter; a jump out of it goes on in the run loop */
static __attribute__((noinline)) void jit_run_plain(struct ithread *t)
{
    struct level *l = t->cpu.level;
    int placed = l->placed;
    l->placed = 1;
    if (placed || !place_save(l->at)) {
        struct block *b = block_plain(t, t->cpu.eip);
        b->first(&t->cpu, b->uops, gmem_base);
    }
    l->placed = placed;
}

/* what a translation asked for as it returned: an instruction to run, a block to translate again */
static __attribute__((noinline)) void jit_run_asked(struct ithread *t)
{
    struct block *mxb = t->jit_mxblock;
    uintptr_t fxb = t->jit_fxblock;
    struct fx_entry seen = {t->cpu.fpu.top, t->cpu.fpu.empty, t->cpu.fpu.cw};
    uint64_t gen = t->gen;
    t->jit_mxblock = NULL;
    t->jit_fxblock = 0;
    if (t->jit_resume) {
        t->jit_resume = 0;
        jit_run_plain(t);
    }
    if (mxb && t->gen == gen) jit_mx_retranslate(t, mxb);
    if (fxb && t->gen == gen) jit_fx_retranslate(t, (struct block *)(fxb & ~(uintptr_t)7), fxb & 7, seen);
}

static void jit_run(struct ithread *t, void *code)
{
    ((jit_enter_fn *)(void *)(t->jit_base + jit_stub_enter))(&t->cpu, gmem_base, code);
    if (t->jit_resume | (uintptr_t)t->jit_mxblock | t->jit_fxblock) jit_run_asked(t);
}

/* Enters a translation straight from the target cache; the code checks its own bytes. */
static int jit_fast_dispatch(struct ithread *t, uint32_t eip)
{
    if (t->jit_patch || t->jit_slot || t->jit_stale_code) {
        JSTAT_EV(t->jit_stale_code ? 2 : 1);
        return 0;
    }
    struct jjc_entry *e = jit_target(t, eip);
    if (e->eip != eip) {
        JSTAT_EV(3);
        return 0;
    }
    JSTAT_EV(0);
    t->cur = NULL;
    t->cpu.insn_eip = eip;
    jit_run(t, e->code);
    return 1;
}

/* Runs translated code for b, linking the exit that led here first. False when b stays interpreted. */
static int jit_dispatch(struct ithread *t, struct block *b, uint64_t gen)
{
    void *code = b->jit;
    if (code && __atomic_load_n(&b->wp_dead, __ATOMIC_ACQUIRE)) {
        if (b->spent) {
            jit_unlink(t);
            return 1;
        }
        b->wp_dead = 0;
        b->jit = NULL;
        b->uops[0].fn = op_jit_count;
        code = NULL;
    }
    if (!code) {
        if (b->jfail && b->jstat) ++*b->jstat;
        if (b->jfail || b->hits < jit_threshold) {
            jit_unlink(t);
            return 0;
        }
        fx_see(t);
        code = jit_compile(t, b);
        JSTAT_EV(4);
        if (code == (void *)(uintptr_t)JIT_RETRY) {
            jit_unlink(t);
            return 1;
        }
        if (!code) {
            b->jfail = 1;
            jit_unlink(t);
            if (b->spent) return 1;
            b->uops[0].fn = b->first;
            return 0;
        }
    }
    unsigned full = (unsigned)((uintptr_t)t->jit_patch >> JIT_SITE_FULL);
    uint32_t *site = (uint32_t *)((uintptr_t)t->jit_patch & ((UINT64_C(1) << JIT_SITE_FULL) - 1));
    if (site && t->gen == gen && (b->jmap->need & full)) {
        const struct jmap *map;
        struct block *from = jit_block_at(t, (uintptr_t)site, &map);
        if (jit_widens(b, full, from && b->start <= from->start) &&
            (code = jit_widen(t, b, full)) == (void *)(uintptr_t)JIT_RETRY) {
            jit_unlink(t);
            return 1;
        }
    }
    if (t->gen == gen) {
        if (site) jit_patch_branch(site, jit_entry(b, full));
        if (t->jit_slot) *t->jit_slot = code;
        if (t->jit_stale_code && t->jit_stale_code != code && t->jit_stale_code != (uint32_t *)code + b->jmap->entry)
            jit_replace_code(t->jit_stale_code, code);
    }
    jit_unlink(t);
    jit_target_is(t, b->start, code);
    jit_run(t, code);
    return 1;
}

/* Copies the guest registers out of a host context stopped in translated code. */
static int jit_context_regs(struct ithread *t, uintptr_t pc, const uint64_t x[29], uint32_t regs[8])
{
    if (!jit_regs_live(t, pc)) return 0;
    for (unsigned k = 0; k < 8; ++k) regs[k] = (uint32_t)x[JG(k)];
    return 1;
}

/* ---- accesses fixed in place ----
   A stub does what one instruction did in another way: that instruction becomes a branch to it, and its last branch goes
   back to after it, which is how jit_split_pc knows the instruction. Stubs grow down from the end of the code memory,
   and jit_site_stub is called with jwp_lock held, as jit_share takes some too. */

enum { JIT_BRK = 0xD4200000u, JIT_SITE_WORDS = JIT_SITE_BYTES / 4 };
_Static_assert(JIT_PIECE - JIT_PIECE_HOT > (384 + 512) * (BLOCK_INSNS + 1) + 2560 + 16 * (2 * BLOCK_INSNS + 2) + 8 * JIT_MAX_LITS,
               "a block's code fits a piece");

static uint32_t *jit_site_stub(struct ithread *t)
{
    /* the stubs that jit_share needs are kept */
    if ((size_t)(t->jit_site - t->jit_top) < JIT_SITE_BYTES * ((size_t)t->jit_indexed + 1)) return NULL;
    t->jit_site -= JIT_SITE_BYTES;
    return (uint32_t *)(void *)t->jit_site;
}

static void jit_site_go(uint32_t *site, uint32_t *p, unsigned n)
{
    p[n] = a_b(jdist(p + n, site + 1));
    while (++n < JIT_SITE_WORDS) p[n] = JIT_BRK;
    sys_icache_invalidate(p, JIT_SITE_BYTES);
    *site = a_b(jdist(site, p));
    sys_icache_invalidate(site, 4);
}

static int jit_in_site(const struct ithread *t, const void *pc)
{
    return (const uint8_t *)pc >= t->jit_site && (const uint8_t *)pc < t->jit_end;
}

static uint32_t *jit_b_target(uint32_t *at) { return at + ((int32_t)(*at << 6) >> 6); }

/* the instruction that a pc in a stub stands for */
static uint32_t *jit_site_of(const uint32_t *pc)
{
    uint32_t *back = (uint32_t *)((uintptr_t)pc & ~(uintptr_t)(JIT_SITE_BYTES - 1)) + JIT_SITE_WORDS - 1;
    while (*back == JIT_BRK) --back;
    return jit_b_target(back) - 1;
}

static uintptr_t jit_split_pc(const struct ithread *t, uintptr_t pc)
{
    if (!t->jit_base) return pc;
    while (jit_in_site(t, (const void *)pc)) pc = (uintptr_t)jit_site_of((const uint32_t *)pc);
    return pc;
}

/* The access at site, whose base x8-x14 with an index or a displacement leads out of the window, computes its address in
   32 bits from now on. A signed index is first tried as unsigned. */
static int jit_unfold(struct ithread *t, uint32_t *site)
{
    uint32_t insn = *site, vector = insn & 0x04000000u, access;
    unsigned rn = (insn >> 5) & 31u, n = 0;
    uint32_t *p;
    if ((insn & 0x3B200C00u) == 0x38200800u) {
        unsigned amt = !(insn & 0x1000u) ? 0 : insn >> 30 | (vector ? (insn >> 21) & 4u : 0);
        if ((insn & 0x8000u) && amt < 3) {
            *site = insn & ~0x8000u;
            sys_icache_invalidate(site, 4);
            return 1;
        }
        if (!(p = jit_site_stub(t))) return 0;
        p[n++] = a_addr(0, AS_ADD, 16, rn, (insn >> 16) & 31u, SH_LSL, amt);
        access = (insn & ~(0x9000u | 0x1F0000u | 0x3E0u)) | 16u << 16 | (uint32_t)JMB << 5;
    } else {
        int scaled = (insn & 0x3B000000u) == 0x39000000u;
        unsigned amt = insn >> 30 | (vector ? (insn >> 21) & 4u : 0);
        int32_t off = scaled ? (int32_t)(((insn >> 10) & 0xfffu) << amt) : (int32_t)(insn << 11) >> 23;
        if (!(p = jit_site_stub(t))) return 0;
        unsigned from = rn;
        if (off >> 12 > 0) {
            p[n++] = a_addi(0, AS_ADD, 16, from, (unsigned)off >> 12, 1);
            from = 16;
        }
        p[n++] = off < 0 ? a_addi(0, AS_SUB, 16, from, (unsigned)-off, 0) : a_addi(0, AS_ADD, 16, from, (unsigned)off & 0xfffu, 0);
        p[n++] = a_add_uxtw(16, JMB, 16);
        access = (insn & (scaled ? ~0x3FFFE0u : ~0x1FF3E0u)) | 16u << 5;
    }
    if (jit_solo_marked(t, site)) jit_solo_mark(t, p + n);
    p[n++] = access;
    jit_site_go(site, p, n);
    return 1;
}

/* where the x16 that the access at site uses comes from, or NULL if that is not a sum j_ea_near made */
static uint32_t *jit_x16_from(struct ithread *t, uint32_t *site)
{
    for (unsigned k = 0; k < 16; ++k) {
        if (jit_in_site(t, site) && !((uintptr_t)site & (JIT_SITE_BYTES - 1))) {
            site = jit_site_of(site);
            continue;
        }
        uint32_t insn = *--site;
        if ((insn & 0x7C000000u) == 0x14000000u) return NULL;
        if ((insn & 31u) != 16) continue;
        unsigned from = (insn >> 5) & 31u;
        int sum = (insn & 0xFFE0601Fu) == 0x8B204010u || (insn & 0xBF80001Fu) == 0x91000010u;
        return sum && (from == 16 || (from >= JBC_FIRST && from < JBC_FIRST + JBC_COUNT)) ? site : NULL;
    }
    return NULL;
}

/* x16, which site writes and an access uses with displacement off, is one that leads into the window from now on: the
   sum is taken in 32 bits, off in it. */
static void jit_unfold_x16(struct ithread *t, uint32_t *site, uint32_t off)
{
    uint32_t insn = *site;
    if ((insn & 0xFFE0601Fu) == 0x8B204010u && (insn & 0x8000u) && ((insn >> 10) & 7u) < 3) {
        *site = insn & ~0x8000u;
        sys_icache_invalidate(site, 4);
        return;
    }
    uint32_t *p = jit_site_stub(t);
    if (!p) return;
    unsigned n = 0, high = off >> 12, low = off & 0xfffu;
    p[n++] = insn;
    if (high) p[n++] = a_addi(0, AS_ADD, 16, 16, high, 1);
    if (low) p[n++] = a_addi(0, AS_ADD, 16, 16, low, 0);
    p[n++] = a_add_uxtw(16, JMB, 16);
    if (high) p[n++] = a_addi(1, AS_SUB, 16, 16, high, 1);
    if (low) p[n++] = a_addi(1, AS_SUB, 16, 16, low, 0);
    jit_site_go(site, p, n);
}

static void jit_share_indexed(struct ithread *t, uint32_t *site)
{
    uint32_t insn = *site, size = insn >> 30, *p = jit_site_stub(t);
    if (!p) s32_fatal("no room left to order translated code");
    p[0] = a_add_xw((insn & 0x8000u) != 0, 16, (insn >> 5) & 31u, (insn >> 16) & 31u, (insn & 0x1000u) ? size : 0);
    p[1] = (insn & 0xC0C0001Fu) | 0x19000000u | 16u << 5;
    jit_site_go(site, p, 2);
}

/* where an access of one of the forms jit_wrap_fault knows begins */
static uint64_t jit_access_at(uint32_t insn, const uint64_t *x)
{
    uint64_t at = x[(insn >> 5) & 31u];
    unsigned amt = insn >> 30 | ((insn & 0x04000000u) ? (insn >> 21) & 4u : 0);
    if ((insn & 0x3B200C00u) == 0x38200800u) {
        uint32_t index = (uint32_t)x[(insn >> 16) & 31u];
        return at + (((insn & 0x8000u) ? (uint64_t)(int64_t)(int32_t)index : index) << ((insn & 0x1000u) ? amt : 0));
    }
    if ((insn & 0x3B000000u) == 0x39000000u) return at + (((insn >> 10) & 0xfffu) << amt);
    return at + (uint64_t)(int64_t)((int32_t)(insn << 11) >> 23);
}

/* A folded access left the window, because its 32-bit address wraps around: it is fixed in place, so that it goes where
   an unfolded one would (and faults there if that is not accessible). Without room for that its base register moves by
   a multiple of 4 GB, this once. */
static int jit_wrap_fault(struct ithread *t, void *address, void *context)
{
    uintptr_t a = (uintptr_t)address, base = (uintptr_t)gmem_base;
    if (!t || !t->jit_base || !context || !base) return 0;
    if (a - base < UINT64_C(0x100000000) || a - (base - GMEM_GUARD_BELOW) >= GMEM_GUARD_BELOW + UINT64_C(0x100000000) + GMEM_GUARD_ABOVE) return 0;
    ucontext_t *uc = context;
    uintptr_t pc = (uintptr_t)arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
    if (pc < (uintptr_t)t->jit_base || pc >= (uintptr_t)t->jit_end || (pc & 3)) return 0;
    uint32_t *site = (uint32_t *)pc;
    s32_lock(&jwp_lock);
    uint32_t insn = *site;
    int scaled = (insn & 0x3B000000u) == 0x39000000u, handled = 1;
    unsigned rn = (insn >> 5) & 31u;
    if ((insn & 0x7C000000u) == 0x14000000u) {
        /* jit_share or jwp_patch was here first */
    } else if (!scaled && (insn & 0x3B200C00u) != 0x38000000u && (insn & 0x3B200C00u) != 0x38200800u && !a_is_ldord(insn)) {
        handled = 0;
    } else if (jit_access_at(insn, uc->uc_mcontext->__ss.__x) - base < UINT64_C(0x100000000)) {
        /* the last bytes of the window and the first after it */
        handled = 0;
    } else if (rn == 16 || (rn >= JBC_FIRST && rn < JBC_FIRST + JBC_COUNT)) {
        int fixed = 0;
        jit_wx(1);
        if (rn != 16) {
            fixed = jit_unfold(t, site);
        } else {
            uint32_t *from = jit_x16_from(t, site);
            unsigned amt = insn >> 30 | ((insn & 0x04000000u) ? (insn >> 21) & 4u : 0);
            if (from) jit_unfold_x16(t, from, scaled ? ((insn >> 10) & 0xfffu) << amt : 0);
        }
        jit_wx(0);
        if (!fixed) uc->uc_mcontext->__ss.__x[rn] += (base + (uint32_t)(a - base)) - a;
    } else {
        handled = 0;
    }
    s32_unlock(&jwp_lock);
    return handled;
}

/* An ordered access may not cross a 16-byte boundary. One that did is sent, from then on, to a stub that makes the
   plain access and orders it with a barrier: dmb ish; stur; b back, or ldur; dmb ishld; b back. */
static int jit_split_fault(struct ithread *t, void *context)
{
    if (!t || !t->jit_base || !context) return 0;
    ucontext_t *uc = context;
    uintptr_t pc = (uintptr_t)arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
    if (pc < (uintptr_t)t->jit_base || pc >= (uintptr_t)t->jit_end || (pc & 3)) return 0;
    uint32_t *site = (uint32_t *)pc, insn = *site;
    if (!a_is_ldord(insn)) return 0;
    uint64_t at = uc->uc_mcontext->__ss.__x[(insn >> 5) & 31u] + (uint64_t)((int32_t)(insn << 11) >> 23);
    if ((at & 15) + (1u << (insn >> 30)) <= 16) return 0;
    uint32_t plain = insn ^ 0x21000000u;
    int load = (insn & 0x00C00000u) != 0;
    s32_lock(&jwp_lock);
    jit_wx(1);
    uint32_t *p = jit_site_stub(t);
    if (p) {
        p[0] = load ? plain : A_DMB_ISH;
        p[1] = load ? A_DMB_ISHLD : plain;
        jit_site_go(site, p, 2);
    } else {
        *site = plain;
        sys_icache_invalidate(site, 4);
    }
    jit_wx(0);
    s32_unlock(&jwp_lock);
    return 1;
}

/* A fault in a function written out at the call: the call goes on with the bridge, which starts at the first byte and
   meets the fault itself, or does not. */
static int jit_inline_fault(struct ithread *t, void *context)
{
    if (!t || !t->jit_base || !context) return 0;
    ucontext_t *uc = context;
    uintptr_t pc = (uintptr_t)arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
    if (!jit_regs_live(t, pc)) return 0;
    const struct jmap *map;
    if (!jit_block_at(t, pc, &map)) return 0;
    struct jspot at, next;
    if (!jmap_find(t, map, jmap_off(t, map, pc), &at, &next) || next.eip < STUB_BASE || next.eip != at.eip) return 0;
    uc->uc_mcontext->__ss.__x[1] = 0;
    arm_thread_state64_set_pc_fptr(uc->uc_mcontext->__ss, (void *)jmap_at(t, map, next.off));
    return 1;
}

/* the xmm, mm and x87 registers that a translation holds in host registers at instruction off, put into c; whether off
   is in the code of an instruction, whose address at has, and not before the first */
static int jit_held(const struct ithread *t, struct icpu *c, const struct jmap *map, uint32_t off, const void *vregs, struct jspot *at)
{
    const __uint128_t *v = vregs;
    unsigned k = jmap_find(t, map, off, at, NULL);
    for (unsigned r = 0; r < 8; ++r) {
        unsigned h = (at->xmm >> (2 * r)) & 3;
        if (h) memcpy(&c->xmm[r], &v[XV(r)], h == 1 ? 8 : 16);
    }
    fx_fault(c, jmap_fx(t, map), off, vregs);
    return k != 0;
}

/* The same for a thread stopped anywhere in translated code. Outside the straight part of a block (stubs, slow paths,
   the way into a loop) and after a call that the instruction at pc made, the low halves are in v8-v15 and the rest is
   in memory. */
static void jit_stopped(struct ithread *t, struct icpu *c, uintptr_t pc, uintptr_t lr, const void *vregs)
{
    const __uint128_t *v = vregs;
    const struct jmap *map;
    pc = jit_split_pc(t, pc);
    if (jit_block_at(t, pc, &map)) {
        struct jspot at;
        uint32_t off = jmap_off(t, map, pc), call = jmap_off(t, map, lr - 4);
        int called = call != ~0u && call < off && jmap_find(t, map, call, &at, NULL) == jmap_find(t, map, off, &at, NULL);
        if (off >= map->entry && off < map->cold && !called) {
            jit_held(t, c, map, off, vregs, &at);
            return;
        }
    }
    for (unsigned r = 0; r < 8; ++r) memcpy(&c->xmm[r], &v[XV(r)], 8);
}

static void jit_fault_fixup(struct ithread *t, void *context)
{
    __asm__ volatile("msr fpcr, xzr");
    if (!t->jit_base || !context) return;
    ucontext_t *uc = context;
    uintptr_t pc = (uintptr_t)arm_thread_state64_get_pc(uc->uc_mcontext->__ss);
    if (!jit_context_regs(t, pc, uc->uc_mcontext->__ss.__x, t->cpu.r)) return;
    t->cur = NULL;
    t->cpu.exc_info &= ~PF_FETCH;
    pc = jit_split_pc(t, pc);
    const struct jmap *map;
    struct block *b = jit_block_at(t, pc, &map);
    if (!b) return;
    struct jspot at;
    if (!jit_held(t, &t->cpu, map, jmap_off(t, map, pc), uc->uc_mcontext->__ns.__v, &at)) t->cpu.exc_info |= PF_FETCH;
    t->cpu.insn_eip = at.eip;
}

static int jit_owns(const struct ithread *t, const void *context)
{
    const ucontext_t *uc = context;
    return jit_regs_live(t, (uintptr_t)arm_thread_state64_get_pc(uc->uc_mcontext->__ss));
}

/* The translation the thread is in leads out at its next start, as when its code changed. */
static int jit_leave_blocks(struct ithread *t, const void *context)
{
    const ucontext_t *uc = context;
    const struct jmap *map;
    if (!jit_block_at(t, jit_split_pc(t, (uintptr_t)arm_thread_state64_get_pc(uc->uc_mcontext->__ss)), &map)) return 0;
    struct jwp_site s = {t, map, 0, 0};
    s32_lock(&jwp_lock);
    jit_wx(1);
    jwp_patch(&s);
    jit_wx(0);
    s32_unlock(&jwp_lock);
    return 1;
}

/* after a jump out of translated code or of a C function it called */
static void jit_arrive(struct ithread *t)
{
    jit_wx(0);
    jit_unlink(t);
    t->jit_resume = 0;
    t->jit_mxblock = NULL;
    t->jit_fxblock = 0;
    struct uop *u = t->cur;
    if (!u || u != t->low_xmm_for || u[1].fn != op_jit_resume) return;
    for (unsigned r = 0; r < 8; ++r)
        if ((u[1].imm >> (2 * r)) & 3) t->cpu.xmm[r].q[0] = t->low_xmm[r];
}

/* a forked child can start with this thread's code memory writable instead of executable */
static void jit_after_fork(void) { jit_wx(0); }

static void jit_init(void)
{
    const char *on = getenv("S32_JIT");
    jit_enabled = !(on && !strcmp(on, "0")) && !trace_enabled;
    if (jit_enabled && !pthread_jit_write_protect_supported_np()) jit_enabled = 0;
    if (jit_enabled) pthread_atfork(NULL, NULL, jit_after_fork);
    const char *order = getenv("S32_ORDER");
    int lrcpc2 = 0, lse2 = 0;
    size_t length = sizeof(int);
    sysctlbyname("hw.optional.arm.FEAT_LRCPC2", &lrcpc2, &length, NULL, 0);
    length = sizeof(int);
    sysctlbyname("hw.optional.arm.FEAT_LSE2", &lse2, &length, NULL, 0);
    jit_order = lrcpc2 && lse2 && !(order && !strcmp(order, "0"));
    jit_order_always = order && !strcmp(order, "1");
    const char *private = getenv("S32_ORDER_PRIVATE");
    jit_private = !(private && !strcmp(private, "0"));
    const char *th = getenv("S32_JIT_THRESHOLD");
    jit_threshold = th ? (uint32_t)strtoul(th, NULL, 0) : 0;
    const char *dump = getenv("S32_JIT_DUMP");
    if (dump && *dump) jit_dump = fopen(dump, "w");
    const char *map_path = getenv("S32_JIT_MAP");
    if (map_path && *map_path) jit_map = fopen(map_path, "w");
    const char *at = getenv("S32_JIT_DUMP_EIP");
    if (at) jit_dump_eip = (uint32_t)strtoul(at, NULL, 16);
    if (jit_dump) fprintf(jit_dump, "anchor op_generic %p\n", (void *)op_generic);
    int afp = 0;
    size_t afp_size = sizeof(afp);
    const char *mx = getenv("S32_JIT_MXCSR");
    if (sysctlbyname("hw.optional.arm.FEAT_AFP", &afp, &afp_size, NULL, 0) != 0) afp = 0;
    jit_mxg = !(mx && !strcmp(mx, "0"));
    jit_ah = jit_mxg && afp && !(mx && !strcmp(mx, "noafp"));
    jit_glazy = !jit_ah || (mx && !strcmp(mx, "lazy"));
    const char *native_ret = getenv("S32_JIT_NATIVE_RET");
    jit_native_ret = !(native_ret && !strcmp(native_ret, "0"));
    const char *fold = getenv("S32_JIT_FOLD");
    jit_fold = !(fold && !strcmp(fold, "0"));
    for (unsigned k = 0; k < 16; ++k) {
        static const uint32_t rmode[4] = {0, 2, 1, 3};
        uint32_t bits = 1u << jit_mark() | rmode[k & 3] << 22 | ((k & 4) ? 1u << 24 : 0);
        jit_fpcr_tab[k] = jit_ah ? bits | ((k & 8) ? 1u : 0) : (k & 12) == 8 ? 0 : bits;
    }
    jd_init();
    jit_fake_init();
    jstats_init();
    jcost_init();
    if (jit_enabled) jwp_init();
    if (jit_enabled) gmem_share_hook = jit_share;
}
