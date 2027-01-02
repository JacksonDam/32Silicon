// sdk: 10.6
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <string.h>

/* Small letters that the style's font doesn't have stay open without antialiasing: they cover about as much as with it. */
enum { SIDE = 40 };

static ATSUStyle style_of(const char *name, double size, ATSStyleRenderingOptions options)
{
    CFStringRef wanted = CFStringCreateWithCString(NULL, name, kCFStringEncodingUTF8);
    ATSUFontID font = (ATSUFontID)ATSFontFindFromPostScriptName(wanted, kATSOptionFlagsDefault);
    CFRelease(wanted);
    Fixed fixed = (Fixed)(size * 65536);
    ATSUAttributeTag tags[] = {kATSUFontTag, kATSUSizeTag, kATSUStyleRenderingOptionsTag};
    ByteCount sizes[] = {sizeof(font), sizeof(fixed), sizeof(options)};
    ATSUAttributeValuePtr values[] = {&font, &fixed, &options};
    ATSUStyle style;
    ATSUCreateStyle(&style);
    ATSUSetAttributes(style, 3, tags, sizes, values);
    return style;
}

static double covered(const UniChar *letter, const char *font, double size, int smooth, double *width)
{
    static unsigned char pixels[SIDE * SIDE * 4];
    memset(pixels, 0, sizeof(pixels));
    CGColorSpaceRef rgb = CGColorSpaceCreateDeviceRGB();
    CGContextRef context = CGBitmapContextCreate(pixels, SIDE, SIDE, 8, SIDE * 4, rgb, kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(rgb);
    CGContextSetShouldAntialias(context, smooth);
    ATSUStyle style = style_of(font, size, smooth ? kATSStyleApplyAntiAliasing : kATSStyleNoAntiAliasing);
    ATSUTextLayout layout;
    UniCharCount run = 1;
    ATSUCreateTextLayoutWithTextPtr(letter, 0, 1, 1, 1, &run, &style, &layout);
    ATSUSetTransientFontMatching(layout, true);
    ATSUAttributeTag tag = kATSUCGContextTag;
    ByteCount bytes = sizeof(context);
    ATSUAttributeValuePtr value = &context;
    ATSUSetLayoutControls(layout, 1, &tag, &bytes, &value);
    ATSUTextMeasurement before = 0, after = 0, ascent = 0, descent = 0;
    ATSUGetUnjustifiedBounds(layout, 0, 1, &before, &after, &ascent, &descent);
    *width = after / 65536.0;
    ATSUDrawText(layout, 0, 1, 10 << 16, 12 << 16);
    CGContextFlush(context);
    ATSUDisposeTextLayout(layout);
    ATSUDisposeStyle(style);
    CGContextRelease(context);
    double sum = 0;
    for (int k = 0; k < SIDE * SIDE; ++k) sum += pixels[4 * k + 3] / 255.0;
    return sum;
}

int main(void)
{
    static const struct { const char *what; UniChar letters[6]; } texts[] = {
        {"simplified", {0x9009, 0x9879, 0x6f0f, 0x952e, 0x9f20, 0x6e32}},
        {"traditional", {0x9078, 0x9805, 0x78ba, 0x50b3, 0x9580, 0x5716}},
        {"latin", {'O', 'p', 't', 'i', 'o', 'n'}},
    };
    static const char *const fonts[] = {"Verdana", "Verdana-Bold"};
    for (int t = 0; t < 3; ++t)
        for (int f = 0; f < 2; ++f)
            for (int s = 0; s < 2; ++s) {
                double size = s ? 13.165 : 10.697, smooth = 0, plain = 0, a, b;
                int same = 1;
                for (int k = 0; k < 6; ++k) {
                    smooth += covered(&texts[t].letters[k], fonts[f], size, 1, &a);
                    plain += covered(&texts[t].letters[k], fonts[f], size, 0, &b);
                    same &= a - b < 0.5 && b - a < 0.5;
                }
                printf("%s, %s %g: drawn %d, open %d, as wide %d\n", texts[t].what, fonts[f], size, plain > 60, plain < smooth * 1.35, same);
            }
    return 0;
}
