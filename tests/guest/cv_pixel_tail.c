// sdk: 10.6
// Core Video asks for a little more memory than the rows of a picture need. Mini Ninjas copies films narrower than its
// texture with the row size of the texture, so it reads past the end of the last row.
#include <CoreVideo/CoreVideo.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PITCH = 1280 * 4 };
static void *(*volatile copy)(void *, const void *, size_t) = memcpy;

int main(void)
{
    static const int sizes[][2] = {{800, 448}, {912, 512}, {640, 448}, {1024, 576}, {848, 480}, {1280, 720}};
    char *texture = malloc(PITCH * 720);
    for (unsigned k = 0; k < sizeof(sizes) / sizeof(*sizes); ++k) {
        int copied = 0;
        /* several, because what lies behind the first ones may be mapped by chance */
        for (int frame = 0; frame < 8; ++frame) {
            CVPixelBufferRef b = NULL;
            CVPixelBufferCreate(NULL, (size_t)sizes[k][0], (size_t)sizes[k][1], kCVPixelFormatType_32BGRA, NULL, &b);
            CVPixelBufferLockBaseAddress(b, 0);
            size_t stride = CVPixelBufferGetBytesPerRow(b);
            const char *from = CVPixelBufferGetBaseAddress(b);
            for (int y = 0; y < sizes[k][1]; ++y) copy(texture + y * PITCH, from + (size_t)y * stride, PITCH);
            ++copied;
        }
        printf("%dx%d: %d of 8 frames copied\n", sizes[k][0], sizes[k][1], copied);
        fflush(stdout);
    }
    return 0;
}
