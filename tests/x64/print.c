#include <errno.h>
#include <float.h>
#include <locale.h>
#include <math.h>
#include <stddef.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

__attribute__((format(printf, 1, 2))) static void say(const char *format, ...)
{
    va_list list, again;
    char text[400];
    va_start(list, format);
    va_copy(again, list);
    int n = vsnprintf(text, sizeof(text), format, list);
    va_end(list);
    printf("%d [%s]\n", n, text);
    vprintf(format, again);
    va_end(again);
    putchar('\n');
}

static void mixed(int count, ...)
{
    va_list list;
    va_start(list, count);
    vprintf("%d %f %d %f %d %f %d %f %d %f %d %f %d %f %d %f %d %f %d %f %s\n", list);
    va_end(list);
}

int main(int argc, char **argv)
{
    printf("%d %s\n", argc, strrchr(argv[0], '/') + 1);
    printf("%d %i %u %x %X %o %c %%\n", -5, 7, 4000000000u, 255, 255, 8, 'x');
    printf("%hhd %hd %ld %lld %zu %jd %td %qd\n", (char)-3, (short)-300, -5000000000L, -5000000000LL, (size_t)77, (intmax_t)-9, (ptrdiff_t)12, 99LL);
    printf("%f %e %g %a %.3f %10.2f|%-10.2f|%+.1f\n", 1.5, 12345.678, 0.0001, 1.0, M_PI, M_E, M_E, 2.0);
    printf("%1$s %3$d %2$f %1$s\n", "a", 2.5, 3);
    printf("%*d|%-*d|%.*s|%.*f\n", 6, 42, 6, 42, 3, "abcdef", 2, 1.23456);
    printf("%2$*1$d|\n", 8, 5);
    printf("%d %d %d %d %d %d %d %d %d %d\n", 1, 2, 3, 4, 5, 6, 7, 8, 9, 10);
    printf("%g %g %g %g %g %g %g %g %g %g\n", 1., 2., 3., 4., 5., 6., 7., 8., 9., 10.);
    printf("%s %p %s\n", "null:", NULL, (char *)NULL);
    printf("%ls %lc\n", L"wide", L'w');
    say("%d %s %.2f %d %d %d %d %g %g %g %g %g %g %g %g %g %c", 1, "two", 3.0, 4, 5, 6, 7, .1, .2, .3, .4, .5, .6, .7, .8, .9, 'z');
    mixed(0, 1, 1., 2, 2., 3, 3., 4, 4., 5, 5., 6, 6., 7, 7., 8, 8., 9, 9., 10, 10., "end");
    char *made;
    asprintf(&made, "%s-%d", "made", 5);
    puts(made);
    free(made);
    char text[100];
    snprintf(text, 6, "%s", "cut short");
    puts(text);
    sprintf(text, "%5s|%-5s|%05d", "a", "b", 42);
    puts(text);
    int a = 0, b = 0, n = 0;
    float f = 0;
    double d = 0;
    char word[20] = "", set[20] = "";
    short h = 0;
    long l = 0;
    printf("%d ", sscanf("12 0x1f 3.5 -4.25 hello abc123 7 -8000000000", "%d %x %f %lf %5s %[a-c]%n", &a, &b, &f, &d, word, set, &n));
    printf("%d %d %g %g %s %s %d\n", a, b, f, d, word, set, n);
    printf("%d ", sscanf("5 9 -8000000000", "%*d %hd %ld", &h, &l));
    printf("%d %ld\n", h, l);
    wchar_t wide[50];
    swprintf(wide, 50, L"%d %s %ls %f", 5, "narrow", L"wide", 2.5);
    printf("%ls\n", wide);
    fprintf(stdout, "%s %d\n", "to a file", 9);
    dprintf(1, "");
    fflush(stdout);
    printf("%ld %lu %lld %d\n", strtol("-123abc", NULL, 10), strtoul("ff", NULL, 16), strtoll("-9000000000", NULL, 10), atoi("77"));
    printf("%g %g %g\n", strtod("1e10", NULL), atof("2.5"), (double)strtof("0.1", NULL));
    struct tm when = {.tm_year = 100, .tm_mon = 1, .tm_mday = 29, .tm_hour = 12};
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S %A %j", &when);
    timegm(&when);
    printf("%s %d\n", text, when.tm_wday);
    errno = ENOENT;
    printf("%s %d\n", strerror(errno), errno);
    printf("%d %d\n", isnan(NAN) != 0, isinf(INFINITY) != 0);
    printf("%f %f %f\n", INFINITY, -INFINITY, NAN);
    return 7;
}
