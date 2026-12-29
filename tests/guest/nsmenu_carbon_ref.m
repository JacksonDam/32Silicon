// sdk: 10.6
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>

extern MenuRef _NSGetCarbonMenu(NSMenu *menu);

static void show(NSMenu *menu)
{
    for (NSMenuItem *item in [menu itemArray]) {
        NSUInteger mask = [item keyEquivalentModifierMask];
        printf("  %-8s key '%s' %s%s%s%s indent %d %s%s%s\n", [[item title] UTF8String], [[item keyEquivalent] UTF8String],
               mask & NSControlKeyMask ? "ctrl " : "", mask & NSAlternateKeyMask ? "opt " : "", mask & NSShiftKeyMask ? "shift " : "",
               mask & NSCommandKeyMask ? "cmd" : "", (int)[item indentationLevel], [item isEnabled] ? "on" : "off",
               [item isHidden] ? " hidden" : "", [item state] == NSOnState ? " ticked" : "");
    }
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    NSMenu *menu = [[NSMenu alloc] initWithTitle:@"Tools"];
    [menu setAutoenablesItems:NO];
    [menu addItemWithTitle:@"First" action:@selector(terminate:) keyEquivalent:@"a"];
    [menu addItemWithTitle:@"Second" action:@selector(terminate:) keyEquivalent:@""];
    [menu addItem:[NSMenuItem separatorItem]];
    [menu addItemWithTitle:@"Last" action:@selector(terminate:) keyEquivalent:@"L"];
    MenuRef ref = _NSGetCarbonMenu(menu);
    printf("ref %d, same again %d, items %d, nil gives %d\n", ref != NULL, _NSGetCarbonMenu(menu) == ref, CountMenuItems(ref),
           _NSGetCarbonMenu(nil) != NULL);
    CFStringRef title = NULL;
    CopyMenuTitleAsCFString(ref, &title);
    printf("title %s\n", [(NSString *)title UTF8String]);
    CFRelease(title);
    for (int k = 1; k <= 4; ++k) {
        CFStringRef text = NULL;
        UInt16 key = 0;
        UInt8 modifiers = 0;
        MenuItemAttributes attributes = 0;
        CopyMenuItemTextAsCFString(ref, k, &text);
        GetMenuItemCommandKey(ref, k, false, &key);
        GetMenuItemModifiers(ref, k, &modifiers);
        GetMenuItemAttributes(ref, k, &attributes);
        printf("  item %d '%s' key %c modifiers %d line %d\n", k, text ? [(NSString *)text UTF8String] : "", key ? key : '-', key ? modifiers : 0,
               (attributes & kMenuItemAttrSeparator) != 0);
        if (text) CFRelease(text);
    }
    UInt32 value = 1234, back = 0;
    SetMenuItemProperty(ref, 4, 'Test', 'prop', sizeof(value), &value);
    SetMenuItemCommandKey(ref, 2, false, 'K');
    SetMenuItemModifiers(ref, 2, kMenuOptionModifier | kMenuNoCommandModifier);
    SetMenuItemIndent(ref, 2, 2);
    SetMenuItemTextWithCFString(ref, 1, CFSTR("Changed"));
    ChangeMenuItemAttributes(ref, 4, kMenuItemAttrDisabled, 0);
    CheckMenuItem(ref, 1, true);
    printf("after Carbon's changes\n");
    show(menu);
    [menu insertItemWithTitle:@"New" action:@selector(terminate:) keyEquivalent:@"n" atIndex:1];
    [menu removeItemAtIndex:0];
    ref = _NSGetCarbonMenu(menu);
    OSStatus status = GetMenuItemProperty(ref, 4, 'Test', 'prop', sizeof(back), NULL, &back);
    printf("after Cocoa's changes: items %d, property %d %u\n", CountMenuItems(ref), (int)status, (unsigned)back);
    show(menu);
    [menu release];
    for (int k = 0; k < 2000; ++k) {
        NSAutoreleasePool *inner = [NSAutoreleasePool new];
        NSMenu *many = [[[NSMenu alloc] initWithTitle:@"many"] autorelease];
        [many addItemWithTitle:@"x" action:NULL keyEquivalent:@""];
        if (CountMenuItems(_NSGetCarbonMenu(many)) != 1) printf("wrong count\n");
        [inner release];
    }
    printf("done\n");
    [pool release];
    return 0;
}
