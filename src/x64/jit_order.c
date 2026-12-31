#include "jit.h"

/* Loads that need no order of their own. Intel keeps loads in order, which an acquire load gives, but those are
   expensive. A load may be plain when the next one is an acquire load from an address computed from its value, with only
   ordered stores, private slots and work in registers between them: the address keeps the two in order, and the second
   one keeps everything after both. That has to hold on each way that the code goes. Memory that nobody writes
   needs no order at all. */

enum { NO, GO, YES };
enum { STEPS = 10, WAYS = 6 };

static unsigned bit(unsigned reg) { return reg < 16 ? 1u << reg : 0; }

static int is_load(const struct xinsn *i)
{
    switch (i->op) {
    case 0x8b: case 0x63: return i->osz != 2 && i->mod != 3;
    case 0x8a: return i->mod != 3 && (i->rex || i->reg < 4);
    case 0x1b6: case 0x1b7: case 0x1be: case 0x1bf: return i->osz != 2 && i->mod != 3;
    }
    return 0;
}

/* what is between the load and the next one; from: the registers that depend on its value */
static int step(const struct xinsn *i, unsigned *from)
{
    unsigned op = i->op, group = i->reg & 7, address = bit(i->base) | bit(i->index), low = op & 7, last = (op & 7) | (i->rex & 1) << 3;
    int memory = i->has_modrm && i->mod != 3, hit = *from & address ? YES : NO;
    if (i->pfx & (PFX_LOCK | PFX_67) || i->seg != SEG_NONE) return NO;
    if (memory && (op < 0x40 ? low < 4 : op == 0x84 || op == 0x85 || (op >= 0x80 && op <= 0x83) || (op >= 0xf6 && op <= 0xf7) || (op == 0xff && group < 6) || is_load(i))) {
        if (hit == YES || !is_load(i) || !x64_private(i->rip)) return hit;
        *from &= ~bit(i->reg);
        return GO;
    }
    if (memory ? op != 0x88 && op != 0x89 && op != 0xc6 && op != 0xc7 && op != 0x8d && op != 0x11f : i->osz == 2) return NO;
    switch (op) {
    case 0x88: case 0x89: case 0xc6: case 0xc7:
        if (memory) return GO;
        if (op == 0x89) *from = *from & bit(i->reg) ? *from | bit(i->rm) : *from & ~bit(i->rm);
        else if (op == 0xc7) *from &= ~bit(i->rm);
        else return NO;
        return GO;
    case 0x8b: case 0x63:
        *from = *from & bit(i->rm) ? *from | bit(i->reg) : *from & ~bit(i->reg);
        return GO;
    case 0x1b6: case 0x1b7: case 0x1be: case 0x1bf:
        if (!i->rex && i->rm > 3 && !(op & 1)) return NO;
        *from = *from & bit(i->rm) ? *from | bit(i->reg) : *from & ~bit(i->reg);
        return GO;
    case 0x8d:
        *from = hit == YES ? *from | bit(i->reg) : *from & ~bit(i->reg);
        return GO;
    case 0x01: case 0x09: case 0x21: case 0x29: case 0x31:
    case 0x03: case 0x0b: case 0x23: case 0x2b: case 0x33: {
        unsigned to = low == 1 ? i->rm : i->reg, with = low == 1 ? i->reg : i->rm;
        if (to == with && op != 0x01 && op != 0x03 && (op & 0x38) != 0x20 && (op & 0x38) != 0x08) *from &= ~bit(to);
        else if (*from & bit(with)) *from |= bit(to);
        return GO;
    }
    case 0x38: case 0x39: case 0x3a: case 0x3b: case 0x3c: case 0x3d: case 0x84: case 0x85: case 0xa8: case 0xa9: case 0x90: case 0x11f:
        return op == 0x90 && i->rex & 1 ? NO : GO;
    case 0x80: return group == 7 ? GO : NO;
    case 0x81: case 0x83: return group == 0 || group == 5 || group == 7 || (group == 4 && i->imm) || (group == 1 && i->imm != ~0ull) || group == 6 ? GO : NO;
    case 0xc1: case 0xd1: return group > 3 ? GO : NO;
    case 0xf6: return group < 2 ? GO : NO;
    case 0xf7: return group < 4 ? GO : NO;
    case 0xff: return group < 2 ? GO : NO;
    case 0xb8 ... 0xbf:
        *from &= ~bit(last);
        return GO;
    case 0x50 ... 0x57: return GO;
    case 0x58 ... 0x5f:
        *from &= ~bit(last);
        return GO;
    }
    return NO;
}

static int is_jcc(unsigned op) { return (op >= 0x70 && op <= 0x7f) || (op >= 0x180 && op <= 0x18f); }

/* the same for the code at rip, which must stay as it is */
static int from_there(uint64_t rip, unsigned from, unsigned *ways)
{
    for (unsigned n = 0; n < STEPS && from; ++n) {
        struct xinsn i;
        if (!x64_is_code(rip) || x64_may_change(rip) || !x64_decode(rip, &i)) return 0;
        rip = i.next;
        if (is_jcc(i.op)) {
            if (!*ways || !--*ways || !from_there(i.next + i.imm, from, ways)) return 0;
        } else if (i.op == 0xe9 || i.op == 0xeb || (i.op == 0xe8 && i.imm)) {
            rip += i.imm;
        } else {
            int r = step(&i, &from);
            if (r != GO) return r == YES;
        }
    }
    return 0;
}

void x64_plan_order(struct jit *j)
{
    for (unsigned k = 0; k < j->count; ++k) {
        const struct xinsn *i = &j->in[k];
        if (j->alone[k] || !is_load(i) || i->pfx & PFX_67 || i->seg != SEG_NONE) continue;
        unsigned ways = WAYS;
        if (i->base == 0xff && i->index == 0xff && x64_constant((uint64_t)i->disp)) j->alone[k] = 1;
        else if (!x64_may_change(i->rip) && from_there(i->next, bit(i->reg), &ways)) j->alone[k] = 1;
    }
}
