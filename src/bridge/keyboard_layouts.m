#include "keyboard_layouts.h"

#import <Carbon/Carbon.h>

#include "bridge.h"
#include "cf.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum { KEYBOARD_TYPE = 40, FIRST_UNKNOWN_ID = -10000 };

enum { MODIFIERS = 256, KEYS = 128, TABLE_COUNT_AT = 258, TABLES_AT = 260, DEAD_KEY = 0x100 };

static const struct {
    const char *source;
    int32_t identifier;
    int has_kchr;
    const char *name;
    const char *language;
} known_layouts[] = {
    {"Czech-QWERTY", 30778, 0, NULL, NULL},
    {"Czech", 30776, 0, NULL, NULL},
    {"Estonian", 30764, 0, NULL, NULL},
    {"Hungarian", 30763, 0, NULL, NULL},
    {"Latvian", 30765, 1, NULL, NULL},
    {"Lithuanian", 30761, 1, NULL, NULL},
    {"PolishPro", 30788, 0, "Polish Pro", NULL},
    {"Polish", 30762, 0, NULL, NULL},
    {"Slovak", 30777, 0, NULL, NULL},
    {"Slovak-QWERTY", 30779, 0, NULL, NULL},
    {"Bulgarian-Phonetic", 19529, 1, "Bulgarian - Phonetic", NULL},
    {"Bulgarian", 19528, 1, NULL, NULL},
    {"Byelorussian", 19517, 1, NULL, NULL},
    {"Macedonian", 19523, 1, NULL, NULL},
    {"Russian-Phonetic", 19457, 1, "Russian - Phonetic", NULL},
    {"Russian", 19456, 1, NULL, NULL},
    {"RussianWin", 19458, 0, NULL, NULL},
    {"Serbian", 19521, 1, NULL, "sr-Cyrl"},
    {"Ukrainian", 19518, 1, NULL, NULL},
    {"Colemak", 12825, 0, NULL, NULL},
    {"Dvorak-Left", 16302, 1, "Dvorak - Left", NULL},
    {"Dvorak-Right", 16303, 1, "Dvorak - Right", NULL},
    {"Dvorak", 16300, 1, NULL, NULL},
    {"DVORAK-QWERTYCMD", 16301, 1, "DVORAK - QWERTY CMD", NULL},
    {"KANA", 16384, 1, NULL, NULL},
    {"Australian", 15, 1, NULL, "en_AU"},
    {"Austrian", 92, 1, NULL, "de_AT"},
    {"Belgian", 6, 1, NULL, "nl_BE"},
    {"Brazilian", 71, 1, NULL, "pt_BR"},
    {"British-PC", 250, 0, NULL, "en_GB"},
    {"British", 2, 1, NULL, "en_GB"},
    {"Canadian-CSA", 80, 1, "Canadian - CSA", "fr_CA"},
    {"Canadian", 29, 1, NULL, "en_CA"},
    {"Danish", 9, 1, NULL, NULL},
    {"Dutch", 26, 1, NULL, NULL},
    {"Finnish", 17, 1, NULL, NULL},
    {"French-numerical", 1111, 1, "French - numerical", NULL},
    {"French", 1, 1, NULL, NULL},
    {"German", 3, 1, NULL, NULL},
    {"Irish", 50, 1, NULL, NULL},
    {"Italian-Pro", 223, 1, "Italian - Pro", NULL},
    {"Italian", 4, 1, NULL, NULL},
    {"Norwegian", 12, 1, NULL, NULL},
    {"Portuguese", 10, 1, NULL, "pt_PT"},
    {"Spanish-ISO", 87, 1, "Spanish - ISO", NULL},
    {"Spanish", 8, 1, NULL, NULL},
    {"Swedish-Pro", 7, 1, "Swedish - Pro", NULL},
    {"Swedish", 224, 1, NULL, NULL},
    {"SwissFrench", 18, 1, "Swiss French", "fr_CH"},
    {"SwissGerman", 19, 1, "Swiss German", "de_CH"},
    {"US", 0, 1, "U.S.", "en_US"},
    {"USInternational-PC", 15000, 0, NULL, "en_US"},
    {"2SetHangul", -17409, 0, NULL, NULL},
    {"AfghanDari", -2902, 0, "Afghan Dari", NULL},
    {"AfghanPashto", -2904, 0, "Afghan Pashto", NULL},
    {"AfghanUzbek", -2903, 0, "Afghan Uzbek", NULL},
    {"Arabic-QWERTY", -18000, 0, NULL, NULL},
    {"Arabic", -17920, 0, NULL, NULL},
    {"ArabicPC", -17921, 0, "Arabic PC", NULL},
    {"Armenian-HMQWERTY", -28161, 0, "Armenian-HM QWERTY", NULL},
    {"Armenian-WesternQWERTY", -28164, 0, "Armenian-Western QWERTY", NULL},
    {"Azeri", -49, 0, NULL, "az-Latn"},
    {"Bangla-QWERTY", -22529, 0, NULL, NULL},
    {"Bangla", -22528, 0, NULL, NULL},
    {"CangjieKeyboard", -16899, 0, NULL, "zh-Hant"},
    {"Cherokee-Nation", -26112, 0, NULL, NULL},
    {"Cherokee-QWERTY", -26113, 0, NULL, NULL},
    {"Croatian", -68, 0, NULL, NULL},
    {"Croatian-PC", -69, 0, NULL, NULL},
    {"Devanagari-QWERTY", -20481, 0, NULL, NULL},
    {"Devanagari", -20480, 0, NULL, NULL},
    {"Faroese", -47, 0, NULL, NULL},
    {"FinnishExtended", -17, 0, "Finnish Extended", NULL},
    {"FinnishSami-PC", -18, 0, NULL, NULL},
    {"Georgian-QWERTY", -27650, 0, NULL, NULL},
    {"Greek", -18944, 0, NULL, NULL},
    {"GreekPolytonic", -18945, 0, "Greek Polytonic", NULL},
    {"Gujarati-QWERTY", -21505, 0, NULL, NULL},
    {"Gujarati", -21504, 0, NULL, NULL},
    {"Gurmukhi-QWERTY", -20993, 0, NULL, NULL},
    {"Gurmukhi", -20992, 0, NULL, NULL},
    {"Hawaiian", -50, 0, NULL, NULL},
    {"Hebrew-QWERTY", -18500, 0, NULL, NULL},
    {"Hebrew", -18432, 0, NULL, NULL},
    {"Hebrew-PC", -18433, 0, NULL, NULL},
    {"Icelandic", -21, 0, NULL, NULL},
    {"Inuktitut-Nunavut", -30604, 0, NULL, NULL},
    {"Inuktitut-Nutaaq", -30602, 0, NULL, NULL},
    {"Inuktitut-QWERTY", -30600, 0, NULL, NULL},
    {"InuttitutNunavik", -30603, 0, "Inuttitut Nunavik", NULL},
    {"IrishExtended", -500, 0, "Irish Extended", NULL},
    {"Jawi-QWERTY", -19000, 0, NULL, "ms-Arab"},
    {"Kannada-QWERTY", -24065, 0, NULL, NULL},
    {"Kannada", -24064, 0, NULL, NULL},
    {"Kazakh", -19501, 0, NULL, NULL},
    {"Khmer", -26114, 0, NULL, NULL},
    {"Kurdish-Sorani", -17926, 0, NULL, NULL},
    {"Malayalam-QWERTY", -24577, 0, NULL, NULL},
    {"Malayalam", -24576, 0, NULL, NULL},
    {"Maltese", -501, 0, NULL, NULL},
    {"Maori", -51, 0, NULL, NULL},
    {"Myanmar-QWERTY", -25601, 0, NULL, NULL},
    {"Nepali", -20484, 0, NULL, NULL},
    {"NorthernSami", -1200, 0, "Northern Sami", NULL},
    {"NorwegianExtended", -12, 0, "Norwegian Extended", NULL},
    {"NorwegianSami-PC", -13, 0, NULL, NULL},
    {"Oriya-QWERTY", -22017, 0, NULL, NULL},
    {"Oriya", -22016, 0, NULL, NULL},
    {"Persian-QWERTY", -1959, 0, NULL, NULL},
    {"Persian", -17960, 0, NULL, NULL},
    {"Persian-ISIRI2901", -2901, 0, "Persian-ISIRI 2901", NULL},
    {"Romanian-Standard", -38, 0, NULL, NULL},
    {"Romanian", -39, 0, NULL, NULL},
    {"Sami-PC", -1201, 0, NULL, NULL},
    {"Serbian-Latin", -19521, 0, NULL, "sr-Latn"},
    {"Sinhala-QWERTY", -25089, 0, NULL, NULL},
    {"Sinhala", -25088, 0, NULL, NULL},
    {"Slovenian", -66, 0, NULL, NULL},
    {"SwedishSami-PC", -15, 0, NULL, NULL},
    {"Telugu-QWERTY", -23553, 0, NULL, NULL},
    {"Telugu", -23552, 0, NULL, NULL},
    {"Thai-PattaChote", -26626, 0, NULL, NULL},
    {"Thai", -26624, 0, NULL, NULL},
    {"TibetanOtaniUS", -26628, 0, NULL, NULL},
    {"Tibetan-QWERTY", -26625, 0, NULL, NULL},
    {"Tibetan-Wylie", -2398, 0, NULL, NULL},
    {"Turkish-QWERTY-PC", -36, 0, NULL, NULL},
    {"Turkish-QWERTY", -35, 0, NULL, NULL},
    {"Turkish", -24, 0, NULL, NULL},
    {"USExtended", -2, 0, "US Extended", NULL},
    {"UnicodeHexInput", -1, 0, "Unicode Hex Input", NULL},
    {"Urdu", -17925, 0, NULL, NULL},
    {"Uyghur", -27000, 0, NULL, NULL},
    {"Vietnamese", -31232, 0, NULL, NULL},
    {"Welsh", -790, 0, NULL, NULL},
    {"ZhuyinBopomofo", -16900, 0, "Zhuyin Bopomofo", "zh-Hant"},
    {"390Hangul", -17411, 0, NULL, NULL},
    {"3SetHangul", -17410, 0, NULL, NULL},
    {"GJCRomaja", -17413, 0, NULL, NULL},
    {"HNCRomaja", -17412, 0, NULL, NULL},
    {"WubihuaKeyboard", -28673, 0, NULL, NULL},
    {"WubixingKeyboard", -28674, 0, NULL, NULL},
    {"Anjal", -20000, 0, NULL, NULL},
    {"Tamil99", -20001, 0, NULL, NULL},
    {"TwoByteRoman", -16913, 0, "Two Byte Roman", NULL},
    {"ZhuyinBopomofowithoutdynamicprompt", -16912, 0, "Zhuyin Bopomofo without dynamic prompt", NULL},
    {"ABC", 14000, 1, NULL, NULL},
};

struct klayout {
    uint32_t ref;
    int32_t identifier;
    int has_kchr;
    CFStringRef source_id;
    CFStringRef name;
    CFStringRef localized;
    CFStringRef language;
    CFDataRef uchr_host;
    uint32_t uchr;
    uint32_t kchr;
};

static pthread_mutex_t layout_lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct klayout *layouts;
static int layout_count;
static int unknown_layouts;
static int chosen_layout = -1;

static CFStringRef copy_string_property(TISInputSourceRef source, CFStringRef key)
{
    CFTypeRef value = TISGetInputSourceProperty(source, key);
    return value && CFGetTypeID(value) == CFStringGetTypeID() ? CFRetain(value) : NULL;
}

static void add_layout(CFStringRef source_id, CFStringRef localized, CFStringRef language, CFDataRef uchr)
{
    layouts = realloc(layouts, sizeof(*layouts) * (size_t)(layout_count + 1));
    struct klayout *l = &layouts[layout_count++];
    memset(l, 0, sizeof(*l));
    l->ref = bridge_data_alloc(16);
    l->source_id = source_id;
    CFRange dot = CFStringFind(source_id, CFSTR("."), kCFCompareBackwards);
    CFIndex start = dot.location == kCFNotFound ? 0 : dot.location + 1;
    l->name = CFStringCreateWithSubstring(NULL, source_id, CFRangeMake(start, CFStringGetLength(source_id) - start));
    l->language = language;
    l->uchr_host = uchr;

    char suffix[128];
    size_t k = 0, count = sizeof(known_layouts) / sizeof(*known_layouts);
    if (!CFStringGetCString(l->name, suffix, sizeof(suffix), kCFStringEncodingUTF8)) suffix[0] = 0;
    while (k < count && strcmp(known_layouts[k].source, suffix)) ++k;
    if (k < count) {
        l->identifier = known_layouts[k].identifier;
        l->has_kchr = known_layouts[k].has_kchr;
        if (known_layouts[k].name) {
            CFRelease(l->name);
            l->name = CFStringCreateWithCString(NULL, known_layouts[k].name, kCFStringEncodingUTF8);
        }
        if (known_layouts[k].language) {
            if (language) CFRelease(language);
            l->language = CFStringCreateWithCString(NULL, known_layouts[k].language, kCFStringEncodingUTF8);
        }
    } else {
        l->identifier = FIRST_UNKNOWN_ID - unknown_layouts++;
    }
    l->localized = localized ? localized : CFRetain(l->name);
}

struct found_layout {
    CFStringRef source_id, localized, language;
    CFDataRef uchr;
};

static struct found_layout *gather_host_layouts(int *count)
{
    int n = 0;
    const void *keys[] = {kTISPropertyInputSourceType};
    const void *values[] = {kTISTypeKeyboardLayout};
    CFDictionaryRef filter = CFDictionaryCreate(NULL, keys, values, 1, &kCFTypeDictionaryKeyCallBacks,
                                                &kCFTypeDictionaryValueCallBacks);
    CFArrayRef list = TISCreateInputSourceList(filter, true);
    CFRelease(filter);
    CFIndex total = list ? CFArrayGetCount(list) : 0;
    struct found_layout *found = calloc((size_t)total + 1, sizeof(*found));
    for (CFIndex k = 0; k < total; ++k) {
        TISInputSourceRef source = (TISInputSourceRef)CFArrayGetValueAtIndex(list, k);
        CFStringRef source_id = copy_string_property(source, kTISPropertyInputSourceID);
        if (!source_id) continue;
        CFArrayRef languages = TISGetInputSourceProperty(source, kTISPropertyInputSourceLanguages);
        CFStringRef language = NULL;
        if (languages && CFGetTypeID(languages) == CFArrayGetTypeID() && CFArrayGetCount(languages) > 0) {
            CFTypeRef first = CFArrayGetValueAtIndex(languages, 0);
            if (CFGetTypeID(first) == CFStringGetTypeID()) language = CFRetain(first);
        }
        CFTypeRef uchr = TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData);
        if (uchr && CFGetTypeID(uchr) != CFDataGetTypeID()) uchr = NULL;
        if (uchr) CFRetain(uchr);
        found[n++] = (struct found_layout){source_id, copy_string_property(source, kTISPropertyLocalizedName),
                                           language, uchr};
    }
    if (list) CFRelease(list);
    *count = n;
    return found;
}

static struct found_layout *find_host_layouts(int *count)
{
    __block struct found_layout *found = NULL;
    __block int n = 0;
    if (!s32_try_on_main(^{ found = gather_host_layouts(&n); })) return gather_host_layouts(count);
    *count = n;
    return found;
}

static void load_layouts(void)
{
    pthread_mutex_lock(&layout_lock);
    int ready = layouts != NULL;
    pthread_mutex_unlock(&layout_lock);
    if (ready) return;
    int count = 0;
    struct found_layout *found = find_host_layouts(&count);
    pthread_mutex_lock(&layout_lock);
    if (layouts) {
        for (int k = 0; k < count; ++k) {
            CFRelease(found[k].source_id);
            if (found[k].localized) CFRelease(found[k].localized);
            if (found[k].language) CFRelease(found[k].language);
            if (found[k].uchr) CFRelease(found[k].uchr);
        }
    } else {
        int have_us = 0;
        for (int k = 0; k < count; ++k) {
            add_layout(found[k].source_id, found[k].localized, found[k].language, found[k].uchr);
            if (CFEqual(found[k].source_id, CFSTR("com.apple.keylayout.US"))) have_us = 1;
        }
        if (!have_us) add_layout(CFSTR("com.apple.keylayout.US"), CFSTR("U.S."), CFSTR("en"), NULL);
    }
    pthread_mutex_unlock(&layout_lock);
    free(found);
}

static int layout_index(uint32_t ref)
{
    for (int k = 0; ref && k < layout_count; ++k) {
        if (layouts[k].ref == ref) return k;
    }
    return -1;
}

static CFStringRef copy_current_layout_id(void)
{
    TISInputSourceRef source = TISCopyCurrentKeyboardLayoutInputSource();
    if (!source) return NULL;
    CFStringRef source_id = copy_string_property(source, kTISPropertyInputSourceID);
    CFRelease(source);
    return source_id;
}

static CFStringRef last_layout_id;

static CFStringRef copy_host_layout_id(void)
{
    if (chosen_layout >= 0) return NULL;
    __block CFStringRef made = NULL;
    CFStringRef source_id = NULL;
    if (s32_try_on_main(^{ made = copy_current_layout_id(); })) {
        source_id = made;
        pthread_mutex_lock(&layout_lock);
        if (last_layout_id) CFRelease(last_layout_id);
        last_layout_id = source_id ? CFRetain(source_id) : NULL;
        pthread_mutex_unlock(&layout_lock);
        return source_id;
    }
    pthread_mutex_lock(&layout_lock);
    source_id = last_layout_id ? CFRetain(last_layout_id) : NULL;
    pthread_mutex_unlock(&layout_lock);
    return source_id ? source_id : copy_current_layout_id();
}

static int current_layout(CFStringRef host_id)
{
    if (chosen_layout >= 0) return chosen_layout;
    int found = -1, us = 0;
    for (int k = 0; k < layout_count; ++k) {
        if (host_id && CFEqual(layouts[k].source_id, host_id)) found = k;
        if (!layouts[k].identifier) us = k;
    }
    return found >= 0 ? found : us;
}

static uint32_t layout_uchr(int index)
{
    struct klayout *l = &layouts[index];
    if (!l->uchr && l->uchr_host)
        l->uchr = gmemdup(CFDataGetBytePtr(l->uchr_host), (size_t)CFDataGetLength(l->uchr_host));
    return l->uchr;
}

static int script_of(int32_t identifier)
{
    if (identifier < 0) return smUnicodeScript;
    return identifier < 0x4000 ? kTextEncodingMacRoman : (identifier - 0x4000) / 0x200 + 1;
}

static uint8_t mac_char(UniChar unicode, CFStringEncoding encoding)
{
    if (unicode < 0x80) return (uint8_t)unicode;
    CFStringRef string = CFStringCreateWithCharactersNoCopy(NULL, &unicode, 1, kCFAllocatorNull);
    uint8_t bytes[2] = {0, 0};
    CFIndex used = 0;
    CFStringGetBytes(string, CFRangeMake(0, 1), encoding, 0, false, bytes, sizeof(bytes), &used);
    CFRelease(string);
    return used == 1 ? bytes[0] : 0;
}

struct translation {
    uint8_t chars[4];
    int count;
    UInt32 dead;
};

static struct translation translate(const UCKeyboardLayout *uchr, CFStringEncoding encoding, int modifiers, int key,
                                    UInt32 dead)
{
    struct translation t = {{0}, 0, dead};
    UniChar buffer[4];
    UniCharCount actual = 0;
    if (UCKeyTranslate(uchr, (UInt16)key, kUCKeyActionDown, (UInt32)modifiers, KEYBOARD_TYPE, 0, &t.dead, 4, &actual,
                       buffer))
        actual = 0;
    t.dead &= 0xffff;
    for (UniCharCount k = 0; k < actual; ++k) t.chars[t.count++] = mac_char(buffer[k], encoding);
    return t;
}

struct key_tables {
    uint16_t rows[MODIFIERS][KEYS];
    uint8_t index[MODIFIERS];
    uint8_t modifiers[MODIFIERS];
    int count;
};

static size_t put_dead_key(uint8_t *out, const struct key_tables *tables, const UCKeyboardLayout *uchr,
                           CFStringEncoding encoding, int table, int key)
{
    UInt32 state = translate(uchr, encoding, tables->modifiers[table], key, 0).dead;
    uint8_t seen[256] = {1}, alone = 0;
    uint16_t pairs = 0;
    size_t at = 4;
    for (int t = 0; t < tables->count; ++t) {
        for (int k = 0; k < KEYS; ++k) {
            uint16_t base = tables->rows[t][k];
            if (base >= DEAD_KEY || seen[base]) continue;
            seen[base] = 1;
            struct translation made = translate(uchr, encoding, tables->modifiers[t], k, state);
            if (made.count == 2) alone = made.chars[0];
            if (made.count != 1 || made.dead || !made.chars[0]) continue;
            if (base == ' ' && !alone) alone = made.chars[0];
            out[at++] = (uint8_t)base;
            out[at++] = made.chars[0];
            ++pairs;
        }
    }
    out[0] = (uint8_t)table;
    out[1] = (uint8_t)key;
    memcpy(out + 2, &pairs, 2);
    out[at++] = alone;
    out[at++] = 0;
    return at;
}

static uint32_t build_kchr(const UCKeyboardLayout *uchr, CFStringEncoding encoding)
{
    struct key_tables *tables = calloc(1, sizeof(*tables));
    int dead_keys = 0;
    for (int m = 0; m < MODIFIERS; ++m) {
        uint16_t *row = tables->rows[tables->count];
        int dead = 0, same = 0;
        for (int k = 0; k < KEYS; ++k) {
            struct translation t = translate(uchr, encoding, m, k, 0);
            row[k] = t.dead ? DEAD_KEY : t.count ? t.chars[0] : 0;
            dead += t.dead != 0;
        }
        while (same < tables->count && memcmp(tables->rows[same], row, sizeof(tables->rows[0]))) ++same;
        tables->index[m] = (uint8_t)same;
        if (same < tables->count) continue;
        tables->modifiers[tables->count++] = (uint8_t)m;
        dead_keys += dead;
    }
    size_t dead_at = TABLES_AT + (size_t)tables->count * KEYS, at = dead_at + 2;
    uint8_t *kchr = calloc(1, at + (size_t)dead_keys * (4 + 256 * 2 + 2));
    uint16_t count = (uint16_t)tables->count, records = (uint16_t)dead_keys;
    memcpy(kchr + 2, tables->index, MODIFIERS);
    memcpy(kchr + TABLE_COUNT_AT, &count, 2);
    memcpy(kchr + dead_at, &records, 2);
    for (int t = 0; t < tables->count; ++t) {
        for (int k = 0; k < KEYS; ++k) {
            if (tables->rows[t][k] == DEAD_KEY) at += put_dead_key(kchr + at, tables, uchr, encoding, t, k);
            else kchr[TABLES_AT + t * KEYS + k] = (uint8_t)tables->rows[t][k];
        }
    }
    uint32_t data = gmemdup(kchr, at);
    free(kchr);
    free(tables);
    return data;
}

static uint32_t layout_kchr(int index)
{
    struct klayout *l = &layouts[index];
    if (!l->kchr && l->uchr_host) {
        int script = script_of(l->identifier);
        l->kchr = build_kchr((const UCKeyboardLayout *)CFDataGetBytePtr(l->uchr_host),
                             script != smUnicodeScript ? (CFStringEncoding)script : kCFStringEncodingMacRoman);
    }
    return l->kchr;
}

/* A layout whose letters no Mac script has leaves the U.S. keys in the Script Manager's cache. */
static uint32_t cached_kchr(int index)
{
    uint32_t kchr = layout_kchr(index);
    if (kchr && (layouts[index].has_kchr || gr8(kchr + TABLES_AT))) return kchr;
    for (int k = 0; k < layout_count; ++k)
        if (!layouts[k].identifier) return layout_kchr(k);
    return kchr;
}

static int copy_current(struct klayout *out, uint32_t *kchr)
{
    load_layouts();
    CFStringRef host_id = copy_host_layout_id();
    pthread_mutex_lock(&layout_lock);
    int index = current_layout(host_id);
    *out = layouts[index];
    if (kchr) *kchr = cached_kchr(index);
    pthread_mutex_unlock(&layout_lock);
    if (host_id) CFRelease(host_id);
    return index;
}

uint32_t keyboard_current_kchr(void)
{
    struct klayout layout;
    uint32_t kchr = 0;
    copy_current(&layout, &kchr);
    return kchr;
}

int32_t keyboard_current_identifier(void)
{
    struct klayout layout;
    copy_current(&layout, NULL);
    return layout.identifier;
}

int keyboard_layout_characters(uint32_t code, const uint32_t *modifiers, int count, uint16_t *characters)
{
    __block CFDataRef uchr = NULL;
    pthread_mutex_lock(&layout_lock);
    if (chosen_layout >= 0 && layouts[chosen_layout].uchr_host) uchr = CFRetain(layouts[chosen_layout].uchr_host);
    pthread_mutex_unlock(&layout_lock);
    if (!uchr) {
        s32_try_on_main(^{
            TISInputSourceRef source = TISCopyCurrentKeyboardLayoutInputSource();
            CFTypeRef data = source ? TISGetInputSourceProperty(source, kTISPropertyUnicodeKeyLayoutData) : NULL;
            if (data && CFGetTypeID(data) == CFDataGetTypeID()) uchr = CFRetain(data);
            if (source) CFRelease(source);
        });
    }
    if (!uchr || code >= KEYS) {
        if (uchr) CFRelease(uchr);
        return 0;
    }
    for (int k = 0; k < count; ++k) {
        UInt32 dead = 0;
        UniCharCount length = 0;
        UniChar typed[4] = {0};
        OSStatus status = UCKeyTranslate((const UCKeyboardLayout *)CFDataGetBytePtr(uchr), (UInt16)code, kUCKeyActionDown,
                                         modifiers[k] >> 8 & 0xFF, KEYBOARD_TYPE, kUCKeyTranslateNoDeadKeysMask, &dead, 4,
                                         &length, typed);
        characters[k] = !status && length == 1 ? typed[0] : 0;
    }
    CFRelease(uchr);
    return 1;
}

static void store_layout(uint32_t out, int index)
{
    if (out) gw32(out, index >= 0 ? layouts[index].ref : 0);
}

BRIDGE(b_KLGetKeyboardLayoutCount)
{
    load_layouts();
    pthread_mutex_lock(&layout_lock);
    if (A(c, 0)) gw32(A(c, 0), (uint32_t)layout_count);
    pthread_mutex_unlock(&layout_lock);
    R32(c, noErr);
}

BRIDGE(b_KLGetKeyboardLayoutAtIndex)
{
    load_layouts();
    pthread_mutex_lock(&layout_lock);
    int32_t index = (int32_t)A(c, 0);
    int ok = index >= 0 && index < layout_count;
    if (ok) store_layout(A(c, 1), index);
    pthread_mutex_unlock(&layout_lock);
    R32(c, ok ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_KLGetKeyboardLayoutWithIdentifier)
{
    load_layouts();
    pthread_mutex_lock(&layout_lock);
    int found = -1;
    for (int k = 0; k < layout_count && found < 0; ++k) {
        if (layouts[k].identifier == (int32_t)A(c, 0)) found = k;
    }
    store_layout(A(c, 1), found);
    pthread_mutex_unlock(&layout_lock);
    R32(c, found >= 0 ? noErr : (uint32_t)resNotFound);
}

BRIDGE(b_KLGetKeyboardLayoutWithName)
{
    CFStringRef name = (CFStringRef)s32_cf_from_guest(A(c, 0));
    if (!name || CFGetTypeID(name) != CFStringGetTypeID()) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    load_layouts();
    pthread_mutex_lock(&layout_lock);
    int found = -1;
    for (int k = 0; k < layout_count && found < 0; ++k) {
        if (CFEqual(layouts[k].name, name)) found = k;
    }
    store_layout(A(c, 1), found);
    pthread_mutex_unlock(&layout_lock);
    R32(c, noErr);
}

BRIDGE(b_KLGetCurrentKeyboardLayout)
{
    load_layouts();
    CFStringRef host_id = copy_host_layout_id();
    pthread_mutex_lock(&layout_lock);
    store_layout(A(c, 0), current_layout(host_id));
    pthread_mutex_unlock(&layout_lock);
    if (host_id) CFRelease(host_id);
    R32(c, noErr);
}

BRIDGE(b_KLSetCurrentKeyboardLayout)
{
    load_layouts();
    pthread_mutex_lock(&layout_lock);
    int index = layout_index(A(c, 0));
    if (index >= 0) chosen_layout = index;
    pthread_mutex_unlock(&layout_lock);
    R32(c, index >= 0 ? noErr : (uint32_t)paramErr);
}

BRIDGE(b_KLGetKeyboardLayoutProperty)
{
    uint32_t tag = A(c, 1), out = A(c, 2);
    load_layouts();
    pthread_mutex_lock(&layout_lock);
    int index = layout_index(A(c, 0));
    uint32_t value = 0;
    int32_t status = index >= 0 ? noErr : paramErr;
    if (index >= 0) {
        struct klayout *l = &layouts[index];
        switch (tag) {
        case kKLuchrData:
            value = layout_uchr(index);
            if (!value) status = resNotFound;
            break;
        case kKLKCHRData:
            value = l->has_kchr ? layout_kchr(index) : 0;
            if (!value) status = resNotFound;
            break;
        case kKLIdentifier: value = (uint32_t)l->identifier; break;
        case kKLIcon: break;
        case kKLLocalizedName: value = s32_cf_to_guest(l->localized); break;
        case kKLName: value = s32_cf_to_guest(l->name); break;
        case kKLGroupIdentifier: value = (uint32_t)script_of(l->identifier); break;
        case kKLKind: value = kKLuchrKind; break;
        case kKLLanguageCode: value = l->language ? s32_cf_to_guest(l->language) : 0; break;
        default:
            pthread_mutex_unlock(&layout_lock);
            R32(c, (uint32_t)resNotFound);
            return;
        }
    }
    pthread_mutex_unlock(&layout_lock);
    if (index >= 0 && out) gw32(out, value);
    R32(c, (uint32_t)status);
}

BRIDGE(b_UCKeyTranslate)
{
    UniCharCount actual = 0;
    UniChar buffer[64];
    UInt32 dead = A(c, 6) ? gr32(A(c, 6)) : 0;
    UniCharCount maximum = A(c, 7) < 64 ? A(c, 7) : 64;
    OSStatus status = UCKeyTranslate(AP(c, 0), (UInt16)A(c, 1), (UInt16)A(c, 2), A(c, 3), A(c, 4), A(c, 5), &dead,
                                     maximum, &actual, buffer);
    if (status == paramErr) {
        R32(c, (uint32_t)status);
        return;
    }
    if (A(c, 6)) gw32(A(c, 6), dead);
    if (A(c, 8)) gw32(A(c, 8), (uint32_t)actual);
    if (A(c, 9)) {
        for (UniCharCount k = 0; k < actual; ++k) gw16(A(c, 9) + 2 * (uint32_t)k, buffer[k]);
    }
    R32(c, (uint32_t)status);
}

struct dead_key {
    uint32_t state;
    uint16_t pairs;
    const uint8_t *completions;
    uint16_t alone;
};

static int find_dead_key(const uint8_t *kchr, int table, int key, uint32_t state, struct dead_key *found)
{
    uint16_t tables, records;
    memcpy(&tables, kchr + TABLE_COUNT_AT, 2);
    const uint8_t *at = kchr + TABLES_AT + tables * KEYS;
    memcpy(&records, at, 2);
    at += 2;
    for (uint16_t k = 0; k < records; ++k) {
        struct dead_key d = {(uint32_t)(at - kchr) - TABLE_COUNT_AT, 0, at + 4, 0};
        memcpy(&d.pairs, at + 2, 2);
        memcpy(&d.alone, d.completions + d.pairs * 2, 2);
        if (state ? d.state == state : at[0] == table && at[1] == key) {
            *found = d;
            return 1;
        }
        at = d.completions + d.pairs * 2 + 2;
    }
    return 0;
}

static uint32_t key_translate(const uint8_t *kchr, uint16_t code, uint32_t *state)
{
    int table = kchr[2 + (code >> 8)], key = code & 0x7f;
    uint32_t ch = kchr[TABLES_AT + table * KEYS + key];
    struct dead_key now, before;
    int dead = !ch && find_dead_key(kchr, table, key, 0, &now);
    if (code & 0x80) return dead ? now.alone : ch;
    int pending = *state && find_dead_key(kchr, 0, 0, *state, &before);
    if (dead) {
        *state = now.state;
        return pending ? before.alone : 0;
    }
    if (!ch) return 0;
    *state = 0;
    if (!pending) return ch;
    for (uint16_t k = 0; k < before.pairs; ++k)
        if (before.completions[k * 2] == ch) return before.completions[k * 2 + 1];
    return (uint32_t)before.alone << 16 | ch;
}

BRIDGE(b_KeyTranslate)
{
    uint32_t kchr = A(c, 0) ? A(c, 0) : keyboard_current_kchr();
    uint32_t state = A(c, 2) ? gr32(A(c, 2)) : 0;
    uint32_t result = kchr ? key_translate(g2h(kchr), (uint16_t)A(c, 1), &state) : 0;
    if (A(c, 2)) gw32(A(c, 2), state);
    R32(c, result);
}

static const struct bridge_def defs[] = {
    BFN("_KLGetCurrentKeyboardLayout", b_KLGetCurrentKeyboardLayout),
    BFN("_KLGetKeyboardLayoutProperty", b_KLGetKeyboardLayoutProperty),
    BFN("_KLGetKeyboardLayoutCount", b_KLGetKeyboardLayoutCount),
    BFN("_KLGetKeyboardLayoutAtIndex", b_KLGetKeyboardLayoutAtIndex),
    BFN("_KLGetKeyboardLayoutWithIdentifier", b_KLGetKeyboardLayoutWithIdentifier),
    BFN("_KLGetKeyboardLayoutWithName", b_KLGetKeyboardLayoutWithName),
    BFN("_KLSetCurrentKeyboardLayout", b_KLSetCurrentKeyboardLayout),
    BFN("_UCKeyTranslate", b_UCKeyTranslate),
    BFN("_KeyTranslate", b_KeyTranslate),
};

void keyboard_layouts_register(void) { bridge_register(defs, sizeof(defs) / sizeof(*defs)); }
