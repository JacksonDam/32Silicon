/* Cocoa calls whose memory a program lays out itself: boxed values, invocations, archives, and arrays Cocoa hands out */
#include "objc_internal.h"

#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

/* type strings programs may keep: one for each text, never freed */
static uint32_t lasting_type(const char *text)
{
    static struct { char *text; uint32_t guest; } *kept;
    static unsigned count, capacity;
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&lock);
    uint32_t guest = 0;
    for (unsigned k = 0; k < count && !guest; ++k)
        if (!strcmp(kept[k].text, text)) guest = kept[k].guest;
    if (!guest) {
        if (count == capacity) kept = realloc(kept, (capacity = capacity ? 2 * capacity : 32) * sizeof(*kept));
        kept[count].text = strdup(text);
        guest = kept[count++].guest = gstrdup(text);
    }
    pthread_mutex_unlock(&lock);
    return guest;
}

/* structures of CGFloat and NSInteger are half as wide in 32 bits, all others are laid out by the C headers */
static int is_wide_struct(const char *type)
{
    static const char *const names[] = {"{CG", "{NS", "{_NS", "{CATransform3D"};
    for (int k = 0; k < 4; ++k)
        if (!strncmp(type, names[k], strlen(names[k]))) return 1;
    return !strncmp(type, "{?=d", 4) && type[3 + strspn(type + 3, "d")] == '}';
}

/* 32-bit spelling of a type this Mac made: narrow, with the old structure names */
static void type_to_guest(const char *host, char *out, size_t size)
{
    if (*host == '{' && !is_wide_struct(host)) {
        strlcpy(out, host, size);
        return;
    }
    char narrow[1024];
    otype_synthesize_guest(host, 1, 1, narrow, sizeof(narrow));
    otype_old_struct_names(narrow, out, size);
}

/* the type this Mac needs for a value a program described */
static void type_to_host(const char *guest, char *out, size_t size)
{
    otype_host_from_guest(guest, out, size);
}

static const char value_type_key;

static const char *value_type(NSValue *value, char *room, size_t size)
{
    NSValue *own = objc_getAssociatedObject(value, &value_type_key);
    if (own) return [own pointerValue];
    if ([value isKindOfClass:[NSNumber class]] && (CFTypeRef)value != kCFBooleanTrue && (CFTypeRef)value != kCFBooleanFalse &&
        strchr("csq", *[value objCType]) && [(NSNumber *)value longLongValue] >= -1 && [(NSNumber *)value longLongValue] <= 12)
        return "i";
    type_to_guest([value objCType], room, size);
    return room;
}

@interface NSValue (S32Layouts)
- (uint32_t)s32_guestObjCType;
- (void)s32_guestGetValue:(uint32_t)out;
@end

@implementation NSValue (S32Layouts)
- (uint32_t)s32_guestObjCType
{
    char room[1024];
    return lasting_type(value_type(self, room, sizeof(room)));
}

- (void)s32_guestGetValue:(uint32_t)out
{
    char room[1024];
    const char *guest = value_type(self, room, sizeof(room)), *host = [self objCType];
    void *copy = calloc(1, otype_size(host, 0, NULL) + 16);
    [self getValue:copy];
    otype_h2g(host, copy, guest, g2h(out));
    free(copy);
}

- (id)s32_guestInitWithBytes:(uint32_t)bytes objCType:(uint32_t)type
{
    const char *guest = g2h(type);
    char host[1024], back[1024];
    type_to_host(guest, host, sizeof(host));
    void *copy = calloc(1, otype_size(host, 0, NULL) + 16);
    otype_g2h(guest, g2h(bytes), host, copy);
    NSValue *value = [self initWithBytes:copy objCType:host];
    free(copy);
    type_to_guest(host, back, sizeof(back));
    if (value && strcmp(back, guest))
        objc_setAssociatedObject(value, &value_type_key, [NSValue valueWithPointer:g2h(lasting_type(guest))], OBJC_ASSOCIATION_RETAIN);
    return value;
}

+ (id)s32_guestValueWithBytes:(uint32_t)bytes objCType:(uint32_t)type
{
    return [[[NSValue alloc] s32_guestInitWithBytes:bytes objCType:type] autorelease];
}
@end

@implementation NSString (S32Layouts)
- (int)s32_guestIntegerValue { return [self intValue]; }

+ (uint32_t)s32_guestAvailableStringEncodings
{
    static uint32_t list;
    if (list) return list;
    const NSStringEncoding *encodings = [self availableStringEncodings];
    uint32_t count = 0;
    while (encodings[count]) ++count;
    uint32_t made = gcalloc(count + 1, 4);
    for (uint32_t k = 0; k < count; ++k) gw32(made + 4 * k, (uint32_t)encodings[k]);
    return list = made;
}
@end

/* a signature with its 32-bit types beside it */
struct pair {
    NSMethodSignature *signature;
    char *host;
    char *guest;
};

static struct pair *pairs;
static unsigned pair_count, pair_capacity;
static pthread_mutex_t pair_lock = PTHREAD_MUTEX_INITIALIZER;

static char *without_offsets(const char *types)
{
    const char *parts[64];
    int n = otype_method_args(types, parts, 64);
    size_t size = strlen(types) + 1;
    char *out = calloc(1, size);
    for (int k = 0; k < n; ++k) {
        size_t used = strlen(out);
        otype_copy(parts[k], out + used, size - used);
    }
    return out;
}

/* the frame size in a type string is only a remark, so it can tell apart signatures that differ in 32 bits only */
static NSMethodSignature *signature_for(const char *host_types, const char *guest_types)
{
    char *host = without_offsets(host_types), *guest = without_offsets(guest_types);
    NSMethodSignature *signature = nil;
    pthread_mutex_lock(&pair_lock);
    for (unsigned k = 0; k < pair_count && !signature; ++k)
        if (!strcmp(pairs[k].guest, guest) && !strcmp(pairs[k].host, host)) signature = pairs[k].signature;
    if (signature) {
        free(host);
        free(guest);
    } else {
        const char *rest = otype_next(host);
        char *numbered = malloc(strlen(host) + 16);
        sprintf(numbered, "%.*s%u%s", (int)(rest - host), host, 100000 + pair_count, rest);
        @try {
            signature = [NSMethodSignature signatureWithObjCTypes:numbered];
        } @finally {
            if (!signature) pthread_mutex_unlock(&pair_lock);
        }
        free(numbered);
        if (!signature) return nil;
        if (pair_count == pair_capacity) pairs = realloc(pairs, (pair_capacity = pair_capacity ? 2 * pair_capacity : 64) * sizeof(*pairs));
        pairs[pair_count++] = (struct pair){[signature retain], host, guest};
    }
    pthread_mutex_unlock(&pair_lock);
    return signature;
}

/* index -1 is the result */
static void signature_type(NSMethodSignature *signature, int index, char *out, size_t size)
{
    const char *types = NULL, *parts[64];
    pthread_mutex_lock(&pair_lock);
    for (unsigned k = 0; k < pair_count && !types; ++k)
        if (pairs[k].signature == signature) types = pairs[k].guest;
    pthread_mutex_unlock(&pair_lock);
    if (types && index + 1 < otype_method_args(types, parts, 64)) {
        otype_copy(parts[index + 1], out, size);
        return;
    }
    char narrow[1024];
    otype_synthesize_guest(index < 0 ? [signature methodReturnType] : [signature getArgumentTypeAtIndex:(NSUInteger)index], 0, 0, narrow, sizeof(narrow));
    otype_old_struct_names(narrow, out, size);
}

static NSMethodSignature *method_signature(id self, Class cls, SEL sel, SEL ask)
{
    if (s32_outlet_setter(self, cls, sel)) return nil;
    char *guest = objc_method_types_for_signature(self, cls, sel);
    Method method = class_getInstanceMethod(cls, sel);
    NSMethodSignature *signature = nil;
    if (guest && method) {
        char *host = objc_callable_types(method_getTypeEncoding(method));
        signature = signature_for(host, guest);
        free(host);
    }
    free(guest);
    if (signature) return signature;
    IMP imp = objc_native_imp(self, ask);
    return imp ? ((id (*)(id, SEL, SEL))imp)(self, ask, sel) : nil;
}

@interface NSObject (S32Layouts)
@end
@implementation NSObject (S32Layouts)
- (NSMethodSignature *)s32_guestMethodSignatureForSelector:(SEL)sel
{
    return sel ? method_signature(self, object_getClass(self), sel, @selector(methodSignatureForSelector:)) : nil;
}

+ (NSMethodSignature *)s32_guestInstanceMethodSignatureForSelector:(SEL)sel
{
    return sel ? method_signature(self, self, sel, @selector(instanceMethodSignatureForSelector:)) : nil;
}
@end

@implementation NSMethodSignature (S32Layouts)
+ (id)s32_guestSignatureWithObjCTypes:(uint32_t)types
{
    const char *guest = g2h(types), *parts[64];
    int n = otype_method_args(guest, parts, 64);
    size_t size = 4 * strlen(guest) + 1;
    char *host = calloc(1, size);
    for (int k = 0; k < n; ++k) {
        char part[1024], wide[1024];
        otype_copy(parts[k], part, sizeof(part));
        type_to_host(part, wide, sizeof(wide));
        strlcat(host, wide, size);
    }
    char *callable = objc_callable_types(host);
    NSMethodSignature *signature = signature_for(callable, guest);
    free(callable);
    free(host);
    return signature;
}

- (uint32_t)s32_guestArgumentType:(uint32_t)index
{
    char type[1024];
    [self getArgumentTypeAtIndex:index];
    signature_type(self, (int)index, type, sizeof(type));
    return lasting_type(type);
}

- (uint32_t)s32_guestReturnType
{
    char type[1024];
    signature_type(self, -1, type, sizeof(type));
    return lasting_type(type);
}

- (uint32_t)s32_guestReturnLength
{
    char type[1024];
    signature_type(self, -1, type, sizeof(type));
    return otype_size(type, 1, NULL);
}

- (uint32_t)s32_guestFrameLength
{
    char type[1024];
    signature_type(self, -1, type, sizeof(type));
    uint32_t size = otype_size(type, 1, NULL);
    uint32_t length = otype_is_struct(type) && size != 1 && size != 2 && size != 4 && size != 8 ? 4 : 0;
    for (int k = 0; k < (int)[self numberOfArguments]; ++k) {
        signature_type(self, k, type, sizeof(type));
        length += (otype_size(type, 1, NULL) + 3) & ~3u;
    }
    return length;
}
@end

@implementation NSInvocation (S32Layouts)
- (void)s32_guestSetArgument:(uint32_t)from atIndex:(int)index
{
    NSMethodSignature *signature = [self methodSignature];
    const char *host = index < 0 ? [signature methodReturnType] : [signature getArgumentTypeAtIndex:(NSUInteger)index];
    char guest[1024];
    signature_type(signature, index, guest, sizeof(guest));
    void *copy = calloc(1, otype_size(host, 0, NULL) + 16);
    otype_g2h(guest, g2h(from), host, copy);
    if (index < 0) [self setReturnValue:copy];
    else [self setArgument:copy atIndex:index];
    free(copy);
}

- (void)s32_guestGetArgument:(uint32_t)to atIndex:(int)index
{
    NSMethodSignature *signature = [self methodSignature];
    const char *host = index < 0 ? [signature methodReturnType] : [signature getArgumentTypeAtIndex:(NSUInteger)index];
    char guest[1024];
    signature_type(signature, index, guest, sizeof(guest));
    void *copy = calloc(1, otype_size(host, 0, NULL) + 16);
    if (index < 0) [self getReturnValue:copy];
    else [self getArgument:copy atIndex:index];
    otype_h2g(host, copy, guest, g2h(to));
    free(copy);
}

- (void)s32_guestSetReturnValue:(uint32_t)from { [self s32_guestSetArgument:from atIndex:-1]; }
- (void)s32_guestGetReturnValue:(uint32_t)to { [self s32_guestGetArgument:to atIndex:-1]; }
@end

/* a program that overrides one of these methods gets here from its call to super */
#define NATIVE(result, sel, ...) ((result (*)(id, SEL, __VA_ARGS__))objc_native_imp(self, @selector(sel)))

/* archives keep the 32-bit type strings, as a 32-bit program's do; only the layout in memory changes */
static void *archive_values(const char *type, uint32_t from, uint32_t count)
{
    uint32_t hstride = otype_size(type, 0, NULL), gstride = otype_size(type, 1, NULL);
    uint8_t *copy = calloc(count + 1, hstride + 8);
    for (uint32_t k = 0; k < count; ++k) otype_g2h(type, g2h(from + k * gstride), type, copy + k * hstride);
    return copy;
}

static void unarchive_values(const char *type, void *values, uint32_t to, uint32_t count)
{
    uint32_t hstride = otype_size(type, 0, NULL), gstride = otype_size(type, 1, NULL);
    for (uint32_t k = 0; k < count; ++k) {
        void *value = (uint8_t *)values + k * hstride;
        if (*otype_skip_qualifiers(type) == '*') {
            char *text = *(char **)value;
            gw32(to + 4 * k, text ? gstrdup(text) : 0);
            free(text);
        } else {
            otype_h2g(type, value, type, g2h(to + k * gstride));
        }
    }
}

@implementation NSCoder (S32Layouts)
- (void)s32_guestEncode:(uint32_t)type at:(uint32_t)from
{
    void *copy = archive_values(g2h(type), from, 1);
    NATIVE(void, encodeValueOfObjCType:at:, const char *, const void *)(self, @selector(encodeValueOfObjCType:at:), g2h(type), copy);
    free(copy);
}

- (void)s32_guestDecode:(uint32_t)type at:(uint32_t)to
{
    void *copy = calloc(1, otype_size(g2h(type), 0, NULL) + 16);
    NATIVE(void, decodeValueOfObjCType:at:, const char *, void *)(self, @selector(decodeValueOfObjCType:at:), g2h(type), copy);
    unarchive_values(g2h(type), copy, to, 1);
    free(copy);
}

- (void)s32_guestEncodeArray:(uint32_t)type items:(uint32_t)count at:(uint32_t)from
{
    void *copy = archive_values(g2h(type), from, count);
    NATIVE(void, encodeArrayOfObjCType:count:at:, const char *, NSUInteger, const void *)(self, @selector(encodeArrayOfObjCType:count:at:), g2h(type), count, copy);
    free(copy);
}

- (void)s32_guestDecodeArray:(uint32_t)type items:(uint32_t)count at:(uint32_t)to
{
    void *copy = calloc(count + 1, otype_size(g2h(type), 0, NULL) + 8);
    NATIVE(void, decodeArrayOfObjCType:count:at:, const char *, NSUInteger, void *)(self, @selector(decodeArrayOfObjCType:count:at:), g2h(type), count, copy);
    unarchive_values(g2h(type), copy, to, count);
    free(copy);
}

- (uint32_t)s32_guestDecodeBytes:(uint32_t)size
{
    NSUInteger length = 0;
    const void *bytes = [self decodeBytesWithReturnedLength:&length];
    if (size) gw32(size, (uint32_t)length);
    return bytes ? objc_guest_bytes(bytes, length) : 0;
}

- (uint32_t)s32_guestDecodeBytesForKey:(NSString *)key size:(uint32_t)size
{
    NSUInteger length = 0;
    const void *bytes = [self decodeBytesForKey:key returnedLength:&length];
    if (size) gw32(size, (uint32_t)length);
    return bytes ? objc_guest_bytes(bytes, length) : 0;
}
@end

/* encodeValuesOfObjCTypes: and its opposite take one address for each type */
void objc_code_values(id coder, uint32_t args, int decode)
{
    enum { MOST = 32 };
    const char *types = g2h(gr32(args));
    void *copies[MOST] = {NULL};
    char each[MOST][256];
    int n = 0;
    for (const char *t = types; *t && n < MOST; t = otype_next(t), ++n) {
        otype_copy(t, each[n], sizeof(each[n]));
        uint32_t address = gr32(args + 4 + 4 * (uint32_t)n);
        copies[n] = decode ? calloc(1, otype_size(each[n], 0, NULL) + 16) : archive_values(each[n], address, 1);
    }
    SEL sel = decode ? @selector(decodeValuesOfObjCTypes:) : @selector(encodeValuesOfObjCTypes:);
#define V(k) copies[k]
    ((void (*)(id, SEL, const char *, ...))objc_native_imp(coder, sel))(coder, sel, types, V(0), V(1), V(2), V(3), V(4), V(5), V(6), V(7), V(8), V(9), V(10), V(11), V(12),
                                                         V(13), V(14), V(15), V(16), V(17), V(18), V(19), V(20), V(21), V(22), V(23), V(24), V(25), V(26),
                                                         V(27), V(28), V(29), V(30), V(31));
#undef V
    for (int k = 0; k < n; ++k) {
        if (decode) unarchive_values(each[k], copies[k], gr32(args + 4 + 4 * (uint32_t)k), 1);
        free(copies[k]);
    }
}

BRIDGE(b_NSGetSizeAndAlignment)
{
    const char *type = AS(c, 0);
    uint32_t alignment = 0, size = otype_size(type, 1, &alignment);
    if (A(c, 1)) gw32(A(c, 1), size);
    if (A(c, 2)) gw32(A(c, 2), alignment);
    R32(c, A(c, 0) + (uint32_t)(otype_next(type) - type));
}

/* arrays Cocoa hands out */
static uint32_t guest_rects(const NSRect *rects, NSUInteger count)
{
    float *copy = malloc((count + 1) * 16);
    for (NSUInteger k = 0; k < count; ++k) {
        copy[4 * k] = (float)rects[k].origin.x;
        copy[4 * k + 1] = (float)rects[k].origin.y;
        copy[4 * k + 2] = (float)rects[k].size.width;
        copy[4 * k + 3] = (float)rects[k].size.height;
    }
    uint32_t guest = objc_guest_bytes(copy, count * 16);
    free(copy);
    return guest;
}

static uint32_t guest_floats(const CGFloat *values, size_t count)
{
    float copy[64];
    for (size_t k = 0; k < count && k < 64; ++k) copy[k] = (float)values[k];
    return objc_guest_bytes(copy, (count < 64 ? count : 64) * 4);
}

static uint32_t guest_words(const void *values, size_t width, size_t count, int ended)
{
    uint32_t *copy = calloc(count + 1, 4);
    for (size_t k = 0; k < count; ++k)
        copy[k] = width == 8 ? (uint32_t)((const uint64_t *)values)[k] : ((const uint32_t *)values)[k];
    uint32_t guest = objc_guest_bytes(copy, (count + (ended != 0)) * 4);
    free(copy);
    return guest;
}

@implementation NSView (S32Layouts)
- (void)s32_guestRectsBeingDrawn:(uint32_t)rects_out number:(uint32_t)count_out
{
    const NSRect *rects = NULL;
    NSInteger count = 0;
    [self getRectsBeingDrawn:&rects count:&count];
    if (rects_out) gw32(rects_out, guest_rects(rects, (NSUInteger)count));
    if (count_out) gw32(count_out, (uint32_t)count);
}

- (void)s32_guestRectsExposed:(uint32_t)rects_out number:(uint32_t)count_out
{
    NSRect rects[4];
    NSInteger count = 0;
    [self getRectsExposedDuringLiveResize:rects count:&count];
    for (NSInteger k = 0; k < count && k < 4; ++k) {
        const float values[] = {(float)rects[k].origin.x, (float)rects[k].origin.y, (float)rects[k].size.width, (float)rects[k].size.height};
        memcpy(g2h(rects_out + 16 * (uint32_t)k), values, 16);
    }
    if (count_out) gw32(count_out, (uint32_t)count);
}
@end

@implementation NSLayoutManager (S32Layouts)
- (uint32_t)s32_guestRectsForCharacters:(NSRange)range selected:(NSRange)selected in:(NSTextContainer *)container number:(uint32_t)count_out
{
    NSUInteger count = 0;
    NSRectArray rects = [self rectArrayForCharacterRange:range withinSelectedCharacterRange:selected inTextContainer:container rectCount:&count];
    if (count_out) gw32(count_out, (uint32_t)count);
    return rects ? guest_rects(rects, count) : 0;
}

- (uint32_t)s32_guestRectsForGlyphs:(NSRange)range selected:(NSRange)selected in:(NSTextContainer *)container number:(uint32_t)count_out
{
    NSUInteger count = 0;
    NSRectArray rects = [self rectArrayForGlyphRange:range withinSelectedGlyphRange:selected inTextContainer:container rectCount:&count];
    if (count_out) gw32(count_out, (uint32_t)count);
    return rects ? guest_rects(rects, count) : 0;
}
@end

@implementation NSBitmapImageRep (S32Layouts)
- (void)s32_guestDataPlanes:(uint32_t)out
{
    unsigned char *planes[5] = {NULL};
    [self getBitmapDataPlanes:planes];
    NSInteger count = [self isPlanar] ? [self numberOfPlanes] : 1;
    size_t each = (size_t)[self bytesPerPlane];
    uint32_t first = objc_bitmap_planes(self);
    for (int k = 0; k < 5; ++k) {
        uint32_t guest = 0;
        if (planes[k] && k < count) guest = h_in_guest(planes[k]) ? h2g(planes[k]) : first && planes[k] == planes[0] + each * (size_t)k ? first + (uint32_t)(each * (size_t)k) : objc_guest_mutable_bytes(planes[k], each, self);
        gw32(out + 4 * (uint32_t)k, guest);
    }
}

- (id)s32_guestInitWithPlanes:(uint32_t)planes wide:(int)wide high:(int)high bits:(int)bits samples:(int)samples alpha:(BOOL)alpha
                       planar:(BOOL)planar space:(NSString *)space format:(uint32_t)format row:(int)row pixel:(int)pixel
{
    unsigned char *host[5] = {NULL};
    int count = planar ? (samples < 5 ? samples : 5) : 1;
    for (int k = 0; planes && k < count; ++k) host[k] = gp(gr32(planes + 4 * (uint32_t)k));
    id memory = nil;
    if (!planes && wide > 0 && high > 0 && bits > 0 && samples > 0 && samples <= 5) {
        size_t line = ((size_t)wide * (size_t)(pixel ? pixel : planar ? bits : bits * samples) + 7) / 8;
        if (!row) row = (int)((line + 63) & ~(size_t)63);
        size_t each = (size_t)(row > 0 ? row : 0) * (size_t)high;
        uint32_t guest = each && (size_t)row >= line && each * (size_t)count < 0x40000000 ? objc_new_planes(each * (size_t)count, &memory) : 0;
        for (int k = 0; guest && k < count; ++k) host[k] = (unsigned char *)g2h(guest) + each * (size_t)k;
    }
    SEL sel = @selector(initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:colorSpaceName:bitmapFormat:bytesPerRow:bitsPerPixel:);
    id made = ((id (*)(id, SEL, unsigned char **, NSInteger, NSInteger, NSInteger, NSInteger, BOOL, BOOL, NSString *, NSUInteger, NSInteger, NSInteger))objc_native_imp(self, sel))(
        self, sel, planes || memory ? host : NULL, wide, high, bits, samples, alpha, planar, space, format, row, pixel);
    if (memory) objc_keep_planes(made, memory);
    return made;
}

- (id)s32_guestInitWithPlanes:(uint32_t)planes wide:(int)wide high:(int)high bits:(int)bits samples:(int)samples alpha:(BOOL)alpha
                       planar:(BOOL)planar space:(NSString *)space row:(int)row pixel:(int)pixel
{
    return [self s32_guestInitWithPlanes:planes wide:wide high:high bits:bits samples:samples alpha:alpha planar:planar space:space format:0 row:row pixel:pixel];
}

+ (void)s32_guestTIFFCompressionTypes:(uint32_t)list_out number:(uint32_t)count_out
{
    const NSTIFFCompression *list = NULL;
    NSInteger count = 0;
    [self getTIFFCompressionTypes:&list count:&count];
    gw32(list_out, guest_words(list, sizeof(*list), (size_t)count, 0));
    if (count_out) gw32(count_out, (uint32_t)count);
}
@end

@implementation NSScreen (S32Layouts)
- (uint32_t)s32_guestWindowDepths
{
    const NSWindowDepth *depths = [self supportedWindowDepths];
    size_t count = 0;
    while (depths && depths[count]) ++count;
    return depths ? guest_words(depths, sizeof(*depths), count, 1) : 0;
}
@end

@implementation NSFont (S32Layouts)
- (uint32_t)s32_guestMatrix
{
    const CGFloat *matrix = [self matrix];
    return matrix ? guest_floats(matrix, 6) : 0;
}
@end

@implementation CIColor (S32Layouts)
- (uint32_t)s32_guestComponents { return guest_floats([self components], [self numberOfComponents]); }
@end

static const struct bridge_def defs[] = {BFN("_NSGetSizeAndAlignment", b_NSGetSizeAndAlignment)};

void objc_layouts_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
