#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#include <objc/runtime.h>

#include "bridge.h"
#include "image_data.h"

/* An image made from a program's memory reads that memory whenever it is drawn, also what the program wrote there since.
   The host gets a copy, for AppKit may draw later, or after the program freed the memory, and a newer one when that changed.
   Only pixels a bitmap context takes as they are come straight from there. */
@interface S32ImageData : NSObject {
@public
    uint32_t data;
    size_t block; /* the size of the heap block at data */
    size_t row, span;
    CGDataProviderRef given; /* kept by the image */
    const uint8_t *shown;    /* what the newest image shows */
    CGImageRef newest;       /* NULL while that is the image itself */
    CGDataProviderRef live;  /* on the program's memory itself */
    CGImageRef whole, seen;  /* the image of a part or copy, and that one's newest when this was made from it */
    BOOL copy;
    CGRect part;
    CGDataProviderRef lent; /* a part's provider, once the program asked for it */
}
@end

@implementation S32ImageData
- (void)dealloc
{
    CGImageRelease(newest);
    CGDataProviderRelease(live);
    CGImageRelease(whole);
    CGImageRelease(seen);
    CGDataProviderRelease(lent);
    [super dealloc];
}
@end

static char key, shadow_key;
enum { SMALL = 16 << 10 }; /* bytes that are compared sooner than another image is made */

static S32ImageData *record_of(CGImageRef image) { return image ? objc_getAssociatedObject((id)image, &key) : nil; }

static void keep(CGImageRef image, S32ImageData *r)
{
    objc_setAssociatedObject((id)image, &key, r, OBJC_ASSOCIATION_RETAIN_NONATOMIC); /* the other kind would autorelease it in the getter */
    [r release];
}

size_t s32_readable(uint32_t data, size_t size)
{
    if (size <= UINT32_MAX && gmem_is_mapped(data, (uint32_t)size)) return size;
    size_t done = 0;
    while (done < size && (uint64_t)data + done <= UINT32_MAX) {
        uint32_t at = data + (uint32_t)done, part = GMEM_PAGE - (at & (GMEM_PAGE - 1));
        if (!gmem_is_mapped(at, part)) break;
        done += part;
    }
    return done < size ? done : size;
}

void s32_image_reads(CGImageRef image, CGDataProviderRef given, uint32_t data, const void *shown, size_t span)
{
    S32ImageData *r = [[S32ImageData alloc] init];
    r->data = data;
    r->block = gmalloc_size(data);
    r->row = CGImageGetBytesPerRow(image);
    r->span = span;
    r->given = given;
    r->shown = shown;
    keep(image, r);
}

static CGImageRef cut_out(CGImageRef image, BOOL copy, CGRect part)
{
    return copy ? CGImageCreateCopy(image) : CGImageCreateWithImageInRect(image, part);
}

static CGImageRef made_from(CGImageRef whole, BOOL copy, CGRect part)
{
    S32ImageData *of = record_of(whole);
    if (!of) return cut_out(whole, copy, part);
    CGImageRef seen;
    @synchronized(of) {
        seen = CGImageRetain(of->newest ? of->newest : whole);
    }
    CGImageRef image = cut_out(seen, copy, part);
    if (image == seen) {
        CGImageRelease(image);
        image = CGImageRetain(whole);
    }
    if (!image || image == whole) {
        CGImageRelease(seen);
        return image;
    }
    S32ImageData *r = [[S32ImageData alloc] init];
    r->whole = CGImageRetain(whole);
    r->seen = seen;
    r->copy = copy;
    r->part = part;
    keep(image, r);
    return image;
}

CGImageRef s32_image_part(CGImageRef whole, CGRect part) { return made_from(whole, NO, part); }
CGImageRef s32_image_copy(CGImageRef whole) { return made_from(whole, YES, CGRectNull); }

static void free_bytes(void *info, const void *bytes, size_t size)
{
    (void)info;
    (void)size;
    free((void *)(uintptr_t)bytes);
}

static CGImageRef made_again(CGImageRef image, CGDataProviderRef provider)
{
    size_t width = CGImageGetWidth(image), height = CGImageGetHeight(image), depth = CGImageGetBitsPerComponent(image);
    size_t pixel = CGImageGetBitsPerPixel(image), row = CGImageGetBytesPerRow(image);
    const CGFloat *decode = CGImageGetDecode(image);
    bool smooth = CGImageGetShouldInterpolate(image);
    if (CGImageIsMask(image)) return CGImageMaskCreate(width, height, depth, pixel, row, provider, decode, smooth);
    return CGImageCreate(width, height, depth, pixel, row, CGImageGetColorSpace(image), CGImageGetBitmapInfo(image), provider, decode,
                         smooth, CGImageGetRenderingIntent(image));
}

static void read_again(S32ImageData *r, CGImageRef image, size_t readable)
{
    uint8_t *bytes = malloc(r->span);
    if (!bytes) return;
    memcpy(bytes, g2h(r->data), readable);
    memcpy(bytes + readable, r->shown + readable, r->span - readable);
    CGDataProviderRef provider = CGDataProviderCreateWithData(NULL, bytes, r->span, free_bytes);
    CGImageRef made = made_again(image, provider);
    CGDataProviderRelease(provider);
    if (!made) return;
    CGImageRelease(r->newest);
    r->newest = made;
    r->shown = bytes;
}

/* Without such a function macOS copies the whole image each time it draws a part. */
static void not_ours(void *info, const void *bytes, size_t size) { (void)info, (void)bytes, (void)size; }

static BOOL still_there(S32ImageData *r) { return !r->block || gmalloc_size(r->data) == r->block; }

struct lent {
    CGImageRef image; /* the one that reads the program's memory */
    size_t from, size;
};

static size_t lent_bytes(void *info, void *to, off_t position, size_t count)
{
    const struct lent *l = info;
    S32ImageData *r = record_of(l->image);
    if (position < 0 || (size_t)position >= l->size) return 0;
    if (count > l->size - (size_t)position) count = l->size - (size_t)position;
    size_t at = l->from + (size_t)position;
    @synchronized(r) {
        size_t readable = still_there(r) ? s32_readable(r->data, r->span) : 0, live = at < readable ? MIN(count, readable - at) : 0;
        if (live) memcpy(to, (uint8_t *)g2h(r->data) + at, live);
        memcpy((uint8_t *)to + live, r->shown + at + live, count - live);
    }
    return count;
}

static void lent_released(void *info)
{
    struct lent *l = info;
    CGImageRelease(l->image);
    free(l);
}

/* A part has the rows of its image, from its first pixel to its last. */
static CGDataProviderRef lend(CGImageRef image)
{
    static const CGDataProviderDirectCallbacks calls = {.version = 0, .getBytesAtPosition = lent_bytes, .releaseInfo = lent_released};
    size_t row = CGImageGetBytesPerRow(image), pixel = CGImageGetBitsPerPixel(image), bits = 0;
    struct lent l = {image, 0, row * (CGImageGetHeight(image) - 1) + (CGImageGetWidth(image) * pixel + 7) / 8};
    S32ImageData *r = record_of(image);
    for (; r->whole; l.image = r->whole, r = record_of(l.image)) {
        if (r->copy) continue;
        CGRect all = CGRectMake(0, 0, CGImageGetWidth(r->whole), CGImageGetHeight(r->whole)), part = CGRectIntersection(CGRectIntegral(r->part), all);
        l.from += (size_t)part.origin.y * row;
        bits += (size_t)part.origin.x * pixel;
    }
    l.from += bits / 8;
    if (r->row != row || l.from + l.size > r->span) return NULL;
    struct lent *kept = malloc(sizeof(*kept));
    if (!kept) return NULL;
    *kept = l;
    CGImageRetain(l.image);
    CGDataProviderRef provider = CGDataProviderCreateDirect(kept, (off_t)l.size, &calls);
    if (!provider) lent_released(kept);
    return provider;
}

CGDataProviderRef s32_image_given_provider(CGImageRef image)
{
    S32ImageData *r = record_of(image);
    if (!r) return NULL;
    if (!r->whole) return r->given;
    if (r->copy) return s32_image_given_provider(r->whole);
    @synchronized(r) {
        if (!r->lent) r->lent = lend(image);
        return r->lent;
    }
}

CGImageRef s32_image_now(CGImageRef image, size_t first, size_t rows)
{
    S32ImageData *r = record_of(image);
    if (!r) return CGImageRetain(image);
    size_t height = CGImageGetHeight(image);
    if (first > height) first = height;
    if (rows > height - first) rows = height - first;
    @synchronized(r) {
        if (r->whole) {
            CGImageRef now = s32_image_now(r->whole, first + (r->copy ? 0 : (size_t)MAX(r->part.origin.y, 0)), rows + 1);
            CGImageRef made = now == r->seen ? NULL : cut_out(now, r->copy, r->part);
            if (made) {
                CGImageRelease(r->newest);
                CGImageRelease(r->seen);
                r->newest = made;
                r->seen = now;
            } else {
                CGImageRelease(now);
            }
        } else if (still_there(r)) {
            size_t readable = s32_readable(r->data, r->span), from = first * r->row, to = MIN((first + rows) * r->row, readable);
            if (from < to && memcmp(r->shown + from, (uint8_t *)g2h(r->data) + from, to - from)) read_again(r, image, readable);
        }
        return CGImageRetain(r->newest ? r->newest : image);
    }
}

static BOOL taken_as_it_is(CGContextRef context, CGImageRef image)
{
    if (CGBitmapContextGetBitsPerPixel(context) != 32 || CGImageIsMask(image) || CGImageGetDecode(image)) return NO;
    if (CGImageGetBitsPerPixel(image) != 32 || CGImageGetBitsPerComponent(image) != 8) return NO;
    if (CGImageGetBitmapInfo(image) != (kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host)) return NO;
    CGColorSpaceRef space = CGBitmapContextGetColorSpace(context), pixels = CGImageGetColorSpace(image);
    return space && pixels && CFEqual(space, pixels);
}

/* A new one each time: macOS may keep what it made of an image's pixels as long as there is the image. */
static CGImageRef live_image(CGImageRef image)
{
    S32ImageData *r = record_of(image);
    if (r && r->whole) {
        CGImageRef whole = live_image(r->whole), made = cut_out(whole, r->copy, r->part);
        CGImageRelease(whole);
        return made;
    }
    if (!r || r->span <= SMALL || !still_there(r) || s32_readable(r->data, r->span) < r->span)
        return s32_image_now(image, 0, SIZE_MAX);
    @synchronized(r) {
        if (!r->live) r->live = CGDataProviderCreateWithData(NULL, g2h(r->data), r->span, not_ours);
    }
    CGImageRef made = made_again(image, r->live);
    return made ? made : s32_image_now(image, 0, SIZE_MAX);
}

static void rows_drawn(CGContextRef context, CGRect r, CGImageRef image, size_t *first, size_t *rows)
{
    double height = (double)CGImageGetHeight(image), each = height / r.size.height;
    *first = 0;
    *rows = SIZE_MAX;
    if (!(r.size.width > 0 && r.size.height > 0) || CGRectIsInfinite(r) || objc_getAssociatedObject((id)context, &shadow_key)) return;
    CGRect seen = CGRectIntersection(r, CGContextGetClipBoundingBox(context));
    if (CGRectIsEmpty(seen)) return; /* it may still cast a shadow set with NSShadow */
    double beside = ceil(each) + 2, top = floor((CGRectGetMaxY(r) - CGRectGetMaxY(seen)) * each) - beside;
    double end = ceil((CGRectGetMaxY(r) - CGRectGetMinY(seen)) * each) + beside;
    *first = top > 0 ? (size_t)top : 0;
    *rows = (size_t)MIN(end, height) - *first;
}

void s32_context_has_shadow(CGContextRef context) { objc_setAssociatedObject((id)context, &shadow_key, @YES, OBJC_ASSOCIATION_ASSIGN); }

void s32_draw_image(CGContextRef context, CGRect rect, CGImageRef image)
{
    if (!record_of(image)) {
        CGContextDrawImage(context, rect, image);
        return;
    }
    size_t first, rows;
    CGImageRef now;
    if (taken_as_it_is(context, image)) {
        now = live_image(image);
    } else {
        rows_drawn(context, rect, image, &first, &rows);
        now = s32_image_now(image, first, rows);
    }
    CGContextDrawImage(context, rect, now);
    CGImageRelease(now);
}
