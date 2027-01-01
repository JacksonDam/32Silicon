#ifdef __aarch64__
#include <arm_neon.h>
#endif
#include "bridge.h"
#include "../loader/loader.h"
#include "../log.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <runetype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <xlocale.h>
#include <locale.h>
#include <wchar.h>
#include <wctype.h>

static uint32_t hret(const void *host)
{
    return host ? h2g(host) : 0;
}

static void store_end(struct gcall *c, unsigned index, const char *end)
{
    if (A(c, index)) gw32(A(c, index), hret(end));
}

static void host_move(void *to, const void *from, uint32_t n)
{
    g_keep_near(to, n);
    if (n) memmove(to, from, n);
}

static void host_fill(void *to, int value, uint32_t n)
{
    g_keep_near(to, n);
    if (n) memset(to, value, n);
}

static uint32_t l_memmove(const uint32_t *a)
{
    host_move(gp(a[0]), gp(a[1]), a[2]);
    return a[0];
}
static uint32_t l_memset(const uint32_t *a)
{
    host_fill(gp(a[0]), (int)a[1], a[2]);
    return a[0];
}
static uint32_t l_memcmp(const uint32_t *a) { return a[2] ? (uint32_t)memcmp(gp(a[0]), gp(a[1]), a[2]) : 0; }
static uint32_t l_memchr(const uint32_t *a) { return a[2] ? hret(memchr(gp(a[0]), (int)a[1], a[2])) : 0; }
static uint32_t l_strlen(const uint32_t *a) { return (uint32_t)strlen(gp(a[0])); }
static uint32_t l_strcmp(const uint32_t *a) { return (uint32_t)strcmp(gp(a[0]), gp(a[1])); }
uint32_t bridge_strcmp_from(const uint32_t *a, uint32_t from) { return (uint32_t)strcmp((char *)gp(a[0]) + from, (char *)gp(a[1]) + from); }

/* a bridge that may also be called without a gcall: it reads only its arguments, and never runs guest code or waits */
#define LEAF(name, result)                                                      \
    static uint32_t l_##name(const uint32_t *a) { return (uint32_t)(result); } \
    BRIDGE(b_##name) { R32(c, l_##name(c->args)); }

BRIDGE(b_memcpy) { R32(c, l_memmove(c->args)); }
BRIDGE(b_memmove) { R32(c, l_memmove(c->args)); }
BRIDGE(b_memset) { R32(c, l_memset(c->args)); }
LEAF(bzero, (host_fill(gp(a[0]), 0, a[1]), 0))
LEAF(bcopy, (host_move(gp(a[1]), gp(a[0]), a[2]), 0))
BRIDGE(b_memcmp) { R32(c, l_memcmp(c->args)); }
BRIDGE(b_memchr) { R32(c, l_memchr(c->args)); }
BRIDGE(b_memset_pattern4) { if (A(c, 2)) memset_pattern4(AP(c, 0), AP(c, 1), A(c, 2)); }
BRIDGE(b_memset_pattern8) { if (A(c, 2)) memset_pattern8(AP(c, 0), AP(c, 1), A(c, 2)); }
BRIDGE(b_memset_pattern16) { if (A(c, 2)) memset_pattern16(AP(c, 0), AP(c, 1), A(c, 2)); }

BRIDGE(b_strlen) { R32(c, l_strlen(c->args)); }
LEAF(strnlen, strnlen(gp(a[0]), a[1]))
static size_t forward_copy(uint32_t destination, uint32_t source)
{
    size_t n = strlen(g2h(source)) + 1;
    memmove(g2h(destination), g2h(source), n);
    return n;
}

LEAF(strcpy, (forward_copy(a[0], a[1]), a[0]))
LEAF(stpcpy, a[0] + forward_copy(a[0], a[1]) - 1)
LEAF(strncpy, (strncpy(gp(a[0]), gp(a[1]), a[2]), a[0]))
LEAF(strlcpy, strlcpy(gp(a[0]), gp(a[1]), a[2]))
LEAF(strlcat, strlcat(gp(a[0]), gp(a[1]), a[2]))
LEAF(strcat, (forward_copy(a[0] + (uint32_t)strlen(gp(a[0])), a[1]), a[0]))
LEAF(strncat, (strncat(gp(a[0]), gp(a[1]), a[2]), a[0]))
BRIDGE(b_strcmp) { R32(c, l_strcmp(c->args)); }
LEAF(strncmp, strncmp(gp(a[0]), gp(a[1]), a[2]))
LEAF(strcasecmp, strcasecmp(gp(a[0]), gp(a[1])))
LEAF(strncasecmp, strncasecmp(gp(a[0]), gp(a[1]), a[2]))
/* UTF-8 locales sorted by code point through 10.7. */
static _Thread_local int thread_utf8;

int bridge_ascii_case = 1;

/* call after the guest chose a locale */
void s32_check_ascii_case(void)
{
    for (int k = 0; k < 128; ++k) {
        int lower = k >= 'A' && k <= 'Z' ? k + 32 : k, upper = k >= 'a' && k <= 'z' ? k - 32 : k;
        if (tolower(k) != lower || toupper(k) != upper || ___tolower(k) != lower || ___toupper(k) != upper)
            __atomic_store_n(&bridge_ascii_case, 0, __ATOMIC_RELAXED);
    }
}

/* call after uselocale: the thread's own locale decides before the program's */
void s32_thread_locale_changed(void)
{
    locale_t own = uselocale(NULL);
    const char *name = own == LC_GLOBAL_LOCALE ? NULL : querylocale(LC_CTYPE_MASK, own);
    thread_utf8 = own == LC_GLOBAL_LOCALE ? 0 : name && strstr(name, "UTF-8") ? 1 : -1;
}

static int utf8_locale(int category)
{
    return thread_utf8 ? thread_utf8 > 0 : strstr(setlocale(category, NULL), "UTF-8") != NULL;
}
BRIDGE(b_strcoll) { R32(c, (uint32_t)(utf8_locale(LC_COLLATE) ? strcmp : strcoll)(AS(c, 0), AS(c, 1))); }
BRIDGE(b_strxfrm)
{
    R32(c, (uint32_t)(utf8_locale(LC_COLLATE) ? strlcpy : strxfrm)(AP(c, 0), AS(c, 1), A(c, 2)));
}
LEAF(strchr, hret(strchr(gp(a[0]), (int)a[1])))
LEAF(strrchr, hret(strrchr(gp(a[0]), (int)a[1])))
#ifdef __aarch64__
static inline uint64_t places_of(uint8x16_t equal)
{
    return vget_lane_u64(vreinterpret_u64_u8(vshrn_n_u16(vreinterpretq_u16_u8(equal), 4)), 0) & 0x8888888888888888ull;
}

/* strstr that looks for the first and the last letter of the text at 16 places at a time: games search whole shaders for a
   name on every draw, and macOS's goes letter by letter. Like macOS's it reads no page after the one where the text is found. */
static const char *find_text(const char *text, const char *wanted)
{
    if (!*wanted) return text;
    uint8x16_t first = vdupq_n_u8((uint8_t)*wanted);
    size_t size = 0, k = 0;
    if (((uintptr_t)text & 4095) <= 4096 - 16) { /* most texts are short */
        uint8x16_t letters = vld1q_u8((const uint8_t *)text);
        for (uint64_t found = places_of(vorrq_u8(vceqq_u8(first, letters), vceqzq_u8(letters))); found; found &= found - 1) {
            const char *place = text + (__builtin_ctzll(found) >> 2);
            size_t same = 0;
            while (wanted[same] && place[same] == wanted[same]) ++same;
            if (!wanted[same]) return place;
            if (!place[same]) return NULL;
        }
        size = k = 16;
    }
    size_t length = strlen(wanted);
    uint8x16_t last = vdupq_n_u8((uint8_t)wanted[length - 1]);
    for (size_t step = 64;; step = step < 4096 ? step * 4 : step) {
        size_t page = 4096 - ((uintptr_t)(text + size) & 4095), block = step < page ? step : page, more = strnlen(text + size, block);
        size += more;
        size_t places = size < length ? 0 : size - length + 1;
        for (; k + 16 <= places; k += 16) {
            const uint8_t *at = (const uint8_t *)text + k;
            uint64_t found = places_of(vandq_u8(vceqq_u8(first, vld1q_u8(at)), vceqq_u8(last, vld1q_u8(at + length - 1))));
            for (; found; found &= found - 1) {
                const char *place = text + k + (__builtin_ctzll(found) >> 2);
                if (!memcmp(place, wanted, length)) return place;
            }
        }
        for (; k < places; ++k)
            if (text[k] == *wanted && !memcmp(text + k, wanted, length)) return text + k;
        if (more < block) return NULL;
    }
}
#else
#define find_text strstr
#endif
LEAF(strstr, hret(find_text(g2h(a[0]), g2h(a[1]))))
BRIDGE(b_strcasestr) { R32(c, hret(strcasestr(AS(c, 0), AS(c, 1)))); }
BRIDGE(b_strnstr) { R32(c, hret(strnstr(AS(c, 0), AS(c, 1), A(c, 2)))); }
BRIDGE(b_strpbrk) { R32(c, hret(strpbrk(AS(c, 0), AS(c, 1)))); }
BRIDGE(b_strspn) { R32(c, (uint32_t)strspn(AS(c, 0), AS(c, 1))); }
BRIDGE(b_strcspn) { R32(c, (uint32_t)strcspn(AS(c, 0), AS(c, 1))); }
BRIDGE(b_strdup) { R32(c, gstrdup(AS(c, 0))); }
BRIDGE(b_strndup)
{
    const char *s = AS(c, 0);
    size_t n = strnlen(s, A(c, 1));
    uint32_t p = gmalloc(n + 1);
    if (p) {
        memcpy(g2h(p), s, n);
        gw8(p + (uint32_t)n, 0);
    }
    R32(c, p);
}

BRIDGE(b_strsep)
{
    uint32_t cell = A(c, 0);
    uint32_t start = gr32(cell);
    if (!start) {
        R32(c, 0);
        return;
    }
    char *s = g2h(start);
    char *end = s + strcspn(s, AS(c, 1));
    if (*end) {
        *end = '\0';
        gw32(cell, hret(end + 1));
    } else {
        gw32(cell, 0);
    }
    R32(c, start);
}

BRIDGE(b_strtok_r)
{
    uint32_t cell = A(c, 2);
    char *s = A(c, 0) ? AP(c, 0) : gp(gr32(cell));
    const char *delim = AS(c, 1);
    if (!s) {
        R32(c, 0);
        return;
    }
    s += strspn(s, delim);
    if (!*s) {
        gw32(cell, hret(s));
        R32(c, 0);
        return;
    }
    char *end = s + strcspn(s, delim);
    if (*end) {
        *end = '\0';
        gw32(cell, hret(end + 1));
    } else {
        gw32(cell, hret(end));
    }
    R32(c, hret(s));
}

static uint32_t strtok_cell;

BRIDGE(b_strtok)
{
    if (!strtok_cell) strtok_cell = gcalloc(1, 4);
    uint32_t args[3] = {A(c, 0), A(c, 1), strtok_cell};
    struct gcall inner = *c;
    inner.args = args;
    b_strtok_r(&inner);
    c->eax = inner.eax;
}

static uint32_t error_strings[256];
static pthread_mutex_t error_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t guest_strerror(int number)
{
    pthread_mutex_lock(&error_lock);
    uint32_t slot = (uint32_t)number < 256 ? (uint32_t)number : 255;
    if (!error_strings[slot] || slot == 255) {
        char buffer[128];
        if (number > 105) snprintf(buffer, sizeof(buffer), "Unknown error: %d", number);
        else strerror_r(number, buffer, sizeof(buffer));
        error_strings[slot] = gstrdup(buffer);
    }
    uint32_t result = error_strings[slot];
    pthread_mutex_unlock(&error_lock);
    return result;
}

BRIDGE(b_strerror) { R32(c, guest_strerror((int)A(c, 0))); }
BRIDGE(b_strerror_r) { R32(c, (uint32_t)strerror_r((int)A(c, 0), AP(c, 1), A(c, 2))); }

BRIDGE(b_index) { b_strchr(c); }
BRIDGE(b_rindex) { b_strrchr(c); }

BRIDGE(b_atoi)
{
    long long v = strtoll(AS(c, 0), NULL, 10);
    R32(c, (uint32_t)(v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : v));
}
BRIDGE(b_atoll) { R64(c, (uint64_t)atoll(AS(c, 0))); }
BRIDGE(b_atof) { RD(c, atof(AS(c, 0))); }

static int32_t clamp_long(long long v, int saved)
{
    if (v > INT32_MAX) {
        errno = ERANGE;
        return INT32_MAX;
    }
    if (v < INT32_MIN) {
        errno = ERANGE;
        return INT32_MIN;
    }
    errno = saved;
    return (int32_t)v;
}

BRIDGE(b_strtol)
{
    char *end = NULL;
    errno = 0;
    long long v = strtoll(AS(c, 0), &end, (int)A(c, 2));
    int saved = errno;
    int32_t r = saved == ERANGE ? (v < 0 ? INT32_MIN : INT32_MAX) : clamp_long(v, saved);
    if (errno) guest_set_errno(errno);
    store_end(c, 1, end);
    R32(c, (uint32_t)r);
}

BRIDGE(b_strtoul)
{
    const char *s = AS(c, 0);
    char *end = NULL;
    const char *p = s;
    while (isspace((unsigned char)*p)) ++p;
    int negative = *p == '-';
    errno = 0;
    unsigned long long v = strtoull(negative ? p + 1 : s, &end, (int)A(c, 2));
    if (negative && end == p + 1) end = (char *)s;
    uint32_t r;
    if (errno == ERANGE || v > UINT32_MAX) {
        r = UINT32_MAX;
        guest_set_errno(ERANGE);
    } else {
        r = negative ? (uint32_t)(0u - (uint32_t)v) : (uint32_t)v;
        if (errno) guest_set_errno(errno);
    }
    store_end(c, 1, end);
    R32(c, r);
}

BRIDGE(b_strtoll)
{
    char *end = NULL;
    errno = 0;
    long long v = strtoll(AS(c, 0), &end, (int)A(c, 2));
    if (errno) guest_set_errno(errno);
    store_end(c, 1, end);
    R64(c, (uint64_t)v);
}

BRIDGE(b_strtoull)
{
    char *end = NULL;
    errno = 0;
    unsigned long long v = strtoull(AS(c, 0), &end, (int)A(c, 2));
    if (errno) guest_set_errno(errno);
    store_end(c, 1, end);
    R64(c, v);
}

BRIDGE(b_strtod)
{
    char *end = NULL;
    errno = 0;
    double v = strtod(AS(c, 0), &end);
    if (errno) guest_set_errno(errno);
    store_end(c, 1, end);
    RD(c, v);
}

BRIDGE(b_strtof)
{
    char *end = NULL;
    errno = 0;
    float v = strtof(AS(c, 0), &end);
    if (errno) guest_set_errno(errno);
    store_end(c, 1, end);
    RD(c, v);
}

BRIDGE(b_abs) { int32_t v = (int32_t)A(c, 0); R32(c, (uint32_t)(v < 0 ? -v : v)); }
BRIDGE(b_llabs) { int64_t v = AQ(c, 0); R64(c, (uint64_t)(v < 0 ? -v : v)); }

struct sort_context {
    uint32_t comparator;
    uint32_t thunk;
    int with_thunk;
};

static int sort_compare(void *opaque, const void *left, const void *right)
{
    struct sort_context *context = opaque;
    if (context->with_thunk) {
        const uint32_t args[] = {context->thunk, h2g(left), h2g(right)};
        return (int)(uint32_t)cpu_call(context->comparator, args, 3);
    }
    const uint32_t args[] = {h2g(left), h2g(right)};
    return (int)(uint32_t)cpu_call(context->comparator, args, 2);
}

static int compare_at(struct sort_context *context, const uint8_t *left, const uint8_t *right)
{
    return sort_compare(context, left, right);
}

static void swap_bytes(uint8_t *a, uint8_t *b, size_t n)
{
    if (a == b) return;
    while (n--) {
        uint8_t t = *a;
        *a++ = *b;
        *b++ = t;
    }
}

static uint8_t *median3(struct sort_context *context, uint8_t *a, uint8_t *b, uint8_t *c)
{
    if (compare_at(context, a, b) < 0) {
        if (compare_at(context, b, c) < 0) return b;
        return compare_at(context, a, c) < 0 ? c : a;
    }
    if (compare_at(context, b, c) > 0) return b;
    return compare_at(context, a, c) < 0 ? a : c;
}

static void guest_qsort(uint8_t *a, size_t n, size_t es, struct sort_context *context)
{
    for (;;) {
        if (n < 7) {
            for (uint8_t *m = a + es; m < a + n * es; m += es) {
                for (uint8_t *l = m; l > a && compare_at(context, l - es, l) > 0; l -= es) swap_bytes(l, l - es, es);
            }
            return;
        }
        uint8_t *pm = a + (n / 2) * es;
        uint8_t *pl = a, *pn = a + (n - 1) * es;
        if (n > 40) {
            size_t d = (n / 8) * es;
            pl = median3(context, pl, pl + d, pl + 2 * d);
            pm = median3(context, pm - d, pm, pm + d);
            pn = median3(context, pn - 2 * d, pn - d, pn);
        }
        pm = median3(context, pl, pm, pn);
        swap_bytes(a, pm, es);
        uint8_t *pa = a + es, *pb = a + es, *pc = a + (n - 1) * es, *pd = pc;
        for (;;) {
            int r;
            while (pb <= pc && (r = compare_at(context, pb, a)) <= 0) {
                if (r == 0) {
                    swap_bytes(pa, pb, es);
                    pa += es;
                }
                pb += es;
            }
            while (pb <= pc && (r = compare_at(context, pc, a)) >= 0) {
                if (r == 0) {
                    swap_bytes(pc, pd, es);
                    pd -= es;
                }
                pc -= es;
            }
            if (pb > pc) break;
            swap_bytes(pb, pc, es);
            pb += es;
            pc -= es;
        }
        pn = a + n * es;
        size_t r = (size_t)(pa - a) < (size_t)(pb - pa) ? (size_t)(pa - a) : (size_t)(pb - pa);
        if (r) swap_bytes(a, pb - r, r);
        r = (size_t)(pd - pc) < (size_t)(pn - pd) - es ? (size_t)(pd - pc) : (size_t)(pn - pd) - es;
        if (r) swap_bytes(pb, pn - r, r);
        size_t left = (size_t)(pb - pa), right = (size_t)(pd - pc);
        if (left > es) guest_qsort(a, left / es, es, context);
        if (right <= es) return;
        a = pn - right;
        n = right / es;
    }
}

BRIDGE(b_qsort)
{
    struct sort_context context = {A(c, 3), 0, 0};
    if (A(c, 1) > 1 && A(c, 2)) guest_qsort(AP(c, 0), A(c, 1), A(c, 2), &context);
}

BRIDGE(b_qsort_r)
{
    struct sort_context context = {A(c, 4), A(c, 3), 1};
    if (A(c, 1) > 1 && A(c, 2)) guest_qsort(AP(c, 0), A(c, 1), A(c, 2), &context);
}

static void merge_sort(struct gcall *c, struct sort_context context);

BRIDGE(b_mergesort) { merge_sort(c, (struct sort_context){A(c, 3), 0, 0}); }

static struct sort_context block_context(uint32_t block)
{
    return (struct sort_context){block ? gr32(block + 12) : 0, block, 1};
}

BRIDGE(b_qsort_b)
{
    struct sort_context context = block_context(A(c, 3));
    if (A(c, 1) > 1 && A(c, 2) && A(c, 3)) guest_qsort(AP(c, 0), A(c, 1), A(c, 2), &context);
}

BRIDGE(b_mergesort_b) { merge_sort(c, block_context(A(c, 3))); }

BRIDGE(b_bsearch_b)
{
    const uint8_t *base = AP(c, 1);
    uint32_t count = A(c, 2), width = A(c, 3), key = A(c, 0), block = A(c, 4);
    uint32_t low = 0, high = count;
    while (block && low < high) {
        uint32_t mid = low + (high - low) / 2;
        const uint32_t args[] = {block, key, h2g(base + (size_t)mid * width)};
        int r = (int)(uint32_t)cpu_call(gr32(block + 12), args, 3);
        if (r == 0) {
            R32(c, h2g(base + (size_t)mid * width));
            return;
        }
        if (r < 0) high = mid;
        else low = mid + 1;
    }
    R32(c, 0);
}

struct radix_context {
    const uint8_t *table;
    uint8_t end;
};

struct radix_item {
    uint32_t string;
    uint32_t index;
};

static int radix_compare(void *opaque, const void *left, const void *right)
{
    const struct radix_context *r = opaque;
    const struct radix_item *l = left, *m = right;
    const uint8_t *a = g2h(l->string), *b = g2h(m->string);
    uint8_t end = r->table ? r->table[r->end] : r->end;
    for (;; ++a, ++b) {
        uint8_t x = r->table ? r->table[*a] : *a, y = r->table ? r->table[*b] : *b;
        if (x != y) return x == end ? -1 : y == end ? 1 : x < y ? -1 : 1;
        if (x == end) break;
    }
    return l->index < m->index ? -1 : l->index > m->index;
}

static void radix(struct gcall *c)
{
    uint32_t base = A(c, 0), count = A(c, 1);
    struct radix_context context = {AP(c, 2), (uint8_t)A(c, 3)};
    if (count > 1 && base) {
        struct radix_item *items = malloc(sizeof(*items) * count);
        for (uint32_t k = 0; k < count; ++k) items[k] = (struct radix_item){gr32(base + 4 * k), k};
        qsort_r(items, count, sizeof(*items), &context, radix_compare);
        for (uint32_t k = 0; k < count; ++k) gw32(base + 4 * k, items[k].string);
        free(items);
    }
    R32(c, 0);
}

BRIDGE(b_radixsort) { radix(c); }
BRIDGE(b_sradixsort) { radix(c); }

static void merge_sort(struct gcall *c, struct sort_context context)
{
    uint32_t count = A(c, 1), width = A(c, 2);
    if (count < 2) {
        R32(c, 0);
        return;
    }
    if (!width) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    uint32_t scratch = gmalloc((size_t)count * width);
    if (!scratch) {
        guest_set_errno(ENOMEM);
        R32(c, (uint32_t)-1);
        return;
    }
    uint8_t *source = AP(c, 0), *target = g2h(scratch);
    for (size_t run = 1; run < count; run *= 2) {
        for (size_t start = 0; start < count; start += 2 * run) {
            size_t middle = start + run < count ? start + run : count;
            size_t end = start + 2 * run < count ? start + 2 * run : count;
            size_t i = start, j = middle, k = start;
            while (i < middle && j < end) {
                if (compare_at(&context, source + j * width, source + i * width) < 0) {
                    memcpy(target + k++ * width, source + j++ * width, width);
                } else {
                    memcpy(target + k++ * width, source + i++ * width, width);
                }
            }
            while (i < middle) memcpy(target + k++ * width, source + i++ * width, width);
            while (j < end) memcpy(target + k++ * width, source + j++ * width, width);
        }
        uint8_t *swap = source;
        source = target;
        target = swap;
    }
    if (source != AP(c, 0)) memcpy(AP(c, 0), source, (size_t)count * width);
    gfree(scratch);
    R32(c, 0);
}

BRIDGE(b_bsearch)
{
    const uint8_t *base = AP(c, 1);
    uint32_t count = A(c, 2), width = A(c, 3);
    uint32_t key = A(c, 0), comparator = A(c, 4);
    uint32_t low = 0, high = count;
    while (low < high) {
        uint32_t mid = low + (high - low) / 2;
        const uint32_t args[] = {key, h2g(base + (size_t)mid * width)};
        int r = (int)(uint32_t)cpu_call(comparator, args, 2);
        if (r == 0) {
            R32(c, h2g(base + (size_t)mid * width));
            return;
        }
        if (r < 0) high = mid;
        else low = mid + 1;
    }
    R32(c, 0);
}

BRIDGE(b_rand) { R32(c, (uint32_t)rand()); }
BRIDGE(b_srand) { srand(A(c, 0)); }
BRIDGE(b_random) { R32(c, (uint32_t)random() & 0x7fffffff); }
BRIDGE(b_srandom) { srandom(A(c, 0)); }
BRIDGE(b_arc4random) { R32(c, arc4random()); }
BRIDGE(b_arc4random_uniform) { R32(c, arc4random_uniform(A(c, 0))); }
BRIDGE(b_arc4random_buf) { arc4random_buf(AP(c, 0), A(c, 1)); }
BRIDGE(b_rand_r)
{
    unsigned seed = gr32(A(c, 0));
    int r = rand_r(&seed);
    gw32(A(c, 0), seed);
    R32(c, (uint32_t)r);
}

struct env_cache {
    char *name;
    char *value;
    uint32_t guest;
    struct env_cache *next;
};

static struct env_cache *env_cache;
static pthread_mutex_t env_lock = PTHREAD_MUTEX_INITIALIZER;

static uint32_t env_entry(const char *name, const char *value)
{
    struct env_cache *e;
    for (e = env_cache; e; e = e->next) {
        if (!strcmp(e->name, name)) break;
    }
    if (!e) {
        e = calloc(1, sizeof(*e));
        e->name = strdup(name);
        e->next = env_cache;
        env_cache = e;
    }
    if (!e->value || strcmp(e->value, value)) {
        size_t len = strlen(name), size = len + 2 + strlen(value);
        uint32_t entry = grealloc(e->guest, size);
        if (!entry) return 0;
        memcpy(g2h(entry), name, len);
        gw8(entry + len, '=');
        memcpy(g2h(entry + len + 1), value, size - len - 1);
        free(e->value);
        e->value = strdup(value);
        e->guest = entry;
    }
    return e->guest;
}

static uint32_t guest_getenv(const char *name)
{
    pthread_mutex_lock(&env_lock);
    const char *value = getenv(name);
    uint32_t entry = value ? env_entry(name, value) : 0;
    pthread_mutex_unlock(&env_lock);
    return entry ? entry + (uint32_t)strlen(name) + 1 : 0;
}

/* Keep main's original envp intact when environ changes. */
static void update_environ(const char *name)
{
    static uint32_t owned;
    uint32_t cell = loader_process.environ_cell;
    if (!cell) return;
    uint32_t vector = gr32(cell), n = 0, index = UINT32_MAX;
    size_t len = strlen(name);
    while (vector && gr32(vector + 4 * n)) {
        const char *item = g2h(gr32(vector + 4 * n));
        if (!strncmp(item, name, len) && item[len] == '=') index = n;
        ++n;
    }
    const char *value = getenv(name);
    if (!value && index == UINT32_MAX) return;
    uint32_t size = 4 * (n + 2);
    if (!owned || vector != owned) {
        owned = gmalloc(size);
        if (!owned) return;
        if (n) memcpy(g2h(owned), g2h(vector), n * 4);
        gw32(owned + n * 4, 0);
    } else if (value && index == UINT32_MAX) {
        uint32_t grown = grealloc(owned, size);
        if (!grown) return;
        owned = grown;
    }
    if (value) {
        if (index == UINT32_MAX) {
            index = n;
            gw32(owned + (n + 1) * 4, 0);
        }
        gw32(owned + index * 4, env_entry(name, value));
    } else {
        memmove(g2h(owned + 4 * index), g2h(owned + 4 * (index + 1)), 4 * (n - index));
    }
    gw32(cell, owned);
    gw32(bridge_lookup("_environ"), owned);
}

BRIDGE(b_getenv) { R32(c, guest_getenv(AS(c, 0))); }
BRIDGE(b_setenv)
{
    pthread_mutex_lock(&env_lock);
    int r = setenv(AS(c, 0), AS(c, 1), (int)A(c, 2));
    if (r) guest_set_errno(errno);
    else update_environ(AS(c, 0));
    pthread_mutex_unlock(&env_lock);
    R32(c, (uint32_t)r);
}
BRIDGE(b_unsetenv)
{
    pthread_mutex_lock(&env_lock);
    int r = unsetenv(AS(c, 0));
    if (r) guest_set_errno(errno);
    else update_environ(AS(c, 0));
    pthread_mutex_unlock(&env_lock);
    R32(c, (uint32_t)r);
}
BRIDGE(b_putenv)
{
    char *copy = strdup(AS(c, 0));
    pthread_mutex_lock(&env_lock);
    int r = copy ? putenv(copy) : -1;
    if (r) {
        guest_set_errno(errno);
        free(copy);
    } else {
        char *name = strndup(copy, strcspn(copy, "="));
        if (name) update_environ(name);
        free(name);
    }
    pthread_mutex_unlock(&env_lock);
    R32(c, (uint32_t)r);
}

static int utf8_ctype;

#include "rune_table.h"

static int utf8_characters(void) { return thread_utf8 ? thread_utf8 > 0 : utf8_ctype; }

static const struct rune_run *rune_run(uint32_t ch)
{
    size_t low = 0, high = sizeof(rune_runs) / sizeof(rune_runs[0]);
    while (high - low > 1) {
        size_t middle = (low + high) / 2;
        if (rune_runs[middle].first <= ch) low = middle;
        else high = middle;
    }
    return &rune_runs[low];
}

static uint32_t rune_upper(uint32_t ch)
{
    return ch > 0xff && ch < 0x110000 && utf8_characters() ? ch + (uint32_t)rune_run(ch)->up : (uint32_t)___toupper((__darwin_ct_rune_t)ch);
}
static uint32_t rune_lower(uint32_t ch)
{
    return ch > 0xff && ch < 0x110000 && utf8_characters() ? ch + (uint32_t)rune_run(ch)->low : (uint32_t)___tolower((__darwin_ct_rune_t)ch);
}

/* 10.7's UTF-8 tables classed Latin-1's symbols differently. */
static uint32_t rune_type(uint32_t ch)
{
    if (ch > 0xff && ch < 0x110000 && utf8_characters()) return rune_run(ch)->type;
    uint32_t type = (uint32_t)__maskrune((__darwin_ct_rune_t)ch, 0xffffffff);
    if (ch < 0x85 || ch > 0xff || !utf8_characters()) return type;
    if (ch == 0x85) return type | _CTYPE_S;
    if (ch < 0xa0) return type;
    if (ch == 0xa0) return 0x40064000;
    if (ch == 0xaa || ch == 0xba) return 0x40041900;
    if (ch == 0xb2 || ch == 0xb3 || ch == 0xb9 || (ch >= 0xbc && ch <= 0xbe)) return 0x40140800;
    return type & _CTYPE_A ? type | 0x40000000 : 0x40042800;
}

LEAF(maskrune, rune_type(a[0]) & a[1])
static uint32_t l_tolower_rune(const uint32_t *a) { return rune_lower(a[0]); }
static uint32_t l_toupper_rune(const uint32_t *a) { return rune_upper(a[0]); }
static uint32_t l_tolower(const uint32_t *a) { return (uint32_t)tolower((int)a[0]); }
static uint32_t l_toupper(const uint32_t *a) { return (uint32_t)toupper((int)a[0]); }
BRIDGE(b_tolower_rune) { R32(c, l_tolower_rune(c->args)); }
BRIDGE(b_toupper_rune) { R32(c, l_toupper_rune(c->args)); }
BRIDGE(b_tolower) { R32(c, l_tolower(c->args)); }
BRIDGE(b_toupper) { R32(c, l_toupper(c->args)); }

#define CTYPE(name) LEAF(name, name((int)a[0]))
#define RUNE(name, mask) LEAF(name, (rune_type(a[0]) & (mask)) != 0)
RUNE(isalnum, _CTYPE_A | _CTYPE_D)
RUNE(isalpha, _CTYPE_A)
RUNE(isblank, _CTYPE_B)
RUNE(iscntrl, _CTYPE_C)
CTYPE(isdigit)
RUNE(isgraph, _CTYPE_G)
RUNE(islower, _CTYPE_L)
RUNE(isprint, _CTYPE_R)
RUNE(ispunct, _CTYPE_P)
RUNE(isspace, _CTYPE_S)
RUNE(isupper, _CTYPE_U)
CTYPE(isxdigit)
CTYPE(isascii)
CTYPE(toascii)
CTYPE(digittoint)

static uint32_t l_wcslen(const uint32_t *a) { return (uint32_t)wcslen(gp(a[0])); }
static uint32_t l_wmemcmp(const uint32_t *a) { return a[2] ? (uint32_t)wmemcmp(gp(a[0]), gp(a[1]), a[2]) : 0; }
static uint32_t l_wmemmove(const uint32_t *a)
{
    if (a[2]) wmemmove(gp(a[0]), gp(a[1]), a[2]);
    return a[0];
}
BRIDGE(b_wcslen) { R32(c, l_wcslen(c->args)); }
BRIDGE(b_wmemchr) { R32(c, A(c, 2) ? hret(wmemchr(AP(c, 0), (wchar_t)A(c, 1), A(c, 2))) : 0); }
BRIDGE(b_wmemcmp) { R32(c, l_wmemcmp(c->args)); }
BRIDGE(b_wmemcpy) { R32(c, l_wmemmove(c->args)); }
BRIDGE(b_wmemset) { if (A(c, 2)) wmemset(AP(c, 0), (wchar_t)A(c, 1), A(c, 2)); R32(c, A(c, 0)); }
LEAF(wcscmp, wcscmp(gp(a[0]), gp(a[1])))
LEAF(wcsncmp, wcsncmp(gp(a[0]), gp(a[1]), a[2]))
BRIDGE(b_wcscpy) { wcscpy(AP(c, 0), AP(c, 1)); R32(c, A(c, 0)); }
BRIDGE(b_wcsncpy) { wcsncpy(AP(c, 0), AP(c, 1), A(c, 2)); R32(c, A(c, 0)); }
BRIDGE(b_wcscat) { wcscat(AP(c, 0), AP(c, 1)); R32(c, A(c, 0)); }
LEAF(wcschr, hret(wcschr(gp(a[0]), (wchar_t)a[1])))
BRIDGE(b_wcsrchr) { R32(c, hret(wcsrchr(AP(c, 0), (wchar_t)A(c, 1)))); }
BRIDGE(b_wcsstr) { R32(c, hret(wcsstr(AP(c, 0), AP(c, 1)))); }
BRIDGE(b_wcscoll) { R32(c, (uint32_t)(utf8_locale(LC_COLLATE) ? wcscmp : wcscoll)(AP(c, 0), AP(c, 1))); }
BRIDGE(b_wcsxfrm)
{
    R32(c, (uint32_t)(utf8_locale(LC_COLLATE) ? wcslcpy : wcsxfrm)(AP(c, 0), AP(c, 1), A(c, 2)));
}
BRIDGE(b_btowc) { R32(c, (uint32_t)btowc((int)A(c, 0))); }
BRIDGE(b_wctob) { R32(c, (uint32_t)wctob((wint_t)A(c, 0))); }
BRIDGE(b_mbrtowc) { R32(c, (uint32_t)mbrtowc(AP(c, 0), AS(c, 1), A(c, 2), AP(c, 3))); }
BRIDGE(b_wcrtomb) { R32(c, (uint32_t)wcrtomb(AP(c, 0), (wchar_t)A(c, 1), AP(c, 2))); }
BRIDGE(b_mbsrtowcs)
{
    const char *source = A(c, 1) ? gp(gr32(A(c, 1))) : NULL;
    const char *cursor = source;
    size_t r = mbsrtowcs(AP(c, 0), source ? &cursor : NULL, A(c, 2), AP(c, 3));
    if (A(c, 1)) gw32(A(c, 1), hret(cursor));
    R32(c, (uint32_t)r);
}
BRIDGE(b_wcsrtombs)
{
    const wchar_t *source = A(c, 1) ? gp(gr32(A(c, 1))) : NULL;
    const wchar_t *cursor = source;
    size_t r = wcsrtombs(AP(c, 0), source ? &cursor : NULL, A(c, 2), AP(c, 3));
    if (A(c, 1)) gw32(A(c, 1), hret(cursor));
    R32(c, (uint32_t)r);
}
BRIDGE(b_mbstowcs) { R32(c, (uint32_t)mbstowcs(AP(c, 0), AS(c, 1), A(c, 2))); }
BRIDGE(b_wcstombs) { R32(c, (uint32_t)wcstombs(AP(c, 0), AP(c, 1), A(c, 2))); }
BRIDGE(b_mbtowc) { R32(c, (uint32_t)mbtowc(AP(c, 0), AS(c, 1), A(c, 2))); }
BRIDGE(b_wctomb) { R32(c, (uint32_t)wctomb(AP(c, 0), (wchar_t)A(c, 1))); }
BRIDGE(b_mbrlen) { R32(c, (uint32_t)mbrlen(AS(c, 0), A(c, 1), AP(c, 2))); }
BRIDGE(b_mblen) { R32(c, (uint32_t)mblen(AS(c, 0), A(c, 1))); }
BRIDGE(b_mbsinit) { R32(c, (uint32_t)mbsinit(AP(c, 0))); }
BRIDGE(b_iswctype) { R32(c, rune_type(A(c, 0)) & A(c, 1)); }
BRIDGE(b_nextwctype)
{
    uint32_t ch = A(c, 0) + 1;
    while (ch <= 0x10ffff && !(rune_type(ch) & A(c, 1))) ++ch;
    R32(c, ch <= 0x10ffff ? ch : (uint32_t)-1);
}
BRIDGE(b_wctype) { R32(c, (uint32_t)wctype(AS(c, 0))); }
BRIDGE(b_towlower) { R32(c, rune_lower(A(c, 0))); }
BRIDGE(b_towupper) { R32(c, rune_upper(A(c, 0))); }
RUNE(iswalpha, _CTYPE_A)
RUNE(iswspace, _CTYPE_S)
RUNE(iswupper, _CTYPE_U)
RUNE(iswlower, _CTYPE_L)
RUNE(iswalnum, _CTYPE_A | _CTYPE_D)
RUNE(iswpunct, _CTYPE_P)
RUNE(iswprint, _CTYPE_R)
RUNE(iswcntrl, _CTYPE_C)
RUNE(iswgraph, _CTYPE_G)
CTYPE(iswdigit)
CTYPE(iswxdigit)

static int rune_width(uint32_t ch)
{
    uint32_t type = ch ? rune_type(ch) & (_CTYPE_SWM | _CTYPE_R) : 0;
    if (!ch) return 0;
    return type & _CTYPE_SWM ? (int)((type & _CTYPE_SWM) >> _CTYPE_SWS) : type ? 1 : -1;
}
BRIDGE(b_wcwidth) { R32(c, (uint32_t)rune_width(A(c, 0))); }
BRIDGE(b_wcswidth)
{
    int width = 0;
    for (uint32_t k = 0; k < A(c, 1) && gr32(A(c, 0) + 4 * k); ++k) {
        int one = rune_width(gr32(A(c, 0) + 4 * k));
        if (one < 0) {
            R32(c, (uint32_t)-1);
            return;
        }
        width += one;
    }
    R32(c, (uint32_t)width);
}

BRIDGE(b_strtold)
{
    char *end = NULL;
    errno = 0;
    long double v = strtold(AS(c, 0), &end);
    if (errno) guest_set_errno(errno);
    store_end(c, 1, end);
    RD(c, (double)v);
}

BRIDGE(b_wcstol)
{
    wchar_t *end = NULL;
    long long v = wcstoll(AP(c, 0), &end, (int)A(c, 2));
    if (A(c, 1)) gw32(A(c, 1), hret(end));
    R32(c, (uint32_t)(int32_t)(v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : v));
}

BRIDGE(b_wcstod)
{
    wchar_t *end = NULL;
    double v = wcstod(AP(c, 0), &end);
    if (A(c, 1)) gw32(A(c, 1), hret(end));
    RD(c, v);
}

struct interned {
    struct interned *next;
    uint32_t guest;
    char text[];
};

static pthread_mutex_t interned_lock = PTHREAD_MUTEX_INITIALIZER;
static struct interned *interned_strings;

static uint32_t interned_string(const char *text)
{
    if (!text) text = "";
    pthread_mutex_lock(&interned_lock);
    struct interned *i = interned_strings;
    while (i && strcmp(i->text, text)) i = i->next;
    if (!i) {
        size_t n = strlen(text);
        i = malloc(sizeof(*i) + n + 1);
        memcpy(i->text, text, n + 1);
        i->guest = gstrdup(text);
        i->next = interned_strings;
        interned_strings = i;
    }
    uint32_t guest = i->guest;
    pthread_mutex_unlock(&interned_lock);
    return guest;
}

static void fill_rune_locale(uint32_t address, const _RuneLocale *from)
{
    uint8_t *rune = g2h(address);
    memcpy(rune, "RuneMagA", 8);
    memcpy(rune + 8, from->__encoding, 32);
    uint32_t invalid = 0xfffd;
    memcpy(rune + 48, &invalid, 4);
    uint32_t *runetype = (uint32_t *)(rune + 0x34);
    int32_t *maplower = (int32_t *)(rune + 0x34 + 256 * 4);
    int32_t *mapupper = (int32_t *)(rune + 0x34 + 256 * 8);
    for (int k = 0; k < 256; ++k) {
        runetype[k] = from == &_DefaultRuneLocale ? (uint32_t)from->__runetype[k] : rune_type((uint32_t)k);
        maplower[k] = from->__maplower[k];
        mapupper[k] = from->__mapupper[k];
    }
}

static uint32_t old_mb_cur_max(void)
{
    int n = (int)MB_CUR_MAX;
    return n == 4 && utf8_locale(LC_CTYPE) ? 6 : (uint32_t)n;
}

uint32_t s32_rune_type(uint32_t ch) { return rune_type(ch); }
uint32_t s32_mb_cur_max(void) { return old_mb_cur_max(); }

static uint32_t current_rune_cell, mb_cur_max_cell;

static void update_ctype(void)
{
    static uint32_t table;
    utf8_ctype = utf8_locale(LC_CTYPE);
    if (mb_cur_max_cell) gw32(mb_cur_max_cell, old_mb_cur_max());
    if (!current_rune_cell) return;
    if (_CurrentRuneLocale == &_DefaultRuneLocale) {
        gw32(current_rune_cell, bridge_resolve("__DefaultRuneLocale", NULL, 0));
        return;
    }
    if (!table) table = gcalloc(1, 3168);
    if (!table) return;
    fill_rune_locale(table, _CurrentRuneLocale);
    gw32(current_rune_cell, table);
}

BRIDGE(b_setlocale)
{
    pthread_mutex_lock(&interned_lock);
    char *r = setlocale((int)A(c, 0), AS(c, 1));
    if (r && A(c, 1)) {
        update_ctype();
        s32_check_ascii_case();
    }
    pthread_mutex_unlock(&interned_lock);
    R32(c, r ? interned_string(r) : 0);
}

static uint32_t guest_lconv;
static pthread_once_t lconv_once = PTHREAD_ONCE_INIT;

static void make_lconv(void) { guest_lconv = gcalloc(1, 64); }

BRIDGE(b_localeconv)
{
    struct lconv *l = localeconv();
    pthread_once(&lconv_once, make_lconv);
    const char *strings[] = {l->decimal_point, l->thousands_sep, l->grouping, l->int_curr_symbol,
                             l->currency_symbol, l->mon_decimal_point, l->mon_thousands_sep,
                             l->mon_grouping, l->positive_sign, l->negative_sign};
    for (unsigned k = 0; k < 10; ++k) gw32(guest_lconv + 4 * k, interned_string(strcmp(strings[k], "\3") ? strings[k] : "\3\3"));
    const char numbers[] = {l->int_frac_digits, l->frac_digits, l->p_cs_precedes, l->p_sep_by_space,
                            l->n_cs_precedes, l->n_sep_by_space, l->p_sign_posn, l->n_sign_posn,
                            l->int_p_cs_precedes, l->int_n_cs_precedes, l->int_p_sep_by_space,
                            l->int_n_sep_by_space, l->int_p_sign_posn, l->int_n_sign_posn};
    memcpy(g2h(guest_lconv + 40), numbers, sizeof(numbers));
    R32(c, guest_lconv);
}

static void init_rune_locale(uint32_t address) { fill_rune_locale(address, &_DefaultRuneLocale); }

static void init_current_rune_locale(uint32_t address)
{
    current_rune_cell = address;
    update_ctype();
}

static void init_mb_cur_max(uint32_t address)
{
    mb_cur_max_cell = address;
    gw32(address, old_mb_cur_max());
}

static const struct bridge_def defs[] = {
    BFN("_memcpy", b_memcpy),
    BFN("_memmove", b_memmove),
    BFN("_memset", b_memset),
    BFN("___memcpy_chk", b_memcpy),
    BFN("___memmove_chk", b_memmove),
    BFN("___memset_chk", b_memset),
    BFN("_bzero", b_bzero),
    BFN("___bzero", b_bzero),
    BFN("_bcopy", b_bcopy),
    BFN("_memcmp", b_memcmp),
    BFN("_bcmp", b_memcmp),
    BFN("_memchr", b_memchr),
    BFN("_memset_pattern4", b_memset_pattern4),
    BFN("_memset_pattern8", b_memset_pattern8),
    BFN("_memset_pattern16", b_memset_pattern16),
    BFN("_strlen", b_strlen),
    BFN("_strnlen", b_strnlen),
    BFN("_strcpy", b_strcpy),
    BFN("___strcpy_chk", b_strcpy),
    BFN("_stpcpy", b_stpcpy),
    BFN("_strncpy", b_strncpy),
    BFN("___strncpy_chk", b_strncpy),
    BFN("_strlcpy", b_strlcpy),
    BFN("___strlcpy_chk", b_strlcpy),
    BFN("_strlcat", b_strlcat),
    BFN("___strlcat_chk", b_strlcat),
    BFN("_strcat", b_strcat),
    BFN("___strcat_chk", b_strcat),
    BFN("_strncat", b_strncat),
    BFN("___strncat_chk", b_strncat),
    BFN("_strcmp", b_strcmp),
    BFN("_strncmp", b_strncmp),
    BFN("_strcasecmp", b_strcasecmp),
    BFN("_strncasecmp", b_strncasecmp),
    BFN("_strcoll", b_strcoll),
    BFN("_strxfrm", b_strxfrm),
    BFN("_strchr", b_strchr),
    BFN("_strrchr", b_strrchr),
    BFN("_index", b_index),
    BFN("_rindex", b_rindex),
    BFN("_strstr", b_strstr),
    BFN("_strcasestr", b_strcasestr),
    BFN("_strnstr", b_strnstr),
    BFN("_strpbrk", b_strpbrk),
    BFN("_strspn", b_strspn),
    BFN("_strcspn", b_strcspn),
    BFN("_strdup", b_strdup),
    BFN("_strndup", b_strndup),
    BFN("_strsep", b_strsep),
    BFN("_strtok", b_strtok),
    BFN("_strtok_r", b_strtok_r),
    BFN("_strerror", b_strerror),
    BFN("_strerror_r", b_strerror_r),
    BFN("_atoi", b_atoi),
    BFN("_atol", b_atoi),
    BFN("_atoll", b_atoll),
    BFN("_atof", b_atof),
    BFN("_strtol", b_strtol),
    BFN("_strtoul", b_strtoul),
    BFN("_strtoll", b_strtoll),
    BFN("_strtoull", b_strtoull),
    BFN("_strtoq", b_strtoll),
    BFN("_strtouq", b_strtoull),
    BFN("_strtoimax", b_strtoll),
    BFN("_strtoumax", b_strtoull),
    BFN("_strtod", b_strtod),
    BFN("_strtof", b_strtof),
    BFN("_abs", b_abs),
    BFN("_labs", b_abs),
    BFN("_llabs", b_llabs),
    BFN("_qsort", b_qsort),
    BFN("_qsort_r", b_qsort_r),
    BFN("_mergesort", b_mergesort),
    BFN("_heapsort", b_mergesort),
    BFN("_qsort_b", b_qsort_b),
    BFN("_psort", b_qsort),
    BFN("_psort_r", b_qsort_r),
    BFN("_psort_b", b_qsort_b),
    BFN("_heapsort_b", b_mergesort_b),
    BFN("_mergesort_b", b_mergesort_b),
    BFN("_bsearch_b", b_bsearch_b),
    BFN("_radixsort", b_radixsort),
    BFN("_sradixsort", b_sradixsort),
    BFN("_bsearch", b_bsearch),
    BFN("_rand", b_rand),
    BFN("_srand", b_srand),
    BFN("_random", b_random),
    BFN("_srandom", b_srandom),
    BFN("_arc4random", b_arc4random),
    BFN("_arc4random_uniform", b_arc4random_uniform),
    BFN("_arc4random_buf", b_arc4random_buf),
    BFN("_rand_r", b_rand_r),
    BFN("_getenv", b_getenv),
    BFN("_setenv", b_setenv),
    BFN("_unsetenv", b_unsetenv),
    BFN("_putenv", b_putenv),
    BFN("___maskrune", b_maskrune),
    BFN("___tolower", b_tolower_rune),
    BFN("___toupper", b_toupper_rune),
    BFN("_isalnum", b_isalnum),
    BFN("_isalpha", b_isalpha),
    BFN("_isblank", b_isblank),
    BFN("_iscntrl", b_iscntrl),
    BFN("_isdigit", b_isdigit),
    BFN("_isgraph", b_isgraph),
    BFN("_islower", b_islower),
    BFN("_isprint", b_isprint),
    BFN("_ispunct", b_ispunct),
    BFN("_isspace", b_isspace),
    BFN("_isupper", b_isupper),
    BFN("_isxdigit", b_isxdigit),
    BFN("_tolower", b_tolower),
    BFN("_toupper", b_toupper),
    BFN("_isascii", b_isascii),
    BFN("_toascii", b_toascii),
    BFN("_digittoint", b_digittoint),
    BFN("_wcslen", b_wcslen),
    BFN("_wmemchr", b_wmemchr),
    BFN("_wmemcmp", b_wmemcmp),
    BFN("_wmemcpy", b_wmemcpy),
    BFN("_wmemmove", b_wmemcpy),
    BFN("_wmemset", b_wmemset),
    BFN("_wcscmp", b_wcscmp),
    BFN("_wcsncmp", b_wcsncmp),
    BFN("_wcscpy", b_wcscpy),
    BFN("_wcsncpy", b_wcsncpy),
    BFN("_wcscat", b_wcscat),
    BFN("_wcschr", b_wcschr),
    BFN("_wcsrchr", b_wcsrchr),
    BFN("_wcsstr", b_wcsstr),
    BFN("_wcscoll", b_wcscoll),
    BFN("_wcsxfrm", b_wcsxfrm),
    BFN("_btowc", b_btowc),
    BFN("_wctob", b_wctob),
    BFN("_mbrtowc", b_mbrtowc),
    BFN("_wcrtomb", b_wcrtomb),
    BFN("_mbsrtowcs", b_mbsrtowcs),
    BFN("_wcsrtombs", b_wcsrtombs),
    BFN("_mbstowcs", b_mbstowcs),
    BFN("_wcstombs", b_wcstombs),
    BFN("_mbtowc", b_mbtowc),
    BFN("_wctomb", b_wctomb),
    BFN("_mbrlen", b_mbrlen),
    BFN("_mblen", b_mblen),
    BFN("_mbsinit", b_mbsinit),
    BFN("_iswctype", b_iswctype), BFN("_nextwctype", b_nextwctype),
    BFN("_wcwidth", b_wcwidth),
    BFN("_wcswidth", b_wcswidth),
    BFN("_wctype", b_wctype),
    BFN("_towlower", b_towlower),
    BFN("_towupper", b_towupper),
    BFN("_iswalpha", b_iswalpha),
    BFN("_iswdigit", b_iswdigit),
    BFN("_iswspace", b_iswspace),
    BFN("_iswupper", b_iswupper),
    BFN("_iswlower", b_iswlower),
    BFN("_iswalnum", b_iswalnum),
    BFN("_iswpunct", b_iswpunct),
    BFN("_iswprint", b_iswprint),
    BFN("_iswcntrl", b_iswcntrl),
    BFN("_iswxdigit", b_iswxdigit),
    BFN("_iswgraph", b_iswgraph),
    BFN("_strtold", b_strtold),
    BFN("_wcstol", b_wcstol),
    BFN("_wcstod", b_wcstod),
    BFN("_setlocale", b_setlocale),
    BFN("_localeconv", b_localeconv),
    BDATA("__CurrentRuneLocale", 4, init_current_rune_locale),
    BDATA("___mb_cur_max", 4, init_mb_cur_max),
};

static void init_default_rune_locale(uint32_t address)
{
    init_rune_locale(address);
}

static const struct bridge_def rune_defs[] = {
    BDATA("__DefaultRuneLocale", 3168, init_default_rune_locale),
};

const struct bridge_leaf bridge_leaves[] = {
    {b_memcpy, l_memmove}, {b_memmove, l_memmove}, {b_memset, l_memset}, {b_memcmp, l_memcmp},
    {b_memchr, l_memchr}, {b_strlen, l_strlen}, {b_strcmp, l_strcmp}, {b_tolower_rune, l_tolower_rune},
    {b_toupper_rune, l_toupper_rune}, {b_tolower, l_tolower}, {b_toupper, l_toupper}, {b_wcslen, l_wcslen},
    {b_wmemcmp, l_wmemcmp}, {b_wmemcpy, l_wmemmove},
};
const unsigned bridge_leaf_count = sizeof(bridge_leaves) / sizeof(bridge_leaves[0]);

const struct bridge_leaf bridge_low_leaves[] = {
    {b_bzero, l_bzero}, {b_bcopy, l_bcopy}, {b_strnlen, l_strnlen},
    {b_strcpy, l_strcpy}, {b_stpcpy, l_stpcpy}, {b_strncpy, l_strncpy}, {b_strlcpy, l_strlcpy}, {b_strlcat, l_strlcat},
    {b_strcat, l_strcat}, {b_strncat, l_strncat}, {b_strncmp, l_strncmp}, {b_strcasecmp, l_strcasecmp},
    {b_strncasecmp, l_strncasecmp}, {b_strchr, l_strchr}, {b_strrchr, l_strrchr}, {b_strstr, l_strstr},
    {b_maskrune, l_maskrune}, {b_isalnum, l_isalnum}, {b_isalpha, l_isalpha}, {b_isblank, l_isblank},
    {b_iscntrl, l_iscntrl}, {b_isdigit, l_isdigit}, {b_isgraph, l_isgraph}, {b_islower, l_islower},
    {b_isprint, l_isprint}, {b_ispunct, l_ispunct}, {b_isspace, l_isspace}, {b_isupper, l_isupper},
    {b_isxdigit, l_isxdigit}, {b_isascii, l_isascii}, {b_toascii, l_toascii}, {b_digittoint, l_digittoint},
    {b_wcscmp, l_wcscmp}, {b_wcsncmp, l_wcsncmp}, {b_wcschr, l_wcschr},
};
const unsigned bridge_low_leaf_count = sizeof(bridge_low_leaves) / sizeof(bridge_low_leaves[0]);

const struct bridge_coded bridge_coded[] = {
    {b_tolower_rune, BC_TOLOWER}, {b_tolower, BC_TOLOWER}, {b_toupper_rune, BC_TOUPPER}, {b_toupper, BC_TOUPPER},
    {b_strlen, BC_STRLEN}, {b_memcpy, BC_MEMCPY}, {b_memmove, BC_MEMCPY}, {b_memset, BC_MEMSET},
    {b_memcmp, BC_MEMCMP}, {b_strcmp, BC_STRCMP},
};
const unsigned bridge_coded_count = sizeof(bridge_coded) / sizeof(bridge_coded[0]);

void bridge_libc_register(void)
{
    bridge_register(rune_defs, sizeof(rune_defs) / sizeof(rune_defs[0]));
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
