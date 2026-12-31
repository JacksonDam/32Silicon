// link: -fno-objc-arc -framework AppKit
// also: SDK10.6 -mmacosx-version-min=10.6 -Xclang -fobjc-dispatch-method=non-legacy
// Class data and calls as compilers of 2009 wrote them.
#import <Cocoa/Cocoa.h>
#import <objc/runtime.h>
#import <objc/message.h>

@interface Old : NSObject <NSCopying> {
    id kept;
    int count;
    BOOL flag;
}
@property(retain) id kept;
@property(getter=isFlag) BOOL flag;
@end

@implementation Old
@synthesize kept, flag;
- (id)copyWithZone:(NSZone *)z
{
    Old *o = NSCopyObject(self, 0, z);
    o->kept = [kept copyWithZone:z];
    o->count = count + 1;
    return o;
}
- (int)count { return count; }
- (BOOL)mask:(int)m { return (BOOL)(0x18 & m); }
- (Class)isaOfMine { return self->isa; }
- (void)dealloc { printf("dealloc %d\n", count); [kept release]; [super dealloc]; }
- (void)finalize { [super finalize]; }
@end

@interface OldCell : NSTextFieldCell { float inset; } @end
@implementation OldCell
- (id)initTextCell:(NSString *)s { if ((self = [super initTextCell:s])) inset = 2.5f; return self; }
- (NSRect)titleRectForBounds:(NSRect)r { return NSInsetRect(r, inset, inset); }
- (float)inset { return inset; }
@end

@interface OldView : NSView { int mine; } @end
@implementation OldView
- (id)initWithFrame:(NSRect)r { if ((self = [super initWithFrame:r])) mine = 12; return self; }
- (int)mine { return mine; }
@end

static int with_function(id a, id b, void *context) { return [a intValue] < [b intValue] ? 1 : -1; }
static void each(const void *value, void *context) { *(int *)context += [(id)value intValue]; }

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    Old *a = [[Old alloc] init];
    a.kept = @"text";
    a.flag = YES;
    Old *b = [a copy];
    printf("%d %d %s %d\n", [a count], [b count], [b.kept UTF8String], b.isFlag);
    printf("%d %d\n", [a mask:0x10] != 0, [a mask:1] != 0);
    printf("isa %d\n", object_getClass(a) == [Old class]);
    [a release];
    [b release];
    OldCell *c = [[[OldCell alloc] initTextCell:@"cell"] autorelease];
    printf("%g %s %s\n", [c inset], [[c stringValue] UTF8String], [NSStringFromRect([c titleRectForBounds:NSMakeRect(0, 0, 50, 20)]) UTF8String]);
    OldView *v = [[[OldView alloc] initWithFrame:NSMakeRect(1, 2, 3, 4)] autorelease];
    printf("%d\n", [v mine]);
    NSArray *n = [NSArray arrayWithObjects:[NSNumber numberWithInt:1], [NSNumber numberWithInt:3], [NSNumber numberWithInt:2], nil];
    printf("%s\n", [[[n sortedArrayUsingFunction:(NSInteger (*)(id, id, void *))with_function context:NULL] componentsJoinedByString:@" "] UTF8String]);
    int sum = 0;
    CFArrayApplyFunction((CFArrayRef)n, CFRangeMake(0, 3), each, &sum);
    printf("%d\n", sum);
    NS_DURING
        [NSException raise:NSGenericException format:@"%@ %d", @"old", 9];
    NS_HANDLER
        printf("%s\n", [[localException reason] UTF8String]);
    NS_ENDHANDLER
    NSMethodSignature *s = [[[[Old alloc] init] autorelease] methodSignatureForSelector:@selector(mask:)];
    printf("%lu\n", (unsigned long)[s numberOfArguments]);
    [pool release];
    return 0;
}
