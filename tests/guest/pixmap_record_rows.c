// sdk: 10.6
/* A program may point a PixMap record at pixels of its choice and give the length of their rows in the record. */
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <stdio.h>
#include <string.h>

static void show(const char *label, GWorldPtr world)
{
    PixMapHandle pixels = GetGWorldPixMap(world);
    LockPixels(pixels);
    unsigned char *base = (unsigned char *)GetPixBaseAddr(pixels);
    int row = GetPixRowBytes(pixels);
    printf("%s:", label);
    for (int y = 0; y < 3; ++y) printf(" %d %d,", base[y * row], base[y * row + 7]);
    printf("\n");
}

int main(void)
{
    static unsigned char image[4 * 32];
    Rect r = {0, 0, 3, 8};
    GWorldPtr source, target;
    CTabHandle grays = GetCTable(40);
    if (NewGWorld(&source, 8, &r, grays, NULL, 0) || NewGWorld(&target, 8, &r, grays, NULL, 0)) return 1;
    for (int y = 0; y < 3; ++y) memset(image + y * 24, 10 * (y + 1), 24);
    PixMapHandle pixels = GetGWorldPixMap(source);
    LockPixels(pixels);
    printf("a new one has %d, %d in the record\n", (int)GetPixRowBytes(pixels), (**pixels).rowBytes & 0x3fff);
    Ptr old = (**pixels).baseAddr;
    SInt16 old_rows = (**pixels).rowBytes;
    (**pixels).baseAddr = (Ptr)image;
    (**pixels).rowBytes = (SInt16)(24 | 0x8000);
    printf("then %d, %d, %d\n", (int)GetPixRowBytes(pixels), (int)QTGetPixMapHandleRowBytes(pixels),
           (int)QTGetPixMapPtrRowBytes(*pixels));
    CGrafPtr port;
    GDHandle device;
    GetGWorld(&port, &device);
    SetGWorld(target, NULL);
    CopyBits((BitMap *)*pixels, (BitMap *)*GetGWorldPixMap(target), &r, &r, srcCopy, NULL);
    SetGWorld(port, device);
    show("copied", target);
    (**pixels).baseAddr = old;
    (**pixels).rowBytes = old_rows;
    printf("again %d\n", (int)GetPixRowBytes(pixels));
    QTSetPixMapHandleRowBytes(pixels, 40000);
    printf("long rows %d\n", (int)QTGetPixMapHandleRowBytes(pixels));
    (**pixels).rowBytes = old_rows;
    printf("and back %d\n", (int)QTGetPixMapHandleRowBytes(pixels));
    return 0;
}
