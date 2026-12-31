// sdk: 10.6
// framework: ApplicationServices
#import <AppKit/AppKit.h>
#include <stdio.h>

@interface NSPrinter (Private)
+ (NSPrinter *)_printerForPrinter:(PMPrinter)printer;
@end

/* NSPrintInfo's printing objects are those of the Carbon printing functions */
int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    NSPrintInfo *info = [[[NSPrintInfo sharedPrintInfo] copy] autorelease];
    PMPrintSession session = [info PMPrintSession];
    PMPrintSettings settings = [info PMPrintSettings];
    PMPageFormat format = [info PMPageFormat];
    printf("objects %d %d %d, the same again %d\n", session != NULL, settings != NULL, format != NULL, settings == [info PMPrintSettings]);
    UInt32 copies = 0;
    int set = (int)PMSetCopies(settings, 3, false), got = (int)PMGetCopies(settings, &copies);
    printf("copies %d %d, %u\n", set, got, (unsigned)copies);
    [info updateFromPMPrintSettings];
    printf("in the dictionary %d\n", [[[info dictionary] objectForKey:NSPrintCopies] intValue]);
    PMOrientation orientation = 0;
    int valid = (int)PMSessionValidatePageFormat(session, format, kPMDontWantBoolean);
    int turned = (int)PMSetOrientation(format, kPMLandscape, kPMUnlocked);
    PMGetOrientation(format, &orientation);
    [info updateFromPMPageFormat];
    printf("page %d %d %d, %s\n", valid, turned, (int)orientation, [info orientation] == NSLandscapeOrientation ? "landscape" : "portrait");
    PMPrinter printer = NULL;
    int made = (int)PMCreateGenericPrinter(&printer);
    NSPrinter *p = [NSPrinter _printerForPrinter:printer];
    printf("printer %d, %s\n", made, [p isKindOfClass:[NSPrinter class]] ? "yes" : "no");
    [info setPrinter:p];
    printf("set %s\n", [info printer] ? "yes" : "no");
    PMRelease(printer);
    [pool release];
    return 0;
}
