// sdk: 10.6
#include <ApplicationServices/ApplicationServices.h>
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>

static void measure(const char *name, int points)
{
    ATSFontRef font = ATSFontFindFromName(CFStringCreateWithCString(NULL, name, kCFStringEncodingUTF8), kATSOptionFlagsDefault);
    ATSUStyle style;
    ATSUCreateStyle(&style);
    Fixed size = points << 16;
    ATSUFontID id = (ATSUFontID)font;
    ATSUAttributeTag tags[] = {kATSUFontTag, kATSUSizeTag};
    ByteCount sizes[] = {sizeof(id), sizeof(size)};
    ATSUAttributeValuePtr values[] = {&id, &size};
    printf("%s %d: %d\n", name, points, (int)ATSUSetAttributes(style, 2, tags, sizes, values));
    static UniChar letters[] = {'n', 'A', 'i', 'f', 'W', 'j', ' ', '.', 'm', '1'};
    for (int k = 0; k < 10; ++k) {
        ATSUTextLayout layout;
        UniCharCount run = 1;
        ATSUCreateTextLayoutWithTextPtr(letters + k, 0, 1, 1, 1, &run, &style, &layout);
        ATSLayoutRecord *records = NULL;
        ItemCount n = 0;
        ATSUDirectGetLayoutDataArrayPtrFromTextLayout(layout, 0, kATSUDirectDataLayoutRecordATSLayoutRecordCurrent, (void **)&records, &n);
        GlyphID glyph = records[0].glyphID;
        ATSUDirectReleaseLayoutDataArrayPtr(NULL, kATSUDirectDataLayoutRecordATSLayoutRecordCurrent, (void **)&records);
        ATSUDisposeTextLayout(layout);
        ATSGlyphScreenMetrics screen;
        ATSGlyphIdealMetrics ideal;
        memset(&screen, 0, sizeof(screen));
        memset(&ideal, 0, sizeof(ideal));
        ATSUGlyphGetScreenMetrics(style, 1, &glyph, 0, false, false, &screen);
        ATSUGlyphGetIdealMetrics(style, 1, &glyph, 0, &ideal);
        printf("  %c: %g wide, sides %.3f %.3f; ideal %.3f wide, sides %.3f %.3f\n", letters[k], screen.deviceAdvance.x, screen.sideBearing.x,
               screen.otherSideBearing.x, ideal.advance.x, ideal.sideBearing.x, ideal.otherSideBearing.x);
    }
    ATSUDisposeStyle(style);
}

int main(void)
{
    static const char *const names[] = {"Verdana", "Lucida Grande", "Trebuchet MS"};
    for (int k = 0; k < 3; ++k) {
        measure(names[k], 12);
        measure(names[k], 18);
    }
    return 0;
}
