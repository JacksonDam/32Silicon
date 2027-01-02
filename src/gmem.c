#include "gmem.h"
#include "log.h"
#include "footprint.h"
#include "cpu/cpu.h"

#include <stdatomic.h>
#include <dispatch/dispatch.h>
#include <errno.h>
#include <os/lock.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

uint8_t *gmem_base;
uint8_t *gmem_low;
int gmem_low_state;

static int identity_mode, zero_open;
static size_t host_page;
static uint8_t pages[1u << 20] __attribute__((aligned(8)));
/* no 2^k free pages in a row start between GMEM_MMAP_LOW and here */
enum { RUN_CLASSES = 21 };
static uint32_t free_from[RUN_CLASSES];
/* heap_lock comes first, then the lock of gmem_code_hook, then map_lock */
static os_unfair_lock heap_lock = OS_UNFAIR_LOCK_INIT;
static os_unfair_lock map_lock = OS_UNFAIR_LOCK_INIT;
static int heap_check_every;

/* It is held for a few instructions, much shorter than it takes to sleep and be woken. */
static inline void take_heap_lock(void)
{
    for (unsigned k = 0; k < 100; ++k) {
        if (__builtin_expect(os_unfair_lock_trylock(&heap_lock), 1)) return;
#if defined(__arm64__)
        __asm__ volatile("isb");
#else
        __asm__ volatile("pause");
#endif
    }
    os_unfair_lock_lock(&heap_lock);
}

/* it is held in system calls, where a handler of the program must not run then */
static void lock_map(void)
{
    gthread_hold_signals();
    os_unfair_lock_lock(&map_lock);
}

static void unlock_map(void)
{
    os_unfair_lock_unlock(&map_lock);
    gthread_let_signals();
}

/* a spare page shares its host page with a block that another program may see, so nothing else goes there;
   a parked page is free to the program, but its memory is kept for the heap to use again */
enum { PAGE_MAPPED = GMEM_PAGE_MAPPED, PAGE_SPARE = 0x40, PAGE_PARKED = 0x20 };

/* Large blocks that were freed, oldest first, under map_lock. The program may map over one, so it is checked before it is
   used again. Tagging its pages takes longer than the rest of malloc and free, so that waits until something changes
   pages. Until then they have the tags of a live block, and those who ask about them, who must not wait for a lock, find
   the block in untagged. Its place there does not change. An entry has the start in the low half and the length in the
   high half, and so does pending, which spans them all. */
enum { HEAP_PARKED = 16, HEAP_PARKED_BLOCK = 4 << 20, HEAP_PARKED_BYTES = 32 << 20 };
struct parked {
    uint32_t region, total;
    int place, lent;
    unsigned since;
};
static struct parked heap_parked[HEAP_PARKED];
static unsigned heap_seconds; /* counted while a parked block has its memory */
static int heap_counting;
static unsigned heap_parked_count, untagged_places;
static uint32_t heap_parked_bytes;
static uint64_t untagged[HEAP_PARKED], pending;
/* counts the changes to pages that may lie in a live block */
static uint64_t pages_epoch;

static uint64_t extent(uint32_t start, uint32_t length)
{
    return (uint64_t)length << 32 | start;
}

static int extent_has(uint64_t extent, uint32_t address, uint64_t end)
{
    return end > (uint32_t)extent && address < (uint64_t)(uint32_t)extent + (extent >> 32);
}

static void add_untagged_locked(struct parked *block)
{
    uint32_t start = block->region, end = start + block->total;
    if (untagged_places) {
        uint32_t from = (uint32_t)pending, to = from + (uint32_t)(pending >> 32);
        if (from < start) start = from;
        if (to > end) end = to;
    }
    block->place = __builtin_ctz(~untagged_places);
    untagged_places |= 1u << block->place;
    __atomic_store_n(&untagged[block->place], extent(block->region, block->total), __ATOMIC_RELEASE);
    __atomic_store_n(&pending, extent(start, end - start), __ATOMIC_RELEASE);
}

static void drop_untagged_locked(struct parked *block)
{
    __atomic_store_n(&untagged[block->place], 0, __ATOMIC_RELEASE);
    untagged_places &= ~(1u << block->place);
    block->place = -1;
    if (!untagged_places) __atomic_store_n(&pending, 0, __ATOMIC_RELEASE);
}

static void tag_parked_locked(void)
{
    for (unsigned k = 0; untagged_places && k < heap_parked_count; ++k) {
        if (heap_parked[k].place < 0) continue;
        memset(pages + (heap_parked[k].region >> 12), PAGE_PARKED, heap_parked[k].total >> 12);
        drop_untagged_locked(&heap_parked[k]);
    }
}

static void pages_changing_locked(void)
{
    tag_parked_locked();
    ++pages_epoch;
}

static int parked_within(uint32_t address, uint64_t end)
{
    if (__builtin_expect(!extent_has(__atomic_load_n(&pending, __ATOMIC_ACQUIRE), address, end), 1)) return 0;
    for (unsigned k = 0; k < HEAP_PARKED; ++k)
        if (extent_has(__atomic_load_n(&untagged[k], __ATOMIC_ACQUIRE), address, end)) return 1;
    return 0;
}

void (*gmem_code_hold)(enum gmem_holding step);

void gmem_hold(void)
{
    take_heap_lock();
    if (gmem_code_hold) gmem_code_hold(GMEM_HOLD);
    lock_map();
}

void gmem_let_go(void)
{
    unlock_map();
    if (gmem_code_hold) gmem_code_hold(GMEM_LET_GO);
    os_unfair_lock_unlock(&heap_lock);
}

/* the locks belong to a thread of the parent */
static void gmem_after_fork(void)
{
    heap_lock = map_lock = OS_UNFAIR_LOCK_INIT;
    heap_counting = 1; /* no other threads here */
    if (gmem_code_hold) gmem_code_hold(GMEM_FORKED);
}

#if defined(__x86_64__)
#include <mach-o/getsect.h>

static int low_reservation_present(void)
{
    const struct segment_command_64 *segment = getsegbyname("__LEGACY");
    return segment && segment->vmaddr == GMEM_PAGE &&
           segment->vmaddr + segment->vmsize == UINT64_C(0x100000000);
}
#endif

static struct gmem_watch *watches; /* under heap_lock */

void gmem_unwatch(struct gmem_watch *watch)
{
    take_heap_lock();
    struct gmem_watch **at = &watches;
    while (*at && *at != watch) at = &(*at)->next;
    if (*at) *at = watch->next;
    os_unfair_lock_unlock(&heap_lock);
}

void gmem_watch(struct gmem_watch *watch, uint32_t address)
{
    gmem_unwatch(watch);
    take_heap_lock();
    *watch = (struct gmem_watch){address, 0, watches};
    watches = watch;
    os_unfair_lock_unlock(&heap_lock);
}

static void given_up(uint32_t address, uint32_t size)
{
    if (__builtin_expect(!__atomic_load_n(&watches, __ATOMIC_RELAXED), 1)) return;
    take_heap_lock();
    for (struct gmem_watch *w = watches; w; w = w->next)
        if (w->address - address < size) __atomic_store_n(&w->gone, 1, __ATOMIC_RELAXED);
    os_unfair_lock_unlock(&heap_lock);
}

static uint64_t guest_window(void)
{
    return UINT64_C(0x100000000);
}

int gmem_identity(void)
{
    return identity_mode;
}

/* 32-bit programs may run code from any page they can read, as macOS allows them to. */
static int host_prot(int prot)
{
    int result = 0;
    if (prot & GPROT_R) result |= PROT_READ | PROT_EXEC;
    if (prot & GPROT_W) result |= PROT_WRITE;
    if (prot & GPROT_X) result |= PROT_EXEC;
    return result;
}

int gmem_init(void)
{
    const char *every = getenv("S32_HEAP_CHECK");
    if (every) heap_check_every = atoi(every) > 0 ? atoi(every) : 0;
    host_page = (size_t)getpagesize();
    for (unsigned k = 0; k < RUN_CLASSES; ++k) free_from[k] = GMEM_MMAP_LOW >> 12;
    pthread_atfork(gmem_hold, gmem_let_go, gmem_after_fork);
#if defined(__x86_64__)
    if (low_reservation_present() && !getenv("S32_OFFSET_MEMORY")) {
        gmem_base = gmem_low = NULL;
        identity_mode = 1;
        if (mprotect((void *)(uintptr_t)GMEM_PAGE, (size_t)(guest_window() - GMEM_PAGE),
                     PROT_NONE) != 0) {
            s32_log_errno("gmem: protect low reservation");
            return -1;
        }
        s32_debug("gmem: identity mapping, guest window at 0x0");
        return 0;
    }
#endif
    size_t size = GMEM_GUARD_BELOW + (size_t)guest_window() + GMEM_GUARD_ABOVE;
    /* 4 GB aligned, so the low half of a host pointer into the window is the guest address */
    uint8_t *window = mmap(NULL, size + (size_t)guest_window(), PROT_NONE, MAP_ANON | MAP_PRIVATE, S32_VM(S32_VM_GUEST), 0);
    if (window == MAP_FAILED) {
        s32_log_errno("gmem: reserve 4 GiB guest window");
        return -1;
    }
    size_t skip = (size_t)(0u - (uint32_t)((uintptr_t)window + GMEM_GUARD_BELOW));
    if (skip) munmap(window, skip);
    window += skip;
    munmap(window + size, (size_t)guest_window() - skip);
    gmem_base = gmem_low = window + GMEM_GUARD_BELOW;
    identity_mode = 0;
    s32_debug("gmem: offset mapping, guest window at %p", window);
    return 0;
}

static int range_ok(uint32_t address, uint32_t size)
{
    if (size == 0 || (address & (GMEM_PAGE - 1)) || (size & (GMEM_PAGE - 1))) return 0;
    if ((uint64_t)address + size > guest_window()) return 0;
    return address >= GMEM_PAGE || zero_open;
}

/* for a program linked without a page zero */
int gmem_open_zero(void)
{
    zero_open = !identity_mode;
    return zero_open;
}

static int claim_locked(uint32_t address, uint32_t size, int over_spare);

static int free_locked(uint32_t address, uint32_t size)
{
    for (uint32_t page = address >> 12; page < (uint32_t)(((uint64_t)address + size) >> 12); ++page) {
        if (pages[page] & ~PAGE_PARKED) return 0;
    }
    return 1;
}

int gmem_is_free(uint32_t address, uint32_t size)
{
    size = (size + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    if (!range_ok(address & ~(uint32_t)(GMEM_PAGE - 1), size)) return 0;
    lock_map();
    tag_parked_locked();
    int result = free_locked(address, size);
    unlock_map();
    return result;
}

/* the rest of a host page, which nothing uses though it belongs to what is mapped before it */
int gmem_is_unused(uint32_t address, uint32_t size)
{
    size = (size + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    if (!range_ok(address & ~(uint32_t)(GMEM_PAGE - 1), size)) return 0;
    lock_map();
    int result = claim_locked(address, size, 1);
    unlock_map();
    return result;
}

int gmem_is_mapped(uint32_t address, uint32_t size)
{
    uint64_t end = (uint64_t)address + (size ? size : 1);
    if (end > guest_window() || parked_within(address, end)) return 0;
    for (uint64_t page = address >> 12; page < ((end + GMEM_PAGE - 1) >> 12); ++page) {
        if (!(__atomic_load_n(&pages[page], __ATOMIC_RELAXED) & 7)) return 0;
    }
    return 1;
}

int gmem_page_prot(uint32_t address)
{
    if (parked_within(address, (uint64_t)address + 1)) return -1;
    uint8_t state = pages[address >> 12];
    return state & PAGE_MAPPED ? (state & 7) : -1;
}

uint64_t gmem_mapped_size(void)
{
    uint32_t count = 0;
    lock_map();
    tag_parked_locked();
    for (uint32_t page = 0; page < sizeof(pages); ++page) count += (pages[page] & PAGE_MAPPED) != 0;
    unlock_map();
    return (uint64_t)count * GMEM_PAGE;
}

static unsigned refused;
static uint32_t refused_size;
static uint64_t refused_at;

static void note_refused_locked(uint32_t size)
{
    ++refused;
    refused_size = size;
    refused_at = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
}

void gmem_look(struct gmem_space *space)
{
    uint64_t run = 0;
    *space = (struct gmem_space){.refused = refused, .refused_size = refused_size, .refused_at = refused_at};
    for (uint32_t page = 0; page < sizeof(pages); ++page) {
        int mapped = pages[page] & PAGE_MAPPED, open = !(pages[page] & ~PAGE_PARKED) && page < GMEM_STACK_TOP >> 12;
        run = open ? run + GMEM_PAGE : 0;
        if (run > space->largest) space->largest = run;
        if (open) space->free += GMEM_PAGE;
        else if (mapped && pages[page] & GPROT_RWX) space->used += GMEM_PAGE;
        else space->reserved += GMEM_PAGE;
    }
}

const uint8_t *gmem_page_states(void) { return pages; }

int gmem_page_writable(uint32_t address)
{
    return (pages[address >> 12] & (GPROT_W | PAGE_PARKED)) != 0;
}

static uint32_t guest_per_host(void)
{
    uint32_t n = (uint32_t)(host_page / GMEM_PAGE);
    return n ? n : 1;
}

static int host_page_used(uint32_t host)
{
    uint32_t n = guest_per_host();
    for (uint32_t page = host * n; page < (host + 1) * n; ++page) {
        if (page < (1u << 20) && (pages[page] & (PAGE_MAPPED | PAGE_PARKED))) return 1;
    }
    return 0;
}

static void zero_within(uint32_t host, uint32_t address, uint32_t size)
{
    uint64_t low = (uint64_t)host * guest_per_host() * GMEM_PAGE, high = low + (uint64_t)guest_per_host() * GMEM_PAGE;
    uint64_t start = address > low ? address : low, end = (uint64_t)address + size < high ? (uint64_t)address + size : high;
    if (start < end) memset(g2h((uint32_t)start), 0, (size_t)(end - start));
}

int gmem_enforced;

static int host_page_prot(uint32_t host)
{
    uint32_t n = guest_per_host();
    int prot = 0;
    for (uint32_t page = host * n; page < (host + 1) * n; ++page) prot |= pages[page];
    if (!host && gmem_low_state == GMEM_LOW_CLOSED) return PROT_NONE;
    if (!prot || (prot & (GPROT_W | PAGE_PARKED))) return PROT_READ | PROT_WRITE;
    return prot & 7 ? PROT_READ : PROT_NONE;
}

static void enforce_locked(uint32_t address, uint32_t size)
{
    uint32_t n = guest_per_host(), host = (address >> 12) / n;
    uint32_t end = (uint32_t)((((uint64_t)address + size - 1) >> 12) / n) + 1;
    while (host < end) {
        if (!host_page_used(host)) {
            ++host;
            continue;
        }
        uint32_t first = host;
        int prot = host_page_prot(host);
        while (++host < end && host_page_used(host) && host_page_prot(host) == prot) {}
        mprotect(gmem_base + (uint64_t)first * host_page, (size_t)(host - first) * host_page, prot);
    }
}

void gmem_enforce(void)
{
    lock_map();
    if (!gmem_enforced && !identity_mode) {
        uint32_t n = guest_per_host(), count = (1u << 20) / n;
        for (uint32_t host = 0; host < count; ++host) {
            if (!host_page_used(host) || host_page_prot(host) == (PROT_READ | PROT_WRITE)) continue;
            uint32_t first = host;
            while (host + 1 < count && host_page_used(host + 1) && host_page_prot(host + 1) != (PROT_READ | PROT_WRITE)) ++host;
            enforce_locked(first * n << 12, (host - first + 1) * n << 12);
        }
        __atomic_store_n(&gmem_enforced, 1, __ATOMIC_RELEASE);
    }
    unlock_map();
}

static void open_low_locked(void)
{
    if (gmem_low_state != GMEM_LOW_CLOSED) return;
    gmem_low = gmem_base;
    __atomic_store_n(&gmem_low_state, GMEM_LOW_REOPENED, __ATOMIC_RELEASE);
    enforce_locked(GMEM_PAGE, GMEM_LOW - GMEM_PAGE);
}

void gmem_close_low(void)
{
    static int tried;
    lock_map();
    int fits = gmem_enforced && !identity_mode && host_page == GMEM_LOW && !tried && !pages[0];
    for (uint32_t page = 1; page < GMEM_LOW / GMEM_PAGE; ++page) fits = fits && pages[page] && !(pages[page] & GPROT_W);
    uint8_t *copy = fits ? calloc(1, GMEM_LOW + GMEM_PAGE) : NULL;
    if (copy) {
        tried = 1;
        memcpy(copy, gmem_base, GMEM_LOW + (pages[GMEM_LOW / GMEM_PAGE] ? GMEM_PAGE : 0));
        gmem_low = copy;
        __atomic_store_n(&gmem_low_state, GMEM_LOW_CLOSED, __ATOMIC_RELEASE);
        enforce_locked(GMEM_PAGE, GMEM_LOW - GMEM_PAGE);
    }
    unlock_map();
}

void gmem_open_low(void)
{
    lock_map();
    open_low_locked();
    unlock_map();
}

int gmem_host_writable(uint32_t address)
{
    return mprotect((void *)((uintptr_t)g2h(address) & ~(uintptr_t)(host_page - 1)), host_page, PROT_READ | PROT_WRITE);
}

static int host_commit(uint32_t address, uint32_t size, int prot)
{
    if (identity_mode) {
        void *target = (void *)(uintptr_t)address;
        void *result = mmap(target, size, host_prot(prot),
                            MAP_ANON | MAP_PRIVATE | MAP_FIXED, S32_VM(S32_VM_GUEST), 0);
        return result == target ? 0 : -1;
    }
    uintptr_t start = (uintptr_t)g2h(address) & ~(uintptr_t)(host_page - 1);
    uintptr_t end = ((uintptr_t)g2h(address) + size + host_page - 1) & ~(uintptr_t)(host_page - 1);
    if (mprotect((void *)start, end - start, PROT_READ | PROT_WRITE) != 0) return -1;
    uint32_t first = (address >> 12) / guest_per_host();
    uint32_t last = (uint32_t)((((uint64_t)address + size - 1) >> 12) / guest_per_host());
    for (uint32_t host = first; host <= last; ++host) {
        if (host_page_used(host)) zero_within(host, address, size);
    }
    return 0;
}

static void host_blank_run(uint32_t first, uint32_t end)
{
    if (first >= end) return;
    void *target = (void *)((uintptr_t)gmem_base + (uint64_t)first * host_page);
    mmap(target, (size_t)(end - first) * host_page, PROT_NONE, MAP_ANON | MAP_PRIVATE | MAP_FIXED, S32_VM(S32_VM_GUEST), 0);
}

static void host_release(uint32_t address, uint32_t size)
{
    if (identity_mode) {
        mmap((void *)(uintptr_t)address, size, PROT_NONE,
             MAP_ANON | MAP_PRIVATE | MAP_FIXED, S32_VM(S32_VM_GUEST), 0);
        return;
    }
    uint32_t first = (address >> 12) / guest_per_host();
    uint32_t last = (uint32_t)((((uint64_t)address + size - 1) >> 12) / guest_per_host());
    uint32_t run = first;
    for (uint32_t host = first; host <= last; ++host) {
        if (!host_page_used(host)) continue;
        host_blank_run(run, host);
        if (gmem_enforced) gmem_host_writable(host * (uint32_t)host_page);
        zero_within(host, address, size);
        if (gmem_enforced) enforce_locked(host * (uint32_t)host_page, 1);
        run = host + 1;
    }
    host_blank_run(run, last + 1);
}

static int has_zero_byte(uint64_t word)
{
    return ((word - UINT64_C(0x0101010101010101)) & ~word & UINT64_C(0x8080808080808080)) != 0;
}

static void pages_freed(uint32_t first, uint32_t count)
{
    const uint32_t low = GMEM_MMAP_LOW >> 12;
    if (first + count <= low) return;
    for (unsigned k = 0; k < RUN_CLASSES; ++k) {
        uint32_t from = first > low + (1u << k) ? first - (1u << k) + 1 : low;
        if (from < free_from[k]) free_from[k] = from;
    }
}

static uint32_t skip_mapped(uint32_t page, uint32_t end)
{
    while (page < end && pages[page]) {
        uint64_t word;
        if (!(page & 7) && page + 8 <= end && (memcpy(&word, pages + page, 8), !has_zero_byte(word))) page += 8;
        else ++page;
    }
    return page;
}

static uint32_t skip_free(uint32_t page, uint32_t end)
{
    while (page < end && !pages[page]) {
        uint64_t word;
        if (!(page & 7) && page + 8 <= end && (memcpy(&word, pages + page, 8), !word)) page += 8;
        else ++page;
    }
    return page;
}

/* the lowest place */
static uint32_t search_locked(uint32_t size, uint32_t align, uint32_t low, uint32_t high)
{
    uint32_t count = size >> 12, step = align >> 12, page = low >> 12, end = high >> 12;
    unsigned class = 31 - (unsigned)__builtin_clz(count);
    uint32_t *from = low == GMEM_MMAP_LOW ? &free_from[class] : NULL;
    if (from) page = *from < end ? *from : end;
    for (;;) {
        page = skip_mapped(page, end);
        uint64_t start = ((uint64_t)page + step - 1) & ~(uint64_t)(step - 1);
        uint32_t stop = skip_free(page, start + count < end ? (uint32_t)(start + count) : end);
        if (from && (stop - page >= 1u << class || stop == end)) {
            *from = page;
            from = NULL;
        }
        if (start + count <= stop) return (uint32_t)start << 12;
        if (stop == end) return 0;
        page = stop;
    }
}

static uint32_t search_down_locked(uint32_t size, uint32_t low, uint32_t high)
{
    uint32_t count = size >> 12, run = 0;
    for (uint32_t page = high >> 12; page-- > low >> 12;) {
        run = pages[page] ? 0 : run + 1;
        if (run == count) return page << 12;
    }
    return 0;
}

static int release_parked_locked(uint32_t first, uint32_t end)
{
    int released = 0;
    for (uint32_t page = first; page < end; ++page) {
        if (pages[page] != PAGE_PARKED) continue;
        uint32_t run = page;
        while (page < end && pages[page] == PAGE_PARKED) pages[page++] = 0;
        pages_freed(run, page - run);
        host_release(run << 12, (page - run) << 12);
        released = 1;
    }
    return released;
}

static int release_all_parked_locked(void)
{
    tag_parked_locked();
    return release_parked_locked(0, 1u << 20);
}

static int pages_all(uint32_t first, uint32_t count, uint8_t state)
{
    uint8_t other = 0;
    for (uint32_t k = 0; k < count; ++k) other |= pages[first + k] ^ state;
    return !other;
}

static uint32_t map_locked(uint32_t address, uint32_t size, int prot)
{
    if (address < GMEM_LOW) open_low_locked();
    if (host_commit(address, size, prot) != 0) return 0;
    memset(pages + (address >> 12), PAGE_MAPPED | (prot & 7), size >> 12);
    if (gmem_kinds) gmem_note(address, size, GKIND_OTHER);
    if (gmem_enforced && !(prot & GPROT_W)) enforce_locked(address, size);
    return address;
}

/* for fresh, writable memory that nobody uses yet */
void gmem_retag(uint32_t address, uint32_t size, int tag)
{
    uintptr_t from = ((uintptr_t)g2h(address) + host_page - 1) & ~(uintptr_t)(host_page - 1);
    uintptr_t to = ((uintptr_t)g2h(address) + size) & ~(uintptr_t)(host_page - 1);
    int prot = identity_mode ? host_prot(GPROT_RW) : PROT_READ | PROT_WRITE;
    if (from < to) mmap((void *)from, to - from, prot, MAP_ANON | MAP_PRIVATE | MAP_FIXED, S32_VM(tag), 0);
}

static void drop_spare(uint32_t host)
{
    uint32_t n = guest_per_host();
    if (host_page_used(host)) return;
    memset(pages + host * n, 0, n);
    pages_freed(host * n, n);
}

static void unmap_locked(uint32_t address, uint32_t size)
{
    if (address < GMEM_LOW) open_low_locked();
    uint32_t first = address >> 12, end = (uint32_t)(((uint64_t)address + size) >> 12);
    for (uint32_t page = first; page < end;) {
        if (!pages[page]) {
            ++page;
            continue;
        }
        uint32_t run = page;
        while (run < end && pages[run]) ++run;
        memset(pages + page, 0, run - page);
        pages_freed(page, run - page);
        drop_spare(page / guest_per_host());
        drop_spare((run - 1) / guest_per_host());
        host_release(page << 12, (run - page) << 12);
        page = run;
    }
}

void (*gmem_code_hook)(uint32_t address, uint32_t size, int written);
void (*gmem_share_hook)(void);
void (*gmem_faults_hook)(void);

uint32_t gmem_map(uint32_t address, uint32_t size, int prot, int fixed)
{
    size = (size + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    if (!size) return 0;
    if (fixed) given_up(address, size);
    if (fixed && gmem_code_hook) gmem_code_hook(address, size, 0);
    lock_map();
    uint32_t result = 0;
    if (fixed) {
        pages_changing_locked();
        if (range_ok(address, size)) {
            /* in one step, or another thread is given the range in between */
            unmap_locked(address, size);
            result = map_locked(address, size, prot);
        }
    } else {
        if (address) tag_parked_locked();
        if (address && range_ok(address & ~(uint32_t)(GMEM_PAGE - 1), size) &&
            free_locked(address & ~(uint32_t)(GMEM_PAGE - 1), size)) {
            result = map_locked(address & ~(uint32_t)(GMEM_PAGE - 1), size, prot);
        }
        if (!result) {
            /* host pages of its own, so that later protections hold */
            uint32_t own = gmem_enforced && size >= host_page ? (uint32_t)host_page : 0, found;
            do {
                found = own ? search_locked(size, own, GMEM_MMAP_LOW, GMEM_STACK_TOP) : 0;
                if (!found) found = search_locked(size, GMEM_PAGE, GMEM_MMAP_LOW, GMEM_STACK_TOP);
                if (!found) found = search_locked(size, GMEM_PAGE, 0x00100000, GMEM_MMAP_LOW);
            } while (!found && release_all_parked_locked());
            if (found) result = map_locked(found, size, prot);
            else note_refused_locked(size);
        }
    }
    unlock_map();
    if (result && !fixed && gmem_code_hook) gmem_code_hook(result, size, 0);
    return result;
}

static int claim_locked(uint32_t address, uint32_t size, int over_spare)
{
    tag_parked_locked();
    for (uint32_t page = address >> 12; page < (uint32_t)(((uint64_t)address + size) >> 12); ++page)
        if (pages[page] & ~(PAGE_PARKED | (over_spare ? PAGE_SPARE : 0))) return 0;
    return 1;
}

int gmem_claim(uint32_t address, uint32_t size, int prot, int over_spare)
{
    size = (size + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    if (!range_ok(address, size)) return -1;
    lock_map();
    int open = claim_locked(address, size, over_spare);
    unlock_map();
    if (!open) return 1;
    if (gmem_code_hook) gmem_code_hook(address, size, 0);
    lock_map();
    open = claim_locked(address, size, over_spare);
    if (open) {
        pages_changing_locked();
        unmap_locked(address, size);
        if (map_locked(address, size, prot) != address) open = 0;
    }
    unlock_map();
    return !open;
}

uint32_t gmem_map_top_down(uint32_t size, uint32_t below, int prot)
{
    size = (size + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    lock_map();
    uint32_t found;
    do found = search_down_locked(size, GMEM_MMAP_LOW, below);
    while (!found && release_all_parked_locked());
    uint32_t result = found ? map_locked(found, size, prot) : 0;
    if (!found) note_refused_locked(size);
    unlock_map();
    if (result && gmem_code_hook) gmem_code_hook(result, size, 0);
    return result;
}

void gmem_spare(uint32_t address, uint32_t size)
{
    if (!size || identity_mode || !range_ok(address, size)) return;
    given_up(address, size);
    lock_map();
    pages_changing_locked();
    memset(pages + (address >> 12), PAGE_SPARE, size >> 12);
    unlock_map();
}

int gmem_unmap(uint32_t address, uint32_t size)
{
    size = (size + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    if (!range_ok(address, size)) {
        errno = EINVAL;
        return -1;
    }
    given_up(address, size);
    if (gmem_code_hook) gmem_code_hook(address, size, 0);
    lock_map();
    pages_changing_locked();
    unmap_locked(address, size);
    unlock_map();
    return 0;
}

size_t gmem_host_page(void)
{
    return host_page;
}

uint32_t gmem_reserve(uint32_t address, uint32_t size, uint32_t align, int prot, int fixed)
{
    if (align < GMEM_PAGE) align = GMEM_PAGE;
    size = (uint32_t)(((uint64_t)size + align - 1) & ~(uint64_t)(align - 1));
    if (!size) return 0;
    if (fixed) given_up(address, size);
    if (fixed && gmem_code_hook) gmem_code_hook(address, size, 0);
    lock_map();
    uint32_t result = 0;
    if (fixed) {
        pages_changing_locked();
        if (!(address & (align - 1)) && range_ok(address, size)) result = address;
    } else {
        if (address) tag_parked_locked();
        if (address && !(address & (align - 1)) && range_ok(address, size) && free_locked(address, size)) {
            result = address;
        }
        do {
            if (!result) result = search_locked(size, align, GMEM_MMAP_LOW, GMEM_STACK_TOP);
            if (!result) result = search_locked(size, align, 0x00100000, GMEM_MMAP_LOW);
        } while (!result && release_all_parked_locked());
        if (!result) note_refused_locked(size);
    }
    if (result) memset(pages + (result >> 12), PAGE_MAPPED | (prot & 7), size >> 12);
    if (result && gmem_kinds) gmem_note(result, size, GKIND_OTHER);
    unlock_map();
    if (result && !fixed && gmem_code_hook) gmem_code_hook(result, size, 0);
    return result;
}

void gmem_forget(uint32_t address, uint32_t size)
{
    size = (size + GMEM_PAGE - 1) & ~(uint32_t)(GMEM_PAGE - 1);
    if (!range_ok(address, size)) return;
    given_up(address, size);
    if (gmem_code_hook) gmem_code_hook(address, size, 0);
    lock_map();
    pages_changing_locked();
    memset(pages + (address >> 12), 0, size >> 12);
    pages_freed(address >> 12, size >> 12);
    unlock_map();
}

int gmem_protect(uint32_t address, uint32_t size, int prot)
{
    uint32_t start = address & ~(uint32_t)(GMEM_PAGE - 1);
    size = (uint32_t)(((uint64_t)address + size + GMEM_PAGE - 1) & ~(uint64_t)(GMEM_PAGE - 1)) - start;
    if (!range_ok(start, size)) {
        errno = EINVAL;
        return -1;
    }
    if ((prot & GPROT_W) && gmem_code_hook) gmem_code_hook(start, size, 1);
    lock_map();
    pages_changing_locked();
    for (uint32_t page = start >> 12; page < (start + size) >> 12; ++page) {
        if (!(pages[page] & PAGE_MAPPED)) {
            unlock_map();
            errno = ENOMEM;
            return -1;
        }
    }
    if (start < GMEM_LOW && (prot & GPROT_W)) open_low_locked();
    if (identity_mode && mprotect((void *)(uintptr_t)start, size, host_prot(prot)) != 0) {
        unlock_map();
        return -1;
    }
    memset(pages + (start >> 12), PAGE_MAPPED | (prot & 7), size >> 12);
    if (gmem_enforced) enforce_locked(start, size);
    unlock_map();
    return 0;
}

void gmem_code_written(uint32_t address, uint32_t size)
{
    if (gmem_code_hook) gmem_code_hook(address, size, 1);
#ifdef __x86_64__
    /* Rosetta translates code again only when the process itself writes to its page */
    const uint8_t some = size >> 31 ? GPROT_X : PAGE_MAPPED;
    for (uint32_t page = address >> 12; size && page <= (uint32_t)(((uint64_t)address + size - 1) >> 12); ++page) {
        uint8_t *at = g2h(page << 12);
        if (!(pages[page] & some)) continue;
        lock_map();
        if (pages[page] & some && !mprotect(at, GMEM_PAGE, PROT_READ | PROT_WRITE | PROT_EXEC)) {
            __asm__ volatile("lock orb $0, %0" : "+m"(*at));
            mprotect(at, GMEM_PAGE, host_prot(pages[page]));
        }
        unlock_map();
    }
#endif
}

void gmem_keep_near(const void *to, size_t n)
{
    enum { PIECE = 1 << 10, PIECES = 32, LINE = 128 };
    static __thread uint32_t turn;
    turn = turn * 1103515245u + 12345u;
    for (size_t at = (turn >> 27) * PIECE; at + PIECE <= n; at += PIECES * PIECE)
        for (size_t k = 0; k < PIECE; k += LINE) __builtin_prefetch((const uint8_t *)to + at + k, 1, 2);
}

void gmem_dump(void)
{
    uint32_t page = 1;
    while (page < (1u << 20)) {
        if (!pages[page]) {
            ++page;
            continue;
        }
        uint32_t start = page;
        uint8_t state = pages[page];
        while (page < (1u << 20) && pages[page] == state) ++page;
        fprintf(stderr, "  %08x-%08x %c%c%c\n", start << 12, page << 12,
                state & GPROT_R ? 'r' : '-', state & GPROT_W ? 'w' : '-',
                state & GPROT_X ? 'x' : '-');
    }
}

/* Behind a large block HEAP_TAIL bytes stay mapped, which its capacity leaves out. Programs read a little past the end of
   their blocks and nobody notices, because on a Mac more memory follows. */
enum {
    HEAP_HEADER = 16,
    HEAP_ARENA = 0x00400000,
    HEAP_LARGE = 0x10000,
    HEAP_TAIL = GMEM_PAGE,
    /* Portal shows some pixels from behind a block, so the top byte, their opacity, is 0. */
    HEAP_LIVE = 0x0033324c,
    HEAP_FREE = 0x00333246,
    HEAP_CLASSES = 64,
    HEAP_TINY = 496,
    HEAP_SMALL = 127 * 1024,
};

struct heap_header {
    uint32_t capacity;
    uint32_t magic;
    uint32_t requested;
    uint32_t offset;
};

/* in front of the header where a large block has the room, which is whenever it starts a page */
struct heap_large_header {
    uint64_t epoch, unused;
    struct heap_header header;
};

static uint32_t heap_free_lists[HEAP_CLASSES];
static uint32_t heap_cursor;
static uint32_t heap_limit;

/* small blocks count under heap_lock, blocks with a mapping of their own under map_lock */
struct heap_tally {
    uint64_t blocks, bytes, reserved;
};
static struct heap_tally heap_small, heap_large;
static uint64_t heap_peak_bytes;

uint32_t gmalloc_good_size(uint32_t size)
{
    if (size <= HEAP_TINY) return size ? (size + 15) & ~15u : 16;
    uint32_t quantum = size <= HEAP_SMALL ? 512 : GMEM_PAGE;
    return size > 0xfffff000u ? size : (size + quantum - 1) & ~(quantum - 1);
}

static unsigned heap_class(uint32_t good, uint32_t *capacity)
{
    if (good <= HEAP_TINY) {
        *capacity = good;
        return good / 16 - 1;
    }
    unsigned cls = HEAP_TINY / 16;
    for (uint32_t step = 512, cap = 512; ; ++cls, cap += step) {
        if (cap == step * 8) step *= 2;
        if (cap >= good) {
            *capacity = cap;
            return cls;
        }
    }
}

static void heap_count_locked(struct heap_tally *tally, uint32_t good)
{
    ++tally->blocks;
    __atomic_store_n(&tally->bytes, tally->bytes + good, __ATOMIC_RELAXED);
    uint64_t live = __atomic_load_n(&heap_small.bytes, __ATOMIC_RELAXED) + __atomic_load_n(&heap_large.bytes, __ATOMIC_RELAXED);
    uint64_t peak = __atomic_load_n(&heap_peak_bytes, __ATOMIC_RELAXED);
    while (live > peak && !__atomic_compare_exchange_n(&heap_peak_bytes, &peak, live, 1, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {}
}

static void heap_uncount_locked(struct heap_tally *tally, uint32_t good)
{
    --tally->blocks;
    __atomic_store_n(&tally->bytes, tally->bytes - good, __ATOMIC_RELAXED);
}

void gheap_statistics(uint32_t out[4])
{
    take_heap_lock();
    struct heap_tally small = heap_small;
    os_unfair_lock_unlock(&heap_lock);
    lock_map();
    struct heap_tally large = heap_large;
    unlock_map();
    out[0] = (uint32_t)(small.blocks + large.blocks);
    out[1] = (uint32_t)(small.bytes + large.bytes);
    out[2] = (uint32_t)__atomic_load_n(&heap_peak_bytes, __ATOMIC_RELAXED);
    out[3] = (uint32_t)(small.reserved + large.reserved);
}

static struct heap_header *heap_header_of(uint32_t pointer)
{
    return (struct heap_header *)g2h(pointer - HEAP_HEADER);
}

static struct heap_large_header *large_header(struct heap_header *header)
{
    return (struct heap_large_header *)((uint8_t *)header - offsetof(struct heap_large_header, header));
}

static uint32_t heap_arenas[1024];
static unsigned heap_arena_count;

static void heap_arena_added(uint32_t arena)
{
    if (heap_arena_count < 1024) heap_arenas[heap_arena_count++] = arena;
    if (gmem_kinds) gmem_note(arena, HEAP_ARENA, GKIND_HEAP);
}

void (*gheap_name_hook)(char *out, size_t size, uint32_t address);
void (*gheap_damage_hook)(const char *what);

static const char *heap_name(char out[256], uint32_t address)
{
    snprintf(out, 256, "?");
    if (gheap_name_hook) gheap_name_hook(out, 256, address);
    return out;
}

static int heap_readable(uint32_t address)
{
    return address >= GMEM_PAGE && (pages[address >> 12] & (PAGE_MAPPED | GPROT_R)) == (PAGE_MAPPED | GPROT_R);
}

static int heap_waits(uint32_t pointer, uint32_t capacity)
{
    if (!pointer) return 1;
    if ((pointer & 15) || pointer < HEAP_HEADER || !heap_readable(pointer - HEAP_HEADER) || !heap_readable(pointer)) return 0;
    const struct heap_header *header = heap_header_of(pointer);
    return header->magic == HEAP_FREE && header->capacity == capacity;
}

struct heap_damage {
    uint32_t block, capacity, found, expected, before, before_size;
    int header;
};

/* the link of a freed small block is in its first word, where programs write by mistake, and again in its header */
static uint32_t heap_next_locked(uint32_t pointer, uint32_t capacity, struct heap_damage *damage)
{
    const struct heap_header *header = heap_header_of(pointer);
    uint32_t next = gr32(pointer), kept = header->offset;
    if (__builtin_expect(next == kept && header->magic == HEAP_FREE, 1)) return next;
    *damage = (struct heap_damage){.block = pointer, .capacity = capacity, .found = next, .expected = kept, .header = header->magic != HEAP_FREE};
    return heap_waits(kept, capacity) ? kept : heap_waits(next, capacity) ? next : 0;
}

static void heap_tell(const struct heap_damage *d, char *out, size_t size)
{
    char name[256];
    if (d->header)
        snprintf(out, size, "the program wrote over the heap in front of the block at 0x%08x: 0x%08x (%s), behind the block of %u bytes at 0x%08x",
                 d->block, d->found, heap_name(name, d->found), d->before_size, d->before);
    else
        snprintf(out, size, "the program wrote 0x%08x (%s) into the freed block of %u bytes at 0x%08x", d->found, heap_name(name, d->found),
                 d->capacity, d->block);
}

static int heap_look_locked(struct heap_damage *d)
{
    for (unsigned k = 0; k < heap_arena_count; ++k) {
        uint32_t at = heap_arenas[k], end = heap_limit == at + HEAP_ARENA ? heap_cursor : at + HEAP_ARENA, before = 0;
        while (at + HEAP_HEADER < end && heap_readable(at)) {
            const struct heap_header *h = g2h(at);
            uint32_t capacity = 0;
            if (h->capacity && h->capacity <= HEAP_LARGE) heap_class(h->capacity, &capacity);
            if ((h->magic != HEAP_LIVE && h->magic != HEAP_FREE) || capacity != h->capacity) {
                /* the rest of an arena too small for the block that was wanted */
                if (!h->magic && !h->capacity && heap_limit != heap_arenas[k] + HEAP_ARENA) break;
                *d = (struct heap_damage){.block = at + HEAP_HEADER, .found = h->magic == HEAP_LIVE || h->magic == HEAP_FREE ? h->capacity : h->magic,
                                          .before = before, .before_size = before ? heap_header_of(before)->requested : 0, .header = 1};
                return 0;
            }
            before = at + HEAP_HEADER;
            at = before + capacity;
        }
    }
    for (unsigned cls = 0; cls < HEAP_CLASSES; ++cls) {
        uint32_t most = 1u << 28;
        for (uint32_t at = heap_free_lists[cls]; at && most--;) {
            if (!heap_readable(at) || !heap_readable(at - HEAP_HEADER)) break;
            d->block = 0;
            at = heap_next_locked(at, heap_header_of(at)->capacity, d);
            if (d->block) return 0;
        }
    }
    return 1;
}

/* A block that another thread is just being given has no header yet, so damage has to be there still a moment later.
   After a crash the lock may never come free. */
int gheap_check(char *out, size_t size)
{
    struct heap_damage damage = {0}, first = {0};
    for (int look = 0; look < 3; ++look) {
        if (look) usleep(200);
        for (int wait = 0; !os_unfair_lock_trylock(&heap_lock); ++wait) {
            if (wait == 500) return 1;
            usleep(200);
        }
        int fine = heap_look_locked(&damage);
        os_unfair_lock_unlock(&heap_lock);
        if (fine) return 1;
        if (!look) first = damage;
        else if (first.block != damage.block || first.found != damage.found) return 1;
    }
    heap_tell(&damage, out, size);
    return 0;
}

__attribute__((noinline)) static void heap_check_call(void)
{
    static int calls;
    char what[600];
    int every = __atomic_load_n(&heap_check_every, __ATOMIC_RELAXED);
    if (!every || __atomic_add_fetch(&calls, 1, __ATOMIC_RELAXED) % every || gheap_check(what, sizeof(what))) return;
    if (!__atomic_exchange_n(&heap_check_every, 0, __ATOMIC_RELAXED)) return;
    s32_warn("%s", what);
    if (gheap_damage_hook) gheap_damage_hook(what);
}

static void heap_damaged(const struct heap_damage *damage)
{
    static int told;
    char what[600];
    if (__atomic_fetch_add(&told, 1, __ATOMIC_RELAXED) >= 8) return;
    heap_tell(damage, what, sizeof(what));
    s32_warn("%s", what);
}

/* how much of the arenas lies in whole host pages without a live block */
void gheap_report(FILE *f)
{
    static uint64_t live[HEAP_CLASSES], asked[HEAP_CLASSES], dead[HEAP_CLASSES];
    static uint32_t capacities[HEAP_CLASSES];
    uint64_t live_bytes = 0, dead_bytes = 0, headers = 0, wasted = 0, whole = 0, whole_block = 0, tail = 0;
    memset(live, 0, sizeof(live));
    memset(asked, 0, sizeof(asked));
    memset(dead, 0, sizeof(dead));
    take_heap_lock();
    for (unsigned k = 0; k < heap_arena_count; ++k) {
        uint32_t at = heap_arenas[k], end = at + HEAP_ARENA, gap = at;
        int current_arena = heap_limit == end;
        if (current_arena) {
            tail += end - heap_cursor;
            end = heap_cursor;
        }
        uint32_t mask = (uint32_t)host_page - 1;
        while (at + HEAP_HEADER < end) {
            const struct heap_header *h = g2h(at);
            if (h->magic != HEAP_LIVE && h->magic != HEAP_FREE) break;
            uint32_t capacity, next;
            unsigned cls = heap_class(h->capacity, &capacity);
            next = at + HEAP_HEADER + capacity;
            capacities[cls] = capacity;
            headers += HEAP_HEADER;
            if (h->magic == HEAP_LIVE) {
                ++live[cls];
                asked[cls] += h->requested;
                live_bytes += capacity;
                wasted += capacity - h->requested;
                uint32_t from = (gap + mask) & ~mask, to = at & ~mask;
                if (to > from) whole += to - from;
                gap = next;
            } else {
                ++dead[cls];
                dead_bytes += capacity;
                uint32_t from = (at + HEAP_HEADER + 4 + mask) & ~mask, to = next & ~mask;
                if (to > from) whole_block += to - from;
            }
            at = next;
        }
        uint32_t from = (gap + mask) & ~mask, to = at & ~mask;
        if (to > from) whole += to - from;
    }
    unsigned arenas = heap_arena_count;
    os_unfair_lock_unlock(&heap_lock);
    lock_map();
    struct heap_tally large = heap_large;
    uint32_t parked = heap_parked_bytes;
    unlock_map();
    const double mb = 1 << 20;
    fprintf(f, "[memory] guest heap: %u arenas of 4 MB, live %.1f MB (%.1f not asked for), free %.1f, headers %.1f, never used %.1f\n", arenas,
            live_bytes / mb, wasted / mb, dead_bytes / mb, headers / mb, tail / mb);
    fprintf(f, "[memory]   whole free host pages: %.1f MB, inside single free blocks %.1f MB\n", whole / mb, whole_block / mb);
    fprintf(f, "[memory]   large: %llu blocks, %.1f MB, parked %.1f MB\n", large.blocks, large.reserved / mb, parked / mb);
    for (unsigned k = 0; k < HEAP_CLASSES; ++k)
        if ((live[k] + dead[k]) * (uint64_t)capacities[k] >= 1 << 20)
            fprintf(f, "[memory]   blocks of %6u: %8llu live %7.1f MB (asked for %7.1f), %8llu free %7.1f MB\n", capacities[k], live[k],
                    live[k] * capacities[k] / mb, asked[k] / mb, dead[k], dead[k] * capacities[k] / mb);
}

static uint32_t heap_carve_locked(uint32_t total)
{
    if (heap_cursor + total > heap_limit || heap_cursor == 0) {
        uint32_t arena = gmem_map(0, HEAP_ARENA, GPROT_RW, 0);
        if (!arena) return 0;
        gmem_retag(arena, HEAP_ARENA, S32_VM_GUEST_HEAP);
        heap_arena_added(arena);
        heap_small.reserved += HEAP_ARENA;
        heap_cursor = arena;
        heap_limit = arena + HEAP_ARENA;
    }
    uint32_t block = heap_cursor;
    heap_cursor += total;
    return block;
}

static struct parked heap_take_parked_locked(unsigned k)
{
    struct parked taken = heap_parked[k];
    heap_parked_bytes -= taken.total;
    for (--heap_parked_count; k < heap_parked_count; ++k) heap_parked[k] = heap_parked[k + 1];
    return taken;
}

static void heap_lend(const struct parked *block, int advice)
{
    uintptr_t from = ((uintptr_t)g2h(block->region) + host_page - 1) & ~(uintptr_t)(host_page - 1);
    uintptr_t to = ((uintptr_t)g2h(block->region) + block->total) & ~(uintptr_t)(host_page - 1);
    if (from < to) madvise((void *)from, to - from, advice);
}

/* What a program frees and asks for again in every frame keeps its memory. From what nobody asked for in a second or two
   the system may take it, though it can still be read, as on a Mac. */
static void heap_lend_old(void *unused)
{
    (void)unused;
    int more = 0;
    lock_map();
    ++heap_seconds;
    for (unsigned k = 0; k < heap_parked_count; ++k) {
        struct parked *block = &heap_parked[k];
        if (block->lent) continue;
        if (heap_seconds - block->since > 1 && (block->place >= 0 || pages_all(block->region >> 12, block->total >> 12, PAGE_PARKED))) {
            heap_lend(block, MADV_FREE_REUSABLE);
            block->lent = 1;
        } else {
            more |= heap_seconds - block->since <= 1;
        }
    }
    heap_counting = more;
    unlock_map();
    if (more) dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, heap_lend_old);
}

static uint32_t large_pointer(uint32_t region, size_t alignment)
{
    return (uint32_t)(((uint64_t)region + HEAP_HEADER + alignment - 1) & ~(uint64_t)(alignment - 1));
}

static uint32_t heap_reuse_locked(uint32_t good, size_t alignment, uint32_t *total)
{
    for (;;) {
        uint32_t least = UINT32_MAX;
        unsigned best = HEAP_PARKED;
        for (unsigned k = heap_parked_count; k-- > 0 && least != *total;) {
            uint32_t has = heap_parked[k].total;
            if (has >= least || has - *total / 4 > *total) continue;
            if (large_pointer(heap_parked[k].region, alignment) + (uint64_t)good + HEAP_TAIL > (uint64_t)heap_parked[k].region + has) continue;
            best = k;
            least = has;
        }
        if (best == HEAP_PARKED) return 0;
        struct parked block = heap_take_parked_locked(best);
        uint32_t first = block.region >> 12, count = block.total >> 12;
        if (block.place >= 0) {
            drop_untagged_locked(&block);
        } else {
            if (!pages_all(first, count, PAGE_PARKED)) {
                release_parked_locked(first, first + count);
                continue;
            }
            memset(pages + first, PAGE_MAPPED | GPROT_RW, count);
        }
        if (block.lent) heap_lend(&block, MADV_FREE_REUSE);
        *total = block.total;
        return block.region;
    }
}

static int heap_park_locked(uint32_t region, uint32_t total, int unchanged)
{
    if (total > HEAP_PARKED_BLOCK || !(unchanged || pages_all(region >> 12, total >> 12, PAGE_MAPPED | GPROT_RW))) return 0;
    while (heap_parked_count == HEAP_PARKED || heap_parked_bytes + total > HEAP_PARKED_BYTES) {
        tag_parked_locked();
        struct parked old = heap_take_parked_locked(0);
        release_parked_locked(old.region >> 12, (old.region + old.total) >> 12);
    }
    struct parked *block = &heap_parked[heap_parked_count++];
    *block = (struct parked){region, total, -1, 0, heap_seconds};
    add_untagged_locked(block);
    heap_parked_bytes += total;
    if (!heap_counting) {
        heap_counting = 1;
        dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC), dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, heap_lend_old);
    }
    return 1;
}

/* HEAP_WIPE empties a block that was used before, from filled on, HEAP_CLEAR a fresh one as well. HEAP_AS_IS leaves a
   used block of more than HEAP_SMALL bytes as it was. */
enum heap_content { HEAP_WIPE, HEAP_CLEAR, HEAP_AS_IS };

static uint32_t heap_alloc(size_t size, size_t alignment, enum heap_content content, uint32_t filled)
{
    if (size > 0xf0000000u) return 0;
    uint32_t good = gmalloc_good_size((uint32_t)size);
    if (__builtin_expect(heap_check_every, 0)) heap_check_call();
    if (alignment <= 16 && good + HEAP_HEADER <= HEAP_LARGE) {
        struct heap_damage damage = {0};
        uint32_t capacity;
        unsigned cls = heap_class(good, &capacity);
        take_heap_lock();
        uint32_t pointer = heap_free_lists[cls];
        int reused = pointer != 0;
        if (pointer) {
            heap_free_lists[cls] = heap_next_locked(pointer, capacity, &damage);
        } else {
            uint32_t block = heap_carve_locked(capacity + HEAP_HEADER);
            pointer = block ? block + HEAP_HEADER : 0;
        }
        if (pointer) heap_count_locked(&heap_small, good);
        os_unfair_lock_unlock(&heap_lock);
        if (!pointer) return 0;
        if (__builtin_expect(damage.block != 0, 0)) heap_damaged(&damage);
        if (reused) memset(g2h(pointer + filled), 0, capacity - filled);
        else if (content == HEAP_CLEAR) memset(g2h(pointer), 0, size);
        struct heap_header *header = heap_header_of(pointer);
        header->capacity = capacity;
        header->magic = HEAP_LIVE;
        header->requested = (uint32_t)size;
        header->offset = 0;
        return pointer;
    }
    if (alignment < 16) alignment = 16;
    if (size > HEAP_SMALL && alignment < GMEM_PAGE) alignment = GMEM_PAGE;
    uint64_t total = (uint64_t)good + (alignment > HEAP_HEADER ? alignment : HEAP_HEADER) + HEAP_TAIL;
    total = (total + GMEM_PAGE - 1) & ~(uint64_t)(GMEM_PAGE - 1);
    if (total > 0xf0000000u) return 0;
    uint32_t whole = (uint32_t)total, region = 0;
    uint64_t epoch;
    lock_map();
    if (whole <= HEAP_PARKED_BLOCK) region = heap_reuse_locked(good, alignment, &whole);
    int reused = region != 0;
    if (reused) {
        heap_large.reserved += whole;
        heap_count_locked(&heap_large, good);
    }
    epoch = pages_epoch;
    unlock_map();
    if (!reused) {
        region = gmem_map(0, whole, GPROT_RW, 0);
        if (!region) return 0;
        if (gmem_kinds) gmem_note(region, whole, GKIND_LARGE);
        lock_map();
        heap_large.reserved += whole;
        heap_count_locked(&heap_large, good);
        unlock_map();
    }
    uint32_t pointer = large_pointer(region, alignment), capacity = region + whole - HEAP_TAIL - pointer;
    if (reused && (content != HEAP_AS_IS || size <= HEAP_SMALL)) {
        size_t rest = capacity - filled;
        g_keep_near(g2h(pointer + filled), rest);
        memset(g2h(pointer + filled), 0, rest);
    }
    struct heap_header *header = heap_header_of(pointer);
    header->capacity = capacity;
    header->magic = HEAP_LIVE;
    header->requested = (uint32_t)size;
    header->offset = pointer - region;
    if (header->offset >= sizeof(struct heap_large_header)) large_header(header)->epoch = epoch;
    return pointer;
}

uint32_t gmalloc(size_t size)
{
    return heap_alloc(size, 16, HEAP_WIPE, 0);
}

uint32_t gmalloc_as_is(size_t size)
{
    return heap_alloc(size, 16, HEAP_AS_IS, 0);
}

static uint32_t heap_aligned(size_t alignment, size_t size, enum heap_content content)
{
    if (alignment & (alignment - 1)) return 0;
    if (alignment > 16 && size <= HEAP_TINY && size + alignment - 1 > HEAP_TINY) size = HEAP_TINY + 1;
    if (alignment > 16 && size <= HEAP_SMALL && size + alignment - 1 > HEAP_SMALL) size = HEAP_SMALL + 1;
    return heap_alloc(size, alignment, content, 0);
}

uint32_t gmemalign(size_t alignment, size_t size)
{
    return heap_aligned(alignment, size, HEAP_WIPE);
}

uint32_t gmemalign_as_is(size_t alignment, size_t size)
{
    return heap_aligned(alignment, size, HEAP_AS_IS);
}

uint32_t gcalloc(size_t count, size_t size)
{
    if (size && count > SIZE_MAX / size) return 0;
    return heap_alloc(count * size, 16, HEAP_CLEAR, 0);
}

static int heap_valid(uint32_t pointer)
{
    if (pointer < GMEM_PAGE + HEAP_HEADER || (pointer & 15)) return 0;
    if (!(pages[(pointer - HEAP_HEADER) >> 12] & PAGE_MAPPED)) return 0;
    return heap_header_of(pointer)->magic == HEAP_LIVE;
}

void gfree(uint32_t pointer)
{
    if (!pointer) return;
    if (!heap_valid(pointer)) {
        static _Atomic uint32_t before;
        char name[256];
        if (atomic_exchange(&before, pointer) == pointer) return;
        s32_warn("free of a pointer the guest heap does not own: 0x%08x (%s)", pointer, heap_name(name, pointer));
        return;
    }
    if (__builtin_expect(heap_check_every, 0)) heap_check_call();
    struct heap_header *header = heap_header_of(pointer);
    uint32_t good = gmalloc_good_size(header->requested);
    given_up(pointer, header->capacity);
    if (header->offset) {
        uint32_t region = pointer - header->offset;
        uint32_t total = header->offset + header->capacity + HEAP_TAIL;
        header->magic = HEAP_FREE;
        lock_map();
        heap_large.reserved -= total;
        heap_uncount_locked(&heap_large, good);
        int unchanged = header->offset >= sizeof(struct heap_large_header) && large_header(header)->epoch == pages_epoch;
        int parked = heap_park_locked(region, total, unchanged);
        unlock_map();
        if (!parked) gmem_unmap(region, total);
        return;
    }
    uint32_t capacity;
    unsigned cls = heap_class(header->capacity, &capacity);
    header->magic = HEAP_FREE;
    take_heap_lock();
    heap_uncount_locked(&heap_small, good);
    header->offset = heap_free_lists[cls];
    gw32(pointer, heap_free_lists[cls]);
    heap_free_lists[cls] = pointer;
    os_unfair_lock_unlock(&heap_lock);
}

size_t gmalloc_size(uint32_t pointer)
{
    if (!pointer || !heap_valid(pointer)) return 0;
    return gmalloc_good_size(heap_header_of(pointer)->requested);
}

static uint32_t heap_resize(uint32_t pointer, size_t size, enum heap_content content)
{
    if (!pointer) return heap_alloc(size, 16, content, 0);
    if (!heap_valid(pointer)) {
        char name[256];
        s32_warn("realloc of a pointer the guest heap does not own: 0x%08x (%s)", pointer, heap_name(name, pointer));
        return 0;
    }
    struct heap_header *header = heap_header_of(pointer);
    if (size <= header->capacity && gmalloc_good_size((uint32_t)size) <= header->capacity) {
        if (size < header->requested) memset(g2h(pointer + (uint32_t)size), 0, header->requested - size);
        struct heap_tally *tally = header->offset ? &heap_large : &heap_small;
        uint32_t before = gmalloc_good_size(header->requested);
        /* before the lock: the program may have protected this page, and its fault handler needs the lock */
        header->requested = (uint32_t)size;
        if (header->offset) lock_map();
        else take_heap_lock();
        heap_uncount_locked(tally, before);
        heap_count_locked(tally, gmalloc_good_size((uint32_t)size));
        if (header->offset) unlock_map();
        else os_unfair_lock_unlock(&heap_lock);
        return pointer;
    }
    size_t held = gmalloc_good_size(header->requested), copy = held < size ? held : size;
    uint32_t moved = heap_alloc(size, 16, content, (uint32_t)copy);
    if (!moved) return 0;
    memcpy(g2h(moved), g2h(pointer), copy);
    gfree(pointer);
    return moved;
}

uint32_t grealloc(uint32_t pointer, size_t size)
{
    return heap_resize(pointer, size, HEAP_WIPE);
}

uint32_t grealloc_as_is(uint32_t pointer, size_t size)
{
    return heap_resize(pointer, size, HEAP_AS_IS);
}

uint32_t gmemdup(const void *bytes, size_t size)
{
    uint32_t pointer = gmalloc(size);
    if (pointer) memcpy(g2h(pointer), bytes, size);
    return pointer;
}

uint32_t gstrdup(const char *string)
{
    if (!string) return 0;
    return gmemdup(string, strlen(string) + 1);
}
