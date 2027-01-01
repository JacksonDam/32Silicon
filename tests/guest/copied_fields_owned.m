// sdk: 10.6
// The usual copyWithZone: of a subclass of NSCell, NSImage, NSImageRep and NSAnimation: super copies the fields with
// NSCopyObject (NSObject.h), the subclass retains its objects. Two levels deep, and with the copy made on another thread.
#import <Cocoa/Cocoa.h>

static int alive;
@interface Tracked : NSObject
@end
@implementation Tracked
- (id)init
{
    self = [super init];
    ++alive;
    return self;
}
- (void)dealloc
{
    --alive;
    [super dealloc];
}
@end

#define SUBCLASSES(NAME, PARENT)                                                        \
    @interface NAME : PARENT { @public Tracked *owned; int number, given; }             \
    @end                                                                                \
    @implementation NAME                                                                \
    - (id)copyWithZone:(NSZone *)zone                                                   \
    {                                                                                   \
        NAME *copy = [super copyWithZone:zone];                                         \
        copy->given = copy->owned == owned && copy->number == number;                   \
        copy->owned = [owned retain];                                                   \
        return copy;                                                                    \
    }                                                                                   \
    - (void)dealloc                                                                     \
    {                                                                                   \
        [owned release];                                                                \
        [super dealloc];                                                                \
    }                                                                                   \
    @end                                                                                \
    @interface NAME##Deep : NAME { @public Tracked *second; int deep; }                 \
    @end                                                                                \
    @implementation NAME##Deep                                                          \
    - (id)copyWithZone:(NSZone *)zone                                                   \
    {                                                                                   \
        NAME##Deep *copy = [super copyWithZone:zone];                                   \
        [copy->second retain];                                                          \
        return copy;                                                                    \
    }                                                                                   \
    - (void)dealloc                                                                     \
    {                                                                                   \
        [second release];                                                               \
        [super dealloc];                                                                \
    }                                                                                   \
    @end

SUBCLASSES(OwnCell, NSButtonCell)
SUBCLASSES(OwnImage, NSImage)
SUBCLASSES(OwnRep, NSImageRep)
SUBCLASSES(OwnAnimation, NSAnimation)

@interface Copier : NSObject { @public id object, copy; NSConditionLock *lock; }
@end
@implementation Copier
- (void)run:(id)unused
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    copy = [object copy];
    [pool release];
    [lock lock];
    [lock unlockWithCondition:1];
}
@end

static id copied(id object, BOOL elsewhere)
{
    if (!elsewhere) return [object copy];
    Copier *copier = [[[Copier alloc] init] autorelease];
    copier->object = object;
    copier->lock = [[[NSConditionLock alloc] initWithCondition:0] autorelease];
    [NSThread detachNewThreadSelector:@selector(run:) toTarget:copier withObject:nil];
    [copier->lock lockWhenCondition:1];
    [copier->lock unlock];
    return copier->copy;
}

#define TRY(NAME, MAKE)                                                                                                       \
    do {                                                                                                                      \
        NAME##Deep *first = MAKE;                                                                                             \
        first->owned = [[Tracked alloc] init];                                                                                \
        first->second = [[Tracked alloc] init];                                                                               \
        first->number = 5;                                                                                                    \
        first->deep = 6;                                                                                                      \
        NAME##Deep *copy = copied(first, elsewhere);                                                                          \
        printf("%s%s: given by super %d, number %d, deep %d, ", #NAME, elsewhere ? " on another thread" : "", copy->given,    \
               copy->number, copy->deep);                                                                                     \
        printf("counts %d %d, ", (int)[first->owned retainCount], (int)[first->second retainCount]);                          \
        [first release];                                                                                                      \
        printf("alive %d, ", alive);                                                                                          \
        [copy release];                                                                                                       \
        printf("then %d\n", alive);                                                                                           \
    } while (0)

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    int elsewhere;
    for (elsewhere = 0; elsewhere < 2; ++elsewhere) {
        TRY(OwnCell, [[OwnCellDeep alloc] initTextCell:@"x"]);
        TRY(OwnImage, [[OwnImageDeep alloc] initWithSize:NSMakeSize(4, 4)]);
        TRY(OwnRep, [[OwnRepDeep alloc] init]);
        TRY(OwnAnimation, ([[OwnAnimationDeep alloc] initWithDuration:1 animationCurve:NSAnimationLinear]));
    }
    [pool release];
    return 0;
}
