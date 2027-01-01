// sdk: 10.6
// Critical regions, event groups, tasks, delays and aligned memory of the MP services.
#include <CoreServices/CoreServices.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static UInt64 now(void)
{
    return UnsignedWideToUInt64(AbsoluteToNanoseconds(UpTime())) / 1000000;
}

static MPCriticalRegionID region;
static MPEventID event;
static MPSemaphoreID go, done;
static MPQueueID ended;
static volatile int counter, seen;
static volatile MPTaskID inside;

static OSStatus adder(void *argument)
{
    MPWaitOnSemaphore(go, kDurationForever);
    for (int k = 0; k < 2000; ++k) {
        MPEnterCriticalRegion(region, kDurationForever);
        MPEnterCriticalRegion(region, kDurationForever);
        int before = counter;
        if (k % 500 == 0)
            usleep(100);
        counter = before + 1;
        MPExitCriticalRegion(region);
        MPExitCriticalRegion(region);
    }
    MPSignalSemaphore(done);
    return (OSStatus)(long)argument;
}

static OSStatus sleeper(void *argument)
{
    inside = MPCurrentTaskID();
    MPSignalSemaphore(done);
    for (;;)
        MPWaitOnSemaphore(go, kDurationForever);
    return 5;
}

static OSStatus holder(void *argument)
{
    MPEnterCriticalRegion(region, kDurationForever);
    MPSignalSemaphore(done);
    MPWaitOnSemaphore(go, kDurationForever);
    MPExitCriticalRegion(region);
    return 0;
}

static void regions(void)
{
    MPTaskID tasks[3];
    printf("ready %d processors %d\n", _MPIsFullyInitialized(), MPProcessors() >= 1 && MPProcessorsScheduled() >= 1);
    printf("region %d\n", (int)MPCreateCriticalRegion(&region));
    MPCreateSemaphore(3, 0, &go);
    MPCreateSemaphore(3, 0, &done);
    MPCreateQueue(&ended);
    for (int k = 0; k < 3; ++k) {
        printf("task %d",
               (int)MPCreateTask(adder, (void *)(long)(k + 1), 0, ended, (void *)10, (void *)20, 0, &tasks[k]));
        printf(" %d\n", tasks[k] != 0);
    }
    for (int k = 0; k < 3; ++k)
        MPSignalSemaphore(go);
    for (int k = 0; k < 3; ++k)
        MPWaitOnSemaphore(done, 5000);
    printf("counted %d\n", counter);
    long sum = 0;
    for (int k = 0; k < 3; ++k) {
        void *a = 0, *b = 0, *c = 0;
        int err = MPWaitOnQueue(ended, &a, &b, &c, 5000);
        sum += (long)c;
        printf("ended %d %ld %ld\n", err, (long)a, (long)b);
    }
    printf("results %ld\n", sum);

    MPTaskID task;
    MPCreateTask(holder, 0, 0, 0, 0, 0, 0, &task);
    MPWaitOnSemaphore(done, 5000);
    printf("taken %d", (int)MPEnterCriticalRegion(region, kDurationImmediate));
    UInt64 start = now();
    printf(" after a wait %d", (int)MPEnterCriticalRegion(region, 30));
    printf(" waited %d", now() - start >= 28);
    MPSignalSemaphore(go);
    printf(" then %d", (int)MPEnterCriticalRegion(region, 5000));
    printf(" exit %d", (int)MPExitCriticalRegion(region));
    printf(" exit again %d\n", (int)MPExitCriticalRegion(region));
    printf("delete region %d", (int)MPDeleteCriticalRegion(region));
    printf(" again %d enter %d exit %d\n", (int)MPDeleteCriticalRegion(region), (int)MPEnterCriticalRegion(region, 0),
           (int)MPExitCriticalRegion(region));
}

static OSStatus waiter(void *argument)
{
    MPEventFlags flags = 0;
    int err = MPWaitForEvent(event, &flags, 5000);
    seen = err ? err : (int)flags;
    MPSignalSemaphore(done);
    return 0;
}

static void events(void)
{
    MPEventFlags flags = 99;
    printf("event %d", (int)MPCreateEvent(&event));
    printf(" empty %d", (int)MPWaitForEvent(event, &flags, kDurationImmediate));
    printf(" flags %x", (int)flags);
    printf(" set %d %d", (int)MPSetEvent(event, 4), (int)MPSetEvent(event, 0x101));
    printf(" wait %d", (int)MPWaitForEvent(event, &flags, kDurationImmediate));
    printf(" flags %x", (int)flags);
    printf(" again %d", (int)MPWaitForEvent(event, &flags, 5));
    printf(" set nothing %d", (int)MPSetEvent(event, 0));
    printf(" wait %d\n", (int)MPWaitForEvent(event, &flags, 5));
    MPTaskID task;
    MPCreateTask(waiter, 0, 0, 0, 0, 0, 0, &task);
    usleep(20000);
    MPSetEvent(event, 0x80000000);
    MPWaitOnSemaphore(done, 5000);
    printf("another task saw %x\n", seen);
    printf("no flags wanted %d", (int)MPSetEvent(event, 1));
    printf(" %d", (int)MPWaitForEvent(event, NULL, 5));
    printf(" delete %d", (int)MPDeleteEvent(event));
    printf(" again %d set %d wait %d\n", (int)MPDeleteEvent(event), (int)MPSetEvent(event, 1),
           (int)MPWaitForEvent(event, &flags, 0));
}

/* BASS waits for a semaphore that its starter may have deleted by then. */
static void late(void)
{
    MPSemaphoreID gone, next[8];
    MPCreateSemaphore(1, 0, &gone);
    printf("delete semaphore %d", (int)MPDeleteSemaphore(gone));
    int same = 0;
    for (int k = 0; k < 8; ++k) {
        MPCreateSemaphore(1, 1, &next[k]);
        same += next[k] == gone;
    }
    printf(" id used again %d late wait %d", same, (int)MPWaitOnSemaphore(gone, kDurationImmediate));
    printf(" signal %d again %d\n", (int)MPSignalSemaphore(gone), (int)MPDeleteSemaphore(gone));
    for (int k = 0; k < 8; ++k)
        MPDeleteSemaphore(next[k]);
}

static void tasks(void)
{
    MPTaskID task;
    MPTaskID main_task = MPCurrentTaskID();
    printf("main task %d stable %d\n", main_task != 0, main_task == MPCurrentTaskID());
    MPCreateTask(sleeper, 0, 0, ended, (void *)1, (void *)2, 0, &task);
    MPWaitOnSemaphore(done, 5000);
    printf("same id inside %d differs %d exists %d preemptive %d\n", inside == task, task != main_task,
           MPTaskIsPreemptive(task), MPTaskIsPreemptive(kInvalidID));
    printf("terminate %d", (int)MPTerminateTask(task, 77));
    void *a = 0, *b = 0, *c = 0;
    printf(" ended %d", (int)MPWaitOnQueue(ended, &a, &b, &c, 5000));
    printf(" %ld %ld %ld", (long)a, (long)b, (long)c);
    printf(" again %d\n", (int)MPTerminateTask(task, 78));
}

static void waits(void)
{
    AbsoluteTime when = AddDurationToAbsolute(30, UpTime());
    UInt64 start = now();
    printf("delay %d", (int)MPDelayUntil(&when));
    UInt64 took = now() - start;
    printf(" took %d", took >= 28 && took < 1000);
    start = now();
    printf(" past %d", (int)MPDelayUntil(&when));
    printf(" at once %d\n", now() - start < 20);
    MPTimerID timer;
    MPQueueID queue;
    MPCreateQueue(&queue);
    MPCreateTimer(&timer);
    MPSetTimerNotify(timer, (MPOpaqueID)queue, (void *)1, (void *)2, (void *)3);
    when = AddDurationToAbsolute(10, UpTime());
    printf("arm %d", (int)MPArmTimer(timer, &when, 0));
    void *a = 0, *b = 0, *c = 0;
    printf(" fired %d", (int)MPWaitOnQueue(queue, &a, &b, &c, 5000));
    printf(" %ld %ld %ld", (long)a, (long)b, (long)c);
    printf(" cancel %d", (int)MPCancelTimer(timer, &when));
    printf(" delete %d", (int)MPDeleteTimer(timer));
    printf(" cancel %d\n", (int)MPCancelTimer(timer, &when));
    printf("no such timer %d %d\n", (int)MPCancelTimer((MPTimerID)0x1234, &when),
           (int)MPDeleteTimer((MPTimerID)0x1234));
}

static void memory(void)
{
    static const int alignments[] = {kMPAllocateDefaultAligned, kMPAllocate8ByteAligned,    kMPAllocate16ByteAligned,
                                     kMPAllocate32ByteAligned,  kMPAllocate1024ByteAligned, kMPAllocate4096ByteAligned,
                                     kMPAllocateMaxAlignment,   kMPAllocateAltiVecAligned,  kMPAllocateVMXAligned,
                                     kMPAllocateVMPageAligned,  kMPAllocateInterlockAligned};
    static const int bytes[] = {4, 8, 16, 32, 1024, 4096, 4096, 16, 16, 4096, 4};
    for (int k = 0; k < 11; ++k) {
        char *p = MPAllocateAligned(300, alignments[k], kMPAllocateClearMask);
        int clear = 1;
        for (int i = 0; p && i < 300; ++i)
            clear &= p[i] == 0;
        printf("aligned %d ok %d clear %d room %d\n", bytes[k], p && ((long)p & (bytes[k] - 1)) == 0, clear,
               p && MPGetAllocatedBlockSize(p) >= 300);
        MPFree(p);
    }
    char from[16] = "abcdefghijklmno", to[16] = "";
    MPBlockCopy(from, to, 5);
    printf("copied %s", to);
    MPBlockCopy(from, from + 2, 8);
    printf(" overlapping %s", from);
    MPBlockClear(to + 1, 2);
    printf(" cleared %d %d %d\n", to[0], to[1], to[3]);
    void *odd = MPAllocateAligned(10, 99, 0);
    printf("unknown alignment %d\n", odd != NULL);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    regions();
    events();
    late();
    tasks();
    waits();
    memory();
    return 0;
}
