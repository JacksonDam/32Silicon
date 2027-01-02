// The string and character functions that are called straight from translated code, against the same functions through
// pointers: results, what they wrote, and the characters of three locales.
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <wchar.h>

#define TWO(result, name, ...) \
    extern result d_##name(__VA_ARGS__) __asm__("_" #name); \
    static result (*volatile p_##name)(__VA_ARGS__) = d_##name
TWO(void, bzero, void *, uint32_t);
TWO(void, bcopy, const void *, void *, uint32_t);
TWO(uint32_t, strnlen, const char *, uint32_t);
TWO(char *, strcpy, char *, const char *);
TWO(char *, stpcpy, char *, const char *);
TWO(char *, strncpy, char *, const char *, uint32_t);
TWO(uint32_t, strlcpy, char *, const char *, uint32_t);
TWO(uint32_t, strlcat, char *, const char *, uint32_t);
TWO(char *, strcat, char *, const char *);
TWO(char *, strncat, char *, const char *, uint32_t);
TWO(int, strncmp, const char *, const char *, uint32_t);
TWO(int, strcasecmp, const char *, const char *);
TWO(int, strncasecmp, const char *, const char *, uint32_t);
TWO(char *, strchr, const char *, int);
TWO(char *, strrchr, const char *, int);
TWO(char *, strstr, const char *, const char *);
TWO(int, wcscmp, const wchar_t *, const wchar_t *);
TWO(int, wcsncmp, const wchar_t *, const wchar_t *, uint32_t);
TWO(wchar_t *, wcschr, const wchar_t *, wchar_t);
TWO(int, __maskrune, int, unsigned long);
#define KINDS(X) X(isalnum) X(isalpha) X(isblank) X(iscntrl) X(isdigit) X(isgraph) X(islower) X(isprint) X(ispunct) \
    X(isspace) X(isupper) X(isxdigit) X(isascii) X(toascii) X(digittoint)
#define X(name) TWO(int, name, int);
KINDS(X)
#undef X

static unsigned seed = 7;
static unsigned any(unsigned n) { return (seed = seed * 1103515245u + 12345u) >> 8 & 0xffffff ? (seed >> 8) % n : 0; }

static int characters(void)
{
    int bad = 0;
    for (int c = -130; c < 1000; ++c) {
#define X(name) bad += d_##name(c) != p_##name(c);
        KINDS(X)
#undef X
        bad += d___maskrune(c, 0xffffffff) != p___maskrune(c, 0xffffffff);
        bad += d___maskrune(c, 0x100) != p___maskrune(c, 0x100);
    }
    return bad;
}

static char a[400], b[400], one[400], two[400];

static void start(void)
{
    for (unsigned k = 0; k < sizeof(a); ++k) one[k] = two[k] = (char)(1 + any(255));
    one[any(60)] = 0;
    memcpy(two, one, sizeof(one));
}

#define SAME(x, y) (bad += (x) != (y) || memcmp(one, two, sizeof(one)))
#define PLACE(x, base) ((x) ? (int)((x) - (base)) : -1)

static int strings(void)
{
    int bad = 0;
    for (int round = 0; round < 6000; ++round) {
        unsigned n = any(80), off = any(9), to = any(9), size = any(100);
        for (unsigned k = 0; k < 120; ++k) a[k] = b[k] = (char)("aAbBzZ\xe9\xc9 ."[any(10)]);
        if (round % 3) b[any(n + 1)] ^= 0x20;
        if (round % 5 == 0) b[any(n + 1)] = (char)(1 + any(255));
        a[off + n] = b[n] = 0;
        const char *s = a + off;
        start(); SAME(d_strcpy(one + to, s) - one, p_strcpy(two + to, s) - two);
        start(); SAME(d_stpcpy(one + to, s) - one, p_stpcpy(two + to, s) - two);
        start(); SAME(d_strncpy(one + to, s, size) - one, p_strncpy(two + to, s, size) - two);
        start(); SAME(d_strlcpy(one + to, s, size), p_strlcpy(two + to, s, size));
        start(); SAME(d_strlcat(one, s, size), p_strlcat(two, s, size));
        start(); SAME(d_strcat(one, s) - one, p_strcat(two, s) - two);
        start(); SAME(d_strncat(one, s, size) - one, p_strncat(two, s, size) - two);
        start(); d_bzero(one + to, size); p_bzero(two + to, size); SAME(0, 0);
        start(); d_bcopy(one + to, one + off, size); p_bcopy(two + to, two + off, size); SAME(0, 0);
        bad += d_strnlen(s, size) != p_strnlen(s, size);
        bad += d_strncmp(s, b, size) != p_strncmp(s, b, size);
        bad += d_strcasecmp(s, b) != p_strcasecmp(s, b);
        bad += d_strncasecmp(s, b, size) != p_strncasecmp(s, b, size);
        int c = any(4) ? s[any(n + 1)] : (int)any(1000) - 300;
        bad += d_strchr(s, c) != p_strchr(s, c);
        bad += d_strrchr(s, c) != p_strrchr(s, c);
        char few[4] = {b[0], b[1], 0, 0};
        bad += d_strstr(s, few) != p_strstr(s, few);
    }
    return bad;
}

/* strstr against a plain search: every length of text and of wanted text, with the text's end in every place */
static int searches(void)
{
    static char text[128];
    int bad = 0;
    for (int round = 0; round < 6000; ++round) {
        unsigned from = any(16), n = any(100), length = any(24);
        char *s = text + from, wanted[32], *found = NULL;
        for (unsigned k = 0; k < n; ++k) s[k] = (char)('a' + any(2));
        s[n] = 0;
        for (unsigned k = 0; k < length; ++k) wanted[k] = (char)('a' + any(2));
        if (length < n && any(2)) memcpy(wanted, s + any(n - length + 1), length);
        wanted[length] = 0;
        for (unsigned k = 0; k + length <= n && !found; ++k) {
            unsigned same = 0;
            while (same < length && s[k + same] == wanted[same]) ++same;
            if (same == length) found = s + k;
        }
        bad += d_strstr(s, wanted) != found;
        bad += p_strstr(s, wanted) != found;
    }
    return bad;
}

/* the last text before a page that can't be read: with its end there, or found before a missing end */
static int at_the_edge(void)
{
    enum { PAGE = 16384 };
    char *pages = mmap(NULL, 3 * PAGE, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    char *edge = (char *)(((uintptr_t)pages + 2 * PAGE - 1) & ~(uintptr_t)(PAGE - 1));
    int bad = mprotect(edge, PAGE, PROT_NONE) != 0;
    for (unsigned n = 8; n < 300; ++n) {
        char *s = edge - n;
        memset(s, 0xe9, n);
        memcpy(s + n - 7, "w\xff" "nted", 6);
        bad += d_strstr(s, "w\xff" "nted") != s + n - 7;
        edge[-1] = 0;
        bad += d_strstr(s, "nted") != s + n - 5;
        bad += d_strstr(s, "nted\xe9") != NULL;
    }
    munmap(pages, 3 * PAGE);
    return bad;
}

static int wide(void)
{
    static wchar_t x[80], y[80];
    int bad = 0;
    for (int round = 0; round < 2000; ++round) {
        unsigned n = any(60), size = any(70);
        for (unsigned k = 0; k < 70; ++k) x[k] = y[k] = (wchar_t)(1 + any(5) * 0x7001);
        if (round & 1) y[any(n + 1)] = (wchar_t)(any(2) ? -5 : 3);
        x[n] = y[n] = 0;
        bad += d_wcscmp(x, y) != p_wcscmp(x, y);
        bad += d_wcsncmp(x, y, size) != p_wcsncmp(x, y, size);
        bad += d_wcschr(x, x[size % (n + 1)]) != p_wcschr(x, x[size % (n + 1)]);
        bad += d_wcschr(x, 9) != p_wcschr(x, 9);
    }
    return bad;
}

int main(void)
{
    static const char *const locales[] = {"C", "en_US.ISO8859-1", "en_US.UTF-8"};
    for (int k = 0; k < 3; ++k) {
        const char *set = setlocale(LC_ALL, locales[k]);
        printf("%s: set %d", locales[k], set != NULL);
        printf(", characters %d, strings %d, wide %d", characters(), strings() + searches() + at_the_edge(), wide());
        printf(", 0xe9 is a letter %d, compares equal to 0xc9 %d\n", d_isalpha(0xe9) != 0, !d_strcasecmp("\xe9", "\xc9"));
    }
    printf("%s %s %s %d\n", d_strchr("one,two", ','), d_strrchr("a/b/c", '/'), d_strstr("find the word", "the"),
           d_strncmp("abcdef", "abcxyz", 3));
    return 0;
}
