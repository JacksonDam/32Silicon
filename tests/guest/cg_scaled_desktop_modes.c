// sdk: 10.6
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

/* A 4K monitor whose desktop looks like 2560 x 1440 is drawn with 5120 x 2880 pixels, which it cannot show: the largest mode is the monitor's size. */
static int number(CFDictionaryRef mode, CFStringRef key)
{
    int value = 0;
    CFNumberGetValue(CFDictionaryGetValue(mode, key), kCFNumberIntType, &value);
    return value;
}

int main(void)
{
    CGDirectDisplayID display = CGMainDisplayID();
    printf("desktop %d x %d\n", (int)CGDisplayPixelsWide(display), (int)CGDisplayPixelsHigh(display));
    int w = 0, h = 0, too_large = 0;
    CFArrayRef modes = CGDisplayAvailableModes(display);
    for (CFIndex k = 0; k < CFArrayGetCount(modes); ++k) {
        CFDictionaryRef mode = CFArrayGetValueAtIndex(modes, k);
        int mw = number(mode, kCGDisplayWidth), mh = number(mode, kCGDisplayHeight);
        too_large += mw > 3840 || mh > 2160;
        if (mw * mh > w * h) w = mw, h = mh;
    }
    printf("available modes: largest %d x %d, %d too large\n", w, h, too_large);
    CFArrayRef all = CGDisplayCopyAllDisplayModes(display, NULL);
    CGDisplayModeRef largest = NULL;
    too_large = 0;
    for (CFIndex k = 0; k < CFArrayGetCount(all); ++k) {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(all, k);
        too_large += CGDisplayModeGetWidth(mode) > 3840 || CGDisplayModeGetHeight(mode) > 2160;
        if (!largest || CGDisplayModeGetWidth(mode) * CGDisplayModeGetHeight(mode) > CGDisplayModeGetWidth(largest) * CGDisplayModeGetHeight(largest)) largest = mode;
    }
    printf("all modes: largest %d x %d, %d too large\n", (int)CGDisplayModeGetWidth(largest), (int)CGDisplayModeGetHeight(largest), too_large);
    CGDisplayCapture(display);
    int error = CGDisplaySetDisplayMode(display, largest, NULL);
    printf("set %d: %d x %d\n", error, (int)CGDisplayPixelsWide(display), (int)CGDisplayPixelsHigh(display));
    CGDisplayRelease(display);
    CFRelease(all);
    return 0;
}
