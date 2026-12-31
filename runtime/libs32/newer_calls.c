/* What compilers and headers newer than 10.6 call in a 32-bit program. */
#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

__asm__(".globl ___chkstk_darwin\n___chkstk_darwin: ret");

int __darwin_check_fd_set_overflow(int fd, const void *set, int unlimited)
{
    (void)set;
    return fd >= 0 && (unlimited || fd < 1024);
}

char *stpncpy(char *to, const char *from, size_t size)
{
    size_t length = 0;
    while (length < size && from[length]) ++length;
    memcpy(to, from, length);
    memset(to + length, 0, size - length);
    return to + length;
}

void *memmem(const void *in, size_t size, const void *what, size_t length)
{
    const char *p = in, *first = what;
    if (!length || length > size) return NULL;
    for (const char *last = p + size - length; p <= last; ++p) {
        p = memchr(p, *first, (size_t)(last - p) + 1);
        if (!p) return NULL;
        if (!memcmp(p, what, length)) return (void *)p;
    }
    return NULL;
}

typedef struct {
    double latitude, longitude;
} CLLocationCoordinate2D;

CLLocationCoordinate2D CLLocationCoordinate2DMake(double latitude, double longitude) { return (CLLocationCoordinate2D){latitude, longitude}; }

signed char CLLocationCoordinate2DIsValid(CLLocationCoordinate2D place)
{
    return place.latitude >= -90 && place.latitude <= 90 && place.longitude >= -180 && place.longitude <= 180;
}

static void check(size_t size, size_t room)
{
    if (size > room) abort();
}

void *__memccpy_chk(void *to, const void *from, int stop, size_t size, size_t room)
{
    check(size, room);
    return memccpy(to, from, stop, size);
}

char *__stpcpy_chk(char *to, const char *from, size_t room)
{
    size_t length = strlen(from);
    check(length + 1, room);
    memcpy(to, from, length + 1);
    return to + length;
}

char *__stpncpy_chk(char *to, const char *from, size_t size, size_t room)
{
    check(size, room);
    return stpncpy(to, from, size);
}

wchar_t *wcpcpy(wchar_t *to, const wchar_t *from)
{
    size_t length = wcslen(from);
    wmemcpy(to, from, length + 1);
    return to + length;
}

wchar_t *wcsdup(const wchar_t *text)
{
    size_t size = (wcslen(text) + 1) * sizeof(wchar_t);
    wchar_t *copy = malloc(size);
    return copy ? memcpy(copy, text, size) : NULL;
}

void *aligned_alloc(size_t alignment, size_t size)
{
    void *p = NULL;
    if (!alignment || (alignment & (alignment - 1)) || size % alignment) {
        errno = EINVAL;
        return NULL;
    }
    int error = posix_memalign(&p, alignment < sizeof(void *) ? sizeof(void *) : alignment, size);
    if (error) errno = error;
    return p;
}

static pthread_mutex_t atomic_lock = PTHREAD_MUTEX_INITIALIZER;

#define SIZED(size, act_8, act_other)          \
    do {                                       \
        if ((size) == 8) {                     \
            act_8;                             \
        } else {                               \
            pthread_mutex_lock(&atomic_lock);  \
            act_other;                         \
            pthread_mutex_unlock(&atomic_lock); \
        }                                      \
    } while (0)

static uint64_t swap_8(volatile uint64_t *at, uint64_t value)
{
    uint64_t old = *at, seen;
    while ((seen = __sync_val_compare_and_swap(at, old, value)) != old) old = seen;
    return old;
}

uint64_t atomic_load_8(const volatile uint64_t *at, int order) __asm__("___atomic_load_8");
uint64_t atomic_load_8(const volatile uint64_t *at, int order)
{
    (void)order;
    return __sync_val_compare_and_swap((volatile uint64_t *)at, 0, 0);
}

void atomic_store_8(volatile uint64_t *at, uint64_t value, int order) __asm__("___atomic_store_8");
void atomic_store_8(volatile uint64_t *at, uint64_t value, int order)
{
    (void)order;
    swap_8(at, value);
}

uint64_t atomic_exchange_8(volatile uint64_t *at, uint64_t value, int order) __asm__("___atomic_exchange_8");
uint64_t atomic_exchange_8(volatile uint64_t *at, uint64_t value, int order)
{
    (void)order;
    return swap_8(at, value);
}

_Bool atomic_compare_exchange_8(volatile uint64_t *at, uint64_t *expected, uint64_t value, int order, int failure)
    __asm__("___atomic_compare_exchange_8");
_Bool atomic_compare_exchange_8(volatile uint64_t *at, uint64_t *expected, uint64_t value, int order, int failure)
{
    (void)order;
    (void)failure;
    uint64_t wanted = *expected, seen = __sync_val_compare_and_swap(at, wanted, value);
    if (seen == wanted) return 1;
    *expected = seen;
    return 0;
}

#define FETCH(name, operation)                                                                        \
    uint64_t atomic_##name(volatile uint64_t *at, uint64_t value, int order) __asm__("___atomic_" #name); \
    uint64_t atomic_##name(volatile uint64_t *at, uint64_t value, int order)                          \
    {                                                                                                 \
        (void)order;                                                                                  \
        uint64_t old = *at, seen;                                                                     \
        while ((seen = __sync_val_compare_and_swap(at, old, old operation value)) != old) old = seen; \
        return old;                                                                                   \
    }
FETCH(fetch_add_8, +)
FETCH(fetch_sub_8, -)
FETCH(fetch_and_8, &)
FETCH(fetch_or_8, |)
FETCH(fetch_xor_8, ^)

void atomic_load_any(size_t size, const void *at, void *to, int order) __asm__("___atomic_load");
void atomic_load_any(size_t size, const void *at, void *to, int order)
{
    SIZED(size, { uint64_t v = atomic_load_8(at, order); memcpy(to, &v, 8); }, memcpy(to, at, size));
}

void atomic_store_any(size_t size, void *at, const void *from, int order) __asm__("___atomic_store");
void atomic_store_any(size_t size, void *at, const void *from, int order)
{
    SIZED(size, { uint64_t v; memcpy(&v, from, 8); atomic_store_8(at, v, order); }, memcpy(at, from, size));
}

void atomic_exchange_any(size_t size, void *at, const void *from, void *old, int order) __asm__("___atomic_exchange");
void atomic_exchange_any(size_t size, void *at, const void *from, void *old, int order)
{
    SIZED(size, { uint64_t v; memcpy(&v, from, 8); v = swap_8(at, v); memcpy(old, &v, 8); (void)order; },
          { memcpy(old, at, size); memcpy(at, from, size); });
}

_Bool atomic_compare_any(size_t size, void *at, void *expected, const void *value, int order, int failure)
    __asm__("___atomic_compare_exchange");
_Bool atomic_compare_any(size_t size, void *at, void *expected, const void *value, int order, int failure)
{
    _Bool same;
    SIZED(size, { uint64_t v; memcpy(&v, value, 8); same = atomic_compare_exchange_8(at, expected, v, order, failure); },
          { same = !memcmp(at, expected, size); memcpy(same ? at : expected, same ? value : at, size); });
    return same;
}

_Bool atomic_is_lock_free_any(size_t size, const volatile void *at) __asm__("___atomic_is_lock_free");
_Bool atomic_is_lock_free_any(size_t size, const volatile void *at)
{
    return (size == 1 || size == 2 || size == 4 || size == 8) && !((uintptr_t)at % (size < 4 ? size : 4));
}
