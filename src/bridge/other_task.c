#include "bridge.h"
#include "../fork_locks.h"

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <mach/thread_info.h>
#include <pthread.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* The memory of another program that runs in this runtime, as a server or debugger reaches it through its task port.
   What is where in the other process stands at CARD, which lies at the same guest address in all of them. */
enum { CARD = S32_OTHERS_WROTE - 0x20, DEBUG_KEPT = 256, REMEMBERED = 32, TABLE_PART = 4096, WRITTEN = 16 };

struct debug_kept {
    uint64_t thread;
    uint32_t values[8];
};

struct written {
    uint32_t address, size;
};

struct card {
    char name[8];
    uint64_t base, pages, debug;
    uint32_t writes, seen; /* how many times others have written here, how many of them it has dealt with, where */
    struct written written[WRITTEN];
};

static const char card_name[8] = "32sil 2";
static struct debug_kept debug_kept[DEBUG_KEPT];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    uint32_t task;
    uint64_t base;
} tasks[REMEMBERED];
static struct {
    uint32_t thread, task;
} threads[REMEMBERED];
static unsigned next_task, next_thread;

_Static_assert(CARD >= RUNTIME_DATA + 0x10 && CARD + sizeof(struct card) <= RUNTIME_DATA + 0x100, "the runtime's data begins after the card");
_Static_assert(CARD + offsetof(struct card, writes) == S32_OTHERS_WROTE, "where every return from a function looks");

void s32_show_memory(void)
{
    s32_fork_lock(&lock, 0);
    struct card card = {.base = (uintptr_t)gmem_base, .pages = (uintptr_t)gmem_page_states(), .debug = (uintptr_t)debug_kept};
    memcpy(card.name, card_name, sizeof(card.name));
    memcpy(g2h(CARD), &card, sizeof(card));
}

int s32_other_task(uint32_t task) { return task != MACH_PORT_NULL && task != mach_task_self(); }

static kern_return_t fetch(uint32_t task, uint64_t from, void *to, size_t size)
{
    mach_vm_size_t done = 0;
    kern_return_t r = mach_vm_read_overwrite(task, from, size, (mach_vm_address_t)(uintptr_t)to, &done);
    return r ? r : done == size ? KERN_SUCCESS : KERN_FAILURE;
}

static int card_at(uint32_t task, uint64_t base, struct card *card)
{
    return !fetch(task, base + CARD, card, sizeof(*card)) && !memcmp(card->name, card_name, sizeof(card_name)) && card->base == base;
}

static kern_return_t find_card(uint32_t task, struct card *card)
{
    uint64_t known = UINT64_MAX;
    s32_lock(&lock);
    for (unsigned k = 0; k < REMEMBERED; ++k)
        if (tasks[k].task == task) known = tasks[k].base;
    s32_unlock(&lock);
    if (known != UINT64_MAX && card_at(task, known, card)) return KERN_SUCCESS;
    for (uint64_t window = 0;;) {
        mach_vm_address_t address = (window << 32) + CARD;
        mach_vm_size_t size = 0;
        natural_t depth = 64;
        vm_region_submap_short_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_SHORT_INFO_COUNT_64;
        kern_return_t r = mach_vm_region_recurse(task, &address, &size, &depth, (vm_region_recurse_info_t)&info, &count);
        if (r) return r == KERN_INVALID_ADDRESS ? KERN_FAILURE : r;
        if (address <= (window << 32) + CARD && card_at(task, window << 32, card)) break;
        uint64_t next = address > (window << 32) + CARD ? (address - CARD + UINT32_MAX) >> 32 : window + 1;
        window = next > window ? next : window + 1;
    }
    s32_lock(&lock);
    unsigned slot = next_task++ % REMEMBERED;
    for (unsigned k = 0; k < REMEMBERED; ++k)
        if (tasks[k].task == task) slot = k;
    tasks[slot].task = task;
    tasks[slot].base = card->base;
    s32_unlock(&lock);
    return KERN_SUCCESS;
}

static int prot_of(uint8_t state) { return state & GMEM_PAGE_MAPPED ? state & GPROT_RWX : -1; }

/* whether all pages of the range allow what is needed */
static kern_return_t check_range(uint32_t task, const struct card *card, uint32_t address, uint32_t size, int need)
{
    uint8_t states[TABLE_PART];
    if (!size) return KERN_SUCCESS;
    if ((uint64_t)address + size > GMEM_RUNTIME_END) return KERN_INVALID_ADDRESS;
    kern_return_t result = KERN_SUCCESS;
    for (uint32_t page = address >> 12, last = (address + size - 1) >> 12; page <= last;) {
        uint32_t n = last - page + 1 < TABLE_PART ? last - page + 1 : TABLE_PART;
        kern_return_t r = fetch(task, card->pages + page, states, n);
        if (r) return r;
        for (uint32_t k = 0; k < n; ++k) {
            int prot = prot_of(states[k]);
            if (prot < 0) return page + k ? KERN_INVALID_ADDRESS : KERN_PROTECTION_FAILURE;
            if ((prot & need) != need) result = KERN_PROTECTION_FAILURE;
        }
        page += n;
    }
    return result;
}

kern_return_t s32_other_read(uint32_t task, uint32_t address, uint32_t size, void *to)
{
    struct card card;
    kern_return_t r = find_card(task, &card);
    if (!r) r = check_range(task, &card, address, size, GPROT_R);
    return r || !size ? r : fetch(task, card.base + address, to, size);
}

/* The program looks at S32_OTHERS_WROTE when a function returns to it. */
static kern_return_t tell(uint32_t task, uint64_t base, uint32_t address, uint32_t size)
{
    const struct written where = {address, size};
    const uint64_t at = base + CARD;
    struct card card;
    s32_lock(&lock);
    kern_return_t r = fetch(task, at, &card, sizeof(card));
    if (!r) r = mach_vm_write(task, at + offsetof(struct card, written) + card.writes % WRITTEN * sizeof(where), (vm_offset_t)&where, sizeof(where));
    ++card.writes;
    if (!r) r = mach_vm_write(task, at + offsetof(struct card, writes), (vm_offset_t)&card.writes, sizeof(card.writes));
    s32_unlock(&lock);
    return r;
}

void s32_forget_written_code(void)
{
    struct card *card = g2h(CARD);
    struct written written[WRITTEN];
    s32_lock(&lock);
    uint32_t now = __atomic_load_n(&card->writes, __ATOMIC_ACQUIRE), from = card->seen;
    memcpy(written, card->written, sizeof(written));
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    if (__atomic_load_n(&card->writes, __ATOMIC_ACQUIRE) - from >= WRITTEN) {
        gmem_code_written(0, STUB_BASE);
    } else {
        for (uint32_t k = from; k != now; ++k) gmem_code_written(written[k % WRITTEN].address, written[k % WRITTEN].size);
    }
    __atomic_store_n(&card->seen, now, __ATOMIC_RELEASE);
    s32_unlock(&lock);
}

static vm_prot_t host_rights(int prot)
{
    vm_prot_t rights = VM_PROT_READ | (prot & GPROT_W ? VM_PROT_WRITE : 0);
    return gmem_identity() ? rights | VM_PROT_EXECUTE : rights;
}

/* The host pages of a range can be read-only although the program may write there: its translated code is watched. */
kern_return_t s32_other_write(uint32_t task, uint32_t address, const void *from, uint32_t size)
{
    struct card card;
    kern_return_t r = find_card(task, &card);
    if (!r) r = check_range(task, &card, address, size, GPROT_W);
    if (r || !size) return r;
    uint64_t at = card.base + address, page = gmem_host_page();
    r = mach_vm_write(task, at, (vm_offset_t)(uintptr_t)from, size);
    if (r == KERN_PROTECTION_FAILURE || r == KERN_INVALID_ADDRESS) {
        r = mach_vm_protect(task, at & ~(page - 1), ((at + size + page - 1) & ~(page - 1)) - (at & ~(page - 1)), FALSE, host_rights(GPROT_RW));
        if (!r) r = mach_vm_write(task, at, (vm_offset_t)(uintptr_t)from, size);
    }
    return r ? r : tell(task, card.base, address, size);
}

kern_return_t s32_other_region(uint32_t task, uint32_t *address, uint32_t *size, int *prot)
{
    struct card card;
    kern_return_t r = find_card(task, &card);
    if (r) return r;
    uint8_t *states = malloc(1 << 20);
    uint32_t page = *address >> 12, last = GMEM_RUNTIME_END >> 12;
    r = !states ? KERN_RESOURCE_SHORTAGE : page < last ? fetch(task, card.pages, states, last) : KERN_INVALID_ADDRESS;
    if (!r) {
        while (page < last && prot_of(states[page]) < 0) ++page;
        uint32_t end = page;
        if (page == *address >> 12)
            while (page && page < last && prot_of(states[page - 1]) == prot_of(states[page])) --page;
        while (end < last && prot_of(states[end]) == prot_of(states[page])) ++end;
        if (page == last) {
            r = KERN_INVALID_ADDRESS;
        } else {
            *prot = prot_of(states[page]);
            *address = page << 12;
            *size = (end - page) << 12;
        }
    }
    free(states);
    return r;
}

/* The other process learns of it by its table of pages. Where a host page holds several of them it only ever gains rights. */
kern_return_t s32_other_protect(uint32_t task, uint32_t address, uint32_t size, int prot)
{
    struct card card;
    kern_return_t r = find_card(task, &card);
    if (!r) r = check_range(task, &card, address, size, 0);
    if (r || !size) return r;
    uint32_t first = address >> 12, n = ((address + size - 1) >> 12) - first + 1;
    uint8_t *states = malloc(n);
    r = states ? fetch(task, card.pages + first, states, n) : KERN_RESOURCE_SHORTAGE;
    for (uint32_t k = 0; !r && k < n; ++k) states[k] = (uint8_t)((states[k] & ~GPROT_RWX) | (prot & GPROT_RWX));
    if (!r) r = mach_vm_write(task, card.pages + first, (vm_offset_t)(uintptr_t)states, n);
    free(states);
    if (!r && prot && (gmem_identity() || prot & GPROT_W)) {
        uint64_t page = gmem_host_page(), at = card.base + address, start = at & ~(page - 1);
        mach_vm_protect(task, start, ((at + size + page - 1) & ~(page - 1)) - start, FALSE, host_rights(prot));
        if (prot & GPROT_W) r = tell(task, card.base, address, size);
    }
    return r;
}

/* thread is what mach_port_extract_right gave for a thread of task */
void s32_other_thread(uint32_t thread, uint32_t task)
{
    s32_lock(&lock);
    unsigned slot = next_thread++ % REMEMBERED;
    for (unsigned k = 0; k < REMEMBERED; ++k)
        if (threads[k].thread == thread) slot = k;
    threads[slot].thread = thread;
    threads[slot].task = task;
    s32_unlock(&lock);
}

static uint32_t task_of(uint32_t thread)
{
    uint32_t task = MACH_PORT_NULL;
    if (s32_signals_guest_for_port(thread)) return mach_task_self();
    s32_lock(&lock);
    for (unsigned k = 0; k < REMEMBERED; ++k)
        if (threads[k].thread == thread) task = threads[k].task;
    s32_unlock(&lock);
    return task;
}

/* The debug registers of a thread, here or in another program: kept for those who ask. */
int s32_thread_debug_state(uint32_t thread, uint32_t values[8], int set)
{
    static pthread_mutex_t kept_lock = PTHREAD_MUTEX_INITIALIZER;
    thread_identifier_info_data_t info;
    mach_msg_type_number_t count = THREAD_IDENTIFIER_INFO_COUNT;
    struct card card = {.debug = (uintptr_t)debug_kept};
    uint32_t task = task_of(thread);
    if (!task || thread_info(thread, THREAD_IDENTIFIER_INFO, (thread_info_t)&info, &count)) return -1;
    if (task != mach_task_self() && find_card(task, &card)) return -1;
    struct debug_kept *all = malloc(sizeof(debug_kept));
    pthread_mutex_lock(&kept_lock);
    int found = -1, empty = -1, r = !all || fetch(task, card.debug, all, sizeof(debug_kept)) ? -1 : 0;
    for (int k = DEBUG_KEPT - 1; !r && k >= 0; --k) {
        if (all[k].thread == info.thread_id) found = k;
        if (!all[k].thread) empty = k;
    }
    if (!r && set) {
        struct debug_kept entry = {.thread = info.thread_id};
        memcpy(entry.values, values, sizeof(entry.values));
        int k = found >= 0 ? found : empty >= 0 ? empty : (int)(info.thread_id % DEBUG_KEPT);
        if (mach_vm_write(task, card.debug + (uint64_t)k * sizeof(entry), (vm_offset_t)(uintptr_t)&entry, sizeof(entry))) r = -1;
    } else if (!r && found >= 0) {
        memcpy(values, all[found].values, sizeof(all[found].values));
    } else if (!r) {
        memset(values, 0, sizeof(all[0].values));
    }
    pthread_mutex_unlock(&kept_lock);
    free(all);
    return r;
}

/* what the processor says of a breakpoint or step the calling thread came to */
void s32_debug_status(uint32_t bits)
{
    uint64_t me = 0;
    pthread_threadid_np(NULL, &me);
    for (unsigned k = 0; k < DEBUG_KEPT; ++k)
        if (debug_kept[k].thread == me) debug_kept[k].values[6] = 0xffff0ff0u | bits;
}
