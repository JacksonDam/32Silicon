// sdk: 10.6
// Properties and protocols made while the program runs, and methods sent on to the forwarding machinery by hand.
#import <Foundation/Foundation.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <string.h>

#if !__LP64__
typedef struct { const char *name, *value; } objc_property_attribute_t;
BOOL class_addProperty(Class cls, const char *name, const objc_property_attribute_t *attributes, unsigned int count);
void class_replaceProperty(Class cls, const char *name, const objc_property_attribute_t *attributes, unsigned int count);
Protocol *objc_allocateProtocol(const char *name);
void objc_registerProtocol(Protocol *proto);
void protocol_addMethodDescription(Protocol *proto, SEL name, const char *types, BOOL required, BOOL instance);
void protocol_addProtocol(Protocol *proto, Protocol *addition);
void object_setIvarWithStrongDefault(id object, Ivar variable, id value);
Ivar object_setInstanceVariableWithStrongDefault(id object, const char *name, void *value);
objc_property_t *protocol_copyPropertyList2(Protocol *proto, unsigned int *count, BOOL required, BOOL instance);
void protocol_addProperty(Protocol *proto, const char *name, const objc_property_attribute_t *attributes, unsigned int count, BOOL required, BOOL instance);
#endif

typedef struct { int a, b, c, d, e; } Five;

@interface Target : NSObject
@end
@implementation Target
- (int)add:(int)a to:(int)b { return a + b; }
- (Five)five { Five f = {1, 2, 3, 4, 5}; return f; }
@end

@interface Relay : NSObject
@property (assign) int size;
@end
@implementation Relay
@dynamic size;
- (int)add:(int)a to:(int)b { return -1; }
- (Five)five { Five f = {0}; return f; }
- (NSMethodSignature *)methodSignatureForSelector:(SEL)sel
{
    return [super methodSignatureForSelector:sel] ?: [Target instanceMethodSignatureForSelector:sel];
}
- (void)forwardInvocation:(NSInvocation *)call
{
    printf("forwarding %s\n", sel_getName([call selector]));
    [call invokeWithTarget:[[[Target alloc] init] autorelease]];
}
@end

@interface Holder : NSObject {
@public
    id held;
}
@end
@implementation Holder
@end

static void show(Class cls, const char *name)
{
    objc_property_t p = class_getProperty(cls, name);
    printf("%s: %s\n", name, p ? property_getAttributes(p) : "none");
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    const objc_property_attribute_t color[] = {{"T", "@\"NSString\""}, {"C", ""}, {"V", "_color"}}, wide[] = {{"T", "q"}, {"R", ""}};
    printf("added %d", class_addProperty([Relay class], "color", color, 3));
    printf(", again %d", class_addProperty([Relay class], "color", wide, 2));
    printf(", one it has %d\n", class_addProperty([Relay class], "size", wide, 2));
    show([Relay class], "color");
    class_replaceProperty([Relay class], "color", wide, 2);
    class_replaceProperty([Relay class], "width", wide, 2);
    show([Relay class], "color");
    show([Relay class], "width");
    unsigned count = 0;
    free(class_copyPropertyList([Relay class], &count));
    printf("%u properties\n", count);

    Protocol *made = objc_allocateProtocol("MadeHere");
    protocol_addMethodDescription(made, @selector(add:to:), "i16@0:4i8i12", YES, YES);
    protocol_addMethodDescription(made, @selector(five), "v8@0:4", NO, YES);
    protocol_addMethodDescription(made, @selector(alloc), "@8@0:4", YES, NO);
    protocol_addProtocol(made, @protocol(NSCopying));
    protocol_addProperty(made, "wide", wide, 2, YES, YES);
    printf("before: %d\n", objc_getProtocol("MadeHere") != nil);
    objc_registerProtocol(made);
    printf("after: %d, name %s, taken %d\n", objc_getProtocol("MadeHere") == made, protocol_getName(made), objc_allocateProtocol("MadeHere") == nil);
    struct objc_method_description d = protocol_getMethodDescription(made, @selector(add:to:), YES, YES);
    printf("%s %s\n", sel_getName(d.name), d.types);
    printf("optional %d %d, class %d\n", protocol_getMethodDescription(made, @selector(five), NO, YES).name != NULL,
           protocol_getMethodDescription(made, @selector(five), YES, YES).name != NULL,
           protocol_getMethodDescription(made, @selector(alloc), YES, NO).name != NULL);
    printf("copying %d, wide %s\n", protocol_conformsToProtocol(made, @protocol(NSCopying)),
           property_getAttributes(protocol_getProperty(made, "wide", YES, YES)));
    printf("adopted %d %d\n", class_addProtocol([Relay class], made), [[[[Relay alloc] init] autorelease] conformsToProtocol:made]);

    Relay *relay = [[Relay alloc] init];
    printf("direct %d\n", [relay add:3 to:4]);
    Method add = class_getInstanceMethod([Relay class], @selector(add:to:));
    IMP old = method_setImplementation(add, (IMP)_objc_msgForward);
    printf("forwarded %d\n", [relay add:3 to:4]);
    printf("no method is the forwarder %d\n", class_getMethodImplementation([Relay class], NSSelectorFromString(@"nothingLikeThis")) == (IMP)_objc_msgForward);
    method_setImplementation(add, old);
    printf("direct %d\n", [relay add:3 to:4]);
#if !__arm64__
    method_setImplementation(class_getInstanceMethod([Relay class], @selector(five)), (IMP)_objc_msgForward_stret);
#else
    method_setImplementation(class_getInstanceMethod([Relay class], @selector(five)), (IMP)_objc_msgForward);
#endif
    Five f = [relay five];
    printf("structure %d %d %d %d %d\n", f.a, f.b, f.c, f.d, f.e);
    [relay release];

    objc_property_t *properties = protocol_copyPropertyList2(made, &count, YES, YES);
    printf("required of the instance %u %s\n", count, count ? property_getName(properties[0]) : "");
    free(properties);
    printf("optional %d", protocol_copyPropertyList2(made, &count, NO, YES) != NULL);
    printf(" %u\n", count);

    Holder *holder = [[Holder alloc] init];
    NSObject *kept = [[NSObject alloc] init];
    object_setIvarWithStrongDefault(holder, class_getInstanceVariable([Holder class], "held"), kept);
    printf("kept %d %d\n", (int)[kept retainCount], holder->held == kept);
    printf("by name %d", object_setInstanceVariableWithStrongDefault(holder, "held", nil) == class_getInstanceVariable([Holder class], "held"));
    printf(" %d %d, no such %d\n", (int)[kept retainCount], holder->held == nil, object_setInstanceVariableWithStrongDefault(holder, "other", kept) != NULL);
    [kept release];
    [holder release];
    [pool release];
    return 0;
}
