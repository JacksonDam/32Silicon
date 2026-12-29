// sdk: 10.6
/* The memory of the display, which belongs to a program that captured the display or began full screen */
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <stdio.h>
#include <string.h>

static uint32_t *base(void) { return (uint32_t *)(*(*GetMainDevice())->gdPMap)->baseAddr; }

static void tell(const char *what)
{
    CGDirectDisplayID d = CGMainDisplayID();
    PixMapPtr p = *(*GetMainDevice())->gdPMap;
    int row = p->rowBytes & 0x3fff;
    printf("%s: %s", what, p->baseAddr ? "memory" : "none");
    if (p->baseAddr) {
        const uint8_t *last = (const uint8_t *)p->baseAddr + row * (p->bounds.bottom - 1) + row - 1;
        printf(", %dx%d, %d a row, %d bits, black %d %d", p->bounds.right, p->bounds.bottom, row, p->pixelSize, *(uint32_t *)p->baseAddr == 0, *last == 0);
    }
    printf(", the same from Quartz %d, a point %d, outside %d\n", CGDisplayBaseAddress(d) == p->baseAddr,
           !p->baseAddr || (char *)CGDisplayAddressForPosition(d, 5, 3) == p->baseAddr + 3 * row + 5 * p->pixelSize / 8,
           CGDisplayAddressForPosition(d, -1, 0) != NULL);
}

static void mode(int depth, int width, int height)
{
    CGDisplaySwitchToMode(CGMainDisplayID(), CGDisplayBestModeForParameters(CGMainDisplayID(), depth, width, height, NULL));
}

int main(void)
{
    CGDirectDisplayID d = CGMainDisplayID();
    tell("desktop");
    CGDisplayCapture(d);
    printf("captured: %s\n", base() ? "memory" : "none");
    mode(32, 640, 480);
    tell("640x480");
    uint32_t *old = base();
    memset(old, 0x7f, 640 * 480 * 4);
    printf("written %08x %08x\n", (unsigned)base()[0], (unsigned)base()[640 * 480 - 1]);
    mode(16, 800, 600);
    tell("800x600");
    memset(old, 0x3f, 640 * 480 * 4);
    printf("late writes stay out %d\n", base()[0] == 0);
    memset(base(), 0x55, 800 * 600 * 2);
    CGDisplayRelease(d);
    tell("released");
    CGDisplayCapture(d);
    mode(16, 800, 600);
    tell("captured again");
    CGReleaseAllDisplays();

    EnterMovies();
    Ptr state = NULL;
    short w = 800, h = 600;
    WindowRef window = NULL;
    BeginFullScreen(&state, NULL, &w, &h, &window, NULL, 0);
    tell("full screen");
    CGDisplayCapture(d);
    EndFullScreen(state, 0);
    printf("still captured: %s\n", base() ? "memory" : "none");
    CGDisplayRelease(d);
    tell("end");
    return 0;
}
