// framework: Carbon
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned pixels[40 * 120];

static void picture(HIViewRef view)
{
    CGImageRef image = NULL;
    HIViewCreateOffscreenImage(view, 0, NULL, &image);
    memset(pixels, 0, sizeof(pixels));
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef cg = CGBitmapContextCreate(pixels, 120, 40, 8, 120 * 4, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    if (image) CGContextDrawImage(cg, CGRectMake(0, 0, CGImageGetWidth(image), CGImageGetHeight(image)), image);
    CGContextRelease(cg);
    CGColorSpaceRelease(space);
    CGImageRelease(image);
}

static int solid(int y)
{
    int n = 0;
    for (int x = 0; x < 120; ++x) n += pixels[y * 120 + x] >> 24 > 0xf0;
    return n;
}

int main(void)
{
    WindowRef window;
    Rect bounds = {100, 100, 200, 300};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute | kWindowCompositingAttribute, &bounds, &window);
    HIViewRef content, button;
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    int heights[] = {20, 17};
    for (int k = 0; k < 2; ++k) {
        Rect r = {10, 10, 10 + heights[k], 110};
        CreatePushButtonControl(NULL, &r, NULL, &button);
        ControlSize size = k ? kControlSizeSmall : kControlSizeNormal;
        SetControlData(button, kControlEntireControl, kControlSizeTag, sizeof(size), &size);
        HIViewAddSubview(content, button);
        HIViewSetVisible(button, true);
        picture(button);
        int top = 40 - heights[k], bottom = 39;
        while (top < 40 && !solid(top)) ++top;
        while (bottom > top && !solid(bottom)) --bottom;
        printf("%d high: the lowest row is as round as the highest %d\n", heights[k], solid(bottom) > 50 && abs(solid(bottom) - solid(top)) <= 2);
        DisposeControl(button);
    }
    return 0;
}
