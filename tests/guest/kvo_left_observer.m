// sdk: 10.6
#import <Foundation/Foundation.h>
#include <stdio.h>

static int freed, told;

@interface Subject : NSObject { int value; }
@end
@implementation Subject
- (void)setValue:(int)v { value = v; }
- (void)dealloc
{
    ++freed;
    [super dealloc];
}
@end

@interface Watcher : NSObject
@end
@implementation Watcher
- (void)observeValueForKeyPath:(NSString *)path ofObject:(id)object change:(NSDictionary *)change context:(void *)context { ++told; }
@end

/* an object that somebody still observes goes away with a line in the log, not with an exception */
int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    Watcher *watcher = [[Watcher alloc] init];
    for (int k = 0; k < 3; ++k) {
        Subject *s = [[Subject alloc] init];
        [s addObserver:watcher forKeyPath:@"value" options:0 context:NULL];
        [s setValue:k];
        @try {
            [s release];
            printf("released, %d freed, %d told\n", freed, told);
        } @catch (NSException *e) {
            printf("%s\n", [[e name] UTF8String]);
        }
    }
    NSMutableDictionary *system = [[NSMutableDictionary alloc] init];
    [system addObserver:watcher forKeyPath:@"key" options:0 context:NULL];
    [system setObject:@"a" forKey:@"key"];
    @try {
        [system release];
        printf("dictionary released, %d told\n", told);
    } @catch (NSException *e) {
        printf("%s\n", [[e name] UTF8String]);
    }
    [pool release];
    return 0;
}
