/* Labels were made to fit Lucida Grande. Where today's system font is a little wider, the last word would go to a line nobody sees. */
#import <AppKit/AppKit.h>
#include "ui_threads.h"

#include <objc/runtime.h>

static IMP will_draw;
static const char tightened;

static double width_in(NSAttributedString *text, NSFont *font)
{
    NSMutableAttributedString *other = [[text mutableCopy] autorelease];
    [other addAttribute:NSFontAttributeName value:font range:NSMakeRange(0, [other length])];
    return [other size].width;
}

static BOOL fitted_before(NSTextField *field)
{
    NSTextFieldCell *cell = [field cell];
    NSFont *font = [cell font];
    NSString *text = [cell stringValue];
    if ([cell isEditable] || [text length] < 2 || [text length] > 200 || ![[font fontName] hasPrefix:@"."]) return NO;
    if ([text rangeOfCharacterFromSet:[NSCharacterSet newlineCharacterSet]].length) return NO;
    NSAttributedString *styled = [cell attributedStringValue];
    NSRange all = NSMakeRange(0, [styled length]), same;
    if (![[styled attribute:NSFontAttributeName atIndex:0 longestEffectiveRange:&same inRange:all] isEqual:font] || !NSEqualRanges(all, same)) return NO;
    double room = [cell titleRectForBounds:[field bounds]].size.width - 4, now = [styled size].width;
    if (now <= room || now > room * 1.1) return NO;
    BOOL bold = ([font fontDescriptor].symbolicTraits & NSFontDescriptorTraitBold) != 0;
    NSFont *old = [NSFont fontWithName:bold ? @"LucidaGrande-Bold" : @"LucidaGrande" size:[font pointSize]];
    return old && width_in(styled, old) <= room;
}

static void label_will_draw(NSTextField *self, SEL _cmd)
{
    NSTextFieldCell *cell = [self cell];
    NSNumber *wrapping = objc_getAssociatedObject(self, &tightened);
    if ([cell isKindOfClass:[NSTextFieldCell class]] && (wrapping || [cell wraps]) && fitted_before(self) != (wrapping != nil)) {
        NSLineBreakMode next = wrapping ? (NSLineBreakMode)[wrapping unsignedIntegerValue] : NSLineBreakByTruncatingTail;
        objc_setAssociatedObject(self, &tightened, wrapping ? nil : @([cell lineBreakMode]), OBJC_ASSOCIATION_RETAIN);
        if (!wrapping) [self setAllowsDefaultTighteningForTruncation:YES];
        [cell setLineBreakMode:next];
    }
    ((void (*)(id, SEL))will_draw)(self, _cmd);
}

void s32_label_width_install(void)
{
    Method m = class_getInstanceMethod([NSTextField class], @selector(viewWillDraw));
    will_draw = method_getImplementation(m);
    class_replaceMethod([NSTextField class], @selector(viewWillDraw), (IMP)label_will_draw, method_getTypeEncoding(m));
}
