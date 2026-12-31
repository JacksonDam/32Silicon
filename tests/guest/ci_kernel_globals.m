// sdk: 10.6
// framework: QuartzCore
#import <AppKit/AppKit.h>
#import <QuartzCore/QuartzCore.h>
#include <stdio.h>

/* Core Image took variables outside of a function without const */
static void try(const char *what, NSString *text)
{
    NSArray *kernels = [CIKernel kernelsWithString:text];
    printf("%s: %d", what, (int)[kernels count]);
    for (CIKernel *k in kernels) printf(" %s", [[k name] UTF8String]);
    printf("\n");
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    NSString *use = @"kernel vec4 dim(sampler s) { vec4 p = sample(s, samplerCoord(s)); return p * A; }\n";
    try("plain", [@"float A = 0.5;\n" stringByAppendingString:use]);
    try("const", [@"const float A = 0.5;\n" stringByAppendingString:use]);
    try("after a comment", [@"/* A = 1; { */ // x {\nfloat A = 0.5; vec2 B = vec2(1.0, 2.0);\n" stringByAppendingString:use]);
    try("two", [NSString stringWithFormat:@"float A = 0.5;\nfloat half(float x) { float y = x; return y * A; }\n%@kernel vec4 other(__color c) { float A = 2.0; return c * half(A); }\n", use]);
    [pool release];
    return 0;
}
