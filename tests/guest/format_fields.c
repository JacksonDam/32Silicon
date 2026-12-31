/* every mix of printf flags, width and precision, against the text the C library gives */
#include <limits.h>
#include <stdio.h>
#include <string.h>

static unsigned hash = 2166136261u, lines;

static void add(const char *format, const char *text, int length)
{
    for (const char *p = text; *p; ++p) hash = (hash ^ (unsigned char)*p) * 16777619u;
    hash = (hash ^ (unsigned)length) * 16777619u;
    if (lines++ % 997 == 0) printf("%s|%s|%d\n", format, text, length);
}

int main(void)
{
    static const char *const flags[] = {"", "-", "+", " ", "#", "0", "-+", "+ ", " +", "-0", "0-", "+0", "0 ", "#0", "#-", "-#0", "+#0 ", "0+-", "00", "- 0#"};
    static const char *const widths[] = {"", "1", "2", "5", "12", "30", "70"};
    static const char *const precisions[] = {"", ".", ".0", ".1", ".3", ".11", ".25", ".90"};
    static const char *const lengths[] = {"", "h", "hh", "l", "ll", "q"};
    static const long long numbers[] = {0, 1, -1, 7, 8, 9, 10, 255, 256, -128, 32767, 65535, 99999, 1234567890, INT_MAX, INT_MIN, LLONG_MAX, LLONG_MIN, 0x123456789abcdefLL};
    static const char *const texts[] = {"", "a", "hello", "a longer line of text that does not fit", NULL};
    char format[64], text[256];
    for (unsigned f = 0; f < sizeof(flags) / sizeof(flags[0]); ++f)
        for (unsigned w = 0; w < sizeof(widths) / sizeof(widths[0]); ++w)
            for (unsigned p = 0; p < sizeof(precisions) / sizeof(precisions[0]); ++p) {
                for (const char *c = "diouxX"; *c; ++c)
                    for (unsigned l = 0; l < sizeof(lengths) / sizeof(lengths[0]); ++l) {
                        snprintf(format, sizeof(format), "%%%s%s%s%s%c", flags[f], widths[w], precisions[p], lengths[l], *c);
                        for (unsigned n = 0; n < sizeof(numbers) / sizeof(numbers[0]); ++n)
                            add(format, text, l >= 4 ? snprintf(text, sizeof(text), format, numbers[n])
                                     : l == 3 ? snprintf(text, sizeof(text), format, (long)(numbers[n] & INT_MAX))
                                              : snprintf(text, sizeof(text), format, (int)numbers[n]));
                    }
                snprintf(format, sizeof(format), "%%%s%s%ss", flags[f], widths[w], precisions[p]);
                for (unsigned n = 0; n < sizeof(texts) / sizeof(texts[0]); ++n) add(format, text, snprintf(text, sizeof(text), format, texts[n]));
                snprintf(format, sizeof(format), "%%%s%s%sc", flags[f], widths[w], precisions[p]);
                add(format, text, snprintf(text, sizeof(text), format, 'q'));
                snprintf(format, sizeof(format), "<%%%s%s%sf>", flags[f], widths[w], precisions[p]);
                add(format, text, snprintf(text, sizeof(text), format, -1234.5678));
            }
    printf("%*d|%-*d|%.*d|%*.*x|\n", 6, 42, 6, 42, 4, 42, -9, 3, 0xab);
    printf("%s %d%% %c%c %5s|%-5s|%.2s|\n", "text", 50, 'o', 'k', "ab", "cd", "xyz");
    const char *volatile none = NULL;
    puts(none);
    char small[4];
    int length = snprintf(small, sizeof(small), "k%u", 98765u);
    printf("%d %s\n", length, small);
    printf("%u lines, %08x\n", lines, hash);
    return 0;
}
