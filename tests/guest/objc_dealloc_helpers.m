// target: 10.8
// An object stays the same object, with the same variables, for the helpers that are let go of together with it.
#import <Foundation/Foundation.h>
#include <dispatch/dispatch.h>
#include <libkern/OSAtomic.h>
#include <objc/runtime.h>
#include <stdio.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

static dispatch_queue_t elsewhere;
static id last;
static int seen, same, right, wrong;

@interface NSObject (Marked)
- (int)mark;
- (void)setMark:(int)n;
@end

#define MARKED                                                                                                                 \
    -(int)mark { return number; }                                                                                              \
    -(void)setMark : (int)n { number = n; }                                                                                    \
    -(NSString *)description { return [NSString stringWithFormat:@"number %d", number]; }

@interface Plain : NSObject { int number; }
@end
@implementation Plain
MARKED
@end

@interface Ending : NSObject { int number; NSString *text; }
@end
@implementation Ending
MARKED
- (void)dealloc { [text release]; [super dealloc]; }
@end

@interface EndingMore : Ending { int more[20]; }
@end
@implementation EndingMore
- (void)dealloc { more[0] = 0; [super dealloc]; }
@end

@interface Job : NSOperation { int number; }
@end
@implementation Job
MARKED
@end

@interface JobEnding : NSOperation { int number; }
@end
@implementation JobEnding
MARKED
- (void)dealloc { number += 0; [super dealloc]; }
@end

@interface Freed : NSObject { int number; }
@end
@implementation Freed
MARKED
- (void)dealloc { NSDeallocateObject(self); return; [super dealloc]; }
@end

@interface Other : NSObject { @public int all[12]; }
@end
@implementation Other
- (id)init
{
    if ((self = [super init])) for (int k = 0; k < 12; ++k) if (all[k]) OSAtomicIncrement32(&wrong);
    for (int k = 0; k < 12; ++k) all[k] = 7;
    return self;
}
@end

/* tells everybody that its owner goes */
@interface Helper : NSObject { @public id owner; int away; }
@end
@implementation Helper
- (void)tell
{
    [[NSNotificationCenter defaultCenter] postNotificationName:@"gone" object:owner];
    if (![[NSString stringWithFormat:@"%@", owner] isEqualToString:@"number 5"]) ++wrong;
}
- (void)dealloc
{
    if (away) dispatch_sync(elsewhere, ^{ [self tell]; });
    else [self tell];
    [super dealloc];
}
@end

@interface Watch : NSObject
@end
@implementation Watch
- (void)gone:(NSNotification *)n
{
    ++seen;
    same += [n object] == last;
    right += [[n object] mark] == 5;
}
@end

static void run(Class cls, int away)
{
    static char keys[4096];
    seen = same = right = wrong = 0;
    for (int k = 0; k < 150; ++k) {
        NSAutoreleasePool *pool = [NSAutoreleasePool new];
        id o = last = [cls new];
        [o setMark:5];
        for (int j = 0; j < 2; ++j) {
            Helper *h = [Helper new];
            h->owner = o;
            h->away = away;
            objc_setAssociatedObject(o, &keys[k * 13 + j * 2000], h, OBJC_ASSOCIATION_RETAIN);
            [h release];
        }
        [o release];
        [pool drain];
        Other *made[4];
        for (int j = 0; j < 4; ++j) {
            made[j] = [Other new];
            if (strcmp(object_getClassName(made[j]), "Other") || [made[j] class] != [Other class]) ++wrong;
        }
        for (int j = 0; j < 4; ++j) [made[j] release];
    }
    printf("%-10s %-9s seen %d, same %d, right %d, wrong %d\n", class_getName(cls), away ? "elsewhere" : "here", seen, same, right, wrong);
}

static void at_once(Class cls)
{
    __block volatile int32_t bad = 0;
    dispatch_apply(8, dispatch_get_global_queue(0, 0), ^(size_t n) {
      for (int k = 0; k < 3000; ++k) {
          id o = [cls new];
          if ([o mark] || strcmp(object_getClassName(o), class_getName(cls))) OSAtomicIncrement32(&bad);
          [o setMark:(int)n * 10000 + k];
          if ([o mark] != (int)n * 10000 + k) OSAtomicIncrement32(&bad);
          [o release];
      }
    });
    printf("%-10s at once, wrong %d\n", class_getName(cls), bad);
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    Class all[] = {[Plain class], [Ending class], [EndingMore class], [Job class], [JobEnding class], [Freed class]};
    elsewhere = dispatch_queue_create("elsewhere", NULL);
    [[NSNotificationCenter defaultCenter] addObserver:[Watch new] selector:@selector(gone:) name:@"gone" object:nil];
    for (int k = 0; k < 6; ++k) {
        run(all[k], 0);
        run(all[k], 1);
    }
    at_once([Freed class]);
    at_once([Ending class]);
    [pool drain];
    return 0;
}
