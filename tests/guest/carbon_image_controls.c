// sdk: 10.6
/* Controls that show an image read the program's memory again whenever they are drawn. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>

enum { W = 320, H = 240, SIDE = 80, BAR = 16 };

struct picture {
    unsigned *pixels;
    int count;
    CGImageRef image;
};

static WindowRef window;
static HIViewRef plain, off, bar;
static struct picture large, small;
static int ticks;

static struct picture picture_new(int width, int height)
{
    struct picture p = {calloc(height, width * 4), width * height, NULL};
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, p.pixels, p.count * 4, NULL);
    p.image = CGImageCreate(width, height, 8, 32, width * 4, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host, provider, NULL,
                            false, kCGRenderingIntentDefault);
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(space);
    return p;
}

static void fill(unsigned value)
{
    int k;
    for (k = 0; k < large.count; ++k) large.pixels[k] = value;
    for (k = 0; k < small.count; ++k) small.pixels[k] = value;
}

static unsigned pixel(int x, int y)
{
    RGBColor c = {1, 1, 1};
    SetPortWindowPort(window);
    GetCPixel(x, y, &c);
    return (unsigned)(c.red >> 8) << 16 | (c.green >> 8) << 8 | c.blue >> 8;
}

static const char *strongest(unsigned c)
{
    int red = c >> 16 & 0xff, green = c >> 8 & 0xff, blue = c & 0xff;
    return red > green + 40 && red > blue + 40 ? "red" : green > red + 40 && green > blue + 40 ? "green" : blue > red + 40 && blue > green + 40 ? "blue" : "none";
}

static void show(const char *label)
{
    CGImageRef changed = NULL;
    unsigned out = 0;
    HIWindowFlush(window);
    HICreateTransformedCGImage(large.image, kHITransformNone, &changed);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef context = CGBitmapContextCreate(&out, 1, 1, 8, 4, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    CGContextDrawImage(context, CGRectMake(0, 0, 1, 1), changed);
    CGContextRelease(context);
    CGColorSpaceRelease(space);
    CGImageRelease(changed);
    printf("%s: image view %06x, disabled one %s, segment %s, transformed %08x\n", label, pixel(20, 20), strongest(pixel(20, SIDE + 40)),
           strongest(pixel(W / 2, 2 * SIDE + 32)), out);
}

static void tick(EventLoopTimerRef timer, void *user)
{
    (void)user;
    switch (ticks++) {
    case 0: show("first"); fill(0xff00ff00); break;
    case 1: show("changed"); fill(0xff0000ff); break;
    case 2:
        show("changed again");
        fill(0xffff0000);
        HIImageViewSetImage(plain, NULL);
        HIImageViewSetImage(plain, large.image);
        break;
    case 3:
        show("set again");
        RemoveEventLoopTimer(timer);
        QuitApplicationEventLoop();
        return;
    }
    HIViewSetNeedsDisplay(plain, true);
    HIViewSetNeedsDisplay(off, true);
    HIViewSetNeedsDisplay(bar, true);
}

static void place(HIViewRef content, HIViewRef view, int top, int height)
{
    HIRect frame = {{0, top}, {W, height}};
    HIViewAddSubview(content, view);
    HIViewSetFrame(view, &frame);
    HIViewSetVisible(view, true);
}

int main(void)
{
    Rect bounds = {100, 100, 100 + H, 100 + W};
    HIRect frame = {{0, 0}, {W, 32}};
    HIViewRef content;
    large = picture_new(W, SIDE);
    small = picture_new(4 * BAR, BAR);
    fill(0xffff0000);
    CreateNewWindow(kDocumentWindowClass, kWindowCloseBoxAttribute | kWindowCompositingAttribute | kWindowStandardHandlerAttribute, &bounds, &window);
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    HIImageViewCreate(large.image, &plain);
    HIImageViewCreate(large.image, &off);
    HISegmentedViewCreate(&frame, &bar);
    place(content, plain, 0, SIDE);
    place(content, off, SIDE, SIDE);
    place(content, bar, 2 * SIDE + 16, 32);
    HIImageViewSetAutoTransform(off, kHIImageViewAutoTransformOnDisable);
    DisableControl(off);
    HISegmentedViewSetSegmentCount(bar, 1);
    HISegmentedViewSetSegmentContentWidth(bar, 1, false, W - 40);
    HIViewImageContentInfo content_info;
    content_info.contentType = kControlContentCGImageRef;
    content_info.u.imageRef = small.image;
    HISegmentedViewSetSegmentImage(bar, 1, &content_info);
    ShowWindow(window);
    InstallEventLoopTimer(GetMainEventLoop(), 0.06, 0.06, NewEventLoopTimerUPP(tick), NULL, NULL);
    RunApplicationEventLoop();
    return 0;
}
