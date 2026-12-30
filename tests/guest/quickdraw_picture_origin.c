// sdk: 10.6
// SetOrigin while a picture is recorded. Imaging With QuickDraw, table A-2: opcode $000C "Origin", dh and dv; a picture shows
// what the screen would have shown. The importer of picture files keeps to it as well.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include "qd_check.h"

static void paint(short h, short v, unsigned short r, unsigned short g, unsigned short b)
{
    RGBColor color = {r, g, b}, black = {0, 0, 0};
    Rect box = {v, h, v + 2, h + 2};
    RGBForeColor(&color);
    PaintRect(&box);
    RGBForeColor(&black);
}

int main(void)
{
    GWorldPtr on = qd_world(20, 6, 32), small = qd_world(2, 2, 32), out = qd_world(20, 6, 32);
    Rect frame = {0, 0, 4, 16}, moved = {50, 100, 54, 116}, two = {0, 0, 2, 2}, pixels = {51, 109, 53, 111};
    qd_fill(small, 0x0000FF);
    SetGWorld(on, NULL);
    ClipRect(&frame);
    PicHandle picture = OpenPicture(&frame);
    paint(1, 1, 0xffff, 0, 0);
    SetOrigin(100, 50);
    ClipRect(&moved);
    paint(105, 51, 0, 0xffff, 0);
    CopyBits(GetPortBitMapForCopyBits(small), GetPortBitMapForCopyBits(on), &two, &pixels, srcCopy, NULL);
    SetOrigin(0, 0);
    ClipRect(&frame);
    paint(13, 1, 0, 0, 0);
    ClosePicture();

    long size = GetHandleSize((Handle)picture);
    const unsigned char *b = (const unsigned char *)*picture;
    for (long k = 40; k + 6 <= size; k += 2)
        if (b[k] == 0 && b[k + 1] == 0x0c && (b[k + 3] == 100 || b[k + 3] == 156))
            printf("origin %d %d\n", (short)(b[k + 2] << 8 | b[k + 3]), (short)(b[k + 4] << 8 | b[k + 5]));

    SetGWorld(out, NULL);
    qd_fill(out, 0xFFFFFF);
    DrawPicture(picture, &frame);
    qd_rows("played", out, 0, 0, 20, 4);

    SetGWorld(on, NULL);
    picture = OpenPicture(&frame);
    SetOrigin(100, 50);
    ClipRect(&moved);
    CopyBits(GetPortBitMapForCopyBits(small), GetPortBitMapForCopyBits(on), &two, &pixels, srcCopy, NULL);
    SetOrigin(0, 0);
    ClosePicture();
    size = GetHandleSize((Handle)picture);
    SetGWorld(out, NULL);
    Handle file = NewHandleClear(512 + size), ref = NewHandle(4);
    memcpy(*file + 512, *picture, size);
    *(Handle *)*ref = file;
    ComponentInstance importer = OpenDefaultComponent(GraphicsImporterComponentType, kQTFileTypePicture);
    qd_fill(out, 0xFFFFFF);
    printf("import %d", (int)GraphicsImportSetDataReference(importer, ref, HandleDataHandlerSubType));
    GraphicsImportSetGWorld(importer, out, NULL);
    printf(" draw %d\n", (int)GraphicsImportDraw(importer));
    qd_rows("imported", out, 0, 0, 20, 4);
    return 0;
}
