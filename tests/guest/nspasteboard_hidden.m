// sdk: 10.6
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    NSPasteboard *board = [NSPasteboard generalPasteboard];
    printf("empty at first %d, same board %d %d\n", [[board types] count] == 0, board == [NSPasteboard generalPasteboard],
           [NSPasteboard pasteboardWithName:NSGeneralPboard] == board);
    [board declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
    [board setString:@"from Cocoa" forType:NSStringPboardType];
    PasteboardRef carbon = NULL;
    PasteboardCreate(kPasteboardClipboard, &carbon);
    PasteboardSynchronize(carbon);
    PasteboardItemID item;
    CFDataRef data = NULL;
    PasteboardGetItemIdentifier(carbon, 1, &item);
    PasteboardCopyItemFlavorData(carbon, item, CFSTR("public.utf8-plain-text"), &data);
    printf("Carbon reads '%.*s'\n", data ? (int)CFDataGetLength(data) : 0, data ? (const char *)CFDataGetBytePtr(data) : "");
    NSPasteboard *find = [NSPasteboard pasteboardWithName:NSFindPboard];
    [find declareTypes:[NSArray arrayWithObject:NSStringPboardType] owner:nil];
    [find setString:@"find me" forType:NSStringPboardType];
    printf("general '%s', find '%s'\n", [[board stringForType:NSStringPboardType] UTF8String], [[find stringForType:NSStringPboardType] UTF8String]);
    [pool release];
    return 0;
}
