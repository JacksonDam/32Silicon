#include "bridge.h"
#include "handles.h"
#include "../gmem.h"
#include "../log.h"

#include <unicode/uchar.h>
#include <unicode/uregex.h>
#include <unicode/ustring.h>

/* what RegexKitLite, the eON games and programs that bring a WebKit along use of libicucore. An expression reads the text it was given in place, so the guest keeps that
   memory for as long as it would on a Mac */

_Static_assert(sizeof(UChar) == 2 && sizeof(UErrorCode) == 4 && sizeof(UParseError) == 72, "as on i386");

static URegularExpression *regex_at(uint32_t handle)
{
    return handle && handle_is_opaque(handle) ? handle_host(handle) : NULL;
}

static void opened(struct gcall *c, URegularExpression *regex) { R32(c, regex ? handle_for_opaque(regex) : 0); }

BRIDGE(b_uregex_open)
{
    opened(c, uregex_open(AP(c, 0), (int32_t)A(c, 1), A(c, 2), AP(c, 3), AP(c, 4)));
}

BRIDGE(b_uregex_clone) { opened(c, uregex_clone(regex_at(A(c, 0)), AP(c, 1))); }

BRIDGE(b_uregex_close)
{
    URegularExpression *regex = regex_at(A(c, 0));
    if (!regex) return;
    handle_drop(A(c, 0));
    uregex_close(regex);
}

BRIDGE(b_uregex_setText) { uregex_setText(regex_at(A(c, 0)), AP(c, 1), (int32_t)A(c, 2), AP(c, 3)); }
BRIDGE(b_uregex_reset) { uregex_reset(regex_at(A(c, 0)), (int32_t)A(c, 1), AP(c, 2)); }
BRIDGE(b_uregex_find) { R32(c, (uint8_t)uregex_find(regex_at(A(c, 0)), (int32_t)A(c, 1), AP(c, 2))); }
BRIDGE(b_uregex_findNext) { R32(c, (uint8_t)uregex_findNext(regex_at(A(c, 0)), AP(c, 1))); }
BRIDGE(b_uregex_groupCount) { R32(c, (uint32_t)uregex_groupCount(regex_at(A(c, 0)), AP(c, 1))); }
BRIDGE(b_uregex_start) { R32(c, (uint32_t)uregex_start(regex_at(A(c, 0)), (int32_t)A(c, 1), AP(c, 2))); }
BRIDGE(b_uregex_end) { R32(c, (uint32_t)uregex_end(regex_at(A(c, 0)), (int32_t)A(c, 1), AP(c, 2))); }

/* the two append calls move the guest's 32-bit buffer pointer on */
BRIDGE(b_uregex_appendReplacement)
{
    uint32_t cell = A(c, 3);
    UChar *start = cell ? gp(gr32(cell)) : NULL, *buffer = start;
    R32(c, (uint32_t)uregex_appendReplacement(regex_at(A(c, 0)), AP(c, 1), (int32_t)A(c, 2), cell ? &buffer : NULL, AP(c, 4), AP(c, 5)));
    if (buffer != start) gw32(cell, h2g(buffer));
}

BRIDGE(b_uregex_appendTail)
{
    uint32_t cell = A(c, 1);
    UChar *start = cell ? gp(gr32(cell)) : NULL, *buffer = start;
    R32(c, (uint32_t)uregex_appendTail(regex_at(A(c, 0)), cell ? &buffer : NULL, AP(c, 2), AP(c, 3)));
    if (buffer != start) gw32(cell, h2g(buffer));
}

BRIDGE(b_u_errorName) { R32(c, s32_static_string(u_errorName((UErrorCode)A(c, 0)))); }
BRIDGE(b_u_strlen) { R32(c, (uint32_t)u_strlen(AP(c, 0))); }

BRIDGE(b_u_tolower) { R32(c, (uint32_t)u_tolower((UChar32)A(c, 0))); }
BRIDGE(b_u_toupper) { R32(c, (uint32_t)u_toupper((UChar32)A(c, 0))); }

BRIDGE(b_u_foldCase) { R32(c, (uint32_t)u_foldCase((UChar32)A(c, 0), A(c, 1))); }
BRIDGE(b_u_totitle) { R32(c, (uint32_t)u_totitle((UChar32)A(c, 0))); }
BRIDGE(b_u_charMirror) { R32(c, (uint32_t)u_charMirror((UChar32)A(c, 0))); }
BRIDGE(b_u_charDirection) { R32(c, (uint32_t)u_charDirection((UChar32)A(c, 0))); }
BRIDGE(b_u_charType) { R32(c, (uint32_t)(int32_t)u_charType((UChar32)A(c, 0))); }
BRIDGE(b_u_getCombiningClass) { R32(c, u_getCombiningClass((UChar32)A(c, 0))); }
BRIDGE(b_u_getIntPropertyValue) { R32(c, (uint32_t)u_getIntPropertyValue((UChar32)A(c, 0), (UProperty)A(c, 1))); }
BRIDGE(b_u_isprint) { R32(c, (uint8_t)u_isprint((UChar32)A(c, 0))); }
BRIDGE(b_u_ispunct) { R32(c, (uint8_t)u_ispunct((UChar32)A(c, 0))); }
BRIDGE(b_u_memcasecmp) { R32(c, (uint32_t)u_memcasecmp(AP(c, 0), AP(c, 1), (int32_t)A(c, 2), A(c, 3))); }

BRIDGE(b_u_memcmp) { R32(c, (uint32_t)u_memcmp(AP(c, 0), AP(c, 1), (int32_t)A(c, 2))); }

BRIDGE(b_u_strFromUTF8)
{
    R32(c, u_strFromUTF8(AP(c, 0), (int32_t)A(c, 1), AP(c, 2), AP(c, 3), (int32_t)A(c, 4), AP(c, 5)) ? A(c, 0) : 0);
}

BRIDGE(b_u_strToUTF8) { R32(c, u_strToUTF8(AP(c, 0), (int32_t)A(c, 1), AP(c, 2), AP(c, 3), (int32_t)A(c, 4), AP(c, 5)) ? A(c, 0) : 0); }

#define CHANGED_CASE(name, last) BRIDGE(b_##name) { R32(c, (uint32_t)name(AP(c, 0), (int32_t)A(c, 1), AP(c, 2), (int32_t)A(c, 3), last, AP(c, 5))); }
CHANGED_CASE(u_strFoldCase, A(c, 4))
CHANGED_CASE(u_strToLower, AP(c, 4))
CHANGED_CASE(u_strToUpper, AP(c, 4))

/* Host names, normal forms, boundaries in a text and the order of texts. libicucore exports them too, and the SDK has no headers for them. */

typedef struct UBreakIterator UBreakIterator;
typedef struct UCollator UCollator;

int32_t uidna_IDNToASCII(const UChar *from, int32_t length, UChar *to, int32_t capacity, int32_t options, UParseError *error, UErrorCode *status);
int32_t unorm_normalize(const UChar *from, int32_t length, int32_t form, int32_t options, UChar *to, int32_t capacity, UErrorCode *status);
int32_t unorm_quickCheck(const UChar *text, int32_t length, int32_t form, UErrorCode *status);
UBreakIterator *ubrk_open(int32_t kind, const char *locale, const UChar *text, int32_t length, UErrorCode *status);
UBreakIterator *ubrk_openRules(const UChar *rules, int32_t rules_length, const UChar *text, int32_t length, UParseError *error, UErrorCode *status);
void ubrk_close(UBreakIterator *iterator);
void ubrk_setText(UBreakIterator *iterator, const UChar *text, int32_t length, UErrorCode *status);
int32_t ubrk_current(const UBreakIterator *iterator), ubrk_first(UBreakIterator *iterator), ubrk_last(UBreakIterator *iterator),
    ubrk_next(UBreakIterator *iterator), ubrk_previous(UBreakIterator *iterator);
int32_t ubrk_following(UBreakIterator *iterator, int32_t offset), ubrk_preceding(UBreakIterator *iterator, int32_t offset);
UBool ubrk_isBoundary(UBreakIterator *iterator, int32_t offset);
UCollator *ucol_open(const char *locale, UErrorCode *status);
void ucol_close(UCollator *order);
int32_t ucol_strcoll(const UCollator *order, const UChar *a, int32_t a_length, const UChar *b, int32_t b_length);
int32_t ucol_getAttribute(const UCollator *order, int32_t attribute, UErrorCode *status);
void ucol_setAttribute(UCollator *order, int32_t attribute, int32_t value, UErrorCode *status);
int32_t ucol_getStrength(const UCollator *order);
void ucol_setStrength(UCollator *order, int32_t strength);
const char *ucol_getLocaleByType(const UCollator *order, int32_t kind, UErrorCode *status);

static void *opaque_at(uint32_t handle) { return handle && handle_is_opaque(handle) ? handle_host(handle) : NULL; }
static uint32_t opaque(void *object) { return object ? handle_for_opaque(object) : 0; }
static uint32_t lasting(const char *text) { return text ? s32_static_string(text) : 0; }

BRIDGE(b_uidna_IDNToASCII)
{
    R32(c, (uint32_t)uidna_IDNToASCII(AP(c, 0), (int32_t)A(c, 1), AP(c, 2), (int32_t)A(c, 3), (int32_t)A(c, 4), AP(c, 5), AP(c, 6)));
}

BRIDGE(b_unorm_normalize)
{
    R32(c, (uint32_t)unorm_normalize(AP(c, 0), (int32_t)A(c, 1), (int32_t)A(c, 2), (int32_t)A(c, 3), AP(c, 4), (int32_t)A(c, 5), AP(c, 6)));
}
BRIDGE(b_unorm_quickCheck) { R32(c, (uint32_t)unorm_quickCheck(AP(c, 0), (int32_t)A(c, 1), (int32_t)A(c, 2), AP(c, 3))); }

BRIDGE(b_ubrk_open) { R32(c, opaque(ubrk_open((int32_t)A(c, 0), AP(c, 1), AP(c, 2), (int32_t)A(c, 3), AP(c, 4)))); }
BRIDGE(b_ubrk_openRules) { R32(c, opaque(ubrk_openRules(AP(c, 0), (int32_t)A(c, 1), AP(c, 2), (int32_t)A(c, 3), AP(c, 4), AP(c, 5)))); }
BRIDGE(b_ubrk_close)
{
    UBreakIterator *iterator = opaque_at(A(c, 0));
    if (!iterator) return;
    handle_drop(A(c, 0));
    ubrk_close(iterator);
}
BRIDGE(b_ubrk_setText) { ubrk_setText(opaque_at(A(c, 0)), AP(c, 1), (int32_t)A(c, 2), AP(c, 3)); }
BRIDGE(b_ubrk_current) { R32(c, (uint32_t)ubrk_current(opaque_at(A(c, 0)))); }
BRIDGE(b_ubrk_first) { R32(c, (uint32_t)ubrk_first(opaque_at(A(c, 0)))); }
BRIDGE(b_ubrk_last) { R32(c, (uint32_t)ubrk_last(opaque_at(A(c, 0)))); }
BRIDGE(b_ubrk_next) { R32(c, (uint32_t)ubrk_next(opaque_at(A(c, 0)))); }
BRIDGE(b_ubrk_previous) { R32(c, (uint32_t)ubrk_previous(opaque_at(A(c, 0)))); }
BRIDGE(b_ubrk_following) { R32(c, (uint32_t)ubrk_following(opaque_at(A(c, 0)), (int32_t)A(c, 1))); }
BRIDGE(b_ubrk_preceding) { R32(c, (uint32_t)ubrk_preceding(opaque_at(A(c, 0)), (int32_t)A(c, 1))); }
BRIDGE(b_ubrk_isBoundary) { R32(c, (uint8_t)ubrk_isBoundary(opaque_at(A(c, 0)), (int32_t)A(c, 1))); }

BRIDGE(b_ucol_open) { R32(c, opaque(ucol_open(AP(c, 0), AP(c, 1)))); }
BRIDGE(b_ucol_close)
{
    UCollator *order = opaque_at(A(c, 0));
    if (!order) return;
    handle_drop(A(c, 0));
    ucol_close(order);
}
BRIDGE(b_ucol_strcoll) { R32(c, (uint32_t)ucol_strcoll(opaque_at(A(c, 0)), AP(c, 1), (int32_t)A(c, 2), AP(c, 3), (int32_t)A(c, 4))); }
BRIDGE(b_ucol_getAttribute) { R32(c, (uint32_t)ucol_getAttribute(opaque_at(A(c, 0)), (int32_t)A(c, 1), AP(c, 2))); }
BRIDGE(b_ucol_setAttribute) { ucol_setAttribute(opaque_at(A(c, 0)), (int32_t)A(c, 1), (int32_t)A(c, 2), AP(c, 3)); }
BRIDGE(b_ucol_getStrength) { R32(c, (uint32_t)ucol_getStrength(opaque_at(A(c, 0)))); }
BRIDGE(b_ucol_setStrength) { ucol_setStrength(opaque_at(A(c, 0)), (int32_t)A(c, 1)); }
BRIDGE(b_ucol_getLocaleByType) { R32(c, lasting(ucol_getLocaleByType(opaque_at(A(c, 0)), (int32_t)A(c, 1), AP(c, 2)))); }

/* The converters. libicucore exports them and ICU documents them, but the SDK has no ucnv.h. */

typedef struct UConverter UConverter;
typedef void (*converter_action)(void);

UConverter *ucnv_open(const char *name, UErrorCode *status);
void ucnv_close(UConverter *converter);
void ucnv_reset(UConverter *converter);
const char *ucnv_getName(const UConverter *converter, UErrorCode *status);
const char *ucnv_getDefaultName(void);
int32_t ucnv_countAvailable(void);
const char *ucnv_getAvailableName(int32_t at);
uint16_t ucnv_countAliases(const char *name, UErrorCode *status);
const char *ucnv_getAlias(const char *name, uint16_t at, UErrorCode *status);
const char *ucnv_getStandardName(const char *name, const char *standard, UErrorCode *status);
int8_t ucnv_getMinCharSize(const UConverter *converter);
int8_t ucnv_getMaxCharSize(const UConverter *converter);
int32_t ucnv_fromUChars(UConverter *converter, char *to, int32_t capacity, const UChar *from, int32_t length, UErrorCode *status);
int32_t ucnv_toUChars(UConverter *converter, UChar *to, int32_t capacity, const char *from, int32_t length, UErrorCode *status);
void ucnv_fromUnicode(UConverter *converter, char **to, const char *to_end, const UChar **from, const UChar *from_end,
                      int32_t *offsets, UBool flush, UErrorCode *status);
void ucnv_toUnicode(UConverter *converter, UChar **to, const UChar *to_end, const char **from, const char *from_end,
                    int32_t *offsets, UBool flush, UErrorCode *status);
int32_t ucnv_convert(const char *to_name, const char *from_name, char *to, int32_t capacity, const char *from, int32_t length,
                     UErrorCode *status);
void ucnv_setFallback(UConverter *converter, UBool uses);
UBool ucnv_usesFallback(const UConverter *converter);
void ucnv_setSubstChars(UConverter *converter, const char *text, int8_t length, UErrorCode *status);
void ucnv_getSubstChars(const UConverter *converter, char *text, int8_t *length, UErrorCode *status);
void ucnv_setFromUCallBack(UConverter *converter, converter_action action, const void *context, converter_action *old,
                           const void **old_context, UErrorCode *status);
void ucnv_setToUCallBack(UConverter *converter, converter_action action, const void *context, converter_action *old,
                         const void **old_context, UErrorCode *status);
void UCNV_FROM_U_CALLBACK_STOP(void), UCNV_FROM_U_CALLBACK_SKIP(void), UCNV_FROM_U_CALLBACK_SUBSTITUTE(void),
    UCNV_FROM_U_CALLBACK_ESCAPE(void), UCNV_TO_U_CALLBACK_STOP(void), UCNV_TO_U_CALLBACK_SKIP(void),
    UCNV_TO_U_CALLBACK_SUBSTITUTE(void), UCNV_TO_U_CALLBACK_ESCAPE(void);

static UConverter *converter_at(uint32_t handle)
{
    return handle && handle_is_opaque(handle) ? handle_host(handle) : NULL;
}

/* the library's data belongs to the whole process, which goes on using it after the guest is done */
BRIDGE(b_u_init)
{
    int32_t *status = AP(c, 0);
    if (status && U_SUCCESS(*status)) *status = U_ZERO_ERROR;
}
BRIDGE(b_u_cleanup) { (void)c; }

BRIDGE(b_ucnv_open)
{
    UConverter *converter = ucnv_open(AP(c, 0), AP(c, 1));
    R32(c, converter ? handle_for_opaque(converter) : 0);
}

BRIDGE(b_ucnv_close)
{
    UConverter *converter = converter_at(A(c, 0));
    if (!converter) return;
    handle_drop(A(c, 0));
    ucnv_close(converter);
}

BRIDGE(b_ucnv_reset) { ucnv_reset(converter_at(A(c, 0))); }
BRIDGE(b_ucnv_getName)
{
    const char *name = ucnv_getName(converter_at(A(c, 0)), AP(c, 1));
    R32(c, name ? s32_static_string(name) : 0);
}
BRIDGE(b_ucnv_getDefaultName) { R32(c, s32_static_string(ucnv_getDefaultName())); }
BRIDGE(b_ucnv_countAvailable) { R32(c, (uint32_t)ucnv_countAvailable()); }
BRIDGE(b_ucnv_getAvailableName) { R32(c, lasting(ucnv_getAvailableName((int32_t)A(c, 0)))); }
BRIDGE(b_ucnv_countAliases) { R32(c, ucnv_countAliases(AP(c, 0), AP(c, 1))); }
BRIDGE(b_ucnv_getAlias) { R32(c, lasting(ucnv_getAlias(AP(c, 0), (uint16_t)A(c, 1), AP(c, 2)))); }
BRIDGE(b_ucnv_getStandardName) { R32(c, lasting(ucnv_getStandardName(AP(c, 0), AP(c, 1), AP(c, 2)))); }
BRIDGE(b_ucnv_getMinCharSize) { R32(c, (uint32_t)ucnv_getMinCharSize(converter_at(A(c, 0)))); }
BRIDGE(b_ucnv_getMaxCharSize) { R32(c, (uint32_t)ucnv_getMaxCharSize(converter_at(A(c, 0)))); }

BRIDGE(b_ucnv_fromUChars)
{
    R32(c, (uint32_t)ucnv_fromUChars(converter_at(A(c, 0)), AP(c, 1), (int32_t)A(c, 2), AP(c, 3), (int32_t)A(c, 4), AP(c, 5)));
}

BRIDGE(b_ucnv_toUChars)
{
    R32(c, (uint32_t)ucnv_toUChars(converter_at(A(c, 0)), AP(c, 1), (int32_t)A(c, 2), AP(c, 3), (int32_t)A(c, 4), AP(c, 5)));
}

BRIDGE(b_ucnv_convert)
{
    R32(c, (uint32_t)ucnv_convert(AP(c, 0), AP(c, 1), AP(c, 2), (int32_t)A(c, 3), AP(c, 4), (int32_t)A(c, 5), AP(c, 6)));
}

/* both pointers move on through the guest's 32-bit cells */
BRIDGE(b_ucnv_fromUnicode)
{
    uint32_t to_cell = A(c, 1), from_cell = A(c, 3);
    char *to = to_cell ? gp(gr32(to_cell)) : NULL;
    const UChar *from = from_cell ? gp(gr32(from_cell)) : NULL;
    ucnv_fromUnicode(converter_at(A(c, 0)), to_cell ? &to : NULL, AP(c, 2), from_cell ? &from : NULL, AP(c, 4), AP(c, 5),
                     (UBool)A(c, 6), AP(c, 7));
    if (to) gw32(to_cell, h2g(to));
    if (from) gw32(from_cell, h2g(from));
}

BRIDGE(b_ucnv_toUnicode)
{
    uint32_t to_cell = A(c, 1), from_cell = A(c, 3);
    UChar *to = to_cell ? gp(gr32(to_cell)) : NULL;
    const char *from = from_cell ? gp(gr32(from_cell)) : NULL;
    ucnv_toUnicode(converter_at(A(c, 0)), to_cell ? &to : NULL, AP(c, 2), from_cell ? &from : NULL, AP(c, 4), AP(c, 5),
                   (UBool)A(c, 6), AP(c, 7));
    if (to) gw32(to_cell, h2g(to));
    if (from) gw32(from_cell, h2g(from));
}

BRIDGE(b_ucnv_setFallback) { ucnv_setFallback(converter_at(A(c, 0)), (UBool)A(c, 1)); }
BRIDGE(b_ucnv_usesFallback) { R32(c, (uint8_t)ucnv_usesFallback(converter_at(A(c, 0)))); }
BRIDGE(b_ucnv_setSubstChars) { ucnv_setSubstChars(converter_at(A(c, 0)), AP(c, 1), (int8_t)A(c, 2), AP(c, 3)); }
BRIDGE(b_ucnv_getSubstChars) { ucnv_getSubstChars(converter_at(A(c, 0)), AP(c, 1), AP(c, 2), AP(c, 3)); }

/* What to do with a character that has no counterpart. Programs pass on the address of one of these; none calls them. */
#define ACTIONS(X) X(FROM_U, STOP) X(FROM_U, SKIP) X(FROM_U, SUBSTITUTE) X(FROM_U, ESCAPE) \
                   X(TO_U, STOP) X(TO_U, SKIP) X(TO_U, SUBSTITUTE) X(TO_U, ESCAPE)

#define ACTION(way, what) BRIDGE(b_UCNV_##way##_CALLBACK_##what) { (void)c; }
ACTIONS(ACTION)
#undef ACTION

static const struct {
    const char *name;
    converter_action host;
} actions[] = {
#define ACTION(way, what) {"_UCNV_" #way "_CALLBACK_" #what, UCNV_##way##_CALLBACK_##what},
    ACTIONS(ACTION)
#undef ACTION
};

typedef void (*set_action)(UConverter *, converter_action, const void *, converter_action *, const void **, UErrorCode *);

static void change_action(struct gcall *c, set_action set, converter_action usual)
{
    converter_action action = NULL, old = NULL;
    const void *context = AP(c, 2), *old_context = NULL;
    for (size_t k = 0; k < sizeof(actions) / sizeof(actions[0]); ++k)
        if (bridge_lookup(actions[k].name) == A(c, 1)) action = actions[k].host;
    if (!action) {
        s32_warn("a text converter was given the program's own error callback; unknown characters are substituted instead");
        action = usual;
        context = NULL;
    }
    UErrorCode *status = AP(c, 5);
    set(converter_at(A(c, 0)), action, context, &old, &old_context, status);
    if (!status || U_FAILURE(*status)) return;
    if (A(c, 3)) {
        uint32_t was = 0;
        for (size_t k = 0; k < sizeof(actions) / sizeof(actions[0]); ++k)
            if (actions[k].host == old) was = bridge_lookup(actions[k].name);
        gw32(A(c, 3), was);
    }
    if (A(c, 4)) gw32(A(c, 4), old_context ? h2g(old_context) : 0);
}

BRIDGE(b_ucnv_setFromUCallBack) { change_action(c, ucnv_setFromUCallBack, UCNV_FROM_U_CALLBACK_SUBSTITUTE); }
BRIDGE(b_ucnv_setToUCallBack) { change_action(c, ucnv_setToUCallBack, UCNV_TO_U_CALLBACK_SUBSTITUTE); }

static const struct bridge_def defs[] = {
#define D(name) BFN("_" #name, b_##name)
    D(uregex_open), D(uregex_clone), D(uregex_close), D(uregex_setText), D(uregex_reset), D(uregex_find), D(uregex_findNext),
    D(uregex_groupCount), D(uregex_start), D(uregex_end), D(uregex_appendReplacement), D(uregex_appendTail),
    D(u_errorName), D(u_strlen), D(u_init), D(u_cleanup), D(u_tolower), D(u_toupper),
    D(u_foldCase), D(u_totitle), D(u_charMirror), D(u_charDirection), D(u_charType), D(u_getCombiningClass), D(u_getIntPropertyValue),
    D(u_isprint), D(u_ispunct), D(u_memcasecmp), D(u_memcmp), D(u_strFromUTF8), D(u_strToUTF8),
    D(u_strFoldCase), D(u_strToLower), D(u_strToUpper), D(uidna_IDNToASCII),
    D(unorm_normalize), D(unorm_quickCheck), D(ubrk_open), D(ubrk_openRules), D(ubrk_close), D(ubrk_setText), D(ubrk_current),
    D(ubrk_first), D(ubrk_last), D(ubrk_next), D(ubrk_previous), D(ubrk_following), D(ubrk_preceding), D(ubrk_isBoundary),
    D(ucol_open), D(ucol_close), D(ucol_strcoll), D(ucol_getAttribute), D(ucol_setAttribute), D(ucol_getStrength),
    D(ucol_setStrength), D(ucol_getLocaleByType), D(ucnv_countAvailable), D(ucnv_getAvailableName), D(ucnv_countAliases),
    D(ucnv_getAlias), D(ucnv_getStandardName),
    D(ucnv_open), D(ucnv_close), D(ucnv_reset), D(ucnv_getName), D(ucnv_getDefaultName), D(ucnv_getMinCharSize),
    D(ucnv_getMaxCharSize), D(ucnv_fromUChars), D(ucnv_toUChars), D(ucnv_convert), D(ucnv_fromUnicode), D(ucnv_toUnicode),
    D(ucnv_setFallback), D(ucnv_usesFallback), D(ucnv_setSubstChars), D(ucnv_getSubstChars), D(ucnv_setFromUCallBack),
    D(ucnv_setToUCallBack),
#define ACTION(way, what) D(UCNV_##way##_CALLBACK_##what),
    ACTIONS(ACTION)
#undef ACTION
};

void bridge_icu_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
