#include <ApplicationServices/ApplicationServices.h>
#include <CoreText/CoreText.h>
#include <CoreVideo/CoreVideo.h>

#include "cf.h"
#include "cfm.h"
#include "fonts.h"
#include "../log.h"

#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static CFTypeRef obj(struct gcall *c, unsigned i)
{
    return s32_cf_from_guest(A(c, i));
}

static void pf(uint32_t address, double v)
{
    float f = (float)v;
    memcpy(g2h(address), &f, 4);
}

static float gf(uint32_t address)
{
    float f;
    memcpy(&f, g2h(address), 4);
    return f;
}

BRIDGE(b_CTFontCreateWithPlatformFont)
{
    uint32_t font = A(c, 0);
    if (!s32_font_valid(font)) {
        R32(c, 0);
        return;
    }
    double size = AF(c, 1);
    CTFontRef base = s32_font_create(font, size, 0);
    if (!base) {
        R32(c, 0);
        return;
    }
    CGAffineTransform m, *matrix = NULL;
    if (A(c, 2)) {
        uint32_t t = A(c, 2);
        m = CGAffineTransformMake(gf(t), gf(t + 4), gf(t + 8), gf(t + 12), gf(t + 16), gf(t + 20));
        matrix = &m;
    }
    CTFontDescriptorRef attributes = (CTFontDescriptorRef)obj(c, 3);
    CTFontRef out = CTFontCreateCopyWithAttributes(base, size, matrix, attributes);
    CFRelease(base);
    RGIVE(c, out);
}

BRIDGE(b_CTFontCreateCopyWithSymbolicTraits)
{
    CGAffineTransform m, *matrix = NULL;
    if (A(c, 2)) {
        float v[6];
        memcpy(v, g2h(A(c, 2)), sizeof(v));
        m = CGAffineTransformMake(v[0], v[1], v[2], v[3], v[4], v[5]);
        matrix = &m;
    }
    CTFontRef font = (CTFontRef)obj(c, 0);
    CTFontRef made = font ? CTFontCreateCopyWithSymbolicTraits(font, AF(c, 1), matrix, A(c, 3), A(c, 4)) : NULL;
    if (made && ((CTFontGetSymbolicTraits(made) ^ A(c, 3)) & A(c, 4) & ~(uint32_t)kCTFontClassMaskTrait)) {
        CFRelease(made);
        made = NULL;
    }
    R32(c, made ? cf_give(made) : 0);
}

BRIDGE(b_CTFontGetPlatformFont)
{
    CTFontRef font = (CTFontRef)obj(c, 0);
    if (A(c, 1)) gw32(A(c, 1), font ? cf_give(CTFontCopyFontDescriptor(font)) : 0);
    R32(c, font ? s32_font_from_ctfont(font) : 0);
}

BRIDGE(b_CTFontManagerCompareFontFamilyNames)
{
    CFStringRef a = obj(c, 0), b = obj(c, 1);
    if (!a || !b) {
        R32(c, (uint32_t)(a ? kCFCompareGreaterThan : b ? kCFCompareLessThan : kCFCompareEqualTo));
        return;
    }
    R32(c, (uint32_t)CTFontManagerCompareFontFamilyNames(a, b, NULL));
}

BRIDGE(b_CTFontManagerCreateFontRequestRunLoopSource)
{
    uint32_t block = A(c, 1);
    if (!block) {
        R32(c, 0);
        return;
    }
    block = s32_block_copy(block);
    CFRunLoopSourceRef source = CTFontManagerCreateFontRequestRunLoopSource((int32_t)A(c, 0), ^CFArrayRef(CFDictionaryRef request, pid_t pid) {
        const uint32_t args[] = {block, s32_cf_to_guest(request), (uint32_t)pid};
        return (CFArrayRef)s32_cf_from_guest((uint32_t)cpu_call(gr32(block + 12), args, 3));
    });
    if (!source) s32_block_release(block);
    RGIVE(c, source);
}

static CFIndex span(CFRange r, CFIndex total)
{
    if (r.location < 0 || r.location > total) return 0;
    CFIndex n = r.length ? r.length : total - r.location;
    if (n > total - r.location) n = total - r.location;
    return n > 0 ? n : 0;
}

static void points_out(uint32_t out, const CGPoint *p, CFIndex n)
{
    for (CFIndex k = 0; k < n; ++k) {
        pf(out + 8 * (uint32_t)k, p[k].x);
        pf(out + 8 * (uint32_t)k + 4, p[k].y);
    }
}

BRIDGE(b_CTFrameGetLineOrigins)
{
    CTFrameRef frame = (CTFrameRef)obj(c, 0);
    if (!frame || !A(c, 3)) return;
    CFRange r = ARANGE(c, 1);
    CFArrayRef lines = CTFrameGetLines(frame);
    CFIndex n = span(r, lines ? CFArrayGetCount(lines) : 0);
    if (n <= 0) return;
    CGPoint *p = calloc((size_t)n, sizeof(*p));
    CTFrameGetLineOrigins(frame, CFRangeMake(r.location, n), p);
    points_out(A(c, 3), p, n);
    free(p);
}

BRIDGE(b_CTRunGetAdvances)
{
    CTRunRef run = (CTRunRef)obj(c, 0);
    if (!run || !A(c, 3)) return;
    CFRange r = ARANGE(c, 1);
    CFIndex n = span(r, CTRunGetGlyphCount(run));
    if (n <= 0) return;
    CGSize *s = calloc((size_t)n, sizeof(*s));
    CTRunGetAdvances(run, CFRangeMake(r.location, n), s);
    for (CFIndex k = 0; k < n; ++k) {
        pf(A(c, 3) + 8 * (uint32_t)k, s[k].width);
        pf(A(c, 3) + 8 * (uint32_t)k + 4, s[k].height);
    }
    free(s);
}

BRIDGE(b_CTRunGetBaseAdvancesAndOrigins)
{
    CTRunRef run = (CTRunRef)obj(c, 0);
    if (!run) return;
    CFRange r = ARANGE(c, 1);
    CFIndex n = span(r, CTRunGetGlyphCount(run));
    if (n <= 0) return;
    CGSize *advances = calloc((size_t)n, sizeof(*advances));
    CGPoint *origins = calloc((size_t)n, sizeof(*origins));
    CTRunGetBaseAdvancesAndOrigins(run, CFRangeMake(r.location, n), advances, origins);
    if (A(c, 3)) points_out(A(c, 3), (CGPoint *)advances, n);
    if (A(c, 4)) points_out(A(c, 4), origins, n);
    free(advances);
    free(origins);
}

BRIDGE(b_CTRubyAnnotationCreate)
{
    CFStringRef text[kCTRubyPositionCount];
    if (!A(c, 3)) return;
    for (int k = 0; k < kCTRubyPositionCount; ++k) text[k] = s32_cf_from_guest(gr32(A(c, 3) + 4 * (uint32_t)k));
    RGIVE(c, CTRubyAnnotationCreate((CTRubyAlignment)A(c, 0), (CTRubyOverhang)A(c, 1), AF(c, 2), text));
}

BRIDGE(b_CTRunGetPositions)
{
    CTRunRef run = (CTRunRef)obj(c, 0);
    if (!run || !A(c, 3)) return;
    CFRange r = ARANGE(c, 1);
    CFIndex n = span(r, CTRunGetGlyphCount(run));
    if (n <= 0) return;
    CGPoint *p = calloc((size_t)n, sizeof(*p));
    CTRunGetPositions(run, CFRangeMake(r.location, n), p);
    points_out(A(c, 3), p, n);
    free(p);
}

BRIDGE(b_CTRunGetStringIndices)
{
    CTRunRef run = (CTRunRef)obj(c, 0);
    if (!run || !A(c, 3)) return;
    CFRange r = ARANGE(c, 1);
    CFIndex n = span(r, CTRunGetGlyphCount(run));
    if (n <= 0) return;
    CFIndex *v = calloc((size_t)n, sizeof(*v));
    CTRunGetStringIndices(run, CFRangeMake(r.location, n), v);
    for (CFIndex k = 0; k < n; ++k) gw32(A(c, 3) + 4 * (uint32_t)k, cf_clamp_index(v[k]));
    free(v);
}

BRIDGE(b_CTRunPointerNull) { R32(c, 0); }

enum { V_BYTE, V_FLOAT, V_OBJECT, V_FLAGS, V_RAW };

static int setting_kind(uint32_t spec)
{
    switch (spec) {
    case kCTParagraphStyleSpecifierAlignment:
    case kCTParagraphStyleSpecifierLineBreakMode:
    case kCTParagraphStyleSpecifierBaseWritingDirection:
        return V_BYTE;
    case kCTParagraphStyleSpecifierTabStops:
        return V_OBJECT;
    case 17:
        return V_FLAGS;
    case kCTParagraphStyleSpecifierFirstLineHeadIndent:
    case kCTParagraphStyleSpecifierHeadIndent:
    case kCTParagraphStyleSpecifierTailIndent:
    case kCTParagraphStyleSpecifierDefaultTabInterval:
    case kCTParagraphStyleSpecifierLineHeightMultiple:
    case kCTParagraphStyleSpecifierMaximumLineHeight:
    case kCTParagraphStyleSpecifierMinimumLineHeight:
    case 10:
    case kCTParagraphStyleSpecifierParagraphSpacing:
    case kCTParagraphStyleSpecifierParagraphSpacingBefore:
    case 14:
    case 15:
    case 16:
        return V_FLOAT;
    }
    return V_RAW;
}

BRIDGE(b_CTParagraphStyleCreate)
{
    int32_t n = (int32_t)A(c, 1);
    uint32_t list = A(c, 0);
    if (n < 0 || (n > 0 && !list)) n = 0;
    CTParagraphStyleSetting *settings = calloc((size_t)(n > 0 ? n : 1), sizeof(*settings));
    union value {
        uint8_t byte;
        CGFloat number;
        const void *object;
        unsigned long flags;
    } *values = calloc((size_t)(n > 0 ? n : 1), sizeof(*values));
    for (int32_t k = 0; k < n; ++k) {
        uint32_t g = list + 12 * (uint32_t)k;
        uint32_t spec = gr32(g), size = gr32(g + 4), value = gr32(g + 8);
        settings[k].spec = (CTParagraphStyleSpecifier)spec;
        switch (setting_kind(spec)) {
        case V_BYTE:
            values[k].byte = value && size >= 1 ? gr8(value) : 0;
            settings[k].valueSize = 1;
            settings[k].value = &values[k].byte;
            break;
        case V_FLOAT:
            values[k].number = value && size >= 4 ? gf(value) : 0;
            settings[k].valueSize = sizeof(CGFloat);
            settings[k].value = &values[k].number;
            break;
        case V_OBJECT:
            values[k].object = value && size >= 4 ? s32_cf_from_guest(gr32(value)) : NULL;
            settings[k].valueSize = sizeof(void *);
            settings[k].value = &values[k].object;
            break;
        case V_FLAGS:
            values[k].flags = value && size >= 4 ? gr32(value) : 0;
            settings[k].valueSize = sizeof(unsigned long);
            settings[k].value = &values[k].flags;
            break;
        default:
            settings[k].valueSize = size;
            settings[k].value = gp(value);
            break;
        }
    }
    RGIVE(c, CTParagraphStyleCreate(n > 0 ? settings : NULL, n));
    free(values);
    free(settings);
}

BRIDGE(b_CTParagraphStyleGetValueForSpecifier)
{
    CTParagraphStyleRef style = (CTParagraphStyleRef)obj(c, 0);
    uint32_t spec = A(c, 1), size = A(c, 2), out = A(c, 3);
    if (!style || !out) {
        RBOOL(c, 0);
        return;
    }
    Boolean ok = 0;
    switch (setting_kind(spec)) {
    case V_BYTE: {
        uint8_t v = 0;
        ok = size >= 1 && CTParagraphStyleGetValueForSpecifier(style, spec, 1, &v);
        if (ok) gw8(out, v);
        break;
    }
    case V_FLOAT: {
        CGFloat v = 0;
        ok = size >= 4 && CTParagraphStyleGetValueForSpecifier(style, spec, sizeof(v), &v);
        if (ok) pf(out, v);
        break;
    }
    case V_OBJECT: {
        const void *v = NULL;
        ok = size >= 4 && CTParagraphStyleGetValueForSpecifier(style, spec, sizeof(v), &v);
        if (ok) gw32(out, s32_cf_to_guest(v));
        break;
    }
    case V_FLAGS: {
        unsigned long v = 0;
        ok = size >= 4 && CTParagraphStyleGetValueForSpecifier(style, spec, sizeof(v), &v);
        if (ok) gw32(out, (uint32_t)v);
        break;
    }
    default:
        ok = CTParagraphStyleGetValueForSpecifier(style, spec, size, gp(out));
        break;
    }
    RBOOL(c, ok);
}

BRIDGE(b_CVPixelBufferGetExtendedPixels)
{
    CVPixelBufferRef buffer = (CVPixelBufferRef)obj(c, 0);
    size_t v[4] = {0, 0, 0, 0};
    if (buffer) CVPixelBufferGetExtendedPixels(buffer, &v[0], &v[1], &v[2], &v[3]);
    for (int k = 0; k < 4; ++k)
        if (A(c, 1 + (unsigned)k)) gw32(A(c, 1 + (unsigned)k), (uint32_t)v[k]);
}

BRIDGE(b_CTFontCopyAvailableTables)
{
    CTFontRef font = (CTFontRef)obj(c, 0);
    CFArrayRef tags = font ? CTFontCopyAvailableTables(font, (CTFontTableOptions)A(c, 1)) : NULL;
    RGIVE(c, cf_array_of_raw_values(tags));
    if (tags) CFRelease(tags);
}

BRIDGE(b_CGFontCopyTableTags)
{
    CGFontRef font = (CGFontRef)obj(c, 0);
    CFArrayRef tags = font ? CGFontCopyTableTags(font) : NULL;
    RGIVE(c, cf_array_of_raw_values(tags));
    if (tags) CFRelease(tags);
}

struct glyph_font {
    CGFontRef graphics;
    CTFontRef text;
};

static struct glyph_font glyph_fonts[8];
static unsigned glyph_font_next;
static pthread_mutex_t glyph_font_lock = PTHREAD_MUTEX_INITIALIZER;

static CTFontRef glyph_font_for(CGFontRef font)
{
    pthread_mutex_lock(&glyph_font_lock);
    for (unsigned k = 0; k < 8; ++k) {
        if (glyph_fonts[k].graphics == font) {
            CTFontRef text = (CTFontRef)CFRetain(glyph_fonts[k].text);
            pthread_mutex_unlock(&glyph_font_lock);
            return text;
        }
    }
    CTFontRef text = CTFontCreateWithGraphicsFont(font, 0, NULL, NULL);
    if (text) {
        struct glyph_font *slot = &glyph_fonts[glyph_font_next++ % 8];
        if (slot->graphics) CGFontRelease(slot->graphics);
        if (slot->text) CFRelease(slot->text);
        slot->graphics = CGFontRetain(font);
        slot->text = (CTFontRef)CFRetain(text);
    }
    pthread_mutex_unlock(&glyph_font_lock);
    return text;
}

BRIDGE(b_CGFontGetGlyphsForUnichars)
{
    CGFontRef font = (CGFontRef)obj(c, 0);
    uint32_t characters = A(c, 1), glyphs = A(c, 2), count = A(c, 3);
    if (!font || !glyphs || !characters || !count || count > 1u << 20) {
        R32(c, 0);
        return;
    }
    CTFontRef text = glyph_font_for(font);
    UniChar *in = malloc(count * sizeof(*in));
    CGGlyph *out = calloc(count, sizeof(*out));
    if (!text || !in || !out) {
        if (text) CFRelease(text);
        free(in);
        free(out);
        R32(c, 0);
        return;
    }
    memcpy(in, g2h(characters), count * sizeof(*in));
    CTFontGetGlyphsForCharacters(text, in, out, count);
    uint32_t found = 0;
    while (found < count && out[found]) ++found;
    memcpy(g2h(glyphs), out, count * sizeof(*out));
    CFRelease(text);
    free(in);
    free(out);
    R32(c, found);
}

BRIDGE(b_CTLineGetPenOffsetForFlush)
{
    CTLineRef line = (CTLineRef)obj(c, 0);
    double offset = line ? CTLineGetPenOffsetForFlush(line, AF(c, 1), AD(c, 2)) : 0;
    RD(c, offset > 0 ? offset : 0);
}

static const double tightest = 0.86;

BRIDGE(b_CTLineCreateJustifiedLine)
{
    CTLineRef line = (CTLineRef)obj(c, 0);
    double width = AD(c, 2);
    int fits = line && width >= tightest * (CTLineGetTypographicBounds(line, NULL, NULL, NULL) - CTLineGetTrailingWhitespaceWidth(line));
    CTLineRef made = fits ? CTLineCreateJustifiedLine(line, AF(c, 1), width) : NULL;
    R32(c, made ? s32_cf_to_guest(made) : 0);
}

static const struct bridge_def defs[] = {
    BFN("_CTLineGetPenOffsetForFlush", b_CTLineGetPenOffsetForFlush),
    BFN("_CTLineCreateJustifiedLine", b_CTLineCreateJustifiedLine),
    BFN("_CTFontCopyAvailableTables", b_CTFontCopyAvailableTables),
    BFN("_CTFontCreateCopyWithSymbolicTraits", b_CTFontCreateCopyWithSymbolicTraits),
    BFN("_CGFontCopyTableTags", b_CGFontCopyTableTags),
    BFN("_CGFontGetGlyphsForUnichars", b_CGFontGetGlyphsForUnichars),
    BFN("_CGFontGetGlyphsForUnicodes", b_CGFontGetGlyphsForUnichars),
    BFN("_CTFontCreateWithPlatformFont", b_CTFontCreateWithPlatformFont),
    BFN("_CTFontGetPlatformFont", b_CTFontGetPlatformFont),
    BFN("_CTFontManagerCompareFontFamilyNames", b_CTFontManagerCompareFontFamilyNames),
    BFN("_CTFontManagerCreateFontRequestRunLoopSource", b_CTFontManagerCreateFontRequestRunLoopSource),
    BFN("_CTFrameGetLineOrigins", b_CTFrameGetLineOrigins),
    BFN("_CTRunGetAdvances", b_CTRunGetAdvances),
    BFN("_CTRunGetBaseAdvancesAndOrigins", b_CTRunGetBaseAdvancesAndOrigins),
    BFN("_CTRubyAnnotationCreate", b_CTRubyAnnotationCreate),
    BFN("_CTRunGetPositions", b_CTRunGetPositions),
    BFN("_CTRunGetStringIndices", b_CTRunGetStringIndices),
    BFN("_CTRunGetAdvancesPtr", b_CTRunPointerNull),
    BFN("_CTRunGetGlyphsPtr", b_CTRunPointerNull),
    BFN("_CTRunGetPositionsPtr", b_CTRunPointerNull),
    BFN("_CTRunGetStringIndicesPtr", b_CTRunPointerNull),
    BFN("_CTParagraphStyleCreate", b_CTParagraphStyleCreate),
    BFN("_CTParagraphStyleGetValueForSpecifier", b_CTParagraphStyleGetValueForSpecifier),
    BFN("_CVPixelBufferGetExtendedPixels", b_CVPixelBufferGetExtendedPixels),
};

void ct_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
