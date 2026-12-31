// sdk: 10.6
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>

/* private functions that iWork '09 calls */
extern CGColorSpaceRef CGColorSpaceCreateDisplayRGB(void);
extern CGFontRef CGContextGetFont(CGContextRef);
extern int CGSMainConnectionID(void);
extern Boolean CFUniCharIsMemberOf(UTF32Char, uint32_t);

int main(void)
{
    CGColorSpaceRef space = CGColorSpaceCreateDisplayRGB();
    printf("display space: %d components\n", space ? (int)CGColorSpaceGetNumberOfComponents(space) : -1);
    static uint32_t pixels[64];
    CGContextRef context = CGBitmapContextCreate(pixels, 8, 8, 8, 32, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    printf("context: %s\n", context ? "yes" : "no");
    CGFontRef font = CGFontCreateWithFontName(CFSTR("Helvetica-Bold")), found;
    printf("no font: %s\n", CGContextGetFont(context) ? "yes" : "none");
    CGContextSetFont(context, font);
    found = CGContextGetFont(context);
    CFStringRef name = found ? CGFontCopyPostScriptName(found) : NULL;
    char text[64] = "?";
    if (name) CFStringGetCString(name, text, sizeof(text), kCFStringEncodingUTF8);
    printf("font: %s\n", text);
    printf("connection: %s\n", CGSMainConnectionID() ? "yes" : "no");
    static const UTF32Char points[] = {' ', '\n', '7', 'a', 'A', 0xe9, 0x1d400, ',', 0x3000};
    for (unsigned k = 0; k < sizeof(points) / sizeof(points[0]); ++k) {
        printf("%05x:", (unsigned)points[k]);
        for (uint32_t set = 1; set <= 12; ++set) printf(" %d", CFUniCharIsMemberOf(points[k], set) != 0);
        printf("\n");
    }
    return 0;
}
