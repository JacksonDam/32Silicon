#include "bridge.h"
#include "handles.h"
#include "../cpu/cpu.h"
#include "../log.h"

#include <CoreVideo/CoreVideo.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(CVTimeStamp) == 80, "CVTimeStamp matches the i386 layout");
_Static_assert(sizeof(CVTime) == 16, "CVTime matches the i386 layout");

struct mirror {
    CVPixelBufferRef buffer;
    uint32_t base;
    uint32_t size;
    uint32_t plane_offsets[8];
    int locks;
    int read_only;
    struct mirror *next;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct mirror *mirrors;

static CVPixelBufferRef buffer_at(uint32_t guest)
{
    CFTypeRef object = s32_cf_from_guest(guest);
    return object && CFGetTypeID(object) == CVPixelBufferGetTypeID() ? (CVPixelBufferRef)object : NULL;
}

static struct mirror *find_mirror(CVPixelBufferRef buffer)
{
    for (struct mirror *m = mirrors; m; m = m->next) {
        if (m->buffer == buffer) return m;
    }
    return NULL;
}

static int host_in_guest(CVPixelBufferRef buffer)
{
    void *base = CVPixelBufferIsPlanar(buffer) ? CVPixelBufferGetBaseAddressOfPlane(buffer, 0) : CVPixelBufferGetBaseAddress(buffer);
    return base && h_in_guest(base);
}

/* The bytes per row that the program sees. Decoders now pad rows to 64 bytes (720 pixels of 2vuy: 1472, not 1440), and
   programs that made room for rows of whole pixels, rounded up to 16 bytes, drop the longer frames. */
static size_t guest_row(CVPixelBufferRef buffer)
{
    size_t row = CVPixelBufferGetBytesPerRow(buffer), left = 0, right = 0;
    if (CVPixelBufferIsPlanar(buffer)) return row;
    CVPixelBufferGetExtendedPixels(buffer, &left, &right, NULL, NULL);
    if (left || right) return row;
    CFDictionaryRef format = CVPixelFormatDescriptionCreateWithPixelFormatType(NULL, CVPixelBufferGetPixelFormatType(buffer));
    if (!format) return row;
    int bits = 0, across = 1;
    CFNumberRef number = CFDictionaryGetValue(format, kCVPixelFormatBitsPerBlock);
    if (number) CFNumberGetValue(number, kCFNumberIntType, &bits);
    number = CFDictionaryGetValue(format, kCVPixelFormatBlockWidth);
    if (number) CFNumberGetValue(number, kCFNumberIntType, &across);
    CFRelease(format);
    if (bits <= 0 || across <= 0) return row;
    size_t blocks = (CVPixelBufferGetWidth(buffer) + (size_t)across - 1) / (size_t)across;
    size_t packed = ((blocks * (size_t)bits + 7) / 8 + 15) & ~(size_t)15;
    if (!packed || packed >= row) return row;
    /* a program's own memory keeps its rows; the address is only known while the buffer is locked */
    if (CVPixelBufferLockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly) != kCVReturnSuccess) return row;
    int own = host_in_guest(buffer);
    CVPixelBufferUnlockBaseAddress(buffer, kCVPixelBufferLock_ReadOnly);
    return own ? row : packed;
}

/* with the extra rows that a program asked for below the picture */
static size_t plane_bytes(CVPixelBufferRef buffer, size_t plane)
{
    size_t below = 0, height = CVPixelBufferGetHeight(buffer);
    CVPixelBufferGetExtendedPixels(buffer, NULL, NULL, NULL, &below);
    if (!CVPixelBufferIsPlanar(buffer)) return guest_row(buffer) * (height + below);
    size_t rows = CVPixelBufferGetHeightOfPlane(buffer, plane);
    return CVPixelBufferGetBytesPerRowOfPlane(buffer, plane) * (rows + (height ? below * rows / height : 0));
}

static void *host_plane(CVPixelBufferRef buffer, size_t plane)
{
    return CVPixelBufferIsPlanar(buffer) ? CVPixelBufferGetBaseAddressOfPlane(buffer, plane) : CVPixelBufferGetBaseAddress(buffer);
}

static size_t plane_count(CVPixelBufferRef buffer)
{
    size_t n = CVPixelBufferIsPlanar(buffer) ? CVPixelBufferGetPlaneCount(buffer) : 1;
    return n > 8 ? 8 : n;
}

static void copy_planes(CVPixelBufferRef buffer, struct mirror *m, int to_guest)
{
    for (size_t p = 0; p < plane_count(buffer); ++p) {
        void *host = host_plane(buffer, p);
        if (!host) continue;
        uint8_t *guest = g2h(m->base + m->plane_offsets[p]);
        size_t size = plane_bytes(buffer, p), row = size, host_row = size;
        if (!CVPixelBufferIsPlanar(buffer)) {
            row = guest_row(buffer);
            host_row = CVPixelBufferGetBytesPerRow(buffer);
            if (row == host_row) row = host_row = size;
        }
        for (size_t at = 0, y = 0; at < size; at += row, ++y) {
            if (to_guest) memcpy(guest + at, (uint8_t *)host + y * host_row, row);
            else memcpy((uint8_t *)host + y * host_row, guest + at, row);
        }
    }
}

BRIDGE(b_CVPixelBufferLockBaseAddress)
{
    CVPixelBufferRef buffer = buffer_at(A(c, 0));
    if (!buffer) {
        R32(c, (uint32_t)kCVReturnInvalidArgument);
        return;
    }
    CVReturn r = CVPixelBufferLockBaseAddress(buffer, A(c, 1));
    if (r != kCVReturnSuccess || host_in_guest(buffer)) {
        R32(c, (uint32_t)r);
        return;
    }
    pthread_mutex_lock(&lock);
    struct mirror *m = find_mirror(buffer);
    if (!m) {
        m = calloc(1, sizeof(*m));
        m->buffer = buffer;
        uint32_t total = 0;
        for (size_t p = 0; p < plane_count(buffer); ++p) {
            m->plane_offsets[p] = total;
            total += (uint32_t)((plane_bytes(buffer, p) + 15) & ~(size_t)15);
        }
        m->size = total;
        m->base = gmalloc(total ? total : 16);
        m->read_only = 1;
        m->next = mirrors;
        mirrors = m;
        copy_planes(buffer, m, 1);
    }
    if (!(A(c, 1) & kCVPixelBufferLock_ReadOnly)) m->read_only = 0;
    m->locks++;
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)r);
}

BRIDGE(b_CVPixelBufferUnlockBaseAddress)
{
    CVPixelBufferRef buffer = buffer_at(A(c, 0));
    if (!buffer) {
        R32(c, (uint32_t)kCVReturnInvalidArgument);
        return;
    }
    pthread_mutex_lock(&lock);
    struct mirror *m = find_mirror(buffer);
    if (m && --m->locks <= 0) {
        if (!m->read_only) copy_planes(buffer, m, 0);
        for (struct mirror **p = &mirrors; *p; p = &(*p)->next) {
            if (*p == m) {
                *p = m->next;
                break;
            }
        }
        gfree(m->base);
        free(m);
    }
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)CVPixelBufferUnlockBaseAddress(buffer, A(c, 1)));
}

BRIDGE(b_CVPixelBufferFillExtendedPixels)
{
    CVPixelBufferRef buffer = buffer_at(A(c, 0));
    if (!buffer) {
        R32(c, (uint32_t)kCVReturnInvalidArgument);
        return;
    }
    pthread_mutex_lock(&lock);
    struct mirror *m = find_mirror(buffer);
    if (m) copy_planes(buffer, m, 0);
    CVReturn r = CVPixelBufferFillExtendedPixels(buffer);
    if (m) copy_planes(buffer, m, 1);
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)r);
}

/* what the attached display dimensions say; an aperture and an aspect ratio alone change nothing */
BRIDGE(b_CVImageBufferGetDisplaySize)
{
    CVImageBufferRef buffer = (CVImageBufferRef)s32_cf_from_guest(A(c, 0));
    CFDictionaryRef attached = buffer ? CVBufferGetAttachments(buffer, kCVAttachmentMode_ShouldPropagate) : NULL;
    int told = attached && CFDictionaryContainsKey(attached, kCVImageBufferDisplayDimensionsKey);
    CGSize size = !buffer ? CGSizeZero : told ? CVImageBufferGetDisplaySize(buffer) : CVImageBufferGetEncodedSize(buffer);
    float pair[2] = {(float)size.width, (float)size.height};
    uint64_t bits;
    memcpy(&bits, pair, 8);
    R64(c, bits);
}

static uint32_t guest_plane(CVPixelBufferRef buffer, size_t plane)
{
    void *host = host_plane(buffer, plane);
    if (host && h_in_guest(host)) return h2g(host);
    pthread_mutex_lock(&lock);
    struct mirror *m = find_mirror(buffer);
    uint32_t address = m && plane < 8 ? m->base + m->plane_offsets[plane] : 0;
    pthread_mutex_unlock(&lock);
    return address;
}

BRIDGE(b_CVPixelBufferGetBaseAddress)
{
    CVPixelBufferRef buffer = buffer_at(A(c, 0));
    R32(c, buffer ? guest_plane(buffer, 0) : 0);
}

BRIDGE(b_CVPixelBufferGetBaseAddressOfPlane)
{
    CVPixelBufferRef buffer = buffer_at(A(c, 0));
    R32(c, buffer && CVPixelBufferIsPlanar(buffer) && A(c, 1) < CVPixelBufferGetPlaneCount(buffer) ? guest_plane(buffer, A(c, 1)) : 0);
}

BRIDGE(b_CVPixelBufferGetBytesPerRow)
{
    CVPixelBufferRef buffer = buffer_at(A(c, 0));
    R32(c, buffer ? (uint32_t)guest_row(buffer) : 0);
}

BRIDGE(b_CVPixelBufferGetPixelFormatType)
{
    CVPixelBufferRef buffer = buffer_at(A(c, 0));
    R32(c, buffer ? CVPixelBufferGetPixelFormatType(buffer) : 0);
}

static void give_buffer(uint32_t out, CVReturn r, CVPixelBufferRef buffer)
{
    if (out) gw32(out, r == kCVReturnSuccess && buffer ? s32_cf_to_guest(buffer) : 0);
}

BRIDGE(b_CVPixelBufferCreate)
{
    CVPixelBufferRef buffer = NULL;
    CVReturn r = CVPixelBufferCreate(NULL, A(c, 1), A(c, 2), A(c, 3), (CFDictionaryRef)s32_cf_from_guest(A(c, 4)), &buffer);
    give_buffer(A(c, 5), r, buffer);
    R32(c, (uint32_t)r);
}

struct release_info {
    uint32_t callback;
    uint32_t refcon;
    uint32_t base;
    uint32_t size;
    uint32_t planes;
    uint32_t addresses;
};

static void release_bytes(void *info, const void *base)
{
    struct release_info *r = info;
    (void)base;
    if (r->callback) {
        uint32_t args[2] = {r->refcon, r->base};
        cpu_call(r->callback, args, 2);
    }
    free(r);
}

BRIDGE(b_CVPixelBufferCreateWithBytes)
{
    struct release_info *info = calloc(1, sizeof(*info));
    *info = (struct release_info){A(c, 6), A(c, 7), A(c, 4), 0, 0, 0};
    CVPixelBufferRef buffer = NULL;
    CVReturn r = CVPixelBufferCreateWithBytes(NULL, A(c, 1), A(c, 2), A(c, 3), g2h(A(c, 4)), A(c, 5), release_bytes, info,
                                              (CFDictionaryRef)s32_cf_from_guest(A(c, 8)), &buffer);
    if (r != kCVReturnSuccess) free(info);
    give_buffer(A(c, 9), r, buffer);
    R32(c, (uint32_t)r);
}

static void release_planar(void *info, const void *data, size_t size, size_t planes, const void *addresses[])
{
    struct release_info *r = info;
    (void)data;
    (void)size;
    (void)planes;
    (void)addresses;
    if (r->callback) {
        uint32_t args[5] = {r->refcon, r->base, r->size, r->planes, r->addresses};
        cpu_call(r->callback, args, 5);
    }
    if (r->addresses) gfree(r->addresses);
    free(r);
}

BRIDGE(b_CVPixelBufferCreateWithPlanarBytes)
{
    size_t planes = A(c, 6);
    if (planes < 1 || planes > 8) {
        R32(c, (uint32_t)kCVReturnInvalidArgument);
        return;
    }
    void *bases[8];
    size_t widths[8], heights[8], rows[8];
    for (size_t p = 0; p < planes; ++p) {
        bases[p] = g2h(gr32(A(c, 7) + 4 * (uint32_t)p));
        widths[p] = gr32(A(c, 8) + 4 * (uint32_t)p);
        heights[p] = gr32(A(c, 9) + 4 * (uint32_t)p);
        rows[p] = gr32(A(c, 10) + 4 * (uint32_t)p);
    }
    struct release_info *info = calloc(1, sizeof(*info));
    uint32_t copy = gmalloc(4 * planes);
    for (size_t p = 0; p < planes; ++p) gw32(copy + 4 * (uint32_t)p, gr32(A(c, 7) + 4 * (uint32_t)p));
    *info = (struct release_info){A(c, 11), A(c, 12), A(c, 4), A(c, 5), (uint32_t)planes, copy};
    CVPixelBufferRef buffer = NULL;
    CVReturn r = CVPixelBufferCreateWithPlanarBytes(NULL, A(c, 1), A(c, 2), A(c, 3), A(c, 4) ? g2h(A(c, 4)) : NULL, A(c, 5),
                                                    planes, bases, widths, heights, rows, release_planar, info,
                                                    (CFDictionaryRef)s32_cf_from_guest(A(c, 13)), &buffer);
    if (r != kCVReturnSuccess) {
        gfree(copy);
        free(info);
    }
    give_buffer(A(c, 14), r, buffer);
    R32(c, (uint32_t)r);
}

static CVDisplayLinkRef link_at(uint32_t guest)
{
    CFTypeRef object = s32_cf_from_guest(guest);
    return object && CFGetTypeID(object) == CVDisplayLinkGetTypeID() ? (CVDisplayLinkRef)object : NULL;
}

BRIDGE(b_CVDisplayLinkGetCurrentTime)
{
    CVDisplayLinkRef link = link_at(A(c, 0));
    CVTimeStamp now = {0};
    if (A(c, 1)) memcpy(&now, g2h(A(c, 1)), sizeof(now));
    CVReturn r = link && A(c, 1) ? CVDisplayLinkGetCurrentTime(link, &now) : kCVReturnInvalidArgument;
    s32_time_field_to_guest(&now, 16);
    if (r == kCVReturnSuccess) memcpy(g2h(A(c, 1)), &now, sizeof(now));
    R32(c, (uint32_t)r);
}

BRIDGE(b_CVDisplayLinkTranslateTime)
{
    CVDisplayLinkRef link = link_at(A(c, 0));
    if (!link || !A(c, 1) || !A(c, 2)) {
        R32(c, (uint32_t)kCVReturnInvalidArgument);
        return;
    }
    CVTimeStamp in, out;
    memcpy(&in, g2h(A(c, 1)), sizeof(in));
    memcpy(&out, g2h(A(c, 2)), sizeof(out));
    s32_time_field_to_host(&in, 16);
    CVReturn r = CVDisplayLinkTranslateTime(link, &in, &out);
    s32_time_field_to_guest(&out, 16);
    memcpy(g2h(A(c, 2)), &out, sizeof(out));
    R32(c, (uint32_t)r);
}

static void return_time(struct gcall *c, CVTime t)
{
    memcpy(g2h(A(c, 0)), &t, sizeof(t));
    R32(c, A(c, 0));
    c->pop = 4;
}

BRIDGE(b_CVDisplayLinkGetNominalOutputVideoRefreshPeriod)
{
    CVDisplayLinkRef link = link_at(A(c, 1));
    return_time(c, link ? CVDisplayLinkGetNominalOutputVideoRefreshPeriod(link) : kCVZeroTime);
}

BRIDGE(b_CVDisplayLinkGetOutputVideoLatency)
{
    CVDisplayLinkRef link = link_at(A(c, 1));
    return_time(c, link ? CVDisplayLinkGetOutputVideoLatency(link) : kCVZeroTime);
}

struct link_callback {
    uint32_t function;
    uint32_t user_info;
    uint32_t link;
    uint32_t stamps;
};

static CVReturn link_output(CVDisplayLinkRef link, const CVTimeStamp *now, const CVTimeStamp *output, CVOptionFlags flags_in,
                            CVOptionFlags *flags_out, void *context)
{
    struct link_callback *cb = context;
    (void)link;
    if (!cb->stamps) cb->stamps = gcalloc(1, 2 * sizeof(CVTimeStamp) + 8);
    memcpy(g2h(cb->stamps), now, sizeof(*now));
    memcpy(g2h(cb->stamps + 80), output, sizeof(*output));
    s32_time_field_to_guest(g2h(cb->stamps), 16);
    s32_time_field_to_guest(g2h(cb->stamps + 80), 16);
    gw64(cb->stamps + 160, 0);
    uint32_t args[7] = {cb->link, cb->stamps, cb->stamps + 80, (uint32_t)flags_in, (uint32_t)(flags_in >> 32),
                        cb->stamps + 160, cb->user_info};
    CVReturn r = (CVReturn)(int32_t)(uint32_t)cpu_call(cb->function, args, 7);
    if (flags_out) *flags_out = gr64(cb->stamps + 160);
    return r;
}

BRIDGE(b_CVDisplayLinkSetOutputCallback)
{
    CVDisplayLinkRef link = link_at(A(c, 0));
    if (!link) {
        R32(c, (uint32_t)kCVReturnInvalidArgument);
        return;
    }
    if (!A(c, 1)) {
        R32(c, (uint32_t)CVDisplayLinkSetOutputCallback(link, NULL, NULL));
        return;
    }
    struct link_callback *cb = calloc(1, sizeof(*cb));
    *cb = (struct link_callback){A(c, 1), A(c, 2), A(c, 0), 0};
    R32(c, (uint32_t)CVDisplayLinkSetOutputCallback(link, link_output, cb));
}

BRIDGE(b_CVGetCurrentHostTime) { R64(c, s32_time_to_guest(CVGetCurrentHostTime())); }
BRIDGE(b_CVGetHostClockFrequency) { RD(c, s32_time_is_host() ? CVGetHostClockFrequency() : 1e9); }
BRIDGE(b_CVGetHostClockMinimumTimeDelta) { R32(c, (uint32_t)s32_time_to_guest(CVGetHostClockMinimumTimeDelta())); }

static const struct bridge_def defs[] = {
    BFN("_CVGetCurrentHostTime", b_CVGetCurrentHostTime),
    BFN("_CVGetHostClockFrequency", b_CVGetHostClockFrequency),
    BFN("_CVGetHostClockMinimumTimeDelta", b_CVGetHostClockMinimumTimeDelta),
    BFN("_CVPixelBufferLockBaseAddress", b_CVPixelBufferLockBaseAddress),
    BFN("_CVPixelBufferUnlockBaseAddress", b_CVPixelBufferUnlockBaseAddress),
    BFN("_CVPixelBufferGetBaseAddress", b_CVPixelBufferGetBaseAddress),
    BFN("_CVPixelBufferGetBaseAddressOfPlane", b_CVPixelBufferGetBaseAddressOfPlane),
    BFN("_CVPixelBufferGetBytesPerRow", b_CVPixelBufferGetBytesPerRow),
    BFN("_CVPixelBufferGetPixelFormatType", b_CVPixelBufferGetPixelFormatType),
    BFN("_CVPixelBufferCreate", b_CVPixelBufferCreate),
    BFN("_CVPixelBufferFillExtendedPixels", b_CVPixelBufferFillExtendedPixels),
    BFN("_CVImageBufferGetDisplaySize", b_CVImageBufferGetDisplaySize),
    BFN("_CVPixelBufferCreateWithBytes", b_CVPixelBufferCreateWithBytes),
    BFN("_CVPixelBufferCreateWithPlanarBytes", b_CVPixelBufferCreateWithPlanarBytes),
    BFN("_CVDisplayLinkGetCurrentTime", b_CVDisplayLinkGetCurrentTime),
    BFN("_CVDisplayLinkTranslateTime", b_CVDisplayLinkTranslateTime),
    BFN("_CVDisplayLinkGetNominalOutputVideoRefreshPeriod", b_CVDisplayLinkGetNominalOutputVideoRefreshPeriod),
    BFN("_CVDisplayLinkGetOutputVideoLatency", b_CVDisplayLinkGetOutputVideoLatency),
    BFN("_CVDisplayLinkSetOutputCallback", b_CVDisplayLinkSetOutputCallback),
};

void bridge_corevideo_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
