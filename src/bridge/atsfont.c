#include "atsui_internal.h"
#include "bridge.h"
#include "carbon_files.h"
#include "cf.h"
#include "font_files.h"
#include "fonts.h"
#include "window.h"
#include "handles.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <sys/stat.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum {
    ITER_MAGIC = 0x41544954,
    NOTE_MAGIC = 0x41544e54,
    ITERATION_COMPLETED = -980,
    INVALID_FAMILY = -981,
    INVALID_FONT = -982,
    INVALID_CONTAINER = -985,
    FILTER_GENERATION = 3,
    FILTER_FAMILY = 7,
    FILTER_FAMILY_FUNCTION = 8,
    FILTER_FONT_FUNCTION = 9,
};

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

static uint32_t *disabled;
static int disabled_count;
static int global_setting, app_setting;

static int family_of_ref(uint32_t ref, int16_t *id)
{
    if (!ref || (int32_t)ref != (int16_t)ref) return 0;
    *id = (int16_t)ref;
    return s32_font_family_assigned(*id);
}

static int is_disabled(uint32_t font)
{
    for (int k = 0; k < disabled_count; ++k)
        if (disabled[k] == font) return 1;
    return 0;
}

struct iterator {
    uint32_t magic;
    int family;
    uint32_t *items;
    int count, pos;
};

struct filter {
    uint32_t selector, value;
};

static int read_filter(uint32_t address, struct filter *f)
{
    f->selector = 0;
    f->value = 0;
    if (!address) return 1;
    f->selector = gr32(address + 4);
    f->value = gr32(address + 8);
    return f->selector == 0 || f->selector == FILTER_GENERATION || f->selector == FILTER_FAMILY ||
           f->selector == FILTER_FAMILY_FUNCTION || f->selector == FILTER_FONT_FUNCTION;
}

static int font_passes(uint32_t font, const struct filter *f, uint32_t refcon)
{
    if (is_disabled(font)) return 0;
    if (f->selector == FILTER_GENERATION) return s32_font_generation(font, 0, 1) >= f->value;
    if (f->selector == FILTER_FAMILY) {
        int16_t family = 0;
        int style = 0;
        return s32_font_family_instance(font, &family, &style) && (uint32_t)(int32_t)family == f->value;
    }
    if (f->selector == FILTER_FONT_FUNCTION && f->value) {
        uint32_t args[2] = {font, refcon};
        return (int32_t)cpu_call(f->value, args, 2) == noErr;
    }
    return 1;
}

static int family_passes(int16_t id, const struct filter *f, uint32_t refcon)
{
    uint32_t ref = (uint32_t)(int32_t)id;
    if (f->selector == FILTER_GENERATION) return s32_font_generation(0, id, 2) >= f->value;
    if (f->selector == FILTER_FAMILY) return ref == f->value;
    if (f->selector == FILTER_FAMILY_FUNCTION && f->value) {
        uint32_t args[2] = {ref, refcon};
        return (int32_t)cpu_call(f->value, args, 2) == noErr;
    }
    return 1;
}

static int32_t make_iterator(struct gcall *c, int family, int reset)
{
    uint32_t out = A(c, 4);
    struct filter f;
    if (!out || !read_filter(A(c, 1), &f)) return paramErr;
    struct iterator *it = NULL;
    if (reset) {
        uint32_t h = gr32(out);
        it = h && handle_is(h) ? handle_host(h) : NULL;
        if (!it || it->magic != ITER_MAGIC || it->family != family) return paramErr;
        free(it->items);
    } else {
        it = calloc(1, sizeof(*it));
        it->magic = ITER_MAGIC;
        it->family = family;
    }
    it->items = NULL;
    it->count = it->pos = 0;
    if (family) {
        int16_t *ids = NULL;
        int n = s32_font_family_list(&ids);
        it->items = calloc((size_t)n + 1, sizeof(*it->items));
        for (int k = 0; k < n; ++k)
            if (family_passes(ids[k], &f, A(c, 2))) it->items[it->count++] = (uint32_t)(int32_t)ids[k];
        free(ids);
    } else {
        uint32_t *fonts = NULL;
        int n = s32_font_list(&fonts);
        it->items = calloc((size_t)n + 1, sizeof(*it->items));
        for (int k = 0; k < n; ++k)
            if (font_passes(fonts[k], &f, A(c, 2))) it->items[it->count++] = fonts[k];
        free(fonts);
    }
    if (!reset) gw32(out, handle_for_opaque(it));
    return noErr;
}

static struct iterator *iterator_of(uint32_t h, int family)
{
    struct iterator *it = h && handle_is(h) ? handle_host(h) : NULL;
    return it && it->magic == ITER_MAGIC && it->family == family ? it : NULL;
}

static void iterator_next(struct gcall *c, int family)
{
    struct iterator *it = iterator_of(A(c, 0), family);
    if (!it || !A(c, 1)) FAIL(c, paramErr);
    if (it->pos >= it->count) FAIL(c, ITERATION_COMPLETED);
    gw32(A(c, 1), it->items[it->pos++]);
    R32(c, noErr);
}

static void iterator_release(struct gcall *c, int family)
{
    uint32_t p = A(c, 0), h = p ? gr32(p) : 0;
    struct iterator *it = iterator_of(h, family);
    if (!it) FAIL(c, paramErr);
    free(it->items);
    it->magic = 0;
    handle_drop(h);
    free(it);
    gw32(p, 0);
    R32(c, noErr);
}

BRIDGE(b_ATSFontIteratorCreate) { R32(c, (uint32_t)make_iterator(c, 0, 0)); }
BRIDGE(b_ATSFontIteratorReset) { R32(c, (uint32_t)make_iterator(c, 0, 1)); }
BRIDGE(b_ATSFontIteratorNext) { iterator_next(c, 0); }
BRIDGE(b_ATSFontIteratorRelease) { iterator_release(c, 0); }
BRIDGE(b_ATSFontFamilyIteratorCreate) { R32(c, (uint32_t)make_iterator(c, 1, 0)); }
BRIDGE(b_ATSFontFamilyIteratorReset) { R32(c, (uint32_t)make_iterator(c, 1, 1)); }
BRIDGE(b_ATSFontFamilyIteratorNext) { iterator_next(c, 1); }
BRIDGE(b_ATSFontFamilyIteratorRelease) { iterator_release(c, 1); }

BRIDGE(b_ATSFontApplyFunction)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    uint32_t *fonts = NULL;
    int n = s32_font_list(&fonts);
    int32_t err = noErr;
    for (int k = 0; k < n && !err; ++k) {
        if (is_disabled(fonts[k])) continue;
        uint32_t args[2] = {fonts[k], A(c, 1)};
        err = (int32_t)cpu_call(A(c, 0), args, 2);
    }
    free(fonts);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ATSFontFamilyApplyFunction)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    int16_t *ids = NULL;
    int n = s32_font_family_list(&ids);
    int32_t err = noErr;
    for (int k = 0; k < n && !err; ++k) {
        uint32_t args[2] = {(uint32_t)(int32_t)ids[k], A(c, 1)};
        err = (int32_t)cpu_call(A(c, 0), args, 2);
    }
    free(ids);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ATSFontFamilyFindFromName)
{
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 0));
    int16_t id = name ? s32_font_family_named(name) : kInvalidFontFamily;
    R32(c, id == kInvalidFontFamily ? 0 : (uint32_t)(int32_t)id);
}

BRIDGE(b_ATSFontFamilyFindFromQuickDrawName)
{
    const uint8_t *p = AP(c, 0);
    CFStringRef name = p ? CFStringCreateWithPascalString(NULL, p, kCFStringEncodingMacRoman) : NULL;
    int16_t id = name ? s32_font_family_named(name) : kInvalidFontFamily;
    if (name) CFRelease(name);
    R32(c, id == kInvalidFontFamily ? 0 : (uint32_t)(int32_t)id);
}

BRIDGE(b_ATSFontFamilyGetName)
{
    int16_t id;
    if (!A(c, 2)) FAIL(c, paramErr);
    if (!family_of_ref(A(c, 0), &id)) FAIL(c, INVALID_FAMILY);
    CFStringRef name = s32_font_family_copy_name(id);
    gw32(A(c, 2), name ? cf_give(name) : 0);
    R32(c, name ? noErr : (uint32_t)INVALID_FAMILY);
}

BRIDGE(b_ATSFontFamilyGetQuickDrawName)
{
    int16_t id;
    if (!A(c, 1)) FAIL(c, paramErr);
    if (!family_of_ref(A(c, 0), &id)) FAIL(c, INVALID_FAMILY);
    CFStringRef name = s32_font_family_copy_name(id);
    uint8_t text[256] = {0};
    if (name) {
        const UniChar *roman = s32_mac_roman();
        CFIndex n = CFStringGetLength(name);
        int len = 0;
        for (CFIndex i = 0; i < n && len < 255; ++i) {
            UniChar ch = CFStringGetCharacterAtIndex(name, i);
            int byte = '?';
            for (int b = 0; b < 256; ++b)
                if (roman[b] == ch) {
                    byte = b;
                    break;
                }
            text[++len] = (uint8_t)byte;
        }
        text[0] = (uint8_t)len;
        CFRelease(name);
    }
    memcpy(AP(c, 1), text, (size_t)text[0] + 1);
    R32(c, noErr);
}

BRIDGE(b_ATSFontFamilyGetEncoding)
{
    int16_t id;
    if (!family_of_ref(A(c, 0), &id)) id = 0;
    R32(c, s32_font_family_encoding(id));
}

BRIDGE(b_ATSFontFamilyGetGeneration)
{
    int16_t id;
    R32(c, family_of_ref(A(c, 0), &id) ? s32_font_generation(0, id, 2) : 0);
}

BRIDGE(b_ATSGetGeneration) { R32(c, s32_font_generation(0, 0, 0)); }

BRIDGE(b_ATSFontGetGeneration) { R32(c, s32_font_valid(A(c, 0)) ? s32_font_generation(A(c, 0), 0, 1) : 0); }

static struct container **known;
static int known_count;

/* A folder stands for the files in it, for CoreText takes no folders */
static CFArrayRef files_of(CFURLRef url)
{
    char path[PATH_MAX];
    CFMutableArrayRef files = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    if (!CFURLHasDirectoryPath(url)) CFArrayAppendValue(files, url);
    else if (CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path))) s32_font_files(path, files);
    return files;
}

static CFArrayRef described_in(CFURLRef url)
{
    CFMutableArrayRef all = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    CFArrayRef files = files_of(url);
    for (CFIndex i = 0; i < CFArrayGetCount(files); ++i) {
        CFArrayRef some = CTFontManagerCreateFontDescriptorsFromURL(CFArrayGetValueAtIndex(files, i));
        if (some) CFArrayAppendArray(all, some, CFRangeMake(0, CFArrayGetCount(some)));
        if (some) CFRelease(some);
    }
    CFRelease(files);
    return all;
}

/* 1 if every file went, which is no matter in a folder: other files lie there too */
static int each_file(CFURLRef url, bool (*act)(CFURLRef, CTFontManagerScope, CFErrorRef *))
{
    CFArrayRef files = files_of(url);
    int all = 1;
    for (CFIndex i = 0; i < CFArrayGetCount(files); ++i) {
        CFErrorRef error = NULL;
        if (!act(CFArrayGetValueAtIndex(files, i), kCTFontManagerScopeProcess, &error) &&
            !(error && CFErrorGetCode(error) == kCTFontManagerErrorAlreadyRegistered))
            all = 0;
        if (error) CFRelease(error);
    }
    CFRelease(files);
    return all || CFURLHasDirectoryPath(url);
}

static uint32_t container_fonts(const struct container *k, uint32_t **out)
{
    CFArrayRef list = k->memory ? NULL : described_in(k->url);
    CFIndex count = k->memory ? 1 : list ? CFArrayGetCount(list) : 0;
    uint32_t n = 0;
    *out = calloc((size_t)count + 1, sizeof(uint32_t));
    for (CFIndex i = 0; i < count; ++i) {
        CTFontRef f = k->memory ? CTFontCreateWithGraphicsFont(k->memory, 12, NULL, NULL) : s32_font_described(CFArrayGetValueAtIndex(list, i), 12);
        uint32_t ref = f ? s32_font_from_ctfont(f) : 0;
        if (f) CFRelease(f);
        if (ref) (*out)[n++] = ref;
    }
    if (list) CFRelease(list);
    return n;
}

static uint32_t activated_named(CFStringRef name)
{
    uint32_t found = 0;
    for (int k = 0; k < known_count && !found; ++k) {
        if (!known[k]->activated) continue;
        uint32_t *fonts, n = container_fonts(known[k], &fonts);
        for (uint32_t i = 0; i < n && !found; ++i) {
            CTFontRef f = s32_font_create(fonts[i], 12, 0);
            CFStringRef full = f ? CTFontCopyName(f, kCTFontFullNameKey) : NULL;
            if (full && CFStringCompare(full, name, kCFCompareCaseInsensitive) == kCFCompareEqualTo) found = fonts[i];
            if (full) CFRelease(full);
            if (f) CFRelease(f);
        }
        free(fonts);
    }
    return found;
}

static uint32_t font_named(CFStringRef name, CFStringRef key)
{
    const void *keys[] = {key};
    const void *values[] = {name};
    CFDictionaryRef d =
        CFDictionaryCreate(NULL, keys, values, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CTFontDescriptorRef desc = CTFontDescriptorCreateWithAttributes(d);
    CFRelease(d);
    CFSetRef mandatory = CFSetCreate(NULL, (const void **)&key, 1, &kCFTypeSetCallBacks);
    int offered = !s32_headless() || s32_font_installed(name);
    CFArrayRef matches = offered ? CTFontDescriptorCreateMatchingFontDescriptors(desc, mandatory) : NULL;
    CFRelease(mandatory);
    CFRelease(desc);
    uint32_t font = 0;
    for (CFIndex i = 0; matches && i < CFArrayGetCount(matches) && !font; ++i) {
        CTFontRef f = s32_font_described(CFArrayGetValueAtIndex(matches, i), 12);
        CFStringRef full = f ? CTFontCopyName(f, key == kCTFontNameAttribute ? kCTFontPostScriptNameKey : kCTFontFullNameKey) : NULL;
        if (full && CFStringCompare(full, name, kCFCompareCaseInsensitive) == kCFCompareEqualTo) font = s32_font_from_ctfont(f);
        if (full) CFRelease(full);
        if (f) CFRelease(f);
    }
    if (matches) CFRelease(matches);
    return font;
}

BRIDGE(b_ATSFontFindFromName)
{
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 0));
    uint32_t font = name ? activated_named(name) : 0;
    if (!font && name) font = font_named(name, kCTFontDisplayNameAttribute);
    if (!font && name) font = font_named(name, kCTFontNameAttribute);
    R32(c, font && !is_disabled(font) ? font : 0);
}

BRIDGE(b_ATSFontGetName)
{
    if (!A(c, 2)) FAIL(c, paramErr);
    if (!s32_font_valid(A(c, 0))) FAIL(c, INVALID_FONT);
    CTFontRef f = s32_font_create(A(c, 0), 12, 0);
    CFStringRef name = f ? CTFontCopyName(f, kCTFontFullNameKey) : NULL;
    if (f) CFRelease(f);
    gw32(A(c, 2), name ? cf_give(name) : 0);
    R32(c, name ? noErr : (uint32_t)INVALID_FONT);
}

BRIDGE(b_ATSFontIsEnabled) { R32(c, s32_font_valid(A(c, 0)) && !is_disabled(A(c, 0))); }

BRIDGE(b_ATSFontSetEnabled)
{
    uint32_t font = A(c, 0);
    if (!s32_font_valid(font)) FAIL(c, INVALID_FONT);
    int enable = (uint8_t)A(c, 2) != 0;
    for (int k = 0; k < disabled_count; ++k) {
        if (disabled[k] != font) continue;
        if (enable) disabled[k] = disabled[--disabled_count];
        FAIL(c, noErr);
    }
    if (!enable) {
        disabled = realloc(disabled, ((size_t)disabled_count + 1) * sizeof(*disabled));
        disabled[disabled_count++] = font;
    }
    R32(c, noErr);
}

static const uint8_t *table(CFDataRef t, uint32_t need)
{
    return t && (uint32_t)CFDataGetLength(t) >= need ? CFDataGetBytePtr(t) : NULL;
}

static int16_t s16(const uint8_t *p) { return (int16_t)((uint16_t)p[0] << 8 | p[1]); }
static uint16_t u16(const uint8_t *p) { return (uint16_t)((uint16_t)p[0] << 8 | p[1]); }

static void put_float(uint32_t at, double v)
{
    float f = (float)v;
    uint32_t w;
    memcpy(&w, &f, 4);
    gw32(at, w);
}

static void metrics(struct gcall *c, int vertical)
{
    uint32_t out = A(c, 2);
    if (!out) FAIL(c, paramErr);
    if (!s32_font_valid(A(c, 0))) FAIL(c, INVALID_FONT);
    CTFontRef f = s32_font_create(A(c, 0), 1, 0);
    if (!f) FAIL(c, INVALID_FONT);
    CFDataRef head = CTFontCopyTable(f, 'head', 0), hhea = CTFontCopyTable(f, vertical ? 'vhea' : 'hhea', 0);
    CFDataRef os2 = CTFontCopyTable(f, 'OS/2', 0), post = CTFontCopyTable(f, 'post', 0);
    if (vertical && !hhea) hhea = CTFontCopyTable(f, 'hhea', 0);
    const uint8_t *h = table(head, 54), *hh = table(hhea, 36), *o = table(os2, 90), *p = table(post, 16);
    double em = h && u16(h + 18) ? u16(h + 18) : 1000;
    double v[15] = {0};
    v[1] = hh ? s16(hh + 4) / em : CTFontGetAscent(f);
    v[2] = hh ? s16(hh + 6) / em : -CTFontGetDescent(f);
    v[3] = hh ? s16(hh + 8) / em : CTFontGetLeading(f);
    v[4] = o ? s16(o + 2) / em : 0;
    v[5] = hh ? u16(hh + 10) / em : 0;
    v[6] = hh ? s16(hh + 12) / em : 0;
    v[7] = hh ? s16(hh + 14) / em : 0;
    v[10] = o && u16(o) >= 2 && CFDataGetLength(os2) >= 90 ? s16(o + 88) / em : CTFontGetCapHeight(f);
    v[11] = o && u16(o) >= 2 && CFDataGetLength(os2) >= 88 ? s16(o + 86) / em : CTFontGetXHeight(f);
    v[12] = p ? (double)(int32_t)(((uint32_t)p[4] << 24) | ((uint32_t)p[5] << 16) | ((uint32_t)p[6] << 8) | p[7]) / 65536.0
              : CTFontGetSlantAngle(f);
    v[13] = p ? s16(p + 8) / em : CTFontGetUnderlinePosition(f);
    v[14] = p ? s16(p + 10) / em : CTFontGetUnderlineThickness(f);
    gw32(out, 0);
    for (int k = 1; k < 15; ++k) put_float(out + 4 * (uint32_t)k, v[k]);
    if (head) CFRelease(head);
    if (hhea) CFRelease(hhea);
    if (os2) CFRelease(os2);
    if (post) CFRelease(post);
    CFRelease(f);
    R32(c, noErr);
}

BRIDGE(b_ATSFontGetHorizontalMetrics) { metrics(c, 0); }
BRIDGE(b_ATSFontGetVerticalMetrics) { metrics(c, 1); }

BRIDGE(b_ATSFontGetFontFamilyResource)
{
    if (!s32_font_valid(A(c, 0))) FAIL(c, INVALID_FONT);
    if (A(c, 3)) gw32(A(c, 3), 0);
    R32(c, (uint32_t)resNotFound);
}

static struct container *container_of(uint32_t h)
{
    struct container *k = h && handle_is(h) ? handle_host(h) : NULL;
    return k && k->magic == CONTAINER_MAGIC ? k : NULL;
}


static uint32_t container_for_url(CFURLRef url, int activated)
{
    for (int k = 0; k < known_count; ++k) {
        if (known[k]->url && CFEqual(known[k]->url, url)) {
            if (activated) known[k]->activated = 1;
            return handle_for_opaque(known[k]);
        }
    }
    struct container *k = calloc(1, sizeof(*k));
    k->magic = CONTAINER_MAGIC;
    k->url = CFRetain(url);
    k->activated = activated;
    known = realloc(known, ((size_t)known_count + 1) * sizeof(*known));
    known[known_count++] = k;
    return handle_for_opaque(k);
}

static void notify_all(void);

BRIDGE(b_ATSFontActivateFromFileReference)
{
    char path[PATH_MAX];
    struct stat st;
    uint32_t out = A(c, 5);
    if (!A(c, 0)) FAIL(c, paramErr);
    const char *p = s32_fsref_path(A(c, 0));
    if (!p || strlcpy(path, p, sizeof(path)) >= sizeof(path) || stat(path, &st) != 0) FAIL(c, fnfErr);
    s32_real_font(path, sizeof(path));
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), S_ISDIR(st.st_mode));
    if (!url || !each_file(url, CTFontManagerRegisterFontsForURL)) {
        if (url) CFRelease(url);
        FAIL(c, kATSInvalidFontAccess);
    }
    uint32_t container = container_for_url(url, 1);
    if (out) gw32(out, container);
    CFRelease(url);
    notify_all();
    R32(c, noErr);
}

BRIDGE(b_ATSFontActivateFromMemory)
{
    uint32_t data = A(c, 0), size = A(c, 1), out = A(c, 6);
    if (!data || !size) FAIL(c, paramErr);
    CFDataRef bytes = CFDataCreate(NULL, AP(c, 0), (CFIndex)size);
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(bytes);
    CFRelease(bytes);
    CGFontRef font = provider ? CGFontCreateWithDataProvider(provider) : NULL;
    if (provider) CGDataProviderRelease(provider);
    CFErrorRef error = NULL;
    if (!font || !CTFontManagerRegisterGraphicsFont(font, &error)) {
        if (error) CFRelease(error);
        if (font) CGFontRelease(font);
        FAIL(c, kATSInvalidFontAccess);
    }
    struct container *k = calloc(1, sizeof(*k));
    k->magic = CONTAINER_MAGIC;
    k->memory = font;
    k->activated = 1;
    known = realloc(known, ((size_t)known_count + 1) * sizeof(*known));
    known[known_count++] = k;
    uint32_t container = handle_for_opaque(k);
    if (out) gw32(out, container);
    notify_all();
    R32(c, noErr);
}

BRIDGE(b_ATSFontDeactivate)
{
    struct container *k = container_of(A(c, 0));
    if (!k) FAIL(c, INVALID_CONTAINER);
    if (!k->activated) FAIL(c, noErr);
    CFErrorRef error = NULL;
    uint32_t *fonts, n = container_fonts(k, &fonts);
    int ok = k->memory ? CTFontManagerUnregisterGraphicsFont(k->memory, &error)
                       : each_file(k->url, CTFontManagerUnregisterFontsForURL);
    if (error) CFRelease(error);
    for (uint32_t i = 0; ok && i < n; ++i) s32_font_retire(fonts[i]);
    free(fonts);
    if (!ok) FAIL(c, INVALID_CONTAINER);
    k->activated = 0;
    notify_all();
    R32(c, noErr);
}

BRIDGE(b_ATSFontGetContainer)
{
    uint32_t out = A(c, 2);
    if (!out) FAIL(c, paramErr);
    gw32(out, 0);
    if (!s32_font_valid(A(c, 0))) FAIL(c, INVALID_FONT);
    CTFontRef f = s32_font_create(A(c, 0), 12, 0);
    CFURLRef url = f ? CTFontCopyAttribute(f, kCTFontURLAttribute) : NULL;
    if (f) CFRelease(f);
    if (!url) FAIL(c, INVALID_CONTAINER);
    gw32(out, container_for_url(url, 0));
    CFRelease(url);
    R32(c, noErr);
}

BRIDGE(b_ATSFontGetContainerFromFileReference)
{
    char path[PATH_MAX];
    struct stat st;
    uint32_t out = A(c, 3);
    if (!A(c, 0) || !out) FAIL(c, paramErr);
    gw32(out, 0);
    const char *p = s32_fsref_path(A(c, 0));
    if (!p || strlcpy(path, p, sizeof(path)) >= sizeof(path) || stat(path, &st) != 0) FAIL(c, fnfErr);
    s32_real_font(path, sizeof(path));
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), S_ISDIR(st.st_mode));
    CFArrayRef fonts = url ? CTFontManagerCreateFontDescriptorsFromURL(url) : NULL;
    int any = fonts && CFArrayGetCount(fonts) > 0;
    if (fonts) CFRelease(fonts);
    if (any) gw32(out, container_for_url(url, 0));
    if (url) CFRelease(url);
    R32(c, any ? noErr : (uint32_t)INVALID_CONTAINER);
}

BRIDGE(b_ATSFontFindFromContainer)
{
    struct container *k = container_of(A(c, 0));
    if (!k) FAIL(c, INVALID_CONTAINER);
    uint32_t *fonts, n = container_fonts(k, &fonts);
    for (uint32_t i = 0; A(c, 3) && i < n && i < A(c, 2); ++i) gw32(A(c, 3) + 4 * i, fonts[i]);
    free(fonts);
    if (A(c, 4)) gw32(A(c, 4), n);
    R32(c, noErr);
}

static int valid_setting(uint32_t s) { return s == 0 || s == 1 || s == 2 || s == 4; }

BRIDGE(b_ATSFontGetGlobalAutoActivationSetting) { R32(c, (uint32_t)global_setting); }

BRIDGE(b_ATSFontSetGlobalAutoActivationSetting)
{
    if (!valid_setting(A(c, 0)) || A(c, 0) == 0) FAIL(c, paramErr);
    global_setting = (int)A(c, 0);
    R32(c, noErr);
}

BRIDGE(b_ATSFontGetAutoActivationSettingForApplication) { R32(c, (uint32_t)app_setting); }

BRIDGE(b_ATSFontSetAutoActivationSettingForApplication)
{
    if (!valid_setting(A(c, 0))) FAIL(c, paramErr);
    app_setting = (int)A(c, 0);
    R32(c, noErr);
}

struct subscriber {
    uint32_t magic, callback, refcon, handle;
};

static struct subscriber **subscribers;
static int subscriber_count;

static void deliver(CFRunLoopTimerRef timer, void *info)
{
    for (int k = 0; k < subscriber_count; ++k) {
        struct subscriber *s = subscribers[k];
        uint32_t args[2] = {0, s->refcon};
        cpu_call(s->callback, args, 2);
    }
}

static void notify_all(void)
{
    if (!subscriber_count) return;
    CFRunLoopTimerRef t = CFRunLoopTimerCreate(NULL, CFAbsoluteTimeGetCurrent(), 0, 0, 0, deliver, NULL);
    CFRunLoopAddTimer(CFRunLoopGetMain(), t, kCFRunLoopCommonModes);
    CFRelease(t);
    CFRunLoopWakeUp(CFRunLoopGetMain());
}

BRIDGE(b_ATSFontNotificationSubscribe)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    struct subscriber *s = calloc(1, sizeof(*s));
    s->magic = NOTE_MAGIC;
    s->callback = A(c, 0);
    s->refcon = A(c, 2);
    s->handle = handle_for_opaque(s);
    subscribers = realloc(subscribers, ((size_t)subscriber_count + 1) * sizeof(*subscribers));
    subscribers[subscriber_count++] = s;
    if (A(c, 3)) gw32(A(c, 3), s->handle);
    R32(c, noErr);
}

BRIDGE(b_ATSFontNotificationUnsubscribe)
{
    for (int k = 0; k < subscriber_count; ++k) {
        struct subscriber *s = subscribers[k];
        if (s->handle != A(c, 0)) continue;
        subscribers[k] = subscribers[--subscriber_count];
        s->magic = 0;
        handle_drop(s->handle);
        free(s);
        FAIL(c, noErr);
    }
    R32(c, (uint32_t)paramErr);
}

BRIDGE(b_ATSFontNotify)
{
    if (A(c, 0) != kATSFontNotifyActionFontsChanged && A(c, 0) != kATSFontNotifyActionDirectoriesChanged) FAIL(c, paramErr);
    notify_all();
    R32(c, noErr);
}

extern CFRunLoopSourceRef s32_host_ATSCreateFontQueryRunLoopSource(CFIndex, CFIndex, ATSFontQueryCallback,
                                                                     const ATSFontQuerySourceContext *)
    __asm("_ATSCreateFontQueryRunLoopSource");

struct query {
    uint32_t callout, refcon;
};

static CFPropertyListRef query_callout(ATSFontQueryMessageID msgid, CFPropertyListRef data, void *info)
{
    struct query *q = info;
    uint32_t args[3] = {(uint32_t)msgid, s32_cf_to_guest(data), q->refcon};
    CFPropertyListRef out = s32_cf_from_guest((uint32_t)cpu_call(q->callout, args, 3));
    return out ? CFRetain(out) : NULL;
}

BRIDGE(b_ATSCreateFontQueryRunLoopSource)
{
    uint32_t ctx = A(c, 3);
    if (!A(c, 2)) FAIL(c, 0);
    struct query *q = calloc(1, sizeof(*q));
    q->callout = A(c, 2);
    q->refcon = ctx ? gr32(ctx + 4) : 0;
    uint32_t retain = ctx ? gr32(ctx + 8) : 0;
    if (retain) {
        uint32_t args[1] = {q->refcon};
        q->refcon = (uint32_t)cpu_call(retain, args, 1);
    }
    ATSFontQuerySourceContext host = {0, q, NULL, NULL};
    CFRunLoopSourceRef source = s32_host_ATSCreateFontQueryRunLoopSource((CFIndex)(int32_t)A(c, 0), (CFIndex)(int32_t)A(c, 1),
                                                               query_callout, &host);
    R32(c, source ? cf_give(source) : 0);
}

static const struct bridge_def defs[] = {
    BFN("_ATSFontIteratorCreate", b_ATSFontIteratorCreate),
    BFN("_ATSFontIteratorReset", b_ATSFontIteratorReset),
    BFN("_ATSFontIteratorNext", b_ATSFontIteratorNext),
    BFN("_ATSFontIteratorRelease", b_ATSFontIteratorRelease),
    BFN("_ATSFontFamilyIteratorCreate", b_ATSFontFamilyIteratorCreate),
    BFN("_ATSFontFamilyIteratorReset", b_ATSFontFamilyIteratorReset),
    BFN("_ATSFontFamilyIteratorNext", b_ATSFontFamilyIteratorNext),
    BFN("_ATSFontFamilyIteratorRelease", b_ATSFontFamilyIteratorRelease),
    BFN("_ATSFontApplyFunction", b_ATSFontApplyFunction),
    BFN("_ATSFontFamilyApplyFunction", b_ATSFontFamilyApplyFunction),
    BFN("_ATSFontFamilyFindFromName", b_ATSFontFamilyFindFromName),
    BFN("_ATSFontFamilyFindFromQuickDrawName", b_ATSFontFamilyFindFromQuickDrawName),
    BFN("_ATSFontFamilyGetName", b_ATSFontFamilyGetName),
    BFN("_ATSFontFamilyGetQuickDrawName", b_ATSFontFamilyGetQuickDrawName),
    BFN("_ATSFontFamilyGetEncoding", b_ATSFontFamilyGetEncoding),
    BFN("_ATSFontFamilyGetGeneration", b_ATSFontFamilyGetGeneration),
    BFN("_ATSGetGeneration", b_ATSGetGeneration),
    BFN("_ATSFontGetGeneration", b_ATSFontGetGeneration),
    BFN("_ATSFontFindFromName", b_ATSFontFindFromName),
    BFN("_ATSFontGetName", b_ATSFontGetName),
    BFN("_ATSFontIsEnabled", b_ATSFontIsEnabled),
    BFN("_ATSFontSetEnabled", b_ATSFontSetEnabled),
    BFN("_ATSFontGetHorizontalMetrics", b_ATSFontGetHorizontalMetrics),
    BFN("_ATSFontGetVerticalMetrics", b_ATSFontGetVerticalMetrics),
    BFN("_ATSFontGetFontFamilyResource", b_ATSFontGetFontFamilyResource),
    BFN("_ATSFontActivateFromFileReference", b_ATSFontActivateFromFileReference),
    BFN("_ATSFontActivateFromMemory", b_ATSFontActivateFromMemory),
    BFN("_ATSFontDeactivate", b_ATSFontDeactivate),
    BFN("_ATSFontGetContainer", b_ATSFontGetContainer),
    BFN("_ATSFontGetContainerFromFileReference", b_ATSFontGetContainerFromFileReference),
    BFN("_ATSFontFindFromContainer", b_ATSFontFindFromContainer),
    BFN("_ATSFontGetGlobalAutoActivationSetting", b_ATSFontGetGlobalAutoActivationSetting),
    BFN("_ATSFontSetGlobalAutoActivationSetting", b_ATSFontSetGlobalAutoActivationSetting),
    BFN("_ATSFontGetAutoActivationSettingForApplication", b_ATSFontGetAutoActivationSettingForApplication),
    BFN("_ATSFontSetAutoActivationSettingForApplication", b_ATSFontSetAutoActivationSettingForApplication),
    BFN("_ATSFontNotificationSubscribe", b_ATSFontNotificationSubscribe),
    BFN("_ATSFontNotificationUnsubscribe", b_ATSFontNotificationUnsubscribe),
    BFN("_ATSFontNotify", b_ATSFontNotify),
    BFN("_ATSCreateFontQueryRunLoopSource", b_ATSCreateFontQueryRunLoopSource),
};

void atsfont_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
