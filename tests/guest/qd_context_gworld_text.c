// sdk: 10.6
/* Text drawn into an offscreen world whose origin was moved, the way REALbasic's list boxes do it. QuickdrawAPI.h:
   ClipCGContextToRegion "needs to reset any CGContext clipPath before setting it to the converted region". */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static GWorldPtr world;

static void ink(const char *what)
{
    PixMapHandle map = GetGWorldPixMap(world);
    Rect r = {0, 0, 0, 0};
    GetPortBounds(world, &r);
    int dark = 0, top = 9999, left = 9999, bottom = -1, right = -1, width = r.right - r.left, height = r.bottom - r.top;
    LockPixels(map);
    const unsigned char *base = (const unsigned char *)GetPixBaseAddr(map);
    long row = GetPixRowBytes(map);
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const unsigned char *p = base + y * row + x * 4;
            if (p[1] > 100) continue;
            ++dark;
            if (y < top) top = y;
            if (y > bottom) bottom = y;
            if (x < left) left = x;
            if (x > right) right = x;
        }
    UnlockPixels(map);
    printf("%s: ink %d, inside %d\n", what, dark > 20, dark && left >= 3 && left < 9 && top >= 2 && bottom <= 16 && right < 100);
}

static void text(const char *what, int intersect)
{
    Rect port;
    CGContextRef context = NULL;
    EraseRect(GetPortBounds(world, &port));
    if (QDBeginCGContext(world, &context)) return;
    CGContextSetRGBFillColor(context, 0, 0, 0, 1);
    RgnHandle clip = NewRgn(), visible = NewRgn();
    GetClip(clip);
    if (intersect) {
        GetPortVisibleRegion(world, visible);
        SectRgn(visible, clip, clip);
    }
    ClipCGContextToRegion(context, &port, clip);
    UniChar letters[] = {'S', 'e', 'r', 'i', 'a', 'l'};
    ATSUStyle style;
    ATSUTextLayout layout;
    ATSUCreateStyle(&style);
    Fixed size = 12 << 16;
    ATSUFontID font = 0;
    ATSUFONDtoFontID(kFontIDHelvetica, 0, &font);
    ATSUAttributeTag tags[] = {kATSUSizeTag, kATSUFontTag};
    ByteCount sizes[] = {sizeof(size), sizeof(font)};
    ATSUAttributeValuePtr values[] = {&size, &font};
    ATSUSetAttributes(style, 2, tags, sizes, values);
    UniCharCount run = kATSUToTextEnd;
    ATSUCreateTextLayoutWithTextPtr(letters, 0, 6, 6, 1, &run, &style, &layout);
    ATSUAttributeTag tag = kATSUCGContextTag;
    ByteCount bytes = sizeof(context);
    ATSUAttributeValuePtr value = &context;
    ATSUSetLayoutControls(layout, 1, &tag, &bytes, &value);
    int height = port.bottom - port.top;
    ATSUDrawText(layout, 0, 6, FixRatio(port.left + 4, 1), FixRatio(height - (port.top + 13), 1));
    CGContextSynchronize(context);
    QDEndCGContext(world, &context);
    ATSUDisposeTextLayout(layout);
    ATSUDisposeStyle(style);
    DisposeRgn(clip);
    DisposeRgn(visible);
    ink(what);
}

int main(void)
{
    Rect bounds = {0, 0, 554, 130};
    NewGWorld(&world, 32, &bounds, NULL, NULL, 0);
    SetGWorld(world, NULL);
    text("at the origin", 1);
    SetOrigin(21, 15);
    Rect all = {15, 21, 569, 151};
    RgnHandle region = NewRgn();
    GetPortVisibleRegion(world, region);
    Rect box;
    GetRegionBounds(region, &box);
    printf("visible %d %d %d %d\n", box.top, box.left, box.bottom, box.right);
    ClipRect(&all);
    text("moved origin", 0);
    text("moved origin and the visible region", 1);
    Rect row = {15, 21, 31, 121};
    ClipRect(&row);
    text("the first row alone", 1);

    CGContextRef context;
    Rect port;
    QDBeginCGContext(world, &context);
    SetRectRgn(region, 30, 20, 40, 30);
    ClipCGContextToRegion(context, GetPortBounds(world, &port), region);
    SetRectRgn(region, 50, 40, 70, 55);
    ClipCGContextToRegion(context, GetPortBounds(world, &port), region);
    CGRect clip = CGContextGetClipBoundingBox(context);
    printf("a second region takes the place of the first: %g %g %g %g\n", clip.origin.x, clip.origin.y, clip.size.width, clip.size.height);
    QDEndCGContext(world, &context);
    return 0;
}
