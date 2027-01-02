#include "cf.h"
#include "../interp/interp.h"
#include "../loader/loader.h"
#include "../log.h"

#include <ctype.h>
#include <pthread.h>
#include <stdlib.h>

static CFStringRef str_arg(struct gcall *c, unsigned i)
{
    const void *o = CFA(c, i);
    if (!o && A(c, i)) s32_warn("%s: argument %u (0x%08x) is not a CoreFoundation object", bridge_current_name(c), i, A(c, i));
    return o;
}

#define S(i) str_arg(c, i)
#define MS(i) ((CFMutableStringRef)str_arg(c, i))
#define ALLOC(i) cf_allocator_in(A(c, i))

static uint32_t guest_strlen(uint32_t p)
{
    uint32_t n = 0;
    while (gr8(p + n)) ++n;
    return n;
}

static uint32_t guest_unilen(uint32_t p)
{
    uint32_t n = 0;
    while (gr16(p + 2 * n)) ++n;
    return n;
}

BRIDGE(b_CFStringGetTypeID) { R32(c, (uint32_t)CFStringGetTypeID()); }

BRIDGE(b_CFStringCreateWithCString)
{
    if (!A(c, 1)) {
        R32(c, 0);
        return;
    }
    RGIVE(c, CFStringCreateWithCString(ALLOC(0), AS(c, 1), A(c, 2)));
}

BRIDGE(b_CFStringCreateWithCStringNoCopy)
{
    if (!A(c, 1)) {
        R32(c, 0);
        return;
    }
    CFStringRef s = cf_settle(CFStringCreateWithCString(ALLOC(0), AS(c, 1), A(c, 2)));
    if (s) cf_free_with_object(s, A(c, 1), cf_deallocator_in(A(c, 3)));
    RCF(c, s);
}

BRIDGE(b_CFStringCreateWithPascalString)
{
    if (!A(c, 1)) {
        R32(c, 0);
        return;
    }
    RGIVE(c, CFStringCreateWithPascalString(ALLOC(0), AP(c, 1), A(c, 2)));
}

BRIDGE(b_CFStringCreateWithPascalStringNoCopy)
{
    if (!A(c, 1)) {
        R32(c, 0);
        return;
    }
    CFStringRef s = cf_settle(CFStringCreateWithPascalString(ALLOC(0), AP(c, 1), A(c, 2)));
    if (s) cf_free_with_object(s, A(c, 1), cf_deallocator_in(A(c, 3)));
    RCF(c, s);
}

BRIDGE(b_CFStringCreateWithCharacters)
{
    int32_t n = (int32_t)A(c, 2);
    RGIVE(c, CFStringCreateWithCharacters(ALLOC(0), n > 0 ? AP(c, 1) : NULL, n > 0 ? n : 0));
}

BRIDGE(b_CFStringCreateWithCharactersNoCopy)
{
    int32_t n = (int32_t)A(c, 2);
    CFStringRef s = cf_settle(CFStringCreateWithCharacters(ALLOC(0), n > 0 ? AP(c, 1) : NULL, n > 0 ? n : 0));
    if (s) cf_free_with_object(s, A(c, 1), cf_deallocator_in(A(c, 3)));
    RCF(c, s);
}

BRIDGE(b_CFStringCreateWithBytes)
{
    int32_t n = (int32_t)A(c, 2);
    RGIVE(c, CFStringCreateWithBytes(ALLOC(0), n > 0 ? AP(c, 1) : NULL, n > 0 ? n : 0, A(c, 3), (Boolean)A(c, 4)));
}

BRIDGE(b_CFStringCreateWithBytesNoCopy)
{
    int32_t n = (int32_t)A(c, 2);
    CFStringRef s = cf_settle(CFStringCreateWithBytes(ALLOC(0), n > 0 ? AP(c, 1) : NULL, n > 0 ? n : 0, A(c, 3), (Boolean)A(c, 4)));
    if (s) cf_free_with_object(s, A(c, 1), cf_deallocator_in(A(c, 5)));
    RCF(c, s);
}

BRIDGE(b_CFStringCreateWithSubstring)
{
    CFStringRef s = S(1);
    RGIVE(c, s ? CFStringCreateWithSubstring(ALLOC(0), s, cf_checked_range(c, 2, CFStringGetLength(s))) : NULL);
}

BRIDGE(b_CFStringCreateCopy)
{
    CFStringRef s = S(1);
    if (s && cf_constant_for_host(s) && ALLOC(0) == cf_guest_allocator()) {
        RCF(c, s);
        return;
    }
    RGIVE(c, s ? CFStringCreateCopy(ALLOC(0), s) : NULL);
}

BRIDGE(b_CFStringCreateMutable) { RGIVE(c, CFStringCreateMutable(ALLOC(0), (int32_t)A(c, 1))); }

BRIDGE(b_CFStringCreateMutableCopy)
{
    CFStringRef s = S(2);
    RGIVE(c, s ? CFStringCreateMutableCopy(ALLOC(0), (int32_t)A(c, 1), s) : CFStringCreateMutable(ALLOC(0), (int32_t)A(c, 1)));
}

BRIDGE(b_CFStringCreateArrayBySeparatingStrings)
{
    CFStringRef s = S(1), sep = S(2);
    RGIVE(c, s && sep ? CFStringCreateArrayBySeparatingStrings(ALLOC(0), s, sep) : NULL);
}

BRIDGE(b_CFStringCreateByCombiningStrings)
{
    CFArrayRef a = cf_array_of_objects(CFA(c, 1));
    CFStringRef sep = S(2);
    CFStringRef result = NULL;
    if (a && sep) {
        CFIndex n = CFArrayGetCount(a), k = 0;
        while (k < n && CFGetTypeID(CFArrayGetValueAtIndex(a, k)) == CFStringGetTypeID()) ++k;
        if (k == n) result = CFStringCreateByCombiningStrings(ALLOC(0), a, sep);
        else s32_warn("CFStringCreateByCombiningStrings: element %ld is not a string", (long)k);
    }
    if (a) CFRelease(a);
    RGIVE(c, result);
}

BRIDGE(b_CFStringCreateExternalRepresentation)
{
    CFStringRef s = S(1);
    RGIVE(c, s ? CFStringCreateExternalRepresentation(ALLOC(0), s, A(c, 2), (UInt8)A(c, 3)) : NULL);
}

BRIDGE(b_CFStringCreateFromExternalRepresentation)
{
    CFDataRef d = CFA(c, 1);
    RGIVE(c, d ? CFStringCreateFromExternalRepresentation(ALLOC(0), d, A(c, 2)) : NULL);
}

BRIDGE(b_CFStringCreateWithFileSystemRepresentation)
{
    RGIVE(c, A(c, 1) ? CFStringCreateWithFileSystemRepresentation(ALLOC(0), AS(c, 1)) : NULL);
}

BRIDGE(b_CFStringCreateArrayWithFindResults)
{
    CFStringRef s = S(1), find = S(2);
    CFArrayRef found = s && find ? CFStringCreateArrayWithFindResults(NULL, s, find, cf_checked_range(c, 3, CFStringGetLength(s)), A(c, 5)) : NULL;
    CFIndex count = found ? CFArrayGetCount(found) : 0;
    if (!count) {
        if (found) CFRelease(found);
        R32(c, 0);
        return;
    }
    uint32_t ranges = gmalloc((size_t)count * 8), *words = malloc((size_t)count * sizeof(*words));
    if (!ranges || !words) s32_fatal("out of memory for the results of a search");
    for (CFIndex k = 0; k < count; ++k) {
        words[k] = ranges + 8 * (uint32_t)k;
        gw_range(words[k], *(const CFRange *)CFArrayGetValueAtIndex(found, k));
    }
    CFArrayRef array = cf_array_of_words(words, count);
    free(words);
    CFRelease(found);
    uint32_t guest = cf_give(array);
    cf_free_with_object(array, ranges, cf_guest_allocator());
    R32(c, guest);
}

static pthread_mutex_t intern_lock = PTHREAD_MUTEX_INITIALIZER;
static CFMutableDictionaryRef interned;

BRIDGE(b_CFStringMakeConstantString)
{
    if (!A(c, 0)) {
        R32(c, 0);
        return;
    }
    CFStringRef key = CFStringCreateWithCString(kCFAllocatorSystemDefault, AS(c, 0), kCFStringEncodingUTF8);
    if (!key) key = CFStringCreateWithCString(kCFAllocatorSystemDefault, AS(c, 0), kCFStringEncodingMacRoman);
    if (!key) {
        R32(c, 0);
        return;
    }
    pthread_mutex_lock(&intern_lock);
    if (!interned) interned = CFDictionaryCreateMutable(kCFAllocatorSystemDefault, 0, &kCFTypeDictionaryKeyCallBacks,
                                                       &kCFTypeDictionaryValueCallBacks);
    CFStringRef found = CFDictionaryGetValue(interned, key);
    if (!found) {
        found = cf_lasting_string(key);
        CFDictionarySetValue(interned, found, found);
        cf_make_immortal(found);
    }
    pthread_mutex_unlock(&intern_lock);
    CFRelease(key);
    RCF(c, found);
}

BRIDGE(b_CFStringGetLength)
{
    CFStringRef s = S(0);
    R32(c, s ? cf_clamp_index(CFStringGetLength(s)) : 0);
}

BRIDGE(b_CFStringGetCharacterAtIndex)
{
    CFStringRef s = S(0);
    int32_t i = (int32_t)A(c, 1);
    R32(c, s && i >= 0 && i < CFStringGetLength(s) ? CFStringGetCharacterAtIndex(s, i) : 0);
}

BRIDGE(b_CFStringGetCharacters)
{
    CFStringRef s = S(0);
    CFIndex length = s ? CFStringGetLength(s) : 0;
    CFRange asked = ARANGE(c, 1);
    if (s && A(c, 3) && asked.location >= 0 && asked.location <= length && asked.length > length - asked.location) {
        /* A range past the end, as long as the program's buffer: what is there is copied, and terminated. */
        CFRange r = CFRangeMake(asked.location, length - asked.location);
        if (r.length > 0) CFStringGetCharacters(s, r, AP(c, 3));
        gw16(A(c, 3) + 2 * (uint32_t)r.length, 0);
        return;
    }
    CFRange r = cf_checked_range(c, 1, length);
    if (s && A(c, 3) && r.length > 0) CFStringGetCharacters(s, r, AP(c, 3));
}

BRIDGE(b_CFStringGetCString)
{
    CFStringRef s = S(0);
    int32_t size = (int32_t)A(c, 2);
    RBOOL(c, s && A(c, 1) && size > 0 && CFStringGetCString(s, AP(c, 1), size, A(c, 3)));
}

static int ascii_superset(CFStringEncoding e)
{
    switch (e) {
    case kCFStringEncodingMacRoman:
    case kCFStringEncodingWindowsLatin1:
    case kCFStringEncodingISOLatin1:
    case kCFStringEncodingNextStepLatin:
    case kCFStringEncodingASCII:
    case kCFStringEncodingUTF8:
        return 1;
    default:
        return e == CFStringGetSystemEncoding();
    }
}

static int byte_encoding(CFStringEncoding e)
{
    return e == kCFStringEncodingUTF8 || CFStringGetMaximumSizeForEncoding(1, e) == 1;
}

static uint32_t constant_cstring(uint32_t value, CFStringEncoding e)
{
    if (handle_is(value)) return 0;
    int unicode = 0;
    uint32_t length = 0;
    uint32_t bytes = cf_constant_string_bytes(value, &unicode, &length);
    if (!bytes || unicode || !ascii_superset(e) || gr8(bytes + length)) return 0;
    if (e != kCFStringEncodingUTF8) {
        for (uint32_t k = 0; k < length; ++k)
            if (gr8(bytes + k) & 0x80) return 0;
    }
    return bytes;
}

BRIDGE(b_CFStringGetCStringPtr)
{
    CFStringEncoding e = A(c, 1);
    uint32_t constant = constant_cstring(A(c, 0), e);
    if (constant) {
        R32(c, constant);
        return;
    }
    CFStringRef s = S(0);
    if (!s || !byte_encoding(e)) {
        R32(c, 0);
        return;
    }
    const char *p = CFStringGetCStringPtr(s, e);
    if (p && h_in_guest(p)) {
        R32(c, h2g(p));
        return;
    }
    CFIndex length = CFStringGetLength(s);
    CFIndex size = CFStringGetMaximumSizeForEncoding(length, e) + 1;
    char *buffer = malloc((size_t)size);
    if (!buffer || !CFStringGetCString(s, buffer, size, e)) {
        free(buffer);
        R32(c, 0);
        return;
    }
    R32(c, cf_guest_copy(s, CF_COPY_CSTRING | e, buffer, (uint32_t)strlen(buffer) + 1));
    free(buffer);
}

BRIDGE(b_CFStringGetCharactersPtr)
{
    CFStringRef s = S(0);
    if (!s) {
        R32(c, 0);
        return;
    }
    const UniChar *p = CFStringGetCharactersPtr(s);
    if (!p) {
        R32(c, 0);
        return;
    }
    if (h_in_guest(p)) {
        R32(c, h2g(p));
        return;
    }
    CFIndex length = CFStringGetLength(s);
    R32(c, cf_guest_copy(s, CF_COPY_UNICHARS, p, (uint32_t)length * 2));
}

BRIDGE(b_CFStringGetPascalString)
{
    CFStringRef s = S(0);
    int32_t size = (int32_t)A(c, 2);
    RBOOL(c, s && A(c, 1) && size > 0 && CFStringGetPascalString(s, AP(c, 1), size, A(c, 3)));
}

BRIDGE(b_CFStringGetPascalStringPtr)
{
    CFStringRef s = S(0);
    unsigned char buffer[256];
    if (!s || !byte_encoding(A(c, 1)) || !CFStringGetPascalString(s, buffer, sizeof(buffer), A(c, 1))) {
        R32(c, 0);
        return;
    }
    R32(c, cf_guest_copy(s, CF_COPY_PASCAL | A(c, 1), buffer, (uint32_t)buffer[0] + 1));
}

BRIDGE(b_CFStringGetBytes)
{
    CFStringRef s = S(0);
    CFIndex used = 0;
    CFIndex converted = 0;
    if (s) converted = CFStringGetBytes(s, cf_checked_range(c, 1, CFStringGetLength(s)), A(c, 3), (UInt8)A(c, 4), (Boolean)A(c, 5),
                                        A(c, 6) ? AP(c, 6) : NULL, (int32_t)A(c, 7), &used);
    if (A(c, 8)) gw32(A(c, 8), (uint32_t)used);
    R32(c, (uint32_t)converted);
}

BRIDGE(b_CFStringGetFileSystemRepresentation)
{
    CFStringRef s = S(0);
    int32_t size = (int32_t)A(c, 2);
    RBOOL(c, s && A(c, 1) && size > 0 && CFStringGetFileSystemRepresentation(s, AP(c, 1), size));
}

BRIDGE(b_CFStringGetMaximumSizeOfFileSystemRepresentation)
{
    CFStringRef s = S(0);
    CFIndex n = s ? CFStringGetLength(s) : 0;
    int ascii = s && CFStringGetBytes(s, CFRangeMake(0, n), kCFStringEncodingASCII, 0, false, NULL, 0, NULL) == n;
    R32(c, s ? cf_clamp_index((ascii ? 3 : 9) * n + 1) : 0);
}

BRIDGE(b_CFStringGetMaximumSizeForEncoding)
{
    R32(c, cf_clamp_index(CFStringGetMaximumSizeForEncoding((int32_t)A(c, 0), A(c, 1))));
}

BRIDGE(b_CFStringGetSmallestEncoding)
{
    CFStringRef s = S(0);
    CFStringEncoding smallest = s ? CFStringGetSmallestEncoding(s) : kCFStringEncodingASCII;
    R32(c, smallest == kCFStringEncodingASCII ? kCFStringEncodingMacRoman : smallest);
}

BRIDGE(b_CFStringTokenizerCopyBestStringLanguage)
{
    CFStringRef s = S(0);
    CFRange range = s ? cf_checked_range(c, 1, CFStringGetLength(s)) : CFRangeMake(0, 0);
    int letters = s && CFStringFindCharacterFromSet(s, CFCharacterSetGetPredefined(kCFCharacterSetLetter), range, 0, NULL);
    RGIVE(c, letters ? CFStringTokenizerCopyBestStringLanguage(s, range) : NULL);
}

BRIDGE(b_CFStringGetFastestEncoding)
{
    CFStringRef s = S(0);
    R32(c, !s || CFStringGetSmallestEncoding(s) == kCFStringEncodingASCII ? kCFStringEncodingMacRoman : CFStringGetFastestEncoding(s));
}

BRIDGE(b_CFStringGetSystemEncoding) { R32(c, CFStringGetSystemEncoding()); }

BRIDGE(b_CFStringGetIntValue)
{
    CFStringRef s = S(0);
    R32(c, s ? (uint32_t)CFStringGetIntValue(s) : 0);
}

BRIDGE(b_CFStringGetDoubleValue)
{
    CFStringRef s = S(0);
    RD(c, s ? CFStringGetDoubleValue(s) : 0.0);
}

static void store_index(uint32_t address, CFIndex value)
{
    if (address) gw32(address, (uint32_t)(int32_t)value);
}

BRIDGE(b_CFStringGetLineBounds)
{
    CFStringRef s = S(0);
    CFIndex begin = 0, end = 0, contents = 0;
    if (s) CFStringGetLineBounds(s, cf_checked_range(c, 1, CFStringGetLength(s)), &begin, &end, &contents);
    store_index(A(c, 3), begin);
    store_index(A(c, 4), end);
    store_index(A(c, 5), contents);
}

BRIDGE(b_CFStringGetParagraphBounds)
{
    CFStringRef s = S(0);
    CFIndex begin = 0, end = 0, contents = 0;
    if (s) CFStringGetParagraphBounds(s, cf_checked_range(c, 1, CFStringGetLength(s)), &begin, &end, &contents);
    store_index(A(c, 3), begin);
    store_index(A(c, 4), end);
    store_index(A(c, 5), contents);
}

BRIDGE(b_CFStringGetRangeOfComposedCharactersAtIndex)
{
    CFStringRef s = S(0);
    RRANGE(c, s ? CFStringGetRangeOfComposedCharactersAtIndex(s, (int32_t)A(c, 1)) : CFRangeMake(kCFNotFound, 0));
}

BRIDGE(b_CFStringIsEncodingAvailable) { RBOOL(c, CFStringIsEncodingAvailable(A(c, 0))); }

BRIDGE(b_CFStringGetNameOfEncoding)
{
    CFStringRef name = CFStringGetNameOfEncoding(A(c, 0));
    cf_make_immortal(name);
    RCF(c, name);
}

BRIDGE(b_CFStringConvertEncodingToNSStringEncoding)
{
    R32(c, (uint32_t)CFStringConvertEncodingToNSStringEncoding(A(c, 0)));
}

BRIDGE(b_CFStringConvertNSStringEncodingToEncoding)
{
    R32(c, CFStringConvertNSStringEncodingToEncoding(A(c, 0)));
}

BRIDGE(b_CFStringConvertEncodingToWindowsCodepage) { R32(c, CFStringConvertEncodingToWindowsCodepage(A(c, 0))); }
BRIDGE(b_CFStringConvertWindowsCodepageToEncoding) { R32(c, CFStringConvertWindowsCodepageToEncoding(A(c, 0))); }

BRIDGE(b_CFStringConvertEncodingToIANACharSetName)
{
    CFStringRef name = CFStringConvertEncodingToIANACharSetName(A(c, 0));
    cf_make_immortal(name);
    RCF(c, name);
}

BRIDGE(b_CFStringConvertIANACharSetNameToEncoding)
{
    CFStringRef s = S(0);
    R32(c, s ? CFStringConvertIANACharSetNameToEncoding(s) : kCFStringEncodingInvalidId);
}

BRIDGE(b_CFStringGetMostCompatibleMacStringEncoding) { R32(c, CFStringGetMostCompatibleMacStringEncoding(A(c, 0))); }

BRIDGE(b_CFStringGetListOfAvailableEncodings)
{
    static uint32_t list;
    if (!list) {
        const CFStringEncoding *host = CFStringGetListOfAvailableEncodings();
        uint32_t n = 0;
        while (host[n] != kCFStringEncodingInvalidId) ++n;
        uint32_t g = bridge_data_alloc(4 * (n + 1));
        for (uint32_t k = 0; k < n; ++k) gw32(g + 4 * k, host[k]);
        gw32(g + 4 * n, kCFStringEncodingInvalidId);
        list = g;
    }
    R32(c, list);
}

BRIDGE(b_CFStringCompare)
{
    CFStringRef a = S(0), b = S(1);
    if (!a || !b) {
        R32(c, (uint32_t)(a ? kCFCompareGreaterThan : b ? kCFCompareLessThan : kCFCompareEqualTo));
        return;
    }
    R32(c, (uint32_t)(int32_t)CFStringCompare(a, b, A(c, 2)));
}

BRIDGE(b_CFStringCompareWithOptions)
{
    CFStringRef a = S(0), b = S(1);
    R32(c, a && b ? (uint32_t)(int32_t)CFStringCompareWithOptions(a, b, cf_checked_range(c, 2, CFStringGetLength(a)), A(c, 4)) : 0);
}

BRIDGE(b_CFStringCompareWithOptionsAndLocale)
{
    CFStringRef a = S(0), b = S(1);
    R32(c, a && b ? (uint32_t)(int32_t)CFStringCompareWithOptionsAndLocale(a, b, cf_checked_range(c, 2, CFStringGetLength(a)), A(c, 4), CFA(c, 5)) : 0);
}

BRIDGE(b_CFStringHasPrefix)
{
    CFStringRef a = S(0), b = S(1);
    RBOOL(c, a && b && CFStringHasPrefix(a, b));
}

BRIDGE(b_CFStringHasSuffix)
{
    CFStringRef a = S(0), b = S(1);
    RBOOL(c, a && b && CFStringHasSuffix(a, b));
}

BRIDGE(b_CFStringFind)
{
    CFStringRef a = S(0), b = S(1);
    RRANGE(c, a && b ? CFStringFind(a, b, A(c, 2)) : CFRangeMake(kCFNotFound, 0));
}

BRIDGE(b_CFStringFindWithOptions)
{
    CFStringRef a = S(0), b = S(1);
    CFRange found = CFRangeMake(kCFNotFound, 0);
    Boolean ok = a && b && CFStringFindWithOptions(a, b, cf_checked_range(c, 2, CFStringGetLength(a)), A(c, 4), &found);
    if (ok) gw_range(A(c, 5), found);
    RBOOL(c, ok);
}

BRIDGE(b_CFStringFindWithOptionsAndLocale)
{
    CFStringRef a = S(0), b = S(1);
    CFRange found = CFRangeMake(kCFNotFound, 0);
    Boolean ok = a && b && CFStringFindWithOptionsAndLocale(a, b, cf_checked_range(c, 2, CFStringGetLength(a)), A(c, 4), CFA(c, 5), &found);
    if (ok) gw_range(A(c, 6), found);
    RBOOL(c, ok);
}

BRIDGE(b_CFStringFindCharacterFromSet)
{
    CFStringRef a = S(0);
    CFCharacterSetRef set = CFA(c, 1);
    CFRange found = CFRangeMake(kCFNotFound, 0);
    Boolean ok = a && set && CFStringFindCharacterFromSet(a, set, cf_checked_range(c, 2, CFStringGetLength(a)), A(c, 4), &found);
    if (ok) gw_range(A(c, 5), found);
    RBOOL(c, ok);
}

BRIDGE(b_CFStringAppend)
{
    CFMutableStringRef m = MS(0);
    CFStringRef s = S(1);
    if (m && s) CFStringAppend(m, s);
}

BRIDGE(b_CFStringAppendCharacters)
{
    CFMutableStringRef m = MS(0);
    int32_t n = (int32_t)A(c, 2);
    if (m && n > 0) CFStringAppendCharacters(m, AP(c, 1), n);
}

BRIDGE(b_CFStringAppendCString)
{
    CFMutableStringRef m = MS(0);
    if (m && A(c, 1)) CFStringAppendCString(m, AS(c, 1), A(c, 2));
}

BRIDGE(b_CFStringAppendPascalString)
{
    CFMutableStringRef m = MS(0);
    if (m && A(c, 1)) CFStringAppendPascalString(m, AP(c, 1), A(c, 2));
}

BRIDGE(b_CFStringInsert)
{
    CFMutableStringRef m = MS(0);
    CFStringRef s = S(2);
    if (m && s) CFStringInsert(m, (int32_t)A(c, 1), s);
}

BRIDGE(b_CFStringDelete)
{
    CFMutableStringRef m = MS(0);
    if (m) CFStringDelete(m, cf_checked_range(c, 1, CFStringGetLength(m)));
}

BRIDGE(b_CFStringReplace)
{
    CFMutableStringRef m = MS(0);
    CFStringRef s = S(3);
    if (m && s) CFStringReplace(m, cf_checked_range(c, 1, CFStringGetLength(m)), s);
}

BRIDGE(b_CFStringReplaceAll)
{
    CFMutableStringRef m = MS(0);
    CFStringRef s = S(1);
    if (m && s) CFStringReplaceAll(m, s);
}

BRIDGE(b_CFStringFindAndReplace)
{
    CFMutableStringRef m = MS(0);
    CFStringRef find = S(1), replace = S(2);
    R32(c, m && find && replace ? cf_clamp_index(CFStringFindAndReplace(m, find, replace, cf_checked_range(c, 3, CFStringGetLength(m)), A(c, 5))) : 0);
}

BRIDGE(b_CFStringPad)
{
    CFMutableStringRef m = MS(0);
    if (m) CFStringPad(m, S(1), (int32_t)A(c, 2), (int32_t)A(c, 3));
}

BRIDGE(b_CFStringTrim)
{
    CFMutableStringRef m = MS(0);
    CFStringRef s = S(1);
    if (m && s) CFStringTrim(m, s);
}

BRIDGE(b_CFStringTrimWhitespace)
{
    CFMutableStringRef m = MS(0);
    if (m) CFStringTrimWhitespace(m);
}

BRIDGE(b_CFStringLowercase)
{
    CFMutableStringRef m = MS(0);
    if (m) CFStringLowercase(m, CFA(c, 1));
}

BRIDGE(b_CFStringUppercase)
{
    CFMutableStringRef m = MS(0);
    if (m) CFStringUppercase(m, CFA(c, 1));
}

BRIDGE(b_CFStringCapitalize)
{
    CFMutableStringRef m = MS(0);
    if (m) CFStringCapitalize(m, CFA(c, 1));
}

BRIDGE(b_CFStringNormalize)
{
    CFMutableStringRef m = MS(0);
    if (m) CFStringNormalize(m, (CFStringNormalizationForm)A(c, 1));
}

BRIDGE(b_CFStringFold)
{
    CFMutableStringRef m = MS(0);
    if (m) CFStringFold(m, A(c, 1), CFA(c, 2));
}

BRIDGE(b_CFStringTransform)
{
    CFMutableStringRef m = MS(0);
    CFStringRef transform = S(2);
    uint32_t range = A(c, 1);
    CFRange r = range ? CFRangeMake((int32_t)gr32(range), (int32_t)gr32(range + 4)) : CFRangeMake(0, 0);
    Boolean ok = m && transform && CFStringTransform(m, range ? &r : NULL, transform, (Boolean)A(c, 3));
    if (ok && range) gw_range(range, r);
    RBOOL(c, ok);
}

BRIDGE(b_CFShowStr)
{
    CFStringRef s = S(0);
    fflush(stdout);
    if (s) CFShowStr(s);
    fflush(stderr);
}

enum { T_INT = 1, T_LL, T_DBL, T_LDBL };

enum { L_NONE, L_HH, L_H, L_L, L_LL, L_LD, L_Z };

struct spec {
    CFIndex start;
    CFIndex end;
    char flags[8];
    int width;
    int width_arg;
    int precision;
    int precision_arg;
    int length;
    UniChar conversion;
    int arg;
};

static int parse_number(const UniChar *u, CFIndex n, CFIndex *i, int *value)
{
    CFIndex k = *i;
    int v = 0, any = 0;
    while (k < n && u[k] >= '0' && u[k] <= '9') {
        v = v * 10 + (u[k] - '0');
        ++k;
        any = 1;
    }
    if (!any) return 0;
    *value = v;
    *i = k;
    return 1;
}

static int parse_position(const UniChar *u, CFIndex n, CFIndex *i, int *position)
{
    CFIndex k = *i;
    int v = 0;
    if (parse_number(u, n, &k, &v) && k < n && u[k] == '$' && v > 0) {
        *position = v - 1;
        *i = k + 1;
        return 1;
    }
    return 0;
}

static int arg_type(const struct spec *s)
{
    switch (s->conversion) {
    case 'd': case 'i': case 'o': case 'u': case 'x': case 'X':
        return s->length == L_LL ? T_LL : T_INT;
    case 'D': case 'O': case 'U':
        return T_INT;
    case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A':
        return s->length == L_LD ? T_LDBL : T_DBL;
    default:
        return T_INT;
    }
}

static int type_size(int type)
{
    return type == T_LL || type == T_DBL ? 8 : type == T_LDBL ? 16 : 4;
}

static void append_ascii(CFMutableStringRef out, const char *text)
{
    CFStringAppendCString(out, text, kCFStringEncodingASCII);
}

static void append_padded(CFMutableStringRef out, CFStringRef piece, const struct spec *s, int width, int precision)
{
    CFIndex length = CFStringGetLength(piece);
    CFStringRef use = piece;
    CFStringRef cut = NULL;
    if (precision >= 0 && precision < length) {
        cut = CFStringCreateWithSubstring(kCFAllocatorSystemDefault, piece, CFRangeMake(0, precision));
        use = cut;
        length = precision;
    }
    int left = strchr(s->flags, '-') != NULL;
    if (!left)
        for (CFIndex k = length; k < width; ++k) CFStringAppendCharacters(out, (const UniChar *)u" ", 1);
    CFStringAppend(out, use);
    if (left)
        for (CFIndex k = length; k < width; ++k) CFStringAppendCharacters(out, (const UniChar *)u" ", 1);
    if (cut) CFRelease(cut);
}

static CFStringRef describe_guest(uint32_t value, const void *locale, int foundation)
{
    if (!value) return CFRetain(CFSTR("(null)"));
    if (foundation) {
        CFStringRef d = s32_guest_object_formatted(value, locale);
        if (d) return d;
    }
    const void *o = s32_cf_from_guest(value);
    if (o) {
        if (CFGetTypeID(o) == CFStringGetTypeID()) return CFRetain(o);
        CFStringRef d = CFStringCreateWithFormat(kCFAllocatorSystemDefault, NULL, CFSTR("%@"), o);
        return d ? d : CFRetain(CFSTR("(null)"));
    }
    CFStringRef d = s32_guest_object_formatted(value, locale);
    if (d) return d;
    return CFStringCreateWithFormat(kCFAllocatorSystemDefault, NULL, CFSTR("<0x%08x>"), value);
}

static CFStringRef decimal_separator(const void *locale)
{
    CFTypeRef value = NULL;
    if (!locale) return NULL;
    if (CFGetTypeID(locale) == CFLocaleGetTypeID()) value = CFLocaleGetValue(locale, kCFLocaleDecimalSeparator);
    else if (CFGetTypeID(locale) == CFDictionaryGetTypeID()) value = CFDictionaryGetValue(locale, CFSTR("NSDecimalSeparator"));
    return value && CFGetTypeID(value) == CFStringGetTypeID() ? value : NULL;
}

/* From the 10.8 SDK on, a number formatted for a locale has its thousands separators, digits and sign too. */
static int append_localized(CFMutableStringRef out, const void *locale, const char *spec, int is_double, long long whole, double real)
{
    if (!locale || CFGetTypeID(locale) != CFLocaleGetTypeID() || s32_sdk_release() < 8) return 0;
    CFStringRef format = CFStringCreateWithCString(kCFAllocatorSystemDefault, spec, kCFStringEncodingASCII);
    CFStringRef text = !format ? NULL : is_double ? CFStringCreateWithFormat(kCFAllocatorSystemDefault, locale, format, real)
                                                  : CFStringCreateWithFormat(kCFAllocatorSystemDefault, locale, format, whole);
    if (format) CFRelease(format);
    if (!text) return 0;
    CFStringAppend(out, text);
    CFRelease(text);
    return 1;
}

static void append_format(CFMutableStringRef out, CFStringRef format, uint32_t args, const void *locale, int foundation)
{
    if (!format) return;
    CFStringRef separator = decimal_separator(locale);
    CFIndex n = CFStringGetLength(format);
    UniChar *u = malloc(sizeof(UniChar) * (size_t)(n + 1));
    if (!u) return;
    CFStringGetCharacters(format, CFRangeMake(0, n), u);
    u[n] = 0;
    size_t capacity = 16, count = 0;
    struct spec *specs = malloc(capacity * sizeof(*specs));
    int types[256] = {0};
    int next_arg = 0, max_arg = -1;
    for (CFIndex i = 0; i < n; ++i) {
        if (u[i] != '%') continue;
        struct spec s;
        memset(&s, 0, sizeof(s));
        s.start = i;
        s.width = -1;
        s.width_arg = -1;
        s.precision = -1;
        s.precision_arg = -1;
        s.arg = -1;
        CFIndex k = i + 1;
        int position = -1;
        parse_position(u, n, &k, &position);
        for (int nflags = 0; k < n && u[k] < 128;) {
            char ch = (char)u[k];
            if (ch && strchr("-+ #0", ch)) {
                if (!strchr(s.flags, ch)) s.flags[nflags++] = ch;
                ++k;
            } else if (ch == '*' || ch == '.' || isdigit(ch)) {
                int *value = ch == '.' ? &s.precision : &s.width, *arg = ch == '.' ? &s.precision_arg : &s.width_arg;
                if (ch == '.') {
                    ++k;
                    s.precision = 0;
                }
                if (k < n && u[k] == '*') {
                    int p = -1;
                    ++k;
                    *arg = parse_position(u, n, &k, &p) ? p : next_arg++;
                } else {
                    parse_number(u, n, &k, value);
                }
            } else if (ch && strchr("hlqjLzt", ch)) {
                int twice = k + 1 < n && u[k + 1] == u[k] && (ch == 'h' || ch == 'l');
                s.length = ch == 'h' ? (twice ? L_HH : L_H) : ch == 'l' ? (twice ? L_LL : L_L) : ch == 'L' ? L_LD : ch == 'z' || ch == 't' ? L_Z : L_LL;
                k += 1 + twice;
            } else {
                break;
            }
        }
        if (k >= n) {
            s.conversion = 0;
            s.end = n;
        } else {
            s.conversion = u[k];
            s.end = k + 1;
        }
        if (s.conversion && s.conversion != '%' && strchr("diouxXDOUeEfFgGaAcCsSp@n", s.conversion < 128 ? (char)s.conversion : '?')) {
            s.arg = position >= 0 ? position : next_arg++;
        }
        if (s.width_arg >= 0 && s.width_arg < 256) types[s.width_arg] = T_INT;
        if (s.precision_arg >= 0 && s.precision_arg < 256) types[s.precision_arg] = T_INT;
        if (s.arg >= 0 && s.arg < 256) types[s.arg] = arg_type(&s);
        int highest = s.arg;
        if (s.width_arg > highest) highest = s.width_arg;
        if (s.precision_arg > highest) highest = s.precision_arg;
        if (highest > max_arg) max_arg = highest;
        if (count == capacity) {
            capacity *= 2;
            specs = realloc(specs, capacity * sizeof(*specs));
        }
        specs[count++] = s;
        i = s.end - 1;
    }
    if (max_arg > 255) max_arg = 255;
    uint32_t offsets[256];
    uint32_t offset = 0;
    for (int k = 0; k <= max_arg; ++k) {
        offsets[k] = offset;
        offset += (uint32_t)type_size(types[k] ? types[k] : T_INT);
    }
    CFIndex cursor = 0;
    for (size_t k = 0; k < count; ++k) {
        struct spec *s = &specs[k];
        if (s->start > cursor) CFStringAppendCharacters(out, u + cursor, s->start - cursor);
        cursor = s->end;
        int width = s->width, precision = s->precision;
        if (width < 0 && s->width_arg >= 0 && s->width_arg < 256) {
            width = (int32_t)gr32(args + offsets[s->width_arg]);
            if (width < 0) {
                size_t len = strlen(s->flags);
                if (len < 7) s->flags[len] = '-', s->flags[len + 1] = 0;
                width = -width;
            }
        }
        if (s->precision_arg >= 0 && s->precision_arg < 256) {
            precision = (int32_t)gr32(args + offsets[s->precision_arg]);
            if (precision < 0) precision = -1;
        }
        uint32_t at = s->arg >= 0 && s->arg < 256 ? args + offsets[s->arg] : 0;
        char spec[64];
        int sn = snprintf(spec, sizeof(spec), "%%%s", s->flags);
        if (width >= 0) sn += snprintf(spec + sn, sizeof(spec) - (size_t)sn, "%d", width);
        if (precision >= 0) sn += snprintf(spec + sn, sizeof(spec) - (size_t)sn, ".%d", precision);
        char text[512];
        text[0] = 0;
        switch (s->conversion) {
        case '%':
            CFStringAppendCharacters(out, (const UniChar *)u"%", 1);
            break;
        case 'd': case 'i': case 'D': {
            long long v = s->length == L_LL && s->conversion != 'D' ? (long long)gr64(at) : (int32_t)gr32(at);
            if (s->length == L_HH) v = (signed char)v;
            if (s->length == L_H) v = (short)v;
            snprintf(spec + sn, sizeof(spec) - (size_t)sn, "lld");
            if (append_localized(out, locale, spec, 0, v, 0)) break;
            snprintf(text, sizeof(text), spec, v);
            append_ascii(out, text);
            break;
        }
        case 'o': case 'u': case 'x': case 'X': case 'O': case 'U': {
            int wide = s->length == L_LL && s->conversion != 'O' && s->conversion != 'U';
            unsigned long long v = wide ? gr64(at) : gr32(at);
            if (s->length == L_HH) v &= 0xff;
            if (s->length == L_H) v &= 0xffff;
            char conv = s->conversion == 'O' ? 'o' : s->conversion == 'U' ? 'u' : (char)s->conversion;
            snprintf(spec + sn, sizeof(spec) - (size_t)sn, "ll%c", conv);
            if (conv == 'u' && append_localized(out, locale, spec, 0, (long long)v, 0)) break;
            snprintf(text, sizeof(text), spec, v);
            append_ascii(out, text);
            break;
        }
        case 'e': case 'E': case 'f': case 'F': case 'g': case 'G': case 'a': case 'A': {
            double v;
            if (s->length == L_LD) {
                uint8_t bytes[10];
                memcpy(bytes, g2h(at), 10);
                v = f80_to_double(bytes);
            } else {
                uint64_t bits = gr64(at);
                memcpy(&v, &bits, 8);
            }
            snprintf(spec + sn, sizeof(spec) - (size_t)sn, "%c", (char)s->conversion);
            if (append_localized(out, locale, spec, 1, 0, v)) break;
            snprintf(text, sizeof(text), spec, v);
            char *point = separator ? strchr(text, '.') : NULL;
            if (point) *point = 0;
            append_ascii(out, text);
            if (point) {
                CFStringAppend(out, separator);
                append_ascii(out, point + 1);
            }
            break;
        }
        case 'p': {
            char hex[16];
            snprintf(hex, sizeof(hex), "0x%x", gr32(at));
            CFStringRef piece = CFStringCreateWithCString(kCFAllocatorSystemDefault, hex, kCFStringEncodingASCII);
            append_padded(out, piece, s, width, -1);
            CFRelease(piece);
            break;
        }
        case 'c': {
            uint8_t ch = (uint8_t)gr32(at);
            CFStringRef piece;
            if (s->length == L_L) piece = CFStringCreateWithCharacters(kCFAllocatorSystemDefault, (const UniChar[]){(UniChar)gr32(at)}, 1);
            else piece = CFStringCreateWithBytes(kCFAllocatorSystemDefault, &ch, 1, CFStringGetSystemEncoding(), false);
            if (piece) {
                append_padded(out, piece, s, width, -1);
                CFRelease(piece);
            }
            break;
        }
        case 'C': {
            UniChar ch = (UniChar)gr32(at);
            CFStringRef piece = CFStringCreateWithCharacters(kCFAllocatorSystemDefault, &ch, 1);
            append_padded(out, piece, s, width, -1);
            CFRelease(piece);
            break;
        }
        case 's': case 'S': {
            uint32_t p = gr32(at);
            CFStringRef piece;
            if (!p) piece = CFRetain(CFSTR("(null)"));
            else if (s->conversion == 'S' || s->length == L_L) {
                uint32_t len = guest_unilen(p);
                if (precision >= 0 && (uint32_t)precision < len) len = (uint32_t)precision;
                piece = CFStringCreateWithCharacters(kCFAllocatorSystemDefault, g2h(p), len);
            } else {
                uint32_t len = guest_strlen(p);
                if (precision >= 0 && (uint32_t)precision < len) len = (uint32_t)precision;
                piece = CFStringCreateWithBytes(kCFAllocatorSystemDefault, g2h(p), len, CFStringGetSystemEncoding(), false);
                if (!piece) piece = CFStringCreateWithBytes(kCFAllocatorSystemDefault, g2h(p), len, kCFStringEncodingISOLatin1, false);
            }
            if (piece) {
                append_padded(out, piece, s, width, -1);
                CFRelease(piece);
            }
            break;
        }
        case '@': {
            CFStringRef piece = describe_guest(gr32(at), locale, foundation);
            CFStringAppend(out, piece);
            CFRelease(piece);
            break;
        }
        case 'n': {
            uint32_t p = gr32(at);
            CFIndex so_far = CFStringGetLength(out);
            if (p) {
                if (s->length == L_HH) gw8(p, (uint8_t)so_far);
                else if (s->length == L_H) gw16(p, (uint16_t)so_far);
                else if (s->length == L_LL) gw64(p, (uint64_t)so_far);
                else gw32(p, (uint32_t)so_far);
            }
            break;
        }
        case 0:
            break;
        default:
            CFStringAppendCharacters(out, u + s->start + 1, 1);
            break;
        }
    }
    if (cursor < n) CFStringAppendCharacters(out, u + cursor, n - cursor);
    free(specs);
    free(u);
}

void cf_append_format(CFMutableStringRef out, CFStringRef format, uint32_t args, const void *locale)
{
    append_format(out, format, args, locale, 0);
}

static CFStringRef create_format(CFStringRef format, uint32_t args, const void *locale, int foundation)
{
    CFMutableStringRef out = CFStringCreateMutable(kCFAllocatorSystemDefault, 0);
    append_format(out, format, args, locale, foundation);
    CFStringRef result = CFStringCreateCopy(cf_guest_allocator(), out);
    CFRelease(out);
    return result;
}

CFStringRef cf_format(CFStringRef format, uint32_t args, const void *locale) { return create_format(format, args, locale, 0); }

CFStringRef cf_format_objects(CFStringRef format, uint32_t args, const void *locale)
{
    return create_format(format, args, locale, 1);
}

BRIDGE(b_CFStringCreateWithFormat) { RGIVE(c, cf_format(S(2), c->sp + 16, CFA(c, 1))); }
BRIDGE(b_CFStringCreateWithFormatAndArguments) { RGIVE(c, cf_format(S(2), A(c, 3), CFA(c, 1))); }

BRIDGE(b_CFStringAppendFormat)
{
    CFMutableStringRef m = MS(0);
    if (m) cf_append_format(m, S(2), c->sp + 16, CFA(c, 1));
}

BRIDGE(b_CFStringAppendFormatAndArguments)
{
    CFMutableStringRef m = MS(0);
    if (m) cf_append_format(m, S(2), A(c, 3), CFA(c, 1));
}

BRIDGE(b_CFCharacterSetGetTypeID) { R32(c, (uint32_t)CFCharacterSetGetTypeID()); }

BRIDGE(b_CFCharacterSetGetPredefined)
{
    CFCharacterSetRef set = CFCharacterSetGetPredefined((CFCharacterSetPredefinedSet)A(c, 0));
    cf_make_immortal(set);
    RCF(c, set);
}

BRIDGE(b_CFCharacterSetCreateWithCharactersInRange)
{
    RGIVE(c, CFCharacterSetCreateWithCharactersInRange(ALLOC(0), ARANGE(c, 1)));
}

BRIDGE(b_CFCharacterSetCreateWithCharactersInString)
{
    CFStringRef s = S(1);
    RGIVE(c, s ? CFCharacterSetCreateWithCharactersInString(ALLOC(0), s) : NULL);
}

BRIDGE(b_CFCharacterSetCreateWithBitmapRepresentation)
{
    RGIVE(c, CFCharacterSetCreateWithBitmapRepresentation(ALLOC(0), CFA(c, 1)));
}

BRIDGE(b_CFCharacterSetCreateBitmapRepresentation)
{
    CFCharacterSetRef set = CFA(c, 1);
    RGIVE(c, set ? CFCharacterSetCreateBitmapRepresentation(ALLOC(0), set) : NULL);
}

BRIDGE(b_CFCharacterSetCreateMutable) { RGIVE(c, CFCharacterSetCreateMutable(ALLOC(0))); }

BRIDGE(b_CFCharacterSetCreateCopy)
{
    CFCharacterSetRef set = CFA(c, 1);
    RGIVE(c, set ? CFCharacterSetCreateCopy(ALLOC(0), set) : NULL);
}

BRIDGE(b_CFCharacterSetCreateMutableCopy)
{
    CFCharacterSetRef set = CFA(c, 1);
    RGIVE(c, set ? CFCharacterSetCreateMutableCopy(ALLOC(0), set) : CFCharacterSetCreateMutable(ALLOC(0)));
}

BRIDGE(b_CFCharacterSetCreateInvertedSet)
{
    CFCharacterSetRef set = CFA(c, 1);
    RGIVE(c, set ? CFCharacterSetCreateInvertedSet(ALLOC(0), set) : NULL);
}

BRIDGE(b_CFCharacterSetIsCharacterMember)
{
    CFCharacterSetRef set = CFA(c, 0);
    RBOOL(c, set && CFCharacterSetIsCharacterMember(set, (UniChar)A(c, 1)));
}

/* CoreFoundation's private question; its numbers are those of the predefined sets */
BRIDGE(b_CFUniCharIsMemberOf)
{
    const uint32_t which = A(c, 1);
    CFCharacterSetRef set = which >= 1 && which <= 15 ? CFCharacterSetGetPredefined((CFCharacterSetPredefinedSet)which) : NULL;
    RBOOL(c, set && CFCharacterSetIsLongCharacterMember(set, A(c, 0)));
}

BRIDGE(b_CFCharacterSetIsLongCharacterMember)
{
    CFCharacterSetRef set = CFA(c, 0);
    RBOOL(c, set && CFCharacterSetIsLongCharacterMember(set, A(c, 1)));
}

BRIDGE(b_CFCharacterSetIsSupersetOfSet)
{
    CFCharacterSetRef a = CFA(c, 0), b = CFA(c, 1);
    RBOOL(c, a && b && CFCharacterSetIsSupersetOfSet(a, b));
}

BRIDGE(b_CFCharacterSetHasMemberInPlane)
{
    CFCharacterSetRef set = CFA(c, 0);
    RBOOL(c, set && CFCharacterSetHasMemberInPlane(set, (CFIndex)(int32_t)A(c, 1)));
}

BRIDGE(b_CFCharacterSetAddCharactersInRange)
{
    CFMutableCharacterSetRef set = (CFMutableCharacterSetRef)CFA(c, 0);
    if (set) CFCharacterSetAddCharactersInRange(set, ARANGE(c, 1));
}

BRIDGE(b_CFCharacterSetRemoveCharactersInRange)
{
    CFMutableCharacterSetRef set = (CFMutableCharacterSetRef)CFA(c, 0);
    if (set) CFCharacterSetRemoveCharactersInRange(set, ARANGE(c, 1));
}

BRIDGE(b_CFCharacterSetAddCharactersInString)
{
    CFMutableCharacterSetRef set = (CFMutableCharacterSetRef)CFA(c, 0);
    CFStringRef s = S(1);
    if (set && s) CFCharacterSetAddCharactersInString(set, s);
}

BRIDGE(b_CFCharacterSetRemoveCharactersInString)
{
    CFMutableCharacterSetRef set = (CFMutableCharacterSetRef)CFA(c, 0);
    CFStringRef s = S(1);
    if (set && s) CFCharacterSetRemoveCharactersInString(set, s);
}

BRIDGE(b_CFCharacterSetUnion)
{
    CFMutableCharacterSetRef set = (CFMutableCharacterSetRef)CFA(c, 0);
    CFCharacterSetRef other = CFA(c, 1);
    if (set && other) CFCharacterSetUnion(set, other);
}

BRIDGE(b_CFCharacterSetIntersect)
{
    CFMutableCharacterSetRef set = (CFMutableCharacterSetRef)CFA(c, 0);
    CFCharacterSetRef other = CFA(c, 1);
    if (set && other) CFCharacterSetIntersect(set, other);
}

BRIDGE(b_CFCharacterSetInvert)
{
    CFMutableCharacterSetRef set = (CFMutableCharacterSetRef)CFA(c, 0);
    if (set) CFCharacterSetInvert(set);
}

static const struct bridge_def defs[] = {
    BFN("_CFStringGetTypeID", b_CFStringGetTypeID),
    BFN("_CFStringCreateWithCString", b_CFStringCreateWithCString),
    BFN("_CFStringCreateWithCStringNoCopy", b_CFStringCreateWithCStringNoCopy),
    BFN("_CFStringCreateWithPascalString", b_CFStringCreateWithPascalString),
    BFN("_CFStringCreateWithPascalStringNoCopy", b_CFStringCreateWithPascalStringNoCopy),
    BFN("_CFStringCreateWithCharacters", b_CFStringCreateWithCharacters),
    BFN("_CFStringCreateWithCharactersNoCopy", b_CFStringCreateWithCharactersNoCopy),
    BFN("_CFStringCreateWithBytes", b_CFStringCreateWithBytes),
    BFN("_CFStringCreateWithBytesNoCopy", b_CFStringCreateWithBytesNoCopy),
    BFN("_CFStringCreateWithSubstring", b_CFStringCreateWithSubstring),
    BFN("_CFStringCreateCopy", b_CFStringCreateCopy),
    BFN("_CFStringCreateMutable", b_CFStringCreateMutable),
    BFN("_CFStringCreateMutableCopy", b_CFStringCreateMutableCopy),
    BFN("_CFStringCreateArrayBySeparatingStrings", b_CFStringCreateArrayBySeparatingStrings),
    BFN("_CFStringCreateByCombiningStrings", b_CFStringCreateByCombiningStrings),
    BFN("_CFStringCreateExternalRepresentation", b_CFStringCreateExternalRepresentation),
    BFN("_CFStringCreateFromExternalRepresentation", b_CFStringCreateFromExternalRepresentation),
    BFN("_CFStringCreateWithFileSystemRepresentation", b_CFStringCreateWithFileSystemRepresentation),
    BFN("_CFStringCreateArrayWithFindResults", b_CFStringCreateArrayWithFindResults),
    BFN("_CFStringCreateWithFormat", b_CFStringCreateWithFormat),
    BFN("_CFStringCreateWithFormatAndArguments", b_CFStringCreateWithFormatAndArguments),
    BFN("___CFStringMakeConstantString", b_CFStringMakeConstantString),
    BFN("_CFStringGetLength", b_CFStringGetLength),
    BFN("_CFStringGetCharacterAtIndex", b_CFStringGetCharacterAtIndex),
    BFN("_CFStringGetCharacters", b_CFStringGetCharacters),
    BFN("_CFStringGetCString", b_CFStringGetCString),
    BFN("_CFStringGetCStringPtr", b_CFStringGetCStringPtr),
    BFN("_CFStringGetCharactersPtr", b_CFStringGetCharactersPtr),
    BFN("_CFStringGetPascalString", b_CFStringGetPascalString),
    BFN("_CFStringGetPascalStringPtr", b_CFStringGetPascalStringPtr),
    BFN("_CFStringGetBytes", b_CFStringGetBytes),
    BFN("_CFStringGetFileSystemRepresentation", b_CFStringGetFileSystemRepresentation),
    BFN("_CFStringGetMaximumSizeOfFileSystemRepresentation", b_CFStringGetMaximumSizeOfFileSystemRepresentation),
    BFN("_CFStringGetMaximumSizeForEncoding", b_CFStringGetMaximumSizeForEncoding),
    BFN("_CFStringGetSmallestEncoding", b_CFStringGetSmallestEncoding),
    BFN("_CFStringGetFastestEncoding", b_CFStringGetFastestEncoding),
    BFN("_CFStringTokenizerCopyBestStringLanguage", b_CFStringTokenizerCopyBestStringLanguage),
    BFN("_CFStringGetSystemEncoding", b_CFStringGetSystemEncoding),
    BFN("_CFStringGetIntValue", b_CFStringGetIntValue),
    BFN("_CFStringGetDoubleValue", b_CFStringGetDoubleValue),
    BFN("_CFStringGetLineBounds", b_CFStringGetLineBounds),
    BFN("_CFStringGetParagraphBounds", b_CFStringGetParagraphBounds),
    BFN("_CFStringGetRangeOfComposedCharactersAtIndex", b_CFStringGetRangeOfComposedCharactersAtIndex),
    BFN("_CFStringIsEncodingAvailable", b_CFStringIsEncodingAvailable),
    BFN("_CFStringGetNameOfEncoding", b_CFStringGetNameOfEncoding),
    BFN("_CFStringConvertEncodingToNSStringEncoding", b_CFStringConvertEncodingToNSStringEncoding),
    BFN("_CFStringConvertNSStringEncodingToEncoding", b_CFStringConvertNSStringEncodingToEncoding),
    BFN("_CFStringConvertEncodingToWindowsCodepage", b_CFStringConvertEncodingToWindowsCodepage),
    BFN("_CFStringConvertWindowsCodepageToEncoding", b_CFStringConvertWindowsCodepageToEncoding),
    BFN("_CFStringConvertEncodingToIANACharSetName", b_CFStringConvertEncodingToIANACharSetName),
    BFN("_CFStringConvertIANACharSetNameToEncoding", b_CFStringConvertIANACharSetNameToEncoding),
    BFN("_CFStringGetMostCompatibleMacStringEncoding", b_CFStringGetMostCompatibleMacStringEncoding),
    BFN("_CFStringGetListOfAvailableEncodings", b_CFStringGetListOfAvailableEncodings),
    BFN("_CFStringCompare", b_CFStringCompare),
    BFN("_CFStringCompareWithOptions", b_CFStringCompareWithOptions),
    BFN("_CFStringCompareWithOptionsAndLocale", b_CFStringCompareWithOptionsAndLocale),
    BFN("_CFStringHasPrefix", b_CFStringHasPrefix),
    BFN("_CFStringHasSuffix", b_CFStringHasSuffix),
    BFN("_CFStringFind", b_CFStringFind),
    BFN("_CFStringFindWithOptions", b_CFStringFindWithOptions),
    BFN("_CFStringFindWithOptionsAndLocale", b_CFStringFindWithOptionsAndLocale),
    BFN("_CFStringFindCharacterFromSet", b_CFStringFindCharacterFromSet),
    BFN("_CFStringAppend", b_CFStringAppend),
    BFN("_CFStringAppendCharacters", b_CFStringAppendCharacters),
    BFN("_CFStringAppendCString", b_CFStringAppendCString),
    BFN("_CFStringAppendPascalString", b_CFStringAppendPascalString),
    BFN("_CFStringAppendFormat", b_CFStringAppendFormat),
    BFN("_CFStringAppendFormatAndArguments", b_CFStringAppendFormatAndArguments),
    BFN("_CFStringInsert", b_CFStringInsert),
    BFN("_CFStringDelete", b_CFStringDelete),
    BFN("_CFStringReplace", b_CFStringReplace),
    BFN("_CFStringReplaceAll", b_CFStringReplaceAll),
    BFN("_CFStringFindAndReplace", b_CFStringFindAndReplace),
    BFN("_CFStringPad", b_CFStringPad),
    BFN("_CFStringTrim", b_CFStringTrim),
    BFN("_CFStringTrimWhitespace", b_CFStringTrimWhitespace),
    BFN("_CFStringLowercase", b_CFStringLowercase),
    BFN("_CFStringUppercase", b_CFStringUppercase),
    BFN("_CFStringCapitalize", b_CFStringCapitalize),
    BFN("_CFStringNormalize", b_CFStringNormalize),
    BFN("_CFStringFold", b_CFStringFold),
    BFN("_CFStringTransform", b_CFStringTransform),
    BFN("_CFShowStr", b_CFShowStr),
    BFN("_CFCharacterSetGetTypeID", b_CFCharacterSetGetTypeID),
    BFN("_CFCharacterSetGetPredefined", b_CFCharacterSetGetPredefined),
    BFN("_CFCharacterSetCreateWithCharactersInRange", b_CFCharacterSetCreateWithCharactersInRange),
    BFN("_CFCharacterSetCreateWithCharactersInString", b_CFCharacterSetCreateWithCharactersInString),
    BFN("_CFCharacterSetCreateWithBitmapRepresentation", b_CFCharacterSetCreateWithBitmapRepresentation),
    BFN("_CFCharacterSetCreateBitmapRepresentation", b_CFCharacterSetCreateBitmapRepresentation),
    BFN("_CFCharacterSetCreateMutable", b_CFCharacterSetCreateMutable),
    BFN("_CFCharacterSetCreateCopy", b_CFCharacterSetCreateCopy),
    BFN("_CFCharacterSetCreateMutableCopy", b_CFCharacterSetCreateMutableCopy),
    BFN("_CFCharacterSetCreateInvertedSet", b_CFCharacterSetCreateInvertedSet),
    BFN("_CFCharacterSetIsCharacterMember", b_CFCharacterSetIsCharacterMember),
    BFN("_CFUniCharIsMemberOf", b_CFUniCharIsMemberOf),
    BFN("_CFCharacterSetIsLongCharacterMember", b_CFCharacterSetIsLongCharacterMember),
    BFN("_CFCharacterSetIsSupersetOfSet", b_CFCharacterSetIsSupersetOfSet),
    BFN("_CFCharacterSetHasMemberInPlane", b_CFCharacterSetHasMemberInPlane),
    BFN("_CFCharacterSetAddCharactersInRange", b_CFCharacterSetAddCharactersInRange),
    BFN("_CFCharacterSetRemoveCharactersInRange", b_CFCharacterSetRemoveCharactersInRange),
    BFN("_CFCharacterSetAddCharactersInString", b_CFCharacterSetAddCharactersInString),
    BFN("_CFCharacterSetRemoveCharactersInString", b_CFCharacterSetRemoveCharactersInString),
    BFN("_CFCharacterSetUnion", b_CFCharacterSetUnion),
    BFN("_CFCharacterSetIntersect", b_CFCharacterSetIntersect),
    BFN("_CFCharacterSetInvert", b_CFCharacterSetInvert),
};

void cf_string_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
