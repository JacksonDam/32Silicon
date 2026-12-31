#include "jit.h"

#include <stdlib.h>
#include <string.h>

/* Stack slots that no other thread can reach, so that accesses to them need no order: ordered loads are expensive, and
   compiled code keeps many variables there. The code of a function is read once along every branch, with the place of rsp
   and of the frame pointer at each instruction. Private are the slots below the lowest one whose address is taken, since
   objects extend upwards; not what the caller has made, and no access with an index. Whatever is not understood gives up
   the function.
   Not seen: an address into the middle of an object, handed to a thread that changes a part below it, and what landing
   pads of exceptions do. */

enum { INSNS = 16384, NODES = 1 << 16, TABLES = 32, REACH = 1 << 20, NONE = INT32_MIN };

struct notes {
    struct notes *next;
    uint64_t page;
    uint8_t seen[512], alone[512], entry[512];
};
static struct notes *notes[1 << 12];
static unsigned count;

static struct notes *notes_of(uint64_t rip, int make)
{
    struct notes **top = &notes[rip >> 12 & 4095], *n = *top;
    while (n && n->page != rip >> 12) n = n->next;
    if (!n && make && (n = calloc(1, sizeof(*n)))) {
        n->page = rip >> 12;
        n->next = *top;
        *top = n;
        ++count;
    }
    return n;
}

static int bit(const uint8_t *bits, uint64_t rip) { return bits[rip >> 3 & 511] >> (rip & 7) & 1; }
static void set(uint8_t *bits, uint64_t rip) { bits[rip >> 3 & 511] |= (uint8_t)(1 << (rip & 7)); }
static int seen(uint64_t rip) { const struct notes *n = notes_of(rip, 0); return n && bit(n->seen, rip); }

void x64_private_drop(uint64_t start, uint64_t end)
{
    int any = 0;
    if (!count) return;
    for (uint64_t page = start >> 12; page <= (end - 1) >> 12 && !any; ++page) any = notes_of(page << 12, 0) != NULL;
    if (!any) return;
    for (unsigned k = 0; k < 4096; ++k) {
        for (struct notes *n; (n = notes[k]);) {
            notes[k] = n->next;
            free(n);
        }
    }
    count = 0;
}

/* where the program calls something */
void x64_private_entry(uint64_t rip)
{
    if (!x64_is_code(rip) || x64_may_change(rip)) return;
    struct notes *n = notes_of(rip, 1);
    if (n) set(n->entry, rip);
}

static int frame_begins(uint64_t rip) { return x64_is_code(rip + 3) && (!memcmp((const void *)rip, "\x55\x48\x89\xe5", 4) || !memcmp((const void *)rip, "\x55\x48\x8b\xec", 4)); }

static int is_entry(uint64_t rip)
{
    const struct notes *n = notes_of(rip, 0);
    return (n && bit(n->entry, rip)) || frame_begins(rip) || x64_function_start(rip) == rip;
}

/* another function, behind a call that does not return */
static int next_function(uint64_t rip)
{
    const uint8_t *p = (const uint8_t *)rip;
    if (!x64_is_code(rip + 3) || !is_entry(rip)) return 0;
    if (*p == 0x41) ++p;
    return (*p & 0xf8) == 0x50 || (p[0] == 0x48 && (p[1] == 0x81 || p[1] == 0x83) && p[2] == 0xec);
}

/* ---- one function ---- */

struct place { int32_t rsp, rbp; int loose; }; /* from rsp at the entry; NONE: unknown, or rbp is no frame pointer. loose: alloca */

struct node {
    uint64_t rip;
    struct place at;
    int32_t slot; /* that it reads or writes */
};

static struct node node[INSNS];
static uint16_t by_rip[NODES];
static unsigned nodes, waiting;
static uint16_t work[INSNS];
static uint64_t entry_rip, table[TABLES];
static unsigned tables;
static struct place table_jump;
static int jumps_by_table;
static int32_t taken;

enum { GO, STOP, FAIL };

/* 1: new, 0: known, -1: known with something else, or no room */
static int visit(uint64_t rip, struct place at)
{
    unsigned h = (unsigned)(rip * 0x9e3779b97f4a7c15 >> 48);
    for (; by_rip[h]; h = (h + 1) & (NODES - 1)) {
        const struct node *n = &node[by_rip[h] - 1];
        if (n->rip == rip) return n->at.rsp == at.rsp && n->at.rbp == at.rbp && n->at.loose == at.loose ? 0 : -1;
    }
    if (nodes == INSNS - 1) return -1;
    node[nodes] = (struct node){rip, at, NONE};
    by_rip[h] = (uint16_t)++nodes;
    return 1;
}

static int later(uint64_t rip, struct place at)
{
    if (rip - entry_rip + REACH > 2 * REACH || !x64_is_code(rip)) return FAIL;
    int new = visit(rip, at);
    if (new < 0) return FAIL;
    if (new) work[waiting++] = (uint16_t)(nodes - 1);
    return GO;
}

/* which of reg (1) and rm (2) are general registers; -1: not known here */
static int registers(const struct xinsn *i)
{
    unsigned op = i->op, low = op & 7;
    int bytes = !i->rex, all = 3;
    switch (op) {
    case 0x00 ... 0x3f:
        if (low > 3) return low < 6 ? 0 : -1;
        bytes &= !(op & 1);
        break;
    case 0x80: case 0x82: case 0xc0: case 0xc6: case 0xd0: case 0xd2: case 0xf6: case 0xfe: case 0x190 ... 0x19f: all = 2; break;
    case 0x81: case 0x83: case 0xc1: case 0xc7: case 0xd1: case 0xd3: case 0xf7: case 0xff: case 0x8f: case 0x1ba: bytes = 0; all = 2; break;
    case 0x84: case 0x86: case 0x88: case 0x8a: case 0x1b0: case 0x1c0: break;
    case 0x63: case 0x69: case 0x6b: case 0x85: case 0x87: case 0x89: case 0x8b: case 0x8d: case 0x140 ... 0x14f:
    case 0x1a3: case 0x1a4: case 0x1a5: case 0x1ab: case 0x1ac: case 0x1ad: case 0x1af: case 0x1b1: case 0x1b3: case 0x1b7: case 0x1b8:
    case 0x1bb: case 0x1bc: case 0x1bd: case 0x1bf: case 0x1c1: case 0x1c3: case 0x2f0: case 0x2f1:
        bytes = 0;
        break;
    case 0x1b6: case 0x1be: /* from a byte */
        return bytes && i->rm > 3 && i->rm < 8 ? 1 : 3;
    case 0x1c7: return i->mod == 3 ? 2 : 0;
    case 0x12a: case 0x1c4: case 0x314 ... 0x317: case 0x320: case 0x322: return 2;
    case 0x16e: return 2;
    case 0x17e: return i->pfx & PFX_F3 ? 0 : 2;
    case 0x12c: case 0x12d: case 0x150: case 0x1c5: case 0x1d7: return 1;
    case 0xd8 ... 0xdf: case 0x10d: case 0x118 ... 0x11f: case 0x1ae:
    case 0x110 ... 0x117: case 0x128: case 0x129: case 0x12b: case 0x12e: case 0x12f: case 0x151 ... 0x16d: case 0x16f ... 0x177:
    case 0x17c: case 0x17d: case 0x17f: case 0x1c2: case 0x1c6: case 0x1d0 ... 0x1d6: case 0x1d8 ... 0x1ff:
    case 0x200 ... 0x241: case 0x308 ... 0x30f: case 0x321: case 0x340 ... 0x342: case 0x360 ... 0x363:
        return 0;
    default: return -1;
    }
    if (bytes && all & 1 && i->reg > 3 && i->reg < 8) all &= ~1; /* ah to bh */
    if (bytes && i->rm > 3 && i->rm < 8) all &= ~2;
    return all;
}

static int is_jump(unsigned op) { return (op >= 0x70 && op <= 0x7f) || (op >= 0x180 && op <= 0x18f) || (op >= 0xe0 && op <= 0xe3) || op == 0xe9 || op == 0xeb; }

static int step(const struct xinsn *i, struct place *at, struct node *n)
{
    unsigned op = i->op, r = (op & 7) | (i->rex & 1) << 3, group = i->reg & 7;
    int framed = at->rbp != NONE, known = at->rsp != NONE;
    if (is_jump(op)) {
        uint64_t to = i->next + i->imm;
        int plain = op == 0xe9 || op == 0xeb;
        if (!(at->rsp == 0 && to != entry_rip && is_entry(to)) && later(to, *at) == FAIL) return FAIL;
        return plain ? STOP : GO;
    }
    if (i->has_modrm) {
        int memory = i->mod != 3, use = registers(i), wide = i->osz == 8;
        if (use < 0 || i->seg != SEG_NONE || i->pfx & PFX_67) {
            if (use >= 0 && i->base != X_RSP && i->base != X_RBP && i->index != X_RBP) use &= 3;
            else return FAIL;
        }
        int reg = use & 1 ? i->reg : -1, rm = use & 2 && !memory ? i->rm : -1;
        if (memory && i->index == X_RBP && framed) return FAIL;
        if (memory && (i->base == X_RSP || (i->base == X_RBP && framed))) {
            int32_t from = i->base == X_RSP ? at->rsp : at->rbp;
            if (i->disp < -REACH || i->disp > REACH) return FAIL;
            if (op == 0x8d) {
                if (reg == X_RSP) {
                    if (i->index != 0xff || from == NONE) return FAIL;
                    at->rsp = from + (int32_t)i->disp;
                    at->loose = 0;
                    return GO;
                }
                if (i->index != 0xff || from == NONE) return FAIL;
                if (reg == X_RBP) {
                    if (framed) return FAIL;
                    at->rbp = from + (int32_t)i->disp;
                    return GO;
                }
                if (from + (int32_t)i->disp < taken) taken = from + (int32_t)i->disp;
                return GO;
            }
            if (i->index == 0xff && from != NONE) n->slot = from + (int32_t)i->disp;
        } else if (memory && op == 0x8d && i->base == 0xff && i->index == 0xff && x64_is_code((uint64_t)i->disp) && tables < TABLES) {
            table[tables++] = (uint64_t)i->disp;
        }
        if (reg == X_RSP || rm == X_RSP) {
            if (!wide) return FAIL;
            if ((op == 0x81 || op == 0x83) && (group == 0 || group == 5)) {
                if (known) at->rsp += group ? -(int32_t)i->imm : (int32_t)i->imm;
                return known && (at->rsp > 0 || at->rsp < -REACH) ? FAIL : GO;
            }
            if ((op == 0x81 || op == 0x83) && group == 4) {
                at->rsp = NONE;
                at->loose = 0;
                return GO;
            }
            if (((op == 0x89 && rm == X_RBP) || (op == 0x8b && reg == X_RBP)) && !memory && known && !framed) {
                at->rbp = at->rsp;
                return GO;
            }
            if (((op == 0x89 && reg == X_RBP) || (op == 0x8b && rm == X_RBP)) && !memory && framed) {
                at->rsp = at->rbp;
                at->loose = 0;
                return GO;
            }
            if ((op == 0x29 && rm == X_RSP && reg != X_RBP) || (op == 0x2b && reg == X_RSP && rm != X_RBP)) {
                if (!known && !at->loose) return FAIL;
                at->rsp = NONE;
                at->loose = 1;
                return GO;
            }
            if (at->loose && !memory && ((op == 0x89 && reg == X_RSP) || (op == 0x8b && rm == X_RSP))) return GO; /* the new space */
            return FAIL;
        }
        if (framed && (reg == X_RBP || rm == X_RBP)) return FAIL;
        if (op == 0xff && group == 6 && known) at->rsp -= 8;
        if (op == 0x8f && known) at->rsp += 8;
        if (op == 0xff && (group == 3 || group == 5)) return FAIL;
        if (op == 0xff && group == 4) {
            if (at->rsp == 0) return STOP;
            if (jumps_by_table && (table_jump.rsp != at->rsp || table_jump.rbp != at->rbp || table_jump.loose != at->loose)) return FAIL;
            jumps_by_table = 1;
            table_jump = *at;
            return STOP;
        }
        return op == 0x1c7 && group == 1 ? GO : at->rsp != NONE && at->rsp > 0 ? FAIL : GO;
    }
    switch (op) {
    case 0x50 ... 0x57:
        if (r == X_RSP || (r == X_RBP && framed)) return FAIL;
        if (known) at->rsp -= 8;
        return GO;
    case 0x68: case 0x6a: case 0x9c:
        if (known) at->rsp -= 8;
        return GO;
    case 0x58 ... 0x5f:
        if (r == X_RSP) return FAIL;
        if (r == X_RBP) at->rbp = NONE;
        if (known) at->rsp += 8;
        return known && at->rsp > 0 ? FAIL : GO;
    case 0x9d:
        if (known) at->rsp += 8;
        return GO;
    case 0xc9:
        if (!framed) return FAIL;
        at->rsp = at->rbp + 8;
        at->rbp = NONE;
        at->loose = 0;
        return GO;
    case 0xe8:
        if (!i->imm) return FAIL;
        return GO;
    case 0xc2: case 0xc3: case 0xcc: case 0xf4: case 0x10b: return STOP;
    case 0x90 ... 0x97: return r == X_RSP || (r == X_RBP && framed) ? FAIL : GO;
    case 0xb0 ... 0xb7: return i->rex && (r == X_RSP || (r == X_RBP && framed)) ? FAIL : GO;
    case 0xb8 ... 0xbf: case 0x1c8 ... 0x1cf: return r == X_RSP || (r == X_RBP && framed) ? FAIL : GO;
    case 0x04: case 0x05: case 0x0c: case 0x0d: case 0x14: case 0x15: case 0x1c: case 0x1d:
    case 0x24: case 0x25: case 0x2c: case 0x2d: case 0x34: case 0x35: case 0x3c: case 0x3d:
    case 0x98: case 0x99: case 0x9b: case 0x9e: case 0x9f: case 0xa0 ... 0xaf: case 0xf5: case 0xf8: case 0xf9: case 0xfc: case 0xfd:
    case 0x105: case 0x131: case 0x177: case 0x1a2:
        return GO;
    default: return FAIL;
    }
}

static int follow(void)
{
    while (waiting) {
        unsigned k = work[--waiting];
        for (;;) {
            struct xinsn i;
            struct place at = node[k].at;
            uint64_t rip = node[k].rip;
            if (x64_may_change(rip) || !x64_is_code(rip) || !x64_decode(rip, &i)) return 0;
            int how = step(&i, &at, &node[k]);
            if (how == FAIL) return 0;
            if (how == STOP) break;
            if ((i.op == 0xe8 || i.op == 0xff || i.op == 0x90 || i.op == 0x11f) && next_function(i.next)) break;
            int new = visit(i.next, at);
            if (new < 0) return 0;
            if (!new) break;
            k = nodes - 1;
        }
    }
    return 1;
}

/* jumps through tables of distances, which lie behind the function */
static int follow_tables(void)
{
    unsigned found = 0;
    for (unsigned t = 0; t < tables; ++t) {
        uint64_t end = table[t] + 4096;
        for (unsigned o = 0; o < tables; ++o) if (table[o] > table[t] && table[o] < end) end = table[o];
        for (uint64_t p = table[t]; p + 4 <= end && x64_is_code(p + 3); p += 4) {
            int32_t by;
            memcpy(&by, (const void *)p, 4);
            uint64_t to = table[t] + (uint64_t)(int64_t)by;
            if (by >= 0 || to < entry_rip || to - entry_rip > REACH) break;
            if (later(to, table_jump) == FAIL) return 0;
            ++found;
        }
    }
    return found != 0;
}

static void read_function(uint64_t entry)
{
    nodes = waiting = tables = 0;
    jumps_by_table = 0;
    taken = 0;
    entry_rip = entry;
    memset(by_rip, 0, sizeof(by_rip));
    int fine = later(entry, (struct place){0, NONE, 0}) == GO && follow();
    if (fine && jumps_by_table) fine = follow_tables() && follow();
    if (!fine) nodes = nodes ? 1 : 0;
    for (unsigned k = 0; k < nodes; ++k) {
        struct notes *n = notes_of(node[k].rip, 1);
        if (!n) return;
        int alone = fine && node[k].slot != NONE && node[k].slot + 8 <= taken;
        uint8_t mask = (uint8_t)(1 << (node[k].rip & 7)), *at = &n->alone[node[k].rip >> 3 & 511];
        if (!bit(n->seen, node[k].rip)) *at = (uint8_t)((*at & ~mask) | (alone ? mask : 0));
        else if (!alone) *at &= (uint8_t)~mask;
        set(n->seen, node[k].rip);
    }
}

/* the start of the function that the code there belongs to, or a place in it that somebody jumps to */
static uint64_t entry_of(uint64_t rip)
{
    uint64_t start = x64_function_start(rip);
    if (start || frame_begins(rip)) return start ? start : rip;
    for (uint64_t page = rip >> 12, first = page < 16 ? 0 : page - 16; page > first; --page) {
        const struct notes *n = notes_of(page << 12, 0);
        for (int k = page == rip >> 12 ? (int)(rip & 4095) : 4095; n && k >= 0; --k) if (bit(n->entry, (uint64_t)k)) return page << 12 | (uint64_t)k;
    }
    return 0;
}

void x64_private_read(uint64_t rip)
{
    if (x64_may_change(rip)) return;
    uint64_t entry = rip + 1;
    for (unsigned k = 0; k < 8 && !seen(rip) && (entry = entry_of(entry - 1)); ++k) if (!seen(entry)) read_function(entry);
}

int x64_private(uint64_t rip)
{
    const struct notes *n = notes_of(rip, 0);
    return n && bit(n->alone, rip);
}
