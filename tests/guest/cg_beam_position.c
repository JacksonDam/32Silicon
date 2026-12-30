// sdk: 10.6
// A program can wait for the display's beam to pass its last line and to start again
// (CGDirectDisplay.h: CGDisplayBeamPosition, CGDisplayWaitForBeamPositionOutsideLines).
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <sys/time.h>

static double now(void)
{
    struct timeval t;
    gettimeofday(&t, NULL);
    return t.tv_sec + t.tv_usec / 1e6;
}

int main(void)
{
    CGDirectDisplayID d = CGMainDisplayID();
    uint32_t height = (uint32_t)CGDisplayPixelsHigh(d), last = 0;
    double end = now() + 2;
    int wraps = 0, late = 0, wild = 0;
    while (now() < end && wraps < 5) {
        uint32_t at = CGDisplayBeamPosition(d);
        if (at < last) ++wraps;
        if (at > height * 9 / 10) late = 1;
        if (at > height * 5 / 4) wild = 1;
        last = at;
    }
    printf("wraps %d reaches the bottom %d too far %d\n", wraps, late, wild);
    printf("no display %u\n", CGDisplayBeamPosition(0x12345678));
    printf("outside %d\n", CGDisplayWaitForBeamPositionOutsideLines(d, 10, 20));
    printf("wrong way round %d\n", CGDisplayWaitForBeamPositionOutsideLines(d, 20, 10) != 0);
    printf("whole display %d\n", CGDisplayWaitForBeamPositionOutsideLines(d, 0, height) != 0);
    return 0;
}
