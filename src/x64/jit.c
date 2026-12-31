#include "jit.h"
#include "call.h"
#include "load.h"

#include <arm_acle.h>
#include <libkern/OSCacheControl.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <pthread/introspection.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/ucontext.h>
#include <unistd.h>
#include <unwind.h>

/* The arena: the tables for indirect jumps and for messages, the stubs, two halves. A half that is full is left for the other one, and
   it is empty again when every thread has been in the dispatcher since then.
   A piece holds the straight code of its blocks in the first part and the slow paths in the other, so that what runs
   all the time is close together and conditional branches reach both. Behind each half are the instructions that its
   code hands to the interpreter. */
enum { PIECE = 1 << 20, PIECE_HOT = 640 << 10, TABLE_BITS = 16, METHOD_BITS = 14, METHODS_AT = 16 << TABLE_BITS, TABLE_BYTES = 2 * PIECE, FRAME = 192, STUBS = PIECE, HALF = 56 * PIECE,
       MOST_BYTES = 0xf000, CODE = STUBS + 2 * HALF, KEPT = 8 * PIECE, ARENA = TABLE_BYTES + CODE + 2 * KEPT };

const uint8_t x64_host_reg[16] = {8, 3, 2, 19, 21, 20, 1, 0, 4, 5, 6, 7, 22, 23, 24, 25};

struct target { uint64_t rip, code; };
struct method { uint64_t code, selector, to, sum; }; /* sum: the three with xor, as they are not written at once. to: bit 0: natively, bit 1: with the stack, bit 2: X64_NO_STACK_BLOCK */

int x64_jit, x64_afp, x64_ordered, x64_solo;
static uint32_t *soft_map; /* a bit for each word of the code */
static int threads_direct; /* what pthread_getspecific gives, without the call */
static int plan = 1; /* X64_PLAN=0: every load is ordered */
static int private = 1; /* X64_PRIVATE=0: ordered accesses to the stack as well */
static uint32_t room = HALF; /* X64_JIT_ROOM: MB, for tests */
static unsigned turns; /* how often the other half was taken */
static int all_flags; /* for the tests. 1: flags count as read when it is not known who comes next; 2: a signal handler may read them anywhere */
static unsigned host_mark; /* the bit of FPCR that says that it is the program's */
static int light_first; /* X64_LIGHT: what a block is until more is known */
static int light_never; /* X64_LIGHT=0 */

struct split { uint64_t stub, site; };

static uint8_t *arena;
static struct half {
    uint8_t *base;
    uint32_t piece, hot, cold; /* used, in bytes; hot and cold of the current piece */
    struct jblock **blocks;    /* in the order of their code */
    unsigned count, room;
    struct split *splits;
    unsigned split_count, split_room;
    struct xinsn *kept;
    unsigned kept_count;
} half[2], *now;
static struct jblock *known[1 << 16], *near_page[1 << 12], *gone_from[1 << 14]; /* the last one has the dead ones */
static uint32_t *stub_enter, *stub_leave, *stub_out, *stub_link, *stub_miss, *stub_exec, *stub_exec_out, *stub_ret_miss, *stub_host, *stub_caught, *stub_direct[X64_THREAD_VARIABLE + 1], *direct_end,
                *stub_resume, *stub_called[2][N_KINDS], *stubs_end;
static struct jit work;
static FILE *dump;

/* ---- emitting ---- */

unsigned j_label(struct jit *j)
{
    if (j->labels == JIT_LABELS) {
        j->bad = 1;
        return 0;
    }
    j->label[j->labels] = 0;
    return j->labels++;
}

void j_place(struct jit *j, unsigned label) { j->label[label] = (j->code[j->side].n + 1) | (uint32_t)j->side << 31; }

void j_branch(struct jit *j, uint32_t insn, unsigned label)
{
    if (j->fixes == JIT_FIXES) {
        j->bad = 1;
        return;
    }
    j->fix[j->fixes].at = j->code[j->side].n | (uint32_t)j->side << 31;
    j->fix[j->fixes++].label = (uint16_t)label;
    o(j, insn);
}

static uint32_t distance(uint32_t insn, int64_t words)
{
    if ((insn & 0x7c000000) == 0x14000000) return (insn & 0xfc000000) | ((uint32_t)words & 0x3ffffff);
    if ((insn & 0x7e000000) == 0x36000000) return (insn & 0xfff8001f) | ((uint32_t)words & 0x3fff) << 5;
    if ((insn & 0x9f000000) == 0x10000000) return a_adr(insn & 31, words * 4);
    return (insn & 0xff00001f) | ((uint32_t)words & 0x7ffff) << 5;
}

static int reaches(uint32_t insn, int64_t words)
{
    unsigned bits = (insn & 0x7c000000) == 0x14000000 ? 26 : (insn & 0x7e000000) == 0x36000000 ? 14 : 19;
    return words >= -(1ll << (bits - 1)) && words < 1ll << (bits - 1);
}

void j_cold(struct jit *j)
{
    j->side = 1;
    if (j->cold_spots < 2 * JIT_INSNS) j->cold_spot[j->cold_spots++] = (struct jspot){(uint16_t)j->code[1].n, (uint16_t)(j->in[j->k].rip - j->start), (uint8_t)j->fk};
    else j->bad = 1;
}

void j_hot(struct jit *j) { j->side = 0; }

static unsigned literal(struct jit *j, unsigned size, uint64_t low, uint64_t high)
{
    uint64_t v[2] = {low, high};
    for (unsigned k = 0; k < j->lits; ++k)
        if (j->lit[k].size == size && !memcmp(j->lit[k].v, v, size)) return j->lit[k].label;
    if (j->lits == JIT_LITS) {
        j->bad = 1;
        return 0;
    }
    memcpy(j->lit[j->lits].v, v, 16);
    j->lit[j->lits].size = (uint8_t)size;
    return j->lit[j->lits++].label = (uint16_t)j_label(j);
}

void j_const(struct jit *j, unsigned d, uint64_t v)
{
    uint32_t mask;
    unsigned zeros = 0, ones = 0;
    for (unsigned k = 0; k < 4; ++k) {
        unsigned h = v >> (16 * k) & 0xffff;
        zeros += h == 0;
        ones += h == 0xffff;
    }
    if (zeros >= 3 || ones >= 3 || !(v >> 32)) {
        int invert = zeros < 3 && ones >= 3, started = 0;
        if (!(v >> 32) && zeros < 3 && ones < 3 && (mask = a_bitmask(0, v))) {
            o(j, a_logici(0, L_ORR, d, ZR, mask));
            return;
        }
        for (unsigned k = 0; k < 4; ++k) {
            unsigned h = v >> (16 * k) & 0xffff;
            if (h == (invert ? 0xffff : 0)) continue;
            o(j, started ? a_movk(1, d, h, k) : invert ? a_movn(1, d, ~h, k) : a_movz(1, d, h, k));
            started = 1;
        }
        if (!started) o(j, invert ? a_movn(1, d, 0, 0) : a_movz(0, d, 0, 0));
        return;
    }
    if ((mask = a_bitmask(1, v))) {
        o(j, a_logici(1, L_ORR, d, ZR, mask));
        return;
    }
    int64_t pages = (int64_t)(v >> 12) - (int64_t)(j_pc(j) >> 12);
    if (pages >= -(1 << 20) && pages < 1 << 20) {
        o(j, a_adrp(d, pages));
        if (v & 0xfff) o(j, a_addi(1, 0, 0, d, d, v & 0xfff, 0));
        return;
    }
    if (zeros == 2 || ones == 2) {
        int invert = zeros < 2, started = 0;
        for (unsigned k = 0; k < 4; ++k) {
            unsigned h = v >> (16 * k) & 0xffff;
            if (h == (invert ? 0xffff : 0)) continue;
            o(j, started ? a_movk(1, d, h, k) : invert ? a_movn(1, d, ~h, k) : a_movz(1, d, h, k));
            started = 1;
        }
        return;
    }
    j_branch(j, a_ldrlit(d, 0), literal(j, 8, v, 0));
}

void j_vconst(struct jit *j, unsigned d, uint64_t low, uint64_t high)
{
    if (!low && !high) o(j, a_vzero(d));
    else j_branch(j, a_vldrlit(d, 0), literal(j, 16, low, high));
}

void j_add(struct jit *j, unsigned d, unsigned n, int64_t by)
{
    uint64_t size = by < 0 ? -(uint64_t)by : (uint64_t)by;
    int sub = by < 0;
    if (!by) {
        if (d != n) o(j, a_mov(1, d, n));
    } else if (size < 4096) {
        o(j, a_addi(1, sub, 0, d, n, (unsigned)size, 0));
    } else if (size < 1 << 24) {
        o(j, a_addi(1, sub, 0, d, n, (unsigned)(size >> 12), 1));
        if (size & 4095) o(j, a_addi(1, sub, 0, d, d, size & 4095, 0));
    } else {
        unsigned t = n == T6 ? T5 : T6;
        j_const(j, t, size);
        o(j, a_add(1, sub, 0, d, n, t, LSL, 0));
    }
}

unsigned j_exit(struct jit *j, uint64_t rip)
{
    for (unsigned k = 0; k < j->exits; ++k)
        if (j->exit[k].rip == rip && j->exit[k].fp == j->fp) return j->exit[k].label;
    if (j->exits == JIT_EXITS) {
        j->bad = 1;
        return 0;
    }
    j->exit[j->exits].rip = rip;
    j->exit[j->exits].fp = (uint8_t)j->fp;
    return j->exit[j->exits++].label = (uint16_t)j_label(j);
}

static const struct xinsn *keep(const struct xinsn *i);
static void call_stub(struct jit *j, const uint32_t *stub, int link);

/* before the first calculation */
static void check_fp(struct jit *j)
{
    uint64_t rip = j->in[j->k].rip;
    struct xinsn i = {.rip = rip, .next = rip, .op = OP_FP_KIND, .len = 1, .imm = j->start, .base = 0xff, .index = 0xff};
    unsigned change = j_label(j), other = j_label(j), back = j_label(j);
    int kind = j->fk;
    if (j->light) {
        o(j, a_ldr(8, T0, R_CPU, AT_J(JS_MODES)));
        j_branch(j, a_cbz(1, 1, T0, 0), other);
    } else {
        o(j, a_mrs_fpcr(T0));
        o(j, a_tbz(1, T0, host_mark, 2));
        j_branch(j, a_b(0), change);
    }
    j_place(j, back);
    j_cold(j);
    j_place(j, change);
    if (!j->light) {
        o(j, a_ldr(8, T0, R_CPU, AT_J(JS_FPCR)));
        o(j, a_msr_fpcr(T0));
        o(j, a_ldr(8, T0, R_CPU, AT_J(JS_CHANGES)));
        o(j, a_addi(1, 1, 0, T0, T0, 1, 0));
        o(j, a_str(8, T0, R_CPU, AT_J(JS_CHANGES)));
        j_branch(j, a_cbz(1, 1, T0, 0), back);
    }
    j_place(j, other);
    j_common(j, j->k ? j->live[j->k - 1] : LV_ALL);
    j_const(j, T5, (uint64_t)keep(&i));
    call_stub(j, stub_exec_out, 0);
    j_hot(j);
    j->fk = kind;
    j->fp = 1;
}

/* A change of FPCR takes as long as a hundred additions, and one is due whenever a calculation follows a call of the
   system. Blocks between which they come thick and fast get code that is a little longer and does without. */
enum { CHANGES = 1000, OFTEN = 200 /* ns */ };
static struct { uint64_t start; int light; } kinds[1 << 12];

static unsigned kind_at(uint64_t rip) { return (unsigned)((rip * 0x9e3779b97f4a7c15ull) >> 52); }

static int is_light(uint64_t rip)
{
    unsigned k = kind_at(rip);
    return kinds[k].start == rip ? kinds[k].light : light_first;
}

int x64_jit_change_kind(struct x64_cpu *c, uint64_t start)
{
    unsigned k = kind_at(start);
    int light = is_light(start);
    if (!c->translated[JS_MODES]) {
        static mach_timebase_info_data_t base;
        uint64_t now = mach_absolute_time(), since = now - c->translated[JS_CHANGED_AT];
        if (!base.denom) mach_timebase_info(&base);
        c->translated[JS_CHANGES] = CHANGES;
        c->translated[JS_CHANGED_AT] = now;
        if (light || light_never || kinds[k].start == start || since * base.numer / base.denom > CHANGES * OFTEN) return 0;
    } else if (!light) {
        c->translated[JS_CHANGES] = CHANGES;
        return 0;
    }
    kinds[k].start = start;
    kinds[k].light = !light;
    return 1;
}

void j_need_fp(struct jit *j) { if (!j->fp) check_fp(j); }

/* ---- operands in memory ---- */

static int fits(int64_t disp, unsigned size) { return disp >= -256 && disp + (size > 8 ? (int)size - 8 : 0) <= 255; }

static void address_sum(struct jit *j, unsigned d, const struct xinsn *i, int64_t disp)
{
    if (i->base == 0xff && i->index == 0xff) {
        j_const(j, d, (uint64_t)disp);
        disp = 0;
    } else if (i->index == 0xff) {
        j_add(j, d, G(i->base), disp);
        disp = 0;
    } else if (i->base == 0xff) {
        o(j, i->scale ? a_lsli(1, d, G(i->index), i->scale) : a_mov(1, d, G(i->index)));
    } else {
        o(j, a_add(1, 0, 0, d, G(i->base), G(i->index), LSL, i->scale));
    }
    if (disp) j_add(j, d, d, disp);
    if (i->pfx & PFX_67) o(j, a_mov(0, d, d));
    if (i->seg == SEG_GS) {
        o(j, a_ldr(8, T6, R_CPU, offsetof(struct x64_cpu, gs)));
        o(j, a_add(1, 0, 0, d, d, T6, LSL, 0));
    }
}

struct jmem j_mem(struct jit *j, const struct xinsn *i, unsigned size)
{
    int simple = !(i->pfx & PFX_67) && i->seg != SEG_GS;
    if (simple && i->index == 0xff && i->base != 0xff && fits(i->disp, size)) return (struct jmem){G(i->base), (int)i->disp};
    if (!simple || j->side) {
        address_sum(j, T5, i, i->disp);
        return (struct jmem){T5, 0};
    }
    for (unsigned k = 0; k < 2; ++k) {
        const struct jea *e = &j->ea[k];
        if (e->valid && e->base == i->base && e->index == i->index && e->scale == i->scale && fits(i->disp - e->off, size))
            return (struct jmem){EA0 + k, (int)(i->disp - e->off)};
    }
    unsigned k = j->next_ea;
    j->next_ea ^= 1;
    int64_t off = i->index != 0xff && fits(i->disp, size) ? 0 : i->disp;
    address_sum(j, EA0 + k, i, off);
    j->ea[k] = (struct jea){1, i->base, i->index, i->scale, 0, off};
    return (struct jmem){EA0 + k, (int)(i->disp - off)};
}

void j_access(struct jit *j, uint32_t insn)
{
    int soft = x64_solo && x64_ordered && !j->alone[j->k] && j->softs < sizeof(j->soft) / sizeof(j->soft[0]);
    if (soft) j->soft[j->softs++] = (uint32_t)j->side << 31 | j->code[j->side].n;
    o(j, soft || !x64_ordered || j->alone[j->k] ? insn ^ A_PLAIN : insn);
}

void j_load(struct jit *j, unsigned sz, unsigned t, struct jmem m) { j_access(j, a_load_ordered(sz, t, m.reg, m.disp)); }
void j_store(struct jit *j, unsigned sz, unsigned t, struct jmem m) { j_access(j, a_store_ordered(sz, t, m.reg, m.disp)); }

unsigned j_address(struct jit *j, struct jmem m, unsigned temp)
{
    if (!m.disp) return m.reg;
    j_add(j, temp, m.reg, m.disp);
    return temp;
}

/* Vectors are moved without an order, as nothing here has one for them: what they carry is announced with an integer,
   and its ordered store or load keeps them on their side. */
void j_vload(struct jit *j, unsigned sz, unsigned t, const struct xinsn *i)
{
    int simple = !(i->pfx & PFX_67) && i->seg != SEG_GS && i->base != 0xff;
    if (simple && i->index == 0xff && i->disp >= 0 && i->disp < 4096 * (int)sz && !(i->disp & (sz - 1))) {
        o(j, a_vldr(sz, t, G(i->base), (unsigned)i->disp));
    } else if (simple && i->index != 0xff && !i->disp && (!i->scale || 1u << i->scale == sz)) {
        o(j, a_vldrx(sz, t, G(i->base), G(i->index), i->scale != 0));
    } else {
        struct jmem m = j_mem(j, i, 8);
        o(j, a_vldur(sz, t, m.reg, m.disp));
    }
}

void j_vstore(struct jit *j, unsigned sz, unsigned t, const struct xinsn *i)
{
    int simple = !(i->pfx & PFX_67) && i->seg != SEG_GS && i->base != 0xff;
    if (simple && i->index == 0xff && i->disp >= 0 && i->disp < 4096 * (int)sz && !(i->disp & (sz - 1))) {
        o(j, a_vstr(sz, t, G(i->base), (unsigned)i->disp));
    } else if (simple && i->index != 0xff && !i->disp && (!i->scale || 1u << i->scale == sz)) {
        o(j, a_vstrx(sz, t, G(i->base), G(i->index), i->scale != 0));
    } else {
        struct jmem m = j_mem(j, i, 8);
        o(j, a_vstur(sz, t, m.reg, m.disp));
    }
}

static void forget_addresses(struct jit *j) { j->ea[0].valid = j->ea[1].valid = 0; }

/* ---- flags ---- */

static unsigned reads_of(unsigned cc)
{
    static const uint8_t reads[8] = {LV_O, LV_C, LV_Z, LV_C | LV_Z, LV_S, LV_P, LV_S | LV_O, LV_Z | LV_S | LV_O};
    return reads[cc >> 1 & 7];
}

/* what an instruction needs of the flags, and which ones are lost with it */
void x64_flag_effects(const struct xinsn *i, unsigned *reads, unsigned *kills)
{
    unsigned op = i->op, g = i->reg & 7, count = (unsigned)i->imm & (i->osz == 8 && (op & 1) ? 63 : 31);
    *reads = *kills = 0;
    if (op < 0x40) {
        unsigned k = op >> 3;
        *kills = LV_ALL;
        if (k == 2 || k == 3) *reads = LV_C;
        return;
    }
    switch (op) {
    case 0x50 ... 0x5f: case 0x63: case 0x68: case 0x6a: case 0x86 ... 0x8f: case 0x90 ... 0x99: case 0x9b: case 0xa0 ... 0xa3:
    case 0xb0 ... 0xbf: case 0xc2: case 0xc3: case 0xc6: case 0xc7: case 0xc8: case 0xc9: case 0xd7: case 0xe3: case 0xe8: case 0xe9:
    case 0xeb: case 0xfc: case 0xfd: case 0xa4: case 0xa5: case 0xaa: case 0xab: case 0xac: case 0xad: case 0xe2:
        return;
    case 0x69: case 0x6b: case 0x84: case 0x85: case 0xa8: case 0xa9:
        *kills = LV_ALL;
        return;
    case 0x70 ... 0x7f: *reads = reads_of(op & 15); return;
    case 0x80: case 0x81: case 0x83:
        *kills = LV_ALL;
        if (g == 2 || g == 3) *reads = LV_C;
        return;
    case 0x9e: *kills = LV_ALL & ~LV_O; return;
    case 0xa6: case 0xa7: case 0xae: case 0xaf:
        if (!(i->pfx & (PFX_F2 | PFX_F3))) *kills = LV_ALL;
        return;
    case 0xc0: case 0xc1: case 0xd0: case 0xd1:
        if (op >= 0xd0) count = 1;
        if (g == 2 || g == 3) *reads = LV_C;
        if (count) *kills = g < 4 ? LV_C | LV_O : LV_ALL;
        return;
    case 0xd2: case 0xd3:
        if (g == 2 || g == 3) *reads = LV_C;
        return;
    case 0xe0: case 0xe1: *reads = LV_Z; return;
    case 0xf5: *reads = *kills = LV_C; return;
    case 0xf8: case 0xf9: *kills = LV_C; return;
    case 0xf6: case 0xf7:
        if (g != 2) *kills = LV_ALL;
        return;
    case 0xfe: case 0xff:
        if (g < 2) *kills = LV_ALL & ~LV_C;
        return;
    case 0xd8 ... 0xdf:
        if (i->mod == 3 && ((op == 0xda || op == 0xdb) && g < 4)) *reads = LV_ALL;
        else if (i->mod == 3 && (op == 0xdb || op == 0xdf) && (g == 5 || g == 6)) *kills = LV_ALL;
        return;
    case 0x10d: case 0x118 ... 0x11f: case 0x131: case 0x1a2: case 0x1b6: case 0x1b7: case 0x1be: case 0x1bf: case 0x1c8 ... 0x1cf: case 0x1ae:
        return;
    case 0x140 ... 0x14f: case 0x180 ... 0x19f: *reads = reads_of(op & 15); return;
    case 0x1a3: case 0x1ab: case 0x1b3: case 0x1bb: case 0x1ba: *kills = LV_C; return;
    case 0x1a4: case 0x1ac:
        if (count || i->osz == 8) *kills = (unsigned)i->imm & (i->osz == 8 ? 63 : 31) ? LV_ALL : 0;
        return;
    case 0x1af: case 0x1b0: case 0x1b1: case 0x1b8: case 0x1bc: case 0x1bd: case 0x1c0: case 0x1c1: case 0x12e: case 0x12f: case 0x217:
    case 0x360 ... 0x363:
        *kills = LV_ALL;
        return;
    case 0x1c7:
        if (g == 1) *kills = LV_Z;
        else *reads = LV_ALL;
        return;
    }
    if (op >= 0x200 || (op >= 0x110 && op <= 0x117) || (op >= 0x128 && op <= 0x12d) || (op >= 0x150 && op <= 0x17f && op != 0x177) || op == 0x1c2 ||
        op == 0x1c4 || op == 0x1c5 || op == 0x1c6 || op >= 0x1d0 || op == 0x1c3 || op == 0x177) return;
    *reads = LV_ALL;
}

static struct { uint64_t rip; uint8_t live, known; } live_known[4096];
static uint64_t page_asked;
static int page_changes;

/* the flags that code from there on reads before it changes them */
static unsigned flags_wanted(uint64_t rip, unsigned depth)
{
    unsigned slot = (unsigned)((rip * 0x9e3779b97f4a7c15ull) >> 52), pending = LV_ALL, found = 0;
    if (live_known[slot].known && live_known[slot].rip == rip) return live_known[slot].live;
    if (rip >> 14 != page_asked) {
        page_asked = rip >> 14;
        page_changes = x64_may_change(rip);
    }
    if (page_changes) return LV_ALL;
    uint64_t at = rip;
    int sure = 1;
    for (unsigned n = 0; pending; ++n) {
        struct xinsn i;
        unsigned reads, kills;
        if (n == 40 || !x64_is_code(at) || !x64_decode(at, &i)) {
            found |= pending;
            sure = 0;
            break;
        }
        x64_flag_effects(&i, &reads, &kills);
        found |= reads & pending;
        at = i.next;
        unsigned op = i.op;
        if ((op >= 0x70 && op <= 0x7f) || (op >= 0x180 && op <= 0x18f) || (op >= 0xe0 && op <= 0xe3)) {
            if (i.next + i.imm != rip) {
                if (!depth) sure = 0;
                found |= pending & (depth ? flags_wanted(i.next + i.imm, depth - 1) : LV_ALL);
            }
        } else if (op == 0xe8 || op == 0xe9 || op == 0xeb) {
            at = i.next + i.imm;
            if (at == rip) break;
        } else if (op == 0xc2 || op == 0xc3 || (op == 0xff && (i.reg & 7) >= 2 && (i.reg & 7) <= 4)) {
            found |= pending & (all_flags ? LV_ALL : LV_NZCV);
            break;
        }
        pending &= ~kills;
    }
    if (sure || depth > 2) {
        live_known[slot].rip = rip;
        live_known[slot].live = (uint8_t)found;
        live_known[slot].known = 1;
    }
    return found;
}

void j_set_pf(struct jit *j, unsigned result)
{
    if (j_live(j) & LV_P) o(j, a_mov(0, R_PF, result));
}

/* live: what is read later */
void j_common(struct jit *j, unsigned live)
{
    int kind = j->fk;
    j->fk = FK_SUB;
    if (!live) return;
    switch (kind) {
    case FK_ADD:
    case FK_LOGIC:
        if (live & LV_C) o(j, A_CFINV);
        break;
    case FK_FCMP:
        if (live & LV_P) o(j, a_cset(R_PF, C_VC));
        if (live & LV_NZCV) o(j, A_AXFLAG);
        break;
    case FK_MUL:
        if (!(live & LV_NZCV)) break;
        o(j, a_cset(T6, C_NE));
        o(j, a_rmif(T6, 0, 1));
        o(j, a_logici(0, L_EOR, T6, T6, a_bitmask(0, 1)));
        o(j, a_rmif(T6, 63, 2));
        break;
    }
}

int j_cond(struct jit *j, unsigned cc)
{
    static const uint8_t sub[16] = {C_VS, C_VC, C_CC, C_CS, C_EQ, C_NE, C_LS, C_HI, C_MI, C_PL, K_REG, K_REG, C_LT, C_GE, C_LE, C_GT};
    static const uint8_t logic[16] = {K_NEVER, K_ALWAYS, K_NEVER, K_ALWAYS, C_EQ, C_NE, C_EQ, C_NE, C_MI, C_PL, K_REG, K_REG, C_LT, C_GE, C_LE, C_GT};
    static const uint8_t fcmp[16] = {K_NEVER, K_ALWAYS, C_LT, C_GE, K_EQ_VS, K_NE_VC, C_LE, C_GT, K_NEVER, K_ALWAYS, C_VS, C_VC, K_NEVER, K_ALWAYS, K_EQ_VS, K_NE_VC};
    int how;
    if (j->fk == FK_MUL && cc < 4) return cc & 1 ? C_EQ : C_NE;
    if (j->fk == FK_MUL || (j->fk == FK_ADD && (cc >> 1) == 3)) {
        j_common(j, LV_ALL);
    }
    how = j->fk == FK_LOGIC ? logic[cc] : j->fk == FK_FCMP ? fcmp[cc] : sub[cc];
    if (j->fk == FK_ADD && (cc >> 1) == 1) how ^= 1;
    if (how == K_REG) {
        o(j, a_logic(0, L_EOR, 0, T0, R_PF, R_PF, LSR, 4));
        o(j, a_logic(0, L_EOR, 0, T0, T0, T0, LSR, 2));
        o(j, a_logic(0, L_EOR, cc & 1 ? 0 : 1, T0, T0, T0, LSR, 1)); /* even: PF */
    }
    return how;
}

/* ---- what the interpreter does ---- */

static const struct xinsn *keep(const struct xinsn *i)
{
    struct xinsn *k = &now->kept[now->kept_count++];
    *k = *i;
    return k;
}

static void after_interpreter(struct jit *j)
{
    j->mmx = 0;
    forget_addresses(j);
    j->fk = FK_SUB;
}

static void call_stub(struct jit *j, const uint32_t *stub, int link)
{
    int64_t words = ((int64_t)(uintptr_t)stub - (int64_t)j_pc(j)) / 4;
    o(j, link ? a_bl(words) : a_b(words));
}

void j_interpret(struct jit *j, const struct xinsn *i)
{
    unsigned reads, kills;
    x64_flag_effects(i, &reads, &kills);
    j_common(j, reads | (j_live(j) & ~kills));
    j_const(j, T5, (uint64_t)keep(i));
    call_stub(j, stub_exec, 1);
    after_interpreter(j);
    if (i->op == 0x1ae && j->light) j->fp = 0;
}

void j_interpret_cold(struct jit *j, const struct xinsn *i, unsigned from, unsigned back)
{
    unsigned reads, kills;
    int kind = j->fk;
    x64_flag_effects(i, &reads, &kills);
    j_cold(j);
    j_place(j, from);
    j_common(j, reads | (j_live(j) & ~kills));
    j_const(j, T5, (uint64_t)keep(i));
    call_stub(j, stub_exec, 1);
    j_branch(j, a_b(0), back);
    j_hot(j);
    after_interpreter(j);
    j->fk = kind;
}

/* ---- the ends of a block ---- */

static void leave_to(struct jit *j, uint64_t rip)
{
    j_const(j, T5, rip);
    call_stub(j, stub_out, 0);
}

/* a loop has to notice that something waits */
static void poll(struct jit *j)
{
    unsigned label = j_label(j);
    int kind = j->fk, fp = j->fp;
    o(j, a_ldr(4, T0, R_CPU, offsetof(struct x64_cpu, wanted)));
    j_branch(j, a_cbz(0, 1, T0, 0), label);
    j_cold(j);
    j_place(j, label);
    j_common(j, j->k ? j->live[j->k - 1] : LV_ALL);
    leave_to(j, j->in[j->k].rip);
    j_hot(j);
    j->fk = kind;
    j->fp = fp;
}

static unsigned label_of(struct jit *j, uint64_t rip) { return rip != j->start ? j_exit(j, rip) : j->fp ? j->start_label : j->entry_label; }

/* the label for a jump there; the way to it brings the flags into their common form */
static unsigned way_to(struct jit *j, uint64_t rip)
{
    unsigned live = flags_wanted(rip, 3), to = label_of(j, rip);
    if (!live || j->fk == FK_SUB) return to;
    unsigned label = j_label(j);
    int kind = j->fk;
    j_cold(j);
    j_place(j, label);
    j_common(j, live);
    j_branch(j, a_b(0), to);
    j_hot(j);
    j->fk = kind;
    return label;
}

static void jump(struct jit *j, uint64_t rip)
{
    j_common(j, flags_wanted(rip, 3));
    j_branch(j, a_b(0), label_of(j, rip));
}

static void jump_if(struct jit *j, unsigned cc, uint64_t rip)
{
    int how = j_cond(j, cc);
    unsigned skip;
    if (how == K_NEVER) return;
    if (how == K_REG) o(j, a_logici(0, L_AND, T0, T0, a_bitmask(0, 1)));
    unsigned to = way_to(j, rip);
    switch (how) {
    case K_ALWAYS: j_branch(j, a_b(0), to); break;
    case K_REG: j_branch(j, a_cbz(0, 1, T0, 0), to); break;
    case K_EQ_VS:
        j_branch(j, a_bcond(C_EQ, 0), to);
        j_branch(j, a_bcond(C_VS, 0), to);
        break;
    case K_NE_VC:
        skip = j_label(j);
        j_branch(j, a_bcond(C_VS, 0), skip);
        j_branch(j, a_bcond(C_NE, 0), to);
        j_place(j, skip);
        break;
    default: j_branch(j, a_bcond((unsigned)how, 0), to);
    }
}

/* to the address in T5 */
static void jump_through_table(struct jit *j, int link)
{
    unsigned miss = j_label(j);
    int64_t pages;
    o(j, a_logic(1, L_EOR, 0, T0, T5, T5, LSR, 12));
    o(j, a_bfm(1, UBFM, T0, T0, 60, TABLE_BITS - 1));
    pages = (int64_t)((uintptr_t)arena >> 12) - (int64_t)(j_pc(j) >> 12);
    o(j, a_adrp(T6, pages));
    o(j, a_add(1, 0, 0, T6, T6, T0, LSL, 0));
    o(j, a_ldp(T6, T1, T6, 0));
    o(j, a_add(1, 1, 0, T6, T6, T5, LSL, 0));
    j_branch(j, a_cbz(1, 1, T6, 0), miss);
    o(j, link ? a_blr(T1) : a_br(T1));
    j_cold(j);
    j_place(j, miss);
    call_stub(j, stub_miss, 0);
    j_hot(j);
}

static void push_return(struct jit *j, uint64_t rip, unsigned t, unsigned t2, unsigned back)
{
    j_const(j, t, rip);
    o(j, a_str_pre(t, G(X_RSP), -8));
    j_branch(j, a_adr(t2, 0), back);
    o(j, a_stp_pre(t, t2, R_SHADOW, -16));
}

static void takes(struct jit *j, uint64_t back)
{
    if (!x64_takes_result(back)) return;
    j_const(j, T0, back);
    o(j, a_str(8, T0, R_CPU, AT_J(JS_TAKES)));
}

static void after_call(struct jit *j, unsigned back)
{
    j_place(j, back);
    j->fk = FK_SUB;
    j->fp = j->mmx = 0;
    j->only8 = j->only4 = 0;
    forget_addresses(j);
}

/* the block of the image's variables, 0: this thread has none yet */
static void thread_block(struct jit *j, unsigned d)
{
    o(j, a_mrs_threads(d));
    o(j, a_logici(1, L_AND, d, d, a_bitmask(1, ~7ull)));
}

/* lea or mov of the variable to rdi, then call *(%rdi) */
static int thread_variable(struct jit *j, const struct xinsn *i)
{
    const struct xinsn *before = i - 1;
    unsigned long key;
    uint64_t offset, at;
    if (!threads_direct || !j->k || i->mod || i->base != X_RDI || i->index != 0xff || i->disp || i->seg || i->pfx) return 0;
    if ((before->op != 0x8d && before->op != 0x8b) || before->mod == 3 || before->base != 0xff || before->index != 0xff || before->seg || before->pfx ||
        before->osz != 8 || before->reg != X_RDI) return 0;
    at = (uint64_t)before->disp;
    if (before->op == 0x8b) {
        if (!x64_image_at(at)) return 0;
        at = *(const uint64_t *)at;
    }
    if (!x64_thread_place(at, &key, &offset) || key > 4095) return 0;
    struct xinsn call = {.rip = i->rip, .next = i->next, .op = OP_THREAD_VARIABLE, .len = i->len, .osz = 8, .base = 0xff, .index = 0xff};
    unsigned none = j_label(j), back = j_label(j);
    thread_block(j, T0);
    o(j, a_ldr(8, T0, T0, 8 * (unsigned)key));
    j_branch(j, a_cbz(1, 0, T0, 0), none);
    j_add(j, rw(j, X_RAX), T0, (int64_t)offset);
    j_interpret_cold(j, &call, none, back);
    j_place(j, back);
    return 1;
}

static void load_target(struct jit *j, const struct xinsn *i)
{
    if (i->mod == 3) o(j, a_mov(1, T5, G(i->rm)));
    else j_load(j, 8, T5, j_mem(j, i, 8));
}

/* 0: not an instruction that goes elsewhere */
static int control(struct jit *j, const struct xinsn *i)
{
    unsigned op = i->op, back, skip;
    uint64_t target = i->next + i->imm;
    switch (op) {
    case 0x70 ... 0x7f:
    case 0x180 ... 0x18f:
        jump_if(j, op & 15, target);
        return 1;
    case 0xe9:
    case 0xeb:
        jump(j, target);
        j->ended = 1;
        return 1;
    case 0xe8:
        if (target == i->next) {
            j_const(j, T5, target);
            o(j, a_str_pre(T5, G(X_RSP), -8));
            j->written |= 1u << X_RSP;
            return 1;
        }
        back = j_label(j);
        j_common(j, flags_wanted(target, 3));
        takes(j, i->next);
        push_return(j, i->next, T5, T6, back);
        j_branch(j, a_bl(0), j_exit(j, target));
        after_call(j, back);
        return 1;
    case 0xc2:
    case 0xc3:
        j_common(j, all_flags ? LV_ALL : LV_NZCV);
        o(j, a_ldr_post(T5, G(X_RSP), 8));
        if (op == 0xc2) j_add(j, G(X_RSP), G(X_RSP), (int64_t)i->imm);
        o(j, a_ldp_post(T6, R_LR, R_SHADOW, 16));
        o(j, a_add(1, 1, 0, T6, T6, T5, LSL, 0));
        skip = j_label(j);
        j_branch(j, a_cbz(1, 1, T6, 0), skip);
        o(j, a_ret(R_LR));
        j_cold(j);
        j_place(j, skip);
        call_stub(j, stub_ret_miss, 0);
        j_hot(j);
        j->ended = 1;
        return 1;
    case 0xff:
        if ((i->reg & 7) == 4) {
            j_common(j, all_flags ? LV_ALL : LV_NZCV);
            load_target(j, i);
            jump_through_table(j, 0);
            j->ended = 1;
            return 1;
        }
        if ((i->reg & 7) != 2) return 0;
        if (thread_variable(j, i)) return 1;
        back = j_label(j);
        j_common(j, all_flags ? LV_ALL : LV_NZCV);
        load_target(j, i);
        takes(j, i->next);
        push_return(j, i->next, T6, R_LR, back);
        jump_through_table(j, 1);
        after_call(j, back);
        return 1;
    case 0xe2:
    case 0xe3:
        if (i->pfx & PFX_67) return 0;
        if (op == 0xe2) o(j, a_addi(1, 1, 0, rw(j, X_RCX), G(X_RCX), 1, 0));
        j_branch(j, a_cbz(1, op == 0xe2, G(X_RCX), 0), way_to(j, target));
        return 1;
    }
    return 0;
}

/* ones that the interpreter ends with a signal, or that go somewhere */
static int stops(const struct xinsn *i)
{
    unsigned op = i->op, g = i->reg & 7;
    if (i->pfx & PFX_LOCK && (!i->has_modrm || i->mod == 3)) return 1;
    switch (op) {
    case 0xe2: case 0xe3: return i->pfx & PFX_67;
    case 0x6c ... 0x6f: case 0xca ... 0xcd: case 0xcf: case 0xe0: case 0xe1: case 0xe4 ... 0xe7: case 0xec ... 0xef:
    case 0xf1: case 0xf4: case 0xfa: case 0xfb: case 0x105: case 0x10b: case 0x134:
        return 1;
    case 0xff: return g == 3 || g == 5 || g == 7;
    }
    return 0;
}

static int backward(const struct jit *j, unsigned k)
{
    const struct xinsn *i = &j->in[k];
    unsigned op = i->op;
    if (k >= j->count) return 0;
    if ((op >= 0x70 && op <= 0x7f) || (op >= 0x180 && op <= 0x18f) || op == 0xe8 || op == 0xe9 || op == 0xeb || (op >= 0xe0 && op <= 0xe3)) return (int64_t)i->imm >= 0 ? 0 : i->next + i->imm == j->start ? 2 : 1;
    return op == 0xff && (i->reg & 7) == 4;
}

/* ---- a whole block ---- */

static void find_live(struct jit *j)
{
    unsigned live = flags_wanted(j->in[j->count - 1].next, 3);
    for (unsigned k = j->count; k-- > 0;) {
        const struct xinsn *i = &j->in[k];
        unsigned op = i->op, reads, kills;
        x64_flag_effects(i, &reads, &kills);
        j->live[k] = (uint8_t)live;
        if ((op >= 0x70 && op <= 0x7f) || (op >= 0x180 && op <= 0x18f) || (op >= 0xe0 && op <= 0xe3)) live |= flags_wanted(i->next + i->imm, 3);
        else if (op == 0xe9 || op == 0xeb) live = flags_wanted(i->next + i->imm, 3);
        else if (op == 0xe8) live = i->imm ? flags_wanted(i->next + i->imm, 3) : live;
        else if (op == 0xc2 || op == 0xc3 || (op == 0xff && ((i->reg & 7) == 2 || (i->reg & 7) == 4))) live = all_flags ? LV_ALL : LV_NZCV;
        else if (stops(i)) live = LV_ALL;
        live = all_flags == 2 ? LV_ALL : (live & ~kills) | reads;
        if (op == 0xe9 || op == 0xeb || op == 0xc2 || op == 0xc3) j->live[k] = (uint8_t)live;
    }
}

static int ends(const struct xinsn *i)
{
    unsigned op = i->op, g = i->reg & 7;
    return op == 0xe9 || op == 0xeb || op == 0xc2 || op == 0xc3 || (op == 0xff && g == 4) || stops(i);
}

static unsigned read_block(struct jit *j, uint64_t rip, unsigned most)
{
    unsigned n = 0;
    uint64_t at = rip;
    while (n < most && x64_is_code(at) && x64_decode(at, &j->in[n])) {
        at = j->in[n].next;
        if (at - rip > MOST_BYTES || at > j->limit) break;
        if (ends(&j->in[n++])) break;
    }
    if (j->compare) { /* what changes the code behind it ends the block, and so does a loop, which may do so */
        for (unsigned k = 0; k + 1 < n; ++k) {
            const struct xinsn *i = &j->in[k];
            int jump = (i->op >= 0x70 && i->op < 0x80) || (i->op >= 0x180 && i->op < 0x190) || (i->op >= 0xe0 && i->op < 0xe4);
            if (jump && (int64_t)i->imm < 0) n = k + 1;
            else if (i->has_modrm && i->mod != 3 && i->base == 0xff && i->index == 0xff && !i->seg && (uint64_t)i->disp + 64 > rip && (uint64_t)i->disp < at) n = k + 1;
        }
    }
    return n;
}

static void one(struct jit *j, const struct xinsn *i)
{
    j->written = 0;
    if (stops(i)) {
        j_common(j, LV_ALL);
        j_const(j, T5, (uint64_t)keep(i));
        call_stub(j, stub_exec_out, 0);
        j->ended = 1;
        return;
    }
    if (!control(j, i)) {
        uint32_t only8 = j->only8, only4 = j->only4;
        if (j_int(j, i)) {
        } else if (i->op >= 0x100 && j_sse(j, i)) {
            j_narrow(j, i, only8, only4);
        } else {
            j_interpret(j, i);
            j->only8 = j->only4 = 0;
        }
        if (j->fk == FK_FCMP && i->op != 0x12e && i->op != 0x12f) {
            unsigned reads, kills;
            x64_flag_effects(i, &reads, &kills);
            if (kills & LV_P) j->fk = FK_SUB; /* nobody reads the others */
        }
    }
    for (unsigned k = 0; k < 2; ++k) {
        struct jea *e = &j->ea[k];
        if ((e->base != 0xff && j->written >> e->base & 1) || (e->index != 0xff && j->written >> e->index & 1)) e->valid = 0;
    }
}

/* the smaller parts overlap */
static void same_code(struct jit *j)
{
    unsigned size = (unsigned)(j->in[j->count - 1].next - j->start), changed = j_label(j), step = 16;
    struct xinsn i = {.rip = j->start, .next = j->start, .op = OP_CHANGED, .len = 1, .imm = size, .base = 0xff, .index = 0xff};
    while (step > size) step /= 2;
    j_const(j, T0, j->start);
    for (unsigned at = 0, last = size - step;; at = at + step < last ? at + step : last) {
        uint64_t v[2] = {0, 0};
        memcpy(v, j->text + at, step);
        if (step == 16) {
            unsigned base = T0, first = at ? V2 : V0;
            if (at > 255 && at & 15) j_add(j, base = T1, T0, at);
            o(j, at & 15 ? a_vldur(16, first, base, base == T1 ? 0 : (int)at) : a_vldr(16, first, T0, at));
            j_vconst(j, V1, v[0], v[1]);
            o(j, a_veor(first, first, V1));
            if (at) o(j, a_vorr(V0, V0, V2));
        } else {
            o(j, a_ldur(step, at ? T2 : T1, T0, (int)at));
            j_const(j, T3, v[0]);
            o(j, a_logic(1, L_EOR, 0, at ? T2 : T1, at ? T2 : T1, T3, LSL, 0));
            if (at) o(j, a_logic(1, L_ORR, 0, T1, T1, T2, LSL, 0));
        }
        if (at == last) break;
    }
    if (step == 16) {
        o(j, a_umaxv(V0, V0));
        o(j, a_fmov_from(0, T1, V0));
    }
    j_branch(j, a_cbz(1, 1, T1, 0), changed);
    j->k = 0;
    j_cold(j);
    j_place(j, changed);
    j_const(j, T5, (uint64_t)keep(&i));
    call_stub(j, stub_exec_out, 0);
    j_hot(j);
}

static int emit(struct jit *j)
{
    int fp = 0, any_call = 0, loop = 0, checked;
    j->side = j->bad = j->ended = 0;
    j->labels = j->fixes = j->lits = j->exits = j->softs = j->spots = j->cold_spots = 0;
    j->code[0].n = j->code[1].n = 0;
    j->fk = FK_SUB;
    j->fp = j->mmx = 0;
    j->only8 = j->only4 = 0;
    j->next_ea = 0;
    forget_addresses(j);
    find_live(j);
    if (x64_ordered) x64_private_read(j->start);
    for (unsigned k = 0; k < j->count; ++k) j->alone[k] = (uint8_t)(private && x64_ordered && x64_private(j->in[k].rip));
    if (x64_ordered && plan) x64_plan_order(j);
    for (unsigned k = 0; k < j->count; ++k) {
        unsigned op = j->in[k].op;
        if (backward(j, k) == 2) loop = 1; /* looks at the start instead */
        if (op == 0xe8 || (op == 0xff && (j->in[k].reg & 7) == 2)) any_call = 1;
        if (!any_call && op >= 0x100 && x64_uses_fp(&j->in[k]) > 0) fp = 1;
    }
    j->entry_label = (uint16_t)j_label(j);
    j_place(j, j->entry_label);
    j->k = 0;
    if (fp) check_fp(j);
    checked = (int)j->code[0].n;
    j->start_label = (uint16_t)j_label(j);
    j_place(j, j->start_label);
    if (j->compare) same_code(j);
    int polled = 0;
    for (j->k = 0; j->k < j->count && !j->ended && !j->bad; ++j->k) {
        const struct xinsn *i = &j->in[j->k];
        j->spot[j->spots++] = (struct jspot){(uint16_t)j->code[0].n, (uint16_t)(i->rip - j->start), (uint8_t)j->fk};
        if (backward(j, j->k + 1) == 1 || (backward(j, j->k) == 1 && !polled) || (loop && !j->k)) {
            poll(j);
            polled = 1;
        } else {
            polled = 0;
        }
        one(j, i);
    }
    j->k = j->count - 1;
    if (!j->ended) jump(j, j->in[j->count - 1].next);
    if (j->bad) return -1;
    return checked;
}

static void allow_writing(int yes) { pthread_jit_write_protect_np(!yes); }
void x64_jit_in_child(void) { allow_writing(0); } /* which may begin with memory that can be written instead of run */

void x64_jit_share(void)
{
    uint32_t *code = (uint32_t *)(arena + TABLE_BYTES);
    x64_solo = 0;
    allow_writing(1);
    for (size_t w = 0; w < CODE / 128; ++w) {
        if (!soft_map[w]) continue;
        for (uint32_t bits = soft_map[w]; bits; bits &= bits - 1) code[32 * w + (unsigned)__builtin_ctz(bits)] ^= A_PLAIN;
        sys_icache_invalidate(&code[32 * w], 128);
    }
    allow_writing(0);
    munmap(soft_map, CODE / 32);
}

int x64_jit_full(void)
{
    struct half *h = now;
    if (h->kept_count + JIT_INSNS * 2 > KEPT / sizeof(struct xinsn)) return 1;
    if (h->hot + 4 * JIT_WORDS <= PIECE_HOT && h->cold + 4 * JIT_WORDS <= PIECE - PIECE_HOT) return 0;
    if (h->piece + 2 * PIECE > room) return 1;
    h->piece += PIECE;
    h->hot = h->cold = 0;
    return 0;
}

int x64_jit_other_half(int free_now)
{
    struct half *h = now == half ? half + 1 : half;
    if (free_now) {
        for (unsigned k = 0; k < h->count; ++k) free(h->blocks[k]);
        if (x64_solo) memset(soft_map + (h->base - (arena + TABLE_BYTES)) / 128, 0, HALF / 128);
        h->count = h->split_count = h->kept_count = 0;
        h->piece = h->hot = h->cold = 0;
    }
    if (h->count) return 0;
    now = h;
    ++turns;
    memset(known, 0, sizeof(known));
    memset(gone_from, 0, sizeof(gone_from));
    memset(near_page, 0, sizeof(near_page));
    x64_jit_forget_targets();
    return 1;
}

static uint32_t *place_of(struct jblock *b, uint32_t label)
{
    return (label >> 31 ? b->cold : b->hot) + (label & 0x7fffffff) - 1;
}

static void hand_over(struct jit *j, struct jblock *b)
{
    struct jcode *cold = &j->code[1];
    uint32_t site_at[JIT_EXITS];
    j->side = 1;
    for (unsigned k = 0; k < j->exits; ++k) {
        unsigned sites = 0;
        j_place(j, j->exit[k].label);
        o(j, A_NOP);
        call_stub(j, stub_link, 1);
        o(j, (uint32_t)j->exit[k].rip);
        o(j, (uint32_t)(j->exit[k].rip >> 32));
        site_at[k] = cold->n + 1;
        for (unsigned f = 0; f < j->fixes; ++f) sites += j->fix[f].label == j->exit[k].label;
        o(j, sites | (j->exit[k].fp ? j->light ? 2u : 1u : 0) << 30);
        for (unsigned f = 0; f < sites; ++f) o(j, 0);
    }
    uint32_t stale = cold->n;
    leave_to(j, b->start);
    unsigned plain = j->lits;
    for (unsigned size = 8; size <= 16; size += 8) {
        for (unsigned k = 0; k < plain; ++k) {
            if (j->lit[k].size != size) continue;
            while (cold->n & (size / 4 - 1)) o(j, A_NOP);
            j_place(j, j->lit[k].label);
            for (unsigned w = 0; w < size / 4; ++w) {
                uint32_t v;
                memcpy(&v, j->lit[k].v + 4 * w, 4);
                o(j, v);
            }
        }
    }
    if (j->bad || j->lits != plain) {
        j->bad = 1;
        return;
    }
    b->hot_words = j->code[0].n;
    b->cold_words = cold->n;
    b->stale = b->cold + stale;
    allow_writing(1);
    memcpy(b->hot, j->code[0].w, 4 * b->hot_words);
    memcpy(b->cold, cold->w, 4 * b->cold_words);
    for (unsigned k = 0; k < j->softs; ++k) {
        size_t n = (size_t)((j->soft[k] >> 31 ? b->cold : b->hot) + (j->soft[k] & 0x7fffffff) - (uint32_t *)(arena + TABLE_BYTES));
        soft_map[n >> 5] |= 1u << (n & 31);
    }
    for (unsigned k = 0; k < j->fixes; ++k) {
        uint32_t *at = place_of(b, (j->fix[k].at & 0x80000000u) | ((j->fix[k].at & 0x7fffffff) + 1)), *to = place_of(b, j->label[j->fix[k].label]);
        *at = distance(*at, to - at);
        for (unsigned x = 0; x < j->exits; ++x) {
            if (j->exit[x].label != j->fix[k].label) continue;
            b->cold[site_at[x]] = (uint32_t)(at - (b->cold + site_at[x]));
            ++site_at[x];
        }
    }
    allow_writing(0);
    sys_icache_invalidate(b->hot, 4 * b->hot_words);
    sys_icache_invalidate(b->cold, 4 * b->cold_words);
}

static void show(const struct jit *j, const struct jblock *b)
{
    fprintf(dump, "block %#llx %u instructions, hot %p %u, cold %p %u\n", b->start, j->count, (void *)b->hot, b->hot_words, (void *)b->cold, b->cold_words);
    for (unsigned k = 0; k < j->count; ++k) {
        fprintf(dump, "x %#llx ", j->in[k].rip);
        for (unsigned n = 0; n < j->in[k].len; ++n) fprintf(dump, "%02x", ((const uint8_t *)j->in[k].rip)[n]);
        fprintf(dump, " %#x\na ", j->live[k]);
        unsigned from = k < j->spots ? j->spot[k].at : b->hot_words, to = k + 1 < j->spots ? j->spot[k + 1].at : b->hot_words;
        for (unsigned n = from; n < to; ++n) fprintf(dump, "%08x ", __builtin_bswap32(b->hot[n]));
        fprintf(dump, "\n");
    }
    fprintf(dump, "c ");
    for (unsigned n = 0; n < b->cold_words; ++n) fprintf(dump, "%08x ", __builtin_bswap32(b->cold[n]));
    fprintf(dump, "\n");
    fflush(dump);
}

static struct jblock **known_at(uint64_t rip) { return &known[(rip * 0x9e3779b97f4a7c15ull) >> 48]; }
static struct jblock **gone_at(uint64_t rip) { return &gone_from[(rip * 0x9e3779b97f4a7c15ull) >> 50]; }

struct jblock *x64_jit_find(uint64_t rip)
{
    struct jblock *b = *known_at(rip);
    while (b && b->start != rip) b = b->next;
    return b;
}

static void change(uint32_t *at, uint32_t insn)
{
    __atomic_store_n(at, insn, __ATOMIC_RELEASE);
    sys_icache_invalidate(at, 4);
}

static void *bigger(void *old, unsigned count, unsigned *room, size_t size)
{
    if (count < *room) return old;
    *room = *room ? 2 * *room : 1024;
    void *new = malloc(*room * size);
    if (old) memcpy(new, old, count * size);
    return new; /* the old one stays for readers without the lock */
}

struct jblock *x64_translate(struct x64_cpu *c, uint64_t rip, uint64_t limit, int compare)
{
    struct jit *j = &work;
    struct half *h = now;
    j->c = c;
    j->start = rip;
    j->limit = limit;
    j->compare = compare;
    j->light = is_light(rip);
    if (compare) memcpy(j->text, (const void *)rip, limit - rip < sizeof(j->text) ? limit - rip : sizeof(j->text));
    page_asked = 0;
    for (unsigned most = JIT_INSNS; most; most /= 2) {
        unsigned kept = h->kept_count;
        j->code[0].base = (uint64_t)(h->base + h->piece + h->hot);
        j->code[1].base = (uint64_t)(h->base + h->piece + PIECE_HOT + h->cold);
        j->count = read_block(j, rip, most);
        if (!j->count) return NULL;
        struct jblock *b = malloc(sizeof(*b) + 3 * (JIT_INSNS + 1) * sizeof(struct jspot));
        *b = (struct jblock){.start = rip, .end = j->in[j->count - 1].next, .hot = (uint32_t *)j->code[0].base, .cold = (uint32_t *)j->code[1].base};
        int checked = emit(j);
        if (compare && memcmp(j->text, (const void *)rip, b->end - rip)) j->bad = 1;
        if (checked >= 0 && !j->bad) hand_over(j, b);
        if (checked < 0 || j->bad) {
            h->kept_count = kept;
            free(b);
            continue;
        }
        b->entry = b->hot;
        b->checked = b->hot + checked;
        b->light = (uint8_t)j->light;
        b->spots = (uint16_t)j->spots;
        b->cold_spots = (uint16_t)j->cold_spots;
        memcpy(b->spot, j->spot, j->spots * sizeof(struct jspot));
        memcpy(b->spot + j->spots, j->cold_spot, j->cold_spots * sizeof(struct jspot));
        b = realloc(b, sizeof(*b) + (j->spots + j->cold_spots) * sizeof(struct jspot));
        h->hot += 4 * b->hot_words;
        h->cold += 4 * ((b->cold_words + 3) & ~3u);
        __atomic_store_n(&h->blocks, bigger(h->blocks, h->count, &h->room, sizeof(b)), __ATOMIC_RELEASE);
        h->blocks[h->count] = b;
        __atomic_store_n(&h->count, h->count + 1, __ATOMIC_RELEASE);
        /* jumps to a block that has changed go straight to the new one */
        allow_writing(1);
        for (struct jblock *old = *gone_at(rip); old; old = old->next) {
            if (old->start != rip) continue;
            change(old->entry, a_b(b->entry - old->entry));
            if (old->checked != old->entry) change(old->checked, a_b((old->light == b->light ? b->checked : b->entry) - old->checked));
        }
        allow_writing(0);
        b->next = *known_at(rip);
        *known_at(rip) = b;
        b->next_near = near_page[rip >> 14 & 4095];
        near_page[rip >> 14 & 4095] = b;
        if (dump) show(j, b);
        return b;
    }
    return NULL;
}

static struct half *half_of(uint64_t pc)
{
    for (unsigned k = 0; k < 2; ++k) if (arena && pc >= (uint64_t)half[k].base && pc < (uint64_t)half[k].base + HALF) return &half[k];
    return NULL;
}

/* the block with this place, and the way that an access across 16 bytes takes stands for the access */
static struct jblock *block_at(uint64_t *pc)
{
    struct half *h = half_of(*pc);
    if (!h) return NULL;
    const struct split *splits = __atomic_load_n(&h->splits, __ATOMIC_ACQUIRE);
    unsigned low = 0, high = __atomic_load_n(&h->split_count, __ATOMIC_ACQUIRE);
    while (low < high) {
        unsigned k = (low + high) / 2;
        if (*pc < splits[k].stub) high = k;
        else low = k + 1;
    }
    if (low && *pc < splits[low - 1].stub + 16) *pc = splits[low - 1].site;
    int cold = (*pc - (uint64_t)h->base) % PIECE >= PIECE_HOT;
    struct jblock *const *all = __atomic_load_n(&h->blocks, __ATOMIC_ACQUIRE);
    low = 0;
    high = __atomic_load_n(&h->count, __ATOMIC_ACQUIRE);
    while (low < high) {
        unsigned k = (low + high) / 2;
        if (*pc < (uint64_t)(cold ? all[k]->cold : all[k]->hot)) high = k;
        else low = k + 1;
    }
    if (!low) return NULL;
    struct jblock *b = all[low - 1];
    return (*pc - (uint64_t)(cold ? b->cold : b->hot)) / 4 < (cold ? b->cold_words : b->hot_words) ? b : NULL;
}

int x64_jit_has(uint64_t pc) { return half_of(pc) != NULL; }
int x64_jit_is_stub(uint64_t pc) { return arena && pc - (uint64_t)arena - TABLE_BYTES < STUBS; }

void x64_jit_resume(struct x64_cpu *c, struct xlevel *l)
{
    ((void (*)(struct x64_cpu *, struct xlevel *))(void *)stub_resume)(c, l);
    __builtin_unreachable();
}

int x64_jit_split(uint64_t pc)
{
    uint32_t *site = (uint32_t *)pc, insn = *site;
    struct half *h = half_of(pc);
    if (!h) return 0;
    if ((insn & 0x3f200c00) != 0x19000000) return (insn & 0x7c000000) == 0x14000000; /* another thread was first */
    struct half *writer = now;
    if (h != writer || writer->cold + 16 > PIECE - PIECE_HOT) return 0;
    uint32_t *stub = (uint32_t *)(h->base + h->piece + PIECE_HOT + h->cold);
    int store = !(insn & 0x00c00000);
    allow_writing(1);
    stub[0] = store ? A_DMB_ISH : insn ^ A_PLAIN;
    stub[1] = store ? insn ^ A_PLAIN : A_DMB_ISHLD;
    stub[2] = a_b(site + 1 - (stub + 2));
    sys_icache_invalidate(stub, 16);
    h->cold += 16;
    __atomic_store_n(&h->splits, bigger(h->splits, h->split_count, &h->split_room, sizeof(struct split)), __ATOMIC_RELEASE);
    h->splits[h->split_count] = (struct split){(uint64_t)stub, pc};
    __atomic_store_n(&h->split_count, h->split_count + 1, __ATOMIC_RELEASE);
    change(site, a_b(stub - site));
    allow_writing(0);
    return 1;
}

static void set_target(uint64_t rip, const uint32_t *code)
{
    struct target *t = (struct target *)arena + ((rip ^ rip >> 12) & ((1 << TABLE_BITS) - 1));
    if (!code && __atomic_load_n(&t->rip, __ATOMIC_RELAXED) != rip) return;
    unsigned __int128 v = code ? (unsigned __int128)(uint64_t)code << 64 | rip : 0;
    __atomic_store_n((unsigned __int128 *)t, v, __ATOMIC_RELEASE);
}

void x64_jit_forget_targets(void)
{
    if (!arena) return;
    for (unsigned k = 0; k < 1u << TABLE_BITS; ++k) {
        struct target *t = (struct target *)arena + k;
        if (t->code) __atomic_store_n((unsigned __int128 *)t, 0, __ATOMIC_RELEASE);
    }
    for (unsigned k = 0; k < 1u << METHOD_BITS; ++k) {
        struct method *m = (struct method *)(arena + METHODS_AT) + k;
        if (m->to) m->to = 0;
    }
    memset(live_known, 0, sizeof(live_known));
}

void x64_jit_set_method(uint64_t code, uint64_t selector, const uint32_t *to, int how)
{
    struct method *m = (struct method *)(arena + METHODS_AT) + ((code >> 2 ^ code >> 14 ^ selector >> 3) & ((1 << METHOD_BITS) - 1));
    uint64_t v = to ? (uint64_t)to : ((how & ~X64_NO_STACK_BLOCK) == X64_DIRECT ? 1 : 3) | (how & X64_NO_STACK_BLOCK ? 4 : 0);
    m->to = 0;
    atomic_thread_fence(memory_order_seq_cst);
    m->code = code;
    m->selector = selector;
    m->sum = code ^ selector ^ v;
    atomic_thread_fence(memory_order_seq_cst);
    m->to = v;
}

int x64_jit_target_host(uint64_t function)
{
    int how = x64_direct(function);
    set_target(function, how ? stub_direct[how] : stub_host);
    return how;
}

void x64_jit_drop(uint64_t start, uint64_t end, void (*gone)(struct jblock *b))
{
    int any = 0;
    uint64_t first = (start - MOST_BYTES) >> 14, pages = ((end - 1) >> 14) - first + 1;
    if (!arena) return;
    for (uint64_t k = 0; k < pages && k < 4096; ++k) {
        for (struct jblock **p = &near_page[(first + k) & 4095], *b; (b = *p);) {
            if (b->start >= end || b->end <= start) {
                p = &b->next_near;
                continue;
            }
            *p = b->next_near;
            if (!any++) allow_writing(1);
            for (struct jblock **k = known_at(b->start); *k; k = &(*k)->next) {
                if (*k != b) continue;
                *k = b->next;
                break;
            }
            b->next = *gone_at(b->start);
            *gone_at(b->start) = b;
            change(b->entry, a_b(b->stale - b->entry));
            if (b->checked != b->entry) change(b->checked, a_b(b->stale - b->checked));
            set_target(b->start, NULL);
            gone(b);
        }
    }
    if (any) allow_writing(0);
    memset(live_known, 0, sizeof(live_known));
    x64_private_drop(start, end);
}

/* ---- the ways between translated code and the rest ---- */

uint64_t x64_raw_flags(struct x64_cpu *c)
{
    uint64_t raw = c->translated[JS_NZCV], f = 0;
    if (raw >> 31 & 1) f |= F_SF;
    if (raw >> 30 & 1) f |= F_ZF;
    if (!(raw >> 29 & 1)) f |= F_CF;
    if (raw >> 28 & 1) f |= F_OF;
    if (!__builtin_parity(c->translated[JS_PF] & 0xff)) f |= F_PF;
    return f | (c->translated[JS_AF] & F_AF);
}

void x64_raw_store(struct x64_cpu *c, uint64_t f)
{
    c->translated[JS_NZCV] = (f & F_SF ? 1u << 31 : 0) | (f & F_ZF ? 1u << 30 : 0) | (f & F_CF ? 0 : 1u << 29) | (f & F_OF ? 1u << 28 : 0);
    c->translated[JS_PF] = !(f & F_PF);
    c->translated[JS_AF] = f & F_AF;
}

/* FPCR for the program's MXCSR */
static uint64_t fpcr_for(uint32_t mxcsr)
{
    static const uint8_t mode[4] = {0, 2, 1, 3};
    uint64_t v = 1ull << host_mark | (uint64_t)mode[mxcsr >> 13 & 3] << 22 | (mxcsr & (x64_afp ? 0x8000 : 0x8040) ? 1u << 24 : 0); /* without AFP one of them does what both do */
    if (x64_afp) v |= 1 << 2 | (mxcsr & 0x40 ? 1 : 0);
    return v;
}

static void set_modes(struct x64_cpu *c)
{
    c->translated[JS_FPCR] = fpcr_for(c->mxcsr);
    c->translated[JS_MODES] = c->mxcsr & 0xe040;
}

/* X64_JIT_COUNTS: how often the interpreter carried out which instruction */
static uint64_t (*counts)[4][16];

static void show_counts(void)
{
    for (unsigned op = 0; op < 0x400; ++op)
        for (unsigned p = 0; p < 4; ++p)
            for (unsigned g = 0; g < 16; ++g)
                if (counts[op][p][g]) fprintf(stderr, "%llu %03x prefix %u /%u%s\n", counts[op][p][g], op, p, g & 7, g & 8 ? " memory" : "");
    fprintf(stderr, "%u changes of the half\n", turns);
}

/* 1: it has changed code, and what follows may be old */
static int carry_out(struct x64_cpu *c, const struct xinsn *i)
{
    struct xengine *e = E(c);
    if (counts) ++counts[i->op & 0x3ff][i->pfx & PFX_F3 ? 2 : i->pfx & PFX_F2 ? 3 : i->pfx & PFX_66 ? 1 : 0][(i->reg & 7) | (i->has_modrm && i->mod != 3) << 3];
    e->lf_op = LF_RAW;
    e->at = i;
    c->rip = i->next;
    x64_exec(c, i);
    e->at = NULL;
    if (e->lf_op != LF_RAW) {
        x64_raw_store(c, x64_flags(c));
        e->lf_op = LF_RAW;
    }
    if (i->op == 0x1ae) set_modes(c);
    int changed = e->changed;
    e->changed = 0;
    return changed;
}

static const uint32_t *continue_at(struct x64_cpu *c, uint64_t rip, uint32_t *data)
{
    c->rip = rip;
    E(c)->lf_op = LF_RAW;
    return c->wanted ? NULL : x64_jit_goes_to(rip, data);
}

static const uint32_t *link_exit(struct x64_cpu *c, uint32_t *data) { return continue_at(c, data[0] | (uint64_t)data[1] << 32, data); }

static const uint32_t *find_target(struct x64_cpu *c, uint64_t rip)
{
    const uint32_t *to = continue_at(c, rip, NULL);
    if (to) set_target(rip, to);
    else if (rip == X64_RETURN) set_target(rip, stub_out);
    else if (!x64_is_code(rip)) set_target(rip, stub_host);
    return to;
}

void x64_jit_link(uint32_t *data, const struct jblock *b)
{
    uint32_t *slot = data - 2;
    const uint32_t *to = data[2] >> 30 == (b->light ? 2 : 1) ? b->checked : b->entry;
    allow_writing(1);
    change(slot, a_b(to - slot));
    for (unsigned n = data[2] & 0x3fffffff, k = 0; k < n; ++k) {
        uint32_t *site = data + 3 + k + (int32_t)data[3 + k];
        if (reaches(*site, to - site)) change(site, distance(*site, to - site));
    }
    allow_writing(0);
}

static void put_registers(struct jit *j, int load)
{
    for (unsigned n = 0; n < 16; n += 2) o(j, load ? a_ldp(G(n), G(n + 1), R_CPU, (int)AT_R(n)) : a_stp(G(n), G(n + 1), R_CPU, (int)AT_R(n)));
    for (unsigned n = 0; n < 16; n += 2) o(j, load ? a_vldp(VX(n), VX(n + 1), R_CPU, (int)AT_X(n)) : a_vstp(VX(n), VX(n + 1), R_CPU, (int)AT_X(n)));
    if (load) {
        o(j, a_ldr(8, T0, R_CPU, AT_J(JS_NZCV)));
        o(j, a_msr_nzcv(T0));
        o(j, a_ldr(8, R_PF, R_CPU, AT_J(JS_PF)));
        o(j, a_ldr(8, R_SHADOW, R_CPU, AT_J(JS_SHADOW)));
    } else {
        o(j, a_mrs_nzcv(T0));
        o(j, a_str(8, T0, R_CPU, AT_J(JS_NZCV)));
        o(j, a_str(8, R_PF, R_CPU, AT_J(JS_PF)));
        o(j, a_str(8, R_SHADOW, R_CPU, AT_J(JS_SHADOW)));
    }
}

static void host_fp(struct jit *j)
{
    o(j, a_mrs_fpcr(T0));
    o(j, a_tbz(0, T0, host_mark, 2));
    o(j, a_msr_fpcr(ZR));
}

static void call_c(struct jit *j, void *function)
{
    uint64_t v = (uint64_t)function;
    o(j, a_movz(1, T6, (unsigned)v, 0));
    for (unsigned k = 1; k < 3; ++k) o(j, a_movk(1, T6, (unsigned)(v >> (16 * k)), k));
    o(j, a_blr(T6));
}

/* ---- exceptions of the system on their way through translated code ---- */

static void caught(struct x64_cpu *c, void *exception, struct xlevel *level)
{
    E(c)->level = level;
    c->translated[JS_DIRECT] = 0;
    X64_THREAD(c)->in_system = 0;
    x64_caught(c, exception);
    x64_resume(c);
}

static _Unwind_Reason_Code translated_personality(int version, _Unwind_Action actions, uint64_t class, struct _Unwind_Exception *exception, struct _Unwind_Context *context)
{
    uint64_t at = _Unwind_GetIP(context);
    if (at < (uint64_t)stub_direct[X64_DIRECT] || at >= (uint64_t)direct_end) return _URC_CONTINUE_UNWIND; /* the dispatcher has done what is to be done */
    if (actions & _UA_SEARCH_PHASE) return _URC_HANDLER_FOUND;
    if (!(actions & _UA_HANDLER_FRAME)) return _URC_CONTINUE_UNWIND;
    _Unwind_SetGR(context, 0, (uint64_t)exception);
    _Unwind_SetIP(context, (uint64_t)stub_caught);
    return _URC_INSTALL_CONTEXT;
}

extern void __register_frame(const void *);
extern void objc_msgLookup(void), objc_msgLookupSuper2(void), objc_retain(void), objc_retainAutoreleasedReturnValue(void);
extern void *_NSConcreteStackBlock[];

/* All of it runs with the frame of stub_enter, and x29 is the address of it. */
static void describe_frame(uint8_t *code)
{
    static uint8_t table[128] __attribute__((aligned(8)));
    uint8_t *p = table + 4;
    uint32_t size;
    uint64_t at;
    memcpy(p, (uint8_t[]){0, 0, 0, 0, 1, 'z', 'P', 'R', 0, 4, 0x78, R_LR, 10, 0}, 14);
    at = (uint64_t)translated_personality;
    memcpy(p + 14, &at, 8);
    p += 22;
    memcpy(p, (uint8_t[]){0, 0x0c, 29, 0x80 | (FRAME & 127), FRAME >> 7, 0x80 | 29, FRAME / 8, 0x80 | 30, FRAME / 8 - 1}, 9);
    p += 9;
    for (unsigned n = 0; n < 10; ++n) {
        *p++ = (uint8_t)(0x80 | (19 + n));
        *p++ = (uint8_t)(FRAME / 8 - 2 - n);
    }
    while ((p - table) & 7) *p++ = 0;
    size = (uint32_t)(p - table - 4);
    memcpy(table, &size, 4);
    static uint8_t entry[40] __attribute__((aligned(8)));
    _Static_assert(sizeof(table) == 128, "");
    /* the entry has to follow the description, at a distance of less than 4 GB */
    size = 28;
    memcpy(entry, &size, 4);
    size = (uint32_t)(entry + 4 - table);
    memcpy(entry + 4, &size, 4);
    at = (uint64_t)code;
    memcpy(entry + 8, &at, 8);
    at = CODE;
    memcpy(entry + 16, &at, 8);
    __register_frame(entry);
}

static uint32_t *here(struct jit *j) { return (uint32_t *)j_pc(j); }

/* The frame of all translated code, from x29: that and x30, x19 to x28, the address of the level, and the level itself when
   stub_called has made it. */
enum { AT_LEVEL_ADDRESS = 96, AT_LEVEL = 112 };
#define AT_L(field) (AT_LEVEL + (unsigned)offsetof(struct xlevel, field))
_Static_assert(AT_LEVEL + sizeof(struct xlevel) == FRAME, "");

enum { AT_IN_SYSTEM = offsetof(struct x64_thread, in_system), AT_HANDED = offsetof(struct x64_cpu, handed_over) };

/* with another rounding the dispatcher does it */
static void only_usual(struct jit *j, unsigned usual)
{
    o(j, a_ldr(4, T0, R_CPU, offsetof(struct x64_cpu, mxcsr)));
    o(j, a_bfm(0, UBFM, T1, T0, 13, 15));
    o(j, a_bfm(0, UBFM, T0, T0, 6, 6));
    o(j, a_logic(0, L_ORR, 0, T0, T0, T1, LSL, 0));
    j_branch(j, a_cbz(0, 0, T0, 0), usual);
}

static void only_nearest(struct jit *j)
{
    unsigned usual = j_label(j);
    o(j, a_ldr(4, T0, R_CPU, offsetof(struct x64_cpu, mxcsr)));
    o(j, a_bfm(0, UBFM, T0, T0, 13, 14));
    j_branch(j, a_cbz(0, 0, T0, 0), usual);
    call_stub(j, stub_host, 0);
    j_place(j, usual);
}

/* NE afterwards, in T0: somebody wants something */
static void from_system(struct jit *j)
{
    o(j, a_str(4, ZR, R_CPU, AT_IN_SYSTEM));
    o(j, a_str(8, ZR, R_CPU, AT_J(JS_DIRECT)));
    o(j, a_ldr(4, T0, R_CPU, offsetof(struct x64_cpu, wanted)));
}

/* Before a function of the system runs in the place of translated code: its arguments are where it looks for them, and
   what a callback, a signal or an exception needs to know goes to memory. From here on a signal is delivered at once; one
   that came before goes to the dispatcher, as the function may wait for it. */
static void to_system(struct jit *j)
{
    unsigned ready = j_label(j);
    o(j, a_stp(G(X_RBX), G(X_RSP), R_CPU, (int)AT_R(X_RBX)));
    o(j, a_str(8, G(X_RBP), R_CPU, AT_R(X_RBP)));
    o(j, a_stp(G(12), G(13), R_CPU, (int)AT_R(12)));
    o(j, a_stp(G(14), G(15), R_CPU, (int)AT_R(14)));
    o(j, a_str(8, R_SHADOW, R_CPU, AT_J(JS_SHADOW)));
    o(j, a_str(8, T5, R_CPU, offsetof(struct x64_cpu, rip)));
    o(j, a_movz(0, T0, 1, 0));
    o(j, a_str(8, T0, R_CPU, AT_J(JS_DIRECT)));
    o(j, a_str(4, T0, R_CPU, AT_IN_SYSTEM));
    o(j, a_ldr(4, T0, R_CPU, offsetof(struct x64_cpu, wanted)));
    j_branch(j, a_cbz(0, 0, T0, 0), ready);
    from_system(j);
    call_stub(j, stub_host, 0);
    j_place(j, ready);
}

/* as ret does it */
static void go_back(struct jit *j)
{
    unsigned miss = j_label(j);
    o(j, a_ldr_post(T5, G(X_RSP), 8));
    o(j, a_ldp_post(T6, R_LR, R_SHADOW, 16));
    o(j, a_add(1, 1, 0, T6, T6, T5, LSL, 0));
    j_branch(j, a_cbz(1, 1, T6, 0), miss);
    o(j, a_ret(R_LR));
    j_place(j, miss);
    call_stub(j, stub_ret_miss, 0);
}

/* the function in T5, after to_system */
static void system_function(struct jit *j, int with_stack)
{
    unsigned taken = j_label(j), back = j_label(j), wanted = j_label(j);
    if (with_stack) {
        o(j, a_ldp(6, 7, G(X_RSP), 8));
        o(j, a_addi(1, 1, 0, SP, SP, 64, 0));
        for (int k = 0; k < 4; ++k) {
            o(j, a_ldp(T1, T2, G(X_RSP), 24 + 16 * k));
            o(j, a_stp(T1, T2, SP, 16 * k));
        }
    }
    o(j, a_ldr(8, T0, R_CPU, AT_J(JS_TAKES)));
    o(j, a_ldr(8, T1, G(X_RSP), 0));
    o(j, a_add(1, 1, 0, T0, T0, T1, LSL, 0));
    j_branch(j, a_cbz(1, 0, T0, 0), taken);
    o(j, a_blr(T5));
    j_place(j, back);
    if (with_stack) o(j, a_addi(1, 0, 0, SP, SP, 64, 0));
    o(j, a_mov(1, G(X_RAX), 0));
    o(j, a_mov(1, G(X_RDX), 1));
    from_system(j);
    j_branch(j, a_cbz(0, 1, T0, 0), wanted);
    go_back(j);
    j_place(j, wanted);
    o(j, a_ldr_post(T5, G(X_RSP), 8));
    o(j, a_addi(1, 0, 0, R_SHADOW, R_SHADOW, 16, 0));
    call_stub(j, stub_out, 0);
    j_place(j, taken);
    o(j, a_blr(T5));
    o(j, a_mov(1, 29, 29)); /* the runtime looks for this */
    call_c(j, objc_retainAutoreleasedReturnValue);
    o(j, a_str(8, 0, R_CPU, AT_HANDED));
    j_branch(j, a_b(0), back);
}

static void make_message(struct jit *j, int super, int structure, uint32_t *const native[2])
{
    unsigned nil = j_label(j), miss = j_label(j), system = j_label(j), with_stack = j_label(j), any = j_label(j);
    unsigned first = G(structure ? X_RSI : X_RDI), selector = G(structure ? X_RDX : X_RSI), object = first;
    stub_direct[structure ? super ? X64_MESSAGE_SUPER_STRUCTURE : X64_MESSAGE_STRUCTURE : super ? X64_MESSAGE_SUPER : X64_MESSAGE] = here(j);
    only_nearest(j);
    if (super) o(j, a_ldr(8, object = T0, first, 0));
    j_branch(j, a_cbz(1, 0, object, 0), nil);
    to_system(j);
    host_fp(j);
    if (super || structure) o(j, a_stp_pre(first, G(X_RDI), SP, -16)); /* the lookup may run code of the program */
    if (structure) {
        o(j, a_mov(1, 0, first));
        o(j, a_mov(1, 1, selector));
    }
    /* keeps the arguments, and gives the code in x17. After the other one x0 is the object. */
    call_c(j, super ? (void *)objc_msgLookupSuper2 : (void *)objc_msgLookup);
    if (structure) o(j, a_mov(1, first, 0));
    if (super || structure) o(j, a_ldp_post(EA0, structure ? G(X_RDI) : T0, SP, 16));
    o(j, a_ldr(4, T0, R_CPU, offsetof(struct x64_cpu, wanted)));
    j_branch(j, a_cbz(0, 1, T0, 0), miss);
    o(j, a_lsri(1, T0, T6, 2));
    o(j, a_logic(1, L_EOR, 0, T0, T0, T6, LSR, 14));
    o(j, a_logic(1, L_EOR, 0, T0, T0, selector, LSR, 3));
    o(j, a_bfm(1, UBFM, T0, T0, 59, METHOD_BITS - 1));
    o(j, a_adrp(T5, (int64_t)((uintptr_t)(arena + METHODS_AT) >> 12) - (int64_t)(j_pc(j) >> 12)));
    o(j, a_add(1, 0, 0, T5, T5, T0, LSL, 0));
    o(j, a_ldp(T1, T2, T5, 0));
    o(j, a_ldp(T3, T4, T5, 16));
    o(j, a_logic(1, L_EOR, 0, T0, T1, T2, LSL, 0));
    o(j, a_logic(1, L_EOR, 0, T0, T0, T3, LSL, 0));
    o(j, a_logic(1, L_EOR, 0, T0, T0, T4, LSL, 0));
    o(j, a_logic(1, L_EOR, 0, T1, T1, T6, LSL, 0));
    o(j, a_logic(1, L_EOR, 0, T2, T2, selector, LSL, 0));
    o(j, a_logic(1, L_ORR, 0, T0, T0, T1, LSL, 0));
    o(j, a_logic(1, L_ORR, 0, T0, T0, T2, LSL, 0));
    j_branch(j, a_cbz(1, 1, T0, 0), miss);
    j_branch(j, a_cbz(1, 0, T3, 0), miss);
    o(j, a_mov(1, T5, T6));
    j_branch(j, a_tbz(1, T3, 0, 0), system);
    from_system(j);
    j_branch(j, a_cbz(0, 1, T0, 0), miss);
    o(j, a_br(T3));
    j_place(j, system);
    if (!structure) {
        j_branch(j, a_tbz(0, T3, 2, 0), any);
        j_branch(j, a_tbz(1, G(X_RDI), 63, 0), any);
        o(j, a_ldr(8, T0, G(X_RDI), 0));
        j_const(j, T1, (uint64_t)_NSConcreteStackBlock);
        o(j, a_add(1, 1, 0, T0, T0, T1, LSL, 0));
        j_branch(j, a_cbz(1, 0, T0, 0), miss);
        j_place(j, any);
        j_branch(j, a_tbz(1, T3, 1, 0), with_stack);
        call_stub(j, native[0], 0);
        j_place(j, with_stack);
        call_stub(j, native[1], 0);
    }
    j_place(j, miss);
    from_system(j);
    if (super) o(j, a_mov(1, first, EA0));
    o(j, a_ldr(8, T5, R_CPU, offsetof(struct x64_cpu, rip)));
    call_stub(j, stub_host, 0);
    j_place(j, nil);
    if (structure) {
        o(j, a_mov(1, G(X_RAX), G(X_RDI)));
    } else {
        o(j, a_movz(1, G(X_RAX), 0, 0));
        o(j, a_movz(1, G(X_RDX), 0, 0));
        o(j, a_vzero(VX(0)));
        o(j, a_vzero(VX(1)));
    }
    go_back(j);
}

static void make_direct(struct jit *j)
{
    uint32_t *native[2];
    unsigned miss, mine;
    for (int k = 0; k < 2; ++k) {
        stub_direct[k ? X64_DIRECT_STACK : X64_DIRECT] = here(j);
        only_nearest(j);
        to_system(j);
        host_fp(j);
        native[k] = here(j);
        system_function(j, k);
    }

    mine = j_label(j);
    stub_direct[X64_DIRECT_MODE] = here(j);
    only_usual(j, mine);
    call_stub(j, stub_direct[X64_DIRECT], 0);
    j_place(j, mine);
    to_system(j);
    call_stub(j, native[0], 0);

    for (int k = 0; k < 4; ++k) make_message(j, k & 1, k >> 1, native);

    /* objc_autoreleaseReturnValue when the caller has said that it takes the object */
    stub_direct[X64_GIVE] = here(j);
    miss = j_label(j);
    o(j, a_ldr(8, T0, R_CPU, AT_J(JS_TAKES)));
    o(j, a_ldr(8, T1, G(X_RSP), 0));
    o(j, a_add(1, 1, 0, T0, T0, T1, LSL, 0));
    j_branch(j, a_cbz(1, 1, T0, 0), miss);
    o(j, a_str(8, G(X_RDI), R_CPU, AT_HANDED));
    o(j, a_mov(1, G(X_RAX), G(X_RDI)));
    go_back(j);
    j_place(j, miss);
    call_stub(j, stub_host, 0);

    /* objc_retainAutoreleasedReturnValue */
    stub_direct[X64_TAKE] = here(j);
    miss = j_label(j);
    o(j, a_ldr(8, T0, R_CPU, AT_HANDED));
    o(j, a_str(8, ZR, R_CPU, AT_HANDED));
    o(j, a_mov(1, G(X_RAX), G(X_RDI)));
    o(j, a_add(1, 1, 0, T0, T0, G(X_RDI), LSL, 0));
    j_branch(j, a_cbz(1, 0, T0, 0), miss);
    uint64_t next = (uint64_t)objc_retain;
    o(j, a_movz(1, T5, (unsigned)next, 0));
    for (unsigned n = 1; n < 3; ++n) o(j, a_movk(1, T5, (unsigned)(next >> (16 * n)), n));
    call_stub(j, stub_direct[X64_DIRECT], 0);
    j_place(j, miss);
    go_back(j);

    /* a variable of the thread whose descriptor is at rdi */
    miss = j_label(j);
    stub_direct[X64_THREAD_VARIABLE] = here(j);
    if (threads_direct) {
        o(j, a_ldr(8, T0, G(X_RDI), 8));
        j_const(j, T1, offsetof(struct x64_image, thread_key));
        o(j, a_ldrx(T0, T0, T1, 0));
        thread_block(j, T1);
        o(j, a_ldrx(T0, T1, T0, 1));
        j_branch(j, a_cbz(1, 0, T0, 0), miss);
        o(j, a_ldr(8, T1, G(X_RDI), 16));
        o(j, a_add(1, 0, 0, G(X_RAX), T0, T1, LSL, 0));
        go_back(j);
    }
    j_place(j, miss);
    call_stub(j, stub_host, 0);
    direct_end = here(j);
}

static void save_registers(struct jit *j)
{
    o(j, a_stp_pre(29, 30, SP, -FRAME));
    o(j, a_addi(1, 0, 0, 29, SP, 0, 0));
    for (unsigned n = 0; n < 5; ++n) o(j, a_stp(19 + 2 * n, 20 + 2 * n, SP, (int)(16 + 16 * n)));
}

static void leave_frame(struct jit *j)
{
    for (unsigned n = 0; n < 5; ++n) o(j, a_ldp(19 + 2 * n, 20 + 2 * n, SP, (int)(16 + 16 * n)));
    o(j, a_ldp_post(29, 30, SP, FRAME));
    o(j, a_ret(30));
}

/* A function of the system that translated code waits for calls the program: entry.S, x64_entered, x64_enter and stub_enter in
   one. x17: the slot. The arguments are where Intel's code has them. A signal is delivered at once as long as in_system is set,
   and waits from then on. */
static void make_called(struct jit *j, unsigned narrow, int stack)
{
    unsigned slow = j_label(j), busy = j_label(j), miss = j_label(j), back = j_label(j), out = j_label(j), late = j_label(j);
    unsigned cpu = T2, rsp = T3, new = T4, in_system = EA0, e = EA1;
    uint64_t end = X64_RETURN;
    stub_called[stack][narrow] = here(j);
    thread_block(j, T0);
    o(j, a_ldr(8, cpu, T0, 8 * (unsigned)x64_thread_key()));
    j_branch(j, a_cbz(1, 0, cpu, 0), slow);
    o(j, a_ldr(8, T0, cpu, AT_J(JS_DIRECT)));
    o(j, a_ldr(8, rsp, cpu, AT_R(X_RSP)));
    j_branch(j, a_cbz(1, 0, T0, 0), slow);
    o(j, a_addi(1, 1, 0, new, rsp, stack ? 128 + 80 : 128, 0));
    o(j, a_logici(1, L_AND, new, new, a_bitmask(1, ~15ull)));
    if (stack) {
        o(j, a_stp(6, 7, new, 0));
        for (int k = 0; k < 4; ++k) {
            o(j, a_ldp(T0, T1, SP, 16 * k));
            o(j, a_stp(T0, T1, new, 16 + 16 * k));
        }
    }
    for (unsigned k = 0; k < 3; ++k) o(j, k ? a_movk(1, T1, (unsigned)(end >> (16 * k)) & 0xffff, k) : a_movz(1, T1, end & 0xffff, 0));
    o(j, a_str_pre(T1, new, -8));
    o(j, a_ldr(4, in_system, cpu, AT_IN_SYSTEM));
    o(j, a_str(4, ZR, cpu, AT_IN_SYSTEM));
    o(j, a_str(8, ZR, cpu, AT_J(JS_DIRECT)));
    o(j, a_ldr(4, T0, cpu, offsetof(struct x64_cpu, wanted)));
    o(j, a_mrs_fpcr(T5));
    o(j, a_logic(1, L_ORR, 0, T0, T0, T5, LSL, 0));
    j_branch(j, a_cbz(1, 1, T0, 0), busy);

    save_registers(j);
    o(j, a_mov(1, R_CPU, cpu));
    o(j, a_mov(1, G(X_RSP), new));
    o(j, a_ldr(8, T5, T6, offsetof(struct slot, entry)));
    o(j, a_ldr(8, e, R_CPU, offsetof(struct x64_cpu, engine)));
    o(j, a_ldr(8, T5, T5, offsetof(struct entry, function)));

    o(j, a_ldr(8, T0, e, offsetof(struct xengine, level)));
    o(j, a_ldr(8, R_SHADOW, R_CPU, AT_J(JS_SHADOW)));
    o(j, a_ldr(8, T2, e, offsetof(struct xengine, seen)));
    o(j, a_ldr(8, T4, e, offsetof(struct xengine, serial)));
    o(j, a_ldr(8, T6, R_CPU, offsetof(struct x64_cpu, rip)));
    o(j, a_stp(T0, G(X_RSP), SP, AT_L(outer)));
    o(j, a_ldr(4, T0, T0, offsetof(struct xlevel, held)));
    o(j, a_addi(1, 0, 0, T4, T4, 1, 0));
    o(j, a_stp(R_SHADOW, T2, SP, AT_L(returns)));
    o(j, a_str(8, T4, e, offsetof(struct xengine, serial)));
    o(j, a_stp(T4, rsp, SP, AT_L(serial)));
    o(j, a_stp(T6, ZR, SP, AT_L(caller_rip)));
    o(j, a_movz(1, T2, 1, 0));
    o(j, a_str(4, T0, SP, AT_L(held)));
    o(j, a_str(4, T2, SP, AT_L(direct)));
    o(j, a_movz(1, T2, 1 + narrow, 0));
    o(j, a_str(4, in_system, SP, AT_L(in_system)));
    o(j, a_str(4, T2, SP, AT_L(kind)));
    o(j, a_addi(1, 0, 0, T0, SP, AT_LEVEL, 0));
    o(j, a_movz(0, T2, LF_RAW, 0));
    o(j, a_str(8, T0, SP, AT_LEVEL_ADDRESS));
    o(j, a_str(8, T0, e, offsetof(struct xengine, level)));
    o(j, a_str(1, T2, e, offsetof(struct xengine, lf_op)));

    j_branch(j, a_adr(T0, 0), back);
    o(j, a_ldr(8, G(X_RBX), R_CPU, AT_R(X_RBX)));
    o(j, a_ldr(8, G(X_RBP), R_CPU, AT_R(X_RBP)));
    o(j, a_ldp(G(12), G(13), R_CPU, (int)AT_R(12)));
    o(j, a_ldp(G(14), G(15), R_CPU, (int)AT_R(14)));
    o(j, a_stp_pre(T1, T0, R_SHADOW, -16));
    o(j, a_movz(0, G(X_RAX), 8, 0));
    o(j, a_movz(0, R_PF, 1, 0));
    o(j, a_logic(1, L_EOR, 0, T0, T5, T5, LSR, 12));
    o(j, a_bfm(1, UBFM, T0, T0, 60, TABLE_BITS - 1));
    o(j, a_adrp(T6, (int64_t)((uintptr_t)arena >> 12) - (int64_t)(j_pc(j) >> 12)));
    o(j, a_add(1, 0, 0, T6, T6, T0, LSL, 0));
    o(j, a_ldp(T6, T1, T6, 0));
    o(j, a_add(1, 1, 0, T6, T6, T5, LSL, 0));
    j_branch(j, a_cbz(1, 1, T6, 0), miss);
    o(j, a_blr(T1));

    /* T5: rip. Only the frame tells who has called. */
    j_place(j, back);
    o(j, a_ldr(4, T0, 29, AT_L(kind)));
    o(j, a_ldr(4, in_system, 29, AT_L(in_system)));
    o(j, a_addi(0, 1, 0, T0, T0, 1 + narrow, 0));
    o(j, a_movz(0, T1, 1, 0));
    j_branch(j, a_cbz(0, 1, T0, 0), out);
    o(j, a_str(8, T1, R_CPU, AT_J(JS_DIRECT)));
    o(j, a_str(4, in_system, R_CPU, AT_IN_SYSTEM));
    o(j, a_ldr(4, T0, R_CPU, offsetof(struct x64_cpu, wanted)));
    j_branch(j, a_cbz(0, 1, T0, 0), late);
    host_fp(j);
    switch (narrow) {
    case N_U8: o(j, a_bfm(0, UBFM, 0, G(X_RAX), 0, 7)); break;
    case N_U16: o(j, a_bfm(0, UBFM, 0, G(X_RAX), 0, 15)); break;
    case N_S8: o(j, a_bfm(1, SBFM, 0, G(X_RAX), 0, 7)); break;
    case N_S16: o(j, a_bfm(1, SBFM, 0, G(X_RAX), 0, 15)); break;
    default: o(j, a_mov(1, 0, G(X_RAX)));
    }
    o(j, a_mov(1, 1, G(X_RDX)));
    o(j, a_ldr(8, e, R_CPU, offsetof(struct x64_cpu, engine)));
    o(j, a_ldr(8, T0, 29, AT_L(outer)));
    o(j, a_ldr(8, T1, 29, AT_L(returns)));
    o(j, a_ldp(G(X_RSP), T2, 29, AT_L(caller_rsp)));
    o(j, a_str(8, T0, e, offsetof(struct xengine, level)));
    o(j, a_str(8, T1, R_CPU, AT_J(JS_SHADOW)));
    o(j, a_str(8, T2, R_CPU, offsetof(struct x64_cpu, rip)));
    o(j, a_stp(G(X_RBX), G(X_RSP), R_CPU, (int)AT_R(X_RBX)));
    o(j, a_str(8, G(X_RBP), R_CPU, AT_R(X_RBP)));
    o(j, a_stp(G(12), G(13), R_CPU, (int)AT_R(12)));
    o(j, a_stp(G(14), G(15), R_CPU, (int)AT_R(14)));
    leave_frame(j);

    j_place(j, late);
    o(j, a_str(4, ZR, R_CPU, AT_IN_SYSTEM));
    o(j, a_str(8, ZR, R_CPU, AT_J(JS_DIRECT)));
    j_place(j, out);
    call_stub(j, stub_out, 0);
    j_place(j, miss);
    call_stub(j, stub_miss, 0);
    j_place(j, busy);
    o(j, a_movz(0, T0, 1, 0));
    o(j, a_str(8, T0, cpu, AT_J(JS_DIRECT)));
    o(j, a_str(4, in_system, cpu, AT_IN_SYSTEM));
    j_place(j, slow);
    uint64_t common = (uint64_t)x64_entry_common;
    for (unsigned k = 0; k < 3; ++k) o(j, k ? a_movk(1, T5, (unsigned)(common >> (16 * k)) & 0xffff, k) : a_movz(1, T5, common & 0xffff, 0));
    o(j, a_br(T5));
}

static void make_stubs(struct jit *j)
{
    unsigned loop, found, none, go_on = j_label(j), again = j_label(j);
    /* x0: cpu, x1: code, x2: the level */
    stub_enter = here(j);
    save_registers(j);
    o(j, a_str(8, 2, SP, AT_LEVEL_ADDRESS));
    o(j, a_str(4, ZR, SP, AT_L(kind)));
    o(j, a_mov(1, R_CPU, 0));
    o(j, a_mov(1, T5, 1));
    put_registers(j, 1);
    o(j, a_blr(T5)); /* the program's function returns to the next instruction */

    /* T5: rip */
    stub_out = here(j);
    put_registers(j, 0);
    o(j, a_str(8, T5, R_CPU, offsetof(struct x64_cpu, rip)));
    stub_leave = here(j);
    host_fp(j);
    o(j, a_ldr(4, T0, 29, AT_L(kind)));
    j_branch(j, a_cbz(0, 1, T0, 0), go_on);
    j_place(j, again);
    leave_frame(j);

    /* x0: cpu, x1: a level that stub_called has made */
    stub_resume = here(j);
    o(j, a_addi(1, 1, 0, 29, 1, AT_LEVEL, 0));
    o(j, a_addi(1, 0, 0, SP, 29, 0, 0));
    o(j, a_mov(1, R_CPU, 0));
    j_place(j, go_on);
    o(j, a_mov(1, 0, R_CPU));
    o(j, a_addi(1, 0, 0, 1, 29, AT_LEVEL, 0));
    call_c(j, x64_jit_level);
    o(j, a_ldr(8, 0, R_CPU, AT_R(X_RAX)));
    o(j, a_ldr(8, 1, R_CPU, AT_R(X_RDX)));
    o(j, a_vldp(VX(0), VX(1), R_CPU, (int)AT_X(0)));
    j_branch(j, a_b(0), again);

    /* T5: rip, a function of the system */
    stub_host = here(j);
    put_registers(j, 0);
    o(j, a_str(8, T5, R_CPU, offsetof(struct x64_cpu, rip)));
    host_fp(j);
    o(j, a_mov(1, 0, R_CPU));
    call_c(j, x64_jit_host);
    o(j, a_cbz(1, 1, 0, 2));
    call_stub(j, stub_leave, 0);
    o(j, a_mov(1, T5, 0));
    put_registers(j, 1);
    o(j, a_ret(T5)); /* mostly where it came from */

    /* x0: a native exception that has come to translated code */
    stub_caught = here(j);
    o(j, a_mov(1, 1, 0));
    o(j, a_mov(1, 0, R_CPU));
    o(j, a_stp(G(X_RBX), G(X_RSP), R_CPU, (int)AT_R(X_RBX)));
    o(j, a_str(8, G(X_RBP), R_CPU, AT_R(X_RBP)));
    o(j, a_stp(G(12), G(13), R_CPU, (int)AT_R(12)));
    o(j, a_stp(G(14), G(15), R_CPU, (int)AT_R(14)));
    o(j, a_str(8, R_SHADOW, R_CPU, AT_J(JS_SHADOW)));
    o(j, a_ldr(8, 2, 29, AT_LEVEL_ADDRESS));
    call_c(j, caught);
    o(j, a_brk(1));

    /* x30: what follows the call in the slow part, see hand_over */
    stub_link = here(j);
    put_registers(j, 0);
    host_fp(j);
    o(j, a_mov(1, 0, R_CPU));
    o(j, a_mov(1, 1, R_LR));
    call_c(j, link_exit);
    o(j, a_cbz(1, 1, 0, 2));
    call_stub(j, stub_leave, 0);
    o(j, a_mov(1, T5, 0));
    put_registers(j, 1);
    o(j, a_br(T5));

    /* T5: rip */
    stub_miss = here(j);
    put_registers(j, 0);
    host_fp(j);
    o(j, a_mov(1, 0, R_CPU));
    o(j, a_mov(1, 1, T5));
    call_c(j, find_target);
    o(j, a_cbz(1, 1, 0, 2));
    call_stub(j, stub_leave, 0);
    o(j, a_mov(1, T5, 0));
    put_registers(j, 1);
    o(j, a_br(T5));

    /* T5: the instruction */
    stub_exec = here(j);
    o(j, a_stp_pre(EA0, EA1, SP, -16));
    o(j, a_stp_pre(R_LR, T5, SP, -16));
    put_registers(j, 0);
    o(j, a_mrs_fpcr(T0));
    o(j, a_str(8, T0, SP, 8));
    o(j, a_tbz(0, T0, host_mark, 2));
    o(j, a_msr_fpcr(ZR));
    o(j, a_mov(1, 0, R_CPU));
    o(j, a_mov(1, 1, T5));
    call_c(j, carry_out);
    unsigned leave = j_label(j);
    j_branch(j, a_cbz(0, 1, 0, 0), leave);
    o(j, a_ldp(R_LR, T0, SP, 0));
    o(j, a_tbz(0, T0, host_mark, 3));
    o(j, a_ldr(8, T0, R_CPU, AT_J(JS_FPCR)));
    o(j, a_msr_fpcr(T0));
    put_registers(j, 1);
    o(j, a_ldp(EA0, EA1, SP, 16));
    o(j, a_addi(1, 0, 0, SP, SP, 32, 0));
    o(j, a_ret(R_LR));
    j_place(j, leave);
    o(j, a_addi(1, 0, 0, SP, SP, 32, 0));
    call_stub(j, stub_leave, 0);

    stub_exec_out = here(j);
    put_registers(j, 0);
    host_fp(j);
    o(j, a_mov(1, 0, R_CPU));
    o(j, a_mov(1, 1, T5));
    call_c(j, carry_out);
    call_stub(j, stub_leave, 0);

    /* T5: rip. The return address on top of the other stack is another one: after a longjmp the right one is further up,
       and for a jump with ret the one on top still waits for its return. */
    stub_ret_miss = here(j);
    loop = j_label(j);
    found = j_label(j);
    none = j_label(j);
    o(j, a_mov(1, T0, R_SHADOW));
    o(j, a_movz(0, T1, 8, 0));
    j_place(j, loop);
    o(j, a_ldp_post(T6, R_LR, T0, 16));
    o(j, a_add(1, 1, 0, T6, T6, T5, LSL, 0));
    j_branch(j, a_cbz(1, 0, T6, 0), found);
    o(j, a_addi(0, 1, 0, T1, T1, 1, 0));
    j_branch(j, a_cbz(0, 1, T1, 0), loop);
    j_place(j, none);
    o(j, a_addi(1, 1, 0, R_SHADOW, R_SHADOW, 16, 0));
    call_stub(j, stub_miss, 0);
    j_place(j, found);
    o(j, a_mov(1, R_SHADOW, T0));
    o(j, a_ret(R_LR));

    make_direct(j);
    for (unsigned n = 0; threads_direct && n < 2 * N_KINDS; ++n) make_called(j, n / 2, n & 1);
}

/* The caller holds the lock of the entries. */
const void *x64_jit_entry(struct x64_signature *how)
{
    if (!how) return stub_called[1][N_NOT];
    const uint32_t *usual = stub_called[how->guest_stack != 0][how->narrow];
    if (!how->widens || how->entry || !usual || stubs_end + 9 > (uint32_t *)(arena + TABLE_BYTES + STUBS)) return how->entry ? how->entry : how->widens ? NULL : usual;
    sigset_t all, before;
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &before);
    allow_writing(1);
    uint32_t *code = stubs_end;
    for (unsigned k = 0; k < how->in.count; ++k) {
        const struct x64_move *m = &how->in.move[k];
        unsigned n = (m->from - (unsigned)offsetof(struct x64_host, x)) / 8;
        if (m->kind != M_COPY && m->size < 4) *stubs_end++ = a_bfm(1, m->kind == M_SIGNED ? SBFM : UBFM, n, n, 0, 8 * m->size - 1);
    }
    *stubs_end = a_b(usual - stubs_end);
    ++stubs_end;
    allow_writing(0);
    sys_icache_invalidate(code, (size_t)((uint8_t *)stubs_end - (uint8_t *)code));
    pthread_sigmask(SIG_SETMASK, &before, NULL);
    return how->entry = code;
}

/* what the outermost function returns to is on the other stack as well */
void x64_jit_enter_level(struct x64_cpu *c)
{
    struct xengine *e = E(c);
    uint64_t *top = (uint64_t *)c->translated[JS_SHADOW];
    if (!top || (uint8_t *)top < e->returns + 8192) {
        top = (uint64_t *)(e->returns + RETURNS);
        x64_jit_forget_returns(top - 64, top);
        top -= 32;
    }
    top -= 2;
    top[0] = X64_RETURN;
    top[1] = (uint64_t)stub_out;
    c->translated[JS_SHADOW] = (uint64_t)top;
}

/* stub_out is right for any address, should a return find one of these */
void x64_jit_forget_returns(uint64_t *from, uint64_t *to)
{
    for (; from < to; from += 2) {
        from[0] = 0;
        from[1] = (uint64_t)stub_out;
    }
}

const uint32_t *x64_jit_returns(struct x64_cpu *c)
{
    uint64_t *top = (uint64_t *)c->translated[JS_SHADOW];
    if (top[0] != c->rip) return NULL;
    c->translated[JS_SHADOW] += 16;
    return c->rip == X64_RETURN || top[1] == (uint64_t)stub_out ? NULL : (const uint32_t *)top[1];
}

void x64_jit_ready(struct x64_cpu *c)
{
    struct xengine *e = E(c);
    if (e->lf_op != LF_RAW) x64_raw_store(c, x64_flags(c));
    e->lf_op = LF_RAW;
    e->at = NULL;
    set_modes(c);
    if (!c->translated[JS_CHANGES]) c->translated[JS_CHANGES] = CHANGES;
}

void x64_jit_run(struct x64_cpu *c, const uint32_t *code)
{
    x64_jit_ready(c);
    ((void (*)(struct x64_cpu *, const uint32_t *, struct xlevel *))(void *)stub_enter)(c, code, E(c)->level);
}

int x64_jit_state(struct x64_cpu *c, void *context)
{
    ucontext_t *u = context;
    uint64_t pc = u->uc_mcontext->__ss.__pc;
    const struct jblock *b = block_at(&pc);
    if (!b) return 0;
    int cold = pc < (uint64_t)b->hot || pc >= (uint64_t)(b->hot + b->hot_words);
    unsigned at = (unsigned)((pc - (uint64_t)(cold ? b->cold : b->hot)) / 4), n = cold ? b->cold_spots : b->spots;
    const struct jspot *s = b->spot + (cold ? b->spots : 0), *found = s;
    for (unsigned k = 0; k < n && s[k].at <= at; ++k) found = &s[k];
    for (unsigned k = 0; k < 16; ++k) {
        c->r[k] = u->uc_mcontext->__ss.__x[G(k)];
        memcpy(&c->x[k], &u->uc_mcontext->__ns.__v[VX(k)], 16);
    }
    c->rip = b->start + found->guest;
    c->translated[JS_SHADOW] = u->uc_mcontext->__ss.__x[R_SHADOW];
    c->translated[JS_PF] = u->uc_mcontext->__ss.__x[R_PF];
    uint32_t f = u->uc_mcontext->__ss.__cpsr & 0xf0000000;
    int v = f >> 28 & 1, z = f >> 30 & 1;
    switch (found->kind) {
    case FK_ADD: f ^= 1u << 29; break;
    case FK_LOGIC: f = (f & 0xc0000000) | 1u << 29; break;
    case FK_FCMP:
        c->translated[JS_PF] = !v;
        f = (z || v ? 1u << 30 : 0) | ((f >> 29 & 1) && !v ? 1u << 29 : 0);
        break;
    case FK_MUL: f = z ? 1u << 29 : 1u << 28; break;
    }
    c->translated[JS_NZCV] = f;
    E(c)->lf_op = LF_RAW;
    __arm_wsr64("fpcr", 0);
    return 1;
}

/* Also a thread that never runs the program's code may write to the program's memory. */
static pthread_introspection_hook_t earlier_hook;
static pid_t process;

static void on_thread(unsigned event, pthread_t thread, void *at, size_t size)
{
    int child = event == PTHREAD_INTROSPECTION_THREAD_START && getpid() != process; /* after fork, its only thread */
    if (child) process = getpid();
    else if (event == PTHREAD_INTROSPECTION_THREAD_CREATE || event == PTHREAD_INTROSPECTION_THREAD_START) x64_shared();
    if (earlier_hook) earlier_hook(event, thread, at, size);
}

static int has_threads(void)
{
    thread_act_array_t list;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &list, &count)) return 1;
    for (unsigned k = 0; k < count; ++k) mach_port_deallocate(mach_task_self(), list[k]);
    vm_deallocate(mach_task_self(), (vm_address_t)list, count * sizeof(*list));
    return count > 1;
}

static int has(const char *name)
{
    int v = 0;
    size_t n = sizeof(v);
    return !sysctlbyname(name, &v, &n, NULL, 0) && v;
}

static int off(const char *name)
{
    const char *v = getenv(name);
    return v && !strcmp(v, "0");
}

/* whether the values of pthread_setspecific are where dyld looks for them */
static int threads_as_known(void)
{
    pthread_key_t key;
    if (pthread_key_create(&key, NULL)) return 0;
    pthread_setspecific(key, &key);
    int same = ((void **)(__arm_rsr64("tpidrro_el0") & ~7ull))[key] == (void *)&key;
    pthread_key_delete(key);
    return same;
}

void x64_jit_init(void)
{
    if (off("X64_JIT") || !has("hw.optional.arm.FEAT_LSE2") || !has("hw.optional.arm.FEAT_FlagM2") || !has("hw.optional.arm.FEAT_FRINTTS")) return;
    x64_afp = has("hw.optional.arm.FEAT_AFP") && !off("X64_AFP");
    x64_ordered = has("hw.optional.arm.FEAT_LRCPC2") && !off("X64_ORDER");
    host_mark = x64_afp ? 1 : 19; /* AH, or a bit that only numbers of 16 bits mind */
    light_first = getenv("X64_LIGHT") ? atoi(getenv("X64_LIGHT")) : !x64_afp;
    light_never = off("X64_LIGHT");
    all_flags = getenv("X64_ALL_FLAGS") ? atoi(getenv("X64_ALL_FLAGS")) : 0;
    if (off("X64_PRIVATE")) private = 0;
    if (off("X64_PLAN")) plan = 0;
    if (getenv("X64_JIT_ROOM")) room = (uint32_t)atoi(getenv("X64_JIT_ROOM")) * PIECE;
    const char *name = getenv("X64_JIT_DUMP");
    if (name && *name) dump = fopen(name, "w");
    if (getenv("X64_JIT_COUNTS")) {
        counts = calloc(0x400, sizeof(*counts));
        atexit(show_counts);
    }
    void *at = mmap((void *)0x340000000, ARENA + PIECE, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (at == MAP_FAILED) return;
    uint8_t *start = (uint8_t *)(((uint64_t)at + PIECE - 1) & ~(uint64_t)(PIECE - 1)), *code = start + TABLE_BYTES, *kept = code + CODE;
    if (mprotect(start, TABLE_BYTES, PROT_READ | PROT_WRITE) || mprotect(kept, 2 * KEPT, PROT_READ | PROT_WRITE) || munmap(code, CODE)) return;
    if (mmap(code, CODE, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0) != code) return;
    arena = start;
    struct jit *j = &work;
    for (unsigned k = 0; k < 2; ++k) {
        j->code[k].w = malloc(4 * JIT_WORDS);
        half[k].base = code + STUBS + k * HALF;
        half[k].kept = (struct xinsn *)(kept + k * KEPT);
    }
    now = half;
    if (x64_ordered && !(getenv("X64_ORDER") && !strcmp(getenv("X64_ORDER"), "1"))) {
        soft_map = mmap(NULL, CODE / 32, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        x64_solo = soft_map != MAP_FAILED && !has_threads();
        process = getpid();
        if (x64_solo) earlier_hook = pthread_introspection_hook_install(on_thread);
    }
    threads_direct = threads_as_known();
    j->code[0].base = (uint64_t)code;
    j->code[0].n = 0;
    make_stubs(j);
    allow_writing(1);
    memcpy(code, j->code[0].w, 4 * j->code[0].n);
    struct jblock b = {.hot = (uint32_t *)code};
    for (unsigned k = 0; k < j->fixes; ++k) {
        uint32_t *site = place_of(&b, j->fix[k].at + 1), *to = place_of(&b, j->label[j->fix[k].label]);
        *site = distance(*site, to - site);
    }
    allow_writing(0);
    sys_icache_invalidate(code, 4 * j->code[0].n);
    describe_frame(code);
    stubs_end = (uint32_t *)code + j->code[0].n;
    x64_jit = 1;
}
