// sdk: 10.6
// kMenuItemAttrCustomDraw on a Cocoa menu (CarbonEvents.h: kEventMenuMeasureItemWidth, kEventMenuDrawItem and
// kEventMenuDrawItemContent): the standard handlers measure, and tell a handler that calls them first where the text lies.
// What the program draws beside the text is shown at the end of the host's item, as part of its attributed title.
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#include <stdio.h>

extern MenuRef _NSGetCarbonMenu(NSMenu *menu);

static int draws, selected;

static OSStatus handler(EventHandlerCallRef call, EventRef event, void *data)
{
    MenuItemIndex index = 0;
    GetEventParameter(event, kEventParamMenuItemIndex, typeMenuItemIndex, NULL, sizeof(index), NULL, &index);
    if (GetEventKind(event) == kEventMenuMeasureItemWidth) {
        SInt16 width = -1;
        OSStatus status = CallNextEventHandler(call, event);
        GetEventParameter(event, kEventParamMenuItemWidth, typeSInt16, NULL, sizeof(width), NULL, &width);
        if (!draws) printf("measure %d: status %d, wide %d\n", (int)index, (int)status, width > 20);
        width += 50;
        SetEventParameter(event, kEventParamMenuItemWidth, typeSInt16, sizeof(width), &width);
        return noErr;
    }
    Rect item = {0, 0, 0, 0}, text = {0, 0, 0, 0};
    SInt16 baseline = 0;
    CGFloat height = 0;
    ThemeMenuState state = 99;
    CGContextRef context = NULL;
    if (index != 3 && CallNextEventHandler(call, event) != noErr) printf("the standard handler failed\n");
    GetEventParameter(event, kEventParamMenuItemBounds, typeQDRectangle, NULL, sizeof(item), NULL, &item);
    GetEventParameter(event, kEventParamMenuTextBounds, typeQDRectangle, NULL, sizeof(text), NULL, &text);
    GetEventParameter(event, kEventParamMenuTextBaseline, typeSInt16, NULL, sizeof(baseline), NULL, &baseline);
    GetEventParameter(event, kEventParamMenuContextHeight, typeCGFloat, NULL, sizeof(height), NULL, &height);
    GetEventParameter(event, kEventParamMenuDrawState, typeThemeMenuState, NULL, sizeof(state), NULL, &state);
    GetEventParameter(event, kEventParamCGContextRef, typeCGContextRef, NULL, sizeof(context), NULL, &context);
    if (state == kThemeMenuSelected) ++selected;
    if (!draws++)
        printf("text inside %d, baseline inside the text %d, room at the end %d, context %d of the item's height %d\n",
               text.left > item.left && text.top >= item.top && text.bottom <= item.bottom && text.right > text.left,
               baseline > text.top && baseline <= text.bottom, item.right - text.right >= 50, context != NULL, height >= item.bottom);
    CGRect box = CGRectMake(item.right - 34, height - baseline, 20, 8);
    if (index == 3) box = CGRectMake(item.left + 30, height - item.bottom + 4, 40, 10);
    if (state == kThemeMenuSelected) CGContextSetRGBFillColor(context, 0, 0, 1, 1);
    else CGContextSetRGBFillColor(context, 1, 0, 0, 1);
    CGContextFillRect(context, box);
    return noErr;
}

static void show(NSMenuItem *item)
{
    NSAttributedString *title = [item attributedTitle];
    NSUInteger end = [title length];
    NSTextAttachment *attachment = end ? [title attribute:NSAttachmentAttributeName atIndex:end - 1 effectiveRange:NULL] : nil;
    printf("%s: ", [[item title] UTF8String]);
    if (!attachment) {
        printf("not drawn\n");
        return;
    }
    NSString *text = [[title string] substringToIndex:end - 1];
    text = [text stringByReplacingOccurrencesOfString:@"\t" withString:@"<tab>"];
    NSImage *image = [attachment performSelector:@selector(image)];
    NSSize size = [image size];
    unsigned char pixels[64 * 64 * 4] = {0};
    unsigned char *plane = pixels;
    NSBitmapImageRep *rep = [[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:&plane pixelsWide:64 pixelsHigh:64 bitsPerSample:8
        samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:256 bitsPerPixel:32] autorelease];
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:rep]];
    [image drawInRect:NSMakeRect(0, 0, size.width, size.height) fromRect:NSZeroRect operation:NSCompositeCopy fraction:1];
    [NSGraphicsContext restoreGraphicsState];
    int red = 0, other = 0;
    for (int k = 0; k < 64 * 64; ++k) {
        if (pixels[4 * k] > 200 && pixels[4 * k + 2] < 90) ++red;
        else if (pixels[4 * k + 3]) ++other;
    }
    printf("title \"%s\" and a picture of %g by %g, red %d other %d\n", [text UTF8String], size.width, size.height, red, other);
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSMenu *menu = [[NSMenu alloc] initWithTitle:@"Snippets"];
    [menu setAutoenablesItems:NO];
    [menu addItemWithTitle:@"If Statement" action:@selector(terminate:) keyEquivalent:@""];
    [menu addItemWithTitle:@"Plain" action:@selector(terminate:) keyEquivalent:@""];
    [menu addItemWithTitle:@"Swatch" action:@selector(terminate:) keyEquivalent:@""];
    MenuRef ref = _NSGetCarbonMenu(menu);
    CalcMenuSize(ref);
    int before = GetMenuWidth(ref);
    ChangeMenuItemAttributes(ref, 1, kMenuItemAttrCustomDraw, 0);
    ChangeMenuItemAttributes(ref, 3, kMenuItemAttrCustomDraw, 0);
    EventTypeSpec types[] = {{kEventClassMenu, kEventMenuMeasureItemWidth}, {kEventClassMenu, kEventMenuDrawItemContent}};
    InstallMenuEventHandler(ref, NewEventHandlerUPP(handler), 2, types, NULL, NULL);
    CalcMenuSize(ref);
    printf("wider by %d\n", GetMenuWidth(ref) - before);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    for (NSMenuItem *item in [menu itemArray]) show(item);
    printf("both looks asked for %d\n", selected > 0 && selected < draws);
    ChangeMenuItemAttributes(ref, 1, 0, kMenuItemAttrCustomDraw);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    show([menu itemAtIndex:0]);
    [menu release];
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    [pool release];
    return 0;
}
