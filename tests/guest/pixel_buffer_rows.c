// The rows of a pixel buffer whose host rows are padded to 64 bytes, as decoders pad them now: a program sees rows of
// whole pixels rounded up to 16 bytes, and what it writes comes back at the same pixels.
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct __CVBuffer *CVPixelBufferRef;
typedef void (*release_fn)(void *, const void *);
extern int CVPixelBufferCreate(CFAllocatorRef, size_t, size_t, OSType, CFDictionaryRef, CVPixelBufferRef *);
extern int CVPixelBufferCreateWithBytes(CFAllocatorRef, size_t, size_t, OSType, void *, size_t, release_fn, void *, CFDictionaryRef, CVPixelBufferRef *);
extern int CVPixelBufferLockBaseAddress(CVPixelBufferRef, uint64_t), CVPixelBufferUnlockBaseAddress(CVPixelBufferRef, uint64_t);
extern void *CVPixelBufferGetBaseAddress(CVPixelBufferRef);
extern size_t CVPixelBufferGetBytesPerRow(CVPixelBufferRef);

static CVPixelBufferRef padded(size_t w, size_t h, OSType format, int alignment)
{
    CFStringRef key = CFSTR("BytesPerRowAlignment");
    CFNumberRef value = CFNumberCreate(NULL, kCFNumberIntType, &alignment);
    CFDictionaryRef attributes = CFDictionaryCreate(NULL, (const void **)&key, (const void **)&value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CVPixelBufferRef buffer = NULL;
    CVPixelBufferCreate(NULL, w, h, format, attributes, &buffer);
    CFRelease(attributes);
    CFRelease(value);
    return buffer;
}

static unsigned char mark(size_t x, size_t y) { return (unsigned char)(x * 7 + y * 13 + 1); }

static void check(const char *name, CVPixelBufferRef buffer, size_t bytes, size_t h)
{
    size_t row = CVPixelBufferGetBytesPerRow(buffer), wrong = 0;
    CVPixelBufferLockBaseAddress(buffer, 0);
    unsigned char *p = CVPixelBufferGetBaseAddress(buffer);
    int same = CVPixelBufferGetBytesPerRow(buffer) == row;
    for (size_t y = 0; y < h; ++y) for (size_t x = 0; x < bytes; ++x) p[y * row + x] = mark(x, y);
    CVPixelBufferUnlockBaseAddress(buffer, 0);
    CVPixelBufferLockBaseAddress(buffer, 1);
    p = CVPixelBufferGetBaseAddress(buffer);
    for (size_t y = 0; y < h; ++y) for (size_t x = 0; x < bytes; ++x) wrong += p[y * row + x] != mark(x, y);
    CVPixelBufferUnlockBaseAddress(buffer, 1);
    printf("%s: row %d, same when locked %d, wrong bytes %d\n", name, (int)row, same, (int)wrong);
    CFRelease(buffer);
}

int main(void)
{
    check("2vuy 720", padded(720, 480, '2vuy', 64), 1440, 480);
    check("2vuy 1280", padded(1280, 720, '2vuy', 64), 2560, 720);
    check("BGRA 20", padded(20, 8, 'BGRA', 64), 80, 8);
    check("24-bit 33", padded(33, 8, 24, 64), 99, 8);
    CVPixelBufferRef own = NULL;
    void *memory = calloc(1, 1472 * 480);
    CVPixelBufferCreateWithBytes(NULL, 720, 480, '2vuy', memory, 1472, NULL, NULL, NULL, &own);
    check("the program's own rows", own, 1440, 480);
    free(memory);
    return 0;
}
