/* Foundation, AppKit and Core Animation functions */
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "bridge.h"
#include "objc.h"
#include "objc_internal.h"
#include "../cpu/cpu.h"
#include "../gmem.h"

int s32_cgl_set_option(int option, const GLint *value);
int s32_cgl_get_option(int option, GLint *value);

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

uint32_t s32_frame_pointer(void);
void bridge_forward(const char *name, uint32_t *id, struct gcall *c);
int s32_headless(void);

static void range_result(struct gcall *c, NSRange range)
{
    c->eax = (uint32_t)range.location;
    c->edx = (uint32_t)range.length;
}

BRIDGE(b_NSUnionRange) { range_result(c, NSUnionRange(NSMakeRange(A(c, 0), A(c, 1)), NSMakeRange(A(c, 2), A(c, 3)))); }
BRIDGE(b_NSIntersectionRange) { range_result(c, NSIntersectionRange(NSMakeRange(A(c, 0), A(c, 1)), NSMakeRange(A(c, 2), A(c, 3)))); }
BRIDGE(b_NSRangeFromString) { range_result(c, NSRangeFromString(objc_from_guest(A(c, 0)))); }

/* NSDecimal is the same 20 bytes in both */
#define DECIMAL(n) ((NSDecimal *)AP(c, n))
BRIDGE(b_NSDecimalCopy) { NSDecimalCopy(DECIMAL(0), DECIMAL(1)); }
BRIDGE(b_NSDecimalCompact) { NSDecimalCompact(DECIMAL(0)); }
BRIDGE(b_NSDecimalCompare) { R32(c, (uint32_t)NSDecimalCompare(DECIMAL(0), DECIMAL(1))); }
BRIDGE(b_NSDecimalRound) { NSDecimalRound(DECIMAL(0), DECIMAL(1), (int32_t)A(c, 2), A(c, 3)); }
BRIDGE(b_NSDecimalNormalize) { R32(c, (uint32_t)NSDecimalNormalize(DECIMAL(0), DECIMAL(1), A(c, 2))); }
BRIDGE(b_NSDecimalAdd) { R32(c, (uint32_t)NSDecimalAdd(DECIMAL(0), DECIMAL(1), DECIMAL(2), A(c, 3))); }
BRIDGE(b_NSDecimalSubtract) { R32(c, (uint32_t)NSDecimalSubtract(DECIMAL(0), DECIMAL(1), DECIMAL(2), A(c, 3))); }
BRIDGE(b_NSDecimalMultiply) { R32(c, (uint32_t)NSDecimalMultiply(DECIMAL(0), DECIMAL(1), DECIMAL(2), A(c, 3))); }
BRIDGE(b_NSDecimalDivide) { R32(c, (uint32_t)NSDecimalDivide(DECIMAL(0), DECIMAL(1), DECIMAL(2), A(c, 3))); }
BRIDGE(b_NSDecimalPower) { R32(c, (uint32_t)NSDecimalPower(DECIMAL(0), DECIMAL(1), A(c, 2), A(c, 3))); }
BRIDGE(b_NSDecimalMultiplyByPowerOf10)
{
    R32(c, (uint32_t)NSDecimalMultiplyByPowerOf10(DECIMAL(0), DECIMAL(1), (short)A(c, 2), A(c, 3)));
}
BRIDGE(b_NSDecimalString) { R32(c, objc_to_guest(NSDecimalString(DECIMAL(0), objc_from_guest(A(c, 1))))); }

BRIDGE(b_NSCreateZone)
{
    static uint32_t id;
    bridge_forward("_malloc_create_zone", &id, c);
}

BRIDGE(b_NSRecycleZone)
{
    static uint32_t id;
    bridge_forward("_malloc_destroy_zone", &id, c);
}

BRIDGE(b_NSSetZoneName)
{
    uint32_t name = gstrdup([objc_from_guest(A(c, 1)) UTF8String] ?: "");
    const uint32_t args[] = {A(c, 0), name};
    cpu_call(bridge_lookup("_malloc_set_zone_name"), args, 2);
    gfree(name);
}

BRIDGE(b_NSZoneName)
{
    const uint32_t args[] = {A(c, 0)};
    uint32_t name = cpu_call(bridge_lookup("_malloc_get_zone_name"), args, 1);
    R32(c, objc_to_guest(name ? [NSString stringWithUTF8String:g2h(name)] : @""));
}

BRIDGE(b_NSAllocateCollectable) { R32(c, gcalloc(1, A(c, 0))); }
BRIDGE(b_NSReallocateCollectable) { R32(c, grealloc(A(c, 0), A(c, 1))); }
BRIDGE(b_nothing) { R32(c, 0); }

BRIDGE(b_NSProtocolFromString)
{
    NSString *name = objc_from_guest(A(c, 0));
    R32(c, name ? objc_protocol_named([name UTF8String]) : 0);
}

BRIDGE(b_NXReadNSObjectFromCoder)
{
    id coder = objc_from_guest(A(c, 0));
    R32(c, objc_to_guest([coder decodeNXObject]));
}

BRIDGE(b_NSCountFrames)
{
    uint32_t count = 0;
    for (uint32_t frame = s32_frame_pointer(); frame && gmem_is_mapped(frame, 8) && count < 100000; ++count) {
        uint32_t next = gr32(frame);
        if (next <= frame) break;
        frame = next;
    }
    R32(c, count);
}

static uint32_t frame_at(uint32_t index)
{
    uint32_t frame = s32_frame_pointer();
    for (uint32_t k = 0; k < index && frame; ++k) {
        uint32_t next = gmem_is_mapped(frame, 8) ? gr32(frame) : 0;
        frame = next > frame ? next : 0;
    }
    return frame && gmem_is_mapped(frame, 8) ? frame : 0;
}

BRIDGE(b_NSFrameAddress) { R32(c, frame_at(A(c, 0))); }
BRIDGE(b_NSReturnAddress)
{
    uint32_t frame = frame_at(A(c, 0));
    R32(c, frame ? gr32(frame + 4) : 0);
}

/* Core Animation matrices are sixteen floats, passed on the stack */
static CATransform3D matrix_at(struct gcall *c, unsigned n)
{
    CATransform3D m;
    for (unsigned k = 0; k < 16; ++k) ((CGFloat *)&m)[k] = AF(c, n + k);
    return m;
}

static void matrix_result(struct gcall *c, CATransform3D m)
{
    float out[16];
    for (unsigned k = 0; k < 16; ++k) out[k] = (float)((CGFloat *)&m)[k];
    memcpy(AP(c, 0), out, sizeof(out));
    R32(c, A(c, 0));
    c->pop = 4;
}

BRIDGE(b_CACurrentMediaTime) { RD(c, CACurrentMediaTime()); }
BRIDGE(b_CATransform3DIsIdentity) { R32(c, CATransform3DIsIdentity(matrix_at(c, 0))); }
BRIDGE(b_CATransform3DEqualToTransform) { R32(c, CATransform3DEqualToTransform(matrix_at(c, 0), matrix_at(c, 16))); }
BRIDGE(b_CATransform3DIsAffine) { R32(c, CATransform3DIsAffine(matrix_at(c, 0))); }
BRIDGE(b_CATransform3DMakeTranslation) { matrix_result(c, CATransform3DMakeTranslation(AF(c, 1), AF(c, 2), AF(c, 3))); }
BRIDGE(b_CATransform3DMakeScale) { matrix_result(c, CATransform3DMakeScale(AF(c, 1), AF(c, 2), AF(c, 3))); }
BRIDGE(b_CATransform3DMakeRotation) { matrix_result(c, CATransform3DMakeRotation(AF(c, 1), AF(c, 2), AF(c, 3), AF(c, 4))); }
BRIDGE(b_CATransform3DTranslate) { matrix_result(c, CATransform3DTranslate(matrix_at(c, 1), AF(c, 17), AF(c, 18), AF(c, 19))); }
BRIDGE(b_CATransform3DScale) { matrix_result(c, CATransform3DScale(matrix_at(c, 1), AF(c, 17), AF(c, 18), AF(c, 19))); }
BRIDGE(b_CATransform3DRotate)
{
    matrix_result(c, CATransform3DRotate(matrix_at(c, 1), AF(c, 17), AF(c, 18), AF(c, 19), AF(c, 20)));
}
BRIDGE(b_CATransform3DConcat) { matrix_result(c, CATransform3DConcat(matrix_at(c, 1), matrix_at(c, 17))); }
BRIDGE(b_CATransform3DInvert) { matrix_result(c, CATransform3DInvert(matrix_at(c, 1))); }
BRIDGE(b_CATransform3DMakeAffineTransform)
{
    matrix_result(c, CATransform3DMakeAffineTransform(CGAffineTransformMake(AF(c, 1), AF(c, 2), AF(c, 3), AF(c, 4), AF(c, 5), AF(c, 6))));
}
BRIDGE(b_CATransform3DGetAffineTransform)
{
    CGAffineTransform t = CATransform3DGetAffineTransform(matrix_at(c, 1));
    const float out[] = {(float)t.a, (float)t.b, (float)t.c, (float)t.d, (float)t.tx, (float)t.ty};
    memcpy(AP(c, 0), out, sizeof(out));
    R32(c, A(c, 0));
    c->pop = 4;
}

static NSRect rect_at(struct gcall *c, unsigned n) { return NSMakeRect(AF(c, n), AF(c, n + 1), AF(c, n + 2), AF(c, n + 3)); }

static NSRect *rect_list(uint32_t list, uint32_t count)
{
    NSRect *rects = calloc(count + 1, sizeof(NSRect));
    const float *from = gp(list);
    for (uint32_t k = 0; from && k < count; ++k)
        rects[k] = NSMakeRect(from[4 * k], from[4 * k + 1], from[4 * k + 2], from[4 * k + 3]);
    return rects;
}

static NSColor **color_list(uint32_t list, uint32_t count)
{
    NSColor **colors = calloc(count + 1, sizeof(NSColor *));
    for (uint32_t k = 0; k < count; ++k) colors[k] = objc_from_guest(gr32(list + 4 * k));
    return colors;
}

BRIDGE(b_NSRectFillListWithGrays)
{
    uint32_t count = A(c, 2);
    NSRect *rects = rect_list(A(c, 0), count);
    CGFloat *grays = calloc(count + 1, sizeof(CGFloat));
    for (uint32_t k = 0; k < count; ++k) grays[k] = ((const float *)AP(c, 1))[k];
    NSRectFillListWithGrays(rects, grays, count);
    free(grays);
    free(rects);
}

static void fill_with_colors(struct gcall *c, NSCompositingOperation operation)
{
    uint32_t count = A(c, 2);
    NSRect *rects = rect_list(A(c, 0), count);
    NSColor **colors = color_list(A(c, 1), count);
    NSRectFillListWithColorsUsingOperation(rects, colors, count, operation);
    free(colors);
    free(rects);
}

BRIDGE(b_NSRectFillListWithColors) { fill_with_colors(c, NSCompositingOperationCopy); }
BRIDGE(b_NSRectFillListWithColorsUsingOperation) { fill_with_colors(c, A(c, 3)); }

static void tiled(struct gcall *c, int colored)
{
    uint32_t count = A(c, 11);
    NSRectEdge *sides = calloc(count + 1, sizeof(NSRectEdge));
    for (uint32_t k = 0; k < count; ++k) sides[k] = gr32(A(c, 9) + 4 * k);
    NSRect rest;
    if (colored) {
        NSColor **colors = color_list(A(c, 10), count);
        rest = NSDrawColorTiledRects(rect_at(c, 1), rect_at(c, 5), sides, colors, count);
        free(colors);
    } else {
        CGFloat *grays = calloc(count + 1, sizeof(CGFloat));
        for (uint32_t k = 0; k < count; ++k) grays[k] = ((const float *)AP(c, 10))[k];
        rest = NSDrawTiledRects(rect_at(c, 1), rect_at(c, 5), sides, grays, count);
        free(grays);
    }
    free(sides);
    const float out[] = {(float)rest.origin.x, (float)rest.origin.y, (float)rest.size.width, (float)rest.size.height};
    memcpy(AP(c, 0), out, sizeof(out));
    R32(c, A(c, 0));
    c->pop = 4;
}

BRIDGE(b_NSDrawTiledRects) { tiled(c, 0); }
BRIDGE(b_NSDrawColorTiledRects) { tiled(c, 1); }

struct bezel_part {
    uint8_t left, top, right, bottom, gray;
};

static void bezel(NSRect r, NSRect clip, const struct bezel_part *parts, int n)
{
    BOOL flipped = [[NSGraphicsContext currentContext] isFlipped];
    [NSGraphicsContext saveGraphicsState];
    for (int k = 0; k < n; ++k) {
        const struct bezel_part *p = parts + k;
        NSRect part = NSMakeRect(r.origin.x + p->left, r.origin.y + (flipped ? p->top : p->bottom), r.size.width - p->left - p->right,
                                 r.size.height - p->top - p->bottom);
        [[NSColor colorWithDeviceWhite:p->gray / 255.0 alpha:1] set];
        if (part.size.width > 0 && part.size.height > 0) NSRectFill(NSIntersectionRect(part, clip));
    }
    [NSGraphicsContext restoreGraphicsState];
}

static const struct bezel_part groove[] = {{0, 0, 0, 0, 0x9f}, {1, 1, 0, 0, 0xff}, {2, 2, 1, 1, 0x9f}, {2, 2, 2, 2, 0xb8}};
static const struct bezel_part button[] = {{0, 0, 0, 0, 0}, {0, 0, 1, 1, 0xff}, {1, 1, 1, 1, 0x9f}, {1, 1, 2, 2, 0xe9}, {2, 2, 2, 2, 0xb8}};
static const struct bezel_part dark[] = {{0, 0, 0, 0, 0xff}, {0, 0, 1, 1, 0x9f}, {1, 1, 2, 2, 0}, {2, 2, 1, 1, 0xb8}};
static const struct bezel_part light[] = {{0, 0, 0, 0, 0xb8}, {1, 1, 0, 0, 0xff}, {0, 0, 1, 1, 0x84}, {1, 1, 1, 1, 0}, {2, 2, 2, 2, 0xff}};

BRIDGE(b_NSDrawGrayBezel) { NSDrawGrayBezel(rect_at(c, 0), rect_at(c, 4)); }
BRIDGE(b_NSDrawGroove) { bezel(rect_at(c, 0), rect_at(c, 4), groove, 4); }
BRIDGE(b_NSDrawWhiteBezel) { NSDrawWhiteBezel(rect_at(c, 0), rect_at(c, 4)); }
BRIDGE(b_NSDrawButton) { bezel(rect_at(c, 0), rect_at(c, 4), button, 5); }
BRIDGE(b_NSDrawDarkBezel) { bezel(rect_at(c, 0), rect_at(c, 4), dark, 4); }
BRIDGE(b_NSDrawLightBezel) { bezel(rect_at(c, 0), rect_at(c, 4), light, 5); }
BRIDGE(b_NSDottedFrameRect) { NSDottedFrameRect(rect_at(c, 0)); }
BRIDGE(b_NSDrawWindowBackground) { NSDrawWindowBackground(rect_at(c, 0)); }
BRIDGE(b_NSHighlightRect) { NSHighlightRect(rect_at(c, 0)); }
BRIDGE(b_NSSetFocusRingStyle) { NSSetFocusRingStyle(A(c, 0)); }
BRIDGE(b_NSCopyBits) { NSCopyBits((int32_t)A(c, 0), rect_at(c, 1), NSMakePoint(AF(c, 5), AF(c, 6))); }
BRIDGE(b_NSReadPixel) { R32(c, objc_to_guest(NSReadPixel(NSMakePoint(AF(c, 0), AF(c, 1))))); }

BRIDGE(b_NSDrawBitmap)
{
    const unsigned char *planes[5] = {NULL};
    uint32_t list = A(c, 13);
    int count = (uint8_t)A(c, 10) ? (int)A(c, 7) : 1;
    for (int k = 0; list && k < count && k < 5; ++k) planes[k] = gp(gr32(list + 4 * (uint32_t)k));
    NSDrawBitmap(rect_at(c, 0), (int32_t)A(c, 4), (int32_t)A(c, 5), (int32_t)A(c, 6), (int32_t)A(c, 7), (int32_t)A(c, 8), (int32_t)A(c, 9), (uint8_t)A(c, 10) != 0,
                 (uint8_t)A(c, 11) != 0, objc_from_guest(A(c, 12)), planes);
}

BRIDGE(b_NSDrawThreePartImage)
{
    NSDrawThreePartImage(rect_at(c, 0), objc_from_guest(A(c, 4)), objc_from_guest(A(c, 5)), objc_from_guest(A(c, 6)), (uint8_t)A(c, 7) != 0, A(c, 8), AF(c, 9),
                         (uint8_t)A(c, 10) != 0);
}

BRIDGE(b_NSDrawNinePartImage)
{
    id part[9];
    for (unsigned k = 0; k < 9; ++k) part[k] = objc_from_guest(A(c, 4 + k));
    NSDrawNinePartImage(rect_at(c, 0), part[0], part[1], part[2], part[3], part[4], part[5], part[6], part[7], part[8], A(c, 13), AF(c, 14), (uint8_t)A(c, 15) != 0);
}

BRIDGE(b_NSBestDepth)
{
    BOOL exact = NO;
    R32(c, (uint32_t)NSBestDepth(objc_from_guest(A(c, 0)), (int32_t)A(c, 1), (int32_t)A(c, 2), (uint8_t)A(c, 3) != 0, &exact));
    if (A(c, 4)) gw8(A(c, 4), exact);
}
BRIDGE(b_NSPlanarFromDepth) { R32(c, NSPlanarFromDepth((NSWindowDepth)A(c, 0))); }
BRIDGE(b_NSColorSpaceFromDepth) { R32(c, objc_to_guest(NSColorSpaceFromDepth((NSWindowDepth)A(c, 0)))); }
BRIDGE(b_NSBitsPerSampleFromDepth) { R32(c, (uint32_t)NSBitsPerSampleFromDepth((NSWindowDepth)A(c, 0))); }
BRIDGE(b_NSBitsPerPixelFromDepth) { R32(c, (uint32_t)NSBitsPerPixelFromDepth((NSWindowDepth)A(c, 0))); }
BRIDGE(b_NSNumberOfColorComponents) { R32(c, (uint32_t)NSNumberOfColorComponents(objc_from_guest(A(c, 0)))); }
BRIDGE(b_NSAvailableWindowDepths)
{
    static uint32_t list;
    if (!list) {
        const NSWindowDepth *depths = NSAvailableWindowDepths();
        uint32_t count = 0;
        while (depths[count]) ++count;
        uint32_t made = gcalloc(count + 1, 4);
        for (uint32_t k = 0; k < count; ++k) gw32(made + 4 * k, (uint32_t)depths[k]);
        list = made;
    }
    R32(c, list);
}

BRIDGE(b_NSConvertGlyphsToPackedGlyphs)
{
    R32(c, (uint32_t)NSConvertGlyphsToPackedGlyphs(AP(c, 0), (int32_t)A(c, 1), A(c, 2), AP(c, 3)));
}

static NSArray *window_numbers(void) { return [NSWindow windowNumbersWithOptions:NSWindowNumberListAllSpaces] ?: @[]; }
static void window_list(uint32_t size, uint32_t list)
{
    NSArray *numbers = window_numbers();
    for (uint32_t k = 0; k < size && k < [numbers count]; ++k) gw32(list + 4 * k, (uint32_t)[numbers[k] intValue]);
}
BRIDGE(b_NSCountWindows) { gw32(A(c, 0), (uint32_t)[window_numbers() count]); }
BRIDGE(b_NSCountWindowsForContext) { gw32(A(c, 1), (uint32_t)[window_numbers() count]); }
BRIDGE(b_NSWindowList) { window_list(A(c, 0), A(c, 1)); }
BRIDGE(b_NSWindowListForContext) { window_list(A(c, 1), A(c, 2)); }

BRIDGE(b_NSGetWindowServerMemory)
{
    if (A(c, 1)) gw32(A(c, 1), 0);
    if (A(c, 2)) gw32(A(c, 2), 0);
    if (A(c, 3)) gw32(A(c, 3), 0);
    R32(c, 0);
}

BRIDGE(b_NSCreateFileContentsPboardType) { R32(c, objc_to_guest(NSCreateFileContentsPboardType(objc_from_guest(A(c, 0))))); }
BRIDGE(b_NSCreateFilenamePboardType) { R32(c, objc_to_guest(NSCreateFilenamePboardType(objc_from_guest(A(c, 0))))); }
BRIDGE(b_NSGetFileType) { R32(c, objc_to_guest(NSGetFileType(objc_from_guest(A(c, 0))))); }
BRIDGE(b_NSGetFileTypes) { R32(c, objc_to_guest(NSGetFileTypes(objc_from_guest(A(c, 0))))); }

BRIDGE(b_NSAccessibilityRaiseBadArgumentException)
{
    id exception = nil;
    @try {
        NSAccessibilityRaiseBadArgumentException(objc_from_guest(A(c, 0)), objc_from_guest(A(c, 1)), objc_from_guest(A(c, 2)));
    } @catch (id e) {
        exception = e;
    }
    if (exception) objc_throw_to_guest(c, exception);
}

BRIDGE(b_NSInterfaceStyleForKey) { R32(c, 3); }
BRIDGE(b_NSIsControllerMarker) { R32(c, NSIsControllerMarker(objc_from_guest(A(c, 0)))); }

BRIDGE(b_NSOpenGLGetOption)
{
    GLint value = 0;
    s32_cgl_get_option((int)A(c, 0), &value);
    gw32(A(c, 1), (uint32_t)value);
}
BRIDGE(b_NSOpenGLSetOption)
{
    GLint value = (GLint)A(c, 1);
    s32_cgl_set_option((int)A(c, 0), &value);
}
BRIDGE(b_NSOpenGLGetVersion)
{
    if (A(c, 0)) gw32(A(c, 0), 1);
    if (A(c, 1)) gw32(A(c, 1), 2);
}

BRIDGE(b_NSPerformService) { R32(c, !s32_headless() && NSPerformService(objc_from_guest(A(c, 0)), objc_from_guest(A(c, 1)))); }
BRIDGE(b_NSRegisterServicesProvider) { NSRegisterServicesProvider(objc_from_guest(A(c, 0)), objc_from_guest(A(c, 1))); }
BRIDGE(b_NSUnregisterServicesProvider) { NSUnregisterServicesProvider(objc_from_guest(A(c, 0))); }
BRIDGE(b_NSShowsServicesMenuItem) { R32(c, NSShowsServicesMenuItem(objc_from_guest(A(c, 0)))); }
BRIDGE(b_NSSetShowsServicesMenuItem) { R32(c, (uint32_t)NSSetShowsServicesMenuItem(objc_from_guest(A(c, 0)), (uint8_t)A(c, 1) != 0)); }
BRIDGE(b_NSUpdateDynamicServices) { NSUpdateDynamicServices(); }

BRIDGE(b_NSShowAnimationEffect)
{
    if (!s32_headless()) NSShowAnimationEffect(A(c, 0), NSMakePoint(AF(c, 1), AF(c, 2)), NSMakeSize(AF(c, 3), AF(c, 4)), nil, NULL, NULL);
    uint32_t delegate = A(c, 5), sel = A(c, 6), context = A(c, 7);
    if (!delegate || !sel) return;
    s32_main_turn_after(s32_headless() ? 0 : 0.4, ^{
        uint32_t imp = objc_lookup_imp(delegate, sel, 0);
        const uint32_t args[] = {delegate, sel, context};
        if (imp) cpu_call(imp, args, 3);
    });
}

BRIDGE(b_SSRandomFloatBetween)
{
    float a = AF(c, 0), b = AF(c, 1);
    RD(c, a + (b - a) * (float)((double)random() / 0x7fffffff));
}

static const struct bridge_def defs[] = {
#define D(name) BFN("_" #name, b_##name)
    D(NSUnionRange), D(NSIntersectionRange), D(NSRangeFromString), D(NSDecimalCopy), D(NSDecimalCompact), D(NSDecimalCompare), D(NSDecimalRound), D(NSDecimalNormalize),
    D(NSDecimalAdd), D(NSDecimalSubtract), D(NSDecimalMultiply), D(NSDecimalDivide), D(NSDecimalPower), D(NSDecimalMultiplyByPowerOf10), D(NSDecimalString),
    BFN("_NSCreateZone", b_NSCreateZone), BFN("_NSRecycleZone", b_NSRecycleZone), D(NSSetZoneName), D(NSZoneName), D(NSAllocateCollectable), D(NSReallocateCollectable), BFN("_NSRecordAllocationEvent", b_nothing), BFN("_NSIsFreedObject", b_nothing), BFN("_NSExceptionHandlerResume", b_nothing), D(SSRandomFloatBetween),
    D(NSProtocolFromString), D(NXReadNSObjectFromCoder), D(NSCountFrames), D(NSFrameAddress), D(NSReturnAddress),
    D(CACurrentMediaTime), D(CATransform3DIsIdentity), D(CATransform3DEqualToTransform), D(CATransform3DIsAffine), D(CATransform3DMakeTranslation), D(CATransform3DMakeScale),
    D(CATransform3DMakeRotation), D(CATransform3DTranslate), D(CATransform3DScale), D(CATransform3DRotate), D(CATransform3DConcat), D(CATransform3DInvert),
    D(CATransform3DMakeAffineTransform), D(CATransform3DGetAffineTransform),
    D(NSRectFillListWithGrays), D(NSRectFillListWithColors), D(NSRectFillListWithColorsUsingOperation), D(NSDrawTiledRects), D(NSDrawColorTiledRects), D(NSDrawGrayBezel),
    D(NSDrawGroove), D(NSDrawWhiteBezel), D(NSDrawButton), D(NSDrawDarkBezel), D(NSDrawLightBezel), D(NSDottedFrameRect), D(NSDrawWindowBackground), D(NSHighlightRect),
    D(NSSetFocusRingStyle), D(NSCopyBits), D(NSReadPixel), D(NSDrawBitmap), D(NSDrawThreePartImage), D(NSDrawNinePartImage), D(NSBestDepth), D(NSPlanarFromDepth),
    D(NSColorSpaceFromDepth), D(NSBitsPerSampleFromDepth), D(NSBitsPerPixelFromDepth), D(NSNumberOfColorComponents), D(NSAvailableWindowDepths),
    D(NSConvertGlyphsToPackedGlyphs), D(NSCountWindows), D(NSCountWindowsForContext), D(NSWindowList), D(NSWindowListForContext), D(NSGetWindowServerMemory),
    D(NSCreateFileContentsPboardType), D(NSCreateFilenamePboardType), D(NSGetFileType), D(NSGetFileTypes), D(NSAccessibilityRaiseBadArgumentException),
    D(NSInterfaceStyleForKey), D(NSIsControllerMarker), D(NSOpenGLGetOption), D(NSOpenGLSetOption), D(NSOpenGLGetVersion), D(NSPerformService), D(NSRegisterServicesProvider),
    D(NSUnregisterServicesProvider), D(NSShowsServicesMenuItem), D(NSSetShowsServicesMenuItem), D(NSUpdateDynamicServices), D(NSShowAnimationEffect),
};

void cocoa_functions_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
