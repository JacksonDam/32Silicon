// sdk: 10.6
/* Notifications of a game pad come through the program's notification port: where its run loop source is, in a thread or in a loop of
   the program's that receives messages, later if nobody listens for a while, and never again once the port has been destroyed. */
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <IOKit/OSMessageNotification.h>
#include <IOKit/hid/IOHIDKeys.h>
#include <IOKit/hid/IOHIDUsageTables.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>

enum { MANY = 12 };

int s32_iohid_test_connect(int pad, int connected);

struct listener { pthread_t thread; int called, elsewhere; };
static struct listener first, second;
static int ended;

static CFDictionaryRef pads(void)
{
    CFMutableDictionaryRef match = IOServiceMatching(kIOHIDDeviceKey);
    int usage = kHIDUsage_GD_GamePad;
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberIntType, &usage);
    CFDictionarySetValue(match, CFSTR(kIOHIDPrimaryUsageKey), n);
    CFRelease(n);
    return match;
}

static io_object_t last_of(io_iterator_t i)
{
    io_object_t last = 0;
    for (io_object_t s; (s = IOIteratorNext(i)); last = s)
        if (last) IOObjectRelease(last);
    return last;
}

static void more(void *context, io_iterator_t i)
{
    struct listener *l = context;
    if (pthread_equal(pthread_self(), l->thread)) ++l->called;
    else ++l->elsewhere;
    io_object_t s = last_of(i);
    if (s) IOObjectRelease(s);
}

static void interest(void *context, io_service_t service, natural_t message, void *argument)
{
    ended += service == *(io_service_t *)context && message == kIOMessageServiceIsTerminated && !argument;
}

static io_iterator_t arrivals(IONotificationPortRef port, struct listener *l)
{
    io_iterator_t i = 0;
    if (IOServiceAddMatchingNotification(port, kIOFirstMatchNotification, pads(), more, l, &i)) return 0;
    more(l, i);
    l->called = 0;
    return i;
}

static void again(void)
{
    s32_iohid_test_connect(0, 0);
    s32_iohid_test_connect(0, 1);
}

static void show(const char *what, struct listener *l)
{
    printf("%s: %d", what, l->called);
    if (l->elsewhere) printf(", in the wrong thread %d", l->elsewhere);
    printf("\n");
    l->called = l->elsewhere = 0;
}

static void run(const char *what)
{
    for (int k = 0; k < 10; ++k) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.02, false);
    show(what, &first);
}

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static int ready;

static void *thread(void *nothing)
{
    IONotificationPortRef port = IONotificationPortCreate(kIOMasterPortDefault);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), IONotificationPortGetRunLoopSource(port), kCFRunLoopDefaultMode);
    second.thread = pthread_self();
    io_iterator_t i = arrivals(port, &second);
    pthread_mutex_lock(&lock);
    ready = 1;
    pthread_cond_signal(&changed);
    pthread_mutex_unlock(&lock);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 5, true);
    IOObjectRelease(i);
    IONotificationPortDestroy(port);
    return NULL;
}

static void in_a_thread(void)
{
    pthread_t t;
    pthread_create(&t, NULL, thread, NULL);
    pthread_mutex_lock(&lock);
    while (!ready) pthread_cond_wait(&changed, &lock);
    pthread_mutex_unlock(&lock);
    again();
    run("two threads, the first");
    pthread_join(t, NULL);
    show("the second", &second);
}

static void by_hand(IONotificationPortRef port)
{
    struct { mach_msg_header_t header; char rest[1024]; } m;
    unsigned type = 0;
    kern_return_t r = mach_msg(&m.header, MACH_RCV_MSG | MACH_RCV_TIMEOUT, 0, sizeof(m), IONotificationPortGetMachPort(port), 1000, MACH_PORT_NULL);
    if (!r) OSGetNotificationFromMessage(&m.header, 0, &type, NULL, NULL, NULL);
    printf("a message for the program %x, id %d, type %u\n", r, r ? 0 : m.header.msgh_id, type);
    if (!r) IODispatchCalloutFromMessage(NULL, &m.header, port);
}

int main(void)
{
    first.thread = pthread_self();
    IONotificationPortRef port = IONotificationPortCreate(kIOMasterPortDefault);
    CFRunLoopSourceRef source = IONotificationPortGetRunLoopSource(port);
    CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);
    io_iterator_t some = arrivals(port, &first), others[MANY];
    printf("arrivals %d\n", some != 0);
    again();
    run("with the port on the run loop");
    CFRunLoopRemoveSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);
    again();
    run("off the run loop");
    CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);
    run("on it again");
    CFRunLoopRemoveSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);
    again();
    by_hand(port);
    run("called by hand");
    CFRunLoopAddSource(CFRunLoopGetCurrent(), source, kCFRunLoopDefaultMode);

    for (int k = 0; k < MANY; ++k) others[k] = arrivals(port, &first);
    again();
    run("thirteen at once");
    for (int k = 0; k < MANY; ++k) IOObjectRelease(others[k]);
    again();
    run("twelve of them let go of");

    io_iterator_t all = 0;
    IOServiceGetMatchingServices(kIOMasterPortDefault, pads(), &all);
    io_service_t pad = last_of(all);
    io_object_t one = 0, two = 0;
    IOServiceAddInterestNotification(port, pad, kIOGeneralInterest, interest, &pad, &one);
    IOServiceAddInterestNotification(port, pad, kIOGeneralInterest, interest, &pad, &two);
    s32_iohid_test_connect(0, 0);
    IOObjectRelease(two);
    IOServiceAddInterestNotification(port, pad, kIOGeneralInterest, interest, &pad, &two);
    s32_iohid_test_connect(0, 1);
    run("a new pad");
    printf("ends of the old one: %d\n", ended);

    in_a_thread();

    CFRetain(source);
    again();
    IONotificationPortDestroy(port);
    again();
    run("after the port's end");
    IOObjectRelease(some);
    IOObjectRelease(one);
    IOObjectRelease(two);
    return 0;
}
