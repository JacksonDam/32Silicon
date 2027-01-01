// sdk: 10.6
// NSCell, NSImage, NSImageRep and NSAnimation copy an object with NSCopyObject (NSObject.h), which takes the fields of a
// subclass along: for copies the program asks for, for those its copyWithZone: gets from super, and for those AppKit makes
// (NSMatrix.h: prototype, NSTableColumn.h: dataCell).
#import <Cocoa/Cocoa.h>

#define FIELDS int number; double wide; const char *text; id shared; struct { short a, b; } pair
#define SET(o) ((o)->number = 41, (o)->wide = 2.5, (o)->text = "words", (o)->shared = NSApp, (o)->pair.a = 3, (o)->pair.b = -4)
#define SHOW(name, o) printf("%s: %d %g %s %d %d %d\n", name, (o)->number, (o)->wide, (o)->text ? (o)->text : "none", (o)->shared == NSApp, \
                             (o)->pair.a, (o)->pair.b)

@interface PlainCell : NSButtonCell { @public FIELDS; } @end
@implementation PlainCell @end

@interface DeeperCell : PlainCell { @public int deeper; } @end
@implementation DeeperCell @end

@interface OverridingCell : NSTextFieldCell { @public FIELDS; int before; } @end
@implementation OverridingCell
- (id)copyWithZone:(NSZone *)zone
{
    OverridingCell *copy = [super copyWithZone:zone];
    copy->before = copy->number;
    copy->number = 7;
    return copy;
}
@end

static int cleared;
@interface OwningCell : NSCell { @public NSMutableString *label; } @end
@implementation OwningCell
- (id)copyWithZone:(NSZone *)zone
{
    OwningCell *copy = [super copyWithZone:zone];
    [copy->label retain];
    return copy;
}
- (void)dealloc
{
    ++cleared;
    [label release];
    [super dealloc];
}
@end

@interface FieldImage : NSImage { @public FIELDS; } @end
@implementation FieldImage @end
@interface FieldRep : NSImageRep { @public FIELDS; } @end
@implementation FieldRep @end
@interface FieldBitmap : NSBitmapImageRep { @public FIELDS; } @end
@implementation FieldBitmap @end
@interface FieldAnimation : NSAnimation { @public FIELDS; } @end
@implementation FieldAnimation @end

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];

    PlainCell *plain = [[[PlainCell alloc] initTextCell:@"title"] autorelease];
    SET(plain);
    [plain setTag:12];
    PlainCell *copy = [[plain copy] autorelease];
    SHOW("cell", copy);
    printf("the copy is another %d, tag %d, title %s\n", copy != plain, (int)[copy tag], [[copy title] UTF8String]);
    copy->number = 1;
    printf("the first still has %d\n", plain->number);

    DeeperCell *deeper = [[[DeeperCell alloc] initTextCell:@""] autorelease];
    SET(deeper);
    deeper->deeper = 99;
    DeeperCell *again = [[[[deeper copy] autorelease] copy] autorelease];
    SHOW("a copy of a copy", again);
    printf("the field of the subclass %d\n", again->deeper);

    OverridingCell *overriding = [[[OverridingCell alloc] initTextCell:@""] autorelease];
    SET(overriding);
    OverridingCell *changed = [[overriding copy] autorelease];
    SHOW("with its copyWithZone:", changed);
    printf("super gave it %d\n", changed->before);

    OwningCell *owning = [[OwningCell alloc] initTextCell:@""];
    owning->label = [[NSMutableString alloc] initWithString:@"kept"];
    OwningCell *second = [owning copy];
    [owning release];
    printf("the label is %s, cleared %d\n", [second->label UTF8String], cleared);
    [second release];
    printf("cleared %d\n", cleared);

    NSMatrix *matrix = [[[NSMatrix alloc] initWithFrame:NSMakeRect(0, 0, 100, 100) mode:NSListModeMatrix prototype:plain numberOfRows:2
                                        numberOfColumns:1] autorelease];
    SHOW("a cell of a matrix", (PlainCell *)[matrix cellAtRow:1 column:0]);

    FieldImage *image = [[[FieldImage alloc] initWithSize:NSMakeSize(4, 4)] autorelease];
    SET(image);
    FieldImage *image_copy = [[image copy] autorelease];
    SHOW("image", image_copy);
    FieldRep *rep = [[[FieldRep alloc] init] autorelease];
    SET(rep);
    FieldRep *rep_copy = [[rep copy] autorelease];
    SHOW("image rep", rep_copy);
    FieldBitmap *bitmap = [[[FieldBitmap alloc] initWithBitmapDataPlanes:NULL pixelsWide:4 pixelsHigh:4 bitsPerSample:8 samplesPerPixel:4
        hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:0 bitsPerPixel:0] autorelease];
    SET(bitmap);
    FieldBitmap *bitmap_copy = [[bitmap copy] autorelease];
    SHOW("bitmap", bitmap_copy);
    FieldAnimation *animation = [[[FieldAnimation alloc] initWithDuration:1 animationCurve:NSAnimationLinear] autorelease];
    SET(animation);
    FieldAnimation *animation_copy = [[animation copy] autorelease];
    SHOW("animation", animation_copy);
    [pool release];
    return 0;
}
