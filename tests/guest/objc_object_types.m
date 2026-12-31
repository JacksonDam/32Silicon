// sdk: 10.6
#import <Foundation/Foundation.h>
#include <stdio.h>
#include <string.h>

/* GCC 4 wrote the type of an object pointer like that of this structure */
struct Thing {
    Class isa;
    id one, two;
};

@interface Taker : NSObject
- (void)take:(struct Thing *)thing;
- (struct Thing *)give:(struct Thing *)thing number:(int)number;
@end

@implementation Taker
- (void)take:(struct Thing *)thing { printf("taken: %s\n", [(id)thing UTF8String]); }
- (struct Thing *)give:(struct Thing *)thing number:(int)number
{
    printf("given: %s, %d\n", [(id)thing UTF8String], number);
    return thing;
}
@end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    Taker *taker = [[Taker alloc] init];
    NSArray *all = [NSArray arrayWithObjects:taker, nil];
    [all makeObjectsPerformSelector:@selector(take:) withObject:@"text"];
    NSMethodSignature *signature = [taker methodSignatureForSelector:@selector(give:number:)];
    NSInvocation *call = [NSInvocation invocationWithMethodSignature:signature];
    id text = @"other", back = nil;
    int number = 7;
    [call setSelector:@selector(give:number:)];
    [call setArgument:&text atIndex:2];
    [call setArgument:&number atIndex:3];
    [call invokeWithTarget:taker];
    [call getReturnValue:&back];
    printf("the same back: %d\n", back == text);
    printf("size %u\n", (unsigned)[signature frameLength]);
    [taker release];
    [pool release];
    return 0;
}
