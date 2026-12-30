// sdk: 10.6
// framework: Carbon
// framework: CoreAudio
// framework: ApplicationServices
/* What the Mac versions of games on the Doom 3 engine (Doom 3, Quake 4, Enemy Territory: QUAKE Wars) ask the system before
 * their first picture: the processor, its modes for tiny numbers, memory, thread priorities, sound device and process. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <CoreAudio/CoreAudio.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <xmmintrin.h>

extern OSErr CPSGetCurrentProcess(ProcessSerialNumber *psn);
extern OSErr CPSEnableForegroundOperation(ProcessSerialNumber *psn, UInt32 a, UInt32 b, UInt32 c, UInt32 d);
extern OSErr CPSSetFrontProcess(ProcessSerialNumber *psn);

static void cpuid(unsigned leaf, unsigned *a, unsigned *b, unsigned *c, unsigned *d)
{
    __asm__ volatile("pushl %%ebx; cpuid; movl %%ebx, %%esi; popl %%ebx" : "=a"(*a), "=S"(*b), "=c"(*c), "=d"(*d) : "a"(leaf), "c"(0));
}

static int number(const char *name)
{
    int value = -1;
    size_t size = sizeof(value);
    return sysctlbyname(name, &value, &size, NULL, 0) ? -1 : value;
}

static void processor(void)
{
    unsigned a, b, c, d;
    char vendor[13] = "";
    cpuid(0, &a, &b, &c, &d);
    memcpy(vendor, &b, 4);
    memcpy(vendor + 4, &d, 4);
    memcpy(vendor + 8, &c, 4);
    printf("%s, first leaf enough %d\n", vendor, a >= 1);
    cpuid(1, &a, &b, &c, &d);
    printf("cpuid tsc %d cmov %d mmx %d fxsr %d sse %d sse2 %d sse3 %d\n", d >> 4 & 1, d >> 15 & 1, d >> 23 & 1, d >> 24 & 1,
           d >> 25 & 1, d >> 26 & 1, c & 1);
    printf("sysctl mmx %d sse %d sse2 %d sse3 %d\n", number("hw.optional.mmx"), number("hw.optional.sse"),
           number("hw.optional.sse2"), number("hw.optional.sse3"));
    SInt32 type = 0, mhz = 0, system = 0;
    printf("gestalt %d %d %d, clock %d, system 10.4 or later %d\n", Gestalt(gestaltNativeCPUtype, &type),
           Gestalt(gestaltProcClkSpeedMHz, &mhz), Gestalt(gestaltSystemVersion, &system), mhz > 500, system >= 0x1040);
}

static void tiny_numbers(void)
{
    static unsigned char state[528] __attribute__((aligned(16)));
    memset(state, 0, sizeof(state));
    __asm__ volatile("fxsave %0" : "=m"(state));
    unsigned mask, saved = _mm_getcsr();
    memcpy(&mask, state + 28, 4);
    volatile float tiny = 1e-39f, one = 1, small = 2e-38f, quarter = .25f;
    printf("mask has daz %d, tiny * 1 %d", mask >> 6 & 1, tiny * one != 0);
    _mm_setcsr(saved | 0x8040);
    printf(", with ftz and daz %d %d", tiny * one != 0, small * quarter != 0);
    _mm_setcsr(saved);
    printf(", again %d\n", small * quarter != 0);
}

static void *background(void *unused)
{
    (void)unused;
    struct sched_param parameters = {sched_get_priority_max(SCHED_RR)};
    int policy = 0, set = pthread_setschedparam(pthread_self(), SCHED_RR, &parameters);
    pthread_getschedparam(pthread_self(), &policy, &parameters);
    printf("round robin %d %d %d\n", set, policy == SCHED_RR, parameters.sched_priority == sched_get_priority_max(SCHED_RR));
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    double unit = (double)base.denom / base.numer * 1000000;
    thread_time_constraint_policy_data_t real = {(uint32_t)(10 * unit), (uint32_t)(2 * unit), (uint32_t)(8 * unit), 1};
    printf("time constraint %d", thread_policy_set(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&real,
                                                   THREAD_TIME_CONSTRAINT_POLICY_COUNT));
    thread_time_constraint_policy_data_t now = {0};
    mach_msg_type_number_t count = THREAD_TIME_CONSTRAINT_POLICY_COUNT;
    boolean_t usual = FALSE;
    int got = thread_policy_get(mach_thread_self(), THREAD_TIME_CONSTRAINT_POLICY, (thread_policy_t)&now, &count, &usual);
    printf(", read back %d %d: %.2f %.2f ms\n", got, usual, now.period / unit, now.constraint / unit);
    return NULL;
}

static void memory(void)
{
    vm_statistics_data_t statistics;
    mach_msg_type_number_t count = HOST_VM_INFO_COUNT;
    vm_size_t page = 0;
    kern_return_t result = host_statistics(mach_host_self(), HOST_VM_INFO, (host_info_t)&statistics, &count);
    host_page_size(mach_host_self(), &page);
    printf("statistics %d count %d page %d, pages %d\n", result, count == HOST_VM_INFO_COUNT, (int)page,
           statistics.free_count + statistics.active_count > 1000);
    int query[] = {CTL_HW, HW_PHYSMEM};
    unsigned bytes = 0;
    size_t size = sizeof(bytes);
    printf("memory %d, 256 MB or more %d\n", sysctl(query, 2, &bytes, &size, NULL, 0), bytes >= 256u << 20);
}

static void sound(void)
{
    AudioStreamBasicDescription format = {0};
    AudioDeviceID device = 0;
    UInt32 size = sizeof(device);
    printf("device %d", (int)AudioHardwareGetProperty(kAudioHardwarePropertyDefaultOutputDevice, &size, &device));
    size = sizeof(format);
    OSStatus s = AudioDeviceGetProperty(device, 0, false, kAudioDevicePropertyStreamFormat, &size, &format);
    printf(" format %d pcm %d float %d bytes %d", (int)s, format.mFormatID == kAudioFormatLinearPCM,
           (int)(format.mFormatFlags & kAudioFormatFlagIsFloat), format.mBytesPerFrame == 4 * format.mChannelsPerFrame);
    printf(" unload %d\n", (int)AudioHardwareUnload());
}

static void process(void)
{
    ProcessSerialNumber mine = {0, 0}, same = {0, 0};
    Boolean equal = false;
    FSRef place;
    printf("process %d %d", GetCurrentProcess(&mine), CPSGetCurrentProcess(&same));
    printf(" same %d %d", SameProcess(&mine, &same, &equal), equal);
    printf(" foreground %d %d", CPSEnableForegroundOperation(&mine, 3, 0x3c, 0x2c, 0x1103), CPSSetFrontProcess(&mine));
    printf(" place %d\n", (int)GetProcessBundleLocation(&mine, &place));
}

int main(void)
{
    processor();
    tiny_numbers();
    pthread_t thread;
    pthread_create(&thread, NULL, background, NULL);
    pthread_join(thread, NULL);
    memory();
    sound();
    process();
    fflush(stdout);
    ExitToShell();
    printf("still here\n");
    return 1;
}
