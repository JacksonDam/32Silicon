/* NSPrintInfo shares its objects with the printing functions of Carbon; the types of these methods say only void * */
#include "printing.h"
#import <AppKit/AppKit.h>

@interface NSPrintInfo (S32Printing)
@end

@implementation NSPrintInfo (S32Printing)
- (uint32_t)s32_guestPrintSession { return s32_print_object(S32_PRINT_SESSION, [self PMPrintSession]); }
- (uint32_t)s32_guestPageFormat { return s32_print_object(S32_PRINT_FORMAT, [self PMPageFormat]); }
- (uint32_t)s32_guestPrintSettings { return s32_print_object(S32_PRINT_SETTINGS, [self PMPrintSettings]); }
@end
