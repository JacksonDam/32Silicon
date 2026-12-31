// sdk: 10.6
#import <Foundation/Foundation.h>

@interface InLibrary : NSObject
@end
@implementation InLibrary
@end

Class library_class(void) { return [InLibrary class]; }
