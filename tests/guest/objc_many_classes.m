// sdk: 10.6
#import <Foundation/Foundation.h>
#include <stdio.h>

/* iWork '09 and its frameworks have more than 4,096 classes */
@interface Member : NSObject
@end
@implementation Member
@end

#define ONE(n) @interface C##n : Member @end @implementation C##n @end
#define TEN(n) ONE(n##0) ONE(n##1) ONE(n##2) ONE(n##3) ONE(n##4) ONE(n##5) ONE(n##6) ONE(n##7) ONE(n##8) ONE(n##9)
#define HUNDRED(n) TEN(n##0) TEN(n##1) TEN(n##2) TEN(n##3) TEN(n##4) TEN(n##5) TEN(n##6) TEN(n##7) TEN(n##8) TEN(n##9)
#define THOUSAND(n) HUNDRED(n##0) HUNDRED(n##1) HUNDRED(n##2) HUNDRED(n##3) HUNDRED(n##4) HUNDRED(n##5) HUNDRED(n##6) HUNDRED(n##7) HUNDRED(n##8) HUNDRED(n##9)
THOUSAND(1)
THOUSAND(2)
THOUSAND(3)
THOUSAND(4)
THOUSAND(5)

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    int found = 0, answered = 0;
    NSMapTable *table = [NSMapTable mapTableWithStrongToStrongObjects];
    for (int k = 1000; k < 6000; ++k) {
        Class cls = NSClassFromString([NSString stringWithFormat:@"C%d", k]);
        if (!cls) continue;
        ++found;
        [table setObject:cls forKey:[cls description]];
        if ([cls class] == cls && [[[[cls alloc] init] autorelease] isKindOfClass:[Member class]]) ++answered;
    }
    printf("%d classes, %d in the table, %d make objects\n", found, (int)[table count], answered);
    [pool release];
    return 0;
}
