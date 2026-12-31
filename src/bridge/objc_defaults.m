/* what a new Cocoa object starts with on 10.6, where today's macOS starts it differently */
#include "objc_internal.h"
#include "cf.h"
#import <AppKit/AppKit.h>
#include <objc/message.h>

static char default_digits;

/* the digits a style brings, until the program sets its own */
static void set_default_digits(NSNumberFormatter *f, NSUInteger digits)
{
    [f setMinimumIntegerDigits:digits];
    objc_setAssociatedObject(f, &default_digits, [NSNumber numberWithUnsignedInteger:digits], OBJC_ASSOCIATION_RETAIN);
}

static void number_formatter(id made)
{
    NSNumberFormatter *object = made;
    if ([object formatterBehavior] == NSNumberFormatterBehavior10_0 ||
        [NSNumberFormatter defaultFormatterBehavior] == NSNumberFormatterBehavior10_0)
        return;
    set_default_digits(object, 0);
    [object setPaddingCharacter:@"*"];
}

static void text_view(id made)
{
    NSTextView *object = made;
    if (s32_sdk_release() < 9) {
        [object setAutomaticDashSubstitutionEnabled:NO];
        [object setAutomaticQuoteSubstitutionEnabled:NO];
    }
    [object setGrammarCheckingEnabled:NO];
}

static void new_text_view(id made)
{
    text_view(made);
    [made setBackgroundColor:[NSColor whiteColor]];
    [made setTextColor:nil];
}

static void table_view(id made)
{
    NSTableView *object = made;
    NSRect frame = [object frame];
    if (@available(macOS 11.0, *)) [object setStyle:NSTableViewStylePlain];
    [object setIntercellSpacing:NSMakeSize(3, 2)];
    [object setRowHeight:17];
    NSTableHeaderView *header = [object headerView];
    if (header && s32_sdk_release() < 11) [header setFrameSize:NSMakeSize([header frame].size.width, 17)];
    [object tile];
    [object setFrame:frame];
}

static void outline_view(id made)
{
    NSOutlineView *object = made;
    table_view(object);
    [object setIndentationPerLevel:16];
}

static void combo_box(id made)
{
    NSComboBox *object = made;
    [object setIntercellSpacing:NSMakeSize(3, 2)];
    [object setItemHeight:19];
}

static void alert(id made)
{
    NSAlert *object = made;
    [object setMessageText:@"Alert"];
}

void (*objc_defaults_for(Class cls, const char *selector))(id)
{
    static const struct { const char *cls; void (*set)(id); } rows[] = {
        {"NSNumberFormatter", number_formatter}, {"NSTextView", new_text_view}, {"NSOutlineView", outline_view},
        {"NSTableView", table_view}, {"NSComboBox", combo_box}, {"NSComboBoxCell", combo_box},
        {"NSAlert", alert},
    };
    if (strncmp(selector, "init", 4) || !strcmp(selector, "initWithCoder:") || !strcmp(selector, "initialize") || class_isMetaClass(cls)) return NULL;
    for (Class k = cls; k; k = class_getSuperclass(k))
        for (size_t r = 0; r < sizeof(rows) / sizeof(rows[0]); ++r)
            if (!strcmp(class_getName(k), rows[r].cls)) return rows[r].set;
    return NULL;
}

/* views archived before 10.10, which is what the nib files of 32-bit programs hold */
static int old_archive(NSCoder *coder)
{
    return ![coder allowsKeyedCoding] || ![coder containsValueForKey:@"NSControlSize"];
}

static id (*table_decode)(id, SEL, id), (*outline_decode)(id, SEL, id), (*header_decode)(id, SEL, id), (*text_decode)(id, SEL, id),
    (*combo_decode)(id, SEL, id), (*column_decode)(id, SEL, id);
static __thread int decoding_combo;
static char header_height;

static id decode_header(id self, SEL _cmd, NSCoder *coder)
{
    NSTableHeaderView *view = header_decode(self, _cmd, coder);
    CGFloat height = 0;
    if ([coder allowsKeyedCoding] && [coder containsValueForKey:@"NSFrameSize"]) height = [coder decodeSizeForKey:@"NSFrameSize"].height;
    else if ([coder allowsKeyedCoding] && [coder containsValueForKey:@"NSFrame"]) height = [coder decodeRectForKey:@"NSFrame"].size.height;
    if (view && height > 0) objc_setAssociatedObject(view, &header_height, [NSNumber numberWithDouble:height], OBJC_ASSOCIATION_RETAIN);
    return view;
}

static id decode_table(id self, SEL _cmd, NSCoder *coder)
{
    NSTableView *view = table_decode(self, _cmd, coder);
    if (!view || !old_archive(coder)) return view;
    if (@available(macOS 11.0, *)) [view setStyle:NSTableViewStylePlain];
    NSTableHeaderView *header = [view headerView];
    NSNumber *height = header ? objc_getAssociatedObject(header, &header_height) : nil;
    if (height) [header setFrameSize:NSMakeSize([header frame].size.width, [height doubleValue])];
    return view;
}

static id decode_outline(id self, SEL _cmd, NSCoder *coder)
{
    NSOutlineView *view = outline_decode(self, _cmd, coder);
    if (view && old_archive(coder) && !([coder allowsKeyedCoding] && [coder containsValueForKey:@"NSOutlineViewIndentationPerLevelKey"]))
        [view setIndentationPerLevel:16];
    return view;
}

/* the list of an old nib's combo box has a column with a number as its identifier, which AppKit takes for text */
static id decode_combo(id self, SEL _cmd, NSCoder *coder)
{
    ++decoding_combo;
    @try {
        return combo_decode(self, _cmd, coder);
    } @finally {
        --decoding_combo;
    }
}

static id decode_column(id self, SEL _cmd, NSCoder *coder)
{
    NSTableColumn *column = column_decode(self, _cmd, coder);
    if (decoding_combo && column && ![[column identifier] isKindOfClass:[NSString class]])
        [column setIdentifier:[[column identifier] description] ?: @""];
    return column;
}

static id decode_text(id self, SEL _cmd, NSCoder *coder)
{
    NSTextView *view = text_decode(self, _cmd, coder);
    if (view) text_view(view);
    return view;
}

static IMP hook_decoder(const char *name, IMP hook)
{
    Class cls = objc_getClass(name);
    Method m = class_getInstanceMethod(cls, @selector(initWithCoder:));
    IMP old = method_getImplementation(m);
    class_replaceMethod(cls, @selector(initWithCoder:), hook, method_getTypeEncoding(m));
    return old;
}

/* since macOS 14 only programs built for older systems have views that keep to their bounds */
static BOOL clips(id self, SEL _cmd)
{
    return YES;
}

static float old_animation_value(id self, SEL _cmd);
static float (*animation_value)(id, SEL);

void objc_defaults_install(void)
{
    Method value = class_getInstanceMethod([NSAnimation class], @selector(currentValue));
    animation_value = (float (*)(id, SEL))method_setImplementation(value, (IMP)old_animation_value);
    Method clipping = class_getClassMethod([NSView class], sel_registerName("clipsToBounds"));
    if (clipping) method_setImplementation(clipping, (IMP)clips);
    table_decode = (id(*)(id, SEL, id))hook_decoder("NSTableView", (IMP)decode_table);
    outline_decode = (id(*)(id, SEL, id))hook_decoder("NSOutlineView", (IMP)decode_outline);
    header_decode = (id(*)(id, SEL, id))hook_decoder("NSTableHeaderView", (IMP)decode_header);
    combo_decode = (id(*)(id, SEL, id))hook_decoder("NSComboBoxCell", (IMP)decode_combo);
    column_decode = (id(*)(id, SEL, id))hook_decoder("NSTableColumn", (IMP)decode_column);
    text_decode = (id(*)(id, SEL, id))hook_decoder("NSTextView", (IMP)decode_text);
}

static id plain(id text, UniChar space)
{
    return text ? [(id)cf_plain_spaces((CFStringRef)[text retain], space) autorelease] : nil;
}

/* the class's own method, whatever a program's subclass overrides */
static id own(id self, Class cls, SEL sel, id argument)
{
    struct objc_super up = {self, cls};
    return ((id(*)(struct objc_super *, SEL, id))objc_msgSendSuper)(&up, sel, argument);
}

@implementation NSDateFormatter (S32Defaults)
- (int)s32_guestFormatterBehavior
{
    NSDateFormatterBehavior b = [self formatterBehavior];
    return (int)(b ? b : [NSDateFormatter defaultFormatterBehavior] ? [NSDateFormatter defaultFormatterBehavior] : NSDateFormatterBehavior10_4);
}

- (id)s32_guestStringFromDate:(id)date { return plain(own(self, [NSDateFormatter class], @selector(stringFromDate:), date), ' '); }
- (id)s32_guestStringForObjectValue:(id)value { return plain(own(self, [NSDateFormatter class], @selector(stringForObjectValue:), value), ' '); }
- (id)s32_guestDateFormat { return plain(own(self, [NSDateFormatter class], @selector(dateFormat), nil), ' '); }

+ (id)s32_guestStringFromDate:(id)date dateStyle:(int)day timeStyle:(int)time
{
    return plain([NSDateFormatter localizedStringFromDate:date dateStyle:(NSDateFormatterStyle)day timeStyle:(NSDateFormatterStyle)time], ' ');
}

+ (id)s32_guestFormatFromTemplate:(id)pattern options:(unsigned)options locale:(id)locale
{
    return plain([NSDateFormatter dateFormatFromTemplate:pattern options:options locale:locale], ' ');
}
@end

/* a formatter now takes whole numbers as doubles, which are exact up to 2 to the 53rd */
static id exact(id number)
{
    if (![number isKindOfClass:[NSNumber class]] || [number isKindOfClass:[NSDecimalNumber class]] || *[number objCType] != 'q') return number;
    long long n = [number longLongValue];
    return n >= -(1LL << 53) && n <= 1LL << 53 ? number : [NSDecimalNumber decimalNumberWithString:[number stringValue]];
}

@implementation NSNumberFormatter (S32Defaults)
- (int)s32_guestFormatterBehavior
{
    NSNumberFormatterBehavior b = [self formatterBehavior];
    return (int)(b ? b : [NSNumberFormatter defaultFormatterBehavior] ? [NSNumberFormatter defaultFormatterBehavior] : NSNumberFormatterBehavior10_4);
}

- (id)s32_guestStringFromNumber:(id)number { return plain(own(self, [NSNumberFormatter class], @selector(stringFromNumber:), exact(number)), 0x00a0); }
- (id)s32_guestStringForObjectValue:(id)value { return plain(own(self, [NSNumberFormatter class], @selector(stringForObjectValue:), exact(value)), 0x00a0); }

- (void)s32_guestSetNumberStyle:(int)style
{
    [self setNumberStyle:(NSNumberFormatterStyle)style];
    NSNumber *digits = objc_getAssociatedObject(self, &default_digits);
    if (digits && [digits unsignedIntegerValue] == [self minimumIntegerDigits]) set_default_digits(self, style >= 1 && style <= 3);
}

+ (id)s32_guestStringFromNumber:(id)number numberStyle:(int)style
{
    return plain([NSNumberFormatter localizedStringFromNumber:exact(number) numberStyle:(NSNumberFormatterStyle)style], 0x00a0);
}
@end

@implementation NSXMLElement (S32Defaults)
- (id)s32_guestAttributes
{
    NSArray *list = [self attributes];
    return list ? list : [NSArray array];
}
@end

/* leading and trailing are newer names for left and right */
static int old_position(NSCellImagePosition position)
{
    return position == NSImageLeading ? NSImageLeft : position == NSImageTrailing ? NSImageRight : (int)position;
}

@implementation NSButton (S32Defaults)
- (int)s32_guestImagePosition { return s32_sdk_release() < 12 ? old_position([self imagePosition]) : (int)[self imagePosition]; }
@end

@implementation NSButtonCell (S32Defaults)
- (int)s32_guestImagePosition { return s32_sdk_release() < 12 ? old_position([self imagePosition]) : (int)[self imagePosition]; }
@end

/* Before the 10.12 SDK NSAnimationEaseOut was the ease-in curve from the end back to the start. */
static float old_animation_value(id self, SEL _cmd)
{
    NSAnimation *animation = self;
    if ([animation animationCurve] != NSAnimationEaseOut || s32_sdk_release() >= 12 ||
        [[animation delegate] respondsToSelector:@selector(animation:valueForProgress:)])
        return animation_value(self, _cmd);
    NSAnimation *in = [[[NSAnimation alloc] initWithDuration:1 animationCurve:NSAnimationEaseIn] autorelease];
    [in setCurrentProgress:[animation currentProgress]];
    return 1 - animation_value(in, _cmd);
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
@interface NSKeyedUnarchiver (S32Defaults)
@end

@implementation NSKeyedUnarchiver (S32Defaults)
static void check_archive(NSData *data)
{
    if (!data) return;
    const char *p = [data bytes];
    NSUInteger n = [data length];
    if (n >= 6 && !memcmp(p, "bplist", 6)) return;
    NSPropertyListFormat format = 0;
    if (n && [NSPropertyListSerialization propertyListWithData:data options:NSPropertyListImmutable format:&format error:NULL] && format != NSPropertyListOpenStepFormat) return;
    [NSException raise:NSInvalidArgumentException format:@"*** -[NSKeyedUnarchiver initForReadingWithData:]: incomprehensible archive (0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x, 0x%x)",
        n > 0 ? p[0] : 0, n > 1 ? p[1] : 0, n > 2 ? p[2] : 0, n > 3 ? p[3] : 0, n > 4 ? p[4] : 0, n > 5 ? p[5] : 0, n > 6 ? p[6] : 0, n > 7 ? p[7] : 0];
}

+ (id)s32_guestUnarchive:(NSData *)data
{
    check_archive(data);
    return [self unarchiveObjectWithData:data];
}

- (id)s32_guestInitForReading:(NSData *)data
{
    check_archive(data);
    return [self initForReadingWithData:data];
}
@end
#pragma clang diagnostic pop

/* the names and class names 10.6 puts into the exceptions of its collections and strings */
id objc_old_exception(id exception)
{
    if (![exception isKindOfClass:[NSException class]]) return exception;
    static const char *const names[][2] = {
        {"*** __boundsFail:", "*** -[__NSArrayI objectAtIndex:]:"}, {"[NSTaggedPointerString ", "[__NSCFString "}, {"[__NSSingleObjectArrayI ", "[__NSArrayI "},
        {"[__NSArray0 ", "[__NSArrayI "}, {"<NSTaggedPointerString ", "<__NSCFString "}, {"[_NSInlineData ", "[NSConcreteData "},
        {"[__NSSingleEntryDictionaryI ", "[__NSCFDictionary "}, {"[__NSDictionary0 ", "[__NSCFDictionary "}, {"[__NSDictionaryI ", "[__NSCFDictionary "},
        {" 18446744073709551615 ", " 4294967295 "},
    };
    NSString *name = [exception name], *reason = [exception reason], *old = reason;
    for (size_t k = 0; old && k < sizeof(names) / sizeof(names[0]); ++k)
        old = [old stringByReplacingOccurrencesOfString:@(names[k][0]) withString:@(names[k][1])];
    if (old && [name isEqualToString:NSInvalidArgumentException]) {
        NSRange at = [old rangeOfString:@"]: Range or index out of bounds"], text = [old rangeOfString:@"out of bounds; string length"];
        if (!at.length && text.length) at = [old rangeOfString:@"]: "];
        if (at.length && [old hasPrefix:@"-[__NSCF"]) {
            name = NSRangeException;
            old = [[old substringToIndex:at.location] stringByAppendingString:@"]: Range or index out of bounds"];
        }
    }
    if ([old isEqualToString:reason] && name == [exception name]) return exception;
    return [[[[exception class] alloc] initWithName:name reason:old userInfo:[exception userInfo]] autorelease];
}
