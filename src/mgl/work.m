#import "mgl.h"
#import <QuartzCore/QuartzCore.h>

#include <pthread.h>
#include <stdatomic.h>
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

/* What a program draws with and which errors it gets, for the log of a wrong picture. */
enum { USES = 40 };
static struct use {
    const char *where;
    unsigned a, b;
    int kind;
    _Atomic unsigned count;
} uses[USES];
static _Atomic int nuses;
static _Atomic unsigned left_out;

void mgl_left_out(void) { atomic_fetch_add_explicit(&left_out, 1, memory_order_relaxed); }

void mgl_use(int kind, const char *where, unsigned a, unsigned b)
{
    int n = atomic_load_explicit(&nuses, memory_order_acquire), k = 0;
    while (k < n && !(uses[k].a == a && uses[k].b == b && uses[k].kind == kind && uses[k].where == where)) ++k;
    if (k == n) {
        if (n == USES) return;
        pthread_mutex_lock(&lock);
        if ((k = atomic_load(&nuses)) < USES) {
            uses[k].where = where, uses[k].a = a, uses[k].b = b, uses[k].kind = kind;
            atomic_store_explicit(&nuses, k + 1, memory_order_release);
        }
        pthread_mutex_unlock(&lock);
        if (k == USES) return;
    }
    atomic_fetch_add_explicit(&uses[k].count, 1, memory_order_relaxed);
}

static const char *target_name(unsigned target)
{
    switch (target) {
    case GL_TEXTURE_1D: return "1D";
    case GL_TEXTURE_2D: return "2D";
    case GL_TEXTURE_3D: return "3D";
    case GL_TEXTURE_CUBE_MAP: return "cube";
    case GL_TEXTURE_RECTANGLE: return "rectangle";
    }
    return "array";
}

static int describe_uses(char *out, size_t size)
{
    static const char *const titles[] = {"textures", "copied from the picture", "drawn into", "sampled while drawn into", "OpenGL errors"};
    size_t used = 0;
    int count = atomic_load_explicit(&nuses, memory_order_acquire);
    for (int kind = 0; kind <= MGL_USE_ERROR; ++kind) {
        int found = 0;
        for (int k = 0; k < count && used + 100 < size; ++k) {
            const struct use *u = &uses[k];
            if (u->kind != kind) continue;
            used += (size_t)snprintf(out + used, size - used, "%s", found++ ? ", " : used ? "; " : "");
            if (found == 1) used += (size_t)snprintf(out + used, size - used, "%s: ", titles[kind]);
            if (u->where) used += (size_t)snprintf(out + used, size - used, "0x%04x in %.40s", u->a, strncmp(u->where, "mgl_", 4) ? u->where : u->where + 4);
            else used += (size_t)snprintf(out + used, size - used, "%s 0x%04x", u->a ? target_name(u->a) : "buffer", u->b);
            used += (size_t)snprintf(out + used, size - used, " x%u", atomic_load_explicit(&u->count, memory_order_relaxed));
        }
    }
    return (int)used;
}

unsigned mgl_depth_uses[MGL_DEPTHS + 1][MGL_SHAPES + 1];
int mgl_turns_triangles;

/* Passes that should meet at equal depths and don't leave squares and runs of a surface out. Who wrote the depths and who compared
   with them tells which two differ. */
static int describe_depths(char *out, size_t size)
{
    static const char *const funcs[] = {"never", "less", "equal", "less or equal", "greater", "not equal", "greater or equal", "always"};
    static const char *const stages[] = {"fixed function", "ARB at the fixed place", "ARB", "shader"};
    static const char *const shapes[] = {"triangles", "strips", "fans", "quads", "joined"};
    unsigned total = 0, last = ~0u;
    size_t used = 0;
    for (int k = 0; k < MGL_DEPTHS * (MGL_SHAPES + 1); ++k) total += mgl_depth_uses[0][k];
    for (int n = 0, before = -1; n < 8; ++n) {
        int best = -1;
        for (int k = 0; k < MGL_DEPTHS * (MGL_SHAPES + 1); ++k) {
            unsigned v = mgl_depth_uses[0][k];
            if (k % (MGL_SHAPES + 1) == MGL_SHAPES || v > last || (v == last && k <= before) || (best >= 0 && v <= mgl_depth_uses[0][best])) continue;
            best = k;
        }
        if (best < 0 || used + 120 > size || (last = mgl_depth_uses[0][best]) <= total / 200) break;
        unsigned kind = (unsigned)best / (MGL_SHAPES + 1);
        before = best;
        used += (size_t)snprintf(out + used, size - used, "%s%s %s, %s, %s%s%s x%u", n ? "; " : mgl_turns_triangles ? "depths (flat triangles turned): " : "depths: ", kind & MGL_DEPTHS_WRITTEN ? "written if" : "compared",
                                 funcs[kind / MGL_DEPTHS_FUNC & 7], stages[kind / MGL_DEPTHS_STAGE], shapes[best % (MGL_SHAPES + 1)],
                                 kind & MGL_DEPTHS_CLIPPED ? ", clip planes" : "", kind & MGL_DEPTHS_FLAT ? ", flat" : "", last);
    }
    return (int)used;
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
    if (name && n < (int)size) n += snprintf(out + n, size - (size_t)n, "; %d at work, the oldest for %.1f s (%s)", running, longest, name);
    unsigned missing = atomic_load_explicit(&left_out, memory_order_relaxed);
    if (missing && n < (int)size) n += snprintf(out + n, size - (size_t)n, "; draws left out: %u", missing);
    static const char next[] = "\n32silicon:   ";
    if (atomic_load(&nuses) && n + 120 < (int)size) {
        n += snprintf(out + n, size - (size_t)n, "%s", next);
        n += describe_uses(out + n, size - (size_t)n);
        char depths[900];
        if (describe_depths(depths, sizeof(depths)) && n < (int)size) snprintf(out + n, size - (size_t)n, "%s%s", next, depths);
    }
    pthread_mutex_unlock(&lock);
}
