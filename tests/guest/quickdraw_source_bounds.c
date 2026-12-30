// sdk: 10.6
/* Sources whose bounds start above and left of 0: a sprite centred on 0,0. Every row of a source has
   one colour, so each row that is drawn names the row it came from. Drawn whole and with the upper
   half clipped away. Expected output from the documentation: Inside Macintosh: Imaging With
   QuickDraw (1994), ch. 3, CopyBits, CopyMask and CopyDeepMask (source and mask rectangles are in
   the coordinates of their pixel maps; black in a mask takes the source pixel), and ch. 4,
   "Arithmetic Transfer Modes": added to black, or the darker one on white, the source colour stays.
   Last, a mask rectangle whose right side is left of its left side: nothing outside the destination
   rectangle changes. */
#include <Carbon/Carbon.h>
#include "qd_check.h"

static const unsigned long colors[8] = {0xFF0000, 0x00FF00, 0x0000FF, 0xFFFF00, 0xFF00FF, 0x00FFFF, 0x000000, 0xFFFFFF};
static const Rect sprite = {-4, -4, 4, 4};

static RGBColor color_of(unsigned long rgb)
{
    RGBColor c = {(unsigned short)((rgb >> 16) * 257), (unsigned short)((rgb >> 8 & 255) * 257), (unsigned short)((rgb & 255) * 257)};
    return c;
}

static GWorldPtr world(short depth, int kind)
{
    GWorldPtr gw = NULL;
    if (NewGWorld(&gw, depth, &sprite, NULL, NULL, 0) != noErr || !gw) return NULL;
    LockPixels(GetGWorldPixMap(gw));
    SetGWorld(gw, NULL);
    for (int y = -4; y < 4; ++y) {
        RGBColor c = color_of(kind == 2 ? 0 : colors[kind ? 3 - y : y + 4]);
        Rect r = {(short)y, -4, (short)(y + 1), 4};
        RGBForeColor(&c);
        PaintRect(&r);
    }
    return gw;
}

static void show(int from)
{
    char row[10] = "";
    int mixed = 0;
    for (int y = from; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            RGBColor c;
            GetCPixel((short)x, (short)y, &c);
            char is = qd_char((c.red >> 15 ? 0xFF0000 : 0) | (c.green >> 15 ? 0xFF00 : 0) | (c.blue >> 15 ? 0xFF : 0));
            if (!x) row[y - from] = is;
            else mixed += row[y - from] != is;
        }
    }
    row[8 - from] = 0;
    printf(" %s%s", row, mixed ? "?" : "");
}

enum { MASK, DEEP, BITS };

static void draw(const char *name, short from, short to, int op, short mode, short mask_depth)
{
    GWorldPtr src[2] = {world(from, 0), world(from, 1)}, mask = world(mask_depth, 2), dst = qd_world(8, 8, to);
    Rect all = {0, 0, 8, 8}, lower = {3, 0, 8, 8};
    RGBColor white = {0xFFFF, 0xFFFF, 0xFFFF};
    if (!src[0] || !src[1] || !mask || !dst) {
        printf("no gworld\n");
        return;
    }
    SetGWorld(dst, NULL);
    printf("%s:", name);
    for (int k = 0; k < 4; ++k) {
        const BitMap *s = GetPortBitMapForCopyBits(src[k & 1]), *m = GetPortBitMapForCopyBits(mask), *d = GetPortBitMapForCopyBits(dst);
        ClipRect(&all);
        ForeColor(blackColor);
        BackColor(whiteColor);
        if (mode == addPin || mode == addOver) PaintRect(&all);
        else EraseRect(&all);
        OpColor(&white);
        if (k > 1) ClipRect(&lower);
        if (op == MASK) CopyMask(s, m, d, &sprite, &sprite, &all);
        else if (op == DEEP) CopyDeepMask(s, m, d, &sprite, &sprite, &all, mode, NULL);
        else CopyBits(s, d, &sprite, &all, mode, NULL);
        show(k > 1 ? 3 : 0);
    }
    printf("\n");
    DisposeGWorld(src[0]);
    DisposeGWorld(src[1]);
    DisposeGWorld(mask);
    DisposeGWorld(dst);
}

int main(void)
{
    draw("CopyMask, 32 bit, mask of 1 bit", 32, 32, MASK, srcCopy, 1);
    draw("CopyMask, 32 bit, mask of 8 bits", 32, 32, MASK, srcCopy, 8);
    draw("CopyMask, 16 to 32 bit", 16, 32, MASK, srcCopy, 1);
    draw("CopyDeepMask, 32 bit, mask of 8 bits", 32, 32, DEEP, srcCopy, 8);
    draw("CopyDeepMask, 32 bit, mask of 32 bits", 32, 32, DEEP, srcCopy, 32);
    draw("CopyDeepMask, 8 to 16 bit", 8, 16, DEEP, srcCopy, 8);
    draw("srcCopy, 16 to 32 bit", 16, 32, BITS, srcCopy, 1);
    draw("srcCopy, 8 to 32 bit", 8, 32, BITS, srcCopy, 1);
    draw("transparent, 32 bit", 32, 32, BITS, transparent, 1);
    draw("transparent, 8 bit", 8, 8, BITS, transparent, 1);
    draw("addPin on black, 32 bit", 32, 32, BITS, addPin, 1);
    draw("addOver on black, 16 bit", 16, 16, BITS, addOver, 1);
    draw("adMin on white, 32 bit", 32, 32, BITS, adMin, 1);
    draw("srcOr on white, 32 bit", 32, 32, BITS, srcOr, 1);

    static const short depths[] = {1, 8, 16, 32};
    GWorldPtr src = world(32, 0), dst = qd_world(12, 12, 32);
    Rect all = {0, 0, 12, 12}, to = {2, 2, 10, 10}, mirrored = {-4, 4, 4, -4};
    for (int k = 0; k < 4; ++k) {
        GWorldPtr mask = world(depths[k], 2);
        SetGWorld(dst, NULL);
        EraseRect(&all);
        CopyMask(GetPortBitMapForCopyBits(src), GetPortBitMapForCopyBits(mask), GetPortBitMapForCopyBits(dst), &sprite, &mirrored, &to);
        CopyDeepMask(GetPortBitMapForCopyBits(src), GetPortBitMapForCopyBits(mask), GetPortBitMapForCopyBits(dst), &sprite,
                     &mirrored, &to, srcCopy, NULL);
        int outside = 0;
        for (int y = 0; y < 12; ++y)
            for (int x = 0; x < 12; ++x) outside += !(x >= 2 && x < 10 && y >= 2 && y < 10) && qd_rgb(dst, x, y) != 0xFFFFFF;
        printf("mirrored mask of %d bits: changed outside %d\n", depths[k], outside);
        DisposeGWorld(mask);
    }
    return 0;
}
