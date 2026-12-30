// framework: Foundation
// target: 10.6
// forwardingTargetForSelector: names another object, of the program's or of Foundation's, that answers the message instead.
#import <Foundation/Foundation.h>
#include <stdio.h>

typedef struct { int a, b, c, d; } four;

@interface Worker : NSObject
@end
@implementation Worker
- (int)add:(int)a to:(int)b { return a + b; }
- (four)fourFrom:(int)a { four r = {a, a + 1, a + 2, a + 3}; return r; }
- (double)half:(double)x { return x / 2; }
- (long long)big:(long long)x { return x * 3; }
- (NSString *)raise { [NSException raise:@"Tired" format:@"worker"]; return nil; }
@end

@interface Front : NSObject {
    Worker *worker;
    NSString *text;
}
@end
@implementation Front
- (id)init
{
    if ((self = [super init])) {
        worker = [[Worker alloc] init];
        text = [[NSString alloc] initWithFormat:@"%s", "a Text"];
    }
    return self;
}
- (id)forwardingTargetForSelector:(SEL)sel
{
    if ([worker respondsToSelector:sel]) return worker;
    if ([text respondsToSelector:sel]) return text;
    return [super forwardingTargetForSelector:sel];
}
- (void)dealloc
{
    [worker release];
    [text release];
    [super dealloc];
}
@end

@interface Second : NSObject
@end
@implementation Second
- (id)forwardingTargetForSelector:(SEL)sel { return [[[Front alloc] init] autorelease]; }
@end

/* a proxy that knows no signature is asked for one, and for nothing else */
@interface Unknown : NSProxy
@end
@implementation Unknown
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    printf("asked for the signature of %s\n", sel_getName(sel));
    return nil;
}
- (void)forwardInvocation:(NSInvocation *)invocation { printf("forwarded %s\n", sel_getName([invocation selector])); }
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    id front = [[Front alloc] init];
    printf("sum %d\n", [front add:2 to:3]);
    four f = [front fourFrom:7];
    printf("four %d %d %d %d\n", f.a, f.b, f.c, f.d);
    printf("half %.2f\n", [front half:7]);
    printf("big %lld\n", [front big:1LL << 40]);
    printf("text %s, %d letters\n", [[front uppercaseString] UTF8String], (int)[(NSString *)front length]);
    NSRange r = [front rangeOfString:@"Text"];
    printf("range %d %d\n", (int)r.location, (int)r.length);
    printf("twice %d\n", [(id)[[[Second alloc] init] autorelease] add:20 to:1]);
    @try {
        [(Worker *)front raise];
    } @catch (NSException *e) {
        printf("raised %s\n", [[e name] UTF8String]);
    }
    @try {
        [front performSelector:@selector(nobodyHasThis)];
    } @catch (NSException *e) {
        printf("refused %s\n", [[e name] UTF8String]);
    }
    @try {
        [(id)[Unknown alloc] count];
    } @catch (NSException *e) {
        printf("proxy %s\n", [[e name] UTF8String]);
    }
    [front release];
    [pool drain];
    return 0;
}
