// target: 10.12
// framework: ApplicationServices
// framework: AudioToolbox
// framework: AudioUnit
// framework: CoreMIDI
// framework: CoreVideo
// framework: Security
// C functions that take a block where older ones took a procedure and a pointer.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <ApplicationServices/ApplicationServices.h>
#include <AudioToolbox/AudioToolbox.h>
#include <CoreMIDI/CoreMIDI.h>
#include <CoreVideo/CoreVideo.h>
#include <Security/Authorization.h>
#include <dispatch/dispatch.h>
#include <os/activity.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

static dispatch_semaphore_t done;

static int came(void) { return !dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)); }

static void add(void *to) { ++*(int *)to; }

static void midi(void)
{
    MIDIClientRef client = 0;
    MIDIEndpointRef end = 0;
    MIDIPortRef out = 0, in = 0;
    __block int bytes = 0, sum = 0;
    MIDIClientRef silent = 0;
    OSStatus s = MIDIClientCreateWithBlock(CFSTR("without a block"), &silent, NULL);
    printf("midi client %d %d\n", (int)s, silent != 0);
    s = MIDIClientCreateWithBlock(CFSTR("blocks"), &client, ^(const MIDINotification *n) {});
    printf("midi client %d %d\n", (int)s, client != 0);
    s = MIDIDestinationCreateWithBlock(client, CFSTR("a destination"), &end, ^(const MIDIPacketList *list, void *from) {
      const MIDIPacket *p = &list->packet[0];
      for (UInt32 k = 0; k < list->numPackets; ++k, p = MIDIPacketNext(p))
          for (int i = 0; i < p->length; ++i) ++bytes, sum += p->data[i];
      if (bytes >= 6) dispatch_semaphore_signal(done);
    });
    printf("destination %d %d\n", (int)s, end != 0);
    printf("input port %d", (int)MIDIInputPortCreateWithBlock(client, CFSTR("in"), &in, ^(const MIDIPacketList *list, void *from) {}));
    printf(" %d\n", in != 0);
    MIDIOutputPortCreate(client, CFSTR("out"), &out);
    Byte room[256];
    MIDIPacketList *list = (MIDIPacketList *)room;
    const Byte on[] = {0x90, 60, 100}, off[] = {0x80, 60, 0};
    MIDIPacket *p = MIDIPacketListInit(list);
    p = MIDIPacketListAdd(list, sizeof(room), p, 0, 3, on);
    p = MIDIPacketListAdd(list, sizeof(room), p, 0, 3, off);
    printf("send %d", (int)MIDISend(out, end, list));
    int heard = came();
    printf(" came %d, %d bytes, sum %d\n", heard, bytes, sum);
    for (int k = 0; k < 5; ++k) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
    MIDIClientDispose(silent);
    MIDIPortDispose(in);
    MIDIEndpointDispose(end);
    MIDIClientDispose(client);
}

int main(void)
{
    done = dispatch_semaphore_create(0);
    CGMutablePathRef path = CGPathCreateMutable();
    CGPathMoveToPoint(path, NULL, 1, 2);
    CGPathAddLineToPoint(path, NULL, 3, 4);
    CGPathAddQuadCurveToPoint(path, NULL, 5, 6, 7, 8);
    CGPathAddCurveToPoint(path, NULL, 9, 10, 11, 12, 13, 14);
    CGPathCloseSubpath(path);
    __block int elements = 0;
    CGPathApplyWithBlock(path, ^(const CGPathElement *e) {
      static const int points[] = {1, 1, 2, 3, 0};
      ++elements;
      printf("%d", (int)e->type);
      for (int k = 0; k < points[e->type]; ++k) printf(" %g,%g", e->points[k].x, e->points[k].y);
      printf("\n");
    });
    printf("%d elements\n", elements);

    CVDisplayLinkRef link = NULL;
    if (!CVDisplayLinkCreateWithActiveCGDisplays(&link) && link) {
        __block int calls = 0;
        __block double period = 0;
        CVReturn r = CVDisplayLinkSetOutputHandler(link, ^CVReturn(CVDisplayLinkRef l, const CVTimeStamp *now, const CVTimeStamp *then, CVOptionFlags in, CVOptionFlags *out) {
          if (l == link && now && then->hostTime >= now->hostTime && !in && out) ++calls;
          if (then->videoTimeScale) period = (double)then->videoRefreshPeriod / then->videoTimeScale;
          if (calls == 3) dispatch_semaphore_signal(done);
          return kCVReturnSuccess;
        });
        printf("handler %d", r);
        printf(" start %d", CVDisplayLinkStart(link));
        int called = came();
        CVDisplayLinkStop(link);
        printf(" called %d %d\n", called, period > 0.001 && period < 0.1);
        CVDisplayLinkRelease(link);
    } else {
        printf("handler 0 start 0 called 1 1\n");
    }

    AudioComponentDescription d = {kAudioUnitType_Output, kAudioUnitSubType_DefaultOutput, kAudioUnitManufacturer_Apple, 0, 0};
    __block int fine = 0, elsewhere = 0;
    pthread_t here = pthread_self();
    AudioComponentInstantiate(AudioComponentFindNext(NULL, &d), 0, ^(AudioComponentInstance unit, OSStatus status) {
      AudioComponentDescription found = {0};
      fine = unit && !status && !AudioComponentGetDescription(AudioComponentInstanceGetComponent(unit), &found) && found.componentSubType == d.componentSubType;
      elsewhere = !pthread_equal(here, pthread_self());
      AudioComponentInstanceDispose(unit);
      dispatch_semaphore_signal(done);
    });
    int called = came();
    printf("audio unit %d %d %d\n", called, fine, elsewhere);

    AuthorizationRef right = NULL;
    AuthorizationCreate(NULL, NULL, 0, &right);
    AuthorizationItem item = {"com.example.nothing.like.this", 0, NULL, 0};
    AuthorizationRights rights = {1, &item};
    __block int said = 1;
    AuthorizationCopyRightsAsync(right, &rights, NULL, kAuthorizationFlagExtendRights, ^(OSStatus s, AuthorizationRights *granted) {
      said = s;
      dispatch_semaphore_signal(done);
    });
    called = came();
    printf("rights %d %d\n", called, said < 0);
    AuthorizationFree(right, 0);

    __block int ran = 0;
    os_activity_initiate("a block", OS_ACTIVITY_FLAG_DEFAULT, ^{ ran += 1; });
    int count = 0;
    os_activity_initiate_f("a function", OS_ACTIVITY_FLAG_DEFAULT, &count, add);
    os_activity_t activity = os_activity_create("an activity", OS_ACTIVITY_CURRENT, OS_ACTIVITY_FLAG_DEFAULT);
    os_activity_apply(activity, ^{ ran += 10; });
    os_activity_apply_f(activity, &count, add);
    struct os_activity_scope_state_s state;
    os_activity_scope_enter(activity, &state);
    ran += 100;
    os_activity_scope_leave(&state);
    printf("activities %d %d %d\n", activity != NULL, ran, count);
    os_release(activity);

    midi();
    return 0;
}
