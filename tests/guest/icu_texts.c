// Letters, normal forms, boundaries and order from libicucore, as a WebKit in a program uses them. Expected output is the program built natively for arm64.
#include <stdio.h>
#include <string.h>
#include <unicode/uchar.h>
#include <unicode/ustring.h>

typedef struct UBreakIterator UBreakIterator;
typedef struct UCollator UCollator;
int32_t unorm_normalize(const UChar *, int32_t, int32_t, int32_t, UChar *, int32_t, UErrorCode *);
int32_t unorm_quickCheck(const UChar *, int32_t, int32_t, UErrorCode *);
int32_t uidna_IDNToASCII(const UChar *, int32_t, UChar *, int32_t, int32_t, void *, UErrorCode *);
UBreakIterator *ubrk_open(int32_t, const char *, const UChar *, int32_t, UErrorCode *);
void ubrk_close(UBreakIterator *);
void ubrk_setText(UBreakIterator *, const UChar *, int32_t, UErrorCode *);
int32_t ubrk_current(const UBreakIterator *), ubrk_first(UBreakIterator *), ubrk_last(UBreakIterator *), ubrk_next(UBreakIterator *);
int32_t ubrk_previous(UBreakIterator *), ubrk_following(UBreakIterator *, int32_t), ubrk_preceding(UBreakIterator *, int32_t);
UBool ubrk_isBoundary(UBreakIterator *, int32_t);
UCollator *ucol_open(const char *, UErrorCode *);
void ucol_close(UCollator *);
int32_t ucol_strcoll(const UCollator *, const UChar *, int32_t, const UChar *, int32_t);
int32_t ucol_getAttribute(const UCollator *, int32_t, UErrorCode *), ucol_getStrength(const UCollator *);
void ucol_setAttribute(UCollator *, int32_t, int32_t, UErrorCode *), ucol_setStrength(UCollator *, int32_t);
int32_t ucnv_countAvailable(void);
const char *ucnv_getAvailableName(int32_t), *ucnv_getAlias(const char *, uint16_t, UErrorCode *);
const char *ucnv_getStandardName(const char *, const char *, UErrorCode *);
uint16_t ucnv_countAliases(const char *, UErrorCode *);

static UChar wide[64];

static int32_t from(const char *text)
{
    int32_t n = 0;
    UErrorCode status = U_ZERO_ERROR;
    u_strFromUTF8(wide, 64, &n, text, -1, &status);
    return n;
}

static void show(const char *what, const UChar *text, int32_t n, UErrorCode status)
{
    printf("%s: %d, status %d:", what, (int)n, (int)status);
    for (int32_t k = 0; k < n && k < 40; ++k) printf(" %x", text[k]);
    printf("\n");
}

int main(void)
{
    static const UChar32 letters[] = {'A', 0xdf, 0x1c4, 0x5d0, 0x28, 0x301, 0x10400, 0x7f, 0x2014};
    for (size_t k = 0; k < sizeof(letters) / sizeof(letters[0]); ++k) {
        UChar32 c = letters[k];
        printf("%x: fold %x title %x mirror %x way %d type %d class %d line %d print %d punct %d\n", (unsigned)c, (unsigned)u_foldCase(c, U_FOLD_CASE_DEFAULT),
               (unsigned)u_totitle(c), (unsigned)u_charMirror(c), (int)u_charDirection(c), (int)u_charType(c), (int)u_getCombiningClass(c),
               (int)u_getIntPropertyValue(c, UCHAR_LINE_BREAK), u_isprint(c) != 0, u_ispunct(c) != 0);
    }
    UErrorCode status = U_ZERO_ERROR;
    UChar out[64], a[16], b[16];
    int32_t n = from("Stra\xc3\x9f" "e \xc3\x89t\xc3\xa9");
    show("fold", out, u_strFoldCase(out, 64, wide, n, U_FOLD_CASE_DEFAULT, &status), status);
    show("lower", out, u_strToLower(out, 64, wide, n, "", &status), status);
    show("upper", out, u_strToUpper(out, 64, wide, n, "de", &status), status);
    show("short", out, u_strToUpper(out, 4, wide, n, "de", &status), status);
    status = U_ZERO_ERROR;
    printf("composed already: %d\n", (int)unorm_quickCheck(wide, n, 4, &status));
    int32_t apart = unorm_normalize(wide, n, 2, 0, out, 64, &status);
    show("apart", out, apart, status);
    printf("composed now: %d\n", (int)unorm_quickCheck(out, apart, 4, &status));
    UChar again[64];
    show("composed", again, unorm_normalize(out, apart, 4, 0, again, 64, &status), status);
    int32_t na = from("Gr\xc3\x96SSE");
    memcpy(a, wide, sizeof(a));
    from("gr\xc3\xb6sse");
    memcpy(b, wide, sizeof(b));
    printf("the same but for case: %d, with case %d\n", (int)u_memcasecmp(a, b, na, U_FOLD_CASE_DEFAULT), u_memcmp(a, b, na) < 0);
    n = from("b\xc3\xbc" "cher.example");
    show("host", out, uidna_IDNToASCII(wide, n, out, 64, 0, NULL, &status), status);

    n = from("One two, three.");
    UBreakIterator *words = ubrk_open(1, "en_US", wide, n, &status);
    printf("words:");
    for (int32_t at = ubrk_first(words); at != -1; at = ubrk_next(words)) printf(" %d", (int)at);
    printf("; last %d, before it %d, now %d, after 4 %d, before 4 %d, at 3 %d, at 5 %d\n", (int)ubrk_last(words), (int)ubrk_previous(words),
           (int)ubrk_current(words), (int)ubrk_following(words, 4), (int)ubrk_preceding(words, 4), ubrk_isBoundary(words, 3) != 0,
           ubrk_isBoundary(words, 5) != 0);
    n = from("ab cd");
    ubrk_setText(words, wide, n, &status);
    printf("another text: %d %d, status %d\n", (int)ubrk_first(words), (int)ubrk_next(words), (int)status);
    ubrk_close(words);

    UCollator *order = ucol_open("en_US", &status);
    a[0] = 'a';
    b[0] = 'B';
    printf("a and B: %d, strength %d\n", (int)ucol_strcoll(order, a, 1, b, 1), (int)ucol_getStrength(order));
    b[0] = 'A';
    printf("a and A: %d", (int)ucol_strcoll(order, a, 1, b, 1));
    ucol_setStrength(order, 0);
    printf(", by letter alone %d\n", (int)ucol_strcoll(order, a, 1, b, 1));
    ucol_setAttribute(order, 7, 17, &status);
    printf("numbers by value: %d, status %d\n", (int)ucol_getAttribute(order, 7, &status), (int)status);
    ucol_close(order);

    printf("converters: %d, first %d\n", ucnv_countAvailable() > 50, ucnv_getAvailableName(0) != NULL);
    printf("latin1: %s, %s, more names %d\n", ucnv_getAlias("latin1", 0, &status), ucnv_getStandardName("latin1", "MIME", &status),
           ucnv_countAliases("latin1", &status) > 3);
    return 0;
}
