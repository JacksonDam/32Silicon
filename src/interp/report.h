/* what the translations take, for S32_MEMORY_REPORT */

#include <mach/mach_vm.h>

enum { REPORTED_THREADS = 256 };
static struct ithread *reported[REPORTED_THREADS];
static pthread_mutex_t reported_lock = PTHREAD_MUTEX_INITIALIZER;

struct reported_block {
    uint32_t start, guest, code, data;
};

static int by_start(const void *a, const void *b)
{
    const struct reported_block *x = a, *y = b;
    return x->start < y->start ? -1 : x->start > y->start;
}

static double dirty_of(const void *memory, size_t size)
{
    size_t page = (size_t)getpagesize(), count = size / page, dirty = 0;
    int state[4096];
    for (size_t at = 0; at < count;) {
        mach_vm_size_t n = count - at < 4096 ? count - at : 4096;
        if (mach_vm_page_range_query(mach_task_self(), (uintptr_t)memory + at * page, n * page, (mach_vm_address_t)(uintptr_t)state, &n) || !n) break;
        for (size_t k = 0; k < n; ++k) dirty += (state[k] & (VM_PAGE_QUERY_PAGE_DIRTY | VM_PAGE_QUERY_PAGE_PAGED_OUT)) != 0;
        at += n;
    }
    return (double)(dirty * page) / (1 << 20);
}

static void report_translator(FILE *f)
{
    const double mb = 1 << 20;
    struct reported_block *all = NULL;
    size_t count = 0;
    uint64_t guest = 0, code = 0, uops = 0, maps = 0;
    pthread_mutex_lock(&reported_lock);
    fprintf(f, "[memory] translator, dirty MB        code  micro-ops  targets  hash  records   blocks  resets\n");
    for (unsigned k = 0; k < REPORTED_THREADS; ++k) {
        struct ithread *t = reported[k];
        if (!t || !t->jit_base) continue;
        uint32_t n = __atomic_load_n(&t->njrec, __ATOMIC_ACQUIRE);
        char name[64] = "";
        pthread_getname_np(t->jit_host, name, sizeof(name));
        fprintf(f, "[memory]   thread %-20.20s %8.2f %8.2f %8.2f %8.2f %8.2f %8u %4llu\n", name, dirty_of(t->jit_base, JIT_SIZE),
                dirty_of(t->arena, (size_t)(t->arena_end - t->arena)), dirty_of(t->jjc, JJC_SIZE * sizeof(*t->jjc)),
                (double)(sizeof(*t->hash) << t->hash_bits) / mb,
                t->capjrec * sizeof(*t->jrec) / mb, n, (unsigned long long)t->gen - 1);
        struct reported_block *more = realloc(all, (count + n + 1) * sizeof(*all));
        if (!more) break;
        all = more;
        for (uint32_t i = 0; i < n; ++i) {
            const struct block *b = t->jrec[i].b;
            const struct jmap *m = b->jmap;
            if (!m) continue;
            uint32_t u = (uint32_t)(sizeof(*b) + 8 * b->nsnap + (b->spent ? JIT_KEPT : b->nuop * sizeof(struct uop)));
            uint32_t size = u + (uint32_t)(sizeof(*m) + m->n * sizeof(m->e[0]));
            uops += u;
            maps += size - u;
            all[count++] = (struct reported_block){b->start, b->len, m->len, size};
        }
    }
    pthread_mutex_unlock(&reported_lock);
    qsort(all, count, sizeof(*all), by_start);
    uint64_t twice = 0;
    for (size_t k = 0; k < count; ++k) {
        guest += all[k].guest;
        code += all[k].code;
        if (k && all[k].start == all[k - 1].start) twice += all[k].code + all[k].data;
    }
    free(all);
    fprintf(f, "[memory]   %zu blocks of %.2f MB i386 code: %.1f MB translated, %.1f MB micro-ops, %.1f MB pc maps; %.1f MB of it in a second thread too\n",
            count, guest / mb, code / mb, uops / mb, maps / mb, twice / mb);
    if (pv_pages) {
        unsigned pages = 0;
        for (unsigned k = 0; k < 1u << 20; ++k) pages += pv_pages[k] != NULL;
        fprintf(f, "[memory]   private stack slots: %.1f MB in %u pages\n", pages * 4096 / mb, pages);
    }
}

static void reported_thread(struct ithread *t, int added)
{
    if (!s32_memory_reporting) return;
    s32_memory_translator = report_translator;
    pthread_mutex_lock(&reported_lock);
    for (unsigned k = 0; k < REPORTED_THREADS; ++k) {
        if (reported[k] != (added ? NULL : t)) continue;
        reported[k] = added ? t : NULL;
        break;
    }
    pthread_mutex_unlock(&reported_lock);
}
