#include <ApplicationServices/ApplicationServices.h>
#include <CoreText/CoreText.h>

#include "bridge.h"
#include "carbon_files.h"
#include "font_files.h"
#include "fonts.h"
#include "handles.h"
#include "window.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

extern uint32_t s32_host_ATSFontFindFromPostScriptName(CFStringRef name, uint32_t options)
    __asm("_ATSFontFindFromPostScriptName");

enum { SYSTEM_ID = 1024, FIRST_DYNAMIC_ID, APPLICATION_ID = 3, SYMBOL_ID = 23, DEFAULT_SIZE = 13 };

struct face {
    uint32_t ref;
    CFStringRef postscript;
    CTFontDescriptorRef descriptor;
    int family;
    int style;
    double weight, width;
    uint32_t generation;
    int active;
    uint32_t format;
    int lowest;
    int container_state;
    char *container;
    CGFontRef cg;
};

struct family {
    CFStringRef name;
    CFStringRef roman;
    int16_t id;
    int named;
    uint32_t generation;
};

static const struct {
    const char *name;
    int16_t id;
} classic_fonts[] = {
    {"New York", 2}, {"Geneva", 3}, {"Monaco", 4}, {"Venice", 5}, {"London", 6},
    {"Athens", 7}, {"San Francisco", 8}, {"Toronto", 9}, {"Cairo", 11}, {"Los Angeles", 12},
    {"Times", 20}, {"Helvetica", 21}, {"Courier", 22}, {"Symbol", 23}, {"Mobile", 24}, {"Lucida Grande", SYSTEM_ID},
};

static const char *const unlisted_fonts[] = {
    "Times-Roman", "Times-Bold", "Times-Italic", "Times-BoldItalic",
    "Courier", "Courier-Bold", "Courier-Oblique", "Courier-BoldOblique",
    "HiraKakuPro-W3", "HiraKakuPro-W6", "HiraMinPro-W3", "HiraMinPro-W6", "HiraMaruPro-W4", "HiraKakuStd-W8",
};

static CFMutableArrayRef unlisted_names, unlisted_families;

static void find_unlisted(void)
{
    unlisted_names = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    unlisted_families = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    for (size_t k = 0; k < sizeof(unlisted_fonts) / sizeof(unlisted_fonts[0]); ++k) {
        CFStringRef ps = CFStringCreateWithCString(NULL, unlisted_fonts[k], kCFStringEncodingASCII);
        CTFontRef font = s32_font_installed(ps) ? s32_font_named(ps, 12, NULL) : NULL;
        CFStringRef name = font ? CTFontCopyPostScriptName(font) : NULL, family = font ? CTFontCopyFamilyName(font) : NULL;
        if (name && CFEqual(name, ps)) CFArrayAppendValue(unlisted_names, ps);
        if (name && CFEqual(name, ps) && family && !CFArrayContainsValue(unlisted_families, CFRangeMake(0, CFArrayGetCount(unlisted_families)), family))
            CFArrayAppendValue(unlisted_families, family);
        if (name) CFRelease(name);
        if (family) CFRelease(family);
        if (font) CFRelease(font);
        CFRelease(ps);
    }
}

CFArrayRef s32_fonts_with_unlisted(CFArrayRef names, int by_family)
{
    static pthread_once_t found = PTHREAD_ONCE_INIT;
    pthread_once(&found, find_unlisted);
    CFArrayRef more = by_family ? unlisted_families : unlisted_names;
    CFMutableArrayRef all = names ? CFArrayCreateMutableCopy(NULL, 0, names) : CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    CFRange range = CFRangeMake(0, CFArrayGetCount(all));
    for (CFIndex k = 0; k < CFArrayGetCount(more); ++k) {
        CFStringRef name = CFArrayGetValueAtIndex(more, k);
        if (!CFArrayContainsValue(all, range, name)) CFArrayAppendValue(all, name);
    }
    return all;
}

BRIDGE(b_CTFontManagerCopyAvailableFontFamilyNames)
{
    CFArrayRef names = CTFontManagerCopyAvailableFontFamilyNames();
    R32(c, s32_cf_to_guest(s32_fonts_with_unlisted(names, 1)));
    if (names) CFRelease(names);
}

BRIDGE(b_CTFontManagerCopyAvailablePostScriptNames)
{
    CFArrayRef names = CTFontManagerCopyAvailablePostScriptNames();
    R32(c, s32_cf_to_guest(s32_fonts_with_unlisted(names, 0)));
    if (names) CFRelease(names);
}

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static pthread_once_t once = PTHREAD_ONCE_INIT;
static struct face *faces;
static int face_count, face_capacity;
static struct family *families;
static int family_count, family_capacity;
static int system_family = -1, application_family = -1;
static int16_t next_id = FIRST_DYNAMIC_ID;
static uint32_t generation = 1;
static uint32_t list_changes = 1; /* every font that becomes active or stops being so */
static UniChar mac_roman[256];

static int find_family(CFStringRef name)
{
    for (int k = 0; k < family_count; ++k) {
        if (CFStringCompare(families[k].name, name, kCFCompareCaseInsensitive) == kCFCompareEqualTo) return k;
    }
    return -1;
}

static int add_family(CFStringRef name)
{
    int k = find_family(name);
    if (k >= 0) return k;
    if (family_count == family_capacity) {
        family_capacity = family_capacity ? family_capacity * 2 : 256;
        families = realloc(families, (size_t)family_capacity * sizeof(*families));
    }
    families[family_count] = (struct family){CFStringCreateCopy(NULL, name), NULL, 0, 0, generation};
    return family_count++;
}

static int find_face(uint32_t ref)
{
    for (int k = 0; k < face_count; ++k) {
        if (faces[k].active && faces[k].ref == ref) return k;
    }
    return -1;
}

static double number(CFDictionaryRef traits, CFStringRef key)
{
    CFNumberRef value = traits ? CFDictionaryGetValue(traits, key) : NULL;
    double v = 0;
    if (value) CFNumberGetValue(value, kCFNumberDoubleType, &v);
    return v;
}

static int add_face(uint32_t ref, CFStringRef postscript, CFStringRef family, CFDictionaryRef traits,
                    CTFontDescriptorRef descriptor)
{
    int k = find_face(ref);
    if (k >= 0) return k;
    if (face_count == face_capacity) {
        face_capacity = face_capacity ? face_capacity * 2 : 1024;
        faces = realloc(faces, (size_t)face_capacity * sizeof(*faces));
    }
    uint32_t symbolic = (uint32_t)number(traits, kCTFontSymbolicTrait);
    struct face *f = &faces[face_count];
    memset(f, 0, sizeof(*f));
    f->ref = ref;
    f->postscript = CFStringCreateCopy(NULL, postscript);
    f->descriptor = descriptor ? CFRetain(descriptor) : NULL;
    f->family = add_family(family);
    f->style = (symbolic & kCTFontBoldTrait ? FONT_BOLD : 0) | (symbolic & kCTFontItalicTrait ? FONT_ITALIC : 0);
    f->weight = number(traits, kCTFontWeightTrait);
    f->width = number(traits, kCTFontWidthTrait);
    f->generation = generation;
    f->active = 1;
    ++list_changes;
    f->lowest = -1;
    families[f->family].generation = generation;
    return face_count++;
}

static void add_unlisted(const char *postscript)
{
    CFStringRef ps = CFStringCreateWithCString(NULL, postscript, kCFStringEncodingASCII);
    uint32_t ref = s32_font_installed(ps) ? s32_host_ATSFontFindFromPostScriptName(ps, 0) : 0;
    CTFontRef font = ref && find_face(ref) < 0 ? s32_font_named(ps, 12, NULL) : NULL;
    CFStringRef name = font ? CTFontCopyPostScriptName(font) : NULL;
    if (name && CFEqual(name, ps)) {
        CFStringRef family = CTFontCopyFamilyName(font);
        CFDictionaryRef traits = CTFontCopyTraits(font);
        CTFontDescriptorRef d = CTFontCopyFontDescriptor(font);
        if (family) add_face(ref, ps, family, traits, d);
        if (family) CFRelease(family);
        if (traits) CFRelease(traits);
        if (d) CFRelease(d);
    }
    if (name) CFRelease(name);
    if (font) CFRelease(font);
    CFRelease(ps);
}

static int has_faces(int family)
{
    for (int k = 0; k < face_count; ++k) {
        if (faces[k].active && faces[k].family == family) return 1;
    }
    return 0;
}

static void build(void)
{
    for (int b = 0; b < 256; ++b) {
        uint8_t byte = (uint8_t)b;
        CFStringRef s = CFStringCreateWithBytes(NULL, &byte, 1, kCFStringEncodingMacRoman, false);
        mac_roman[b] = s && CFStringGetLength(s) ? CFStringGetCharacterAtIndex(s, 0) : (UniChar)b;
        if (s) CFRelease(s);
    }
    CTFontCollectionRef all = CTFontCollectionCreateFromAvailableFonts(NULL);
    CFArrayRef list = all ? CTFontCollectionCreateMatchingFontDescriptors(all) : NULL;
    for (CFIndex i = 0; list && i < CFArrayGetCount(list); ++i) {
        CTFontDescriptorRef d = CFArrayGetValueAtIndex(list, i);
        CFStringRef ps = CTFontDescriptorCopyAttribute(d, kCTFontNameAttribute);
        CFStringRef family = CTFontDescriptorCopyAttribute(d, kCTFontFamilyNameAttribute);
        CFDictionaryRef traits = CTFontDescriptorCopyAttribute(d, kCTFontTraitsAttribute);
        uint32_t ref = ps && family ? s32_host_ATSFontFindFromPostScriptName(ps, 0) : 0;
        if (ref) add_face(ref, ps, family, traits, d);
        if (ps) CFRelease(ps);
        if (family) CFRelease(family);
        if (traits) CFRelease(traits);
    }
    if (list) CFRelease(list);
    if (all) CFRelease(all);
    for (size_t k = 0; k < sizeof(unlisted_fonts) / sizeof(unlisted_fonts[0]); ++k) add_unlisted(unlisted_fonts[k]);
    for (size_t k = 0; k < sizeof(classic_fonts) / sizeof(classic_fonts[0]); ++k) {
        CFStringRef name = CFStringCreateWithCString(NULL, classic_fonts[k].name, kCFStringEncodingMacRoman);
        int f = find_family(name);
        CFRelease(name);
        if (f < 0 || !has_faces(f)) continue;
        families[f].id = classic_fonts[k].id;
        families[f].named = 1;
        if (classic_fonts[k].id == APPLICATION_ID) application_family = f;
    }
    static const char *const system_names[] = {"Lucida Grande", "Helvetica"};
    for (size_t k = 0; k < 2 && system_family < 0; ++k) {
        CFStringRef name = CFStringCreateWithCString(NULL, system_names[k], kCFStringEncodingMacRoman);
        int f = find_family(name);
        for (int i = 0; f >= 0 && i < face_count; ++i) {
            if (faces[i].family == f) system_family = f;
        }
        CFRelease(name);
    }
    if (system_family < 0 && face_count) system_family = faces[0].family;
    if (application_family < 0) application_family = system_family;
}

static void ensure(void) { pthread_once(&once, build); }

const UniChar *s32_mac_roman(void)
{
    ensure();
    return mac_roman;
}

static int16_t name_family(int f)
{
    if (!families[f].named) {
        families[f].id = next_id++;
        families[f].named = 1;
    }
    return families[f].id;
}

static int family_of_id(int16_t id)
{
    if (id == 0) return system_family;
    if (id == 1) return application_family;
    for (int k = 0; k < family_count; ++k) {
        if (families[k].named && families[k].id == id) return k;
    }
    return -1;
}

static double face_score(const struct face *f)
{
    return fabs(f->weight - (f->style & FONT_BOLD ? 0.4 : 0.0)) + fabs(f->width);
}

static int pick_face(int family, int want)
{
    int best = -1;
    double best_score = 0;
    want &= FONT_BOLD | FONT_ITALIC;
    for (int k = 0; k < face_count; ++k) {
        const struct face *f = &faces[k];
        if (!f->active || f->family != family) continue;
        double score = 0;
        for (int bit = FONT_BOLD; bit <= FONT_ITALIC; bit <<= 1) {
            if ((f->style & bit) != (want & bit)) score += want & bit ? 10 : 20;
        }
        score += face_score(f);
        if (best < 0 || score < best_score) {
            best = k;
            best_score = score;
        }
    }
    return best;
}

static int face_for_family(int family, int style, int *intrinsic)
{
    if (family < 0 || !has_faces(family)) family = application_family;
    int k = family >= 0 ? pick_face(family, style) : -1;
    if (intrinsic) *intrinsic = k >= 0 ? faces[k].style & (style & (FONT_BOLD | FONT_ITALIC)) : 0;
    return k;
}

static uint32_t font_for_family(int family, int style, int *intrinsic)
{
    int k = face_for_family(family, style, intrinsic);
    return k >= 0 ? faces[k].ref : 0;
}

int s32_font_valid(uint32_t font)
{
    ensure();
    pthread_mutex_lock(&lock);
    int k = font ? find_face(font) : -1;
    pthread_mutex_unlock(&lock);
    return k >= 0;
}

int s32_font_style(uint32_t font)
{
    ensure();
    pthread_mutex_lock(&lock);
    int k = find_face(font);
    int style = k >= 0 ? faces[k].style : 0;
    pthread_mutex_unlock(&lock);
    return style;
}

uint32_t s32_font_for_family(int16_t family, int style, int *intrinsic)
{
    ensure();
    pthread_mutex_lock(&lock);
    uint32_t font = font_for_family(family_of_id(family), style, intrinsic);
    pthread_mutex_unlock(&lock);
    return font;
}

int s32_font_family_assigned(int16_t family)
{
    ensure();
    pthread_mutex_lock(&lock);
    int f = family_of_id(family);
    pthread_mutex_unlock(&lock);
    return f >= 0;
}

uint32_t s32_font_restyled(uint32_t font, int style, int *intrinsic)
{
    ensure();
    pthread_mutex_lock(&lock);
    int k = find_face(font);
    uint32_t out = font;
    if (k >= 0 && (style & (FONT_BOLD | FONT_ITALIC))) {
        int want = style | (faces[k].style & (FONT_BOLD | FONT_ITALIC));
        out = font_for_family(faces[k].family, want, NULL);
        int j = find_face(out);
        if (intrinsic) *intrinsic = j >= 0 ? faces[j].style & want : 0;
    } else if (intrinsic) {
        *intrinsic = k >= 0 ? faces[k].style : 0;
    }
    pthread_mutex_unlock(&lock);
    return out;
}

uint32_t s32_font_system(void) { return s32_font_for_family(0, 0, NULL); }

static uint32_t known_font(CFStringRef ps, CFStringRef family, CFDictionaryRef traits, CTFontDescriptorRef descriptor)
{
    uint32_t ref = 0;
    pthread_mutex_lock(&lock);
    for (int k = 0; k < face_count && !ref; ++k) {
        if (faces[k].active && CFEqual(faces[k].postscript, ps)) ref = faces[k].ref;
    }
    pthread_mutex_unlock(&lock);
    if (ref) return ref;
    ref = s32_host_ATSFontFindFromPostScriptName(ps, 0);
    if (ref && family) {
        pthread_mutex_lock(&lock);
        add_face(ref, ps, family, traits, descriptor);
        pthread_mutex_unlock(&lock);
    }
    return family ? ref : 0;
}

void s32_font_retire(uint32_t font)
{
    pthread_mutex_lock(&lock);
    int k = find_face(font);
    if (k >= 0 && !s32_font_installed(faces[k].postscript)) {
        faces[k].active = 0;
        ++list_changes;
        faces[k].generation = ++generation;
        families[faces[k].family].generation = generation;
    }
    pthread_mutex_unlock(&lock);
}

uint32_t s32_font_from_ctfont(CTFontRef font)
{
    ensure();
    if (!font) return 0;
    CFStringRef ps = CTFontCopyPostScriptName(font);
    CFStringRef family = CTFontCopyFamilyName(font);
    CFDictionaryRef traits = CTFontCopyTraits(font);
    CTFontDescriptorRef descriptor = CTFontCopyFontDescriptor(font);
    uint32_t ref = ps ? known_font(ps, family, traits, descriptor) : 0;
    if (ps) CFRelease(ps);
    if (family) CFRelease(family);
    if (traits) CFRelease(traits);
    if (descriptor) CFRelease(descriptor);
    return ref;
}

CTFontRef s32_font_create(uint32_t font, double size, int synthetic)
{
    ensure();
    pthread_mutex_lock(&lock);
    int k = find_face(font);
    if (k < 0) k = find_face(font_for_family(system_family, 0, NULL));
    CFStringRef ps = k >= 0 ? CFRetain(faces[k].postscript) : NULL;
    pthread_mutex_unlock(&lock);
    if (!ps) return NULL;
    CGAffineTransform shear = CGAffineTransformMake(1, 0, 0.25, 1, 0, 0);
    CTFontRef out = s32_font_named(ps, size > 0 ? size : 12, synthetic & FONT_ITALIC ? &shear : NULL);
    CFRelease(ps);
    return out;
}

static CTFontRef face_font(int k)
{
    if (faces[k].descriptor) return s32_font_described(faces[k].descriptor, 12);
    return s32_font_named(faces[k].postscript, 12, NULL);
}

static int has_table(CFArrayRef tags, uint32_t tag)
{
    for (CFIndex i = 0; tags && i < CFArrayGetCount(tags); ++i) {
        if ((uint32_t)(uintptr_t)CFArrayGetValueAtIndex(tags, i) == tag) return 1;
    }
    return 0;
}

static uint32_t face_format(int k)
{
    if (faces[k].format) return faces[k].format;
    CTFontRef font = face_font(k);
    CFArrayRef tags = font ? CTFontCopyAvailableTables(font, kCTFontTableOptionNoOptions) : NULL;
    CFNumberRef kind = font ? CTFontCopyAttribute(font, kCTFontFormatAttribute) : NULL;
    int format = 0;
    if (kind) CFNumberGetValue(kind, kCFNumberIntType, &format);
    if (has_table(tags, 'CFF ') || has_table(tags, 'CFF2')) faces[k].format = 'OTTO';
    else if (format == kCTFontFormatPostScript) faces[k].format = 'typ1';
    else faces[k].format = 'true';
    if (kind) CFRelease(kind);
    if (tags) CFRelease(tags);
    if (font) CFRelease(font);
    return faces[k].format;
}

static void canonical_path(const char *path, char *out, size_t size)
{
    char real[PATH_MAX];
    snprintf(out, size, "%s", realpath(path, real) ? real : path);
    s32_real_font(out, size);
}

static const char *face_container(int k)
{
    if (!faces[k].container_state) {
        CFURLRef url = faces[k].descriptor ? CTFontDescriptorCopyAttribute(faces[k].descriptor, kCTFontURLAttribute)
                                           : NULL;
        if (!url) {
            CTFontRef font = face_font(k);
            url = font ? CTFontCopyAttribute(font, kCTFontURLAttribute) : NULL;
            if (font) CFRelease(font);
        }
        char path[PATH_MAX], canonical[PATH_MAX];
        if (url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path))) {
            canonical_path(path, canonical, sizeof(canonical));
            faces[k].container = strdup(canonical);
            faces[k].container_state = 1;
        } else {
            faces[k].container_state = -1;
        }
        if (url) CFRelease(url);
    }
    return faces[k].container;
}

static int face_lowest_size(int k)
{
    if (faces[k].lowest < 0) {
        CTFontRef font = face_font(k);
        CFDataRef head = font ? CTFontCopyTable(font, 'head', kCTFontTableOptionNoOptions) : NULL;
        faces[k].lowest = 0;
        if (head && CFDataGetLength(head) >= 48) {
            const uint8_t *p = CFDataGetBytePtr(head);
            faces[k].lowest = p[46] << 8 | p[47];
        }
        if (head) CFRelease(head);
        if (font) CFRelease(font);
    }
    return faces[k].lowest;
}

static CFStringRef pascal_string(uint32_t address)
{
    if (!address) return CFStringCreateWithCString(NULL, "", kCFStringEncodingMacRoman);
    return CFStringCreateWithBytes(NULL, (const UInt8 *)g2h(address + 1), gr8(address), kCFStringEncodingMacRoman,
                                   false);
}

static void render_pascal(CFStringRef name, uint8_t *p)
{
    CFIndex used = 0;
    if (name)
        CFStringGetBytes(name, CFRangeMake(0, CFStringGetLength(name)), kCFStringEncodingMacRoman, '?', false, p + 1,
                         255, &used);
    p[0] = (uint8_t)used;
}

static void write_pascal(uint32_t out, CFStringRef name)
{
    if (out) render_pascal(name, g2h(out));
}

static CFStringRef roman_name(int f)
{
    if (!families[f].roman) {
        uint8_t p[256];
        render_pascal(families[f].name, p);
        families[f].roman = CFStringCreateWithBytes(NULL, p + 1, p[0], kCFStringEncodingMacRoman, false);
    }
    return families[f].roman;
}

static int lookup_family(CFStringRef name)
{
    int f = find_family(name);
    for (int k = 0; f < 0 && k < family_count; ++k) {
        CFStringRef roman = roman_name(k);
        if (roman && CFStringCompare(roman, name, kCFCompareCaseInsensitive) == kCFCompareEqualTo) f = k;
    }
    return f;
}

static int16_t family_from_name(uint32_t address)
{
    ensure();
    CFStringRef name = pascal_string(address);
    if (!name) return kInvalidFontFamily;
    pthread_mutex_lock(&lock);
    int f = lookup_family(name);
    CFRange regular = CFStringFind(name, CFSTR(" Regular"), kCFCompareBackwards | kCFCompareAnchored | kCFCompareCaseInsensitive);
    if (f < 0 && regular.length && regular.location > 0) {
        CFStringRef family = CFStringCreateWithSubstring(NULL, name, CFRangeMake(0, regular.location));
        f = lookup_family(family);
        CFRelease(family);
    }
    int16_t id = f >= 0 && has_faces(f) ? name_family(f) : kInvalidFontFamily;
    pthread_mutex_unlock(&lock);
    CFRelease(name);
    return id;
}

static CFStringRef family_name(int16_t id)
{
    ensure();
    pthread_mutex_lock(&lock);
    int f = family_of_id(id);
    CFStringRef name = f >= 0 ? CFRetain(families[f].name) : NULL;
    pthread_mutex_unlock(&lock);
    return name;
}

BRIDGE(b_GetFNum)
{
    int16_t id = family_from_name(A(c, 0));
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)(id == kInvalidFontFamily ? 0 : id));
}

BRIDGE(b_GetFontName)
{
    CFStringRef name = family_name((int16_t)A(c, 0));
    write_pascal(A(c, 1), name);
    if (name) CFRelease(name);
}

BRIDGE(b_FMGetFontFamilyFromName) { R32(c, (uint32_t)(int32_t)family_from_name(A(c, 0))); }

BRIDGE(b_FMGetFontFamilyName)
{
    CFStringRef name = family_name((int16_t)A(c, 0));
    if (!name) {
        R32(c, (uint32_t)kFMInvalidFontFamilyErr);
        return;
    }
    write_pascal(A(c, 1), name);
    CFRelease(name);
    R32(c, noErr);
}

BRIDGE(b_FMGetFontFromFontFamilyInstance)
{
    ensure();
    int16_t id = (int16_t)A(c, 0);
    int style = (int16_t)A(c, 1);
    pthread_mutex_lock(&lock);
    int f = family_of_id(id);
    int intrinsic = 0;
    uint32_t font = f >= 0 ? font_for_family(f, style, &intrinsic) : 0;
    pthread_mutex_unlock(&lock);
    if (!font) {
        if (A(c, 2)) gw32(A(c, 2), 0);
        R32(c, (uint32_t)kFMInvalidFontErr);
        return;
    }
    if (A(c, 2)) gw32(A(c, 2), font);
    if (A(c, 3)) gw16(A(c, 3), (uint16_t)intrinsic);
    R32(c, noErr);
}

BRIDGE(b_FMGetFontFamilyInstanceFromFont)
{
    ensure();
    pthread_mutex_lock(&lock);
    int k = A(c, 0) ? find_face(A(c, 0)) : -1;
    int16_t id = k >= 0 ? name_family(faces[k].family) : 0;
    int style = k >= 0 ? faces[k].style : 0;
    pthread_mutex_unlock(&lock);
    if (k < 0) {
        R32(c, (uint32_t)kFMInvalidFontErr);
        return;
    }
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)id);
    if (A(c, 2)) gw16(A(c, 2), (uint16_t)style);
    R32(c, noErr);
}

BRIDGE(b_FMGetATSFontRefFromFont) { R32(c, A(c, 0)); }
BRIDGE(b_FMGetFontFromATSFontRef) { R32(c, A(c, 0)); }

BRIDGE(b_ATSFontFindFromPostScriptName)
{
    ensure();
    CFStringRef name = s32_cf_from_guest(A(c, 0));
    if (!name || CFGetTypeID(name) != CFStringGetTypeID()) {
        R32(c, 0);
        return;
    }
    uint32_t ref = s32_headless() && !s32_font_installed(name) ? 0 : s32_host_ATSFontFindFromPostScriptName(name, A(c, 1));
    if (ref && !s32_font_valid(ref)) {
        CTFontRef font = s32_font_named(name, 12, NULL);
        if (s32_font_from_ctfont(font) != ref) ref = 0;
        if (font) CFRelease(font);
    }
    R32(c, ref);
}

BRIDGE(b_ATSFontGetPostScriptName)
{
    if (!s32_font_valid(A(c, 0))) {
        if (A(c, 2)) gw32(A(c, 2), 0);
        R32(c, (uint32_t)kATSInvalidFontAccess);
        return;
    }
    pthread_mutex_lock(&lock);
    int k = find_face(A(c, 0));
    CFStringRef name = k >= 0 ? CFRetain(faces[k].postscript) : NULL;
    pthread_mutex_unlock(&lock);
    if (A(c, 2)) gw32(A(c, 2), name ? s32_cf_to_guest(name) : 0);
    else if (name) CFRelease(name);
    R32(c, (uint32_t)(name ? noErr : kATSInvalidFontAccess));
}

BRIDGE(b_CGFontCreateWithPlatformFont)
{
    uint32_t ref = A(c, 0) ? gr32(A(c, 0)) : 0;
    if (!s32_font_valid(ref)) {
        R32(c, 0);
        return;
    }
    CTFontRef font = s32_font_create(ref, 12, 0);
    CGFontRef cg = font ? CTFontCopyGraphicsFont(font, NULL) : NULL;
    if (font) CFRelease(font);
    R32(c, cg ? s32_cf_to_guest(cg) : 0);
}

static int16_t sys_font_fam, ap_font_id, sys_font_size = DEFAULT_SIZE;
static int sys_font_fam_set, ap_font_id_set;

static int16_t low_font(int16_t *cell, int *set, const int *family)
{
    ensure();
    pthread_mutex_lock(&lock);
    if (!*set) *cell = *family >= 0 ? name_family(*family) : 0;
    *set = 1;
    int16_t id = *cell;
    pthread_mutex_unlock(&lock);
    return id;
}

static void set_low_font(int16_t *cell, int *set, int16_t id)
{
    pthread_mutex_lock(&lock);
    *cell = id;
    *set = 1;
    pthread_mutex_unlock(&lock);
}

static int16_t sys_font(void) { return low_font(&sys_font_fam, &sys_font_fam_set, &system_family); }
static int16_t app_font(void) { return low_font(&ap_font_id, &ap_font_id_set, &application_family); }
static int16_t def_size(void) { return sys_font_size > 0 ? sys_font_size : DEFAULT_SIZE; }

int s32_font_default_size(void) { return def_size(); }

int16_t s32_font_app_family(void) { return app_font(); }
int16_t s32_font_sys_family(void) { return sys_font(); }

CFStringRef s32_font_family_copy_name(int16_t id) { return family_name(id); }

int16_t s32_font_family_named(CFStringRef name)
{
    ensure();
    if (!name) return kInvalidFontFamily;
    pthread_mutex_lock(&lock);
    int f = lookup_family(name);
    CFRange regular = CFStringFind(name, CFSTR(" Regular"), kCFCompareBackwards | kCFCompareAnchored | kCFCompareCaseInsensitive);
    if (f < 0 && regular.length && regular.location > 0) {
        CFStringRef family = CFStringCreateWithSubstring(NULL, name, CFRangeMake(0, regular.location));
        f = lookup_family(family);
        CFRelease(family);
    }
    int16_t id = f >= 0 && has_faces(f) ? name_family(f) : kInvalidFontFamily;
    pthread_mutex_unlock(&lock);
    return id;
}

BRIDGE(b_CTFontCreateWithQuickdrawInstance)
{
    ensure();
    int16_t id = A(c, 0) && gr8(A(c, 0)) ? family_from_name(A(c, 0)) : (int16_t)A(c, 1);
    if (!id) id = app_font();
    uint32_t font = !s32_font_family_assigned(id) ? 0 : s32_font_for_family(id, A(c, 2) & (FONT_BOLD | FONT_ITALIC), NULL);
    CTFontRef made = font ? s32_font_create(font, AF(c, 3), 0) : NULL;
    R32(c, made ? s32_cf_to_guest(made) : 0);
}

BRIDGE(b_GetSysFont) { R32(c, (uint32_t)(int32_t)sys_font()); }
BRIDGE(b_GetAppFont) { R32(c, (uint32_t)(int32_t)app_font()); }
BRIDGE(b_GetDefFontSize) { R32(c, (uint32_t)(int32_t)def_size()); }
BRIDGE(b_LMGetSysFontFam) { R32(c, (uint32_t)(int32_t)sys_font()); }
BRIDGE(b_LMGetApFontID) { R32(c, (uint32_t)(int32_t)app_font()); }
BRIDGE(b_LMGetSysFontSize) { R32(c, (uint32_t)(int32_t)sys_font_size); }
BRIDGE(b_LMSetSysFontSize) { sys_font_size = (int16_t)A(c, 0); }

BRIDGE(b_LMSetSysFontFam) { set_low_font(&sys_font_fam, &sys_font_fam_set, (int16_t)A(c, 0)); }
BRIDGE(b_LMSetApFontID) { set_low_font(&ap_font_id, &ap_font_id_set, (int16_t)A(c, 0)); }

BRIDGE(b_RealFont)
{
    ensure();
    int16_t id = (int16_t)A(c, 0);
    int size = (int16_t)A(c, 1);
    if (size == 0) size = def_size();
    int real = 0;
    pthread_mutex_lock(&lock);
    int f = family_of_id(id);
    if (size > 0 && f >= 0 && has_faces(f)) {
        int k = pick_face(f, 0);
        real = k >= 0 && size >= face_lowest_size(k);
    }
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)real);
}

static int visible_family(int f, const int *counts)
{
    if (!counts[f]) return 0;
    if (CFStringGetLength(families[f].name) && CFStringGetCharacterAtIndex(families[f].name, 0) == '.') return 0;
    return !(families[f].named && families[f].id == 0);
}

static int family_order(const void *a, const void *b)
{
    int i = *(const int *)a, j = *(const int *)b;
    CFComparisonResult r = CFStringCompare(families[i].name, families[j].name, kCFCompareCaseInsensitive);
    if (r != kCFCompareEqualTo) return r == kCFCompareLessThan ? -1 : 1;
    if (families[i].named && families[j].named && families[i].id != families[j].id)
        return families[i].id < families[j].id ? -1 : 1;
    return i - j;
}

static int instance_order(const void *a, const void *b)
{
    int i = *(const int *)a, j = *(const int *)b;
    if (faces[i].style != faces[j].style) return faces[i].style - faces[j].style;
    double si = face_score(&faces[i]), sj = face_score(&faces[j]);
    if (si != sj) return si < sj ? -1 : 1;
    return i - j;
}

static int visible_families(int **out)
{
    int *counts = calloc((size_t)family_count + 1, sizeof(int));
    for (int k = 0; k < face_count; ++k) {
        if (faces[k].active) ++counts[faces[k].family];
    }
    int *list = malloc(((size_t)family_count + 1) * sizeof(int)), n = 0;
    for (int f = 0; f < family_count; ++f) {
        if (visible_family(f, counts)) list[n++] = f;
    }
    free(counts);
    qsort(list, (size_t)n, sizeof(int), family_order);
    for (int i = 0; i < n; ++i) name_family(list[i]);
    qsort(list, (size_t)n, sizeof(int), family_order);
    *out = list;
    return n;
}

static int family_instances(int family, int **out)
{
    int *list = malloc(((size_t)face_count + 1) * sizeof(int)), n = 0;
    for (int k = 0; k < face_count; ++k) {
        if (faces[k].active && faces[k].family == family) list[n++] = k;
    }
    qsort(list, (size_t)n, sizeof(int), instance_order);
    *out = list;
    return n;
}

enum { ITERATOR_FAMILY = 1, ITERATOR_FONT, ITERATOR_INSTANCE };
enum { ITERATOR_MARK = 0x464D4900, BITMAP_SIZE = 1 << 20 };

struct iterator {
    int kind;
    uint32_t serial;
    int *items;
    int count, pos;
    uint32_t callback, refcon;
    uint32_t generation;
};

struct filter {
    uint32_t selector;
    uint32_t value;
    int has_path, under;
    char path[PATH_MAX];
};

static struct iterator **iterators;
static int iterator_slots;
static uint32_t iterator_serial;

static struct iterator *iterator_at(uint32_t address, int kind)
{
    if (!address || gr32(address) != (uint32_t)(ITERATOR_MARK + kind)) return NULL;
    uint32_t slot = gr32(address + 4);
    if (!slot || slot > (uint32_t)iterator_slots) return NULL;
    struct iterator *it = iterators[slot - 1];
    return it && it->kind == kind && it->serial == gr32(address + 8) ? it : NULL;
}

static void iterator_store(uint32_t address, int kind, int *items, int count, const struct filter *filter,
                           uint32_t refcon)
{
    struct iterator *it = iterator_at(address, kind);
    int slot = it ? (int)gr32(address + 4) - 1 : -1;
    if (!it) {
        for (int k = 0; k < iterator_slots && slot < 0; ++k) {
            if (!iterators[k]) slot = k;
        }
        if (slot < 0) {
            iterators = realloc(iterators, (size_t)(iterator_slots + 16) * sizeof(*iterators));
            memset(iterators + iterator_slots, 0, 16 * sizeof(*iterators));
            slot = iterator_slots;
            iterator_slots += 16;
        }
        it = iterators[slot] = calloc(1, sizeof(*it));
    }
    free(it->items);
    it->kind = kind;
    it->serial = ++iterator_serial;
    it->items = items;
    it->count = count;
    it->pos = 0;
    it->callback = filter && (filter->selector == kFMFontFamilyCallbackFilterSelector ||
                              filter->selector == kFMFontCallbackFilterSelector)
                       ? filter->value
                       : 0;
    it->refcon = refcon;
    it->generation = generation;
    memset(g2h(address), 0, 64);
    gw32(address, (uint32_t)(ITERATOR_MARK + kind));
    gw32(address + 4, (uint32_t)slot + 1);
    gw32(address + 8, it->serial);
}

static OSStatus iterator_dispose(uint32_t address, int kind)
{
    ensure();
    pthread_mutex_lock(&lock);
    struct iterator *it = iterator_at(address, kind);
    if (it) {
        iterators[gr32(address + 4) - 1] = NULL;
        free(it->items);
        free(it);
        memset(g2h(address), 0, 64);
    }
    pthread_mutex_unlock(&lock);
    return it ? noErr : paramErr;
}

static OSStatus read_filter(uint32_t address, int kind, struct filter *out)
{
    memset(out, 0, sizeof(*out));
    if (!address) return noErr;
    if (gr32(address) != kFMCurrentFilterFormat) return paramErr;
    out->selector = gr32(address + 4);
    char path[PATH_MAX];
    switch (out->selector) {
    case kFMFontTechnologyFilterSelector:
    case kFMGenerationFilterSelector:
        out->value = gr32(address + 8);
        return noErr;
    case kFMFontFamilyCallbackFilterSelector:
        out->value = gr32(address + 8);
        return kind == ITERATOR_FAMILY ? noErr : paramErr;
    case kFMFontCallbackFilterSelector:
        out->value = gr32(address + 8);
        return kind == ITERATOR_FONT ? noErr : paramErr;
    case kFMFontContainerFilterSelector:
        if (s32_spec_path(address + 8, path, sizeof(path)) == noErr) {
            canonical_path(path, out->path, sizeof(out->path));
            out->has_path = 1;
        }
        return noErr;
    case kFMFontDirectoryFilterSelector:
        if (s32_folder_path((int16_t)gr16(address + 8), 'font', 0, path, sizeof(path)) == noErr) {
            canonical_path(path, out->path, sizeof(out->path));
            out->has_path = 1;
            out->under = 1;
        }
        return noErr;
    case kFMFontFileRefFilterSelector: {
        uint32_t ref = gr32(address + 8);
        const char *p = ref ? s32_fsref_path(ref) : NULL;
        if (!ref) return paramErr;
        if (p) {
            canonical_path(p, out->path, sizeof(out->path));
            out->has_path = 1;
        }
        return noErr;
    }
    default:
        return paramErr;
    }
}

static int path_matches(const char *container, const struct filter *filter)
{
    if (!container || !filter->has_path) return 0;
    size_t n = strlen(filter->path);
    if (strncmp(container, filter->path, n)) return 0;
    if (!container[n]) return !filter->under;
    if (container[n] != '/' && !(n && filter->path[n - 1] == '/')) return 0;
    return filter->under || !strchr(container + n + (container[n] == '/'), '/');
}

static int face_passes(int k, const struct filter *filter)
{
    switch (filter->selector) {
    case kFMFontTechnologyFilterSelector:
        return face_format(k) == filter->value;
    case kFMGenerationFilterSelector:
        return faces[k].generation == filter->value;
    case kFMFontContainerFilterSelector:
    case kFMFontDirectoryFilterSelector:
    case kFMFontFileRefFilterSelector:
        return path_matches(face_container(k), filter);
    default:
        return 1;
    }
}

static int family_passes(int f, const struct filter *filter)
{
    switch (filter->selector) {
    case kFMGenerationFilterSelector:
        return families[f].generation == filter->value;
    case kFMFontTechnologyFilterSelector:
    case kFMFontContainerFilterSelector:
    case kFMFontDirectoryFilterSelector:
    case kFMFontFileRefFilterSelector:
        for (int k = 0; k < face_count; ++k) {
            if (faces[k].active && faces[k].family == f && face_passes(k, filter)) return 1;
        }
        return 0;
    default:
        return 1;
    }
}

static OSStatus make_list(int kind, const struct filter *filter, int **items, int *count)
{
    int *list = NULL;
    int n = visible_families(&list), m = 0;
    if (kind == ITERATOR_FAMILY) {
        for (int i = 0; i < n; ++i) {
            if (family_passes(list[i], filter)) list[m++] = list[i];
        }
        *items = list;
        *count = m;
        return noErr;
    }
    int *out = malloc(((size_t)face_count + 1) * sizeof(int));
    for (int i = 0; i < n; ++i) {
        int *members = NULL;
        int c = family_instances(list[i], &members);
        for (int j = 0; j < c; ++j) {
            if (face_passes(members[j], filter)) out[m++] = members[j];
        }
        free(members);
    }
    free(list);
    *items = out;
    *count = m;
    return noErr;
}

static OSStatus make_iterator(int kind, uint32_t filter_address, uint32_t refcon, uint32_t address, int reset)
{
    ensure();
    if (!address) return paramErr;
    struct filter filter;
    OSStatus err = read_filter(filter_address, kind, &filter);
    if (err) return err;
    pthread_mutex_lock(&lock);
    if (reset && !iterator_at(address, kind)) {
        pthread_mutex_unlock(&lock);
        return paramErr;
    }
    int *items = NULL, count = 0;
    make_list(kind, &filter, &items, &count);
    iterator_store(address, kind, items, count, &filter, refcon);
    pthread_mutex_unlock(&lock);
    return noErr;
}

static int add_bitmap_sizes(int family, int **items, int count)
{
    static const struct {
        int16_t id;
        int sizes[8];
    } bitmaps[] = {{3, {9, 10, 12, 14, 18, 20, 24}},  {4, {9, 12, 14}},
                   {20, {9, 10, 12, 14, 18, 24}},     {21, {9, 10, 12, 14, 18, 24}},
                   {22, {9, 10, 12, 14, 18, 24}},     {23, {9, 10, 12, 14, 18, 24}}};
    for (size_t k = 0; count && families[family].named && k < sizeof(bitmaps) / sizeof(bitmaps[0]); ++k) {
        if (bitmaps[k].id != families[family].id) continue;
        int extra = 0, plain = (*items)[0];
        while (bitmaps[k].sizes[extra]) ++extra;
        *items = realloc(*items, (size_t)(count + extra) * sizeof(int));
        memmove(*items + 1 + extra, *items + 1, (size_t)(count - 1) * sizeof(int));
        for (int i = 0; i < extra; ++i) (*items)[1 + i] = plain + bitmaps[k].sizes[i] * BITMAP_SIZE;
        return count + extra;
    }
    return count;
}

static OSStatus make_instance_iterator(int16_t id, uint32_t address, int reset)
{
    ensure();
    if (!address) return paramErr;
    pthread_mutex_lock(&lock);
    if (reset && !iterator_at(address, ITERATOR_INSTANCE)) {
        pthread_mutex_unlock(&lock);
        return paramErr;
    }
    int f = family_of_id(id);
    if (f < 0) {
        pthread_mutex_unlock(&lock);
        return kFMInvalidFontFamilyErr;
    }
    int *items = NULL;
    int count = add_bitmap_sizes(f, &items, family_instances(f, &items));
    iterator_store(address, ITERATOR_INSTANCE, items, count, NULL, 0);
    pthread_mutex_unlock(&lock);
    return noErr;
}

static OSStatus iterator_next(uint32_t address, int kind, uint32_t *value, int *style, int *size)
{
    ensure();
    pthread_mutex_lock(&lock);
    for (;;) {
        struct iterator *it = iterator_at(address, kind);
        if (!it) {
            pthread_mutex_unlock(&lock);
            return paramErr;
        }
        if (it->generation != generation) {
            pthread_mutex_unlock(&lock);
            return kFMIterationScopeModifiedErr;
        }
        if (it->pos >= it->count) {
            pthread_mutex_unlock(&lock);
            return kFMIterationCompleted;
        }
        int k = it->items[it->pos++];
        if (size) *size = k / BITMAP_SIZE;
        k %= BITMAP_SIZE;
        uint32_t callback = it->callback, refcon = it->refcon;
        *value = kind == ITERATOR_FAMILY ? (uint32_t)(int32_t)families[k].id : faces[k].ref;
        *style = kind == ITERATOR_FAMILY ? 0 : faces[k].style;
        if (!callback) {
            pthread_mutex_unlock(&lock);
            return noErr;
        }
        pthread_mutex_unlock(&lock);
        uint32_t args[2] = {*value, refcon};
        int32_t result = (int32_t)cpu_call(callback, args, 2);
        if (result == noErr) return noErr;
        pthread_mutex_lock(&lock);
    }
}

BRIDGE(b_FMCreateFontFamilyIterator) { R32(c, (uint32_t)make_iterator(ITERATOR_FAMILY, A(c, 0), A(c, 1), A(c, 3), 0)); }
BRIDGE(b_FMResetFontFamilyIterator) { R32(c, (uint32_t)make_iterator(ITERATOR_FAMILY, A(c, 0), A(c, 1), A(c, 3), 1)); }
BRIDGE(b_FMDisposeFontFamilyIterator) { R32(c, (uint32_t)iterator_dispose(A(c, 0), ITERATOR_FAMILY)); }
BRIDGE(b_FMCreateFontIterator) { R32(c, (uint32_t)make_iterator(ITERATOR_FONT, A(c, 0), A(c, 1), A(c, 3), 0)); }
BRIDGE(b_FMResetFontIterator) { R32(c, (uint32_t)make_iterator(ITERATOR_FONT, A(c, 0), A(c, 1), A(c, 3), 1)); }
BRIDGE(b_FMDisposeFontIterator) { R32(c, (uint32_t)iterator_dispose(A(c, 0), ITERATOR_FONT)); }
BRIDGE(b_FMCreateFontFamilyInstanceIterator) { R32(c, (uint32_t)make_instance_iterator((int16_t)A(c, 0), A(c, 1), 0)); }
BRIDGE(b_FMResetFontFamilyInstanceIterator) { R32(c, (uint32_t)make_instance_iterator((int16_t)A(c, 0), A(c, 1), 1)); }
BRIDGE(b_FMDisposeFontFamilyInstanceIterator) { R32(c, (uint32_t)iterator_dispose(A(c, 0), ITERATOR_INSTANCE)); }

BRIDGE(b_FMGetNextFontFamily)
{
    uint32_t value = 0;
    int style = 0;
    OSStatus err = iterator_next(A(c, 0), ITERATOR_FAMILY, &value, &style, NULL);
    if (A(c, 1) && err == noErr) gw16(A(c, 1), (uint16_t)value);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FMGetNextFont)
{
    uint32_t value = 0;
    int style = 0;
    OSStatus err = iterator_next(A(c, 0), ITERATOR_FONT, &value, &style, NULL);
    if (A(c, 1) && (err == noErr || err == kFMIterationCompleted)) gw32(A(c, 1), err == noErr ? value : kInvalidFont);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FMGetNextFontFamilyInstance)
{
    uint32_t value = 0;
    int style = 0, size = 0;
    OSStatus err = iterator_next(A(c, 0), ITERATOR_INSTANCE, &value, &style, &size);
    if (err == noErr) {
        if (A(c, 1)) gw32(A(c, 1), value);
        if (A(c, 2)) gw16(A(c, 2), (uint16_t)style);
        if (A(c, 3)) gw16(A(c, 3), (uint16_t)size);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_FMGetFontFormat)
{
    ensure();
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    int k = A(c, 0) ? find_face(A(c, 0)) : -1;
    uint32_t format = k >= 0 ? face_format(k) : 0;
    pthread_mutex_unlock(&lock);
    if (k < 0) {
        R32(c, (uint32_t)kFMInvalidFontErr);
        return;
    }
    gw32(A(c, 1), format);
    R32(c, noErr);
}

static CTFontRef valid_face_font(uint32_t ref, int *format)
{
    ensure();
    pthread_mutex_lock(&lock);
    int k = ref ? find_face(ref) : -1;
    CTFontRef font = k >= 0 ? face_font(k) : NULL;
    if (format) *format = k >= 0 ? (int)face_format(k) : 0;
    pthread_mutex_unlock(&lock);
    return font;
}

static CFDataRef copy_table(CTFontRef font, uint32_t tag)
{
    CFDataRef table = CTFontCopyTable(font, tag, kCTFontTableOptionNoOptions);
    CFDataRef old = tag == 'cmap' ? s32_old_cmap(table) : NULL;
    if (old) CFRelease(table);
    return old ? old : table;
}

BRIDGE(b_CTFontCopyTable)
{
    CTFontRef font = (CTFontRef)s32_cf_from_guest(A(c, 0));
    R32(c, s32_cf_to_guest(!font ? NULL : A(c, 1) == 'cmap' ? copy_table(font, 'cmap') : CTFontCopyTable(font, A(c, 1), A(c, 2))));
}

BRIDGE(b_CGFontCopyTableForTag)
{
    CGFontRef font = (CGFontRef)s32_cf_from_guest(A(c, 0));
    CFDataRef table = font ? CGFontCopyTableForTag(font, A(c, 1)) : NULL;
    CFDataRef old = A(c, 1) == 'cmap' ? s32_old_cmap(table) : NULL;
    if (old) CFRelease(table);
    R32(c, s32_cf_to_guest(old ? old : table));
}

BRIDGE(b_FMGetFontTable)
{
    uint32_t tag = A(c, 1), offset = A(c, 2), length = A(c, 3), buffer = A(c, 4), actual = A(c, 5);
    CTFontRef font = valid_face_font(A(c, 0), NULL);
    if (!font) {
        R32(c, (uint32_t)kFMInvalidFontErr);
        return;
    }
    CFDataRef table = copy_table(font, tag);
    CFRelease(font);
    if (!table) {
        if (actual) gw32(actual, 0);
        R32(c, (uint32_t)kFMFontTableAccessErr);
        return;
    }
    uint32_t size = (uint32_t)CFDataGetLength(table);
    if ((int32_t)offset < 0 || offset > size) {
        CFRelease(table);
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t count = size - offset;
    if (buffer) {
        if (length < count) count = length;
        memcpy(g2h(buffer), CFDataGetBytePtr(table) + offset, count);
    }
    if (actual) gw32(actual, size);
    CFRelease(table);
    R32(c, noErr);
}

struct table_entry {
    uint32_t tag, checksum, length;
};

static int tag_order(const void *a, const void *b)
{
    uint32_t x = ((const struct table_entry *)a)->tag, y = ((const struct table_entry *)b)->tag;
    return x < y ? -1 : x > y;
}

static uint32_t table_checksum(const uint8_t *p, uint32_t length, int head)
{
    uint32_t sum = 0;
    for (uint32_t i = 0; i < length; i += 4) {
        uint8_t word[4] = {0, 0, 0, 0};
        memcpy(word, p + i, length - i < 4 ? length - i : 4);
        if (head && i == 8) continue;
        sum += (uint32_t)word[0] << 24 | (uint32_t)word[1] << 16 | (uint32_t)word[2] << 8 | word[3];
    }
    return sum;
}

static void put_be16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint32_t be16_at(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32_at(const uint8_t *p) { return be16_at(p) << 16 | be16_at(p + 2); }

struct font_file {
    const uint8_t *bytes, *directory;
    size_t size;
    uint32_t count;
};

static const uint8_t *file_entry(const struct font_file *f, uint32_t tag)
{
    for (uint32_t k = 0; k < f->count; ++k) {
        const uint8_t *e = f->directory + 12 + 16 * k;
        if (be32_at(e) == tag) return (uint64_t)be32_at(e + 8) + be32_at(e + 12) <= f->size ? e : NULL;
    }
    return NULL;
}

static int same_in_file(const struct font_file *f, CTFontRef font, uint32_t tag)
{
    const uint8_t *e = file_entry(f, tag);
    CFDataRef table = e ? CTFontCopyTable(font, tag, kCTFontTableOptionNoOptions) : NULL;
    int same = table && (uint32_t)CFDataGetLength(table) == be32_at(e + 12) &&
               !memcmp(CFDataGetBytePtr(table), f->bytes + be32_at(e + 8), be32_at(e + 12));
    if (table) CFRelease(table);
    return same;
}

/* The directory in the font's file, which holds each table's length and sum: the tables of all fonts are gigabytes. */
static int open_font_file(CTFontRef font, struct font_file *f)
{
    char path[PATH_MAX];
    struct stat st;
    *f = (struct font_file){0};
    CFURLRef url = CTFontCopyAttribute(font, kCTFontURLAttribute);
    int found = url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path)), fd = found ? open(path, O_RDONLY | O_CLOEXEC) : -1;
    if (url) CFRelease(url);
    if (fd < 0) return 0;
    void *map = fstat(fd, &st) == 0 && st.st_size >= 12 ? mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE, fd, 0) : MAP_FAILED;
    close(fd);
    if (map == MAP_FAILED) return 0;
    f->bytes = map;
    f->size = (size_t)st.st_size;
    uint32_t fonts = be32_at(f->bytes) == 'ttcf' ? be32_at(f->bytes + 8) : 0;
    for (uint32_t k = 0; k < (fonts ? fonts : 1) && 16 + 4ull * k <= f->size; ++k) {
        uint32_t at = fonts ? be32_at(f->bytes + 12 + 4 * k) : 0;
        if ((uint64_t)at + 12 > f->size) break;
        f->directory = f->bytes + at;
        f->count = be16_at(f->directory + 4);
        if ((uint64_t)at + 12 + 16ull * f->count <= f->size && same_in_file(f, font, 'head') && same_in_file(f, font, 'name')) return 1;
    }
    munmap(map, f->size);
    return 0;
}

static uint8_t *make_directory(CTFontRef font, int format, uint32_t *size)
{
    CFArrayRef tags = CTFontCopyAvailableTables(font, kCTFontTableOptionNoOptions);
    CFIndex available = tags ? CFArrayGetCount(tags) : 0;
    struct table_entry *entries = calloc((size_t)available + 1, sizeof(*entries));
    struct font_file file;
    int from_file = open_font_file(font, &file);
    uint32_t n = 0;
    for (CFIndex i = 0; i < available; ++i) {
        uint32_t tag = (uint32_t)(uintptr_t)CFArrayGetValueAtIndex(tags, i);
        const uint8_t *e = from_file && tag != 'cmap' && tag != 'head' ? file_entry(&file, tag) : NULL;
        CFDataRef table = e ? NULL : copy_table(font, tag);
        if (!e && !table) continue;
        entries[n].tag = tag;
        entries[n].length = e ? be32_at(e + 12) : (uint32_t)CFDataGetLength(table);
        entries[n].checksum = e ? be32_at(e + 4) : table_checksum(CFDataGetBytePtr(table), entries[n].length, tag == 'head');
        ++n;
        if (table) CFRelease(table);
    }
    if (from_file) munmap((void *)file.bytes, file.size);
    if (tags) CFRelease(tags);
    uint32_t power = 1, log2 = 0, offset = *size = n ? 12 + 16 * n : 0;
    uint8_t *dir = n ? calloc(1, *size) : NULL;
    if (!dir) {
        free(entries);
        return NULL;
    }
    qsort(entries, n, sizeof(*entries), tag_order);
    while (power * 2 <= n) {
        power *= 2;
        ++log2;
    }
    put_be32(dir, format == 'OTTO' ? 'OTTO' : 0x00010000);
    put_be16(dir + 4, n);
    put_be16(dir + 6, power * 16);
    put_be16(dir + 8, log2);
    put_be16(dir + 10, n * 16 - power * 16);
    for (uint32_t i = 0; i < n; ++i) {
        uint8_t *e = dir + 12 + 16 * i;
        put_be32(e, entries[i].tag);
        put_be32(e + 4, entries[i].checksum);
        put_be32(e + 8, offset);
        put_be32(e + 12, entries[i].length);
        offset += (entries[i].length + 3) & ~3u;
    }
    free(entries);
    return dir;
}

/* A program asks for the size first and then for the same directory. */
BRIDGE(b_FMGetFontTableDirectory)
{
    static pthread_mutex_t last_lock = PTHREAD_MUTEX_INITIALIZER;
    static struct { uint32_t font, changes, size; uint8_t *bytes; } last;
    uint32_t length = A(c, 1), buffer = A(c, 2), actual = A(c, 3), changes = s32_font_list_changes();
    int format = 0;
    CTFontRef font = valid_face_font(A(c, 0), &format);
    if (!font) {
        R32(c, (uint32_t)kFMInvalidFontErr);
        return;
    }
    pthread_mutex_lock(&last_lock);
    if (!last.bytes || last.font != A(c, 0) || last.changes != changes) {
        free(last.bytes);
        last.bytes = make_directory(font, format, &last.size);
        last.font = A(c, 0);
        last.changes = changes;
    }
    uint32_t size = last.bytes ? last.size : 0;
    if (buffer && size) memcpy(g2h(buffer), last.bytes, length < size ? length : size);
    pthread_mutex_unlock(&last_lock);
    CFRelease(font);
    if (actual) gw32(actual, size);
    R32(c, size ? noErr : (uint32_t)kFMFontTableAccessErr);
}

BRIDGE(b_FMGetGeneration)
{
    ensure();
    pthread_mutex_lock(&lock);
    uint32_t g = generation;
    pthread_mutex_unlock(&lock);
    R32(c, g);
}

BRIDGE(b_FMGetFontGeneration)
{
    ensure();
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    int k = A(c, 0) ? find_face(A(c, 0)) : -1;
    uint32_t g = k >= 0 ? faces[k].generation : 0;
    pthread_mutex_unlock(&lock);
    if (k >= 0) gw32(A(c, 1), g);
    R32(c, k >= 0 ? noErr : (uint32_t)paramErr);
}

uint32_t s32_font_family_encoding(int16_t id)
{
    return id == SYMBOL_ID ? kTextEncodingMacSymbol : kTextEncodingMacRoman | kMacRomanEuroSignVariant << 16;
}

static int family_value(int16_t id, int what, uint32_t *out)
{
    ensure();
    pthread_mutex_lock(&lock);
    int f = family_of_id(id);
    if (f >= 0) {
        if (what == 0) *out = families[f].generation;
        else *out = s32_font_family_encoding(families[f].named ? families[f].id : 0);
    }
    pthread_mutex_unlock(&lock);
    return f >= 0;
}

BRIDGE(b_FMGetFontFamilyGeneration)
{
    uint32_t g = 0;
    if (!A(c, 1)) R32(c, (uint32_t)paramErr);
    else if (!family_value((int16_t)A(c, 0), 0, &g)) R32(c, (uint32_t)kFMInvalidFontFamilyErr);
    else {
        gw32(A(c, 1), g);
        R32(c, noErr);
    }
}

BRIDGE(b_FMGetFontFamilyTextEncoding)
{
    uint32_t encoding = 0;
    if (!A(c, 1)) R32(c, (uint32_t)paramErr);
    else if (!family_value((int16_t)A(c, 0), 1, &encoding)) R32(c, (uint32_t)kFMInvalidFontFamilyErr);
    else {
        gw32(A(c, 1), encoding);
        R32(c, noErr);
    }
}

BRIDGE(b_FMGetATSFontFamilyRefFromFontFamily)
{
    R32(c, (uint32_t)(int32_t)(int16_t)A(c, 0));
}

BRIDGE(b_FMGetFontFamilyFromATSFontFamilyRef)
{
    R32(c, (uint32_t)(int32_t)(int16_t)A(c, 0));
}

BRIDGE(b_FMFontGetCGFontRefFromFontFamilyInstance)
{
    ensure();
    uint32_t out = A(c, 2), style_out = A(c, 3);
    if (!out) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    int f = family_of_id((int16_t)A(c, 0)), intrinsic = 0;
    int k = f >= 0 ? face_for_family(f, (int16_t)A(c, 1), &intrinsic) : -1;
    if (k >= 0 && !faces[k].cg) {
        CTFontRef font = face_font(k);
        faces[k].cg = font ? CTFontCopyGraphicsFont(font, NULL) : NULL;
        if (font) CFRelease(font);
    }
    CGFontRef cg = k >= 0 ? faces[k].cg : NULL;
    pthread_mutex_unlock(&lock);
    if (!cg) {
        gw32(out, 0);
        R32(c, (uint32_t)memFullErr);
        return;
    }
    gw32(out, s32_cf_to_guest(cg));
    if (style_out) gw16(style_out, (uint16_t)intrinsic);
    R32(c, noErr);
}

static OSStatus store_container(int k, uint32_t spec)
{
    const char *container = k >= 0 ? face_container(k) : NULL;
    char path[PATH_MAX];
    if (k < 0) return paramErr;
    if (!container) return kFMFontContainerAccessErr;
    strlcpy(path, container, sizeof(path));
    s32_font_file(path, sizeof(path));
    s32_spec_store(spec, path);
    return noErr;
}

BRIDGE(b_FMGetFontContainer)
{
    ensure();
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    OSStatus err = store_container(A(c, 0) ? find_face(A(c, 0)) : -1, A(c, 1));
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)err);
}

BRIDGE(b_FMGetFontContainerFromFontFamilyInstance)
{
    ensure();
    if (!A(c, 3)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    pthread_mutex_lock(&lock);
    int f = family_of_id((int16_t)A(c, 0));
    OSStatus err = kFMInvalidFontFamilyErr;
    if (f >= 0) err = store_container(face_for_family(f, (int16_t)A(c, 1), NULL), A(c, 3));
    pthread_mutex_unlock(&lock);
    R32(c, (uint32_t)err);
}

struct activation {
    char *path;
    CFMutableArrayRef urls;
    int *faces;
    int count;
};

static struct activation *activations;
static int activation_count;

int s32_font_files(const char *path, CFMutableArrayRef out)
{
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) {
        CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
        if (url) {
            CFArrayAppendValue(out, url);
            CFRelease(url);
        }
        return 1;
    }
    DIR *dir = opendir(path);
    struct dirent *e;
    while (dir && (e = readdir(dir))) {
        if (e->d_name[0] == '.') continue;
        char child[PATH_MAX];
        s32_join(child, sizeof(child), path, e->d_name);
        if (stat(child, &st) != 0 || S_ISDIR(st.st_mode)) continue;
        CFURLRef url =
            CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)child, (CFIndex)strlen(child), false);
        if (url) {
            CFArrayAppendValue(out, url);
            CFRelease(url);
        }
    }
    if (dir) closedir(dir);
    return 1;
}

static int known_postscript(CFStringRef ps)
{
    for (int k = 0; k < face_count; ++k) {
        if (faces[k].active && CFEqual(faces[k].postscript, ps)) return 1;
    }
    return 0;
}

BRIDGE(b_FMActivateFonts)
{
    ensure();
    char path[PATH_MAX], canonical[PATH_MAX];
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int16_t err = s32_spec_path(A(c, 0), path, sizeof(path));
    CFMutableArrayRef files = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    if (err == noErr) s32_real_font(path, sizeof(path));
    if (err == noErr && !s32_font_files(path, files)) err = fnfErr;
    if (err != noErr) {
        CFRelease(files);
        R32(c, (uint32_t)(err == dirNFErr ? fnfErr : err));
        return;
    }
    canonical_path(path, canonical, sizeof(canonical));
    CFMutableArrayRef fonts = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    CFMutableArrayRef wanted = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    pthread_mutex_lock(&lock);
    int seen = 0;
    for (CFIndex i = 0; i < CFArrayGetCount(files); ++i) {
        CFURLRef url = CFArrayGetValueAtIndex(files, i);
        CFArrayRef found = CTFontManagerCreateFontDescriptorsFromURL(url);
        int fresh = 0;
        for (CFIndex j = 0; found && j < CFArrayGetCount(found); ++j) {
            CTFontDescriptorRef d = CFArrayGetValueAtIndex(found, j);
            CFStringRef ps = CTFontDescriptorCopyAttribute(d, kCTFontNameAttribute);
            ++seen;
            if (ps && !known_postscript(ps)) {
                CFArrayAppendValue(fonts, d);
                fresh = 1;
            }
            if (ps) CFRelease(ps);
        }
        if (fresh) CFArrayAppendValue(wanted, url);
        if (found) CFRelease(found);
    }
    OSStatus result = noErr;
    if (seen && !CFArrayGetCount(fonts)) ++generation;
    if (!seen) result = kFMFontContainerAccessErr;
    else if (CFArrayGetCount(fonts)) {
        CFMutableArrayRef registered = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
        for (CFIndex i = 0; i < CFArrayGetCount(wanted); ++i) {
            CFURLRef url = CFArrayGetValueAtIndex(wanted, i);
            CFErrorRef error = NULL;
            if (CTFontManagerRegisterFontsForURL(url, kCTFontManagerScopeProcess, &error))
                CFArrayAppendValue(registered, url);
            if (error) CFRelease(error);
        }
        int *added = malloc(((size_t)CFArrayGetCount(fonts) + 1) * sizeof(int)), n = 0;
        uint32_t next = generation + 1;
        for (CFIndex j = 0; CFArrayGetCount(registered) && j < CFArrayGetCount(fonts); ++j) {
            CTFontDescriptorRef d = CFArrayGetValueAtIndex(fonts, j);
            CFStringRef ps = CTFontDescriptorCopyAttribute(d, kCTFontNameAttribute);
            CFStringRef family = CTFontDescriptorCopyAttribute(d, kCTFontFamilyNameAttribute);
            CFDictionaryRef traits = CTFontDescriptorCopyAttribute(d, kCTFontTraitsAttribute);
            uint32_t ref = ps && family && !known_postscript(ps) ? s32_host_ATSFontFindFromPostScriptName(ps, 0) : 0;
            if (ref && find_face(ref) < 0) {
                uint32_t saved = generation;
                generation = next;
                added[n++] = add_face(ref, ps, family, traits, d);
                generation = saved;
            }
            if (ps) CFRelease(ps);
            if (family) CFRelease(family);
            if (traits) CFRelease(traits);
        }
        if (n) {
            generation = next;
            activations = realloc(activations, (size_t)(activation_count + 1) * sizeof(*activations));
            activations[activation_count++] = (struct activation){strdup(canonical), registered, added, n};
        } else {
            for (CFIndex i = 0; i < CFArrayGetCount(registered); ++i)
                CTFontManagerUnregisterFontsForURL(CFArrayGetValueAtIndex(registered, i), kCTFontManagerScopeProcess,
                                                   NULL);
            CFRelease(registered);
            free(added);
            result = kFMFontContainerAccessErr;
        }
    }
    pthread_mutex_unlock(&lock);
    CFRelease(wanted);
    CFRelease(fonts);
    CFRelease(files);
    R32(c, (uint32_t)result);
}

BRIDGE(b_FMDeactivateFonts)
{
    ensure();
    char path[PATH_MAX], canonical[PATH_MAX];
    if (!A(c, 0)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (s32_spec_path(A(c, 0), path, sizeof(path)) != noErr) {
        R32(c, (uint32_t)kFMFontContainerAccessErr);
        return;
    }
    canonical_path(path, canonical, sizeof(canonical));
    pthread_mutex_lock(&lock);
    int a = -1;
    for (int i = 0; i < activation_count && a < 0; ++i) {
        if (!strcmp(activations[i].path, canonical)) a = i;
    }
    if (a < 0) {
        int ours = 0;
        for (int k = 0; k < face_count && !ours; ++k)
            ours = faces[k].active && face_container(k) && !strcmp(face_container(k), canonical);
        pthread_mutex_unlock(&lock);
        R32(c, ours ? noErr : (uint32_t)paramErr);
        return;
    }
    struct activation *act = &activations[a];
    for (CFIndex i = 0; i < CFArrayGetCount(act->urls); ++i)
        CTFontManagerUnregisterFontsForURL(CFArrayGetValueAtIndex(act->urls, i), kCTFontManagerScopeProcess, NULL);
    ++generation;
    ++list_changes;
    for (int i = 0; i < act->count; ++i) {
        faces[act->faces[i]].active = 0;
        families[faces[act->faces[i]].family].generation = generation;
    }
    CFRelease(act->urls);
    free(act->faces);
    free(act->path);
    activations[a] = activations[--activation_count];
    pthread_mutex_unlock(&lock);
    R32(c, noErr);
}

BRIDGE(b_FMGetFontFamilyResource)
{
    if (!s32_font_family_assigned((int16_t)A(c, 0))) {
        R32(c, (uint32_t)kFMInvalidFontFamilyErr);
        return;
    }
    if (A(c, 5)) gw32(A(c, 5), 0);
    R32(c, (uint32_t)resNotFound);
}

static const struct bridge_def defs[] = {
    BFN("_ATSFontGetTable", b_FMGetFontTable),
    BFN("_ATSFontGetTableDirectory", b_FMGetFontTableDirectory),
    BFN("_GetFNum", b_GetFNum),
    BFN("_GetFontName", b_GetFontName),
    BFN("_FMGetFontFamilyFromName", b_FMGetFontFamilyFromName),
    BFN("_FMGetFontFamilyName", b_FMGetFontFamilyName),
    BFN("_FMGetFontFromFontFamilyInstance", b_FMGetFontFromFontFamilyInstance),
    BFN("_FMGetFontFamilyInstanceFromFont", b_FMGetFontFamilyInstanceFromFont),
    BFN("_FMGetATSFontRefFromFont", b_FMGetATSFontRefFromFont),
    BFN("_FMGetFontFromATSFontRef", b_FMGetFontFromATSFontRef),
    BFN("_ATSFontFindFromPostScriptName", b_ATSFontFindFromPostScriptName),
    BFN("_ATSFontGetPostScriptName", b_ATSFontGetPostScriptName),
    BFN("_CTFontManagerCopyAvailableFontFamilyNames", b_CTFontManagerCopyAvailableFontFamilyNames),
    BFN("_CTFontManagerCopyAvailablePostScriptNames", b_CTFontManagerCopyAvailablePostScriptNames),
    BFN("_CTFontCreateWithQuickdrawInstance", b_CTFontCreateWithQuickdrawInstance),
    BFN("_CGFontCreateWithPlatformFont", b_CGFontCreateWithPlatformFont),
    BFN("_GetSysFont", b_GetSysFont),
    BFN("_GetAppFont", b_GetAppFont),
    BFN("_GetDefFontSize", b_GetDefFontSize),
    BFN("_LMGetSysFontFam", b_LMGetSysFontFam),
    BFN("_LMSetSysFontFam", b_LMSetSysFontFam),
    BFN("_LMGetApFontID", b_LMGetApFontID),
    BFN("_LMSetApFontID", b_LMSetApFontID),
    BFN("_LMGetSysFontSize", b_LMGetSysFontSize),
    BFN("_LMSetSysFontSize", b_LMSetSysFontSize),
    BFN("_RealFont", b_RealFont),
    BFN("_FMCreateFontFamilyIterator", b_FMCreateFontFamilyIterator),
    BFN("_FMResetFontFamilyIterator", b_FMResetFontFamilyIterator),
    BFN("_FMDisposeFontFamilyIterator", b_FMDisposeFontFamilyIterator),
    BFN("_FMGetNextFontFamily", b_FMGetNextFontFamily),
    BFN("_FMCreateFontIterator", b_FMCreateFontIterator),
    BFN("_FMResetFontIterator", b_FMResetFontIterator),
    BFN("_FMDisposeFontIterator", b_FMDisposeFontIterator),
    BFN("_FMGetNextFont", b_FMGetNextFont),
    BFN("_FMCreateFontFamilyInstanceIterator", b_FMCreateFontFamilyInstanceIterator),
    BFN("_FMResetFontFamilyInstanceIterator", b_FMResetFontFamilyInstanceIterator),
    BFN("_FMDisposeFontFamilyInstanceIterator", b_FMDisposeFontFamilyInstanceIterator),
    BFN("_FMGetNextFontFamilyInstance", b_FMGetNextFontFamilyInstance),
    BFN("_FMGetFontFormat", b_FMGetFontFormat),
    BFN("_CTFontCopyTable", b_CTFontCopyTable),
    BFN("_CGFontCopyTableForTag", b_CGFontCopyTableForTag),
    BFN("_FMGetFontTable", b_FMGetFontTable),
    BFN("_FMGetFontTableDirectory", b_FMGetFontTableDirectory),
    BFN("_FMGetGeneration", b_FMGetGeneration),
    BFN("_FMGetFontGeneration", b_FMGetFontGeneration),
    BFN("_FMGetFontFamilyGeneration", b_FMGetFontFamilyGeneration),
    BFN("_FMGetFontFamilyTextEncoding", b_FMGetFontFamilyTextEncoding),
    BFN("_FMGetATSFontFamilyRefFromFontFamily", b_FMGetATSFontFamilyRefFromFontFamily),
    BFN("_FMGetFontFamilyFromATSFontFamilyRef", b_FMGetFontFamilyFromATSFontFamilyRef),
    BFN("_FMFontGetCGFontRefFromFontFamilyInstance", b_FMFontGetCGFontRefFromFontFamilyInstance),
    BFN("_FMGetFontContainer", b_FMGetFontContainer),
    BFN("_FMGetFontContainerFromFontFamilyInstance", b_FMGetFontContainerFromFontFamilyInstance),
    BFN("_FMActivateFonts", b_FMActivateFonts),
    BFN("_FMDeactivateFonts", b_FMDeactivateFonts),
    BFN("_FMGetFontFamilyResource", b_FMGetFontFamilyResource),
};

int s32_font_family_instance(uint32_t font, int16_t *family, int *style)
{
    ensure();
    pthread_mutex_lock(&lock);
    int k = font ? find_face(font) : -1;
    if (k >= 0) {
        *family = name_family(faces[k].family);
        *style = faces[k].style;
    }
    pthread_mutex_unlock(&lock);
    return k >= 0;
}

int s32_font_list(uint32_t **refs)
{
    ensure();
    pthread_mutex_lock(&lock);
    int *items = NULL, n = 0;
    struct filter none;
    memset(&none, 0, sizeof(none));
    make_list(ITERATOR_FONT, &none, &items, &n);
    uint32_t *out = calloc((size_t)n + 1, sizeof(*out));
    for (int k = 0; k < n; ++k) out[k] = faces[items[k]].ref;
    free(items);
    pthread_mutex_unlock(&lock);
    *refs = out;
    return n;
}

uint32_t s32_font_list_changes(void)
{
    ensure();
    pthread_mutex_lock(&lock);
    uint32_t n = list_changes;
    pthread_mutex_unlock(&lock);
    return n;
}

int s32_font_family_list(int16_t **ids)
{
    ensure();
    pthread_mutex_lock(&lock);
    int *items = NULL, n = 0;
    struct filter none;
    memset(&none, 0, sizeof(none));
    make_list(ITERATOR_FAMILY, &none, &items, &n);
    int16_t *out = calloc((size_t)n + 1, sizeof(*out));
    for (int k = 0; k < n; ++k) out[k] = name_family(items[k]);
    free(items);
    pthread_mutex_unlock(&lock);
    *ids = out;
    return n;
}

uint32_t s32_font_generation(uint32_t font, int16_t family, int which)
{
    ensure();
    pthread_mutex_lock(&lock);
    uint32_t g = generation;
    if (which == 1) {
        int k = font ? find_face(font) : -1;
        g = k >= 0 ? faces[k].generation : 0;
    } else if (which == 2) {
        int f = family_of_id(family);
        g = f >= 0 ? families[f].generation : 0;
    }
    pthread_mutex_unlock(&lock);
    return g;
}

void bridge_text_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    s32_font_guard_register();
    s32_qd_text_register();
    s32_atsui_register();
    atsui_more_register();
    atsfont_register();
}
