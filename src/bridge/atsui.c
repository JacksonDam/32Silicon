#include <ApplicationServices/ApplicationServices.h>
#include <CoreText/CoreText.h>

#include "carbon_files.h"
#include "font_files.h"
#include "fonts.h"
#include "qt_internal.h"
#include "atsui_internal.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>

struct attribute *atsu_find_attribute(const struct attributes *a, uint32_t tag)
{
    for (int k = 0; k < a->count; ++k) {
        if (a->items[k].tag == tag) return &a->items[k];
    }
    return NULL;
}

void atsu_set_attribute(struct attributes *a, uint32_t tag, const void *value, uint32_t size)
{
    struct attribute *item = atsu_find_attribute(a, tag);
    if (!item) {
        a->items = realloc(a->items, sizeof(*a->items) * (size_t)(a->count + 1));
        item = &a->items[a->count++];
        item->tag = tag;
        item->value = NULL;
    }
    free(item->value);
    item->size = size;
    item->value = malloc(size ? size : 1);
    if (size) memcpy(item->value, value, size);
}

void atsu_clear_attributes(struct attributes *a)
{
    for (int k = 0; k < a->count; ++k) free(a->items[k].value);
    free(a->items);
    a->items = NULL;
    a->count = 0;
}

void atsu_copy_attributes(struct attributes *to, const struct attributes *from)
{
    for (int k = 0; k < from->count; ++k) atsu_set_attribute(to, from->items[k].tag, from->items[k].value, from->items[k].size);
}

int atsu_attribute_u32(const struct attributes *a, uint32_t tag, uint32_t *out)
{
    struct attribute *item = atsu_find_attribute(a, tag);
    if (!item || item->size < 4) return 0;
    memcpy(out, item->value, 4);
    return 1;
}

int atsu_attribute_flag(const struct attributes *a, uint32_t tag)
{
    struct attribute *item = atsu_find_attribute(a, tag);
    return item && item->size && item->value[0];
}

struct style *atsu_style_of(uint32_t handle)
{
    struct style *s = handle ? handle_host(handle) : NULL;
    return s && s->magic == STYLE_MAGIC ? s : NULL;
}

int32_t atsu_layout_error(uint32_t handle) { return handle ? kATSUInvalidTextLayoutErr : paramErr; }

struct layout *atsu_layout_of(uint32_t handle)
{
    struct layout *l = atsu_layout_any(handle);
    return l && l->placed ? l : NULL;
}

struct layout *atsu_layout_any(uint32_t handle)
{
    struct layout *l = handle ? handle_host(handle) : NULL;
    return l && l->magic == LAYOUT_MAGIC ? l : NULL;
}

uint32_t atsu_new_style(void)
{
    struct style *s = calloc(1, sizeof(*s));
    s->magic = STYLE_MAGIC;
    return handle_for_opaque(s);
}

int32_t atsu_check_values(uint32_t count, uint32_t tags, uint32_t sizes, uint32_t values, int controls)
{
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t tag = gr32(tags + 4 * k), size = gr32(sizes + 4 * k), value = gr32(values + 4 * k);
        uint32_t want = 0;
        switch (tag) {
        case kATSUFontTag:
        case kATSUSizeTag:
            want = controls ? 0 : 4;
            break;
        case kATSUColorTag:
            want = controls ? 0 : 6;
            break;
        case kATSURGBAlphaColorTag:
            want = controls ? 0 : 16;
            break;
        case kATSUQDBoldfaceTag:
        case kATSUQDItalicTag:
        case kATSUQDUnderlineTag:
        case kATSUQDCondensedTag:
        case kATSUQDExtendedTag:
            want = controls ? 0 : 1;
            break;
        case kATSULineWidthTag:
        case kATSULineRotationTag:
        case kATSULineJustificationFactorTag:
        case kATSULineFlushFactorTag:
        case kATSUCGContextTag:
            want = 4;
            break;
        }
        if (want && size != want) return kATSUInvalidAttributeSizeErr;
        if (size && !value) return paramErr;
        if (!controls && tag == kATSUFontTag && !s32_font_valid(gr32(value))) return kATSUInvalidFontErr;
    }
    return noErr;
}

int32_t atsu_set_values(struct attributes *a, uint32_t count, uint32_t tags, uint32_t sizes, uint32_t values,
                          int controls)
{
    if (count && (!tags || !sizes || !values)) return paramErr;
    int32_t err = atsu_check_values(count, tags, sizes, values, controls);
    if (err) return err;
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t size = gr32(sizes + 4 * k), value = gr32(values + 4 * k);
        atsu_set_attribute(a, gr32(tags + 4 * k), size ? g2h(value) : NULL, size);
    }
    return noErr;
}

int32_t atsu_get_value(const struct attributes *a, uint32_t tag, uint32_t expected, uint32_t out, uint32_t actual,
                         const void *fallback, uint32_t fallback_size)
{
    struct attribute *item = atsu_find_attribute(a, tag);
    const void *value = item ? item->value : fallback;
    uint32_t size = item ? item->size : fallback ? fallback_size : 0;
    if (actual) gw32(actual, size);
    if (expected < size) return kATSUInvalidAttributeSizeErr;
    if (out && value) memcpy(g2h(out), value, size);
    return item ? noErr : kATSUNotSetErr;
}

BRIDGE(b_ATSUCreateStyle)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 0), atsu_new_style());
    R32(c, noErr);
}

BRIDGE(b_ATSUCreateAndCopyStyle)
{
    struct style *from = atsu_style_of(A(c, 0));
    if (!from || !A(c, 1)) {
        R32(c, (uint32_t)(from ? paramErr : kATSUInvalidStyleErr));
        return;
    }
    uint32_t handle = atsu_new_style();
    struct style *to = atsu_style_of(handle);
    atsu_copy_attributes(&to->attributes, &from->attributes);
    to->features = calloc((size_t)from->feature_count + 1, sizeof(*to->features));
    if (from->feature_count) memcpy(to->features, from->features, (size_t)from->feature_count * sizeof(*to->features));
    to->feature_count = from->feature_count;
    to->variations = calloc((size_t)from->variation_count + 1, sizeof(*to->variations));
    if (from->variation_count)
        memcpy(to->variations, from->variations, (size_t)from->variation_count * sizeof(*to->variations));
    to->variation_count = from->variation_count;
    gw32(A(c, 1), handle);
    R32(c, noErr);
}

BRIDGE(b_ATSUDisposeStyle)
{
    struct style *s = atsu_style_of(A(c, 0));
    if (!s) {
        R32(c, (uint32_t)kATSUInvalidStyleErr);
        return;
    }
    atsu_forget_others(A(c, 0));
    atsu_clear_attributes(&s->attributes);
    atsu_free_style_extras(s);
    s->magic = 0;
    handle_drop(A(c, 0));
    free(s);
    R32(c, noErr);
}

BRIDGE(b_ATSUClearStyle)
{
    struct style *s = atsu_style_of(A(c, 0));
    if (s) {
        atsu_clear_attributes(&s->attributes);
        atsu_free_style_extras(s);
    }
    R32(c, (uint32_t)(s ? noErr : kATSUInvalidStyleErr));
}

BRIDGE(b_ATSUSetAttributes)
{
    struct style *s = atsu_style_of(A(c, 0));
    R32(c, (uint32_t)(s ? atsu_set_values(&s->attributes, A(c, 1), A(c, 2), A(c, 3), A(c, 4), 0) : kATSUInvalidStyleErr));
}

BRIDGE(b_ATSUGetAttribute)
{
    struct style *s = atsu_style_of(A(c, 0));
    if (!s) {
        R32(c, (uint32_t)kATSUInvalidStyleErr);
        return;
    }
    uint32_t tag = A(c, 1), value[6] = {0}, size = 4;
    if (tag > kATSUMaxStyleTag) {
        R32(c, (uint32_t)kATSUInvalidAttributeTagErr);
        return;
    }
    switch (tag) {
    case kATSUFontTag:
        value[0] = s32_font_system();
        break;
    case kATSUSizeTag:
        value[0] = (uint32_t)s32_font_default_size() << 16;
        break;
    case kATSUImposeWidthTag:
        value[0] = 0x7fffffff;
        break;
    case kATSUTrackingTag:
        value[0] = 0x80000000;
        break;
    case kATSUAscentTag:
    case kATSUDescentTag: {
        struct look look;
        atsu_style_look(A(c, 0), &look);
        double ascent, descent;
        atsu_font_metrics(look.font, &ascent, &descent);
        if (look.font) CFRelease(look.font);
        value[0] = atsu_to_fixed(tag == kATSUAscentTag ? ascent : descent);
        break;
    }
    case kATSUColorTag:
        size = 6;
        break;
    case kATSURGBAlphaColorTag:
        value[3] = 0x3f800000;
        size = 16;
        break;
    case kATSUFontMatrixTag:
        value[0] = value[3] = 0x3f800000;
        size = 24;
        break;
    case kATSUStyleDropShadowOffsetOptionTag:
        value[0] = 0x40400000;
        value[1] = 0xc0400000;
        size = 8;
        break;
    case kATSULangRegionTag:
        value[0] = 0xff80;
        size = 2;
        break;
    case kATSUStyleUnderlineCountOptionTag:
    case kATSUStyleStrikeThroughCountOptionTag:
        value[0] = 1;
        size = 2;
        break;
    case kATSUVerticalCharacterTag:
        size = 2;
        break;
    case kATSUPriorityJustOverrideTag:
        size = 0;
        break;
    case kATSUNoLigatureSplitTag:
    case kATSUNoCaretAngleTag:
    case kATSUSuppressCrossKerningTag:
    case kATSUNoOpticalAlignmentTag:
    case kATSUForceHangingTag:
    case kATSUNoSpecialJustificationTag:
    case kATSUStyleStrikeThroughTag:
    case kATSUStyleDropShadowTag:
        size = 1;
        break;
    default:
        size = tag < kATSUQDBoldfaceTag ? 0 : tag <= kATSUQDExtendedTag ? 1 : 4;
        break;
    }
    R32(c, (uint32_t)atsu_get_value(&s->attributes, tag, A(c, 2), A(c, 3), A(c, 4), value, size));
}

uint32_t atsu_new_layout(void)
{
    struct layout *l = calloc(1, sizeof(*l));
    l->magic = LAYOUT_MAGIC;
    return handle_for_opaque(l);
}

void atsu_set_text(struct layout *l, uint32_t text, uint32_t offset, uint32_t length, uint32_t total)
{
    if (offset == TEXT_EDGE) offset = 0;
    if (length == TEXT_EDGE) length = total > offset ? total - offset : 0;
    atsu_forget_laid(l);
    l->text = text;
    l->offset = offset;
    l->length = length;
    l->total = total;
    l->placed = 1;
}

BRIDGE(b_ATSUCreateTextLayout)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    gw32(A(c, 0), atsu_new_layout());
    R32(c, noErr);
}

static int beyond(uint32_t offset, uint32_t length, uint32_t total)
{
    return length != TEXT_EDGE && (uint64_t)(offset == TEXT_EDGE ? 0 : offset) + length > total;
}

BRIDGE(b_ATSUCreateTextLayoutWithTextPtr)
{
    uint32_t out = A(c, 7), runs = A(c, 4), lengths = A(c, 5), styles = A(c, 6);
    if (!out || (runs && (!lengths || !styles))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (beyond(A(c, 1), A(c, 2), A(c, 3))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    for (uint32_t k = 0; k < runs; ++k) {
        if (atsu_style_of(gr32(styles + 4 * k))) continue;
        R32(c, (uint32_t)kATSUInvalidStyleErr);
        return;
    }
    uint32_t handle = atsu_new_layout();
    struct layout *l = atsu_layout_any(handle);
    atsu_set_text(l, A(c, 0), A(c, 1), A(c, 2), A(c, 3));
    l->runs = calloc(runs ? runs : 1, sizeof(*l->runs));
    l->run_count = (int)runs;
    for (uint32_t k = 0; k < runs; ++k) {
        l->runs[k].length = gr32(lengths + 4 * k);
        l->runs[k].style = gr32(styles + 4 * k);
    }
    gw32(out, handle);
    R32(c, noErr);
}

BRIDGE(b_ATSUSetTextPointerLocation)
{
    struct layout *l = atsu_layout_any(A(c, 0));
    if (l && ((!A(c, 1) && A(c, 4)) || beyond(A(c, 2), A(c, 3), A(c, 4)))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (l) {
        atsu_set_text(l, A(c, 1), A(c, 2), A(c, 3), A(c, 4));
        l->text_handle = 0;
    }
    R32(c, (uint32_t)(l ? noErr : atsu_layout_error(A(c, 0))));
}

uint32_t atsu_style_at(const struct layout *l, uint32_t index)
{
    uint32_t start = l->offset;
    for (int k = 0; k < l->run_count; ++k) {
        uint32_t length = l->runs[k].length;
        if (length == TEXT_EDGE || index < start + length || k == l->run_count - 1) return l->runs[k].style;
        start += length;
    }
    return 0;
}

BRIDGE(b_ATSUSetRunStyle)
{
    struct layout *l = atsu_layout_of(A(c, 0));
    if (!l) {
        R32(c, (uint32_t)atsu_layout_error(A(c, 0)));
        return;
    }
    if (!atsu_style_of(A(c, 1))) {
        R32(c, (uint32_t)kATSUInvalidStyleErr);
        return;
    }
    uint32_t start = A(c, 2) == TEXT_EDGE ? l->offset : A(c, 2);
    uint32_t end = A(c, 3) == TEXT_EDGE ? l->offset + l->length : start + A(c, 3);
    uint32_t n = l->length;
    if (start < l->offset || end > l->offset + n || (end <= start && A(c, 3) != TEXT_EDGE)) {
        R32(c, (uint32_t)kATSUInvalidTextRangeErr);
        return;
    }
    uint32_t *per = calloc(n ? n : 1, sizeof(*per));
    for (uint32_t i = 0; i < n; ++i) {
        uint32_t index = l->offset + i;
        per[i] = index >= start && index < end ? A(c, 1) : atsu_style_at(l, index);
    }
    atsu_forget_laid(l);
    free(l->runs);
    l->runs = calloc(n ? n : 1, sizeof(*l->runs));
    l->run_count = 0;
    for (uint32_t i = 0; i < n; ++i) {
        if (l->run_count && l->runs[l->run_count - 1].style == per[i]) ++l->runs[l->run_count - 1].length;
        else l->runs[l->run_count++] = (struct run){1, per[i]};
    }
    if (!n) l->runs[l->run_count++] = (struct run){0, A(c, 1)};
    free(per);
    R32(c, noErr);
}

BRIDGE(b_ATSUDisposeTextLayout)
{
    struct layout *l = atsu_layout_any(A(c, 0));
    if (!l) {
        R32(c, (uint32_t)atsu_layout_error(A(c, 0)));
        return;
    }
    atsu_clear_attributes(&l->controls);
    atsu_free_layout_extras(l);
    free(l->runs);
    l->magic = 0;
    handle_drop(A(c, 0));
    free(l);
    R32(c, noErr);
}

BRIDGE(b_ATSUSetLayoutControls)
{
    struct layout *l = atsu_layout_any(A(c, 0));
    if (l) atsu_forget_laid(l);
    R32(c, (uint32_t)(l ? atsu_set_values(&l->controls, A(c, 1), A(c, 2), A(c, 3), A(c, 4), 1) : atsu_layout_error(A(c, 0))));
}

int32_t atsu_get_control(const struct layout *l, const struct attributes *line, uint32_t offset, uint32_t tag,
                         uint32_t expected, uint32_t out, uint32_t actual)
{
    uint32_t value[2] = {0, 0}, size = 4;
    if (tag >= kATSUMaxLineTag) return kATSUInvalidAttributeTagErr;
    if (tag == kATSULineDirectionTag) size = 1;
    else if (tag == kATSULineLangRegionTag) size = 2, value[0] = 0xff80;
    else if (tag == kATSULayoutOperationOverrideTag) size = 8;
    else if (tag == kATSULineBaselineValuesTag || tag == kATSULineDecimalTabCharacterTag || tag > kATSUCGContextTag) size = 0;
    else if (tag == kATSULineAscentTag || tag == kATSULineDescentTag) {
        static const CGFloat black[4] = {0, 0, 0, 1};
        uint32_t start, end;
        atsu_line_around(l, offset, &start, &end);
        CTLineRef made = atsu_make_line(l, start, end - start, black);
        double ascent, descent;
        atsu_line_metrics(l, start, made, &ascent, &descent);
        if (made) CFRelease(made);
        value[0] = atsu_to_fixed(tag == kATSULineAscentTag ? ascent : descent);
    }
    const struct attributes *from = line && atsu_find_attribute(line, tag) ? line : &l->controls;
    int32_t err = atsu_get_value(from, tag, expected, out, actual, value, size);
    if (line && line->count && from != line && !err) return kATSUNotSetErr;
    return err == kATSUNotSetErr && (tag == kATSULineDirectionTag || tag == kATSUCGContextTag) ? noErr : err;
}

BRIDGE(b_ATSUGetLayoutControl)
{
    struct layout *l = atsu_layout_any(A(c, 0));
    R32(c, (uint32_t)(l ? atsu_get_control(l, NULL, l->offset, A(c, 1), A(c, 2), A(c, 3), A(c, 4))
                        : atsu_layout_error(A(c, 0))));
}

BRIDGE(b_ATSUSetTransientFontMatching)
{
    struct layout *l = atsu_layout_of(A(c, 0));
    if (l) l->transient = (uint8_t)A(c, 1) != 0;
    R32(c, (uint32_t)(l ? noErr : atsu_layout_error(A(c, 0))));
}

BRIDGE(b_ATSUGetTransientFontMatching)
{
    struct layout *l = atsu_layout_of(A(c, 0));
    if (l && A(c, 1)) gw8(A(c, 1), (uint8_t)l->transient);
    R32(c, (uint32_t)(l ? noErr : atsu_layout_error(A(c, 0))));
}

void atsu_style_look(uint32_t handle, struct look *out)
{
    struct style *s = atsu_style_of(handle);
    static const struct attributes none;
    const struct attributes *a = s ? &s->attributes : &none;
    uint32_t font = 0, size = (uint32_t)s32_font_default_size() << 16;
    if (!atsu_attribute_u32(a, kATSUFontTag, &font) || !s32_font_valid(font)) font = s32_font_system();
    atsu_attribute_u32(a, kATSUSizeTag, &size);
    double points = (int32_t)size / 65536.0;
    int want = (atsu_attribute_flag(a, kATSUQDBoldfaceTag) ? FONT_BOLD : 0) | (atsu_attribute_flag(a, kATSUQDItalicTag) ? FONT_ITALIC : 0);
    int intrinsic = 0;
    uint32_t face = s32_font_restyled(font, want, &intrinsic);
    out->synthetic = want & ~intrinsic;
    out->font = atsu_apply_font_settings(s, s32_font_create(face, points > 0 ? points : 12, out->synthetic));
    out->underline = atsu_attribute_flag(a, kATSUQDUnderlineTag);
    out->colored = 0;
    struct attribute *rgba = atsu_find_attribute(a, kATSURGBAlphaColorTag);
    struct attribute *rgb = atsu_find_attribute(a, kATSUColorTag);
    if (rgba && rgba->size == 16) {
        float v[4];
        memcpy(v, rgba->value, 16);
        for (int k = 0; k < 4; ++k) out->rgba[k] = v[k];
        out->colored = 1;
    } else if (rgb && rgb->size == 6) {
        uint16_t v[3];
        memcpy(v, rgb->value, 6);
        for (int k = 0; k < 3; ++k) out->rgba[k] = v[k] / 65535.0;
        out->rgba[3] = 1;
        out->colored = 1;
    }
}

static double style_fixed(uint32_t handle, uint32_t tag)
{
    struct style *s = atsu_style_of(handle);
    uint32_t v = 0;
    return s && atsu_attribute_u32(&s->attributes, tag, &v) ? atsu_fixed_value(v) : 0;
}

static void set_number(CFMutableDictionaryRef d, CFStringRef key, double v)
{
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberDoubleType, &v);
    CFDictionarySetValue(d, key, n);
    CFRelease(n);
}

CFDictionaryRef atsu_run_attributes(uint32_t handle, const CGFloat *fallback, CTFontRef *font_out)
{
    struct look look;
    atsu_style_look(handle, &look);
    CFMutableDictionaryRef d =
        CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (look.font) CFDictionarySetValue(d, kCTFontAttributeName, look.font);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGColorRef color = CGColorCreate(space, look.colored ? look.rgba : fallback);
    CGColorSpaceRelease(space);
    CFDictionarySetValue(d, kCTForegroundColorAttributeName, color);
    CGColorRelease(color);
    if (look.underline) {
        int32_t single = kCTUnderlineStyleSingle;
        CFNumberRef n = CFNumberCreate(NULL, kCFNumberSInt32Type, &single);
        CFDictionarySetValue(d, kCTUnderlineStyleAttributeName, n);
        CFRelease(n);
    }
    if (look.synthetic & FONT_BOLD) set_number(d, kCTStrokeWidthAttributeName, -100.0 / 24.0);
    double spread = style_fixed(handle, kATSUBeforeWithStreamShiftTag) + style_fixed(handle, kATSUAfterWithStreamShiftTag);
    double raise = style_fixed(handle, kATSUCrossStreamShiftTag);
    if (spread) set_number(d, kCTTrackingAttributeName, spread);
    if (raise) set_number(d, kCTBaselineOffsetAttributeName, raise);
    if (style_fixed(handle, kATSUKerningInhibitFactorTag) * 65536.0 >= fract1) set_number(d, kCTKernAttributeName, 0);
    if (font_out) *font_out = look.font;
    else if (look.font) CFRelease(look.font);
    return d;
}

uint32_t atsu_layout_text(const struct layout *l) { return l->text_handle ? gr32(l->text_handle) : l->text; }

static uint32_t *fallback_fonts;
static uint32_t fallback_count, fallback_method;

void atsu_cascade_attributes(CFMutableDictionaryRef attributes)
{
    CTFontRef font = CFDictionaryGetValue(attributes, kCTFontAttributeName);
    if (!font || !fallback_method) return;
    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    if (fallback_method == 1) {
        CTFontDescriptorRef last = CTFontDescriptorCreateWithNameAndSize(CFSTR("LastResort"), 0);
        CFArrayAppendValue(list, last);
        CFRelease(last);
    } else {
        for (uint32_t k = 0; k < fallback_count; ++k) {
            CTFontRef f = s32_font_create(fallback_fonts[k], CTFontGetSize(font), 0);
            if (!f) continue;
            CTFontDescriptorRef d = CTFontCopyFontDescriptor(f);
            CFArrayAppendValue(list, d);
            CFRelease(d);
            CFRelease(f);
        }
    }
    const void *keys[] = {kCTFontCascadeListAttribute};
    const void *values[] = {list};
    CFDictionaryRef extra = CFDictionaryCreate(NULL, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CTFontDescriptorRef with = CTFontDescriptorCreateWithAttributes(extra);
    CTFontRef cascaded = CTFontCreateCopyWithAttributes(font, 0, NULL, with);
    if (cascaded) {
        CFDictionarySetValue(attributes, kCTFontAttributeName, cascaded);
        CFRelease(cascaded);
    }
    CFRelease(with);
    CFRelease(extra);
    CFRelease(list);
}

int32_t atsu_line_range(const struct layout *l, uint32_t offset, uint32_t length, uint32_t *start, uint32_t *count)
{
    if (!atsu_layout_text(l) && l->length) return kATSUInvalidTextRangeErr;
    uint32_t s = offset == TEXT_EDGE ? l->offset : offset;
    uint32_t end = l->offset + l->length;
    if (s < l->offset || s > end) return kATSUInvalidTextRangeErr;
    uint32_t n = length == TEXT_EDGE ? end - s : length;
    if (n > end - s) return kATSUInvalidTextRangeErr;
    *start = s;
    *count = n;
    return noErr;
}

double atsu_fixed_value(uint32_t v) { return (int32_t)v / 65536.0; }

static int control_u32(const struct layout *l, uint32_t start, uint32_t tag, uint32_t *out)
{
    const struct attributes *line = atsu_line_controls(l, start);
    return (line && atsu_attribute_u32(line, tag, out)) || atsu_attribute_u32(&l->controls, tag, out);
}

static void add_tabs(const struct layout *l, CFMutableAttributedStringRef text, CFIndex length)
{
    if (!l->tab_count) return;
    CFMutableArrayRef stops = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (int k = 0; k < l->tab_count; ++k) {
        CTTextAlignment align = l->tabs[k].type == kATSURightTab ? kCTTextAlignmentRight
                                : l->tabs[k].type == kATSUCenterTab ? kCTTextAlignmentCenter
                                                                    : kCTTextAlignmentLeft;
        CTTextTabRef tab = CTTextTabCreate(align, atsu_fixed_value((uint32_t)l->tabs[k].position), NULL);
        CFArrayAppendValue(stops, tab);
        CFRelease(tab);
    }
    CTParagraphStyleSetting setting = {kCTParagraphStyleSpecifierTabStops, sizeof(CFArrayRef), &stops};
    CTParagraphStyleRef style = CTParagraphStyleCreate(&setting, 1);
    CFAttributedStringSetAttribute(text, CFRangeMake(0, length), kCTParagraphStyleAttributeName, style);
    CFRelease(style);
    CFRelease(stops);
}

/* Programs measure a line and then draw it, and draw the same few ones at every step while a window is resized. */
static CTLineRef line_of(CFAttributedStringRef text)
{
    enum { LINES = 256 };
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static struct { CFAttributedStringRef text; CTLineRef line; } known[LINES];
    CFIndex length = CFAttributedStringGetLength(text);
    if (!length || length > 256) return CTLineCreateWithAttributedString(text);
    unsigned k = (unsigned)(CFHash(CFAttributedStringGetString(text)) * 2654435761u >> 8) % LINES;
    pthread_mutex_lock(&lock);
    CTLineRef line = known[k].text && CFEqual(known[k].text, text) ? CFRetain(known[k].line) : NULL;
    pthread_mutex_unlock(&lock);
    if (line) return line;
    line = CTLineCreateWithAttributedString(text);
    if (!line) return NULL;
    CFAttributedStringRef copy = CFAttributedStringCreateCopy(NULL, text);
    pthread_mutex_lock(&lock);
    CFAttributedStringRef old_text = known[k].text;
    CTLineRef old_line = known[k].line;
    known[k].text = copy;
    known[k].line = (CTLineRef)CFRetain(line);
    pthread_mutex_unlock(&lock);
    if (old_text) CFRelease(old_text);
    if (old_line) CFRelease(old_line);
    return line;
}

/* Without antialiasing macOS now paints every pixel that an outline of PingFang touches, which closes small letters. Heiti,
   the font for Chinese of the systems before it, is still there and has instructions for pixels. */
static CTFontRef pixel_font(CTFontRef font)
{
    CFStringRef name = CTFontCopyPostScriptName(font), heiti = NULL;
    if (CFStringFind(name, CFSTR("PingFang"), 0).length) {
        int simplified = CFStringFind(name, CFSTR("PingFangSC"), 0).length != 0;
        int heavy = CFStringHasSuffix(name, CFSTR("-Medium")) || CFStringHasSuffix(name, CFSTR("-Semibold"));
        heiti = CFStringCreateWithFormat(NULL, NULL, CFSTR("STHeiti%s-%s"), simplified ? "SC" : "TC", heavy ? "Medium" : "Light");
    }
    CTFontRef out = heiti ? s32_font_named(heiti, CTFontGetSize(font), NULL) : NULL;
    CFStringRef found = out ? CTFontCopyPostScriptName(out) : NULL;
    if (out && !CFEqual(found, heiti)) {
        CFRelease(out);
        out = NULL;
    }
    if (found) CFRelease(found);
    if (heiti) CFRelease(heiti);
    CFRelease(name);
    return out;
}

static int use_pixel_fonts(const struct layout *l, uint32_t start, CFMutableAttributedStringRef text, CTLineRef line)
{
    CFArrayRef runs = line ? CTLineGetGlyphRuns(line) : NULL;
    int changed = 0;
    for (CFIndex k = 0; runs && k < CFArrayGetCount(runs); ++k) {
        CTRunRef run = CFArrayGetValueAtIndex(runs, k);
        CFRange range = CTRunGetStringRange(run);
        struct style *s = atsu_style_of(atsu_style_at(l, start + (uint32_t)range.location));
        uint32_t options = 0;
        if (!s || !atsu_attribute_u32(&s->attributes, kATSUStyleRenderingOptionsTag, &options) || !(options & kATSStyleNoAntiAliasing)) continue;
        CTFontRef font = pixel_font(CFDictionaryGetValue(CTRunGetAttributes(run), kCTFontAttributeName));
        if (!font) continue;
        CFAttributedStringSetAttribute(text, range, kCTFontAttributeName, font);
        CFRelease(font);
        changed = 1;
    }
    return changed;
}

CTLineRef atsu_make_line_with(const struct layout *l, uint32_t start, uint32_t count, const CGFloat *fallback, int controls)
{
    CFStringRef string = CFStringCreateWithCharacters(NULL, count ? g2h(atsu_layout_text(l) + 2 * start) : NULL, count);
    CFMutableAttributedStringRef text = CFAttributedStringCreateMutable(NULL, 0);
    CFAttributedStringReplaceString(text, CFRangeMake(0, 0), string);
    CFRelease(string);
    CFAttributedStringBeginEditing(text);
    for (uint32_t i = 0; i < count;) {
        uint32_t style = atsu_style_at(l, start + i), j = i + 1;
        while (j < count && atsu_style_at(l, start + j) == style) ++j;
        CFDictionaryRef attributes = atsu_run_attributes(style, fallback, NULL);
        uint32_t fallbacks = 0;
        if (control_u32(l, start, kATSULineFontFallbacksTag, &fallbacks) && fallbacks)
            atsu_fallback_cascade(fallbacks, (CFMutableDictionaryRef)attributes);
        else if (l->transient) atsu_cascade_attributes((CFMutableDictionaryRef)attributes);
        CFAttributedStringSetAttributes(text, CFRangeMake(i, j - i), attributes, true);
        CFRelease(attributes);
        i = j;
    }
    if (!count) {
        CFDictionaryRef attributes = atsu_run_attributes(atsu_style_at(l, start), fallback, NULL);
        CFAttributedStringSetAttributes(text, CFRangeMake(0, 0), attributes, true);
        CFRelease(attributes);
    }
    add_tabs(l, text, (CFIndex)count);
    CFAttributedStringEndEditing(text);
    CTLineRef line = line_of(text);
    if (use_pixel_fonts(l, start, text, line)) {
        CFRelease(line);
        line = line_of(text);
    }
    CFRelease(text);
    uint32_t width = 0, justify = 0;
    if (line && controls && control_u32(l, start, kATSULineWidthTag, &width) && (int32_t)width > 0 &&
        control_u32(l, start, kATSULineJustificationFactorTag, &justify) && (int32_t)justify > 0) {
        CTLineRef justified = CTLineCreateJustifiedLine(line, (int32_t)justify / 1073741824.0, atsu_fixed_value(width));
        if (justified) {
            CFRelease(line);
            line = justified;
        }
    }
    return line;
}

CTLineRef atsu_make_line(const struct layout *l, uint32_t start, uint32_t count, const CGFloat *fallback)
{
    return atsu_make_line_with(l, start, count, fallback, 1);
}

void atsu_font_metrics(CTFontRef font, double *ascent, double *descent)
{
    *ascent = font ? round(CTFontGetAscent(font)) : 0;
    *descent = font ? round(CTFontGetDescent(font) + CTFontGetLeading(font)) : 0;
}

double atsu_line_metrics(const struct layout *l, uint32_t start, CTLineRef line, double *ascent, double *descent)
{
    *ascent = *descent = 0;
    CFArrayRef runs = line ? CTLineGetGlyphRuns(line) : NULL;
    CFIndex count = runs ? CFArrayGetCount(runs) : 0;
    for (CFIndex k = 0; k < count; ++k) {
        CGFloat a = 0, d = 0, leading = 0;
        CTRunRef run = CFArrayGetValueAtIndex(runs, k);
        CTRunGetTypographicBounds(run, CFRangeMake(0, 0), &a, &d, &leading);
        double raise = 0;
        CFNumberRef raised = CFDictionaryGetValue(CTRunGetAttributes(run), kCTBaselineOffsetAttributeName);
        if (raised) CFNumberGetValue(raised, kCFNumberDoubleType, &raise);
        a = round(a) + raise;
        d = round(d + leading) - raise;
        if (!k || a > *ascent) *ascent = a;
        if (!k || d > *descent) *descent = d;
    }
    if (!count) {
        struct look look;
        atsu_style_look(atsu_style_at(l, start), &look);
        atsu_font_metrics(look.font, ascent, descent);
        if (look.font) CFRelease(look.font);
    }
    return line ? CTLineGetTypographicBounds(line, NULL, NULL, NULL) : 0;
}

void atsu_line_around(const struct layout *l, uint32_t offset, uint32_t *start, uint32_t *end)
{
    *start = l->offset;
    *end = l->offset + l->length;
    for (int k = 0; k < l->break_count; ++k) {
        uint32_t at = l->breaks[k];
        if (at <= offset && at > *start && at < *end) *start = at;
    }
    for (int k = 0; k < l->break_count; ++k)
        if (l->breaks[k] > *start && l->breaks[k] < *end) *end = l->breaks[k];
}

double atsu_offset_x(const struct layout *l, uint32_t line_start, CTLineRef line, uint32_t offset)
{
    CFIndex at = (CFIndex)(offset - line_start), length = CTLineGetStringRange(line).length;
    if (at <= 0 || at >= length) return CTLineGetOffsetForStringIndex(line, at, NULL);
    CFStringRef text = CFStringCreateWithCharacters(NULL, g2h(atsu_layout_text(l) + 2 * line_start), length);
    CFRange r = CFStringGetRangeOfComposedCharactersAtIndex(text, at);
    CFRelease(text);
    double from = CTLineGetOffsetForStringIndex(line, r.location, NULL);
    if (r.location == at || r.length < 1) return from;
    double to = CTLineGetOffsetForStringIndex(line, r.location + r.length, NULL);
    return from + (to - from) * (double)(at - r.location) / (double)r.length;
}

CTLineRef atsu_make_piece(const struct layout *l, uint32_t start, uint32_t count, const CGFloat *fallback,
                          struct placement *p)
{
    uint32_t from, to;
    atsu_line_around(l, start, &from, &to);
    CTLineRef line = atsu_make_line(l, from, to - from, fallback);
    if (!line) return NULL;
    atsu_place(l, from, line, p);
    if (start == from && start + count >= to) return line;
    if (start + count > to) count = to - start;
    double a = atsu_offset_x(l, from, line, start), b = atsu_offset_x(l, from, line, start + count);
    p->flush += a < b ? a : b;
    CFRelease(line);
    return atsu_make_line_with(l, start, count, fallback, 0);
}

int32_t atsu_text_box(const struct layout *l, uint32_t x, uint32_t y, uint32_t offset, uint32_t length, int16_t r[4],
                      double *ox, double *oy)
{
    static const CGFloat black[4] = {0, 0, 0, 1};
    uint32_t start, count, from, to;
    int32_t err = atsu_line_range(l, offset, length, &start, &count);
    if (err) return err;
    atsu_pen_origin(x, y, ox, oy);
    r[0] = r[1] = r[2] = r[3] = 0;
    atsu_line_around(l, start, &from, &to);
    CTLineRef line = count ? atsu_make_line(l, from, to - from, black) : NULL;
    if (!line) return noErr;
    double ascent, descent;
    atsu_line_metrics(l, from, line, &ascent, &descent);
    struct placement p;
    atsu_place(l, from, line, &p);
    double a = *ox + p.flush + atsu_offset_x(l, from, line, start);
    double b = *ox + p.flush + atsu_offset_x(l, from, line, start + count < to ? start + count : to);
    CFRelease(line);
    r[0] = (int16_t)floor(*oy - ascent);
    r[1] = (int16_t)lround(a < b ? a : b);
    r[2] = (int16_t)ceil(*oy + descent);
    r[3] = (int16_t)lround(a < b ? b : a);
    return noErr;
}

void atsu_caret(const struct layout *l, uint32_t offset, uint32_t out)
{
    static const CGFloat black[4] = {0, 0, 0, 1};
    uint32_t from, to;
    atsu_line_around(l, offset, &from, &to);
    CTLineRef line = atsu_make_line(l, from, to - from, black);
    double ascent, descent, x = 0;
    atsu_line_metrics(l, from, line, &ascent, &descent);
    if (line) {
        struct placement p;
        atsu_place(l, from, line, &p);
        x = p.flush + atsu_offset_x(l, from, line, offset);
        CFRelease(line);
    }
    uint32_t caret[4] = {atsu_to_fixed(x), atsu_to_fixed(-ascent), atsu_to_fixed(x), atsu_to_fixed(descent)};
    for (int k = 0; out && k < 4; ++k) gw32(out + 4 * (uint32_t)k, caret[k]);
}

void atsu_place(const struct layout *l, uint32_t start, CTLineRef line, struct placement *p)
{
    uint32_t width = 0, flush = 0, rotation = 0;
    p->flush = 0;
    if (control_u32(l, start, kATSULineWidthTag, &width) && (int32_t)width > 0 &&
        control_u32(l, start, kATSULineFlushFactorTag, &flush) && flush)
        p->flush = CTLineGetPenOffsetForFlush(line, (int32_t)flush / 1073741824.0, atsu_fixed_value(width));
    p->flush += style_fixed(atsu_style_at(l, start), kATSUBeforeWithStreamShiftTag);
    control_u32(l, start, kATSULineRotationTag, &rotation);
    p->angle = atsu_fixed_value(rotation) * M_PI / 180.0;
}

CGRect atsu_image_box(CTLineRef line, const struct placement *p, int typographic)
{
    CGRect r = CTLineGetBoundsWithOptions(line, kCTLineBoundsUseGlyphPathBounds);
    if (typographic) r = CGRectUnion(r, CTLineGetBoundsWithOptions(line, 0));
    r = CGRectOffset(r, p->flush, 0);
    return CGRectApplyAffineTransform(r, CGAffineTransformMakeRotation(p->angle));
}

void atsu_pen_origin(uint32_t x, uint32_t y, double *ox, double *oy)
{
    if (x == TEXT_EDGE && y == TEXT_EDGE) {
        struct qt_pen pen;
        qt_port_pen(qt_current_port(), &pen);
        *ox = pen.h;
        *oy = pen.v;
        return;
    }
    *ox = atsu_fixed_value(x);
    *oy = atsu_fixed_value(y);
}

void atsu_draw_in_context(CGContextRef g, CTLineRef line, const struct placement *p, double x, double y)
{
    CGContextSaveGState(g);
    CGContextTranslateCTM(g, x, y);
    if (p->angle) CGContextRotateCTM(g, p->angle);
    CGContextSetTextMatrix(g, CGAffineTransformIdentity);
    CGContextSetTextPosition(g, p->flush, 0);
    CTLineDraw(line, g);
    CGContextRestoreGState(g);
}

void atsu_draw_in_port(uint32_t port, CTLineRef line, const struct placement *p, double x, double y)
{
    struct qt_pixels pixels;
    if (!qt_port_pixels(port, &pixels)) return;
    CGRect box = atsu_image_box(line, p, 1);
    int left = (int)floor(x + CGRectGetMinX(box)) - 2, right = (int)ceil(x + CGRectGetMaxX(box)) + 2;
    int top = (int)floor(y - CGRectGetMaxY(box)) - 2, bottom = (int)ceil(y - CGRectGetMinY(box)) + 2;
    if (left < pixels.bounds[1]) left = pixels.bounds[1];
    if (top < pixels.bounds[0]) top = pixels.bounds[0];
    if (right > pixels.bounds[3]) right = pixels.bounds[3];
    if (bottom > pixels.bounds[2]) bottom = pixels.bounds[2];
    if (right <= left || bottom <= top) return;
    int width = right - left, height = bottom - top;
    uint8_t *buffer = calloc((size_t)width * (size_t)height, 4);
    CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
    CGContextRef g = CGBitmapContextCreate(buffer, (size_t)width, (size_t)height, 8, (size_t)width * 4, rgb,
                                           kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(rgb);
    if (g) {
        CGContextSetShouldSmoothFonts(g, false);
        atsu_draw_in_context(g, line, p, x - left, bottom - y);
        CGContextRelease(g);
        qt_port_composite(port, buffer, width, height, width * 4, left, top, QT_COMPOSITE_OVER);
    }
    free(buffer);
}

static uint32_t draw_glyphs(uint32_t array, const struct placement *p, double ox, double oy);

BRIDGE(b_ATSUDrawText)
{
    struct layout *l = atsu_layout_of(A(c, 0));
    if (!l) {
        R32(c, (uint32_t)atsu_layout_error(A(c, 0)));
        return;
    }
    uint32_t start, count, context = 0;
    int32_t err = atsu_line_range(l, A(c, 1), A(c, 2), &start, &count);
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    atsu_attribute_u32(&l->controls, kATSUCGContextTag, &context);
    CGContextRef g = context ? (CGContextRef)s32_cf_from_guest(context) : NULL;
    if (context && (!g || CFGetTypeID(g) != CGContextGetTypeID())) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t port = qt_current_port();
    CGFloat color[4] = {0, 0, 0, 1};
    if (!g) {
        uint16_t fg[3];
        qt_port_rgb(port, 0, fg);
        for (int k = 0; k < 3; ++k) color[k] = fg[k] / 65535.0;
    }
    double x, y;
    atsu_pen_origin(A(c, 3), A(c, 4), &x, &y);
    struct placement p;
    uint32_t own = count ? atsu_changed_glyphs(A(c, 0), start, count, &p) : 0;
    if (own) {
        R32(c, draw_glyphs(own, &p, x, y));
        gfree(own);
        return;
    }
    CTLineRef line = count ? atsu_make_piece(l, start, count, color, &p) : NULL;
    if (line) {
        if (g) atsu_draw_in_context(g, line, &p, x, y);
        else atsu_draw_in_port(port, line, &p, x, y);
        CFRelease(line);
    }
    R32(c, noErr);
}

static double before_line(const struct layout *l, uint32_t start) { return style_fixed(atsu_style_at(l, start), kATSUBeforeWithStreamShiftTag); }

static double after_line(const struct layout *l, uint32_t start, CTLineRef line, double width)
{
    CFIndex n = CTLineGetStringRange(line).length;
    uint32_t last = atsu_style_at(l, start + (uint32_t)(n > 0 ? n - 1 : 0));
    return before_line(l, start) + width - (n > 0 ? style_fixed(last, kATSUBeforeWithStreamShiftTag) + style_fixed(last, kATSUAfterWithStreamShiftTag) : 0);
}

static CTLineRef measured_line(struct gcall *c, struct layout **out_layout)
{
    struct layout *l = atsu_layout_of(A(c, 0));
    *out_layout = l;
    if (!l) {
        R32(c, (uint32_t)atsu_layout_error(A(c, 0)));
        return NULL;
    }
    uint32_t start, count;
    int32_t err = atsu_line_range(l, A(c, 1), A(c, 2), &start, &count);
    if (err) {
        R32(c, (uint32_t)err);
        return NULL;
    }
    static const CGFloat black[4] = {0, 0, 0, 1};
    CTLineRef line = atsu_make_line_with(l, start, count, black, 0);
    if (!line) R32(c, (uint32_t)paramErr);
    return line;
}

uint32_t atsu_to_fixed(double v) { return (uint32_t)(int32_t)lround(v * 65536.0); }

BRIDGE(b_ATSUGetUnjustifiedBounds)
{
    struct layout *l;
    CTLineRef line = measured_line(c, &l);
    if (!line) return;
    uint32_t start = A(c, 1) == TEXT_EDGE ? l->offset : A(c, 1);
    double ascent, descent, width = atsu_line_metrics(l, start, line, &ascent, &descent);
    if (A(c, 3)) gw32(A(c, 3), atsu_to_fixed(before_line(l, start)));
    if (A(c, 4)) gw32(A(c, 4), atsu_to_fixed(after_line(l, start, line, width)));
    if (A(c, 5)) gw32(A(c, 5), atsu_to_fixed(ascent));
    if (A(c, 6)) gw32(A(c, 6), atsu_to_fixed(descent));
    CFRelease(line);
    R32(c, noErr);
}

static float guest_float(uint32_t at)
{
    float v;
    uint32_t w = gr32(at);
    memcpy(&v, &w, 4);
    return v;
}

static CGRect glyphs_box(uint32_t array)
{
    CGRect box = CGRectNull;
    for (uint32_t k = 0, count = gr32(array + 4); k < count; ++k) {
        uint32_t entry = array + 8 + 28 * k;
        CGGlyph glyph = gr16(entry);
        struct look look;
        atsu_style_look(gr32(entry + 12), &look);
        if (!look.font) continue;
        CGRect r = CTFontGetBoundingRectsForGlyphs(look.font, kCTFontOrientationHorizontal, &glyph, NULL, 1);
        CFRelease(look.font);
        if (!CGRectIsEmpty(r)) box = CGRectUnion(box, CGRectOffset(r, guest_float(entry + 20), -guest_float(entry + 16)));
    }
    return CGRectIsNull(box) ? CGRectZero : box;
}

BRIDGE(b_ATSUMeasureTextImage)
{
    static const CGFloat black[4] = {0, 0, 0, 1};
    struct layout *l = atsu_layout_of(A(c, 0));
    uint32_t start, count;
    int32_t err = l ? atsu_line_range(l, A(c, 1), A(c, 2), &start, &count) : atsu_layout_error(A(c, 0));
    struct placement p;
    CTLineRef line = err ? NULL : atsu_make_piece(l, start, count, black, &p);
    if (!line) {
        R32(c, (uint32_t)(err ? err : paramErr));
        return;
    }
    uint32_t own = count ? atsu_changed_glyphs(A(c, 0), start, count, &p) : 0;
    CGRect box = own ? CGRectApplyAffineTransform(CGRectOffset(glyphs_box(own), p.flush, 0), CGAffineTransformMakeRotation(p.angle))
                     : atsu_image_box(line, &p, 0);
    gfree(own);
    double x = atsu_fixed_value(A(c, 3)), y = atsu_fixed_value(A(c, 4));
    if (A(c, 5)) {
        int16_t r[4] = {0, 0, 0, 0};
        if (!CGRectIsEmpty(box)) {
            r[0] = (int16_t)floor(y - CGRectGetMaxY(box));
            r[1] = (int16_t)floor(x + CGRectGetMinX(box));
            r[2] = (int16_t)ceil(y - CGRectGetMinY(box));
            r[3] = (int16_t)ceil(x + CGRectGetMaxX(box));
        }
        for (int k = 0; k < 4; ++k) gw16(A(c, 5) + 2 * (uint32_t)k, (uint16_t)r[k]);
    }
    CFRelease(line);
    R32(c, noErr);
}

BRIDGE(b_ATSUOffsetToPosition)
{
    struct layout *l = atsu_layout_of(A(c, 0));
    if (!l) {
        R32(c, (uint32_t)atsu_layout_error(A(c, 0)));
        return;
    }
    uint32_t offset = A(c, 1);
    if (offset < l->offset || offset > l->offset + l->length) {
        R32(c, (uint32_t)kATSUInvalidTextRangeErr);
        return;
    }
    if (A(c, 3)) atsu_caret(l, offset, A(c, 3));
    if (A(c, 4)) atsu_caret(l, offset, A(c, 4));
    if (A(c, 5)) gw8(A(c, 5), 0);
    R32(c, noErr);
}

static int control_character(UniChar ch) { return ch < 0x20 || (ch >= 0x7f && ch < 0xa0) || ch == 0x2028 || ch == 0x2029; }

int atsu_covered(CTFontRef font, const UniChar *text, uint32_t i, uint32_t n, uint32_t *step)
{
    UniChar pair[2] = {text[i], 0};
    CGGlyph glyphs[2] = {0, 0};
    int count = 1;
    if (CFStringIsSurrogateHighCharacter(text[i]) && i + 1 < n && CFStringIsSurrogateLowCharacter(text[i + 1])) {
        pair[1] = text[i + 1];
        count = 2;
    }
    *step = (uint32_t)count;
    if (count == 1 && control_character(pair[0])) return 1;
    return font && CTFontGetGlyphsForCharacters(font, pair, glyphs, count) && glyphs[0];
}

BRIDGE(b_ATSUMatchFontsToText)
{
    struct layout *l = atsu_layout_of(A(c, 0));
    if (!l) {
        R32(c, (uint32_t)atsu_layout_error(A(c, 0)));
        return;
    }
    uint32_t start, count;
    int32_t err = atsu_line_range(l, A(c, 1), A(c, 2), &start, &count);
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    const UniChar *text = count ? g2h(atsu_layout_text(l) + 2 * start) : NULL;
    static const CGFloat black[4] = {0, 0, 0, 1};
    uint32_t i = 0, step = 1;
    CTFontRef font = NULL;
    int found = 0;
    while (i < count && !found) {
        uint32_t style = atsu_style_at(l, start + i), end = i + 1;
        while (end < count && atsu_style_at(l, start + end) == style) ++end;
        CTFontRef run_font = NULL;
        CFRelease(atsu_run_attributes(style, black, &run_font));
        while (i < end && atsu_covered(run_font, text, i, count, &step)) i += step;
        found = i < end;
        if (found) font = run_font;
        else if (run_font) CFRelease(run_font);
    }
    if (i >= count) {
        R32(c, noErr);
        return;
    }
    CFStringRef rest = CFStringCreateWithCharacters(NULL, text + i, count - i);
    CTFontRef substitute = font ? CTFontCreateForString(font, rest, CFRangeMake(0, CFStringGetLength(rest))) : NULL;
    CFRelease(rest);
    uint32_t first = i, matched = 0;
    int usable = substitute && atsu_covered(substitute, text, i, count, &step);
    while (i < count) {
        uint32_t s1 = 1, s2 = 1;
        if (atsu_covered(font, text, i, count, &s1)) break;
        if (usable != atsu_covered(substitute, text, i, count, &s2)) break;
        i += s1;
    }
    if (usable) matched = s32_font_from_ctfont(substitute);
    if (substitute) CFRelease(substitute);
    if (font) CFRelease(font);
    if (A(c, 3)) gw32(A(c, 3), matched);
    if (A(c, 4)) gw32(A(c, 4), start + first);
    if (A(c, 5)) gw32(A(c, 5), i - first);
    R32(c, (uint32_t)(matched ? kATSUFontsMatched : kATSUFontsNotMatched));
}

enum {
    S32_BAD_STREAM = -8902,
    S32_ATSU_INVALID_FONT = -8796,
};

BRIDGE(b_ATSUCreateTextLayoutWithTextHandle)
{
    uint32_t text = A(c, 0), out = A(c, 7), runs = A(c, 4), lengths = A(c, 5), styles = A(c, 6);
    if (!text || !gr32(text) || !s32_handle_size(text) || !out || (runs && (!lengths || !styles))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (beyond(A(c, 1), A(c, 2), A(c, 3))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    for (uint32_t k = 0; k < runs; ++k) {
        if (atsu_style_of(gr32(styles + 4 * k))) continue;
        R32(c, (uint32_t)kATSUInvalidStyleErr);
        return;
    }
    uint32_t handle = atsu_new_layout();
    struct layout *l = atsu_layout_any(handle);
    atsu_set_text(l, 0, A(c, 1), A(c, 2), A(c, 3));
    l->text_handle = text;
    l->runs = calloc(runs ? runs : 1, sizeof(*l->runs));
    l->run_count = (int)runs;
    for (uint32_t k = 0; k < runs; ++k) {
        l->runs[k].length = gr32(lengths + 4 * k);
        l->runs[k].style = gr32(styles + 4 * k);
    }
    gw32(out, handle);
    R32(c, noErr);
}

BRIDGE(b_ATSUSetTextHandleLocation)
{
    struct layout *l = atsu_layout_any(A(c, 0));
    if (!l) {
        R32(c, (uint32_t)atsu_layout_error(A(c, 0)));
        return;
    }
    if (!A(c, 1) || !gr32(A(c, 1)) || beyond(A(c, 2), A(c, 3), A(c, 4))) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    atsu_set_text(l, 0, A(c, 2), A(c, 3), A(c, 4));
    l->text_handle = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_ATSUMeasureText)
{
    struct layout *l = atsu_layout_of(A(c, 0));
    if (!l) {
        R32(c, (uint32_t)atsu_layout_error(A(c, 0)));
        return;
    }
    uint32_t start, count;
    int32_t err = atsu_line_range(l, A(c, 1), A(c, 2), &start, &count);
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    static const CGFloat black[4] = {0, 0, 0, 1};
    CTLineRef line = atsu_make_line_with(l, start, count, black, 0);
    if (!line) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    double ascent, descent, width = atsu_line_metrics(l, start, line, &ascent, &descent);
    if (A(c, 3)) gw32(A(c, 3), 0);
    if (A(c, 4)) gw32(A(c, 4), atsu_to_fixed(width));
    if (A(c, 5)) gw32(A(c, 5), atsu_to_fixed(ascent));
    if (A(c, 6)) gw32(A(c, 6), atsu_to_fixed(descent));
    CFRelease(line);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetTextHighlight)
{
    struct layout *l = atsu_layout_of(A(c, 0));
    uint32_t region = A(c, 5);
    if (!l) {
        R32(c, (uint32_t)atsu_layout_error(A(c, 0)));
        return;
    }
    if (!region || !gr32(region)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t r[4];
    double x, y;
    int32_t err = atsu_text_box(l, A(c, 1), A(c, 2), A(c, 3), A(c, 4), r, &x, &y);
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    if (r[3] > r[1]) qt_region_set_rect(region, r);
    R32(c, noErr);
}

BRIDGE(b_ATSUCalculateBaselineDeltas)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t which = A(c, 1) & 0xffff, out = A(c, 2);
    if (!s) {
        R32(c, (uint32_t)kATSUInvalidStyleErr);
        return;
    }
    if (which == 255) which = 0;
    if (which > 31 || !out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    struct look look;
    atsu_style_look(A(c, 0), &look);
    double a = look.font ? CTFontGetAscent(look.font) : 0, d = look.font ? CTFontGetDescent(look.font) : 0;
    double x = look.font ? CTFontGetXHeight(look.font) : 0;
    if (look.font) CFRelease(look.font);
    double heights[32] = {0, (a - d) / 2, -d, a, x / 2};
    for (uint32_t k = 0; k < 32; ++k) gw32(out + 4 * k, atsu_to_fixed(heights[k] - heights[which]));
    R32(c, noErr);
}

static int track_table(uint32_t font, int vertical, const uint8_t **data, uint32_t *size, CFDataRef *keep)
{
    CTFontRef f = s32_font_create(font, 12, 0);
    *keep = f ? CTFontCopyTable(f, kCTFontTableTrak, kCTFontTableOptionNoOptions) : NULL;
    if (f) CFRelease(f);
    if (!*keep) return 0;
    const uint8_t *t = CFDataGetBytePtr(*keep);
    uint32_t n = (uint32_t)CFDataGetLength(*keep);
    if (n < 12) return 0;
    uint32_t offset = qt_be16(t + (vertical ? 8 : 6));
    if (!offset || offset + 8 > n) return 0;
    *data = t + offset;
    *size = n - offset;
    return 1;
}

BRIDGE(b_ATSUCountFontTracking)
{
    if (!s32_font_valid(A(c, 0))) {
        R32(c, (uint32_t)S32_ATSU_INVALID_FONT);
        return;
    }
    if (!A(c, 2)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    const uint8_t *d = NULL;
    uint32_t n = 0;
    CFDataRef keep = NULL;
    gw32(A(c, 2), track_table(A(c, 0), A(c, 1) == 1, &d, &n, &keep) ? qt_be16(d) : 0);
    if (keep) CFRelease(keep);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetIndFontTracking)
{
    if (!s32_font_valid(A(c, 0))) {
        R32(c, (uint32_t)S32_ATSU_INVALID_FONT);
        return;
    }
    const uint8_t *d = NULL;
    uint32_t n = 0;
    CFDataRef keep = NULL;
    int found = track_table(A(c, 0), A(c, 1) == 1, &d, &n, &keep);
    uint32_t index = A(c, 2), count = found ? qt_be16(d) : 0;
    int32_t err = kATSUNotSetErr;
    if (A(c, 3)) gw32(A(c, 3), 0);
    if (A(c, 4)) gw32(A(c, 4), 0);
    if (found && index < count && 8 + 8 * (index + 1) <= n) {
        const uint8_t *entry = d + 8 + 8 * index;
        if (A(c, 3)) gw32(A(c, 3), qt_be32(entry));
        if (A(c, 4)) gw32(A(c, 4), qt_be16(entry + 4));
        err = noErr;
    }
    if (keep) CFRelease(keep);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ATSUCopyToHandle)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t h = A(c, 1);
    if (!s) {
        R32(c, (uint32_t)kATSUInvalidStyleErr);
        return;
    }
    if (!h) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t size = 8;
    for (int k = 0; k < s->attributes.count; ++k) size += 8 + s->attributes.items[k].size;
    int32_t err = s32_handle_resize(h, size);
    if (err) {
        R32(c, (uint32_t)err);
        return;
    }
    uint8_t *p = g2h(gr32(h));
    qt_put32(p, QT_FOURCC('s', '3', '2', 'a'));
    qt_put32(p + 4, (uint32_t)s->attributes.count);
    p += 8;
    for (int k = 0; k < s->attributes.count; ++k) {
        const struct attribute *a = &s->attributes.items[k];
        qt_put32(p, a->tag);
        qt_put32(p + 4, a->size);
        if (a->size) memcpy(p + 8, a->value, a->size);
        p += 8 + a->size;
    }
    R32(c, noErr);
}

BRIDGE(b_ATSUPasteFromHandle)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t h = A(c, 1);
    if (!s) {
        R32(c, (uint32_t)kATSUInvalidStyleErr);
        return;
    }
    if (!h || !gr32(h)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    const uint8_t *p = g2h(gr32(h));
    uint32_t size = s32_handle_size(h);
    if (size < 8 || qt_be32(p) != QT_FOURCC('s', '3', '2', 'a')) {
        R32(c, (uint32_t)S32_BAD_STREAM);
        return;
    }
    uint32_t count = qt_be32(p + 4), at = 8;
    for (uint32_t k = 0; k < count; ++k) {
        if (at + 8 > size || qt_be32(p + at + 4) > size - at - 8) {
            R32(c, (uint32_t)S32_BAD_STREAM);
            return;
        }
        uint32_t tag = qt_be32(p + at), n = qt_be32(p + at + 4);
        if (tag == kATSUFontTag && (n != 4 || !s32_font_valid(*(const uint32_t *)(const void *)(p + at + 8)))) {
            R32(c, (uint32_t)S32_ATSU_INVALID_FONT);
            return;
        }
        at += 8 + n;
    }
    at = 8;
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t n = qt_be32(p + at + 4);
        atsu_set_attribute(&s->attributes, qt_be32(p + at), p + at + 8, n);
        at += 8 + n;
    }
    R32(c, noErr);
}

/* p: where a layout has them in its line; NULL for glyphs a program placed, whose y is the destination's */
static uint32_t draw_glyphs(uint32_t array, const struct placement *p, double ox, double oy)
{
    struct layout *l = array ? atsu_layout_of(gr32(array)) : NULL;
    if (!l) return (uint32_t)kATSUInvalidTextLayoutErr;
    uint32_t count = gr32(array + 4);
    if (!count) return noErr;
    uint32_t context = 0;
    atsu_attribute_u32(&l->controls, kATSUCGContextTag, &context);
    CGContextRef g = context ? (CGContextRef)s32_cf_from_guest(context) : NULL;
    if (context && (!g || CFGetTypeID(g) != CGContextGetTypeID())) return (uint32_t)paramErr;
    uint32_t port = qt_current_port();
    struct qt_pixels pixels;
    uint8_t *buffer = NULL;
    int width = 0, height = 0, left = 0, top = 0;
    CGContextRef target = g;
    if (!g) {
        if (!qt_port_pixels(port, &pixels)) return noErr;
        left = pixels.bounds[1];
        top = pixels.bounds[0];
        width = pixels.bounds[3] - left;
        height = pixels.bounds[2] - top;
        if (width <= 0 || height <= 0) return noErr;
        buffer = calloc((size_t)width * (size_t)height, 4);
        CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
        target = CGBitmapContextCreate(buffer, (size_t)width, (size_t)height, 8, (size_t)width * 4, rgb,
                                       kCGImageAlphaPremultipliedLast);
        CGColorSpaceRelease(rgb);
    }
    uint16_t fg[3] = {0, 0, 0};
    if (!g) qt_port_rgb(port, 0, fg);
    for (uint32_t k = 0; target && k < count; ++k) {
        uint32_t entry = array + 8 + 28 * k;
        CGGlyph glyph = gr16(entry);
        uint32_t style = gr32(entry + 12);
        float dy = guest_float(entry + 16), ix = guest_float(entry + 20);
        struct look look;
        atsu_style_look(style, &look);
        if (!look.font) continue;
        CGFloat rgba[4] = {fg[0] / 65535.0, fg[1] / 65535.0, fg[2] / 65535.0, 1};
        if (look.colored) memcpy(rgba, look.rgba, sizeof(rgba));
        CGContextSaveGState(target);
        CGContextSetRGBFillColor(target, rgba[0], rgba[1], rgba[2], rgba[3]);
        CGContextTranslateCTM(target, g ? ox : ox - left, g ? oy : top + height - oy);
        if (p) CGContextRotateCTM(target, p->angle);
        CGPoint at = CGPointMake(p ? p->flush + ix : ix, g && !p ? dy : -dy);
        CTFontDrawGlyphs(look.font, &glyph, &at, 1, target);
        CGContextRestoreGState(target);
        CFRelease(look.font);
    }
    if (!g && target) {
        CGContextRelease(target);
        qt_port_composite(port, buffer, width, height, width * 4, left, top, QT_COMPOSITE_OVER);
    }
    free(buffer);
    return noErr;
}

BRIDGE(b_ATSUDrawGlyphInfo) { R32(c, draw_glyphs(A(c, 0), NULL, AF(c, 1), AF(c, 2))); }

BRIDGE(b_ATSUSetFontFallbacks)
{
    uint32_t count = A(c, 0), fonts = A(c, 1), method = A(c, 2) & 0xffff;
    if (method > 3 || (count && !fonts)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    for (uint32_t k = 0; k < count; ++k) {
        if (!s32_font_valid(gr32(fonts + 4 * k))) {
            R32(c, (uint32_t)S32_ATSU_INVALID_FONT);
            return;
        }
    }
    free(fallback_fonts);
    fallback_fonts = calloc(count ? count : 1, sizeof(*fallback_fonts));
    for (uint32_t k = 0; k < count; ++k) fallback_fonts[k] = gr32(fonts + 4 * k);
    fallback_count = count;
    fallback_method = method;
    R32(c, noErr);
}

BRIDGE(b_ATSUGetFontFallbacks)
{
    uint32_t max = A(c, 0), fonts = A(c, 1);
    for (uint32_t k = 0; fonts && k < max && k < fallback_count; ++k) gw32(fonts + 4 * k, fallback_fonts[k]);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)fallback_method);
    if (A(c, 3)) gw32(A(c, 3), fallback_count);
    R32(c, noErr);
}

BRIDGE(b_ATSUIdle) { R32(c, (uint32_t)(atsu_layout_of(A(c, 0)) ? noErr : atsu_layout_error(A(c, 0)))); }

int atsu_font_path(uint32_t font, char *out, size_t size)
{
    CTFontRef f = s32_font_valid(font) ? s32_font_create(font, 12, 0) : NULL;
    CFURLRef url = f ? CTFontCopyAttribute(f, kCTFontURLAttribute) : NULL;
    if (f) CFRelease(f);
    int ok = url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)out, (CFIndex)size);
    if (url) CFRelease(url);
    if (ok) s32_font_file(out, size);
    return ok;
}

BRIDGE(b_ATSFontGetFileSpecification)
{
    char path[PATH_MAX];
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!atsu_font_path(A(c, 0), path, sizeof(path))) {
        R32(c, (uint32_t)kATSInvalidFontAccess);
        return;
    }
    s32_spec_store(A(c, 1), path);
    R32(c, noErr);
}

BRIDGE(b_ATSFontGetFileReference)
{
    char path[PATH_MAX];
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (!atsu_font_path(A(c, 0), path, sizeof(path))) {
        R32(c, (uint32_t)kATSInvalidFontAccess);
        return;
    }
    s32_fsref_store(A(c, 1), path);
    R32(c, noErr);
}

BRIDGE(b_ATSFontActivateFromFileSpecification)
{
    char path[PATH_MAX];
    struct stat st;
    if (!A(c, 0) || !A(c, 5)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t e = s32_spec_path(A(c, 0), path, sizeof(path));
    if (e || stat(path, &st) != 0 || S_ISDIR(st.st_mode)) {
        R32(c, (uint32_t)(e && e != fnfErr ? e : fnfErr));
        return;
    }
    s32_real_font(path, sizeof(path));
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    CFErrorRef error = NULL;
    if (!url || !CTFontManagerRegisterFontsForURL(url, kCTFontManagerScopeProcess, &error)) {
        if (error) CFRelease(error);
        if (url) CFRelease(url);
        R32(c, (uint32_t)kATSInvalidFontAccess);
        return;
    }
    struct container *k = calloc(1, sizeof(*k));
    k->magic = CONTAINER_MAGIC;
    k->url = url;
    k->activated = 1;
    gw32(A(c, 5), handle_for_opaque(k));
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_ATSUCreateTextLayoutWithTextHandle", b_ATSUCreateTextLayoutWithTextHandle),
    BFN("_ATSUSetTextHandleLocation", b_ATSUSetTextHandleLocation),
    BFN("_ATSUMeasureText", b_ATSUMeasureText),
    BFN("_ATSUGetTextHighlight", b_ATSUGetTextHighlight),
    BFN("_ATSUCalculateBaselineDeltas", b_ATSUCalculateBaselineDeltas),
    BFN("_ATSUCountFontTracking", b_ATSUCountFontTracking),
    BFN("_ATSUGetIndFontTracking", b_ATSUGetIndFontTracking),
    BFN("_ATSUCopyToHandle", b_ATSUCopyToHandle),
    BFN("_ATSUPasteFromHandle", b_ATSUPasteFromHandle),
    BFN("_ATSUDrawGlyphInfo", b_ATSUDrawGlyphInfo),
    BFN("_ATSUSetFontFallbacks", b_ATSUSetFontFallbacks),
    BFN("_ATSUGetFontFallbacks", b_ATSUGetFontFallbacks),
    BFN("_ATSUIdle", b_ATSUIdle),
    BFN("_ATSFontGetFileSpecification", b_ATSFontGetFileSpecification),
    BFN("_ATSFontGetFileReference", b_ATSFontGetFileReference),
    BFN("_ATSFontActivateFromFileSpecification", b_ATSFontActivateFromFileSpecification),
    BFN("_NewFMFontCallbackFilterUPP", bridge_upp_new),
    BFN("_NewFMFontFamilyCallbackFilterUPP", bridge_upp_new),
    BFN("_DisposeFMFontCallbackFilterUPP", bridge_upp_dispose),
    BFN("_DisposeFMFontFamilyCallbackFilterUPP", bridge_upp_dispose),
    BFN("_InvokeFMFontCallbackFilterUPP", bridge_upp_invoke2),
    BFN("_InvokeFMFontFamilyCallbackFilterUPP", bridge_upp_invoke2),
    BFN("_NewATSUDirectLayoutOperationOverrideUPP", bridge_upp_new),
    BFN("_DisposeATSUDirectLayoutOperationOverrideUPP", bridge_upp_dispose),
    BFN("_InvokeATSUDirectLayoutOperationOverrideUPP", bridge_upp_invoke5),
    BFN("_ATSUCreateStyle", b_ATSUCreateStyle),
    BFN("_ATSUCreateAndCopyStyle", b_ATSUCreateAndCopyStyle),
    BFN("_ATSUDisposeStyle", b_ATSUDisposeStyle),
    BFN("_ATSUClearStyle", b_ATSUClearStyle),
    BFN("_ATSUSetAttributes", b_ATSUSetAttributes),
    BFN("_ATSUGetAttribute", b_ATSUGetAttribute),
    BFN("_ATSUCreateTextLayout", b_ATSUCreateTextLayout),
    BFN("_ATSUCreateTextLayoutWithTextPtr", b_ATSUCreateTextLayoutWithTextPtr),
    BFN("_ATSUSetTextPointerLocation", b_ATSUSetTextPointerLocation),
    BFN("_ATSUSetRunStyle", b_ATSUSetRunStyle),
    BFN("_ATSUDisposeTextLayout", b_ATSUDisposeTextLayout),
    BFN("_ATSUSetLayoutControls", b_ATSUSetLayoutControls),
    BFN("_ATSUGetLayoutControl", b_ATSUGetLayoutControl),
    BFN("_ATSUSetTransientFontMatching", b_ATSUSetTransientFontMatching),
    BFN("_ATSUGetTransientFontMatching", b_ATSUGetTransientFontMatching),
    BFN("_ATSUMatchFontsToText", b_ATSUMatchFontsToText),
    BFN("_ATSUDrawText", b_ATSUDrawText),
    BFN("_ATSUGetUnjustifiedBounds", b_ATSUGetUnjustifiedBounds),
    BFN("_ATSUMeasureTextImage", b_ATSUMeasureTextImage),
    BFN("_ATSUOffsetToPosition", b_ATSUOffsetToPosition),
};

void s32_atsui_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
