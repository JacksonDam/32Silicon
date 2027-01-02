// sdk: 10.6
#include <ApplicationServices/ApplicationServices.h>
#include <math.h>
#include <stdio.h>

/* Letters the style's font doesn't have, measured through the style. Lion gives no widths here. */
static ATSUStyle style_of(CFStringRef name, int size)
{
    ATSUFontID font = (ATSUFontID)ATSFontFindFromName(name, kATSOptionFlagsDefault);
    Fixed fixed = size << 16;
    ATSUAttributeTag tags[] = {kATSUFontTag, kATSUSizeTag};
    ByteCount sizes[] = {sizeof(font), sizeof(fixed)};
    ATSUAttributeValuePtr values[] = {&font, &fixed};
    ATSUStyle style;
    ATSUCreateStyle(&style);
    ATSUSetAttributes(style, 2, tags, sizes, values);
    return style;
}

static void measure(ATSUStyle style, UniChar letter)
{
    ATSUTextLayout layout;
    UniCharCount run = 1;
    ATSUCreateTextLayoutWithTextPtr(&letter, 0, 1, 1, 1, &run, &style, &layout);
    ATSUSetTransientFontMatching(layout, true);
    ATSLayoutRecord *records = NULL;
    ItemCount count = 0;
    ATSUDirectGetLayoutDataArrayPtrFromTextLayout(layout, 0, kATSUDirectDataLayoutRecordATSLayoutRecordCurrent, (void **)&records, &count);
    ATSGlyphScreenMetrics screen[2];
    ATSGlyphIdealMetrics ideal[2];
    OSStatus first = ATSUGlyphGetScreenMetrics(style, count, &records[0].glyphID, sizeof(*records), false, false, screen);
    OSStatus second = ATSUGlyphGetIdealMetrics(style, count, &records[0].glyphID, sizeof(*records), ideal);
    double width = records[1].realPos / 65536.0;
    printf("%04x: %d %d, as wide as the layout %d %d, drawn %d\n", letter, (int)first, (int)second, fabs(screen[0].deviceAdvance.x - width) <= 0.5,
           fabs(ideal[0].advance.x - width) < 0.01, screen[0].height > 5 && screen[0].width > 5);
    ATSUDirectReleaseLayoutDataArrayPtr(NULL, kATSUDirectDataLayoutRecordATSLayoutRecordCurrent, (void **)&records);
    ATSUDisposeTextLayout(layout);
}

int main(void)
{
    const UniChar letters[] = {0x9009, 0x5b9a, 0x4f20, 0x95e8, 0x3042, 'A'};
    ATSUStyle styles[] = {style_of(CFSTR("Verdana"), 12), style_of(CFSTR("Lucida Grande"), 14)};
    for (int s = 0; s < 2; ++s)
        for (int k = 0; k < 6; ++k) measure(styles[s], letters[k]);
    GlyphID none = 60000;
    ATSGlyphScreenMetrics screen;
    printf("no such glyph: %d", (int)ATSUGlyphGetScreenMetrics(styles[0], 1, &none, 0, false, false, &screen));
    printf(", %g\n", screen.deviceAdvance.x);
    return 0;
}
