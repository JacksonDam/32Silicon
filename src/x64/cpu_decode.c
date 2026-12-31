#include "cpu.h"

enum { I_NONE, I_B, I_V, I_W, I_ENTER, I_MOFFS, I_GRP3, I_FULL, I_NEAR };

#define M 0x80   /* has a ModRM byte */
#define BAD 0xff /* not an instruction in 64-bit code */

static const uint8_t one[256] = {
#define ALU(o) [o] = M, [o + 1] = M, [o + 2] = M, [o + 3] = M, [o + 4] = I_B, [o + 5] = I_V, [o + 6] = BAD, [o + 7] = BAD
    ALU(0x00), ALU(0x08), ALU(0x10), ALU(0x18), ALU(0x20), ALU(0x28), ALU(0x30), ALU(0x38),
    [0x60] = BAD, [0x61] = BAD, [0x62] = BAD, [0x63] = M,
    [0x68] = I_V, [0x69] = M | I_V, [0x6a] = I_B, [0x6b] = M | I_B,
    [0x70 ... 0x7f] = I_B,
    [0x80] = M | I_B, [0x81] = M | I_V, [0x82] = BAD, [0x83] = M | I_B,
    [0x84 ... 0x8f] = M,
    [0x9a] = BAD,
    [0xa0 ... 0xa3] = I_MOFFS,
    [0xa8] = I_B, [0xa9] = I_V,
    [0xb0 ... 0xb7] = I_B, [0xb8 ... 0xbf] = I_FULL,
    [0xc0] = M | I_B, [0xc1] = M | I_B, [0xc2] = I_W, [0xc4] = BAD, [0xc5] = BAD, [0xc6] = M | I_B, [0xc7] = M | I_V,
    [0xc8] = I_ENTER, [0xca] = I_W, [0xcd] = I_B, [0xce] = BAD,
    [0xd0 ... 0xd3] = M, [0xd4] = BAD, [0xd5] = BAD, [0xd6] = BAD, [0xd8 ... 0xdf] = M,
    [0xe0 ... 0xe7] = I_B, [0xe8] = I_NEAR, [0xe9] = I_NEAR, [0xea] = BAD, [0xeb] = I_B,
    [0xf6] = M | I_GRP3, [0xf7] = M | I_GRP3, [0xfe] = M, [0xff] = M,
};

static uint8_t two(uint8_t b)
{
    switch (b) {
    case 0x05: case 0x06: case 0x07: case 0x08: case 0x09: case 0x0b: case 0x0e: case 0x30: case 0x31: case 0x32:
    case 0x33: case 0x34: case 0x35: case 0x37: case 0x77: case 0xa0: case 0xa1: case 0xa2: case 0xa8: case 0xa9: case 0xaa:
    case 0xc8 ... 0xcf:
        return 0;
    case 0x04: case 0x0a: case 0x0c: case 0x0f: case 0x24: case 0x25: case 0x26: case 0x27: case 0x36: case 0x39:
    case 0x3b ... 0x3f: case 0xa6: case 0xa7:
        return BAD;
    case 0x80 ... 0x8f:
        return I_NEAR;
    case 0x70 ... 0x73: case 0xa4: case 0xac: case 0xba: case 0xc2: case 0xc4: case 0xc5: case 0xc6:
        return M | I_B;
    default:
        return M;
    }
}

static uint64_t imm32(const uint8_t *p)
{
    int32_t v;
    memcpy(&v, p, 4);
    return (uint64_t)(int64_t)v;
}

static uint64_t imm16(const uint8_t *p)
{
    int16_t v;
    memcpy(&v, p, 2);
    return (uint64_t)(int64_t)v;
}

/* the length, or 0 when it is no instruction */
int x64_decode(uint64_t rip, struct xinsn *i)
{
    const uint8_t *code = (const uint8_t *)rip, *p = code;
    uint8_t b, form;
    int relative = 0;
    memset(i, 0, sizeof(*i));
    i->rip = rip;
    i->base = i->index = 0xff;

    for (;; ++p) {
        if (p - code >= 14) return 0;
        b = *p;
        if (b == 0x66) i->pfx |= PFX_66;
        else if (b == 0x67) i->pfx |= PFX_67;
        else if (b == 0xf2) i->pfx = (uint8_t)((i->pfx & ~PFX_F3) | PFX_F2);
        else if (b == 0xf3) i->pfx = (uint8_t)((i->pfx & ~PFX_F2) | PFX_F3);
        else if (b == 0xf0) i->pfx |= PFX_LOCK;
        else if (b == 0x64) i->seg = SEG_FS;
        else if (b == 0x65) i->seg = SEG_GS;
        else if (b >= 0x40 && b <= 0x4f) { i->rex = b; continue; }
        else if (b != 0x26 && b != 0x2e && b != 0x36 && b != 0x3e) break;
        i->rex = 0;
    }
    ++p;
    i->osz = i->rex & 8 ? 8 : i->pfx & PFX_66 ? 2 : 4;

    if (b != 0x0f) {
        i->op = b;
        form = one[b];
    } else {
        b = *p++;
        if (b == 0x38) {
            i->op = (uint16_t)(0x200 | *p++);
            form = M;
        } else if (b == 0x3a) {
            i->op = (uint16_t)(0x300 | *p++);
            form = M | I_B;
        } else {
            i->op = (uint16_t)(0x100 | b);
            form = two(b);
        }
    }
    if (form == BAD) return 0;

    if (form & M) {
        uint8_t modrm = *p++;
        i->has_modrm = 1;
        i->modrm = modrm;
        i->mod = modrm >> 6;
        i->reg = (uint8_t)((modrm >> 3 & 7) | (i->rex & 4) << 1);
        i->rm = (uint8_t)((modrm & 7) | (i->rex & 1) << 3);
        if (i->mod != 3) {
            int wide = i->mod == 2;
            if ((modrm & 7) == 4) {
                uint8_t sib = *p++, index = (uint8_t)((sib >> 3 & 7) | (i->rex & 2) << 2);
                i->scale = sib >> 6;
                if (index != 4) i->index = index;
                if ((sib & 7) == 5 && i->mod == 0) wide = 1;
                else i->base = (uint8_t)((sib & 7) | (i->rex & 1) << 3);
            } else if ((modrm & 7) == 5 && i->mod == 0) {
                wide = relative = 1;
            } else {
                i->base = i->rm;
            }
            if (i->mod == 1) {
                i->disp = (int8_t)*p++;
            } else if (wide) {
                i->disp = (int64_t)imm32(p);
                p += 4;
            }
        }
    }

    switch (form & 0x7f) {
    case I_B:
        i->imm = (uint64_t)(int64_t)(int8_t)*p++;
        break;
    case I_GRP3:
        if ((i->reg & 7) > 1) break;
        if (!(i->op & 1)) {
            i->imm = (uint64_t)(int64_t)(int8_t)*p++;
            break;
        }
        /* fall through */
    case I_V:
    v:
        i->imm = i->osz == 2 ? imm16(p) : imm32(p);
        p += i->osz == 2 ? 2 : 4;
        break;
    case I_FULL:
        if (i->osz != 8) goto v;
        /* fall through */
    case I_MOFFS:
        if ((form & 0x7f) == I_MOFFS && (i->pfx & PFX_67)) {
            i->disp = (uint32_t)imm32(p);
            p += 4;
            break;
        }
        memcpy(&i->imm, p, 8);
        p += 8;
        if ((form & 0x7f) == I_MOFFS) i->disp = (int64_t)i->imm;
        break;
    case I_W:
        i->imm = (uint16_t)imm16(p);
        p += 2;
        break;
    case I_ENTER:
        i->imm = (uint16_t)imm16(p) | (uint64_t)p[2] << 16;
        p += 3;
        break;
    case I_NEAR:
        i->imm = imm32(p);
        p += 4;
        break;
    }
    if (p - code > 15) return 0;
    i->len = (uint8_t)(p - code);
    i->next = rip + i->len;
    if (relative) i->disp += (int64_t)i->next;
    return i->len;
}
