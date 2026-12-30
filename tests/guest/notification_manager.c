// sdk: 10.6
// The Notification Manager: a request's response procedure is called once with the request, a request
// with the response -1 is taken out of the queue by itself, and removing a request that isn't
// queued is an error (Inside Macintosh: Processes, "Notification Manager"; Notification.h).
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static int calls;
static NMRecPtr seen;

static void answer(NMRecPtr r)
{
    ++calls;
    seen = r;
}

static void stop(EventLoopTimerRef t, void *data)
{
    (void)t;
    (void)data;
    QuitApplicationEventLoop();
}

int main(void)
{
    static NMRec a, b, bad;
    a.qType = b.qType = nmType;
    a.nmMark = b.nmMark = 1;
    a.nmResp = NewNMUPP(answer);
    a.nmRefCon = 42;
    b.nmResp = (NMUPP)-1L;
    bad.qType = 3;
    printf("wrong type %d %d\n", NMInstall(&bad), NMRemove(&bad));
    printf("not queued %d\n", NMRemove(&a));
    printf("install %d %d\n", NMInstall(&a), NMInstall(&b));
    printf("called at once %d\n", calls);
    EventLoopTimerRef timer;
    InstallEventLoopTimer(GetMainEventLoop(), 0.2, 0, NewEventLoopTimerUPP(stop), NULL, &timer);
    RunApplicationEventLoop();
    printf("called %d with the request %d %ld\n", calls, seen == &a, seen ? (long)seen->nmRefCon : 0L);
    printf("remove %d\n", NMRemove(&a));
    printf("again %d\n", NMRemove(&a));
    printf("the other one %d\n", NMRemove(&b));
    return 0;
}
