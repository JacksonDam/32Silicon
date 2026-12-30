// sdk: 10.6
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>

static Point measure(CFStringRef s, SInt16 *baseline)
{
    Point size = {0, 0};
    GetThemeTextDimensions(s, kThemeCurrentPortFont, kThemeStateActive, false, &size, baseline);
    return size;
}

static int inked(GWorldPtr world, const Rect *r)
{
    PixMapHandle pm = GetGWorldPixMap(world);
    LockPixels(pm);
    int n = 0, last = 0;
    for (int y = r->top; y < r->bottom; ++y)
        for (int x = r->left; x < r->right; ++x) {
            const UInt8 *p = (const UInt8 *)GetPixBaseAddr(pm) + y * GetPixRowBytes(pm) + x * 4;
            if (p[1] < 128) {
                ++n;
                if (x > last) last = x;
            }
        }
    UnlockPixels(pm);
    return n ? last : 0;
}

int main(void)
{
    Rect r = {0, 0, 40, 300};
    GWorldPtr world, old;
    GDHandle device;
    NewGWorld(&world, 32, &r, NULL, NULL, 0);
    GetGWorld(&old, &device);
    SetGWorld(world, NULL);
    CFStringRef s = CFSTR("Fit in Window");
    int widths[4], heights[4], drawn[4], sizes[4] = {9, 11, 13, 24};
    TextFont(kFontIDGeneva);
    for (int k = 0; k < 4; ++k) {
        TextSize(sizes[k]);
        SInt16 baseline = 0;
        Point size = measure(s, &baseline);
        widths[k] = size.h;
        heights[k] = size.v;
        FontInfo info;
        GetFontInfo(&info);
        printf("size %d: as tall as its font %d, baseline inside %d, as wide as its text %d\n", sizes[k],
               abs(size.v - info.ascent - info.descent) <= 1, baseline < 0 && -baseline < size.v, abs(size.h - TextWidth("Fit in Window", 0, 13)) <= 3);
        EraseRect(&r);
        DrawThemeTextBox(s, kThemeCurrentPortFont, kThemeStateActive, false, &r, teJustLeft, NULL);
        drawn[k] = inked(world, &r);
    }
    printf("grows %d %d\n", widths[0] < widths[1] && widths[1] < widths[2] && widths[2] < widths[3], heights[0] < heights[1] && heights[1] < heights[3]);
    printf("drawn as measured %d %d %d %d\n", abs(drawn[0] - widths[0]) <= 3, abs(drawn[1] - widths[1]) <= 3, abs(drawn[2] - widths[2]) <= 3,
           abs(drawn[3] - widths[3]) <= 4);
    SInt16 lucida, baseline;
    GetFNum("\pLucida Grande", &lucida);
    TextFont(lucida);
    TextSize(11);
    int plain = measure(s, &baseline).h;
    TextFace(bold);
    printf("bold is wider %d", measure(s, &baseline).h > plain);
    EraseRect(&r);
    DrawThemeTextBox(s, kThemeCurrentPortFont, kThemeStateActive, false, &r, teJustLeft, NULL);
    int heavy = inked(world, &r);
    TextFace(normal);
    EraseRect(&r);
    DrawThemeTextBox(s, kThemeCurrentPortFont, kThemeStateActive, false, &r, teJustLeft, NULL);
    printf(", drawn wider %d\n", heavy > inked(world, &r) + 1);
    TextFace(normal);
    TextFont(kFontIDGeneva);
    for (int k = 0; k < 2; ++k) {
        TextSize(11);
        CFMutableStringRef m = CFStringCreateMutableCopy(NULL, 0, s);
        Boolean cut = 9;
        OSStatus err = TruncateThemeText(m, kThemeCurrentPortFont, kThemeStateActive, 80, k == 1 ? truncMiddle : truncEnd, &cut);
        printf("fits in 80: %d cut %d still %d\n", (int)err, cut, (int)CFStringCompare(m, s, 0) == 0);
        CFStringReplaceAll(m, s);
        err = TruncateThemeText(m, kThemeCurrentPortFont, kThemeStateActive, 50, k == 1 ? truncMiddle : truncEnd, &cut);
        CFRange dots = CFStringFind(m, CFSTR("\u2026"), 0);
        printf("fits in 50: %d cut %d dots %s, narrow enough %d\n", (int)err, cut,
               dots.location == kCFNotFound ? "none" : dots.location == CFStringGetLength(m) - 1 ? "at the end" : "inside", measure(m, &baseline).h <= 51);
        CFRelease(m);
    }
    SetGWorld(old, device);
    DisposeGWorld(world);
    return 0;
}
