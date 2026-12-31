/* Core Image's kernel language up to 10.12: a variable outside of a function needs no const */
#define CI_SILENCE_GL_DEPRECATION
#import <Foundation/Foundation.h>
#import <CoreImage/CoreImage.h>

@interface CIKernel (S32Kernels)
@end

@implementation CIKernel (S32Kernels)
+ (NSArray *)s32_guestKernelsWithString:(NSString *)text
{
    static NSRegularExpression *variable;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        variable = [[NSRegularExpression alloc] initWithPattern:@"^\\s*(?:float|int|bool|vec[234]|mat[234]|__color)\\s+\\w+\\s*=" options:0 error:NULL];
    });
    NSMutableString *plain = [[text mutableCopy] autorelease]; /* spaces for comments and lines of the preprocessor */
    NSRegularExpression *skipped = [NSRegularExpression regularExpressionWithPattern:@"/\\*[\\s\\S]*?\\*/|//[^\\n]*|(?m:^[ \\t]*#[^\\n]*)" options:0 error:NULL];
    for (NSTextCheckingResult *found in text ? [skipped matchesInString:text options:0 range:NSMakeRange(0, [text length])] : nil)
        [plain replaceCharactersInRange:found.range withString:[@"" stringByPaddingToLength:found.range.length withString:@" " startingAtIndex:0]];
    NSMutableArray *places = [NSMutableArray array];
    NSUInteger start = 0, depth = 0;
    for (NSUInteger k = 0; k < [plain length]; ++k) {
        const unichar u = [plain characterAtIndex:k];
        if (u == '{') ++depth;
        else if (u == '}' && depth) --depth;
        else if (u != ';') continue;
        if (depth) continue;
        const NSRange statement = NSMakeRange(start, k - start);
        start = k + 1;
        if (u == ';' && [variable firstMatchInString:plain options:0 range:statement]) {
            NSUInteger at = statement.location;
            while ([[NSCharacterSet whitespaceAndNewlineCharacterSet] characterIsMember:[plain characterAtIndex:at]]) ++at;
            [places addObject:@(at)];
        }
    }
    if ([places count]) {
        NSMutableString *changed = [[text mutableCopy] autorelease];
        for (NSNumber *at in [places reverseObjectEnumerator]) [changed insertString:@"const " atIndex:[at unsignedIntegerValue]];
        text = changed;
    }
    return [self kernelsWithString:text];
}
@end
