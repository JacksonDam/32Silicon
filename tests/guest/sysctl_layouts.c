// sdk: 10.6
// Values of sysctl whose layout or content differs between the program and the system it runs on.
#include <cpuid.h>
#include <errno.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <unistd.h>

static int by_mib(const char *name, void *out, size_t *size)
{
    int mib[CTL_MAXNAME];
    size_t length = CTL_MAXNAME;
    if (sysctlnametomib(name, mib, &length)) return -1;
    return sysctl(mib, (u_int)length, out, size, NULL, 0);
}

static void both(const char *name)
{
    int a = -1, b = -2;
    size_t na = sizeof(a), nb = sizeof(b), room = 0;
    int r = sysctlbyname(name, &a, &na, NULL, 0), q = by_mib(name, &b, &nb), s = sysctlbyname(name, NULL, &room, NULL, 0);
    printf("%s: %d %d, %d, size %d %d, by number the same %d\n", name, r, q, a, (int)na, s ? -1 : (int)room, a == b && na == nb);
}

int main(int argc, char **argv)
{
    struct loadavg load;
    size_t size = sizeof(load);
    int r = sysctlbyname("vm.loadavg", &load, &size, NULL, 0);
    double now[3] = {0}, first = load.fscale ? (double)load.ldavg[0] / (double)load.fscale : -1;
    getloadavg(now, 3);
    printf("vm.loadavg: %d, size %d, scale %ld, like getloadavg %d\n", r, (int)size, load.fscale, first > now[0] - 1 && first < now[0] + 1);
    struct loadavg again;
    int mib[4] = {CTL_VM, VM_LOADAVG};
    size = sizeof(again);
    r = sysctl(mib, 2, &again, &size, NULL, 0);
    printf("by number: %d, size %d, scale %ld\n", r, (int)size, again.fscale);
    const char *times[] = {"kern.boottime", "kern.sleeptime", "kern.waketime"};
    for (int k = 0; k < 3; ++k) {
        struct timeval tv[2] = {{-1, -1}, {-1, -1}};
        size = sizeof(tv);
        r = sysctlbyname(times[k], tv, &size, NULL, 0);
        printf("%s: %d, size %d, sensible %d\n", times[k], r, (int)size, tv[0].tv_sec >= 0 && tv[0].tv_usec >= 0 && tv[0].tv_usec < 1000000);
    }
    struct xsw_usage swap;
    size = sizeof(swap);
    r = sysctlbyname("vm.swapusage", &swap, &size, NULL, 0);
    printf("vm.swapusage: %d, size %d, page %u, adds up %d\n", r, (int)size, swap.xsu_pagesize,
           swap.xsu_total == swap.xsu_avail + swap.xsu_used);

    both("hw.pagesize");
    both("vm.pagesize");
    both("hw.cputype");
    both("hw.optional.sse4_1");
    both("hw.optional.supplementalsse3");
    both("machdep.cpu.model");
    both("sysctl.proc_cputype");
    both("sysctl.proc_native");
    errno = 0;
    int none[CTL_MAXNAME];
    size = CTL_MAXNAME;
    r = sysctlnametomib("hw.no_such_name", none, &size);
    printf("unknown name: %d %s\n", r, errno == ENOENT ? "ENOENT" : strerror(errno));

    uint32_t bits[2] = {0, 0}, eax, ebx, ecx = 0, edx = 0;
    size = sizeof(bits);
    r = sysctlbyname("machdep.cpu.feature_bits", bits, &size, NULL, 0);
    __cpuid(1, eax, ebx, ecx, edx);
    printf("feature bits: %d, size %d, like cpuid %d\n", r, (int)size, bits[0] == edx && bits[1] == ecx);
    size = sizeof(bits);
    r = sysctlbyname("machdep.cpu.extfeature_bits", bits, &size, NULL, 0);
    __cpuid(0x80000001, eax, ebx, ecx, edx);
    printf("extended feature bits: %d, size %d, like cpuid %d\n", r, (int)size, bits[0] == edx && bits[1] == ecx);

    uint64_t frequency = 0;
    size = sizeof(frequency);
    r = sysctlbyname("machdep.tsc.frequency", &frequency, &size, NULL, 0);
    struct timeval start, end;
    uint32_t low, high;
    gettimeofday(&start, NULL);
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    uint64_t from = (uint64_t)high << 32 | low;
    usleep(200000);
    gettimeofday(&end, NULL);
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    double seconds = (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_usec - start.tv_usec) / 1e6;
    double ticks = (double)(((uint64_t)high << 32 | low) - from) / seconds;
    printf("machdep.tsc.frequency: %d, size %d, what rdtsc counts %d\n", r, (int)size,
           ticks > (double)frequency * 0.9 && ticks < (double)frequency * 1.1);

    uint32_t top = 0, here = (uint32_t)(uintptr_t)&top;
    size = sizeof(top);
    r = sysctlbyname("kern.usrstack", &top, &size, NULL, 0);
    printf("kern.usrstack: %d, size %d, above this frame %d\n", r, (int)size, top > here && top - here < (8u << 20));

    size_t room = 0;
    mib[0] = CTL_KERN;
    mib[1] = KERN_PROCARGS2;
    mib[2] = getpid();
    r = sysctl(mib, 3, NULL, &room, NULL, 0);
    printf("arguments: %d, some %d\n", r, room > 0);
    room = 1 << 20;
    char *text = calloc(1, room), *p = text + 4, *end_of_text;
    r = sysctl(mib, 3, text, &room, NULL, 0);
    end_of_text = text + room;
    int count = *(int *)(void *)text;
    const char *name = strrchr(p, '/');
    printf("arguments: %d, count %d, program %s\n", r, count == argc, name && !strncmp(name + 1, "sysctl_layouts", 14) ? "right" : p);
    p += strlen(p);
    while (p < end_of_text && !*p) ++p;
    int same = 1, found = 0;
    for (int k = 0; k < count && p < end_of_text; ++k, p += strlen(p) + 1) same &= k < argc && !strcmp(p, argv[k]);
    for (; p < end_of_text && *p; p += strlen(p) + 1) found |= !strncmp(p, "HOME=", 5);
    printf("the same as main's %d, environment follows %d\n", same, found);
    free(text);

    struct host_basic_info host;
    mach_msg_type_number_t words = HOST_BASIC_INFO_COUNT;
    int physical = 0;
    uint64_t all = 0;
    size = sizeof(physical);
    sysctlbyname("hw.physmem", &physical, &size, NULL, 0);
    size = sizeof(all);
    sysctlbyname("hw.memsize", &all, &size, NULL, 0);
    kern_return_t k = host_info(mach_host_self(), HOST_BASIC_INFO, (host_info_t)&host, &words);
    printf("host_info: %d, memory like hw.physmem %d, max_mem like hw.memsize %d, type %d\n", k,
           host.memory_size == (natural_t)physical, host.max_mem == all, host.cpu_type);
    struct vm_statistics v;
    words = HOST_VM_INFO_COUNT;
    k = host_statistics(mach_host_self(), HOST_VM_INFO, (host_info_t)&v, &words);
    double pages = (double)v.free_count + v.active_count + v.inactive_count + v.wire_count, share = pages * 4096 / (double)all;
    printf("host_statistics: %d, pages add up to the memory %d\n", k, share > 0.4 && share < 1.1);
    return 0;
}
