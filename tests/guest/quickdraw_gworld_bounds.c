// sdk: 10.6
// Where an off-screen buffer starts when its depth is left to the screen and its rectangle is a place on the screen
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static void show(const char *what, GWorldPtr g, long result)
{
    Rect p, m, d = {0, 0, 0, 0};
    if (!g) {
        printf("%s: no buffer, %ld\n", what, result);
        return;
    }
    PixMapHandle pix = GetGWorldPixMap(g);
    GetPortBounds(g, &p);
    GetPixBounds(pix, &m);
    GDHandle device = GetGWorldDevice(g);
    if (device) d = (**device).gdRect;
    printf("%s: %lx, port %d,%d %dx%d, pixels %d,%d %dx%d of %d bits, ", what, result, p.left, p.top, p.right - p.left,
           p.bottom - p.top, m.left, m.top, m.right - m.left, m.bottom - m.top, GetPixDepth(pix));
    if (device == GetMainDevice()) printf("the screen's device\n");
    else printf("device %d,%d %dx%d\n", d.left, d.top, d.right - d.left, d.bottom - d.top);
}

int main(void)
{
    static const short depths[] = {0, 32, 16, 8};
    Rect r = {153, 193, 253, 293}, moved = {20, 30, 140, 170};
    for (int k = 0; k < 4; ++k) {
        char name[40];
        GWorldPtr g = NULL;
        QDErr err = NewGWorld(&g, depths[k], &r, NULL, NULL, 0);
        snprintf(name, sizeof(name), "new with depth %d", depths[k]);
        show(name, g, err);
        GWorldFlags f = UpdateGWorld(&g, depths[k], &moved, NULL, NULL, 0);
        snprintf(name, sizeof(name), "updated with depth %d", depths[k]);
        show(name, g, (long)(f & (gwFlagErr | newRowBytes | reallocPix)));
        if (g) DisposeGWorld(g);
    }
    GWorldPtr g = NULL;
    QDErr err = NewGWorld(&g, 0, &r, NULL, NULL, useTempMem);
    show("temporary memory", g, err);
    if (g) DisposeGWorld(g);
    g = NULL;
    err = NewGWorld(&g, 0, &r, NULL, GetMainDevice(), noNewDevice);
    show("the screen's device", g, err);
    if (g) DisposeGWorld(g);
    g = NULL;
    Rect outside = {-5000, -5000, -4900, -4900};
    err = NewGWorld(&g, 0, &outside, NULL, NULL, 0);
    show("beside every screen", g, err);
    if (g) DisposeGWorld(g);
    return 0;
}
