#include <stdint.h>
#include <stdio.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <unistd.h>

static uint64_t wide(const char *name)
{
    uint64_t value = 0;
    size_t size = sizeof(value);
    int r = sysctlbyname(name, &value, &size, NULL, 0);
    printf("%s: %d size %zu\n", name, r, size);
    return value;
}

static uint64_t stamp(void)
{
    uint32_t low, high;
    __asm__ volatile("rdtsc" : "=a"(low), "=d"(high));
    return (uint64_t)high << 32 | low;
}

int main(void)
{
    uint64_t speed = wide("hw.cpufrequency");
    printf("same highest %d\n", wide("hw.cpufrequency_max") == speed);
    printf("same time stamps %d\n", wide("machdep.tsc.frequency") == speed);
    printf("%llu a second\n", (unsigned long long)wide("hw.tbfrequency"));
    uint32_t narrow = 0;
    size_t size = sizeof(narrow);
    int r = sysctlbyname("hw.cpufrequency", &narrow, &size, NULL, 0);
    printf("narrow: %d same %d size %zu\n", r, narrow == speed, size);
    int mib[2] = {CTL_HW, HW_CPU_FREQ};
    uint64_t value = 0;
    size = sizeof(value);
    r = sysctl(mib, 2, &value, &size, NULL, 0);
    printf("mib: %d same %d\n", r, value == speed);
    size = 0;
    r = sysctlbyname("hw.cpufrequency", NULL, &size, NULL, 0);
    printf("size query: %d %zu\n", r, size);

    struct timeval start, end;
    gettimeofday(&start, NULL);
    uint64_t from = stamp();
    usleep(200000);
    uint64_t to = stamp();
    gettimeofday(&end, NULL);
    double seconds = (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_usec - start.tv_usec) / 1e6;
    double rate = (double)(to - from) / seconds / (double)speed;
    printf("time stamps at that speed %d\n", rate > 0.9 && rate < 1.1);
    return 0;
}
