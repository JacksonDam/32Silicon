// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

/* Installers and tools write into their windows from the thread that does the work */
static NSWindow *window;
static NSView *content;
static NSTextField *label;
static NSButton *button;
static NSProgressIndicator *bar;
static NSTextView *text;
static NSTableView *table;
static NSTabView *tabs;
static NSPopUpButton *choice;
static int drawn, rows = 2;
static volatile int done;

@interface Drawn : NSView
@end
@implementation Drawn
- (void)drawRect:(NSRect)rect { ++drawn; }
@end

@interface Rows : NSObject
@end
@implementation Rows
- (NSInteger)numberOfRowsInTableView:(NSTableView *)view { return rows; }
- (id)tableView:(NSTableView *)view objectValueForTableColumn:(NSTableColumn *)column row:(NSInteger)row { return @"row"; }
@end

static void step(const char *what, void (*f)(void))
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    @try {
        printf("%s: ", what);
        f();
    } @catch (NSException *e) {
        printf("raised %s", [[e name] UTF8String]);
    }
    printf("\n");
    [pool drain];
}

static void values(void)
{
    [label setStringValue:@"Copying"];
    [button setTitle:@"Stop"];
    [button setEnabled:NO];
    [bar setIndeterminate:NO];
    [bar setDoubleValue:40];
    [bar incrementBy:2];
    printf("\"%s\" \"%s\" %d %g", [[label stringValue] UTF8String], [[button title] UTF8String], [button isEnabled], [bar doubleValue]);
    [[label cell] setStringValue:@"by its cell"];
    printf(" \"%s\"", [[label stringValue] UTF8String]);
}

static void places(void)
{
    Drawn *view = [[Drawn alloc] initWithFrame:NSMakeRect(0, 0, 20, 20)];
    [content addSubview:view];
    [view setFrame:NSMakeRect(10, 10, 30, 30)];
    NSRect r = [view frame];
    printf("%d views, %g %g %g %g", (int)[[content subviews] count], r.origin.x, r.origin.y, r.size.width, r.size.height);
    [label setHidden:YES];
    [label sizeToFit];
    printf(", hidden %d", [label isHidden]);
    [label setHidden:NO];
    [view removeFromSuperview];
    printf(", %d views, in a window %d", (int)[[content subviews] count], [view window] != nil);
    [view release];
}

static void writes(void)
{
    NSTextStorage *storage = [text textStorage];
    [text setString:@"log"];
    for (int k = 0; k < 20; ++k) {
        NSAttributedString *line = [[[NSAttributedString alloc] initWithString:[NSString stringWithFormat:@"\nline %d", k]] autorelease];
        [storage beginEditing];
        [storage appendAttributedString:line];
        [storage addAttribute:NSForegroundColorAttributeName value:[NSColor redColor] range:NSMakeRange([storage length] - 2, 1)];
        [storage endEditing];
        [text scrollRangeToVisible:NSMakeRange([storage length], 0)];
    }
    [text insertText:@"!"];
    [text setSelectedRange:NSMakeRange(1, 2)];
    NSRange selected = [text selectedRange];
    printf("%d characters, ends in \"%s\", selected %d %d", (int)[[text string] length],
           [[[text string] substringFromIndex:[[text string] length] - 5] UTF8String], (int)selected.location, (int)selected.length);
}

static NSAttributedString *plain(NSString *text) { return [[[NSAttributedString alloc] initWithString:text] autorelease]; }

/* the view goes out of the window between the two */
static void edits(void)
{
    NSTextView *view = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 50, 50)];
    NSLayoutManager *layout = [view layoutManager];
    NSTextStorage *storage = [view textStorage];
    [storage beginEditing];
    [storage appendAttributedString:plain(@"a")];
    [storage appendAttributedString:plain(@"b")];
    [storage endEditing];
    printf("%s, %d glyphs", [[storage string] UTF8String], (int)[layout numberOfGlyphs]);
    [content addSubview:view];
    [storage beginEditing];
    [storage appendAttributedString:plain(@"c")];
    [view removeFromSuperview];
    [storage appendAttributedString:plain(@"d")];
    [storage endEditing];
    printf(", %s, %d glyphs", [[storage string] UTF8String], (int)[layout numberOfGlyphs]);
    [view release];
}

/* the view comes into the window between the two, and the main thread may want to draw it */
static void edits_begun_before(void)
{
    const NSTimeInterval start = [NSDate timeIntervalSinceReferenceDate];
    for (int k = 0; k < 4; ++k) {
        NSTextView *view = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 50, 50)];
        NSTextStorage *storage = [view textStorage];
        [storage beginEditing];
        [storage appendAttributedString:plain(@"a")];
        [content addSubview:view];
        usleep(30000);
        [storage appendAttributedString:plain(@"b")];
        [storage endEditing];
        printf("%s %d, ", [[storage string] UTF8String], (int)[[view layoutManager] numberOfGlyphs]);
        [view removeFromSuperview];
        [view release];
    }
    printf("%s", [NSDate timeIntervalSinceReferenceDate] - start < 5 ? "in time" : "late");
}

static void lists(void)
{
    rows = 5;
    [table reloadData];
    printf("%d rows", (int)[table numberOfRows]);
    [table selectRowIndexes:[NSIndexSet indexSetWithIndex:3] byExtendingSelection:NO];
    [[[table tableColumns] objectAtIndex:0] setWidth:44];
    printf(", row %d, width %g", (int)[table selectedRow], [[[table tableColumns] objectAtIndex:0] width]);
    [tabs selectTabViewItemAtIndex:1];
    [[tabs tabViewItemAtIndex:0] setLabel:@"First"];
    printf(", tab %d %s", (int)[tabs indexOfTabViewItem:[tabs selectedTabViewItem]], [[[tabs tabViewItemAtIndex:0] label] UTF8String]);
    [choice removeAllItems];
    [choice addItemsWithTitles:[NSArray arrayWithObjects:@"A", @"B", @"C", nil]];
    [choice selectItemAtIndex:2];
    [choice removeItemWithTitle:@"A"];
    printf(", %s of %d", [[choice titleOfSelectedItem] UTF8String], (int)[choice numberOfItems]);
}

static void makes(void)
{
    NSWindow *w = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 50, 50) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:YES];
    NSComboBox *combo = [[NSComboBox alloc] initWithFrame:NSMakeRect(0, 0, 50, 26)];
    [combo addItemWithObjectValue:@"one"];
    [[w contentView] addSubview:combo];
    printf("%s %d", [[combo itemObjectValueAtIndex:0] UTF8String], [combo window] == w);
    NSTextView *made = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 50, 50)];
    [made setString:@"new text"];
    [made setSelectedRange:NSMakeRange(0, 3)];
    printf(" %d", (int)[made selectedRange].length);
    printf(" %d", [w makeFirstResponder:combo]);
    [w setContentView:made];
    printf(" %d", [made window] == w);
    [made release];
    [combo release];
    [w release];
}

static void images(void)
{
    NSImageView *view = [[NSImageView alloc] initWithFrame:NSMakeRect(0, 0, 32, 32)];
    [view setImage:[NSImage imageNamed:NSImageNameInfo]];
    printf("view %d", [view image] != nil);
    [view release];
    NSToolbarItem *item = [[NSToolbarItem alloc] initWithItemIdentifier:@"item"];
    [item setImage:[NSImage imageNamed:NSImageNameInfo]];
    [item setLabel:@"Info"];
    printf(", item %d %s", [item image] != nil, [[item label] UTF8String]);
    [item release];
    NSToolbar *toolbar = [[NSToolbar alloc] initWithIdentifier:@"bar"];
    [toolbar setAllowsUserCustomization:YES];
    [window setToolbar:toolbar];
    [toolbar setDisplayMode:NSToolbarDisplayModeLabelOnly];
    printf(", toolbar %d %d", [toolbar allowsUserCustomization], (int)[toolbar displayMode]);
    [window setToolbar:nil];
    printf(" %d", [window toolbar] == nil);
    [toolbar release];
}

static void *work(void *unused)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    step("values", values);
    step("places", places);
    step("text", writes);
    step("edits", edits);
    step("begun before", edits_begun_before);
    step("lists", lists);
    step("images", images);
    step("makes", makes);
    done = 1;
    [pool drain];
    return unused;
}

static void add(NSView *view)
{
    [content addSubview:view];
    [view release];
}

static void turn(double seconds) { [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:seconds]]; }

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    setvbuf(stdout, NULL, _IONBF, 0);
    [NSApplication sharedApplication];
    window = [[NSWindow alloc] initWithContentRect:NSMakeRect(100, 100, 400, 300) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:NO];
    content = [window contentView];
    add(label = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 100, 20)]);
    add(button = [[NSButton alloc] initWithFrame:NSMakeRect(100, 0, 100, 20)]);
    add(bar = [[NSProgressIndicator alloc] initWithFrame:NSMakeRect(200, 0, 100, 20)]);
    add(choice = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(300, 0, 100, 20) pullsDown:NO]);
    NSScrollView *scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(0, 100, 200, 100)];
    text = [[NSTextView alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
    [scroll setDocumentView:text];
    add(scroll);
    scroll = [[NSScrollView alloc] initWithFrame:NSMakeRect(200, 100, 200, 100)];
    table = [[NSTableView alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
    [table addTableColumn:[[[NSTableColumn alloc] initWithIdentifier:@"a"] autorelease]];
    [table setDataSource:(id)[[Rows alloc] init]];
    [scroll setDocumentView:table];
    add(scroll);
    add(tabs = [[NSTabView alloc] initWithFrame:NSMakeRect(0, 200, 200, 100)]);
    for (int k = 0; k < 2; ++k) [tabs addTabViewItem:[[[NSTabViewItem alloc] initWithIdentifier:@"t"] autorelease]];
    [window orderFront:nil];
    turn(0.1);

    pthread_t thread;
    pthread_create(&thread, NULL, work, NULL);
    while (!done) turn(0.05);
    pthread_join(thread, NULL);
    printf("then: \"%s\" \"%s\" %g, %d rows\n", [[label stringValue] UTF8String], [[button title] UTF8String], [bar doubleValue], (int)[table numberOfRows]);

    done = 0;
    pthread_create(&thread, NULL, work, NULL);
    pthread_join(thread, NULL);
    printf("the same while the main thread waits\n");
    [pool drain];
    return 0;
}
