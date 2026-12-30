// sdk: 10.6
// A replaced method of a system class: classes below it that have other code for the message keep theirs, and reach the
// replacement through super only.
#import <AppKit/AppKit.h>
#import <objc/message.h>
#import <objc/runtime.h>

static int hits, view_hits, control_hits, depth;

@interface NSObject (Replacement)
- (NSString *)other_description;
- (BOOL)other_isEqual:(id)object;
- (id)other_self;
@end

@implementation NSObject (Replacement)
- (NSString *)other_description { ++hits; return [self other_description]; }
- (BOOL)other_isEqual:(id)object { ++hits; return [self other_isEqual:object]; }
- (id)other_self { ++hits; return [self other_self]; }
@end

@interface NSString (Replacement)
- (NSUInteger)other_length;
@end

@implementation NSString (Replacement)
- (NSUInteger)other_length { ++hits; return [self other_length]; }
@end

@interface NSCell (Replacement)
- (NSSize)other_cellSize;
@end

@implementation NSCell (Replacement)
- (NSSize)other_cellSize
{
    NSSize size = [self other_cellSize];
    ++hits;
    return size;
}
@end

@interface Panel : NSView
@end

@implementation Panel
- (void)setFrameSize:(NSSize)size
{
    printf("panel, ");
    [super setFrameSize:size];
}
- (NSString *)description { return [@"panel: " stringByAppendingString:[[super description] substringToIndex:1]]; }
@end

@interface Lamp : NSObject
@end

@implementation Lamp
@end

static void exchange(Class c, SEL a, SEL b)
{
    method_exchangeImplementations(class_getInstanceMethod(c, a), class_getInstanceMethod(c, b));
}

static void (*view_size)(id, SEL, NSSize), (*control_size)(id, SEL, NSSize);

static void new_view_size(id self, SEL _cmd, NSSize size)
{
    ++view_hits;
    if (++depth < 20) view_size(self, _cmd, size);
    --depth;
}

static void new_control_size(id self, SEL _cmd, NSSize size)
{
    ++control_hits;
    if (++depth < 20) control_size(self, _cmd, size);
    --depth;
}

static float new_float_value(id self, SEL _cmd) { ++hits; return 2.5f; }
static BOOL new_enabled(id self, SEL _cmd) { ++hits; return NO; }
static short new_short_value(id self, SEL _cmd) { ++hits; return -7; }
static void new_perform(id self, SEL _cmd) { [NSException raise:@"Refused" format:@"no %d", 5]; }

static NSString *new_format(id self, SEL _cmd, NSString *format, ...)
{
    va_list list;
    va_start(list, format);
    NSString *made = [[[NSString alloc] initWithFormat:format arguments:list] autorelease];
    va_end(list);
    ++hits;
    return [made stringByAppendingString:@"!"];
}

static void overridden(void)
{
    NSString *text = [NSString stringWithFormat:@"%d apples", 12], *same = [NSString stringWithFormat:@"%d apples", 12];
    NSArray *array = [NSArray arrayWithObjects:@"a", nil];
    NSNumber *number = [NSNumber numberWithInt:5];
    Lamp *lamp = [[Lamp new] autorelease];
    Panel *panel = [[[Panel alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)] autorelease];

    exchange([NSObject class], @selector(description), @selector(other_description));
    printf("array %d", [[array description] hasPrefix:@"("]);
    printf(", number %s", [[number description] UTF8String]);
    printf(", string %s: hits %d\n", [[text description] UTF8String], hits);
    printf("object %d", [[lamp description] hasPrefix:@"<Lamp"]);
    printf(", from the system %d", [[NSString stringWithFormat:@"%@", lamp] hasPrefix:@"<Lamp"]);
    printf(", panel %s: hits %d\n", [[panel description] UTF8String], hits);
    IMP of_array = [NSArray instanceMethodForSelector:@selector(description)], of_lamp = [Lamp instanceMethodForSelector:@selector(description)];
    printf("different code %d, %d\n", of_array != of_lamp, [array methodForSelector:@selector(description)] != of_lamp);
    printf("the lamp's is the replacement %d\n", of_lamp == class_getMethodImplementation([NSObject class], @selector(description)));
    exchange([NSObject class], @selector(description), @selector(other_description));

    hits = 0;
    exchange([NSObject class], @selector(isEqual:), @selector(other_isEqual:));
    printf("equal strings %d, numbers %d: hits %d\n", [text isEqual:same], [number isEqual:[NSNumber numberWithInt:5]], hits);
    printf("found %d, lamp %d: hits %d\n", (int)[[NSArray arrayWithObjects:text, @"b", nil] indexOfObject:same], [lamp isEqual:lamp], hits);
    exchange([NSObject class], @selector(isEqual:), @selector(other_isEqual:));

    hits = 0;
    exchange([NSString class], @selector(length), @selector(other_length));
    printf("length %d: hits %d\n", (int)[text length], hits);
    exchange([NSString class], @selector(length), @selector(other_length));

    NSCell *cell = [[[NSTextFieldCell alloc] initTextCell:@"abc"] autorelease];
    NSSize before = [cell cellSize];
    exchange([NSCell class], @selector(cellSize), @selector(other_cellSize));
    printf("cell size the same %d: hits %d\n", NSEqualSizes(before, [cell cellSize]), hits);
    exchange([NSCell class], @selector(cellSize), @selector(other_cellSize));
}

static void levels(void)
{
    SEL size = @selector(setFrameSize:);
    view_size = (void *)class_getMethodImplementation([NSView class], size);
    class_replaceMethod([NSView class], size, (IMP)new_view_size, "v@:{_NSSize=ff}");
    control_size = (void *)class_getMethodImplementation([NSButton class], size);
    class_replaceMethod([NSButton class], size, (IMP)new_control_size, "v@:{_NSSize=ff}");
    NSButton *button = [[[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 50, 20)] autorelease];
    NSSlider *slider = [[[NSSlider alloc] initWithFrame:NSMakeRect(0, 0, 50, 20)] autorelease];
    Panel *panel = [[[Panel alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)] autorelease];
    view_hits = control_hits = 0;
    [button setFrameSize:NSMakeSize(60, 30)];
    printf("button %d %d, %.0f", control_hits, view_hits, [button frame].size.width);
    [button setFrame:NSMakeRect(0, 0, 70, 30)];
    printf(", from the system %d %d, %.0f\n", control_hits, view_hits, [button frame].size.width);
    view_hits = control_hits = 0;
    [slider setFrame:NSMakeRect(0, 0, 70, 30)];
    printf("slider %d %d, %.0f\n", control_hits, view_hits, [slider frame].size.width);
    view_hits = 0;
    [panel setFrame:NSMakeRect(0, 0, 70, 30)];
    printf("%d %d, %.0f\n", control_hits, view_hits, [panel frame].size.width);
    class_replaceMethod([NSButton class], size, (IMP)control_size, "v@:{_NSSize=ff}");
    class_replaceMethod([NSView class], size, (IMP)view_size, "v@:{_NSSize=ff}");
    view_hits = control_hits = 0;
    [button setFrame:NSMakeRect(0, 0, 80, 30)];
    printf("put back %d %d, %.0f\n", control_hits, view_hits, [button frame].size.width);
}

static void from_the_system(void)
{
    NSButton *button = [[[NSButton alloc] initWithFrame:NSMakeRect(0, 0, 50, 20)] autorelease];
    NSNumber *number = [NSNumber numberWithInt:5];
    hits = 0;
    IMP old = class_replaceMethod([NSControl class], @selector(floatValue), (IMP)new_float_value, "f@:");
    printf("float %.2f", [[button valueForKey:@"floatValue"] floatValue]);
    class_replaceMethod([NSControl class], @selector(floatValue), old, "f@:");
    old = class_replaceMethod([NSControl class], @selector(isEnabled), (IMP)new_enabled, "c@:");
    printf(", enabled %d", [[button valueForKey:@"enabled"] boolValue]);
    class_replaceMethod([NSControl class], @selector(isEnabled), old, "c@:");
    printf(", then %d", [[button valueForKey:@"enabled"] boolValue]);
    old = class_replaceMethod(object_getClass(number), @selector(shortValue), (IMP)new_short_value, "s@:");
    printf(", short %d: hits %d\n", [[number valueForKey:@"shortValue"] intValue], hits);
    class_replaceMethod(object_getClass(number), @selector(shortValue), old, "s@:");

    old = class_replaceMethod([NSView class], @selector(updateTrackingAreas), (IMP)new_perform, "v@:");
    @try {
        [[NSArray arrayWithObject:button] makeObjectsPerformSelector:@selector(updateTrackingAreas)];
        printf("nothing raised\n");
    } @catch (NSException *e) {
        printf("raised %s, %s\n", [[e name] UTF8String], [[e reason] UTF8String]);
    }
    class_replaceMethod([NSView class], @selector(updateTrackingAreas), old, "v@:");

    hits = 0;
    Class strings = object_getClass([NSString class]);
    old = class_replaceMethod(strings, @selector(stringWithFormat:), (IMP)new_format, "@@:@");
    printf("%s", [[NSString stringWithFormat:@"%d and %.1f", 3, 1.5] UTF8String]);
    printf(", old %s: hits %d\n", [((NSString *(*)(id, SEL, NSString *, ...))old)([NSString class], @selector(stringWithFormat:), @"%d and %.1f", 3, 1.5) UTF8String], hits);
    printf("%d %d\n", [[[NSDate dateWithTimeIntervalSince1970:0] description] hasPrefix:@"1970-01-01"],
           [[[NSArray arrayWithObject:@"x"] description] length] > 3);
    class_replaceMethod(strings, @selector(stringWithFormat:), old, "@@:@");

    Class arrays = object_getClass([NSArray class]);
    old = class_getMethodImplementation(arrays, @selector(arrayWithObjects:));
    printf("list %s\n", [[((NSArray *(*)(id, SEL, id, ...))old)([NSArray class], @selector(arrayWithObjects:), @"a", @"b", @"c", nil) componentsJoinedByString:@"+"] UTF8String]);
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    overridden();
    levels();
    from_the_system();
    [pool release];
    return 0;
}
