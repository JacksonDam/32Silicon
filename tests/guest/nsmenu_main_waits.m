// sdk: 10.6
// framework: Carbon
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

/* A thread changes the menu bar with a lock held that the main thread wants, or while that waits for it in another way. The
   main thread hears of nothing but the end of its wait. */
static NSMenu *bar, *menu;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER, recursive;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static volatile int holds, done, woken_early, resting, others_woken;
static semaphore_t semaphore;
static MPSemaphoreID mp;
static NSLock *lock;
static NSRecursiveLock *again;
static NSConditionLock *when;

static double now(void)
{
    static mach_timebase_info_data_t base;
    if (!base.denom) mach_timebase_info(&base);
    return (double)mach_absolute_time() * base.numer / base.denom / 1e9;
}

static double change(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    double start = now();
    @try {
        [menu removeItemAtIndex:0];
        NSMenuItem *item = [menu addItemWithTitle:@"new" action:NULL keyEquivalent:@""];
        [item setTitle:[NSString stringWithFormat:@"title %d", (int)[menu numberOfItems]]];
        if (![[[menu itemAtIndex:0] title] isEqualToString:@"title 1"]) printf("  not there yet\n");
    } @catch (NSException *e) {
        printf("  raised %s\n", [[e name] UTF8String]);
    }
    [pool drain];
    return now() - start;
}

enum { MUTEX, RECURSIVE, LOCK, AGAIN, WHEN, SYNCHRONIZED, CONDITION, TIMED, SEMAPHORE, MP, JOIN, USLEEP, SLEEP, WAYS };
static const char *const names[] = {"mutex", "recursive mutex", "NSLock", "NSRecursiveLock", "NSConditionLock", "@synchronized", "condition",
                                    "condition with a limit", "semaphore", "MP semaphore", "join", "usleep", "NSThread sleep"};

static void *work(void *way)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    double took = 0;
    switch ((int)(intptr_t)way) {
    case MUTEX: pthread_mutex_lock(&mutex); holds = 1; usleep(20000); took = change(); done = 1; pthread_mutex_unlock(&mutex); break;
    case RECURSIVE: pthread_mutex_lock(&recursive); holds = 1; usleep(20000); took = change(); done = 1; pthread_mutex_unlock(&recursive); break;
    case LOCK: [lock lock]; holds = 1; usleep(20000); took = change(); done = 1; [lock unlock]; break;
    case AGAIN: [again lock]; holds = 1; usleep(20000); took = change(); done = 1; [again unlock]; break;
    case WHEN: [when lock]; holds = 1; usleep(20000); took = change(); done = 1; [when unlockWithCondition:7]; break;
    case SYNCHRONIZED: @synchronized(menu) { holds = 1; usleep(20000); took = change(); done = 1; } break;
    case CONDITION:
    case TIMED:
        holds = 1;
        usleep(20000);
        took = change();
        pthread_mutex_lock(&mutex);
        done = 1;
        pthread_cond_broadcast(&cond);
        pthread_mutex_unlock(&mutex);
        break;
    case SEMAPHORE: holds = 1; usleep(20000); took = change(); done = 1; semaphore_signal(semaphore); break;
    case MP: holds = 1; usleep(20000); took = change(); done = 1; MPSignalSemaphore(mp); break;
    default: holds = 1; usleep(20000); took = change(); done = 1; break;
    }
    printf("%s: %s", names[(int)(intptr_t)way], took < 0.8 ? "at once" : "late");
    [pool drain];
    return NULL;
}

static void wait_for(int way, pthread_t thread)
{
    while (!holds) sched_yield();
    switch (way) {
    case MUTEX: pthread_mutex_lock(&mutex); woken_early = !done; pthread_mutex_unlock(&mutex); break;
    case RECURSIVE: pthread_mutex_lock(&recursive); woken_early = !done; pthread_mutex_unlock(&recursive); break;
    case LOCK: [lock lock]; woken_early = !done; [lock unlock]; break;
    case AGAIN: [again lock]; woken_early = !done; [again unlock]; break;
    case WHEN: [when lockWhenCondition:7]; woken_early = !done; [when unlockWithCondition:0]; break;
    case SYNCHRONIZED: @synchronized(menu) { woken_early = !done; } break;
    case CONDITION:
    case TIMED: {
        struct timespec limit = {5, 0};
        pthread_mutex_lock(&mutex);
        if (!done && way == CONDITION) pthread_cond_wait(&cond, &mutex);
        else if (!done) pthread_cond_timedwait_relative_np(&cond, &mutex, &limit);
        woken_early = !done;
        pthread_mutex_unlock(&mutex);
        break;
    }
    case SEMAPHORE: semaphore_wait(semaphore); woken_early = !done; break;
    case MP: MPWaitOnSemaphore(mp, kDurationForever); woken_early = !done; break;
    case JOIN: pthread_join(thread, NULL); woken_early = !done; break;
    case USLEEP: while (!done) usleep(2000); break;
    case SLEEP: while (!done) [NSThread sleepUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.002]]; break;
    }
}

static void *other_waiter(void *unused)
{
    pthread_mutex_lock(&mutex);
    ++resting;
    while (resting > 0) {
        pthread_cond_wait(&cond, &mutex);
        if (resting > 0 && !done) ++others_woken;
    }
    pthread_mutex_unlock(&mutex);
    return unused;
}

static volatile int signalled;
static void *signals(void *unused)
{
    usleep(20000);
    pthread_mutex_lock(&mutex);
    signalled = 1;
    pthread_cond_signal(&cond);
    pthread_mutex_unlock(&mutex);
    return unused;
}
static void *changes_and_signals(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    pthread_t thread;
    usleep(20000);
    pthread_create(&thread, NULL, signals, NULL);
    [menu addItemWithTitle:@"slow" action:NULL keyEquivalent:@""];
    pthread_join(thread, NULL);
    [pool drain];
    return unused;
}

@interface Slow : NSObject
@end
@implementation Slow
- (void)added:(NSNotification *)note { usleep(100000); }
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    [NSApplication sharedApplication];
    bar = [[NSMenu alloc] initWithTitle:@"Bar"];
    menu = [[NSMenu alloc] initWithTitle:@"Menu"];
    [menu addItemWithTitle:@"old" action:NULL keyEquivalent:@""];
    [[bar addItemWithTitle:@"Menu" action:NULL keyEquivalent:@""] setSubmenu:menu];
    [NSApp setMainMenu:bar];
    pthread_mutexattr_t attributes;
    pthread_mutexattr_init(&attributes);
    pthread_mutexattr_settype(&attributes, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&recursive, &attributes);
    semaphore_create(mach_task_self(), &semaphore, SYNC_POLICY_FIFO, 0);
    MPCreateSemaphore(1, 0, &mp);
    lock = [[NSLock alloc] init];
    again = [[NSRecursiveLock alloc] init];
    when = [[NSConditionLock alloc] initWithCondition:0];

    pthread_t thread, others[2];
    for (int k = 0; k < 2; ++k) pthread_create(&others[k], NULL, other_waiter, NULL);
    while (resting < 2) usleep(1000);
    for (int way = 0; way < WAYS; ++way) {
        usleep(30000); /* the others are waiting again */
        holds = done = woken_early = 0;
        pthread_create(&thread, NULL, work, (void *)(intptr_t)way);
        wait_for(way, thread);
        if (way != JOIN) pthread_join(thread, NULL);
        printf(", %s\n", woken_early ? "but the wait ended early" : "and then the wait ended");
    }
    pthread_mutex_lock(&mutex);
    resting = 0;
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&mutex);
    for (int k = 0; k < 2; ++k) pthread_join(others[k], NULL);
    printf("others woken without a reason: %d\n", others_woken);

    [[NSNotificationCenter defaultCenter] addObserver:[[Slow alloc] init] selector:@selector(added:) name:NSMenuDidAddItemNotification object:menu];
    pthread_create(&thread, NULL, changes_and_signals, NULL);
    pthread_mutex_lock(&mutex);
    if (!signalled) pthread_cond_wait(&cond, &mutex);
    printf("signalled during the change: %d\n", signalled);
    pthread_mutex_unlock(&mutex);
    pthread_join(thread, NULL);
    [pool drain];
    return 0;
}
