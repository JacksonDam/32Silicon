// sdk: 10.6
// The types given for the new code of a system method do not have to be right: the system passes what the method takes.
#import <AppKit/AppKit.h>
#import <objc/message.h>
#import <objc/runtime.h>

static void (*old_size)(id, SEL, NSSize);
static BOOL (*old_equal)(id, SEL, id);

static void new_size(id self, SEL _cmd, NSSize size)
{
    printf(" %.0fx%.0f", size.width, size.height);
    old_size(self, _cmd, size);
}

static BOOL new_equal(id self, SEL _cmd, id other)
{
    printf(" %s", [NSStringFromClass([other class]) UTF8String]);
    return old_equal(self, _cmd, other);
}

static void new_origin(id self, SEL _cmd, NSPoint origin)
{
    struct objc_super up = {self, [NSView class]};
    printf(" %.0f,%.0f", origin.x, origin.y);
    ((void (*)(struct objc_super *, SEL, NSPoint))objc_msgSendSuper)(&up, _cmd, origin);
}

static void field_size(id self, SEL _cmd, NSSize size)
{
    struct objc_super up = {self, [NSTextField class]};
    printf(" %.0fx%.0f", size.width, size.height);
    ((void (*)(struct objc_super *, SEL, NSSize))objc_msgSendSuper)(&up, _cmd, size);
}

@interface Lamp : NSObject
@end
@implementation Lamp
@end

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    static const char *const given[] = {NULL, "v@:", "v@:@", ""};
    SEL size = @selector(setFrameSize:), equal = @selector(isEqual:), origin = @selector(setFrameOrigin:);
    Class inheriting[] = {[NSProgressIndicator class], [NSColorWell class], [NSBox class], [NSImageView class]};
    for (int k = 0; k < 4; ++k) {
        NSView *view = [[[NSView alloc] initWithFrame:NSMakeRect(0, 0, 10, 10)] autorelease];
        Lamp *lamp = [[Lamp new] autorelease], *other = [[Lamp new] autorelease];
        printf("%s:", given[k] ? given[k] : "none");
        old_size = (void *)class_replaceMethod([NSView class], size, (IMP)new_size, given[k]);
        [view setFrame:NSMakeRect(0, 0, 33, 44)];
        printf(", width %.0f, its types stay %d;", [view frame].size.width,
               strlen(method_getTypeEncoding(class_getInstanceMethod([NSView class], size))) > 5);
        class_replaceMethod([NSView class], size, (IMP)old_size, given[k]);
        old_equal = (void *)class_replaceMethod([NSObject class], equal, (IMP)new_equal, given[k]);
        printf(" found %d;", [[NSArray arrayWithObject:lamp] containsObject:other]);
        class_replaceMethod([NSObject class], equal, (IMP)old_equal, given[k]);

        NSView *made = [[[inheriting[k] alloc] initWithFrame:NSMakeRect(0, 0, 20, 20)] autorelease];
        class_replaceMethod(inheriting[k], origin, (IMP)new_origin, given[k]);
        [made setFrame:NSMakeRect(5, 6, 20, 20)];
        printf(", at %.0f\n", [made frame].origin.x);
    }
    for (int k = 0; k < 2; ++k) {
        Class cls = objc_allocateClassPair([NSTextField class], k ? "SecondField" : "FirstField", 0);
        if (!k) class_addMethod(cls, size, (IMP)field_size, given[k]);
        objc_registerClassPair(cls);
        if (k) class_addMethod(cls, size, (IMP)field_size, given[k]);
        NSTextField *field = [[[cls alloc] initWithFrame:NSMakeRect(0, 0, 9, 9)] autorelease];
        printf("%s:", class_getName(cls));
        [field setFrame:NSMakeRect(0, 0, 21, 22)];
        printf(", width %.0f\n", [field frame].size.width);
    }
    [pool release];
    return 0;
}
