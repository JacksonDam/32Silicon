// sdk: 10.6
// kMenuItemAttrCustomDraw on a Cocoa menu (CarbonEvents.h: kEventMenuMeasureItemWidth, kEventMenuDrawItem and
// kEventMenuDrawItemContent): the standard handlers measure, and tell a handler that calls them first where the text lies.
// The item is drawn when it is shown: the text where the program left it to the standard handler, and what the program drew.
// "Pill" does what TextMate 1.5.11 does: it adds the size of its title to the standard one and draws the title itself.
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#include <stdio.h>

extern MenuRef _NSGetCarbonMenu(NSMenu *menu);

static int draws, disabled, measured, ports;

static OSStatus handler(EventHandlerCallRef call, EventRef event, void *data)
{
    MenuItemIndex index = 0;
    GetEventParameter(event, kEventParamMenuItemIndex, typeMenuItemIndex, NULL, sizeof(index), NULL, &index);
    if (GetEventKind(event) == kEventMenuMeasureItemWidth) {
        SInt16 width = -1;
        OSStatus status = CallNextEventHandler(call, event);
        GetEventParameter(event, kEventParamMenuItemWidth, typeSInt16, NULL, sizeof(width), NULL, &width);
        ++measured;
        if (status != noErr || width < 0) printf("measure %d: status %d, width %d\n", (int)index, (int)status, width);
        if (index == 4) width += 30;
        width += 50;
        SetEventParameter(event, kEventParamMenuItemWidth, typeSInt16, sizeof(width), &width);
        return noErr;
    }
    if (GetEventKind(event) == kEventMenuMeasureItemHeight) {
        SInt16 height = -1;
        OSStatus status = CallNextEventHandler(call, event);
        GetEventParameter(event, kEventParamMenuItemHeight, typeSInt16, NULL, sizeof(height), NULL, &height);
        if (status != noErr || height < 0) printf("measure %d: status %d, height %d\n", (int)index, (int)status, height);
        if (index == 4) height += 15;
        SetEventParameter(event, kEventParamMenuItemHeight, typeSInt16, sizeof(height), &height);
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
    if (state == kThemeMenuDisabled) ++disabled;
    if (!draws++)
        printf("text inside %d, baseline inside the text %d, room at the end %d, context %d of the item's height %d\n",
               text.left > item.left && text.top >= item.top && text.bottom <= item.bottom && text.right > text.left,
               baseline > text.top && baseline <= text.bottom, item.right - text.right >= 50, context != NULL, height >= item.bottom);
    if (index == 4) {
        HIRect whole = CGRectZero;
        Rect port = {0, 0, 0, 0};
        GetPortBounds(NULL, &port);
        if (!ports++)
            printf("the current port is as high as the context %d, a row as high as others %d\n", port.bottom - port.top == height,
                   item.bottom - item.top >= 17 && item.bottom - item.top <= 22);
        GetEventParameter(event, kEventParamMenuItemBounds, typeHIRect, NULL, sizeof(whole), NULL, &whole);
        [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithGraphicsPort:context flipped:YES]];
        [[NSColor colorWithCalibratedRed:1 green:0 blue:0 alpha:1] set];
        NSRectFill(NSMakeRect(18, whole.origin.y + 6, 20, 8));
        NSBezierPath *path = [NSBezierPath bezierPath];
        [path appendBezierPathWithArcWithCenter:NSMakePoint(whole.size.width - 24, whole.origin.y + 9) radius:5 startAngle:90 endAngle:270];
        [path appendBezierPathWithArcWithCenter:NSMakePoint(whole.size.width - 14, whole.origin.y + 9) radius:5 startAngle:270 endAngle:90];
        [path closePath];
        [path fill];
        return noErr;
    }
    CGRect box = CGRectMake(item.right - 34, height - baseline, 20, 8);
    if (index == 3) box = CGRectMake(item.left + 30, height - item.bottom + 4, 40, 10);
    CGContextSetRGBFillColor(context, 1, 0, 0, 1);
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
    NSImage *image = [attachment performSelector:@selector(image)];
    NSSize size = [image size];
    static unsigned char pixels[256 * 64 * 4];
    memset(pixels, 0, sizeof(pixels));
    unsigned char *plane = pixels;
    NSBitmapImageRep *rep = [[[NSBitmapImageRep alloc] initWithBitmapDataPlanes:&plane pixelsWide:256 pixelsHigh:64 bitsPerSample:8
        samplesPerPixel:4 hasAlpha:YES isPlanar:NO colorSpaceName:NSDeviceRGBColorSpace bytesPerRow:1024 bitsPerPixel:32] autorelease];
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithBitmapImageRep:rep]];
    [image drawInRect:NSMakeRect(0, 0, size.width, size.height) fromRect:NSZeroRect operation:NSCompositeCopy fraction:1];
    [NSGraphicsContext restoreGraphicsState];
    int red = 0, other = 0, first = 256, last = 0;
    for (int k = 0; k < 256 * 64; ++k) {
        if (pixels[4 * k] > 200 && pixels[4 * k + 2] < 90) {
            ++red;
            if (k % 256 < first) first = k % 256;
            if (k % 256 > last) last = k % 256;
        } else if (pixels[4 * k + 3]) ++other;
    }
    printf("red %d in %d columns, at the end %d, text %d\n", red, last - first + 1, last > size.width - 40, other > 200);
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
    [menu addItemWithTitle:@"Pill" action:@selector(terminate:) keyEquivalent:@""];
    MenuRef ref = _NSGetCarbonMenu(menu);
    CalcMenuSize(ref);
    int before = GetMenuWidth(ref);
    CGFloat rows = [menu size].height;
    ChangeMenuItemAttributes(ref, 1, kMenuItemAttrCustomDraw, 0);
    ChangeMenuItemAttributes(ref, 3, kMenuItemAttrCustomDraw, 0);
    ChangeMenuItemAttributes(ref, 4, kMenuItemAttrCustomDraw, 0);
    EventTypeSpec types[] = {{kEventClassMenu, kEventMenuMeasureItemWidth}, {kEventClassMenu, kEventMenuMeasureItemHeight},
                             {kEventClassMenu, kEventMenuDrawItemContent}};
    InstallMenuEventHandler(ref, NewEventHandlerUPP(handler), 3, types, NULL, NULL);
    CalcMenuSize(ref);
    printf("wider by %d\n", GetMenuWidth(ref) - before);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    printf("measured %d, drawn before it is shown %d\n", measured > 0, draws);
    for (NSMenuItem *item in [menu itemArray]) show(item);
    printf("rows stay as high, within a point each %d\n", fabs([menu size].height - rows) <= 3);
    [[menu itemAtIndex:0] setEnabled:NO];
    printf("disabled looks %d\n", disabled);
    show([menu itemAtIndex:0]);
    printf("disabled looks %d\n", disabled);
    printf("current context left alone %d\n", [NSGraphicsContext currentContext] == nil);
    ChangeMenuItemAttributes(ref, 1, 0, kMenuItemAttrCustomDraw);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    show([menu itemAtIndex:0]);
    [menu release];
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    [pool release];
    return 0;
}
