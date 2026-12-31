// sdk: 10.6
/* Subclasses that read the variables of Cocoa's classes straight from the object, as programs for 10.6 could. */
#import <AppKit/AppKit.h>
#include <stdio.h>

#if !__LP64__
@interface Source : NSObject { @public const char *name; }
@end
@implementation Source
- (NSInteger)numberOfRowsInTableView:(NSTableView *)table { return 3; }
- (id)tableView:(NSTableView *)table objectValueForTableColumn:(NSTableColumn *)column row:(NSInteger)row { return @"x"; }
- (void)act:(id)sender {}
- (void)observeValueForKeyPath:(NSString *)path ofObject:(id)object change:(NSDictionary *)change context:(void *)context {}
@end

@interface Table : NSTableView
@end
@implementation Table
- (void)show:(const char *)when
{
    printf("table %s: delegate %d source %d target %d action %s double %s row %g spacing %g %g header %d corner %d\n", when,
           _delegate == [self delegate], _dataSource == [self dataSource], _target == [self target], _action ? sel_getName(_action) : "none",
           _doubleAction ? sel_getName(_doubleAction) : "none", _rowHeight, _intercellSpacing.width, _intercellSpacing.height,
           _headerView == [self headerView], _cornerView == [self cornerView]);
    printf("  source %s, delegate %s\n", _dataSource ? ((Source *)_dataSource)->name : "none", _delegate ? ((Source *)_delegate)->name : "none");
}
- (void)take:(id)source { _dataSource = source; }
@end

@interface View : NSView
@end
@implementation View
- (void)show:(const char *)when
{
    printf("view %s: frame %g %g %g %g bounds %g %g %g %g window %d superview %d\n", when, _frame.origin.x, _frame.origin.y, _frame.size.width,
           _frame.size.height, _bounds.origin.x, _bounds.origin.y, _bounds.size.width, _bounds.size.height, _window == [self window] && _window,
           _superview == [self superview] && _superview);
}
- (void)viewDidMoveToWindow { [self show:"moved"]; }
- (void)setFrameSize:(NSSize)size
{
    [super setFrameSize:size];
    [self show:"sized"];
}
@end

@interface Cell : NSButtonCell
@end
@implementation Cell
- (void)show:(const char *)when
{
    printf("cell %s: tag %d target %d action %s\n", when, (int)_tag, _target == [self target] && _target, _action ? sel_getName(_action) : "none");
}
@end

@interface Text : NSTextFieldCell
@end
@implementation Text
- (void)show { printf("text: colours %d %d\n", _textColor == [self textColor] && _textColor, _backgroundColor == [self backgroundColor] && _backgroundColor); }
@end

@interface Grid : NSMatrix
@end
@implementation Grid
- (void)show:(const char *)when
{
    printf("grid %s: %d by %d, cells %g %g apart %g %g, selected %d %d %d, target %d\n", when, (int)_numRows, (int)_numCols, _cellSize.width,
           _cellSize.height, _intercell.width, _intercell.height, (int)_selectedRow, (int)_selectedCol, _selectedCell == [self selectedCell],
           _target == [self target] && _target);
}
@end

@interface Window : NSWindow
@end
@implementation Window
- (void)show:(const char *)when { printf("window %s: delegate %d responder %d\n", when, _delegate == [self delegate], _firstResponder == [self firstResponder]); }
@end

@interface Column : NSTableColumn
@end
@implementation Column
- (void)show:(const char *)when
{
    printf("column %s: %s width %g from %g to %g, table %d cells %d %d\n", when, [(NSString *)_identifier UTF8String], _width, _minWidth, _maxWidth,
           _tableView == [self tableView] && _tableView, _headerCell == [self headerCell] && _headerCell, _dataCell == [self dataCell] && _dataCell);
}
@end

/* and categories, for objects of Cocoa's class */
@interface NSTableView (Telling)
- (void)tell:(id)sender;
@end
@implementation NSTableView (Telling)
- (void)tell:(id)sender
{
    printf("plain table: source %s, delegate %s, row %g\n", _dataSource ? ((Source *)_dataSource)->name : "none", _delegate ? ((Source *)_delegate)->name : "none", _rowHeight);
}
@end

@interface NSView (Telling)
- (void)place:(id)sender;
@end
@implementation NSView (Telling)
- (void)place:(id)sender { printf("plain view: %g %g %g %g window %d\n", _frame.origin.x, _frame.origin.y, _frame.size.width, _frame.size.height, _window == [self window] && _window); }
@end

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    Source *one = [Source new], *two = [Source new];
    one->name = "one";
    two->name = "two";
    Table *table = [[Table alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
    [table show:"new"];
    [table setDataSource:one];
    [table setDelegate:(id)two];
    [table setTarget:one];
    [table setAction:@selector(act:)];
    [table setDoubleAction:@selector(copy:)];
    [table setRowHeight:23];
    [table setIntercellSpacing:NSMakeSize(4, 5)];
    [table show:"set"];
    Column *column = [[Column alloc] initWithIdentifier:@"first"];
    [column setMinWidth:20];
    [column setMaxWidth:300];
    [column setWidth:77];
    [column show:"alone"];
    [table addTableColumn:column];
    [column setWidth:78];
    [column show:"added"];
    [table take:two];
    [table setRowHeight:24];
    printf("the program's source is asked: %d\n", [table dataSource] == (id)two);
    [table setDataSource:nil];
    [table show:"without"];

    Window *window = [[Window alloc] initWithContentRect:NSMakeRect(100, 100, 300, 200) styleMask:NSTitledWindowMask backing:NSBackingStoreBuffered defer:YES];
    View *view = [[View alloc] initWithFrame:NSMakeRect(10, 20, 30, 40)];
    [view show:"alone"];
    [[window contentView] addSubview:view];
    [view setFrameSize:NSMakeSize(50, 60)];
    [view setBounds:NSMakeRect(1, 2, 25, 30)];
    [view show:"scaled"];
    [view setFrameOrigin:NSMakePoint(11, 21)];
    [view show:"placed"];
    [window setDelegate:(id)one];
    [window show:"set"];
    [window makeFirstResponder:view];
    [window show:"focused"];
    [view removeFromSuperview];
    [view show:"removed"];

    Cell *cell = [[Cell alloc] initTextCell:@"b"];
    [cell setTag:42];
    [cell setTarget:one];
    [cell setAction:@selector(act:)];
    [cell show:"set"];
    Text *text = [[Text alloc] initTextCell:@"t"];
    [text setTextColor:[NSColor redColor]];
    [text setBackgroundColor:[NSColor blueColor]];
    [text show];

    Grid *grid = [[Grid alloc] initWithFrame:NSMakeRect(0, 0, 100, 100) mode:NSRadioModeMatrix cellClass:[NSButtonCell class] numberOfRows:3 numberOfColumns:2];
    [grid setCellSize:NSMakeSize(31, 17)];
    [grid setIntercellSpacing:NSMakeSize(2, 3)];
    [grid setTarget:two];
    [grid selectCellAtRow:2 column:1];
    [grid show:"set"];
    [grid addRow];
    [grid show:"longer"];

    NSTableView *plain = [[NSTableView alloc] initWithFrame:NSMakeRect(0, 0, 200, 100)];
    [plain setDataSource:one];
    [plain tell:nil];
    [plain setDelegate:(id)two];
    [plain setRowHeight:29];
    [NSApp sendAction:@selector(tell:) to:plain from:nil];
    [plain addObserver:one forKeyPath:@"rowHeight" options:0 context:NULL];
    [plain setDataSource:two];
    [NSApp sendAction:@selector(tell:) to:plain from:nil];
    [plain removeObserver:one forKeyPath:@"rowHeight"];
    NSView *box = [[NSView alloc] initWithFrame:NSMakeRect(3, 4, 5, 6)];
    [NSApp sendAction:@selector(place:) to:box from:nil];
    [[window contentView] addSubview:box];
    [box setFrameOrigin:NSMakePoint(7, 8)];
    [NSApp sendAction:@selector(place:) to:box from:nil];
    [pool drain];
    return 0;
}
#else
int main(void) { return 0; }
#endif
