#include "atsui_internal.h"
#include "bridge.h"
#include "fonts.h"
#include "window.h"
#include "handles.h"
#include "qd_internal.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum {
    FALLBACKS_MAGIC = 0x41544642,
    NAME_WILD = 0xFFFFFFFFu,
    NO_SELECTOR = 0xFFFF,
    CLEAR_ALL = 0xFFFFFFFFu,
    FEATURES_NOT_SET = -8801,
};

#define FAIL(c, v)                    \
    do {                              \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                       \
    } while (0)

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void put_float(uint32_t at, double v)
{
    float f = (float)v;
    uint32_t w;
    memcpy(&w, &f, 4);
    gw32(at, w);
}

const struct attributes *atsu_line_controls(const struct layout *l, uint32_t start)
{
    for (int k = 0; k < l->line_count; ++k)
        if (l->lines[k].start == start) return &l->lines[k].controls;
    return NULL;
}

void atsu_free_style_extras(struct style *s)
{
    free(s->features);
    free(s->variations);
    s->features = NULL;
    s->variations = NULL;
    s->feature_count = s->variation_count = 0;
}

void atsu_free_layout_extras(struct layout *l)
{
    atsu_forget_laid(l);
    for (int k = 0; k < l->line_count; ++k) atsu_clear_attributes(&l->lines[k].controls);
    free(l->lines);
    free(l->breaks);
    free(l->tabs);
    l->lines = NULL;
    l->breaks = NULL;
    l->tabs = NULL;
    l->line_count = l->break_count = l->tab_count = 0;
}

CTFontRef atsu_apply_font_settings(const struct style *s, CTFontRef font)
{
    if (!font || !s || (!s->feature_count && !s->variation_count)) return font;
    CFMutableDictionaryRef attrs =
        CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    if (s->feature_count) {
        CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (int k = 0; k < s->feature_count; ++k) {
            int32_t type = s->features[k].type, selector = s->features[k].selector;
            CFNumberRef t = CFNumberCreate(NULL, kCFNumberSInt32Type, &type);
            CFNumberRef v = CFNumberCreate(NULL, kCFNumberSInt32Type, &selector);
            const void *keys[] = {kCTFontFeatureTypeIdentifierKey, kCTFontFeatureSelectorIdentifierKey};
            const void *values[] = {t, v};
            CFDictionaryRef d = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks,
                                                   &kCFTypeDictionaryValueCallBacks);
            CFArrayAppendValue(list, d);
            CFRelease(d);
            CFRelease(t);
            CFRelease(v);
        }
        CFDictionarySetValue(attrs, kCTFontFeatureSettingsAttribute, list);
        CFRelease(list);
    }
    if (s->variation_count) {
        CFMutableDictionaryRef axes =
            CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        for (int k = 0; k < s->variation_count; ++k) {
            int64_t tag = s->variations[k].axis;
            double value = s->variations[k].value / 65536.0;
            CFNumberRef t = CFNumberCreate(NULL, kCFNumberSInt64Type, &tag);
            CFNumberRef v = CFNumberCreate(NULL, kCFNumberDoubleType, &value);
            CFDictionarySetValue(axes, t, v);
            CFRelease(t);
            CFRelease(v);
        }
        CFDictionarySetValue(attrs, kCTFontVariationAttribute, axes);
        CFRelease(axes);
    }
    CTFontDescriptorRef d = CTFontDescriptorCreateWithAttributes(attrs);
    CTFontRef out = CTFontCreateCopyWithAttributes(font, 0, NULL, d);
    CFRelease(d);
    CFRelease(attrs);
    if (!out) return font;
    CFRelease(font);
    return out;
}

struct fallbacks {
    uint32_t magic;
    uint32_t *fonts;
    uint32_t count, method;
};

static struct fallbacks *fallbacks_of(uint32_t h)
{
    struct fallbacks *f = h && handle_is(h) ? handle_host(h) : NULL;
    return f && f->magic == FALLBACKS_MAGIC ? f : NULL;
}

void atsu_fallback_cascade(uint32_t object, CFMutableDictionaryRef attributes)
{
    struct fallbacks *f = fallbacks_of(object);
    CTFontRef font = CFDictionaryGetValue(attributes, kCTFontAttributeName);
    if (!f || !font || f->method == kATSUDefaultFontFallbacks) return;
    CFMutableArrayRef list = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    if (f->method == kATSULastResortOnlyFallback) {
        CTFontDescriptorRef last = CTFontDescriptorCreateWithNameAndSize(CFSTR("LastResort"), 0);
        CFArrayAppendValue(list, last);
        CFRelease(last);
    } else {
        for (uint32_t k = 0; k < f->count; ++k) {
            CTFontRef one = s32_font_create(f->fonts[k], CTFontGetSize(font), 0);
            if (!one) continue;
            CTFontDescriptorRef d = CTFontCopyFontDescriptor(one);
            CFArrayAppendValue(list, d);
            CFRelease(d);
            CFRelease(one);
        }
    }
    const void *keys[] = {kCTFontCascadeListAttribute};
    const void *values[] = {list};
    CFDictionaryRef extra =
        CFDictionaryCreate(NULL, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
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

BRIDGE(b_ATSUCreateFontFallbacks)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    struct fallbacks *f = calloc(1, sizeof(*f));
    f->magic = FALLBACKS_MAGIC;
    gw32(A(c, 0), handle_for_opaque(f));
    R32(c, noErr);
}

BRIDGE(b_ATSUDisposeFontFallbacks)
{
    struct fallbacks *f = fallbacks_of(A(c, 0));
    if (!f) FAIL(c, kATSUInvalidFontFallbacksErr);
    free(f->fonts);
    f->magic = 0;
    handle_drop(A(c, 0));
    free(f);
    R32(c, noErr);
}

BRIDGE(b_ATSUSetObjFontFallbacks)
{
    struct fallbacks *f = fallbacks_of(A(c, 0));
    uint32_t count = A(c, 1), fonts = A(c, 2), method = A(c, 3) & 0xffff;
    if (!f) FAIL(c, kATSUInvalidFontFallbacksErr);
    if (method > kATSUSequentialFallbacksExclusive || (count && !fonts)) FAIL(c, paramErr);
    for (uint32_t k = 0; k < count; ++k)
        if (!s32_font_valid(gr32(fonts + 4 * k))) FAIL(c, kATSUInvalidFontErr);
    free(f->fonts);
    f->fonts = calloc(count + 1, sizeof(*f->fonts));
    for (uint32_t k = 0; k < count; ++k) f->fonts[k] = gr32(fonts + 4 * k);
    f->count = count;
    f->method = method;
    R32(c, noErr);
}

BRIDGE(b_ATSUGetObjFontFallbacks)
{
    struct fallbacks *f = fallbacks_of(A(c, 0));
    uint32_t max = A(c, 1), fonts = A(c, 2);
    if (!f) FAIL(c, kATSUInvalidFontFallbacksErr);
    for (uint32_t k = 0; fonts && k < max && k < f->count; ++k) gw32(fonts + 4 * k, f->fonts[k]);
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)f->method);
    if (A(c, 4)) gw32(A(c, 4), f->count);
    R32(c, noErr);
}

static int same_value(const struct attribute *a, const struct attribute *b)
{
    return a->size == b->size && (!a->size || !memcmp(a->value, b->value, a->size));
}

static int contains(const struct style *a, const struct style *b)
{
    for (int k = 0; k < b->attributes.count; ++k) {
        const struct attribute *x = &b->attributes.items[k], *y = atsu_find_attribute(&a->attributes, x->tag);
        if (!y || !same_value(x, y)) return 0;
    }
    for (int k = 0; k < b->feature_count; ++k) {
        int found = 0;
        for (int j = 0; j < a->feature_count && !found; ++j)
            found = a->features[j].type == b->features[k].type && a->features[j].selector == b->features[k].selector;
        if (!found) return 0;
    }
    for (int k = 0; k < b->variation_count; ++k) {
        int found = 0;
        for (int j = 0; j < a->variation_count && !found; ++j)
            found = a->variations[j].axis == b->variations[k].axis && a->variations[j].value == b->variations[k].value;
        if (!found) return 0;
    }
    return 1;
}

BRIDGE(b_ATSUCompareStyles)
{
    struct style *a = atsu_style_of(A(c, 0)), *b = atsu_style_of(A(c, 1));
    if (!a || !b) FAIL(c, kATSUInvalidStyleErr);
    if (!A(c, 2)) FAIL(c, paramErr);
    int ab = contains(a, b), ba = contains(b, a);
    gw16(A(c, 2), ab && ba ? kATSUStyleEquals : ab ? kATSUStyleContains : ba ? kATSUStyleContainedBy : kATSUStyleUnequal);
    R32(c, noErr);
}

BRIDGE(b_ATSUCopyAttributes)
{
    struct style *from = atsu_style_of(A(c, 0)), *to = atsu_style_of(A(c, 1));
    if (!from || !to) FAIL(c, kATSUInvalidStyleErr);
    if (from == to) FAIL(c, noErr);
    atsu_clear_attributes(&to->attributes);
    atsu_copy_attributes(&to->attributes, &from->attributes);
    R32(c, noErr);
}

BRIDGE(b_ATSUOverwriteAttributes)
{
    struct style *from = atsu_style_of(A(c, 0)), *to = atsu_style_of(A(c, 1));
    if (!from || !to) FAIL(c, kATSUInvalidStyleErr);
    if (from != to) atsu_copy_attributes(&to->attributes, &from->attributes);
    R32(c, noErr);
}

BRIDGE(b_ATSUUnderwriteAttributes)
{
    struct style *from = atsu_style_of(A(c, 0)), *to = atsu_style_of(A(c, 1));
    if (!from || !to) FAIL(c, kATSUInvalidStyleErr);
    for (int k = 0; from != to && k < from->attributes.count; ++k) {
        const struct attribute *a = &from->attributes.items[k];
        if (!atsu_find_attribute(&to->attributes, a->tag)) atsu_set_attribute(&to->attributes, a->tag, a->value, a->size);
    }
    R32(c, noErr);
}

static void remove_tags(struct attributes *a, uint32_t count, uint32_t tags)
{
    if (count == CLEAR_ALL) {
        atsu_clear_attributes(a);
        return;
    }
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t tag = gr32(tags + 4 * k);
        for (int i = 0; i < a->count; ++i) {
            if (a->items[i].tag != tag) continue;
            free(a->items[i].value);
            a->items[i] = a->items[--a->count];
            break;
        }
    }
}

BRIDGE(b_ATSUClearAttributes)
{
    struct style *s = atsu_style_of(A(c, 0));
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    if (A(c, 1) != CLEAR_ALL && A(c, 1) && !A(c, 2)) FAIL(c, paramErr);
    remove_tags(&s->attributes, A(c, 1), A(c, 2));
    R32(c, noErr);
}

BRIDGE(b_ATSUStyleIsEmpty)
{
    struct style *s = atsu_style_of(A(c, 0));
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    if (!A(c, 1)) FAIL(c, paramErr);
    gw8(A(c, 1), !s->attributes.count && !s->feature_count && !s->variation_count);
    R32(c, noErr);
}

static void attribute_infos(const struct attributes *a, const struct attributes *more, uint32_t out, uint32_t max,
                            uint32_t count)
{
    uint32_t n = 0, last = 0;
    for (;; ++n) {
        const struct attribute *next = NULL;
        for (int pass = 0; pass < (more ? 2 : 1); ++pass) {
            const struct attributes *from = pass ? more : a;
            for (int k = 0; k < from->count; ++k) {
                if (n && from->items[k].tag <= last) continue;
                if (!next || from->items[k].tag < next->tag) next = &from->items[k];
            }
        }
        if (!next) break;
        last = next->tag;
        if (!out || n >= max) continue;
        gw32(out + 8 * n, next->tag);
        gw32(out + 8 * n + 4, next->size);
    }
    if (count) gw32(count, n);
}

BRIDGE(b_ATSUGetAllAttributes)
{
    struct style *s = atsu_style_of(A(c, 0));
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    attribute_infos(&s->attributes, NULL, A(c, 1), A(c, 2), A(c, 3));
    R32(c, noErr);
}

BRIDGE(b_ATSUSetStyleRefCon)
{
    struct style *s = atsu_style_of(A(c, 0));
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    s->refcon = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetStyleRefCon)
{
    struct style *s = atsu_style_of(A(c, 0));
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    if (!A(c, 1)) FAIL(c, paramErr);
    gw32(A(c, 1), s->refcon);
    R32(c, noErr);
}

BRIDGE(b_ATSUSetFontFeatures)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t n = A(c, 1), types = A(c, 2), selectors = A(c, 3);
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    if (n && (!types || !selectors)) FAIL(c, paramErr);
    for (uint32_t k = 0; k < n; ++k) {
        uint16_t type = gr16(types + 2 * k), selector = gr16(selectors + 2 * k);
        int found = -1;
        for (int j = 0; j < s->feature_count && found < 0; ++j)
            if (s->features[j].type == type) found = j;
        if (found < 0) {
            s->features = realloc(s->features, ((size_t)s->feature_count + 1) * sizeof(*s->features));
            found = s->feature_count++;
        }
        s->features[found] = (struct feature){type, selector};
    }
    R32(c, noErr);
}

BRIDGE(b_ATSUGetFontFeature)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t index = A(c, 1);
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    if (index >= (uint32_t)s->feature_count) FAIL(c, paramErr);
    if (A(c, 2)) gw16(A(c, 2), s->features[index].type);
    if (A(c, 3)) gw16(A(c, 3), s->features[index].selector);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetAllFontFeatures)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t max = A(c, 1), types = A(c, 2), selectors = A(c, 3);
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    for (uint32_t k = 0; k < max && k < (uint32_t)s->feature_count; ++k) {
        if (types) gw16(types + 2 * k, s->features[k].type);
        if (selectors) gw16(selectors + 2 * k, s->features[k].selector);
    }
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)s->feature_count);
    R32(c, noErr);
}

BRIDGE(b_ATSUClearFontFeatures)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t n = A(c, 1), types = A(c, 2), selectors = A(c, 3);
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    if (n == CLEAR_ALL) {
        s->feature_count = 0;
        FAIL(c, noErr);
    }
    if (n && !types) FAIL(c, paramErr);
    for (uint32_t k = 0; k < n; ++k) {
        uint16_t type = gr16(types + 2 * k), selector = selectors ? gr16(selectors + 2 * k) : NO_SELECTOR;
        for (int j = 0; j < s->feature_count; ++j) {
            if (s->features[j].type != type || (selector != NO_SELECTOR && s->features[j].selector != selector)) continue;
            s->features[j] = s->features[--s->feature_count];
            break;
        }
    }
    R32(c, noErr);
}

BRIDGE(b_ATSUSetVariations)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t n = A(c, 1), axes = A(c, 2), values = A(c, 3);
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    if (n && (!axes || !values)) FAIL(c, paramErr);
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t axis = gr32(axes + 4 * k);
        int32_t value = (int32_t)gr32(values + 4 * k);
        int found = -1;
        for (int j = 0; j < s->variation_count && found < 0; ++j)
            if (s->variations[j].axis == axis) found = j;
        if (found < 0) {
            s->variations = realloc(s->variations, ((size_t)s->variation_count + 1) * sizeof(*s->variations));
            found = s->variation_count++;
        }
        s->variations[found] = (struct variation){axis, value};
    }
    R32(c, noErr);
}

static CFDataRef font_table(uint32_t font, uint32_t tag)
{
    CTFontRef f = s32_font_valid(font) ? s32_font_create(font, 12, 0) : NULL;
    CFDataRef t = f ? CTFontCopyTable(f, tag, kCTFontTableOptionNoOptions) : NULL;
    if (f) CFRelease(f);
    return t;
}

struct axis {
    uint32_t tag;
    int32_t min, def, max;
    uint32_t name;
};

static int fvar_axes(uint32_t font, struct axis *out, int max, int *instances, uint32_t *instance_size, CFDataRef *keep)
{
    CFDataRef t = font_table(font, 'fvar');
    *keep = t;
    *instances = 0;
    if (!t || CFDataGetLength(t) < 16) return 0;
    const uint8_t *p = CFDataGetBytePtr(t);
    uint32_t n = (uint32_t)CFDataGetLength(t), data = be16(p + 4), count = be16(p + 8), size = be16(p + 10);
    *instances = (int)be16(p + 12);
    *instance_size = be16(p + 14);
    int k = 0;
    for (; (uint32_t)k < count && k < max && data + size * (uint32_t)(k + 1) <= n; ++k) {
        const uint8_t *a = p + data + size * (uint32_t)k;
        out[k] = (struct axis){be32(a), (int32_t)be32(a + 4), (int32_t)be32(a + 8), (int32_t)be32(a + 12), be16(a + 18)};
    }
    return k;
}

static int font_axes(uint32_t font, struct axis *out, int max)
{
    int instances;
    uint32_t isize;
    CFDataRef keep;
    int n = fvar_axes(font, out, max, &instances, &isize, &keep);
    if (keep) CFRelease(keep);
    return n;
}

static uint32_t style_font(const struct style *s)
{
    uint32_t font = 0;
    if (!atsu_attribute_u32(&s->attributes, kATSUFontTag, &font) || !s32_font_valid(font)) font = s32_font_system();
    return font;
}

BRIDGE(b_ATSUGetFontVariationValue)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t axis = A(c, 1);
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    for (int j = 0; j < s->variation_count; ++j) {
        if (s->variations[j].axis != axis) continue;
        if (A(c, 2)) gw32(A(c, 2), (uint32_t)s->variations[j].value);
        FAIL(c, noErr);
    }
    struct axis axes[64];
    int n = font_axes(style_font(s), axes, 64);
    for (int k = 0; k < n; ++k) {
        if (axes[k].tag != axis) continue;
        if (A(c, 2)) gw32(A(c, 2), (uint32_t)axes[k].def);
        FAIL(c, kATSUNotSetErr);
    }
    R32(c, (uint32_t)kATSUNotSetErr);
}

BRIDGE(b_ATSUGetAllFontVariations)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t max = A(c, 1), axes = A(c, 2), values = A(c, 3);
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    for (uint32_t k = 0; k < max && k < (uint32_t)s->variation_count; ++k) {
        if (axes) gw32(axes + 4 * k, s->variations[k].axis);
        if (values) gw32(values + 4 * k, (uint32_t)s->variations[k].value);
    }
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)s->variation_count);
    R32(c, noErr);
}

BRIDGE(b_ATSUClearFontVariations)
{
    struct style *s = atsu_style_of(A(c, 0));
    uint32_t n = A(c, 1), axes = A(c, 2);
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    if (n == CLEAR_ALL) {
        s->variation_count = 0;
        FAIL(c, noErr);
    }
    if (n && !axes) FAIL(c, paramErr);
    for (uint32_t k = 0; k < n; ++k) {
        uint32_t axis = gr32(axes + 4 * k);
        for (int j = 0; j < s->variation_count; ++j) {
            if (s->variations[j].axis != axis) continue;
            s->variations[j] = s->variations[--s->variation_count];
            break;
        }
    }
    R32(c, noErr);
}

BRIDGE(b_ATSUCountFontVariations)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    if (!A(c, 1)) FAIL(c, paramErr);
    struct axis axes[64];
    gw32(A(c, 1), (uint32_t)font_axes(A(c, 0), axes, 64));
    R32(c, noErr);
}

BRIDGE(b_ATSUGetIndFontVariation)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    struct axis axes[64];
    int n = font_axes(A(c, 0), axes, 64);
    uint32_t index = A(c, 1);
    if (index >= (uint32_t)n) FAIL(c, kATSUNotSetErr);
    if (A(c, 2)) gw32(A(c, 2), axes[index].tag);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)axes[index].min);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)axes[index].max);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)axes[index].def);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetFontVariationNameCode)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    struct axis axes[64];
    int n = font_axes(A(c, 0), axes, 64);
    for (int k = 0; k < n; ++k) {
        if (axes[k].tag != A(c, 1)) continue;
        if (A(c, 2)) gw32(A(c, 2), axes[k].name);
        FAIL(c, noErr);
    }
    R32(c, (uint32_t)kATSUInvalidAttributeValueErr);
}

BRIDGE(b_ATSUCountFontInstances)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    if (!A(c, 1)) FAIL(c, paramErr);
    struct axis axes[64];
    int instances;
    uint32_t isize;
    CFDataRef keep;
    fvar_axes(A(c, 0), axes, 64, &instances, &isize, &keep);
    if (keep) CFRelease(keep);
    gw32(A(c, 1), (uint32_t)instances);
    R32(c, noErr);
}

static const uint8_t *instance_record(uint32_t font, uint32_t index, CFDataRef *keep, int *axis_count)
{
    struct axis axes[64];
    int instances;
    uint32_t isize;
    *axis_count = fvar_axes(font, axes, 64, &instances, &isize, keep);
    if (!*keep || index >= (uint32_t)instances) return NULL;
    const uint8_t *p = CFDataGetBytePtr(*keep);
    uint32_t n = (uint32_t)CFDataGetLength(*keep), data = be16(p + 4), count = be16(p + 8), size = be16(p + 10);
    uint32_t at = data + count * size + index * isize;
    return at + 4 + 4 * (uint32_t)*axis_count <= n ? p + at : NULL;
}

BRIDGE(b_ATSUGetFontInstance)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    CFDataRef keep = NULL;
    int count = 0;
    const uint8_t *r = instance_record(A(c, 0), A(c, 1), &keep, &count);
    if (!r) {
        if (keep) CFRelease(keep);
        FAIL(c, paramErr);
    }
    struct axis axes[64];
    font_axes(A(c, 0), axes, 64);
    uint32_t max = A(c, 2), out_axes = A(c, 3), out_values = A(c, 4);
    for (uint32_t k = 0; k < max && k < (uint32_t)count; ++k) {
        if (out_axes) gw32(out_axes + 4 * k, axes[k].tag);
        if (out_values) gw32(out_values + 4 * k, be32(r + 4 + 4 * k));
    }
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)count);
    CFRelease(keep);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetFontInstanceNameCode)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    CFDataRef keep = NULL;
    int count = 0;
    const uint8_t *r = instance_record(A(c, 0), A(c, 1), &keep, &count);
    if (r && A(c, 2)) gw32(A(c, 2), be16(r));
    if (keep) CFRelease(keep);
    R32(c, r ? noErr : (uint32_t)paramErr);
}

struct feat {
    uint32_t type, count, settings, flags;
    int32_t name;
};

static int feat_types(uint32_t font, struct feat *out, int max, CFDataRef *keep)
{
    *keep = font_table(font, 'feat');
    if (!*keep || CFDataGetLength(*keep) < 12) return 0;
    const uint8_t *p = CFDataGetBytePtr(*keep);
    uint32_t n = (uint32_t)CFDataGetLength(*keep), count = be16(p + 4);
    int k = 0;
    for (; (uint32_t)k < count && k < max && 12 + 12 * (uint32_t)(k + 1) <= n; ++k) {
        const uint8_t *f = p + 12 + 12 * k;
        out[k] = (struct feat){be16(f), be16(f + 2), be32(f + 4), be16(f + 8), (int16_t)be16(f + 10)};
        if (out[k].settings + 4 * out[k].count > n) out[k].count = 0;
    }
    return k;
}

static const struct feat *find_feat(const struct feat *list, int n, uint32_t type)
{
    for (int k = 0; k < n; ++k)
        if (list[k].type == type) return &list[k];
    return NULL;
}

BRIDGE(b_ATSUCountFontFeatureTypes)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    if (!A(c, 1)) FAIL(c, paramErr);
    struct feat list[256];
    CFDataRef keep;
    gw32(A(c, 1), (uint32_t)feat_types(A(c, 0), list, 256, &keep));
    if (keep) CFRelease(keep);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetFontFeatureTypes)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    struct feat list[256];
    CFDataRef keep;
    int n = feat_types(A(c, 0), list, 256, &keep);
    for (uint32_t k = 0; A(c, 2) && k < A(c, 1) && k < (uint32_t)n; ++k) gw16(A(c, 2) + 2 * k, (uint16_t)list[k].type);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)n);
    if (keep) CFRelease(keep);
    R32(c, noErr);
}

BRIDGE(b_ATSUCountFontFeatureSelectors)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    struct feat list[256];
    CFDataRef keep;
    int n = feat_types(A(c, 0), list, 256, &keep);
    const struct feat *f = find_feat(list, n, A(c, 1) & 0xffff);
    if (A(c, 2)) gw32(A(c, 2), f ? f->count : 0);
    if (keep) CFRelease(keep);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetFontFeatureSelectors)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    struct feat list[256];
    CFDataRef keep;
    int n = feat_types(A(c, 0), list, 256, &keep);
    const struct feat *f = find_feat(list, n, A(c, 1) & 0xffff);
    if (!f) {
        if (keep) CFRelease(keep);
        if (A(c, 5)) gw32(A(c, 5), 0);
        FAIL(c, noErr);
    }
    const uint8_t *p = CFDataGetBytePtr(keep) + f->settings;
    int exclusive = (f->flags & 0x8000) != 0;
    uint32_t def = f->flags & 0x4000 ? f->flags & 0xff : 0;
    for (uint32_t k = 0; k < A(c, 2) && k < f->count; ++k) {
        if (A(c, 3)) gw16(A(c, 3) + 2 * k, (uint16_t)be16(p + 4 * k));
        if (A(c, 4)) gw8(A(c, 4) + k, exclusive && k == def);
    }
    if (A(c, 5)) gw32(A(c, 5), f->count);
    if (A(c, 6)) gw8(A(c, 6), (uint8_t)exclusive);
    CFRelease(keep);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetFontFeatureNameCode)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    struct feat list[256];
    CFDataRef keep;
    int n = feat_types(A(c, 0), list, 256, &keep);
    const struct feat *f = find_feat(list, n, A(c, 1) & 0xffff);
    int32_t err = kATSUNotSetErr;
    uint32_t selector = A(c, 2) & 0xffff;
    if (f && selector == NO_SELECTOR) {
        if (A(c, 3)) gw32(A(c, 3), (uint32_t)f->name);
        err = noErr;
    }
    for (uint32_t k = 0; f && err && k < f->count; ++k) {
        const uint8_t *s = CFDataGetBytePtr(keep) + f->settings + 4 * k;
        if (be16(s) != selector) continue;
        if (A(c, 3)) gw32(A(c, 3), (uint32_t)(int32_t)(int16_t)be16(s + 2));
        err = noErr;
    }
    if (keep) CFRelease(keep);
    R32(c, (uint32_t)err);
}

struct name {
    uint32_t platform, script, language, code, length;
    const uint8_t *bytes;
};

static int name_records(uint32_t font, struct name **out, CFDataRef *keep)
{
    *out = NULL;
    *keep = font_table(font, 'name');
    if (!*keep || CFDataGetLength(*keep) < 6) return 0;
    const uint8_t *p = CFDataGetBytePtr(*keep);
    uint32_t n = (uint32_t)CFDataGetLength(*keep), count = be16(p + 2), strings = be16(p + 4);
    struct name *list = calloc(count + 1, sizeof(*list));
    int k = 0;
    for (uint32_t i = 0; i < count && 6 + 12 * (i + 1) <= n; ++i) {
        const uint8_t *r = p + 6 + 12 * i;
        uint32_t length = be16(r + 8), offset = be16(r + 10);
        if (strings + offset + length > n) continue;
        list[k++] = (struct name){be16(r), be16(r + 2), be16(r + 4), be16(r + 6), length, p + strings + offset};
    }
    *out = list;
    return k;
}

static int name_matches(const struct name *n, uint32_t code, uint32_t platform, uint32_t script, uint32_t language)
{
    return (code == NAME_WILD || n->code == code) && (platform == NAME_WILD || n->platform == platform) &&
           (script == NAME_WILD || n->script == script) && (language == NAME_WILD || n->language == language);
}

BRIDGE(b_ATSUCountFontNames)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    if (!A(c, 1)) FAIL(c, paramErr);
    struct name *list;
    CFDataRef keep;
    gw32(A(c, 1), (uint32_t)name_records(A(c, 0), &list, &keep));
    free(list);
    if (keep) CFRelease(keep);
    R32(c, noErr);
}

static void copy_name(const struct name *n, uint32_t max, uint32_t out, uint32_t actual)
{
    if (out && max) memcpy(g2h(out), n->bytes, n->length < max ? n->length : max);
    if (actual) gw32(actual, n->length);
}

BRIDGE(b_ATSUFindFontName)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    if (!A(c, 6) && !A(c, 7) && !A(c, 8)) FAIL(c, paramErr);
    struct name *list;
    CFDataRef keep;
    int n = name_records(A(c, 0), &list, &keep);
    int32_t err = kATSUNoFontNameErr;
    for (int k = 0; k < n && err; ++k) {
        if (!name_matches(&list[k], A(c, 1), A(c, 2), A(c, 3), A(c, 4))) continue;
        copy_name(&list[k], A(c, 5), A(c, 6), A(c, 7));
        if (A(c, 8)) gw32(A(c, 8), (uint32_t)k);
        err = noErr;
    }
    free(list);
    if (keep) CFRelease(keep);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ATSUGetIndFontName)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    struct name *list;
    CFDataRef keep;
    int n = name_records(A(c, 0), &list, &keep);
    uint32_t index = A(c, 1);
    int32_t err = kATSUNoFontNameErr;
    if (index < (uint32_t)n) {
        copy_name(&list[index], A(c, 2), A(c, 3), A(c, 4));
        if (A(c, 5)) gw32(A(c, 5), list[index].code);
        if (A(c, 6)) gw32(A(c, 6), list[index].platform);
        if (A(c, 7)) gw32(A(c, 7), list[index].script);
        if (A(c, 8)) gw32(A(c, 8), list[index].language);
        err = noErr;
    }
    free(list);
    if (keep) CFRelease(keep);
    R32(c, (uint32_t)err);
}

static int font_has_name(uint32_t font, const void *bytes, uint32_t length, uint32_t code, uint32_t platform,
                         uint32_t script, uint32_t language)
{
    struct name *list;
    CFDataRef keep;
    int n = name_records(font, &list, &keep), found = 0;
    for (int k = 0; k < n && !found; ++k)
        found = name_matches(&list[k], code, platform, script, language) && list[k].length == length &&
                !memcmp(list[k].bytes, bytes, length);
    free(list);
    if (keep) CFRelease(keep);
    return found;
}

static uint32_t font_from_string(CFStringRef s, uint32_t code)
{
    CFStringRef key = code == kFontPostscriptName ? kCTFontNameAttribute
                      : code == kFontFamilyName   ? kCTFontFamilyNameAttribute
                                                  : kCTFontDisplayNameAttribute;
    const void *keys[] = {key};
    const void *values[] = {s};
    CFDictionaryRef d = CFDictionaryCreate(NULL, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                           &kCFTypeDictionaryValueCallBacks);
    CTFontDescriptorRef desc = CTFontDescriptorCreateWithAttributes(d);
    CFRelease(d);
    CFSetRef mandatory = CFSetCreate(NULL, (const void **)&key, 1, &kCFTypeSetCallBacks);
    int offered = !s32_headless() || s32_font_installed(s);
    CFArrayRef matches = offered ? CTFontDescriptorCreateMatchingFontDescriptors(desc, mandatory) : NULL;
    CFRelease(mandatory);
    CFRelease(desc);
    uint32_t font = 0;
    for (CFIndex i = 0; matches && i < CFArrayGetCount(matches) && !font; ++i) {
        CTFontRef f = s32_font_described(CFArrayGetValueAtIndex(matches, i), 12);
        if (f) {
            font = s32_font_from_ctfont(f);
            CFRelease(f);
        }
    }
    if (matches) CFRelease(matches);
    return font;
}

static int font_list(uint32_t **out);

/* Some programs ask for the same few names with every line they draw, and a name that no font has means reading them all. */
static uint32_t guessed_by_name(const uint8_t *bytes, uint32_t length, const uint32_t how[4])
{
    uint32_t code = how[0];
    if (code != kFontFullName && code != kFontFamilyName && code != kFontPostscriptName) return 0;
    CFStringEncoding enc = how[1] == kFontMacintoshPlatform ? kCFStringEncodingMacRoman : kCFStringEncodingUTF16BE;
    CFStringRef s = CFStringCreateWithBytes(NULL, bytes, (CFIndex)length, enc, false);
    uint32_t guess = s ? font_from_string(s, code) : 0;
    if (s) CFRelease(s);
    return guess && font_has_name(guess, bytes, length, code, how[1], how[2], how[3]) ? guess : 0;
}

static uint32_t searched_by_name(const uint8_t *bytes, uint32_t length, const uint32_t how[4])
{
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static struct searched { uint32_t how[4], length, changes, font; uint8_t bytes[128]; } known[64];
    static unsigned next;
    struct searched *k, *end = known + sizeof(known) / sizeof(known[0]);
    uint32_t *fonts = NULL, font = 0, changes = s32_font_list_changes();
    pthread_mutex_lock(&lock);
    for (k = known; k < end; ++k)
        if (k->changes == changes && k->length == length && !memcmp(k->how, how, sizeof(k->how)) && !memcmp(k->bytes, bytes, length)) break;
    if (k < end) font = k->font;
    pthread_mutex_unlock(&lock);
    if (k < end) return font;
    font = guessed_by_name(bytes, length, how);
    int n = font ? 0 : font_list(&fonts);
    for (int f = 0; f < n && !font; ++f)
        if (font_has_name(fonts[f], bytes, length, how[0], how[1], how[2], how[3])) font = fonts[f];
    free(fonts);
    if (length > sizeof(k->bytes)) return font;
    pthread_mutex_lock(&lock);
    k = &known[next++ % (sizeof(known) / sizeof(known[0]))];
    memcpy(k->how, how, sizeof(k->how));
    memcpy(k->bytes, bytes, length);
    k->length = length;
    k->changes = changes;
    k->font = font;
    pthread_mutex_unlock(&lock);
    return font;
}

BRIDGE(b_ATSUFindFontFromName)
{
    uint32_t name = A(c, 0), how[4] = {A(c, 2), A(c, 3), A(c, 4), A(c, 5)};
    if (!name || !A(c, 6)) FAIL(c, paramErr);
    uint32_t font = searched_by_name(g2h(name), A(c, 1), how);
    gw32(A(c, 6), font);
    R32(c, font ? noErr : (uint32_t)kATSUInvalidFontErr);
}

static int font_list(uint32_t **out) { return s32_font_list(out); }

BRIDGE(b_ATSUFontCount)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    uint32_t *fonts;
    gw32(A(c, 0), (uint32_t)font_list(&fonts));
    free(fonts);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetFontIDs)
{
    uint32_t *fonts;
    int n = font_list(&fonts);
    for (uint32_t k = 0; A(c, 0) && k < A(c, 1) && k < (uint32_t)n; ++k) gw32(A(c, 0) + 4 * k, fonts[k]);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)n);
    free(fonts);
    R32(c, noErr);
}

BRIDGE(b_ATSUFONDtoFontID)
{
    int16_t family = (int16_t)A(c, 0);
    int style = (uint8_t)A(c, 1);
    if (!A(c, 2)) FAIL(c, paramErr);
    if (!s32_font_family_assigned(family)) FAIL(c, kATSUInvalidFontErr);
    uint32_t font = s32_font_for_family(family, style, NULL);
    gw32(A(c, 2), font);
    R32(c, font ? noErr : (uint32_t)kATSUNoCorrespondingFontErr);
}

BRIDGE(b_ATSUFontIDtoFOND)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, kATSUInvalidFontErr);
    int16_t family = 0;
    int style = 0;
    if (!s32_font_family_instance(A(c, 0), &family, &style)) FAIL(c, kATSUNoCorrespondingFontErr);
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)family);
    if (A(c, 2)) gw8(A(c, 2), (uint8_t)style);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetNativeCurveType)
{
    struct style *s = atsu_style_of(A(c, 0));
    if (!s) FAIL(c, kATSUInvalidStyleErr);
    if (!A(c, 1)) FAIL(c, paramErr);
    CFDataRef glyf = font_table(style_font(s), 'glyf');
    gw16(A(c, 1), glyf ? kATSQuadCurveType : kATSCubicCurveType);
    if (glyf) CFRelease(glyf);
    R32(c, noErr);
}

static CTFontRef style_font_ref(uint32_t style)
{
    struct look look;
    atsu_style_look(style, &look);
    return look.font;
}

static uint16_t glyph_at(uint32_t glyphs, uint32_t k, uint32_t stride) { return gr16(glyphs + k * (stride ? stride : 2)); }

/* Glyphs a layout gave out that are from a substitute font. Lion measures their numbers with the style's font or fails, which
   left Source's Chinese letters without a width; they are measured with the font they are drawn with. */
enum { OTHERS = 256 };
static struct {
    uint32_t style;
    uint16_t glyph;
    CTFontRef font;
} others[OTHERS];
static unsigned others_next;
static pthread_mutex_t others_lock = PTHREAD_MUTEX_INITIALIZER;

static int find_other(uint32_t style, uint16_t glyph)
{
    for (int k = 0; k < OTHERS; ++k)
        if (others[k].font && others[k].style == style && others[k].glyph == glyph) return k;
    return -1;
}

static void drop_other(int k)
{
    if (others[k].font) CFRelease(others[k].font);
    others[k].font = NULL;
}

static void note_other(uint32_t style, uint16_t glyph, CTFontRef font)
{
    pthread_mutex_lock(&others_lock);
    int k = find_other(style, glyph);
    if (k < 0 && font) k = (int)(others_next++ % OTHERS);
    if (k >= 0) {
        drop_other(k);
        others[k].style = style;
        others[k].glyph = glyph;
        others[k].font = font ? (CTFontRef)CFRetain(font) : NULL;
    }
    pthread_mutex_unlock(&others_lock);
}

static CTFontRef copy_other(uint32_t style, uint16_t glyph, double size)
{
    pthread_mutex_lock(&others_lock);
    int k = find_other(style, glyph);
    CTFontRef font = k >= 0 ? CTFontCreateCopyWithAttributes(others[k].font, size, NULL, NULL) : NULL;
    pthread_mutex_unlock(&others_lock);
    return font;
}

void atsu_forget_others(uint32_t style)
{
    pthread_mutex_lock(&others_lock);
    for (int k = 0; k < OTHERS; ++k)
        if (others[k].style == style) drop_other(k);
    pthread_mutex_unlock(&others_lock);
}

static int same_font(CTFontRef a, CTFontRef b)
{
    CFStringRef x = a ? CTFontCopyPostScriptName(a) : NULL, y = b ? CTFontCopyPostScriptName(b) : NULL;
    int same = a == b || (x && y && CFEqual(x, y));
    if (x) CFRelease(x);
    if (y) CFRelease(y);
    return same;
}

struct glyph_measures { double advance, device, left, right, top, bottom; };

static double to_64th(double v) { return floor(v * 64 + 0.5) / 64; }

static struct glyph_measures measure_glyph(CTFontRef font, CFDataRef hdmx, CGGlyph g)
{
    struct glyph_measures m = {0};
    CGSize advance;
    CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, &g, &advance, 1);
    double size = CTFontGetSize(font);
    int device = size == floor(size) ? s32_device_width(hdmx, (int)size, g) : -1;
    m.advance = advance.width;
    m.device = device >= 0 ? device : floor(advance.width + 0.5);
    CGRect box = CTFontGetBoundingRectsForGlyphs(font, kCTFontOrientationHorizontal, &g, NULL, 1);
    if (!CGRectIsNull(box) && !CGRectIsEmpty(box)) {
        m.left = CGRectGetMinX(box);
        m.right = CGRectGetMaxX(box);
        m.top = CGRectGetMaxY(box);
        m.bottom = CGRectGetMinY(box);
    }
    return m;
}

static void put_bearings(uint32_t at, struct glyph_measures m)
{
    put_float(at, to_64th(m.left));
    put_float(at + 4, 0);
    put_float(at + 8, to_64th(m.right) - m.device);
    put_float(at + 12, 0);
}

/* 0 when the style's font has no such glyph, as Lion says it */
static int measure_for_style(uint32_t style, CTFontRef font, CFDataRef hdmx, CGGlyph g, struct glyph_measures *m)
{
    CTFontRef other = copy_other(style, g, CTFontGetSize(font));
    *m = (struct glyph_measures){0};
    if (other) {
        *m = measure_glyph(other, NULL, g);
        CFRelease(other);
    } else if (g != 0xFFFF) {
        if (g >= CTFontGetGlyphCount(font)) return 0;
        *m = measure_glyph(font, hdmx, g);
    }
    return 1;
}

BRIDGE(b_ATSUGlyphGetIdealMetrics)
{
    if (!atsu_style_of(A(c, 0))) FAIL(c, kATSUInvalidStyleErr);
    uint32_t n = A(c, 1), glyphs = A(c, 2), stride = A(c, 3), out = A(c, 4);
    if (n && (!glyphs || !out)) FAIL(c, paramErr);
    CTFontRef font = style_font_ref(A(c, 0));
    CFDataRef hdmx = font ? CTFontCopyTable(font, kCTFontTableHdmx, kCTFontTableOptionNoOptions) : NULL;
    int known = 1;
    for (uint32_t k = 0; font && k < n; ++k) {
        struct glyph_measures g;
        known &= measure_for_style(A(c, 0), font, hdmx, glyph_at(glyphs, k, stride), &g);
        uint32_t m = out + 24 * k;
        put_float(m, g.advance);
        put_float(m + 4, 0);
        put_bearings(m + 8, g);
    }
    if (hdmx) CFRelease(hdmx);
    if (font) CFRelease(font);
    R32(c, known ? noErr : 1);
}

BRIDGE(b_ATSUGlyphGetScreenMetrics)
{
    if (!atsu_style_of(A(c, 0))) FAIL(c, kATSUInvalidStyleErr);
    uint32_t n = A(c, 1), glyphs = A(c, 2), stride = A(c, 3), out = A(c, 6);
    if (n && (!glyphs || !out)) FAIL(c, paramErr);
    CTFontRef font = style_font_ref(A(c, 0));
    CFDataRef hdmx = font ? CTFontCopyTable(font, kCTFontTableHdmx, kCTFontTableOptionNoOptions) : NULL;
    int known = 1;
    for (uint32_t k = 0; font && k < n; ++k) {
        struct glyph_measures g;
        known &= measure_for_style(A(c, 0), font, hdmx, glyph_at(glyphs, k, stride), &g);
        uint32_t m = out + 40 * k;
        put_float(m, g.device);
        put_float(m + 4, 0);
        put_float(m + 8, floor(g.left));
        put_float(m + 12, ceil(g.top));
        gw32(m + 16, (uint32_t)(ceil(g.top) - floor(g.bottom)));
        gw32(m + 20, (uint32_t)(ceil(g.right) - floor(g.left)));
        put_bearings(m + 24, g);
    }
    if (hdmx) CFRelease(hdmx);
    if (font) CFRelease(font);
    R32(c, known ? noErr : 1);
}

struct path_walk {
    int quadratic;
    uint32_t procs[4], data;
    int32_t result;
    int open;
    CGPoint start, last;
    uint32_t points;
};

static uint32_t walk_point(struct path_walk *w, int k, CGPoint p)
{
    uint32_t at = w->points + 8 * (uint32_t)k;
    put_float(at, p.x);
    put_float(at + 4, -p.y);
    return at;
}

static void walk_call(struct path_walk *w, int proc, int npoints, const CGPoint *pts)
{
    if (w->result || !w->procs[proc]) return;
    uint32_t args[4];
    int n = 0;
    for (int k = 0; k < npoints; ++k) args[n++] = walk_point(w, k, pts[k]);
    args[n++] = w->data;
    w->result = (int32_t)cpu_call(w->procs[proc], args, (unsigned)n);
}

static void walk_close(struct path_walk *w)
{
    if (!w->open) return;
    if (w->quadratic && (w->last.x != w->start.x || w->last.y != w->start.y)) {
        CGPoint pts[2] = {w->last, w->start};
        walk_call(w, 1, 2, pts);
    }
    walk_call(w, 3, 0, NULL);
    w->open = 0;
}

static void walk_element(void *info, const CGPathElement *e)
{
    struct path_walk *w = info;
    const CGPoint *p = e->points;
    switch (e->type) {
    case kCGPathElementMoveToPoint:
        walk_close(w);
        w->start = w->last = p[0];
        w->open = 1;
        if (w->quadratic) walk_call(w, 0, 0, NULL);
        else walk_call(w, 0, 1, p);
        break;
    case kCGPathElementAddLineToPoint:
        if (w->quadratic) {
            CGPoint pts[2] = {w->last, p[0]};
            walk_call(w, 1, 2, pts);
        } else {
            walk_call(w, 1, 1, p);
        }
        w->last = p[0];
        break;
    case kCGPathElementAddQuadCurveToPoint:
        if (w->quadratic) {
            CGPoint pts[3] = {w->last, p[0], p[1]};
            walk_call(w, 2, 3, pts);
        } else {
            CGPoint c1 = {w->last.x + 2.0 / 3 * (p[0].x - w->last.x), w->last.y + 2.0 / 3 * (p[0].y - w->last.y)};
            CGPoint c2 = {p[1].x + 2.0 / 3 * (p[0].x - p[1].x), p[1].y + 2.0 / 3 * (p[0].y - p[1].y)};
            CGPoint pts[3] = {c1, c2, p[1]};
            walk_call(w, 2, 3, pts);
        }
        w->last = p[1];
        break;
    case kCGPathElementAddCurveToPoint:
        if (w->quadratic) {
            CGPoint mid = {(3 * (p[0].x + p[1].x) - w->last.x - p[2].x) / 4, (3 * (p[0].y + p[1].y) - w->last.y - p[2].y) / 4};
            CGPoint pts[3] = {w->last, mid, p[2]};
            walk_call(w, 2, 3, pts);
        } else {
            walk_call(w, 2, 3, p);
        }
        w->last = p[2];
        break;
    case kCGPathElementCloseSubpath:
        walk_close(w);
        break;
    }
}

static void glyph_paths(struct gcall *c, int quadratic)
{
    if (!atsu_style_of(A(c, 0))) FAIL(c, kATSUInvalidStyleErr);
    CTFontRef font = style_font_ref(A(c, 0));
    CGGlyph g = (CGGlyph)A(c, 1);
    CGPathRef path = font ? CTFontCreatePathForGlyph(font, g, NULL) : NULL;
    struct path_walk w = {quadratic, {A(c, 2), A(c, 3), A(c, 4), A(c, 5)}, A(c, 6), 0, 0, {0, 0}, {0, 0}, gmalloc(24)};
    if (path) {
        CGPathApply(path, &w, walk_element);
        walk_close(&w);
        CGPathRelease(path);
    }
    gfree(w.points);
    if (font) CFRelease(font);
    if (A(c, 7)) gw32(A(c, 7), (uint32_t)w.result);
    R32(c, noErr);
}

BRIDGE(b_ATSUGlyphGetQuadraticPaths) { glyph_paths(c, 1); }
BRIDGE(b_ATSUGlyphGetCubicPaths) { glyph_paths(c, 0); }

struct contour {
    CGPoint *pts;
    uint8_t *off;
    uint32_t n, cap;
};

struct contours {
    struct contour *list;
    uint32_t n, cap;
    CGPoint last;
};

static void contour_add(struct contours *cs, CGPoint p, int off)
{
    if (!cs->n) return;
    struct contour *k = &cs->list[cs->n - 1];
    if (k->n == k->cap) {
        k->cap = k->cap ? k->cap * 2 : 16;
        k->pts = realloc(k->pts, k->cap * sizeof(*k->pts));
        k->off = realloc(k->off, k->cap);
    }
    k->pts[k->n] = p;
    k->off[k->n++] = (uint8_t)off;
}

static void contour_element(void *info, const CGPathElement *e)
{
    struct contours *cs = info;
    const CGPoint *p = e->points;
    switch (e->type) {
    case kCGPathElementMoveToPoint:
        if (cs->n == cs->cap) {
            cs->cap = cs->cap ? cs->cap * 2 : 8;
            cs->list = realloc(cs->list, cs->cap * sizeof(*cs->list));
        }
        cs->list[cs->n++] = (struct contour){0};
        contour_add(cs, p[0], 0);
        cs->last = p[0];
        break;
    case kCGPathElementAddLineToPoint:
        contour_add(cs, p[0], 0);
        cs->last = p[0];
        break;
    case kCGPathElementAddQuadCurveToPoint:
        contour_add(cs, p[0], 1);
        contour_add(cs, p[1], 0);
        cs->last = p[1];
        break;
    case kCGPathElementAddCurveToPoint:
        contour_add(cs, p[0], 1);
        contour_add(cs, p[1], 1);
        contour_add(cs, p[2], 0);
        cs->last = p[2];
        break;
    case kCGPathElementCloseSubpath:
        break;
    }
}

BRIDGE(b_ATSUGlyphGetCurvePaths)
{
    if (!atsu_style_of(A(c, 0))) FAIL(c, kATSUInvalidStyleErr);
    uint32_t io = A(c, 2), out = A(c, 3);
    if (!io) FAIL(c, paramErr);
    CTFontRef font = style_font_ref(A(c, 0));
    CGPathRef path = font ? CTFontCreatePathForGlyph(font, (CGGlyph)A(c, 1), NULL) : NULL;
    struct contours cs = {0};
    if (path) {
        CGPathApply(path, &cs, contour_element);
        CGPathRelease(path);
    }
    if (font) CFRelease(font);
    uint32_t size = 4;
    for (uint32_t k = 0; k < cs.n; ++k) {
        struct contour *ct = &cs.list[k];
        if (ct->n > 1 && ct->pts[ct->n - 1].x == ct->pts[0].x && ct->pts[ct->n - 1].y == ct->pts[0].y && !ct->off[ct->n - 1])
            --ct->n;
        size += 4 + 4 * ((ct->n + 31) / 32) + 8 * ct->n;
    }
    uint32_t room = gr32(io);
    if (out && room >= size) {
        uint32_t at = out;
        gw32(at, cs.n);
        at += 4;
        for (uint32_t k = 0; k < cs.n; ++k) {
            struct contour *ct = &cs.list[k];
            uint32_t words = (ct->n + 31) / 32;
            gw32(at, ct->n);
            at += 4;
            for (uint32_t w = 0; w < words; ++w) {
                uint32_t bits = 0;
                for (uint32_t b = 0; b < 32 && w * 32 + b < ct->n; ++b)
                    if (ct->off[w * 32 + b]) bits |= 0x80000000u >> b;
                gw32(at, bits);
                at += 4;
            }
            for (uint32_t i = 0; i < ct->n; ++i) {
                put_float(at, ct->pts[i].x);
                put_float(at + 4, -ct->pts[i].y);
                at += 8;
            }
        }
    }
    for (uint32_t k = 0; k < cs.n; ++k) {
        free(cs.list[k].pts);
        free(cs.list[k].off);
    }
    free(cs.list);
    gw32(io, size);
    R32(c, out && room < size ? (uint32_t)kATSUOutputBufferTooSmallErr : noErr);
}

static struct layout *L(uint32_t h) { return atsu_layout_of(h); }
static struct layout *L_any(uint32_t h) { return atsu_layout_any(h); }

BRIDGE(b_ATSUCreateAndCopyTextLayout)
{
    struct layout *from = L_any(A(c, 0));
    if (!from) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!A(c, 1)) FAIL(c, paramErr);
    uint32_t h = atsu_new_layout();
    struct layout *to = L_any(h);
    to->text = from->text;
    to->offset = from->offset;
    to->length = from->length;
    to->total = from->total;
    to->text_handle = from->text_handle;
    to->placed = from->placed;
    to->transient = from->transient;
    to->highlight_method = from->highlight_method;
    memcpy(to->unhighlight, from->unhighlight, sizeof(to->unhighlight));
    to->runs = calloc((size_t)from->run_count + 1, sizeof(*to->runs));
    if (from->run_count) memcpy(to->runs, from->runs, (size_t)from->run_count * sizeof(*to->runs));
    to->run_count = from->run_count;
    atsu_copy_attributes(&to->controls, &from->controls);
    to->lines = calloc((size_t)from->line_count + 1, sizeof(*to->lines));
    for (int k = 0; k < from->line_count; ++k) {
        to->lines[k].start = from->lines[k].start;
        atsu_copy_attributes(&to->lines[k].controls, &from->lines[k].controls);
    }
    to->line_count = from->line_count;
    to->breaks = calloc((size_t)from->break_count + 1, sizeof(*to->breaks));
    if (from->break_count) memcpy(to->breaks, from->breaks, (size_t)from->break_count * sizeof(*to->breaks));
    to->break_count = from->break_count;
    to->tabs = calloc((size_t)from->tab_count + 1, sizeof(*to->tabs));
    if (from->tab_count) memcpy(to->tabs, from->tabs, (size_t)from->tab_count * sizeof(*to->tabs));
    to->tab_count = from->tab_count;
    gw32(A(c, 1), h);
    R32(c, noErr);
}

BRIDGE(b_ATSUSetTextLayoutRefCon)
{
    struct layout *l = L_any(A(c, 0));
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    l->refcon = A(c, 1);
    R32(c, noErr);
}

BRIDGE(b_ATSUGetTextLayoutRefCon)
{
    struct layout *l = L_any(A(c, 0));
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!A(c, 1)) FAIL(c, paramErr);
    gw32(A(c, 1), l->refcon);
    R32(c, noErr);
}

BRIDGE(b_ATSUClearLayoutControls)
{
    struct layout *l = L_any(A(c, 0));
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    atsu_forget_laid(l);
    if (A(c, 1) != CLEAR_ALL && A(c, 1) && !A(c, 2)) FAIL(c, paramErr);
    remove_tags(&l->controls, A(c, 1), A(c, 2));
    R32(c, noErr);
}

BRIDGE(b_ATSUCopyLayoutControls)
{
    struct layout *from = L_any(A(c, 0)), *to = L_any(A(c, 1));
    if (!from || !to) FAIL(c, atsu_layout_error(A(c, from ? 1 : 0)));
    if (from != to) {
        atsu_clear_attributes(&to->controls);
        atsu_copy_attributes(&to->controls, &from->controls);
    }
    R32(c, noErr);
}

BRIDGE(b_ATSUGetAllLayoutControls)
{
    struct layout *l = L_any(A(c, 0));
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    attribute_infos(&l->controls, NULL, A(c, 1), A(c, 2), A(c, 3));
    R32(c, noErr);
}

static struct attributes *line_slot(struct layout *l, uint32_t start, int create)
{
    for (int k = 0; k < l->line_count; ++k)
        if (l->lines[k].start == start) return &l->lines[k].controls;
    if (!create) return NULL;
    l->lines = realloc(l->lines, ((size_t)l->line_count + 1) * sizeof(*l->lines));
    l->lines[l->line_count] = (struct line_controls){start, {NULL, 0}};
    return &l->lines[l->line_count++].controls;
}

static int line_start(const struct layout *l, uint32_t *start)
{
    uint32_t end;
    if (*start == TEXT_EDGE) *start = l->offset;
    if (*start < l->offset || *start > l->offset + l->length) return 0;
    atsu_line_around(l, *start, start, &end);
    return 1;
}

BRIDGE(b_ATSUSetLineControls)
{
    struct layout *l = L(A(c, 0));
    uint32_t start = A(c, 1);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    atsu_forget_laid(l);
    if (!line_start(l, &start)) FAIL(c, kATSUInvalidTextRangeErr);
    int32_t err = atsu_check_values(A(c, 2), A(c, 3), A(c, 4), A(c, 5), 1);
    if (!err && A(c, 2) && (!A(c, 3) || !A(c, 4) || !A(c, 5))) err = paramErr;
    if (err) FAIL(c, err);
    R32(c, (uint32_t)atsu_set_values(line_slot(l, start, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), 1));
}

BRIDGE(b_ATSUGetLineControl)
{
    struct layout *l = L(A(c, 0));
    uint32_t start = A(c, 1), tag = A(c, 2);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!line_start(l, &start)) FAIL(c, kATSUInvalidTextRangeErr);
    R32(c, (uint32_t)atsu_get_control(l, line_slot(l, start, 0), start, tag, A(c, 3), A(c, 4), A(c, 5)));
}

BRIDGE(b_ATSUGetAllLineControls)
{
    struct layout *l = L(A(c, 0));
    uint32_t start = A(c, 1);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!line_start(l, &start)) FAIL(c, kATSUInvalidTextRangeErr);
    attribute_infos(&l->controls, line_slot(l, start, 0), A(c, 2), A(c, 3), A(c, 4));
    R32(c, noErr);
}

BRIDGE(b_ATSUClearLineControls)
{
    struct layout *l = L(A(c, 0));
    uint32_t start = A(c, 1);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!line_start(l, &start)) FAIL(c, kATSUInvalidTextRangeErr);
    if (A(c, 2) != CLEAR_ALL && A(c, 2) && !A(c, 3)) FAIL(c, paramErr);
    struct attributes *a = line_slot(l, start, 0);
    if (a) remove_tags(a, A(c, 2), A(c, 3));
    R32(c, noErr);
}

BRIDGE(b_ATSUCopyLineControls)
{
    struct layout *from = L(A(c, 0)), *to = L(A(c, 2));
    uint32_t fs = A(c, 1), ts = A(c, 3);
    if (!from || !to) FAIL(c, atsu_layout_error(A(c, from ? 2 : 0)));
    if (!line_start(from, &fs) || !line_start(to, &ts)) FAIL(c, kATSUInvalidTextRangeErr);
    struct attributes copy = {NULL, 0};
    const struct attributes *a = line_slot(from, fs, 0);
    if (a) atsu_copy_attributes(&copy, a);
    struct attributes *dest = line_slot(to, ts, 1);
    atsu_clear_attributes(dest);
    *dest = copy;
    R32(c, noErr);
}

BRIDGE(b_ATSUGetRunStyle)
{
    struct layout *l = L(A(c, 0));
    uint32_t offset = A(c, 1);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (offset == TEXT_EDGE) offset = l->offset;
    if (offset < l->offset || offset > l->offset + l->length || !l->run_count) FAIL(c, kATSUInvalidTextRangeErr);
    uint32_t start = l->offset;
    for (int k = 0; k < l->run_count; ++k) {
        uint32_t length = l->runs[k].length == TEXT_EDGE ? l->offset + l->length - start : l->runs[k].length;
        if (offset < start + length || k == l->run_count - 1) {
            if (A(c, 2)) gw32(A(c, 2), l->runs[k].style);
            if (A(c, 3)) gw32(A(c, 3), start);
            if (A(c, 4)) gw32(A(c, 4), length);
            FAIL(c, noErr);
        }
        start += length;
    }
    R32(c, (uint32_t)kATSUInvalidTextRangeErr);
}

BRIDGE(b_ATSUGetTextLocation)
{
    struct layout *l = L(A(c, 0));
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (A(c, 1)) gw32(A(c, 1), l->text_handle ? l->text_handle : l->text);
    if (A(c, 2)) gw8(A(c, 2), l->text_handle != 0);
    if (A(c, 3)) gw32(A(c, 3), l->offset);
    if (A(c, 4)) gw32(A(c, 4), l->length);
    if (A(c, 5)) gw32(A(c, 5), l->total);
    R32(c, noErr);
}

static void shift_breaks(struct layout *l, uint32_t at, int32_t delta, uint32_t removed_end)
{
    int n = 0;
    for (int k = 0; k < l->break_count; ++k) {
        uint32_t b = l->breaks[k];
        if (delta < 0 && b > at && b <= removed_end) continue;
        if (b > at) b = (uint32_t)((int64_t)b + delta);
        l->breaks[n++] = b;
    }
    l->break_count = n;
    for (int k = 0; k < l->line_count; ++k)
        if (l->lines[k].start > at) l->lines[k].start = (uint32_t)((int64_t)l->lines[k].start + delta);
}

BRIDGE(b_ATSUTextInserted)
{
    struct layout *l = L(A(c, 0));
    uint32_t at = A(c, 1), n = A(c, 2);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    atsu_forget_laid(l);
    if (at == TEXT_EDGE) at = l->offset;
    if (at < l->offset || at > l->offset + l->length) FAIL(c, kATSUInvalidTextRangeErr);
    uint32_t start = l->offset;
    int done = 0;
    for (int k = 0; k < l->run_count && !done; ++k) {
        if (l->runs[k].length == TEXT_EDGE) break;
        if (at < start + l->runs[k].length || (at == start + l->runs[k].length && k == l->run_count - 1) ||
            (at == start && k == 0)) {
            l->runs[k].length += n;
            done = 1;
        }
        start += l->runs[k].length;
    }
    l->length += n;
    l->total += n;
    shift_breaks(l, at, (int32_t)n, at);
    R32(c, noErr);
}

BRIDGE(b_ATSUTextDeleted)
{
    struct layout *l = L(A(c, 0));
    uint32_t at = A(c, 1), n = A(c, 2);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    atsu_forget_laid(l);
    if (at == TEXT_EDGE) at = l->offset;
    if (n == TEXT_EDGE) n = l->offset + l->length > at ? l->offset + l->length - at : 0;
    if (at < l->offset || at + n > l->offset + l->length) FAIL(c, kATSUInvalidTextRangeErr);
    uint32_t start = l->offset, end = at + n;
    int keep = 0;
    for (int k = 0; k < l->run_count; ++k) {
        if (l->runs[k].length == TEXT_EDGE) {
            l->runs[keep++] = l->runs[k];
            continue;
        }
        uint32_t rs = start, re = start + l->runs[k].length;
        uint32_t lo = rs > at ? rs : at, hi = re < end ? re : end;
        if (hi > lo) l->runs[k].length -= hi - lo;
        start = re;
        if (l->runs[k].length || l->run_count == 1) l->runs[keep++] = l->runs[k];
    }
    if (!keep && l->run_count) l->runs[keep++] = (struct run){0, l->runs[0].style};
    l->run_count = keep;
    l->length -= n;
    l->total = l->total >= n ? l->total - n : 0;
    shift_breaks(l, at, -(int32_t)n, end);
    R32(c, noErr);
}

BRIDGE(b_ATSUTextMoved)
{
    struct layout *l = L(A(c, 0));
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!A(c, 1)) FAIL(c, paramErr);
    l->text = A(c, 1);
    l->text_handle = 0;
    R32(c, noErr);
}

BRIDGE(b_ATSUClearLayoutCache)
{
    struct layout *l = L(A(c, 0));
    if (l) atsu_forget_laid(l);
    R32(c, l ? noErr : (uint32_t)atsu_layout_error(A(c, 0)));
}

BRIDGE(b_ATSUSetTabArray)
{
    struct layout *l = L_any(A(c, 0));
    uint32_t tabs = A(c, 1), n = A(c, 2);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (n && !tabs) FAIL(c, paramErr);
    free(l->tabs);
    l->tabs = calloc(n + 1, sizeof(*l->tabs));
    for (uint32_t k = 0; k < n; ++k) l->tabs[k] = (struct tab){(int32_t)gr32(tabs + 6 * k), gr16(tabs + 6 * k + 4)};
    l->tab_count = (int)n;
    R32(c, noErr);
}

BRIDGE(b_ATSUGetTabArray)
{
    struct layout *l = L_any(A(c, 0));
    uint32_t max = A(c, 1), tabs = A(c, 2);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    for (uint32_t k = 0; tabs && k < max && k < (uint32_t)l->tab_count; ++k) {
        gw32(tabs + 6 * k, (uint32_t)l->tabs[k].position);
        gw16(tabs + 6 * k + 4, l->tabs[k].type);
    }
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)l->tab_count);
    R32(c, noErr);
}

BRIDGE(b_ATSUSetHighlightingMethod)
{
    struct layout *l = L_any(A(c, 0));
    uint32_t method = A(c, 1), data = A(c, 2);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (method > kRedrawHighlighting || (method == kRedrawHighlighting && !data)) FAIL(c, paramErr);
    l->highlight_method = method;
    memset(l->unhighlight, 0, sizeof(l->unhighlight));
    if (data) memcpy(l->unhighlight, g2h(data), sizeof(l->unhighlight));
    R32(c, noErr);
}

static void insert_break(struct layout *l, uint32_t at)
{
    for (int k = 0; k < l->break_count; ++k)
        if (l->breaks[k] == at) return;
    l->breaks = realloc(l->breaks, ((size_t)l->break_count + 1) * sizeof(*l->breaks));
    int k = l->break_count++;
    while (k > 0 && l->breaks[k - 1] > at) {
        l->breaks[k] = l->breaks[k - 1];
        --k;
    }
    l->breaks[k] = at;
}

static void clear_breaks(struct layout *l, uint32_t from, uint32_t to)
{
    int n = 0;
    for (int k = 0; k < l->break_count; ++k)
        if (l->breaks[k] <= from || l->breaks[k] > to) l->breaks[n++] = l->breaks[k];
    l->break_count = n;
}

static uint32_t line_end(const struct layout *l, uint32_t start)
{
    uint32_t end = l->offset + l->length;
    for (int k = 0; k < l->break_count; ++k)
        if (l->breaks[k] > start && l->breaks[k] < end) end = l->breaks[k];
    return end;
}

static int hard_break(UniChar ch) { return ch == '\r' || ch == '\n' || ch == 0x0c || ch == 0x2028 || ch == 0x2029; }

static int32_t break_line(struct layout *l, uint32_t start, uint32_t width, uint32_t *out)
{
    uint32_t end = l->offset + l->length;
    if (width == kATSUUseLineControlWidth) {
        uint32_t w = 0;
        const struct attributes *line = atsu_line_controls(l, start);
        if (!(line && atsu_attribute_u32(line, kATSULineWidthTag, &w)) && !atsu_attribute_u32(&l->controls, kATSULineWidthTag, &w))
            w = 0;
        width = w;
    }
    *out = start;
    if (start >= end) return noErr;
    const UniChar *text = g2h(atsu_layout_text(l));
    for (uint32_t i = start; i < end; ++i) {
        if (!hard_break(text[i])) continue;
        uint32_t after = i + 1 + (text[i] == '\r' && i + 1 < end && text[i + 1] == '\n');
        end = after;
        break;
    }
    if ((int32_t)width <= 0) return noErr;
    static const CGFloat black[4] = {0, 0, 0, 1};
    CTLineRef line = atsu_make_line_with(l, start, end - start, black, 0);
    if (!line) return noErr;
    double limit = atsu_fixed_value(width);
    double full = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
    double trailing = CTLineGetTrailingWhitespaceWidth(line);
    CFRelease(line);
    if (full - trailing <= limit) {
        *out = end;
        return noErr;
    }
    CFStringRef string = CFStringCreateWithCharacters(NULL, text + start, end - start);
    CFMutableAttributedStringRef as = CFAttributedStringCreateMutable(NULL, 0);
    CFAttributedStringReplaceString(as, CFRangeMake(0, 0), string);
    CFRelease(string);
    for (uint32_t i = 0; i < end - start;) {
        uint32_t style = atsu_style_at(l, start + i), j = i + 1;
        while (j < end - start && atsu_style_at(l, start + j) == style) ++j;
        CFDictionaryRef a = atsu_run_attributes(style, black, NULL);
        CFAttributedStringSetAttributes(as, CFRangeMake(i, j - i), a, true);
        CFRelease(a);
        i = j;
    }
    CTTypesetterRef ts = CTTypesetterCreateWithAttributedString(as);
    CFRelease(as);
    CFIndex fit = ts ? CTTypesetterSuggestLineBreak(ts, 0, limit) : 0;
    CFIndex clipped = ts ? CTTypesetterSuggestClusterBreak(ts, 0, limit) : 0;
    if (ts) CFRelease(ts);
    if (fit <= 0) fit = 1;
    *out = start + (uint32_t)fit;
    int in_word = fit == clipped && *out < end && text[*out - 1] != ' ' && text[*out] != ' ' && text[*out - 1] != '-';
    if (in_word) {
        CFStringRef whole = CFStringCreateWithCharacters(NULL, text + start, end - start);
        CFStringTokenizerRef tok = CFStringTokenizerCreate(NULL, whole, CFRangeMake(0, CFStringGetLength(whole)),
                                                           kCFStringTokenizerUnitLineBreak, NULL);
        CFStringTokenizerGoToTokenAtIndex(tok, fit - 1);
        CFRange r = CFStringTokenizerGetCurrentTokenRange(tok);
        in_word = r.location != kCFNotFound && r.location < fit && r.location + r.length > fit;
        CFRelease(tok);
        CFRelease(whole);
    }
    return in_word ? kATSULineBreakInWord : noErr;
}

BRIDGE(b_ATSUBreakLine)
{
    struct layout *l = L(A(c, 0));
    uint32_t start = A(c, 1), out = 0;
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!line_start(l, &start)) FAIL(c, kATSUInvalidTextRangeErr);
    if (!atsu_layout_text(l) && l->length) FAIL(c, kATSUInvalidTextRangeErr);
    int32_t err = break_line(l, start, A(c, 2), &out);
    if ((uint8_t)A(c, 3) && out > start) {
        clear_breaks(l, start, out);
        if (out < l->offset + l->length) insert_break(l, out);
    }
    if (A(c, 4)) gw32(A(c, 4), out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ATSUBatchBreakLines)
{
    struct layout *l = L(A(c, 0));
    uint32_t start = A(c, 1), n = A(c, 2);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!line_start(l, &start)) FAIL(c, kATSUInvalidTextRangeErr);
    if (n == TEXT_EDGE) n = l->offset + l->length - start;
    if (start + n > l->offset + l->length || (!atsu_layout_text(l) && n)) FAIL(c, kATSUInvalidTextRangeErr);
    uint32_t end = start + n, count = 0, at = start;
    clear_breaks(l, start, end);
    while (at < end) {
        uint32_t next = at;
        break_line(l, at, A(c, 3), &next);
        if (next <= at) break;
        if (next >= end) break;
        insert_break(l, next);
        ++count;
        at = next;
    }
    if (A(c, 4)) gw32(A(c, 4), count);
    R32(c, noErr);
}

BRIDGE(b_ATSUSetSoftLineBreak)
{
    struct layout *l = L(A(c, 0));
    uint32_t at = A(c, 1);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (at <= l->offset || at > l->offset + l->length) FAIL(c, kATSUInvalidTextRangeErr);
    insert_break(l, at);
    R32(c, noErr);
}

static int32_t break_range(const struct layout *l, uint32_t *start, uint32_t *n)
{
    if (*start == TEXT_EDGE) *start = l->offset;
    if (*n == TEXT_EDGE) *n = l->offset + l->length >= *start ? l->offset + l->length - *start : 0;
    return *start < l->offset || *start + *n > l->offset + l->length ? kATSUInvalidTextRangeErr : noErr;
}

BRIDGE(b_ATSUGetSoftLineBreaks)
{
    struct layout *l = L(A(c, 0));
    uint32_t start = A(c, 1), n = A(c, 2), max = A(c, 3), out = A(c, 4), count = 0;
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    int32_t err = break_range(l, &start, &n);
    if (err) FAIL(c, err);
    for (int k = 0; k < l->break_count; ++k) {
        if (l->breaks[k] <= start || l->breaks[k] > start + n) continue;
        if (out && count < max) gw32(out + 4 * count, l->breaks[k]);
        ++count;
    }
    if (A(c, 5)) gw32(A(c, 5), count);
    R32(c, noErr);
}

BRIDGE(b_ATSUClearSoftLineBreaks)
{
    struct layout *l = L(A(c, 0));
    uint32_t start = A(c, 1), n = A(c, 2);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    int32_t err = break_range(l, &start, &n);
    if (err) FAIL(c, err);
    clear_breaks(l, start, start + n);
    R32(c, noErr);
}

static CFStringRef layout_string(const struct layout *l)
{
    return CFStringCreateWithCharacters(NULL, l->length ? g2h(atsu_layout_text(l) + 2 * l->offset) : NULL, l->length);
}

static uint32_t next_position(const struct layout *l, uint32_t offset, uint32_t type, int forward)
{
    uint32_t lo = l->offset, hi = l->offset + l->length;
    if (forward ? offset >= hi : offset <= lo) return offset;
    CFStringRef s = layout_string(l);
    CFIndex i = (CFIndex)(offset - lo), out = i;
    if (type == kATSUByWord) {
        CFStringTokenizerRef tok = CFStringTokenizerCreate(NULL, s, CFRangeMake(0, CFStringGetLength(s)),
                                                           kCFStringTokenizerUnitWordBoundary, NULL);
        if (forward) {
            CFStringTokenizerGoToTokenAtIndex(tok, i);
            CFRange r = CFStringTokenizerGetCurrentTokenRange(tok);
            out = r.location == kCFNotFound ? CFStringGetLength(s) : r.location + r.length;
        } else {
            CFStringTokenizerGoToTokenAtIndex(tok, i - 1);
            CFRange r = CFStringTokenizerGetCurrentTokenRange(tok);
            out = r.location == kCFNotFound ? 0 : r.location;
        }
        CFRelease(tok);
    } else if (type == kATSUByCharacter) {
        UniChar ch = CFStringGetCharacterAtIndex(s, forward ? i : i - 1);
        int pair = forward ? CFStringIsSurrogateHighCharacter(ch) && i + 1 < CFStringGetLength(s)
                           : CFStringIsSurrogateLowCharacter(ch) && i - 1 > 0;
        out = forward ? i + 1 + pair : i - 1 - pair;
    } else {
        CFRange r = CFStringGetRangeOfComposedCharactersAtIndex(s, forward ? i : i - 1);
        out = forward ? r.location + r.length : r.location;
    }
    CFRelease(s);
    return lo + (uint32_t)out;
}

static void cursor(struct gcall *c, int forward)
{
    struct layout *l = L(A(c, 0));
    uint32_t offset = A(c, 1), type = A(c, 2) & 0xffff;
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (offset < l->offset || offset > l->offset + l->length) FAIL(c, kATSUInvalidTextRangeErr);
    if (type > kATSUByCharacterCluster) FAIL(c, paramErr);
    if (!A(c, 3)) FAIL(c, paramErr);
    gw32(A(c, 3), next_position(l, offset, type, forward));
    R32(c, noErr);
}

BRIDGE(b_ATSUNextCursorPosition) { cursor(c, 1); }
BRIDGE(b_ATSUPreviousCursorPosition) { cursor(c, 0); }
BRIDGE(b_ATSURightwardCursorPosition) { cursor(c, 1); }
BRIDGE(b_ATSULeftwardCursorPosition) { cursor(c, 0); }

static const CGFloat black4[4] = {0, 0, 0, 1};

static int32_t position_to_offset(struct gcall *c, uint32_t type, uint32_t primary, uint32_t leading, uint32_t secondary)
{
    struct layout *l = L(A(c, 0));
    if (!l) return atsu_layout_error(A(c, 0));
    if (!primary) return paramErr;
    uint32_t start = gr32(primary), end;
    if (!line_start(l, &start)) return kATSUInvalidTextRangeErr;
    atsu_line_around(l, start, &start, &end);
    CTLineRef line = atsu_make_line(l, start, end - start, black4);
    if (!line) return paramErr;
    struct placement p;
    atsu_place(l, start, line, &p);
    double x = atsu_fixed_value(A(c, 1)) - p.flush, width = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
    uint32_t offset = x < 0 ? start : end, other = offset;
    int before = x < 0;
    if (x >= 0 && x < width) {
        CFIndex near = CTLineGetStringIndexForPosition(line, CGPointMake(x, 0));
        for (int back = 0; back < 2; ++back) {
            uint32_t at = start + (uint32_t)near - (uint32_t)back;
            if (near < back || at >= end) continue;
            uint32_t a = next_position(l, at + 1, type, 0), b = next_position(l, a, type, 1);
            if (a < start) a = start;
            if (b > end) b = end;
            double xa = atsu_offset_x(l, start, line, a), xb = atsu_offset_x(l, start, line, b);
            if (x < (xa < xb ? xa : xb) || x > (xa < xb ? xb : xa)) continue;
            before = fabs(x - xa) <= fabs(xb - x);
            offset = before ? a : b;
            other = before ? b : a;
            break;
        }
    }
    CFRelease(line);
    gw32(primary, offset);
    if (leading) gw8(leading, (uint8_t)before);
    if (secondary) gw32(secondary, other);
    return noErr;
}

BRIDGE(b_ATSUPositionToOffset) { R32(c, (uint32_t)position_to_offset(c, kATSUByCharacter, A(c, 3), A(c, 4), A(c, 5))); }

BRIDGE(b_ATSUPositionToCursorOffset)
{
    uint32_t type = A(c, 3) & 0xffff;
    if (type > kATSUByCharacterCluster) FAIL(c, paramErr);
    R32(c, (uint32_t)position_to_offset(c, type, A(c, 4), A(c, 5), A(c, 6)));
}

BRIDGE(b_ATSUOffsetToCursorPosition)
{
    struct layout *l = L(A(c, 0));
    uint32_t offset = A(c, 1), type = A(c, 3) & 0xffff;
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (offset < l->offset || offset > l->offset + l->length) FAIL(c, kATSUInvalidTextRangeErr);
    if (type > kATSUByCharacterCluster) FAIL(c, paramErr);
    if (A(c, 4)) atsu_caret(l, offset, A(c, 4));
    if (A(c, 5)) atsu_caret(l, offset, A(c, 5));
    if (A(c, 6)) gw8(A(c, 6), 0);
    R32(c, noErr);
}

static CGContextRef layout_context(const struct layout *l)
{
    uint32_t context = 0;
    atsu_attribute_u32(&l->controls, kATSUCGContextTag, &context);
    CGContextRef g = context ? (CGContextRef)s32_cf_from_guest(context) : NULL;
    return g && CFGetTypeID(g) == CGContextGetTypeID() ? g : NULL;
}

static void mark_rect(const struct layout *l, const int16_t r[4], int verb, double oy)
{
    if (r[2] <= r[0] || r[3] <= r[1]) return;
    CGContextRef g = layout_context(l);
    if (!g) {
        qd_do_rect(verb, r);
        return;
    }
    CGRect box = CGRectMake(r[1], 2 * oy - r[2], r[3] - r[1], r[2] - r[0]);
    CGContextSaveGState(g);
    if (verb == VERB_FRAME) {
        CGContextSetRGBStrokeColor(g, 0, 0, 0, 1);
        CGContextStrokeRectWithWidth(g, CGRectInset(box, 0.5, 0.5), 1);
    } else {
        CGContextSetBlendMode(g, kCGBlendModeDifference);
        CGContextSetRGBFillColor(g, 1, 1, 1, 1);
        CGContextFillRect(g, box);
    }
    CGContextRestoreGState(g);
}

static void highlight(struct gcall *c, int verb)
{
    struct layout *l = L(A(c, 0));
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    int16_t r[4];
    double ox, oy;
    int32_t err = atsu_text_box(l, A(c, 1), A(c, 2), A(c, 3), A(c, 4), r, &ox, &oy);
    if (!err) mark_rect(l, r, verb, oy);
    R32(c, (uint32_t)err);
}

static void draw_again(struct gcall *c)
{
    uint32_t fn = bridge_lookup("_ATSUDrawText");
    uint32_t args[5] = {A(c, 0), A(c, 3), A(c, 4), A(c, 1), A(c, 2)};
    if (fn) cpu_call(fn, args, 5);
}

static void fill_box(const struct layout *l, const int16_t r[4], double oy, const float rgba[4])
{
    if (r[2] <= r[0] || r[3] <= r[1]) return;
    CGContextRef g = layout_context(l);
    if (g) {
        CGContextSaveGState(g);
        CGContextSetRGBFillColor(g, rgba[0], rgba[1], rgba[2], rgba[3]);
        CGContextFillRect(g, CGRectMake(r[1], 2 * oy - r[2], r[3] - r[1], r[2] - r[0]));
        CGContextRestoreGState(g);
        return;
    }
    struct qt_pixels px;
    uint32_t port = qt_current_port();
    if (!qt_port_pixels(port, &px)) return;
    int width = r[3] - r[1], height = r[2] - r[0];
    uint8_t *buffer = malloc((size_t)width * (size_t)height * 4);
    for (int k = 0; k < width * height; ++k)
        for (int ch = 0; ch < 4; ++ch) buffer[4 * k + ch] = (uint8_t)lround(rgba[ch] * 255 * (ch == 3 ? 1 : rgba[3]));
    qt_port_composite(port, buffer, width, height, width * 4, r[1], r[0], QT_COMPOSITE_OVER);
    free(buffer);
}

BRIDGE(b_ATSUHighlightText)
{
    struct layout *l = L(A(c, 0));
    if (!l || l->highlight_method != kRedrawHighlighting) {
        highlight(c, VERB_INVERT);
        return;
    }
    int16_t r[4];
    double ox, oy;
    int32_t err = atsu_text_box(l, A(c, 1), A(c, 2), A(c, 3), A(c, 4), r, &ox, &oy);
    if (err) FAIL(c, err);
    uint16_t rgb[3];
    qd_hilite_rgb(rgb);
    fill_box(l, r, oy, (float[4]){rgb[0] / 65535.0f, rgb[1] / 65535.0f, rgb[2] / 65535.0f, 1});
    draw_again(c);
    R32(c, noErr);
}

BRIDGE(b_ATSUHighlightInactiveText) { highlight(c, VERB_FRAME); }

BRIDGE(b_ATSUUnhighlightText)
{
    struct layout *l = L(A(c, 0));
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (l->highlight_method == kInvertHighlighting) {
        highlight(c, VERB_INVERT);
        return;
    }
    int16_t r[4];
    double ox, oy;
    int32_t err = atsu_text_box(l, A(c, 1), A(c, 2), A(c, 3), A(c, 4), r, &ox, &oy);
    if (err) FAIL(c, err);
    uint32_t kind, w[5];
    memcpy(w, l->unhighlight, 20);
    kind = w[0];
    int redraw = 1;
    if (kind == kATSUBackgroundCallback && w[1]) {
        uint32_t trap = gcalloc(1, 32);
        int32_t pts[8] = {r[1], r[0], r[3], r[0], r[3], r[2], r[1], r[2]};
        for (int k = 0; k < 8; ++k) gw32(trap + 4 * (uint32_t)k, (uint32_t)(pts[k] << 16));
        uint32_t start = A(c, 3) == TEXT_EDGE ? l->offset : A(c, 3);
        uint32_t args[5] = {A(c, 0), start, A(c, 4), trap, 1};
        redraw = (uint8_t)cpu_call(w[1], args, 5) != 0;
        gfree(trap);
    } else {
        float rgba[4];
        memcpy(rgba, &w[1], 16);
        fill_box(l, r, oy, rgba);
    }
    if (redraw) draw_again(c);
    R32(c, noErr);
}

static struct laid_line *lay_line(struct layout *l, uint32_t start, uint32_t end);
static double laid_x(const struct laid_line *line, uint32_t offset);

BRIDGE(b_ATSUGetGlyphBounds)
{
    struct layout *l = L(A(c, 0));
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    uint32_t start, count;
    int32_t err = atsu_line_range(l, A(c, 3), A(c, 4), &start, &count);
    if (err) FAIL(c, err);
    double ox = A(c, 1) == TEXT_EDGE ? 0 : atsu_fixed_value(A(c, 1)), oy = A(c, 2) == TEXT_EDGE ? 0 : atsu_fixed_value(A(c, 2));
    if (A(c, 1) == TEXT_EDGE && A(c, 2) == TEXT_EDGE) atsu_pen_origin(A(c, 1), A(c, 2), &ox, &oy);
    uint32_t ls, le;
    atsu_line_around(l, start, &ls, &le);
    CTLineRef line = atsu_make_line(l, ls, le - ls, black4);
    double a = 0, b = 0, ascent = 0, descent = 0;
    if (line) {
        atsu_line_metrics(l, ls, line, &ascent, &descent);
        struct placement p;
        atsu_place(l, ls, line, &p);
        a = p.flush + atsu_offset_x(l, ls, line, start);
        b = p.flush + atsu_offset_x(l, ls, line, start + count < le ? start + count : le);
        CFRelease(line);
        struct laid_line *laid = lay_line(l, ls, le);
        if (laid && laid->changed) {
            a = p.flush + laid_x(laid, start);
            b = p.flush + laid_x(laid, start + count);
        }
    }
    int device = A(c, 5) != kATSUseFractionalOrigins;
    double left = ox + a, right = ox + b, top = oy - ascent, bottom = oy + descent;
    if (device) {
        left = round(left);
        right = round(right);
        top = round(top);
        bottom = round(bottom);
    }
    uint32_t out = A(c, 7);
    if (out && A(c, 6) >= 1) {
        double pts[8] = {left, top, right, top, right, bottom, left, bottom};
        for (int k = 0; k < 8; ++k) gw32(out + 4 * (uint32_t)k, atsu_to_fixed(pts[k]));
    }
    if (A(c, 8)) gw32(A(c, 8), 1);
    R32(c, noErr);
}

static int line_glyphs(const struct layout *l, uint32_t start, uint32_t count, struct glyph_record **out, double *width)
{
    *out = NULL;
    *width = 0;
    CTLineRef line = atsu_make_line(l, start, count, black4);
    if (!line) return 0;
    *width = CTLineGetTypographicBounds(line, NULL, NULL, NULL);
    CFArrayRef runs = CTLineGetGlyphRuns(line);
    CFIndex total = CTLineGetGlyphCount(line);
    struct glyph_record *list = calloc((size_t)total + 1, sizeof(*list));
    int n = 0;
    for (CFIndex r = 0; r < CFArrayGetCount(runs); ++r) {
        CTRunRef run = CFArrayGetValueAtIndex(runs, r);
        CFIndex g = CTRunGetGlyphCount(run);
        CGGlyph *glyphs = calloc((size_t)g + 1, sizeof(*glyphs));
        CGPoint *pos = calloc((size_t)g + 1, sizeof(*pos));
        CFIndex *idx = calloc((size_t)g + 1, sizeof(*idx));
        CTRunGetGlyphs(run, CFRangeMake(0, 0), glyphs);
        CTRunGetPositions(run, CFRangeMake(0, 0), pos);
        CTRunGetStringIndices(run, CFRangeMake(0, 0), idx);
        int backwards = (CTRunGetStatus(run) & kCTRunStatusRightToLeft) != 0;
        for (CFIndex k = 0; k < g && n < total; ++k) {
            uint32_t offset = start + (uint32_t)idx[k];
            UniChar ch = offset < l->offset + l->length ? gr16(atsu_layout_text(l) + 2 * offset) : 0;
            uint32_t direct = (ch & 0xfc00) == 0xd800 ? 4 : 2;
            if (backwards) direct |= 0x800;
            else direct |= ch == ' ' || ch == '\t' || ch == 0xa0 ? kATSGlyphInfoIsWhiteSpace : 0x8000000;
            list[n++] = (struct glyph_record){glyphs[k], 0, offset, atsu_style_at(l, offset), pos[k].x, -pos[k].y, direct};
        }
        free(glyphs);
        free(pos);
        free(idx);
    }
    CFRelease(line);
    *out = list;
    return n;
}

static void note_others(const struct layout *l, uint32_t start, uint32_t count)
{
    CTLineRef line = atsu_make_line(l, start, count, black4);
    CFArrayRef runs = line ? CTLineGetGlyphRuns(line) : NULL;
    for (CFIndex r = 0; runs && r < CFArrayGetCount(runs); ++r) {
        CTRunRef run = CFArrayGetValueAtIndex(runs, r);
        CFIndex n = CTRunGetGlyphCount(run), first = 0;
        CGGlyph glyphs[OTHERS];
        if (n > OTHERS) n = OTHERS;
        CTRunGetGlyphs(run, CFRangeMake(0, n), glyphs);
        if (n) CTRunGetStringIndices(run, CFRangeMake(0, 1), &first);
        uint32_t style = atsu_style_at(l, start + (uint32_t)first);
        CTFontRef used = CFDictionaryGetValue(CTRunGetAttributes(run), kCTFontAttributeName), wanted = style_font_ref(style);
        int same = same_font(used, wanted);
        for (CFIndex k = 0; k < n; ++k) note_other(style, glyphs[k], same ? NULL : used);
        if (wanted) CFRelease(wanted);
    }
    if (line) CFRelease(line);
}

void atsu_forget_laid(struct layout *l)
{
    while (l->laid) {
        struct laid_line *old = l->laid;
        l->laid = old->next;
        free(old->glyphs);
        free(old);
    }
}

/* What a layout callback may ask about while it runs */
static __thread struct {
    uint32_t ref, records, advances, baselines, others[2];
    int count;
} callback;

static void show_records(struct laid_line *line, uint32_t operation)
{
    for (int k = 0; k <= line->count; ++k) {
        uint32_t e = callback.records + 14 * (uint32_t)k;
        const struct glyph_record *g = &line->glyphs[k];
        uint32_t flags = kATSGlyphInfoTerminatorGlyph;
        if (k < line->count) flags = operation == kATSULayoutOperationMorph ? g->direct & ~0x8000000u : g->direct;
        if (!k && line->count && operation == kATSULayoutOperationPostLayoutAdjustment) flags |= 0x400;
        gw16(e, k < line->count ? g->glyph : 0xFFFF);
        gw32(e + 2, flags);
        gw32(e + 6, 2 * ((k < line->count ? g->offset : line->end - (line->end > line->start)) - line->start));
        double x = operation != kATSULayoutOperationPostLayoutAdjustment ? 0 : k < line->count ? g->x : line->width;
        gw32(e + 10, atsu_to_fixed(x));
    }
}

static void take_records(struct laid_line *line, uint32_t operation)
{
    double shift = 0;
    for (int k = 0; k <= line->count; ++k) {
        uint32_t e = callback.records + 14 * (uint32_t)k;
        struct glyph_record *g = &line->glyphs[k];
        if (k < line->count && gr16(e) != g->glyph) g->glyph = gr16(e), line->changed = 1;
        if (operation == kATSULayoutOperationPostLayoutAdjustment) {
            double was = k < line->count ? g->x : line->width, now = atsu_fixed_value(gr32(e + 10));
            if (atsu_to_fixed(was) == gr32(e + 10)) now = was;
            now += shift;
            if (now != was) line->changed = 1;
            if (k < line->count) g->x = now;
            else line->width = now;
        }
        if (k == line->count) break;
        if (callback.advances) shift += atsu_fixed_value(gr32(callback.advances + 4 * (uint32_t)k));
        double up = callback.baselines ? atsu_fixed_value(gr32(callback.baselines + 4 * (uint32_t)k)) : 0;
        if (up != 0) g->y -= up, line->changed = 1;
    }
}

/* The steps come in the order 10.7 has them, and each line goes through them once. */
static struct laid_line *lay_line(struct layout *l, uint32_t start, uint32_t end)
{
    static const uint32_t steps[] = {kATSULayoutOperationMorph, kATSULayoutOperationKerningAdjustment, kATSULayoutOperationTrackingAdjustment,
        kATSULayoutOperationBaselineAdjustment, kATSULayoutOperationJustification, kATSULayoutOperationPostLayoutAdjustment};
    struct attribute *a = atsu_find_attribute(&l->controls, kATSULayoutOperationOverrideTag);
    if (!a || a->size != 8 || callback.ref) return NULL;
    uint32_t which, function;
    memcpy(&which, a->value, 4);
    memcpy(&function, a->value + 4, 4);
    if (!which || !function) return NULL;
    for (struct laid_line *line = l->laid; line; line = line->next) {
        if (line->start == start && line->end == end) return line;
    }
    struct laid_line *line = calloc(1, sizeof(*line));
    line->start = start;
    line->end = end;
    line->count = line_glyphs(l, start, end - start, &line->glyphs, &line->width);
    if (!line->glyphs) line->glyphs = calloc(1, sizeof(*line->glyphs));
    uint32_t status = gcalloc(1, 4), refcon = l->refcon;
    for (size_t k = 0; k < sizeof(steps) / sizeof(steps[0]); ++k) {
        if (!(which & steps[k])) continue;
        callback.count = line->count + 1;
        callback.records = gcalloc((size_t)callback.count, 14);
        callback.ref = callback.records;
        callback.advances = callback.baselines = callback.others[0] = callback.others[1] = 0;
        show_records(line, steps[k]);
        const uint32_t args[5] = {steps[k], callback.ref, refcon, 0, status};
        cpu_call(function, args, 5);
        take_records(line, steps[k]);
        gfree(callback.records);
        gfree(callback.advances);
        gfree(callback.baselines);
        gfree(callback.others[0]);
        gfree(callback.others[1]);
        callback.ref = 0;
    }
    gfree(status);
    line->next = l->laid;
    l->laid = line;
    return line;
}

static double laid_x(const struct laid_line *line, uint32_t offset)
{
    const struct glyph_record *found = NULL;
    for (int k = 0; k < line->count; ++k) {
        const struct glyph_record *g = &line->glyphs[k];
        if (g->offset >= offset && (!found || g->offset < found->offset)) found = g;
    }
    return found ? found->x : line->width;
}

static void put_glyph(uint32_t e, const struct glyph_record *g, double next)
{
    gw16(e, g->glyph);
    gw16(e + 2, 0);
    gw32(e + 4, g->flags);
    gw32(e + 8, g->offset);
    gw32(e + 12, g->style);
    put_float(e + 16, g->y);
    put_float(e + 20, g->x);
    gw16(e + 24, (uint16_t)(int16_t)lround(g->x));
    gw16(e + 26, (uint16_t)(int16_t)lround(next));
}

/* The glyphs that a layout callback changed, placed from the line's start as p says; 0 when there are none */
uint32_t atsu_changed_glyphs(uint32_t handle, uint32_t start, uint32_t count, struct placement *p)
{
    struct layout *l = L(handle);
    uint32_t from, to;
    atsu_line_around(l, start, &from, &to);
    struct laid_line *line = lay_line(l, from, to);
    CTLineRef unchanged = line && line->changed ? atsu_make_line(l, from, to - from, black4) : NULL;
    if (!unchanged) return 0;
    atsu_place(l, from, unchanged, p);
    CFRelease(unchanged);
    uint32_t array = gcalloc(1, 8 + 28 * (size_t)(line->count + 1)), n = 0;
    for (int k = 0; k < line->count; ++k) {
        const struct glyph_record *g = &line->glyphs[k];
        if (g->offset < start || g->offset >= start + count) continue;
        put_glyph(array + 8 + 28 * n++, g, k + 1 < line->count ? g[1].x : line->width);
    }
    gw32(array, handle);
    gw32(array + 4, n);
    return array;
}

BRIDGE(b_ATSUGetGlyphInfo)
{
    struct layout *l = L(A(c, 0));
    uint32_t io = A(c, 3), out = A(c, 4);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!io) FAIL(c, paramErr);
    uint32_t start, count;
    int32_t err = atsu_line_range(l, A(c, 1), A(c, 2), &start, &count);
    if (err) FAIL(c, err);
    struct glyph_record *list;
    double width;
    uint32_t from, to;
    atsu_line_around(l, start, &from, &to);
    struct laid_line *laid = lay_line(l, from, to);
    int n = laid ? laid->count : line_glyphs(l, from, to - from, &list, &width);
    if (laid) list = laid->glyphs, width = laid->width;
    uint32_t need = 8 + 28 * (uint32_t)n, room = gr32(io);
    if (out && room >= 8) {
        gw32(out, A(c, 0));
        uint32_t fit = (room - 8) / 28 < (uint32_t)n ? (room - 8) / 28 : (uint32_t)n;
        gw32(out + 4, fit);
        for (uint32_t k = 0; k < fit; ++k) put_glyph(out + 8 + 28 * k, &list[k], k + 1 < (uint32_t)n ? list[k + 1].x : width);
        need = 8 + 28 * fit;
    }
    gw32(io, out ? need : 8 + 28 * (uint32_t)n);
    if (!laid) free(list);
    R32(c, noErr);
}

struct direct_array {
    uint32_t address, selector;
};

static struct direct_array directs[64];

BRIDGE(b_ATSUDirectGetLayoutDataArrayPtrFromTextLayout)
{
    struct layout *l = L(A(c, 0));
    uint32_t offset = A(c, 1), selector = A(c, 2), out = A(c, 3), count = A(c, 4);
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!line_start(l, &offset)) FAIL(c, kATSUInvalidTextRangeErr);
    struct glyph_record *list;
    double width;
    int n = line_glyphs(l, offset, line_end(l, offset) - offset, &list, &width);
    if (selector == kATSUDirectDataLayoutRecordATSLayoutRecordCurrent) note_others(l, offset, line_end(l, offset) - offset);
    uint32_t address = 0, items = (uint32_t)n;
    if (selector == kATSUDirectDataLayoutRecordATSLayoutRecordCurrent) {
        items = (uint32_t)n + 1;
        address = gcalloc(items, 14);
        for (int k = 0; k <= n; ++k) {
            uint32_t e = address + 14 * (uint32_t)k;
            gw16(e, k < n ? list[k].glyph : 0xFFFF);
            gw32(e + 2, k < n ? 0 : kATSGlyphInfoTerminatorGlyph);
            gw32(e + 6, 2 * ((k < n ? list[k].offset : offset + (line_end(l, offset) - offset)) - offset));
            gw32(e + 10, atsu_to_fixed(k < n ? list[k].x : width));
        }
    } else if (selector == kATSUDirectDataAdvanceDeltaFixedArray || selector == kATSUDirectDataBaselineDeltaFixedArray) {
        address = gcalloc(items + 1, 4);
    } else if (selector == kATSUDirectDataDeviceDeltaSInt16Array || selector == kATSUDirectDataStyleIndexUInt16Array) {
        address = gcalloc(items + 1, 2);
    } else {
        free(list);
        FAIL(c, paramErr);
    }
    free(list);
    for (int k = 0; k < 64; ++k) {
        if (directs[k].address) continue;
        directs[k] = (struct direct_array){address, selector};
        break;
    }
    if (out) gw32(out, address);
    if (count) gw32(count, items);
    R32(c, noErr);
}

BRIDGE(b_ATSUDirectGetLayoutDataArrayPtrFromLineRef)
{
    uint32_t selector = A(c, 1), create = A(c, 2) & 0xff, out = A(c, 3), count = A(c, 4), address = 0;
    if (!callback.ref || A(c, 0) != callback.ref) FAIL(c, paramErr);
    if (selector == kATSUDirectDataLayoutRecordATSLayoutRecordCurrent) {
        address = callback.records;
    } else {
        uint32_t *made = selector == kATSUDirectDataAdvanceDeltaFixedArray ? &callback.advances
            : selector == kATSUDirectDataBaselineDeltaFixedArray           ? &callback.baselines
            : selector == kATSUDirectDataDeviceDeltaSInt16Array            ? &callback.others[0]
            : selector == kATSUDirectDataStyleIndexUInt16Array             ? &callback.others[1]
                                                                           : NULL;
        if (!made) FAIL(c, paramErr);
        if (!*made && create) *made = gcalloc((size_t)callback.count, 4);
        address = *made;
    }
    if (out) gw32(out, address);
    if (count) gw32(count, address ? (uint32_t)callback.count : 0);
    R32(c, noErr);
}

BRIDGE(b_ATSUDirectReleaseLayoutDataArrayPtr)
{
    if (callback.ref && A(c, 0) == callback.ref) {
        if (A(c, 2)) gw32(A(c, 2), 0);
        R32(c, noErr);
        return;
    }
    uint32_t p = A(c, 2), address = p ? gr32(p) : 0;
    for (int k = 0; address && k < 64; ++k) {
        if (directs[k].address != address) continue;
        gfree(address);
        directs[k].address = 0;
        gw32(p, 0);
        break;
    }
    R32(c, noErr);
}

BRIDGE(b_ATSUDirectAddStyleSettingRef) { R32(c, (uint32_t)kATSUInvalidCallInsideCallbackErr); }

BRIDGE(b_ATSUGetContinuousAttributes)
{
    struct layout *l = L(A(c, 0));
    struct style *out = atsu_style_of(A(c, 3));
    if (!l) FAIL(c, atsu_layout_error(A(c, 0)));
    if (!out) FAIL(c, kATSUInvalidStyleErr);
    uint32_t start, count;
    int32_t err = atsu_line_range(l, A(c, 1), A(c, 2), &start, &count);
    if (err) FAIL(c, err);
    struct style *first = atsu_style_of(atsu_style_at(l, start));
    atsu_clear_attributes(&out->attributes);
    if (!first) FAIL(c, noErr);
    for (int k = 0; k < first->attributes.count; ++k) {
        const struct attribute *a = &first->attributes.items[k];
        int same = 1;
        for (uint32_t i = 1; i < count && same; ++i) {
            struct style *s = atsu_style_of(atsu_style_at(l, start + i));
            const struct attribute *b = s ? atsu_find_attribute(&s->attributes, a->tag) : NULL;
            same = b && same_value(a, b);
        }
        if (same) atsu_set_attribute(&out->attributes, a->tag, a->value, a->size);
    }
    R32(c, noErr);
}

struct buffer {
    uint8_t *p;
    uint32_t n, cap;
};

static uint32_t emit_bytes(struct buffer *b, const void *data, uint32_t n)
{
    if (b->n + n + 4 > b->cap) {
        b->cap = (b->n + n + 4) * 2;
        b->p = realloc(b->p, b->cap);
    }
    uint32_t at = b->n;
    if (data) memcpy(b->p + at, data, n);
    else memset(b->p + at, 0, n);
    b->n += n;
    return at;
}

static void emit32(struct buffer *b, uint32_t v)
{
    emit_bytes(b, &v, 4);
}

static void pad4(struct buffer *b)
{
    while (b->n & 3) emit_bytes(b, NULL, 1);
}

static __thread int big_stream;

static uint32_t flat32(const uint8_t *p)
{
    uint32_t v;
    memcpy(&v, p, 4);
    return big_stream ? be32(p) : v;
}

static uint16_t flat16(const uint8_t *p)
{
    uint16_t v;
    memcpy(&v, p, 2);
    return big_stream ? (uint16_t)be16(p) : v;
}

static void native_value(uint8_t *v, uint32_t size)
{
    uint32_t step = size == 2 || size == 6 ? 2 : size == 4 || size == 8 || size == 16 ? 4 : 0;
    for (uint32_t k = 0; step && k + step <= size; k += step) {
        uint32_t x = step == 4 ? flat32(v + k) : flat16(v + k);
        memcpy(v + k, &x, step);
    }
}

static int first_name(uint32_t font, uint32_t code, struct name *out, uint8_t **bytes)
{
    struct name *list;
    CFDataRef keep;
    int n = name_records(font, &list, &keep), found = 0;
    for (int k = 0; k < n && !found; ++k) {
        if (list[k].code != code) continue;
        *out = list[k];
        *bytes = malloc(list[k].length + 1);
        memcpy(*bytes, list[k].bytes, list[k].length);
        out->bytes = *bytes;
        found = 1;
    }
    free(list);
    if (keep) CFRelease(keep);
    return found;
}

static void emit_font(struct buffer *b, uint32_t font)
{
    struct name names[2];
    uint8_t *bytes[2] = {NULL, NULL};
    int n = 0;
    if (first_name(font, kFontFullName, &names[n], &bytes[n])) ++n;
    if (first_name(font, kFontManufacturerName, &names[n], &bytes[n])) ++n;
    uint32_t spec = 4;
    for (int k = 0; k < n; ++k) spec += 20 + ((names[k].length + 3) & ~3u);
    emit32(b, kATSUFontTag);
    emit32(b, 8 + spec);
    emit32(b, kATSFlattenedFontSpecifierRawNameData);
    emit32(b, spec);
    emit32(b, (uint32_t)n);
    for (int k = 0; k < n; ++k) {
        emit32(b, names[k].code);
        emit32(b, names[k].platform);
        emit32(b, names[k].script);
        emit32(b, names[k].language);
        emit32(b, names[k].length);
        emit_bytes(b, names[k].bytes, names[k].length);
        pad4(b);
        free(bytes[k]);
    }
}

static void emit_style(struct buffer *b, const struct style *s)
{
    uint32_t head = emit_bytes(b, NULL, 16);
    uint32_t attrs = 0;
    for (int k = 0; k < s->attributes.count; ++k) {
        const struct attribute *a = &s->attributes.items[k];
        uint32_t font = 0;
        if (a->tag == kATSUFontTag) {
            if (a->size == 4) memcpy(&font, a->value, 4);
            if (!s32_font_valid(font)) continue;
            emit_font(b, font);
        } else {
            emit32(b, a->tag);
            emit32(b, a->size);
            emit_bytes(b, a->value, a->size);
            pad4(b);
        }
        ++attrs;
    }
    for (int k = 0; k < s->feature_count; ++k) {
        uint16_t pair[2] = {(uint16_t)s->features[k].type, (uint16_t)s->features[k].selector};
        emit_bytes(b, pair, 4);
    }
    for (int k = 0; k < s->variation_count; ++k) {
        emit32(b, s->variations[k].axis);
        emit32(b, (uint32_t)s->variations[k].value);
    }
    uint32_t header[4] = {b->n - head, attrs, (uint32_t)s->feature_count, (uint32_t)s->variation_count};
    memcpy(b->p + head, header, 16);
}

BRIDGE(b_ATSUFlattenStyleRunsToStream)
{
    uint32_t format = A(c, 0), nruns = A(c, 2), runs = A(c, 3), nstyles = A(c, 4), styles = A(c, 5);
    uint32_t room = A(c, 6), out = A(c, 7), actual = A(c, 8);
    if (format != kATSUDataStreamUnicodeStyledText) FAIL(c, kATSUUnsupportedStreamFormatErr);
    if (!nstyles || !styles || (nruns && !runs) || (!out && !actual)) FAIL(c, paramErr);
    for (uint32_t k = 0; k < nstyles; ++k)
        if (!atsu_style_of(gr32(styles + 4 * k))) FAIL(c, kATSUInvalidStyleErr);
    for (uint32_t k = 0; k < nruns; ++k)
        if (gr32(runs + 8 * k + 4) >= nstyles) FAIL(c, paramErr);
    struct buffer b = {0};
    emit_bytes(&b, NULL, 20);
    uint32_t run_block = 0;
    if (nruns) {
        run_block = b.n;
        emit32(&b, nruns);
        for (uint32_t k = 0; k < nruns; ++k) {
            emit32(&b, gr32(runs + 8 * k));
            emit32(&b, gr32(runs + 8 * k + 4));
        }
    }
    uint32_t style_block = b.n;
    emit32(&b, nstyles);
    for (uint32_t k = 0; k < nstyles; ++k) emit_style(&b, atsu_style_of(gr32(styles + 4 * k)));
    uint32_t header[5] = {kATSFlatDataUstlCurrentVersion, b.n, 0, run_block, style_block};
    memcpy(b.p, header, 20);
    int32_t err = noErr;
    if (out) {
        if (room < b.n) err = kATSUOutputBufferTooSmallErr;
        else memcpy(g2h(out), b.p, b.n);
    }
    if (actual) gw32(actual, b.n);
    free(b.p);
    R32(c, (uint32_t)err);
}

static uint32_t font_from_flat(const uint8_t *p, uint32_t size)
{
    if (size < 12 || flat32(p) != kATSFlattenedFontSpecifierRawNameData) return 0;
    uint32_t count = flat32(p + 8), at = 12, font = 0;
    for (uint32_t k = 0; k < count && at + 20 <= size; ++k) {
        uint32_t code = flat32(p + at), platform = flat32(p + at + 4), script = flat32(p + at + 8);
        uint32_t language = flat32(p + at + 12), length = flat32(p + at + 16);
        if (at + 20 + length > size) return 0;
        const uint8_t *bytes = p + at + 20;
        if (!font) {
            if (code == kFontFullName || code == kFontFamilyName || code == kFontPostscriptName) {
                CFStringEncoding enc = platform == kFontMacintoshPlatform ? kCFStringEncodingMacRoman : kCFStringEncodingUTF16BE;
                CFStringRef s = CFStringCreateWithBytes(NULL, bytes, (CFIndex)length, enc, false);
                font = s ? font_from_string(s, code) : 0;
                if (s) CFRelease(s);
            }
            if (font && !font_has_name(font, bytes, length, code, platform, script, language)) font = 0;
            if (!font) {
                uint32_t *fonts = NULL;
                int n = font_list(&fonts);
                for (int i = 0; i < n && !font; ++i)
                    if (font_has_name(fonts[i], bytes, length, code, platform, script, language)) font = fonts[i];
                free(fonts);
            }
            if (!font) return 0;
        } else if (!font_has_name(font, bytes, length, code, platform, script, language)) {
            return 0;
        }
        at += 20 + ((length + 3) & ~3u);
    }
    return font;
}

static int parse_style(const uint8_t *p, uint32_t size, struct style *s)
{
    if (size < 16) return 0;
    uint32_t total = flat32(p), attrs = flat32(p + 4), features = flat32(p + 8), variations = flat32(p + 12), at = 16;
    if (total > size || total < 16) return 0;
    for (uint32_t k = 0; k < attrs; ++k) {
        if (at + 8 > total) return 0;
        uint32_t tag = flat32(p + at), n = flat32(p + at + 4);
        if (at + 8 + n > total) return 0;
        if (s) {
            if (tag == kATSUFontTag) {
                uint32_t font = font_from_flat(p + at + 8, n);
                if (font) atsu_set_attribute(&s->attributes, tag, &font, 4);
            } else {
                uint8_t *v = malloc(n + 1);
                memcpy(v, p + at + 8, n);
                if (big_stream) native_value(v, n);
                atsu_set_attribute(&s->attributes, tag, v, n);
                free(v);
            }
        }
        at += 8 + ((n + 3) & ~3u);
    }
    if (at + 4 * features + 8 * variations > total) return 0;
    if (s) {
        s->features = calloc(features + 1, sizeof(*s->features));
        for (uint32_t k = 0; k < features; ++k)
            s->features[k] = (struct feature){(uint16_t)flat16(p + at + 4 * k), (uint16_t)flat16(p + at + 4 * k + 2)};
        s->feature_count = (int)features;
        at += 4 * features;
        s->variations = calloc(variations + 1, sizeof(*s->variations));
        for (uint32_t k = 0; k < variations; ++k)
            s->variations[k] = (struct variation){flat32(p + at + 8 * k), (int32_t)flat32(p + at + 8 * k + 4)};
        s->variation_count = (int)variations;
    }
    return (int)total;
}

BRIDGE(b_ATSUUnflattenStyleRunsFromStream)
{
    uint32_t format = A(c, 0), size = A(c, 2), stream = A(c, 3), max_runs = A(c, 4), max_styles = A(c, 5);
    uint32_t runs = A(c, 6), styles = A(c, 7);
    if (format != kATSUDataStreamUnicodeStyledText) FAIL(c, kATSUUnsupportedStreamFormatErr);
    if (!stream || !size) FAIL(c, paramErr);
    const uint8_t *p = g2h(stream);
    big_stream = p[0] == 0;
    if (size < 20 || flat32(p) < kATSFlatDataUstlVersion2 || flat32(p + 4) > size) FAIL(c, kATSUBadStreamErr);
    uint32_t run_block = flat32(p + 12), style_block = flat32(p + 16), nruns = 0, nstyles = 0;
    if (run_block) {
        if (run_block + 4 > size) FAIL(c, kATSUBadStreamErr);
        nruns = flat32(p + run_block);
        if (run_block + 4 + 8 * (uint64_t)nruns > size) FAIL(c, kATSUBadStreamErr);
    }
    if (style_block) {
        if (style_block + 4 > size) FAIL(c, kATSUBadStreamErr);
        nstyles = flat32(p + style_block);
        uint32_t at = style_block + 4;
        for (uint32_t k = 0; k < nstyles; ++k) {
            int used = parse_style(p + at, size - at, NULL);
            if (!used) FAIL(c, kATSUBadStreamErr);
            at += (uint32_t)used;
        }
    }
    for (uint32_t k = 0; runs && k < nruns && k < max_runs; ++k) {
        gw32(runs + 8 * k, flat32(p + run_block + 4 + 8 * k));
        gw32(runs + 8 * k + 4, flat32(p + run_block + 8 + 8 * k));
    }
    uint32_t at = style_block + 4;
    for (uint32_t k = 0; styles && k < nstyles && k < max_styles; ++k) {
        uint32_t h = atsu_new_style();
        at += (uint32_t)parse_style(p + at, size - at, atsu_style_of(h));
        gw32(styles + 4 * k, h);
    }
    if (A(c, 8)) gw32(A(c, 8), nruns);
    if (A(c, 9)) gw32(A(c, 9), nstyles);
    R32(c, noErr);
}

static const struct bridge_def defs[] = {
    BFN("_ATSUCreateFontFallbacks", b_ATSUCreateFontFallbacks),
    BFN("_ATSUDisposeFontFallbacks", b_ATSUDisposeFontFallbacks),
    BFN("_ATSUSetObjFontFallbacks", b_ATSUSetObjFontFallbacks),
    BFN("_ATSUGetObjFontFallbacks", b_ATSUGetObjFontFallbacks),
    BFN("_ATSUCompareStyles", b_ATSUCompareStyles),
    BFN("_ATSUCopyAttributes", b_ATSUCopyAttributes),
    BFN("_ATSUOverwriteAttributes", b_ATSUOverwriteAttributes),
    BFN("_ATSUUnderwriteAttributes", b_ATSUUnderwriteAttributes),
    BFN("_ATSUClearAttributes", b_ATSUClearAttributes),
    BFN("_ATSUStyleIsEmpty", b_ATSUStyleIsEmpty),
    BFN("_ATSUGetAllAttributes", b_ATSUGetAllAttributes),
    BFN("_ATSUSetStyleRefCon", b_ATSUSetStyleRefCon),
    BFN("_ATSUGetStyleRefCon", b_ATSUGetStyleRefCon),
    BFN("_ATSUSetFontFeatures", b_ATSUSetFontFeatures),
    BFN("_ATSUGetFontFeature", b_ATSUGetFontFeature),
    BFN("_ATSUGetAllFontFeatures", b_ATSUGetAllFontFeatures),
    BFN("_ATSUClearFontFeatures", b_ATSUClearFontFeatures),
    BFN("_ATSUSetVariations", b_ATSUSetVariations),
    BFN("_ATSUGetFontVariationValue", b_ATSUGetFontVariationValue),
    BFN("_ATSUGetAllFontVariations", b_ATSUGetAllFontVariations),
    BFN("_ATSUClearFontVariations", b_ATSUClearFontVariations),
    BFN("_ATSUCountFontVariations", b_ATSUCountFontVariations),
    BFN("_ATSUGetIndFontVariation", b_ATSUGetIndFontVariation),
    BFN("_ATSUGetFontVariationNameCode", b_ATSUGetFontVariationNameCode),
    BFN("_ATSUCountFontInstances", b_ATSUCountFontInstances),
    BFN("_ATSUGetFontInstance", b_ATSUGetFontInstance),
    BFN("_ATSUGetFontInstanceNameCode", b_ATSUGetFontInstanceNameCode),
    BFN("_ATSUCountFontFeatureTypes", b_ATSUCountFontFeatureTypes),
    BFN("_ATSUGetFontFeatureTypes", b_ATSUGetFontFeatureTypes),
    BFN("_ATSUCountFontFeatureSelectors", b_ATSUCountFontFeatureSelectors),
    BFN("_ATSUGetFontFeatureSelectors", b_ATSUGetFontFeatureSelectors),
    BFN("_ATSUGetFontFeatureNameCode", b_ATSUGetFontFeatureNameCode),
    BFN("_ATSUCountFontNames", b_ATSUCountFontNames),
    BFN("_ATSUFindFontName", b_ATSUFindFontName),
    BFN("_ATSUGetIndFontName", b_ATSUGetIndFontName),
    BFN("_ATSUFindFontFromName", b_ATSUFindFontFromName),
    BFN("_ATSUFontCount", b_ATSUFontCount),
    BFN("_ATSUGetFontIDs", b_ATSUGetFontIDs),
    BFN("_ATSUFONDtoFontID", b_ATSUFONDtoFontID),
    BFN("_ATSUFontIDtoFOND", b_ATSUFontIDtoFOND),
    BFN("_ATSUGetNativeCurveType", b_ATSUGetNativeCurveType),
    BFN("_ATSUGlyphGetIdealMetrics", b_ATSUGlyphGetIdealMetrics),
    BFN("_ATSUGlyphGetScreenMetrics", b_ATSUGlyphGetScreenMetrics),
    BFN("_ATSUGlyphGetQuadraticPaths", b_ATSUGlyphGetQuadraticPaths),
    BFN("_ATSUGlyphGetCubicPaths", b_ATSUGlyphGetCubicPaths),
    BFN("_ATSUGlyphGetCurvePaths", b_ATSUGlyphGetCurvePaths),
    BFN("_ATSUCreateAndCopyTextLayout", b_ATSUCreateAndCopyTextLayout),
    BFN("_ATSUSetTextLayoutRefCon", b_ATSUSetTextLayoutRefCon),
    BFN("_ATSUGetTextLayoutRefCon", b_ATSUGetTextLayoutRefCon),
    BFN("_ATSUClearLayoutControls", b_ATSUClearLayoutControls),
    BFN("_ATSUCopyLayoutControls", b_ATSUCopyLayoutControls),
    BFN("_ATSUGetAllLayoutControls", b_ATSUGetAllLayoutControls),
    BFN("_ATSUSetLineControls", b_ATSUSetLineControls),
    BFN("_ATSUGetLineControl", b_ATSUGetLineControl),
    BFN("_ATSUGetAllLineControls", b_ATSUGetAllLineControls),
    BFN("_ATSUClearLineControls", b_ATSUClearLineControls),
    BFN("_ATSUCopyLineControls", b_ATSUCopyLineControls),
    BFN("_ATSUGetRunStyle", b_ATSUGetRunStyle),
    BFN("_ATSUGetTextLocation", b_ATSUGetTextLocation),
    BFN("_ATSUTextInserted", b_ATSUTextInserted),
    BFN("_ATSUTextDeleted", b_ATSUTextDeleted),
    BFN("_ATSUTextMoved", b_ATSUTextMoved),
    BFN("_ATSUClearLayoutCache", b_ATSUClearLayoutCache),
    BFN("_ATSUSetTabArray", b_ATSUSetTabArray),
    BFN("_ATSUGetTabArray", b_ATSUGetTabArray),
    BFN("_ATSUSetHighlightingMethod", b_ATSUSetHighlightingMethod),
    BFN("_ATSUBreakLine", b_ATSUBreakLine),
    BFN("_ATSUBatchBreakLines", b_ATSUBatchBreakLines),
    BFN("_ATSUSetSoftLineBreak", b_ATSUSetSoftLineBreak),
    BFN("_ATSUGetSoftLineBreaks", b_ATSUGetSoftLineBreaks),
    BFN("_ATSUClearSoftLineBreaks", b_ATSUClearSoftLineBreaks),
    BFN("_ATSUNextCursorPosition", b_ATSUNextCursorPosition),
    BFN("_ATSUPreviousCursorPosition", b_ATSUPreviousCursorPosition),
    BFN("_ATSURightwardCursorPosition", b_ATSURightwardCursorPosition),
    BFN("_ATSULeftwardCursorPosition", b_ATSULeftwardCursorPosition),
    BFN("_ATSUPositionToOffset", b_ATSUPositionToOffset),
    BFN("_ATSUPositionToCursorOffset", b_ATSUPositionToCursorOffset),
    BFN("_ATSUOffsetToCursorPosition", b_ATSUOffsetToCursorPosition),
    BFN("_ATSUHighlightText", b_ATSUHighlightText),
    BFN("_ATSUHighlightInactiveText", b_ATSUHighlightInactiveText),
    BFN("_ATSUUnhighlightText", b_ATSUUnhighlightText),
    BFN("_ATSUGetGlyphBounds", b_ATSUGetGlyphBounds),
    BFN("_ATSUGetGlyphInfo", b_ATSUGetGlyphInfo),
    BFN("_ATSUDirectGetLayoutDataArrayPtrFromTextLayout", b_ATSUDirectGetLayoutDataArrayPtrFromTextLayout),
    BFN("_ATSUDirectGetLayoutDataArrayPtrFromLineRef", b_ATSUDirectGetLayoutDataArrayPtrFromLineRef),
    BFN("_ATSUDirectReleaseLayoutDataArrayPtr", b_ATSUDirectReleaseLayoutDataArrayPtr),
    BFN("_ATSUDirectAddStyleSettingRef", b_ATSUDirectAddStyleSettingRef),
    BFN("_ATSUGetContinuousAttributes", b_ATSUGetContinuousAttributes),
    BFN("_ATSUFlattenStyleRunsToStream", b_ATSUFlattenStyleRunsToStream),
    BFN("_ATSUUnflattenStyleRunsFromStream", b_ATSUUnflattenStyleRunsFromStream),
    BFN("_NewATSCubicMoveToUPP", bridge_upp_new),
    BFN("_NewATSCubicLineToUPP", bridge_upp_new),
    BFN("_NewATSCubicCurveToUPP", bridge_upp_new),
    BFN("_NewATSCubicClosePathUPP", bridge_upp_new),
    BFN("_NewATSQuadraticNewPathUPP", bridge_upp_new),
    BFN("_NewATSQuadraticLineUPP", bridge_upp_new),
    BFN("_NewATSQuadraticCurveUPP", bridge_upp_new),
    BFN("_NewATSQuadraticClosePathUPP", bridge_upp_new),
    BFN("_NewRedrawBackgroundUPP", bridge_upp_new),
    BFN("_DisposeATSCubicMoveToUPP", bridge_upp_dispose),
    BFN("_DisposeATSCubicLineToUPP", bridge_upp_dispose),
    BFN("_DisposeATSCubicCurveToUPP", bridge_upp_dispose),
    BFN("_DisposeATSCubicClosePathUPP", bridge_upp_dispose),
    BFN("_DisposeATSQuadraticNewPathUPP", bridge_upp_dispose),
    BFN("_DisposeATSQuadraticLineUPP", bridge_upp_dispose),
    BFN("_DisposeATSQuadraticCurveUPP", bridge_upp_dispose),
    BFN("_DisposeATSQuadraticClosePathUPP", bridge_upp_dispose),
    BFN("_DisposeRedrawBackgroundUPP", bridge_upp_dispose),
    BFN("_InvokeATSCubicMoveToUPP", bridge_upp_invoke2),
    BFN("_InvokeATSCubicLineToUPP", bridge_upp_invoke2),
    BFN("_InvokeATSCubicCurveToUPP", bridge_upp_invoke4),
    BFN("_InvokeATSCubicClosePathUPP", bridge_upp_invoke1),
    BFN("_InvokeATSQuadraticNewPathUPP", bridge_upp_invoke1),
    BFN("_InvokeATSQuadraticLineUPP", bridge_upp_invoke3),
    BFN("_InvokeATSQuadraticCurveUPP", bridge_upp_invoke4),
    BFN("_InvokeATSQuadraticClosePathUPP", bridge_upp_invoke1),
    BFN("_InvokeRedrawBackgroundUPP", bridge_upp_invoke5),
};

void atsui_more_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
