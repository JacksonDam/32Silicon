#import <Foundation/Foundation.h>
extern int asked_by_plugin(void);
int plugged_value = 55;
int plugged_add(int a, int b) { return a + b; }
@interface Second : NSObject @end
@implementation Second @end
@interface Plugged : NSObject @end
@implementation Plugged
+ (void)load { printf("+load of the plug-in\n"); }
- (NSString *)answer { return [NSString stringWithFormat:@"answer %d", asked_by_plugin()]; }
@end
