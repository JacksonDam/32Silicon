// link: -fno-objc-arc -framework Foundation
// also: -mmacosx-version-min=10.9
// also: -mmacosx-version-min=14.0
// Exceptions of both languages through frames of the program and of the system.
#import <Foundation/Foundation.h>
#include <stdlib.h>

struct Guard {
    const char *name;
    explicit Guard(const char *n) : name(n) {}
    ~Guard() { printf("~%s\n", name); }
};
struct Error {
    int code;
    explicit Error(int c) : code(c) {}
    Error(const Error &e) : code(e.code) { printf("copied %d\n", code); }
    virtual ~Error() { printf("~Error %d\n", code); }
};
struct Worse : Error {
    explicit Worse(int c) : Error(c) {}
};

static int by_throwing(const void *a, const void *b)
{
    Guard g("compare");
    throw Worse(42);
}

static void raise_object(void)
{
    Guard g("raise_object");
    [NSException raise:@"Object" format:@"through C++"];
}

@interface Runner : NSObject
@property(assign) int depth;
@end
@implementation Runner
- (void)throwCxx { Guard g("throwCxx"); throw 7; }
- (void)throwObject { Guard g("throwObject"); @throw [NSException exceptionWithName:@"Thrown" reason:nil userInfo:nil]; }
- (void)nested:(id)x
{
    Guard g("nested");
    if (self.depth-- > 0) [self performSelector:@selector(nested:) withObject:x];
    else [self performSelector:NSSelectorFromString(x)];
}
@end

int main()
{
    @autoreleasepool {
        int list[4] = {4, 3, 2, 1};
        try {
            Guard g("outer");
            qsort(list, 4, sizeof(int), by_throwing);
            printf("not reached\n");
        } catch (const Error &e) {
            printf("caught %d\n", e.code);
        }
        try {
            raise_object();
        } catch (NSException *e) {
            printf("caught %s in C++\n", [[e name] UTF8String]);
        }
        Runner *r = [Runner new];
        try {
            [r performSelector:@selector(throwCxx)];
        } catch (int x) {
            printf("caught int %d\n", x);
        }
        r.depth = 2;
        @try {
            [r nested:@"throwObject"];
        } @catch (NSException *e) {
            printf("caught %s\n", [[e name] UTF8String]);
        }
        r.depth = 1;
        try {
            [r nested:@"throwCxx"];
        } catch (...) {
            printf("caught something\n");
        }
        try {
            try {
                @throw @"text";
            } catch (int) {
                printf("wrong\n");
            } catch (...) {
                printf("again\n");
                throw;
            }
        } catch (id o) {
            printf("text %d\n", [o isEqual:@"text"]);
        }
        __block int left = 3;
        NSMutableArray *names = [NSMutableArray array];
        NSThread *t = [[NSThread alloc] initWithBlock:^{
            for (; left; --left) {
                @try { [names insertObject:@"x" atIndex:100]; }
                @catch (NSException *e) { [names addObject:[e name]]; }
                @finally { [names addObject:@"finally"]; }
            }
        }];
        [t start];
        while (![t isFinished]) usleep(1000);
        printf("%s\n", [[names componentsJoinedByString:@" "] UTF8String]);
        int caught = 0;
        for (int k = 0; k < 2000; ++k) {
            @try { [r performSelector:k & 1 ? @selector(length) : @selector(description) withObject:nil]; }
            @catch (NSException *e) { ++caught; }
        }
        printf("%d\n", caught);
    }
    return 0;
}
