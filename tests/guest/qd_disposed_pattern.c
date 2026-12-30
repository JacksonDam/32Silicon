// sdk: 10.6
#include <Carbon/Carbon.h>
#include <stdio.h>

static GWorldPtr world;

static void pixel(const char *what)
{
    PixMapHandle pm = GetGWorldPixMap(world);
    LockPixels(pm);
    UInt32 v = *(const UInt32 *)(GetPixBaseAddr(pm) + 4 * GetPixRowBytes(pm) + 16);
    UnlockPixels(pm);
    printf("%s: %06x\n", what, (unsigned)(CFSwapInt32BigToHost(v) & 0xffffff));
}

static void churn(void)
{
    for (int k = 0; k < 200; ++k) {
        Handle h = NewHandle(16 + k % 64);
        memset(*h, 0x41 + k % 50, 16 + k % 64);
        if (k % 3) DisposeHandle(h);
    }
}

int main(void)
{
    Rect all = {0, 0, 16, 16};
    RGBColor red = {0xffff, 0, 0}, green = {0, 0xffff, 0}, blue = {0, 0, 0xffff};
    NewGWorld(&world, 32, &all, NULL, NULL, 0);
    SetGWorld(world, NULL);
    PixPatHandle p = NewPixPat(), q = NewPixPat(), copy = NewPixPat();

    MakeRGBPat(p, &red);
    PenPixPat(p);
    PaintRect(&all);
    pixel("pen red");
    MakeRGBPat(p, &green);
    PaintRect(&all);
    pixel("the pattern changed");
    GetPortPenPixPat(world, copy);
    printf("port gives a copy %d\n", copy != p);
    DisposePixPat(p);
    churn();
    PaintRect(&all);
    pixel("the pattern disposed");
    GetPortPenPixPat(world, copy);
    PenPixPat(copy);
    PaintRect(&all);
    pixel("a copy of it");
    ThemeDrawingState state = NULL;
    printf("state %d\n", (int)GetThemeDrawingState(&state));
    PenNormal();
    PaintRect(&all);
    pixel("pen normal");
    printf("state back %d\n", (int)SetThemeDrawingState(state, true));
    PaintRect(&all);
    pixel("after it");
    PenNormal();
    p = NewPixPat();
    MakeRGBPat(p, &blue);
    FillCRect(&all, p);
    pixel("filled");
    DisposePixPat(p);
    churn();
    printf("state %d\n", (int)GetThemeDrawingState(&state));
    SetThemeDrawingState(state, true);
    PaintRect(&all);
    pixel("the pen after it");

    MakeRGBPat(q, &blue);
    BackPixPat(q);
    EraseRect(&all);
    pixel("background blue");
    MakeRGBPat(q, &red);
    EraseRect(&all);
    pixel("the pattern changed");
    DisposePixPat(q);
    churn();
    EraseRect(&all);
    pixel("the pattern disposed");
    BackPat(&(Pattern){{0}});
    EraseRect(&all);
    pixel("background plain");

    p = NewPixPat();
    MakeRGBPat(p, &blue);
    SetPortPenPixPat(world, p);
    PaintRect(&all);
    pixel("port pen blue");
    MakeRGBPat(p, &green);
    PaintRect(&all);
    pixel("the pattern changed");
    DisposePixPat(p);
    churn();
    PaintRect(&all);
    pixel("the pattern disposed");
    PenNormal();
    PaintRect(&all);
    pixel("pen normal");

    GWorldPtr first = world, second;
    NewGWorld(&second, 32, &all, NULL, NULL, 0);
    PenPat(&(Pattern){{0, 0, 0, 0, 0, 0, 0, 0}});
    RGBForeColor(&red);
    GetThemeDrawingState(&state);
    world = second;
    SetGWorld(world, NULL);
    PaintRect(&all);
    pixel("another port");
    SetThemeDrawingState(state, true);
    PaintRect(&all);
    pixel("with the first one's state");
    SetGWorld(first, NULL);
    PenNormal();
    SetGWorld(second, NULL);
    PaintRect(&all);
    pixel("the first one changed");
    DisposeGWorld(first);
    churn();
    PaintRect(&all);
    pixel("the first one disposed");
    printf("state %d\n", (int)GetThemeDrawingState(&state));
    SetThemeDrawingState(state, true);
    PenNormal();
    PaintRect(&all);
    pixel("pen normal");

    p = NewPixPat();
    MakeRGBPat(p, &red);
    PenPixPat(p);
    MakeRGBPat(copy, &blue);
    PenPixPat(copy);
    PenNormal();
    FillCRect(&all, p);
    pixel("the first pattern still there");
    FillCRect(&all, copy);
    pixel("the second too");
    DisposePixPat(p);
    DisposePixPat(copy);
    DisposeGWorld(world);
    return 0;
}
