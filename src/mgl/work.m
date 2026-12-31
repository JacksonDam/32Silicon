#import "mgl.h"
#import <QuartzCore/QuartzCore.h>

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* What shaders cost and which ones are refused, for the log: a program that waits for one of them shows nothing else. */

enum { MOST = 64, SHOWN = 20 };

static struct work {
    char name[128];
    double since;
} works[MOST];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned done[MGL_WORK_KINDS], refused;
static double slowest, slow = -1;
static char slowest_name[128];

int mgl_work_begin(const char *format, ...)
{
    int found = -1;
    va_list ap;
    va_start(ap, format);
    pthread_mutex_lock(&lock);
    for (int k = 0; k < MOST && found < 0; ++k) {
        if (works[k].since) continue;
        found = k;
        works[k].since = CACurrentMediaTime();
        vsnprintf(works[k].name, sizeof(works[k].name), format, ap);
    }
    pthread_mutex_unlock(&lock);
    va_end(ap);
    return found;
}

void mgl_work_end(int k, int kind)
{
    char name[128] = "";
    double took = 0;
    pthread_mutex_lock(&lock);
    if (kind >= 0) ++done[kind];
    if (slow < 0) {
        const char *text = getenv("S32_SLOW_SHADERS");
        slow = text ? MAX(atof(text), 0) : 5;
    }
    if (k >= 0) {
        took = CACurrentMediaTime() - works[k].since;
        works[k].since = 0;
        if (took > slowest) slowest = took, strcpy(slowest_name, works[k].name);
        if (took >= slow) strcpy(name, works[k].name);
    }
    pthread_mutex_unlock(&lock);
    if (name[0]) mgl_log("%s took %.1f s", name, took);
}

/* the first complaint of a compiler, with the line it is about */
static void complaint(const char *log, const char *text, char *out, size_t size)
{
    const char *why = log ? log : "", *at = strstr(why, "ERROR: 0:"), *error = NULL;
    int number = 0;
    if (at) {
        number = atoi(at + 9);
        error = strstr(at + 9, ": ");
        why = error ? error + 2 : at;
    } else if ((at = strstr(why, "program_source:"))) {
        number = atoi(at + 15);
        error = strstr(at, "error: ");
        why = error ? error + 7 : at;
    } else {
        while (!strncmp(why, "ERROR: ", 7)) why += 7;
    }
    size_t n = strcspn(why, "\n");
    size_t last = n;
    while (last && why[last - 1] == ' ') --last;
    if (last && why[last - 1] == ':' && why[n]) n += 1 + strcspn(why + n + 1, "\n");
    while (n && strchr(" \n", why[n - 1])) --n;
    n = MIN(n, 200);
    snprintf(out, size, "%.*s", (int)n, why);
    char *next = strchr(out, '\n');
    if (next) {
        size_t blank = strspn(next, " \n");
        *next = ' ';
        memmove(next + 1, next + blank, strlen(next + blank) + 1);
    }
    size_t used = strlen(out);
    if (number <= 0 || !text) return;
    for (int k = number; --k && (text = strchr(text, '\n'));) ++text;
    if (!text) return;
    text += strspn(text, " \t");
    size_t length = strcspn(text, "\r\n"), from = 0;
    const char *quote = strchr(out, '\''), *end = quote ? strchr(quote + 1, '\'') : NULL;
    if (length > 160 && end && end - quote > 1) {
        char word[64];
        snprintf(word, sizeof(word), "%.*s", (int)(end - quote - 1), quote + 1);
        const char *found = strstr(text, word);
        if (found && found < text + length && found - text > 80) from = MIN((size_t)(found - text) - 80, length - 160);
    }
    if (length)
        snprintf(out + used, size - used, "; line %d is: %s%.*s%s", number, from ? "... " : "", (int)MIN(length - from, 160), text + from,
                 length - from > 160 ? " ..." : "");
}

void mgl_refused(const char *log, const char *text, const char *format, ...)
{
    pthread_mutex_lock(&lock);
    unsigned count = ++refused;
    pthread_mutex_unlock(&lock);
    if (count > SHOWN) {
        if (!(count & (count - 1))) mgl_log("%u shaders and programs refused so far", count);
        return;
    }
    char name[128], why[448];
    va_list ap;
    va_start(ap, format);
    vsnprintf(name, sizeof(name), format, ap);
    va_end(ap);
    complaint(log, text, why, sizeof(why));
    mgl_log("%s: %s", name, why);
}

void mgl_work_describe(char *out, size_t size)
{
    double now = CACurrentMediaTime(), longest = 0;
    const char *name = NULL;
    int running = 0;
    if (pthread_mutex_trylock(&lock) != 0) {
        out[0] = 0;
        return;
    }
    for (int k = 0; k < MOST; ++k) {
        if (!works[k].since) continue;
        ++running;
        if (now - works[k].since >= longest) longest = now - works[k].since, name = works[k].name;
    }
    int n = snprintf(out, size, "%u shaders and %u programs so far, %u refused (%u links, %u runs of Metal's compiler, %u pipelines)",
                     done[MGL_WORK_SHADER], done[MGL_WORK_PROGRAM], refused, done[MGL_WORK_PROGRAM] + done[MGL_WORK_RELINK], done[MGL_WORK_METAL],
                     done[MGL_WORK_PIPELINE]);
    if (slowest >= 0.5 && n < (int)size) n += snprintf(out + n, size - (size_t)n, ", the slowest step %.1f s (%s)", slowest, slowest_name);
    if (name && n < (int)size) snprintf(out + n, size - (size_t)n, "; %d at work, the oldest for %.1f s (%s)", running, longest, name);
    pthread_mutex_unlock(&lock);
}
