// A thread that never empties its autorelease pool sends messages that take or return fractions and structures: what is made to pass
// them on is given back each time. What the methods return stays until the pool is emptied, and exceptions get through.
#import <Foundation/Foundation.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>

enum { ROUNDS = 100000, MOST = 20 };

/* what the process takes in all; newer than the SDK */
static int megabytes(void)
{
    enum { VM_INFO = 22, FOOTPRINT = 36 };
    natural_t info[256];
    mach_msg_type_number_t count = 256;
    return task_info(mach_task_self(), VM_INFO, (task_info_t)info, &count) ? -1 : (int)(info[FOOTPRINT + 1] << 12 | info[FOOTPRINT] >> 20);
}

static int gone;
@interface Late : NSObject
@end
@implementation Late
- (void)dealloc { ++gone; [super dealloc]; }
@end

static void *work(void *unused)
{
    (void)unused;
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSNumber *number = [[NSNumber alloc] initWithDouble:2.5];
    NSValue *value = [[NSValue valueWithRange:NSMakeRange(3, 4)] retain];
    NSDate *date = [[NSDate alloc] initWithTimeIntervalSinceReferenceDate:1000];
    double sum = 0;
    for (int k = 0; k < 100; ++k) sum += [number doubleValue];
    int before = megabytes();
    unsigned long ranges = 0;
    for (int k = 0; k < ROUNDS; ++k) {
        sum += [number doubleValue];
        ranges += [value rangeValue].length;
        sum += [date timeIntervalSinceReferenceDate] > 999;
    }
    int more = megabytes() - before;
    printf("sum %.1f, ranges %lu: %s\n", sum, ranges, more < MOST ? "no growth" : "grows");
    fprintf(stderr, "%d MB more\n", more);

    NSArray *array = [NSArray arrayWithObject:[[[Late alloc] init] autorelease]];
    NSDate *later = [date performSelector:@selector(description)] ? [NSDate dateWithTimeInterval:5 sinceDate:date] : nil;
    printf("returned: %.0f, objects %lu, gone %d\n", [later timeIntervalSinceReferenceDate], (unsigned long)[array count], gone);
    for (int k = 0; k < 3; ++k) {
        @try {
            [@"short" substringWithRange:NSMakeRange(4, 9)];
            printf("no exception\n");
        } @catch (NSException *e) {
            printf("%s\n", [[e name] UTF8String]);
        }
    }
    [pool drain];
    printf("pool emptied, gone %d\n", gone);
    [number release];
    [value release];
    [date release];
    return NULL;
}

int main(void)
{
    pthread_t thread;
    pthread_create(&thread, NULL, work, NULL);
    pthread_join(thread, NULL);
    return 0;
}
