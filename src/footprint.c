#include "footprint.h"
#include "gmem.h"
#include "bridge/bridge.h"
#include "loader/loader.h"

#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <malloc/malloc.h>
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>

int s32_memory_reporting;
uint8_t *gmem_kinds;
void (*s32_memory_translator)(FILE *f);
void (*s32_memory_graphics)(FILE *f);

static const double MB = 1 << 20;

void gmem_note(uint32_t address, uint32_t size, enum gkind kind)
{
    if (gmem_kinds && size) memset(gmem_kinds + (address >> 12), kind, (((uint64_t)address + size - 1) >> 12) - (address >> 12) + 1);
}

static void report_guest(FILE *f)
{
    static const char *const names[GKINDS] = {"mapped by the program", "heap, small blocks", "heap, large blocks", "images, read-only",
                                              "images, writable", "images, link information", "stacks", "files", "GL buffers", "runtime"};
    struct { uint32_t mapped, dirty, stored, clean, zero; } sum[GKINDS + 1] = {{0}};
    uint32_t host = (uint32_t)gmem_host_page(), per = host / GMEM_PAGE, count = (1u << 20) / per;
    int *state = calloc(count, sizeof(*state));
    for (uint32_t at = 0; at < count;) {
        mach_vm_size_t n = count - at < 4096 ? count - at : 4096;
        if (mach_vm_page_range_query(mach_task_self(), (uintptr_t)g2h(0) + (uint64_t)at * host, n * host, (mach_vm_address_t)(uintptr_t)(state + at), &n) || !n) break;
        at += (uint32_t)n;
    }
    static const uint64_t none[2048];
    for (uint32_t k = 0; k < count; ++k) {
        int kind = GKINDS;
        for (uint32_t p = 0; p < per && kind == GKINDS; ++p)
            if (gmem_page_prot((k * per + p) << 12) >= 0) kind = gmem_kinds[k * per + p];
        int dirty = (state[k] & VM_PAGE_QUERY_PAGE_DIRTY) != 0, stored = (state[k] & VM_PAGE_QUERY_PAGE_PAGED_OUT) != 0;
        if (kind < GKINDS) ++sum[kind].mapped;
        if (dirty) ++sum[kind].dirty;
        else if (stored) ++sum[kind].stored;
        else if (state[k] & VM_PAGE_QUERY_PAGE_PRESENT) ++sum[kind].clean;
        if (dirty && kind < GKINDS && kind != GKIND_OTHER && host == sizeof(none) && !memcmp(g2h(k * host), none, host)) ++sum[kind].zero;
    }
    free(state);
    fprintf(f, "[memory] guest                       mapped    dirty compressed clean  dirty but all zero, MB\n");
    for (int k = 0; k <= GKINDS; ++k)
        if (sum[k].mapped || sum[k].dirty || sum[k].stored)
            fprintf(f, "[memory]   %-26s %8.1f %8.1f %8.1f %8.1f %8.1f\n", k < GKINDS ? names[k] : "not mapped", sum[k].mapped * host / MB,
                    sum[k].dirty * host / MB, sum[k].stored * host / MB, sum[k].clean * host / MB, sum[k].zero * host / MB);
}

static void report_images(FILE *f)
{
    uint64_t same = 0, all = 0, shared = 0;
    for (const struct gimage *image = loader_images; image; image = image->next) {
        uint64_t image_same = 0, image_all = 0;
        for (unsigned k = 0; k < image->nsegments; ++k) {
            const struct gsegment *s = &image->segments[k];
            if (!s->filesize || !strcmp(s->name, "__PAGEZERO")) continue;
            for (uint32_t at = 0; at + GMEM_PAGE <= s->filesize; at += GMEM_PAGE) {
                image_all += GMEM_PAGE;
                if (gmem_page_prot(s->vmaddr + image->slide + at) >= 0 &&
                    !memcmp(g2h(s->vmaddr + image->slide + at), image->file + s->fileoff + at, GMEM_PAGE)) image_same += GMEM_PAGE;
            }
        }
        if (image_all > 1 << 20)
            fprintf(f, "[memory]   image %6.1f MB from the file, %6.1f still the same, slide %x, slice at %lx, %s\n", image_all / MB, image_same / MB,
                    image->slide, (unsigned long)(image->file - (const uint8_t *)image->mapping), strrchr(image->path, '/') ? strrchr(image->path, '/') + 1 : image->path);
        same += image_same;
        all += image_all;
        shared += image->shared;
    }
    fprintf(f, "[memory] images: %.1f MB from files, %.1f MB of it mapped, %.1f MB still the same\n", all / MB, shared / MB, same / MB);
}

static kern_return_t read_here(task_t task, vm_address_t address, vm_size_t size, void **out)
{
    (void)task;
    (void)size;
    *out = (void *)address;
    return KERN_SUCCESS;
}

struct tally { uint64_t count[40], bytes[40]; };

static void add_blocks(task_t task, void *context, unsigned type, vm_range_t *ranges, unsigned count)
{
    (void)task;
    (void)type;
    struct tally *t = context;
    for (unsigned k = 0; k < count; ++k) {
        int c = ranges[k].size ? 64 - __builtin_clzll(ranges[k].size) : 0;
        if (c > 39) c = 39;
        ++t->count[c];
        t->bytes[c] += ranges[k].size;
    }
}

static void report_host_heap(FILE *f)
{
    vm_address_t *zones = NULL;
    unsigned count = 0;
    if (malloc_get_all_zones(mach_task_self(), read_here, &zones, &count)) return;
    for (unsigned k = 0; k < count; ++k) {
        malloc_zone_t *zone = (malloc_zone_t *)zones[k];
        malloc_statistics_t s;
        malloc_zone_statistics(zone, &s);
        if (s.size_in_use < 256 << 10) continue;
        fprintf(f, "[memory] host heap %s: %.1f MB in %u blocks, %.1f MB reserved\n", malloc_get_zone_name(zone) ? malloc_get_zone_name(zone) : "",
                s.size_in_use / MB, s.blocks_in_use, s.size_allocated / MB);
        if (!zone->introspect || !zone->introspect->enumerator) continue;
        struct tally t = {{0}, {0}};
        zone->introspect->force_lock(zone);
        zone->introspect->enumerator(mach_task_self(), &t, MALLOC_PTR_IN_USE_RANGE_TYPE, (vm_address_t)zone, read_here, add_blocks);
        zone->introspect->force_unlock(zone);
        for (int c = 0; c < 40; ++c)
            if (t.bytes[c] >= 512 << 10) fprintf(f, "[memory]   up to %10llu bytes: %8.1f MB in %llu\n", 1ull << c, t.bytes[c] / MB, t.count[c]);
    }
}

static void report_tags(FILE *f)
{
    struct { uint64_t dirty, stored, size; } tags[256] = {{0}};
    mach_vm_address_t at = 0;
    mach_vm_size_t size = 0;
    natural_t depth = 0;
    for (;; at += size) {
        vm_region_submap_info_data_64_t info;
        mach_msg_type_number_t count = VM_REGION_SUBMAP_INFO_COUNT_64;
        if (mach_vm_region_recurse(mach_task_self(), &at, &size, &depth, (vm_region_recurse_info_t)&info, &count)) break;
        if (info.is_submap) {
            ++depth;
            size = 0;
            continue;
        }
        unsigned tag = info.user_tag & 255;
        tags[tag].dirty += (uint64_t)info.pages_dirtied * vm_page_size;
        tags[tag].stored += (uint64_t)info.pages_swapped_out * vm_page_size;
        tags[tag].size += size;
    }
    fprintf(f, "[memory] by VM tag                 dirty compressed\n");
    for (int k = 0; k < 256; ++k)
        if (tags[k].dirty + tags[k].stored >= 256 << 10)
            fprintf(f, "[memory]   tag %3d              %8.1f %8.1f\n", k, tags[k].dirty / MB, tags[k].stored / MB);
}

static void *report(void *argument)
{
    unsigned every = (unsigned)(uintptr_t)argument;
    pthread_setname_np("32silicon memory report");
    for (;;) {
        sleep(every);
        FILE *f = stderr;
        task_vm_info_data_t vm;
        mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
        if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &count) == KERN_SUCCESS)
            fprintf(f, "[memory] footprint %.1f MB, most %.1f\n", vm.phys_footprint / MB, vm.ledger_phys_footprint_peak / MB);
        report_tags(f);
        report_guest(f);
        report_images(f);
        gheap_report(f);
        if (s32_memory_translator) s32_memory_translator(f);
        report_host_heap(f);
        if (s32_memory_graphics) s32_memory_graphics(f);
        fflush(f);
    }
    return NULL;
}

void s32_memory_start(void)
{
    const char *setting = getenv("S32_MEMORY_REPORT");
    int seconds = setting ? atoi(setting) : 0;
    if (seconds <= 0 || !(gmem_kinds = calloc(1u << 20, 1))) return;
    s32_memory_reporting = 1;
    pthread_t thread;
    if (!pthread_create(&thread, NULL, report, (void *)(uintptr_t)seconds)) pthread_detach(thread);
}
