// sdk: 10.6
/* A window keeps its picture while it grows and shrinks, and what comes back after shrinking is not what was there before. */
#include <Carbon/Carbon.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static WindowRef window;

static const char *at(short h, short v)
{
    RGBColor c;
    GetCPixel(h, v, &c);
    if (c.red > 0xc000 && c.green < 0x4000) return "red";
    if (c.green > 0xc000 && c.red < 0x4000) return "green";
    return "other";
}

int main(void)
{
    Rect bounds = {100, 100, 250, 300}, left = {0, 0, 150, 100}, right = {0, 100, 150, 200};
    RGBColor red = {0xffff, 0, 0}, green = {0, 0xffff, 0};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &bounds, &window);
    ShowWindow(window);
    SetPortWindowPort(window);
    RGBForeColor(&red);
    PaintRect(&left);
    RGBForeColor(&green);
    PaintRect(&right);
    printf("first: %s %s\n", at(10, 10), at(190, 140));
    int kept = 0;
    for (short step = 1; step <= 120; ++step) {
        SizeWindow(window, (short)(200 + 5 * step), (short)(150 + 3 * step), true);
        kept += at(99, 149)[0] == 'r' && at(100, 149)[0] == 'g' && at(199, 0)[0] == 'g' && at(200, 0)[0] == 'o' && at(10, 150)[0] == 'o';
    }
    printf("growing: %d of 120 right\n", kept);
    SizeWindow(window, 100, 80, true);
    printf("small: %s %s\n", at(10, 10), at(99, 79));
    SizeWindow(window, 400, 300, true);
    printf("large again: %s %s %s\n", at(99, 79), at(100, 10), at(10, 80));
    SizeWindow(window, 1500, 900, true);
    printf("very large: %s %s %s\n", at(99, 79), at(150, 10), at(1400, 800));
    Rect corner = {890, 1490, 900, 1500};
    RGBForeColor(&red);
    PaintRect(&corner);
    printf("corner: %s %s\n", at(1499, 899), at(1480, 880));
    DisposeWindow(window);
    return 0;
}
