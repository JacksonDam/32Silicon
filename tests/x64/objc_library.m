// link: -fno-objc-arc -framework AppKit -Wl,-U,_OBJC_CLASS_$_NSClassOfNoSystem -Wl,-U,_OBJC_METACLASS_$_NSClassOfNoSystem
// library: shapes.m
// also: -mmacosx-version-min=10.9
// also: -mmacosx-version-min=14.0
// Classes of the program and of its library, and classes that the system does not have.
#import "shapes.h"
#import <objc/runtime.h>

@interface NSView (Shapes)
- (NSString *)kindOfShape;
@end

@interface Round : Shape <ShapeOwner> {
    double radius;
    int number;
}
@end

@implementation Round
+ (void)load { printf("program load\n"); }
- (id)initWithFrame:(NSRect)r
{
    if ((self = [super initWithFrame:r])) {
        corners = 0;
        radius = 7.5;
        number = 9;
        [self setOwner:self];
    }
    return self;
}
- (NSString *)title { return [[super title] stringByAppendingFormat:@", radius %g, %d, %g", radius, number, weight]; }
- (NSString *)kindOfShape { return [@"round, not a " stringByAppendingString:[super kindOfShape]]; }
- (void)shape:(id)s changed:(NSRect)r { printf("changed %d %s\n", s == self, [NSStringFromRect(r) UTF8String]); }
@end

@implementation Shape (Program)
- (NSString *)fromProgram { return [NSString stringWithFormat:@"%d by category", corners]; }
@end

__attribute__((weak_import)) @interface NSClassOfNoSystem : NSObject @end
@interface OfNoSystem : NSClassOfNoSystem @end
@implementation OfNoSystem
- (int)number { return 1; }
@end
@implementation NSClassOfNoSystem (Program)
- (int)another { return 2; }
@end

__attribute__((constructor)) static void begin(void) { printf("program begins\n"); }

int main(void)
{
    @autoreleasepool {
        Round *r = [[Round alloc] initWithFrame:NSMakeRect(1, 2, 30, 40)];
        printf("%s | %s | %s\n", [[r title] UTF8String], [[r kindOfShape] UTF8String], [[r fromProgram] UTF8String]);
        [r change];
        printf("%d %s\n", [Shape made], [ShapeName UTF8String]);
        printf("%d %d\n", [NSClassOfNoSystem class] == Nil, objc_getClass("OfNoSystem") == Nil);
        printf("%s\n", [[[[NSBundle bundleForClass:[Shape class]] bundlePath] lastPathComponent] UTF8String]);
        printf("%s\n", [[[NSString stringWithUTF8String:class_getImageName([Shape class])] lastPathComponent] UTF8String]);
        printf("%s\n", [[[NSString stringWithUTF8String:class_getImageName([Round class])] lastPathComponent] UTF8String]);
        unsigned count = 0;
        const char **names = objc_copyClassNamesForImage(class_getImageName([Round class]), &count);
        for (unsigned k = 0; k < count; ++k) printf("in the program: %s\n", names[k]);
        free(names);
        for (id c in @[[Shape class], [Round class]]) {
            Ivar *list = class_copyIvarList(c, &count);
            for (unsigned k = 0; k < count; ++k) printf("%s %s, ", ivar_getName(list[k]), ivar_getTypeEncoding(list[k]));
            printf("\n");
            free(list);
        }
    }
    return 0;
}
