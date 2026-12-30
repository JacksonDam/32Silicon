// sdk: 10.6
// framework: AppKit
// Combo boxes in the nibs of 10.4 and 10.5 come with their list's table view, whose column has a number as its identifier.
#import <AppKit/AppKit.h>
#include <stdio.h>

@interface OldColumn : NSTableColumn
@end

@implementation OldColumn
- (void)encodeWithCoder:(NSCoder *)coder
{
    [super encodeWithCoder:coder];
    [coder encodeObject:[NSNumber numberWithInt:0] forKey:@"NSIdentifier"];
}
@end

@interface OldCell : NSComboBoxCell
@end

@implementation OldCell
- (void)encodeWithCoder:(NSCoder *)coder
{
    [super encodeWithCoder:coder];
    NSTableView *list = [[[NSTableView alloc] initWithFrame:NSMakeRect(0, 0, 15, 0)] autorelease];
    NSTableColumn *column = [[[OldColumn alloc] initWithIdentifier:@"list"] autorelease];
    [column setWidth:12];
    [list addTableColumn:column];
    [list setHeaderView:nil];
    [coder encodeObject:list forKey:@"NSTableView"];
}
@end

@interface Source : NSObject
@end

@implementation Source
- (NSInteger)numberOfItemsInComboBoxCell:(NSComboBoxCell *)cell { return 4; }
- (id)comboBoxCell:(NSComboBoxCell *)cell objectValueForItemAtIndex:(NSInteger)index { return [NSString stringWithFormat:@"item %d", (int)index]; }
@end

static void look(int uses)
{
    OldCell *old = [[[OldCell alloc] initTextCell:@"text"] autorelease];
    [old setUsesDataSource:uses];
    if (!uses) [old addItemsWithObjectValues:[NSArray arrayWithObjects:@"one", @"two", @"three", nil]];
    NSMutableData *data = [NSMutableData data];
    NSKeyedArchiver *archiver = [[[NSKeyedArchiver alloc] initForWritingWithMutableData:data] autorelease];
    [archiver setClassName:@"NSComboBoxCell" forClass:[OldCell class]];
    [archiver setClassName:@"NSTableColumn" forClass:[OldColumn class]];
    [archiver encodeObject:old forKey:@"cell"];
    [archiver finishEncoding];
    @try {
        NSKeyedUnarchiver *reader = [[[NSKeyedUnarchiver alloc] initForReadingWithData:data] autorelease];
        NSComboBoxCell *cell = [reader decodeObjectForKey:@"cell"];
        Source *source = [[Source new] autorelease];
        if (uses) [cell setDataSource:(id)source];
        printf("%s, %d items, visible %d\n", [[cell stringValue] UTF8String], (int)[cell numberOfItems], (int)[cell numberOfVisibleItems]);
        [cell selectItemAtIndex:1];
        printf("selected %d", (int)[cell indexOfSelectedItem]);
        if (!uses) printf(" %s", [[cell objectValueOfSelectedItem] UTF8String]);
        printf("\n");
        if (uses) [cell setDataSource:nil];
    } @catch (NSException *e) {
        printf("%s\n", [[e reason] UTF8String]);
    }
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    [NSApplication sharedApplication];
    look(0);
    look(1);
    NSTableColumn *column = [[[OldColumn alloc] initWithIdentifier:@"table"] autorelease];
    column = [NSKeyedUnarchiver unarchiveObjectWithData:[NSKeyedArchiver archivedDataWithRootObject:column]];
    printf("another table's column keeps its number %d\n", [[column identifier] isEqual:[NSNumber numberWithInt:0]]);
    [pool drain];
    return 0;
}
