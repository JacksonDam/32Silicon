#ifndef S32_GMEM_H
#define S32_GMEM_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern uint8_t *gmem_base, *gmem_low;

enum { GMEM_LOW = 0x4000 };

#define GPROT_NONE 0
#define GPROT_R 1
#define GPROT_W 2
#define GPROT_X 4
#define GPROT_RW (GPROT_R | GPROT_W)
#define GPROT_RWX (GPROT_R | GPROT_W | GPROT_X)

enum {
    GMEM_PAGE = 0x1000,
    GMEM_MMAP_LOW = 0x10000000u,
    GMEM_STACK_TOP = 0xf0000000u,
    GMEM_PROGRAM_END = 0xf8000000u, /* above it are the handles and the runtime's memory */
    GMEM_RUNTIME_BASE = 0xff000000u,
    GMEM_TOP_PART = 0xffc00000u, /* free again: mach_override puts its jumps from here to the end */
    GMEM_RUNTIME_END = 0xffff0000u,
};

/* inaccessible host memory around the offset-mapped window: translated code may address base + index * 8 +
   displacement, the index signed, without wrapping it to 32 bits */
#define GMEM_GUARD_BELOW UINT64_C(0x402000000)
#define GMEM_GUARD_ABOVE UINT64_C(0x402000000)

int gmem_init(void);
int gmem_identity(void);
int gmem_open_zero(void);

static inline void *g2h(uint32_t address)
{
    return (void *)((uintptr_t)gmem_base + address);
}

static inline void *gp(uint32_t address)
{
    return address ? (void *)((uintptr_t)gmem_base + address) : NULL;
}

/* where the host reads the program's code, which below GMEM_LOW shares a host page with page zero */
static inline const uint8_t *g2code(uint32_t address)
{
    return (address < GMEM_LOW ? gmem_low : gmem_base) + address;
}

static inline uint32_t h2g(const void *pointer)
{
    return pointer ? (uint32_t)((uintptr_t)pointer - (uintptr_t)gmem_base) : 0;
}

static inline int h_in_guest(const void *pointer)
{
    uintptr_t p = (uintptr_t)pointer;
    uintptr_t b = (uintptr_t)gmem_base;
    return p >= b && p - b < UINT64_C(0x100000000);
}

uint32_t gmem_map(uint32_t address, uint32_t size, int prot, int fixed);
/* like a fixed gmem_map, but only where nothing is: 0, 1 if something is there, -1 if no memory can be there */
int gmem_claim(uint32_t address, uint32_t size, int prot, int over_spare);
uint32_t gmem_map_top_down(uint32_t size, uint32_t below, int prot);
int gmem_unmap(uint32_t address, uint32_t size);
void gmem_retag(uint32_t address, uint32_t size, int tag);
uint32_t gmem_reserve(uint32_t address, uint32_t size, uint32_t align, int prot, int fixed);
void gmem_forget(uint32_t address, uint32_t size);
/* keeps those pages out of use for as long as anything else is mapped on their host page */
void gmem_spare(uint32_t address, uint32_t size);
size_t gmem_host_page(void);
int gmem_protect(uint32_t address, uint32_t size, int prot);
/* From gmem_enforce on, a host page is as accessible as the most accessible of its guest pages. Until then every mapped
   page can be read and written. */
extern int gmem_enforced;
void gmem_enforce(void);
int gmem_host_writable(uint32_t address);

/* Closing the first host page makes null accesses fault; opening it again is for good. */
enum { GMEM_LOW_CLOSED = 1, GMEM_LOW_REOPENED };
extern int gmem_low_state;
void gmem_close_low(void);
void gmem_open_low(void);
extern void (*gmem_code_hook)(uint32_t address, uint32_t size, int written);
/* another process has written there */
void gmem_code_written(uint32_t address, uint32_t size);
/* called before another process, the kernel, or a thread of the runtime that runs no guest code can see guest memory
   change as it changes, or change it while the program looks */
extern void (*gmem_share_hook)(void);
/* called when the program starts to handle memory faults itself */
extern void (*gmem_faults_hook)(void);
int gmem_is_free(uint32_t address, uint32_t size);
int gmem_is_unused(uint32_t address, uint32_t size);
/* These two never wait for a lock, so they work beside a thread that was stopped anywhere. */
int gmem_is_mapped(uint32_t address, uint32_t size);
int gmem_page_prot(uint32_t address);
uint64_t gmem_mapped_size(void);
/* How the 4 GB are used: reserved is what the program may not access. refused counts the times nothing was free that is
   large enough. Waits for no lock either. */
struct gmem_space {
    uint64_t used, reserved, free, largest;
    unsigned refused;
    uint32_t refused_size;
    uint64_t refused_at;
};
void gmem_look(struct gmem_space *space);
/* A program without a page zero can have memory at 0, which looks like the failure of gmem_map. */
static inline int gmem_map_failed(uint32_t result, uint32_t address, int fixed)
{
    return !result && !(fixed && !address && gmem_page_prot(0) >= 0);
}
/* one byte for each page of the program's memory: its rights and GMEM_PAGE_MAPPED */
enum { GMEM_PAGE_MAPPED = 0x80 };
const uint8_t *gmem_page_states(void);
/* also true of a freed block's pages, which the heap may hand out again at any time */
int gmem_page_writable(uint32_t address);
void gmem_dump(void);
/* Between the two no other thread is inside the heap or a change of the mappings, so none is stopped there, and a forked
   child finds both in order. gmem_code_hold does the same for what gmem_code_hook changes. */
void gmem_hold(void);
void gmem_let_go(void);
enum gmem_holding { GMEM_HOLD, GMEM_LET_GO, GMEM_FORKED };
extern void (*gmem_code_hold)(enum gmem_holding step);

/* Guest memory as x86 orders it: loads in order, stores in order, and loads before later stores. arm64 needs acquire
   loads and release stores for that, which may be misaligned within 16 bytes (FEAT_LSE2). */
#if defined(__aarch64__)
#define G_ORDERED(bits) \
    static inline uint##bits##_t g_load##bits(const void *p) \
    { \
        uint##bits##_t v; \
        if (__builtin_expect(((uintptr_t)p & 15) + sizeof(v) <= 16, 1)) \
            return __atomic_load_n((const uint##bits##_t *)p, __ATOMIC_ACQUIRE); \
        memcpy(&v, p, sizeof(v)); \
        __atomic_thread_fence(__ATOMIC_ACQUIRE); \
        return v; \
    } \
    static inline void g_store##bits(void *p, uint##bits##_t v) \
    { \
        if (__builtin_expect(((uintptr_t)p & 15) + sizeof(v) <= 16, 1)) { \
            __atomic_store_n((uint##bits##_t *)p, v, __ATOMIC_RELEASE); \
            return; \
        } \
        __atomic_thread_fence(__ATOMIC_RELEASE); \
        memcpy(p, &v, sizeof(v)); \
    }
#else
#define G_ORDERED(bits) \
    static inline uint##bits##_t g_load##bits(const void *p) { uint##bits##_t v; memcpy(&v, p, sizeof(v)); return v; } \
    static inline void g_store##bits(void *p, uint##bits##_t v) { memcpy(p, &v, sizeof(v)); }
#endif
G_ORDERED(8)
G_ORDERED(16)
G_ORDERED(32)
G_ORDERED(64)
#undef G_ORDERED

static inline uint8_t gr8(uint32_t a) { return g_load8(g2h(a)); }
static inline uint16_t gr16(uint32_t a) { return g_load16(g2h(a)); }
static inline uint32_t gr32(uint32_t a) { return g_load32(g2h(a)); }
static inline uint64_t gr64(uint32_t a) { return g_load64(g2h(a)); }
static inline void gw8(uint32_t a, uint8_t v) { g_store8(g2h(a), v); }
static inline void gw16(uint32_t a, uint16_t v) { g_store16(g2h(a), v); }
static inline void gw32(uint32_t a, uint32_t v) { g_store32(g2h(a), v); }
static inline void gw64(uint32_t a, uint64_t v) { g_store64(g2h(a), v); }

/* From 32 KB on the host's memset and memmove write past the caches, and a block that is written over and over never gets
   into the L2 cache, where that is almost twice as fast. Asking for another small part of it each time brings it there. */
enum { G_STREAM_FIRST = 32 << 10, G_STREAM_LAST = 1 << 20 };
void gmem_keep_near(const void *to, size_t n);
static inline void g_keep_near(const void *to, size_t n)
{
    if (n - G_STREAM_FIRST <= G_STREAM_LAST - G_STREAM_FIRST) gmem_keep_near(to, n);
}

uint32_t gmalloc(size_t size);
uint32_t gcalloc(size_t count, size_t size);
uint32_t grealloc(uint32_t pointer, size_t size);
void gfree(uint32_t pointer);
size_t gmalloc_size(uint32_t pointer);
/* Memory of the program that the host writes to later: gone is set when the block or the mapping with this address in it is
   given up, also when another one takes its place. */
struct gmem_watch {
    uint32_t address;
    int gone;
    struct gmem_watch *next;
};
void gmem_watch(struct gmem_watch *watch, uint32_t address);
void gmem_unwatch(struct gmem_watch *watch);
/* The same for the program's own calls, when it was built for a macOS that hands freed large blocks out as they are. */
uint32_t gmalloc_as_is(size_t size);
uint32_t gmemalign_as_is(size_t alignment, size_t size);
uint32_t grealloc_as_is(uint32_t pointer, size_t size);
uint32_t gmalloc_good_size(uint32_t size);
void gheap_statistics(uint32_t out[4]);
/* 0 and what is wrong when the program wrote where no block of its is */
int gheap_check(char *out, size_t size);
extern void (*gheap_name_hook)(char *out, size_t size, uint32_t address);
extern void (*gheap_damage_hook)(const char *what);
uint32_t gmemalign(size_t alignment, size_t size);
uint32_t gstrdup(const char *string);
uint32_t gmemdup(const void *bytes, size_t size);

#endif
