// sdk: 10.6
// Fonts a program brings along, activated from memory and from a file, and the text
// layouts, runs and text markers made with the plain functions.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

CFTypeID AXTextMarkerGetTypeID(void);
CFTypeID AXTextMarkerRangeGetTypeID(void);

static void put16(CFMutableDataRef d, unsigned v)
{
    UInt8 b[2] = {(UInt8)(v >> 8), (UInt8)v};
    CFDataAppendBytes(d, b, 2);
}

static void put32(CFMutableDataRef d, UInt32 v)
{
    put16(d, v >> 16);
    put16(d, v & 0xffff);
}

static CFDataRef names(void)
{
    static const char *const strings[] = {"Bridge Test", "Regular", "Bridge Test 1", "Bridge Test", "BridgeTest"};
    static const int ids[] = {1, 2, 3, 4, 6};
    CFMutableDataRef d = CFDataCreateMutable(NULL, 0), text = CFDataCreateMutable(NULL, 0);
    put16(d, 0);
    put16(d, 5);
    put16(d, 6 + 5 * 12);
    for (int k = 0; k < 5; ++k) {
        put16(d, 1);
        put16(d, 0);
        put16(d, 0);
        put16(d, (unsigned)ids[k]);
        put16(d, (unsigned)strlen(strings[k]));
        put16(d, (unsigned)CFDataGetLength(text));
        CFDataAppendBytes(text, (const UInt8 *)strings[k], (CFIndex)strlen(strings[k]));
    }
    CFDataAppendBytes(d, CFDataGetBytePtr(text), CFDataGetLength(text));
    CFRelease(text);
    return d;
}

static UInt32 sum(const UInt8 *p, CFIndex n)
{
    UInt32 total = 0;
    for (CFIndex k = 0; k < n; k += 4)
        for (int j = 0; j < 4; ++j) total += (UInt32)(k + j < n ? p[k + j] : 0) << (24 - 8 * j);
    return total;
}

static CFDataRef font_file(void)
{
    static const UInt32 tags[] = {'OS/2', 'cmap', 'cvt ', 'fpgm', 'glyf', 'head', 'hhea', 'hmtx', 'loca', 'maxp', 'name', 'post', 'prep'};
    CFDataRef tables[13];
    int count = 0;
    CGFontRef courier = CGFontCreateWithFontName(CFSTR("Courier"));
    for (int k = 0; k < 13; ++k) {
        tables[k] = tags[k] == 'name' ? names() : CGFontCopyTableForTag(courier, tags[k]);
        count += tables[k] != NULL;
    }
    CGFontRelease(courier);
    CFMutableDataRef d = CFDataCreateMutable(NULL, 0);
    put32(d, 0x00010000);
    put16(d, (unsigned)count);
    put16(d, 128);
    put16(d, 3);
    put16(d, (unsigned)(count * 16 - 128));
    UInt32 at = 12 + 16 * (UInt32)count;
    for (int k = 0; k < 13; ++k) {
        if (!tables[k]) continue;
        UInt32 size = (UInt32)CFDataGetLength(tables[k]);
        put32(d, tags[k]);
        put32(d, sum(CFDataGetBytePtr(tables[k]), (CFIndex)size));
        put32(d, at);
        put32(d, size);
        at += (size + 3) & ~3u;
    }
    for (int k = 0; k < 13; ++k) {
        if (!tables[k]) continue;
        CFDataAppendBytes(d, CFDataGetBytePtr(tables[k]), CFDataGetLength(tables[k]));
        while (CFDataGetLength(d) & 3) CFDataAppendBytes(d, (const UInt8 *)"", 1);
        CFRelease(tables[k]);
    }
    return d;
}

static void look(const char *label)
{
    ATSFontRef font = ATSFontFindFromPostScriptName(CFSTR("BridgeTest"), kATSOptionFlagsDefault), by_name = ATSFontFindFromName(CFSTR("Bridge Test"), kATSOptionFlagsDefault);
    ATSFontFamilyRef family = ATSFontFamilyFindFromName(CFSTR("Bridge Test"), kATSOptionFlagsDefault);
    ATSUFontID id = 0;
    OSStatus err = ATSUFindFontFromName("BridgeTest", 10, kFontPostscriptName, kFontNoPlatformCode, kFontNoScriptCode, kFontNoLanguageCode, &id);
    short number = -9;
    GetFNum((const unsigned char *)"\013Bridge Test", &number);
    printf("%s: font %d by name %d family %d atsui %d %d number %d\n", label, font != 0, by_name == font, family != 0, (int)err, id == font, number != 0);
    CTFontRef made = CTFontCreateWithName(CFSTR("BridgeTest"), 20, NULL);
    CFStringRef s = made ? CTFontCopyPostScriptName(made) : NULL;
    printf("%s: core text makes it %d\n", label, s && CFEqual(s, CFSTR("BridgeTest")));
    if (s) CFRelease(s);
    if (made) CFRelease(made);
}

static void activated(const char *label, ATSFontContainerRef container)
{
    ItemCount count = 0;
    ATSFontRef fonts[4] = {0, 0, 0, 0};
    OSStatus err = ATSFontFindFromContainer(container, kATSOptionFlagsDefault, 4, fonts, &count);
    CFStringRef name = NULL;
    if (count) ATSFontGetPostScriptName(fonts[0], kATSOptionFlagsDefault, &name);
    printf("%s: container %d fonts %d %d name %d\n", label, container != 0, (int)err, (int)count, name && CFEqual(name, CFSTR("BridgeTest")));
    if (name) CFRelease(name);
    look(label);
    if (count) {
        ATSFontMetrics metrics;
        err = ATSFontGetHorizontalMetrics(fonts[0], kATSOptionFlagsDefault, &metrics);
        printf("%s: metrics %d ascent %d advance %d\n", label, (int)err, metrics.ascent > 0.6 && metrics.ascent < 0.9, metrics.maxAdvanceWidth > 0.5 && metrics.maxAdvanceWidth < 0.7);
    }
    GWorldPtr world = NULL;
    Rect box = {0, 0, 40, 80};
    NewGWorld(&world, 32, &box, NULL, NULL, 0);
    SetGWorld(world, NULL);
    LockPixels(GetGWorldPixMap(world));
    EraseRect(&box);
    short number = 0;
    GetFNum((const unsigned char *)"\013Bridge Test", &number);
    TextFont(number);
    TextSize(20);
    MoveTo(2, 30);
    DrawString((const unsigned char *)"\004Mill");
    int dark = 0;
    PixMapHandle map = GetGWorldPixMap(world);
    for (int y = 0; y < 40; ++y)
        for (int x = 0; x < 80; ++x) dark += ((unsigned char *)GetPixBaseAddr(map))[y * GetPixRowBytes(map) + 4 * x + 1] < 128;
    printf("%s: quickdraw width %d dark %d\n", label, StringWidth((const unsigned char *)"\004Mill"), dark > 40);
    SetGWorld(NULL, NULL);
    DisposeGWorld(world);
}

static void put(const char *path, const void *bytes, size_t size)
{
    FILE *f = fopen(path, "wb");
    fwrite(bytes, 1, size, f);
    fclose(f);
}

static void folder(const char *label, const char *path)
{
    FSRef ref;
    ATSFontContainerRef container = 0;
    FSPathMakeRef((const UInt8 *)path, &ref, NULL);
    OSStatus err = ATSFontActivateFromFileReference(&ref, kATSFontContextLocal, kATSFontFormatUnspecified, NULL, kATSOptionFlagsDefault, &container);
    printf("%s: %d\n", label, (int)err);
    if (!err) {
        activated(label, container);
        printf("deactivate %d\n", (int)ATSFontDeactivate(container, NULL, kATSOptionFlagsDefault));
    }
    look(label);
}

static void folders(CFDataRef file)
{
    char top[64], path[128], inner[128];
    snprintf(top, sizeof(top), "/tmp/ats_activate.%d", (int)getpid());
    mkdir(top, 0755);
    folder("empty folder", top);
    snprintf(path, sizeof(path), "%s/Read me.txt", top);
    put(path, "no font", 7);
    folder("folder without a font", top);
    snprintf(inner, sizeof(inner), "%s/more", top);
    mkdir(inner, 0755);
    snprintf(path, sizeof(path), "%s/more/one.ttf", top);
    put(path, CFDataGetBytePtr(file), (size_t)CFDataGetLength(file));
    folder("font in a folder inside", top);
    unlink(path);
    rmdir(inner);
    snprintf(path, sizeof(path), "%s/one.ttf", top);
    put(path, CFDataGetBytePtr(file), (size_t)CFDataGetLength(file));
    folder("folder with a font", top);
    folder("folder once more", top);
    unlink(path);
    snprintf(path, sizeof(path), "%s/Read me.txt", top);
    unlink(path);
    rmdir(top);
}

static void activation(void)
{
    CFDataRef file = font_file();
    printf("a font of %d tables\n", CFDataGetBytePtr(file)[5]);
    look("before");
    ATSFontContainerRef container = 0;
    OSStatus err = ATSFontActivateFromMemory((LogicalAddress)CFDataGetBytePtr(file), (ByteCount)CFDataGetLength(file), kATSFontContextLocal, kATSFontFormatUnspecified, NULL,
                                             kATSOptionFlagsDefault, &container);
    printf("from memory %d\n", (int)err);
    if (!err) {
        activated("memory", container);
        printf("deactivate %d\n", (int)ATSFontDeactivate(container, NULL, kATSOptionFlagsDefault));
        look("after memory");
    }

    char path[64];
    snprintf(path, sizeof(path), "/tmp/ats_activate.%d.ttf", (int)getpid());
    FILE *f = fopen(path, "wb");
    fwrite(CFDataGetBytePtr(file), 1, (size_t)CFDataGetLength(file), f);
    fclose(f);
    FSRef ref;
    FSPathMakeRef((const UInt8 *)path, &ref, NULL);
    container = 0;
    err = ATSFontActivateFromFileReference(&ref, kATSFontContextLocal, kATSFontFormatUnspecified, NULL, kATSOptionFlagsDefault, &container);
    printf("from a file %d\n", (int)err);
    if (!err) {
        activated("file", container);
        printf("deactivate %d\n", (int)ATSFontDeactivate(container, NULL, kATSOptionFlagsDefault));
        look("after the file");
    }
    unlink(path);
    folders(file);

    UInt8 junk[200];
    memset(junk, 7, sizeof(junk));
    container = 77;
    err = ATSFontActivateFromMemory(junk, sizeof(junk), kATSFontContextLocal, kATSFontFormatUnspecified, NULL, kATSOptionFlagsDefault, &container);
    printf("junk works %d\n", !err);

    CGDataProviderRef provider = CGDataProviderCreateWithCFData(file);
    CGFontRef font = CGFontCreateWithDataProvider(provider);
    CFStringRef name = font ? CGFontCopyPostScriptName(font) : NULL;
    printf("core graphics font %d name %d units %d\n", font != NULL, name && CFEqual(name, CFSTR("BridgeTest")), font ? (int)CGFontGetUnitsPerEm(font) : 0);
    if (name) CFRelease(name);
    CGFontRelease(font);
    CGDataProviderRelease(provider);
    CFRelease(file);
    file = CFDataCreate(NULL, junk, sizeof(junk));
    provider = CGDataProviderCreateWithCFData(file);
    font = CGFontCreateWithDataProvider(provider);
    printf("core graphics font of junk %d\n", font != NULL);
    CGDataProviderRelease(provider);
    CFRelease(file);
}

static void layouts(void)
{
    ATSUTextLayout layout = NULL;
    ATSUStyle plain = NULL, large = NULL;
    printf("layout %d", (int)ATSUCreateTextLayout(&layout));
    ATSUCreateStyle(&plain);
    ATSUCreateStyle(&large);
    Fixed size = 30 << 16;
    ATSUAttributeTag tag = kATSUSizeTag;
    ByteCount bytes = sizeof(size);
    ATSUAttributeValuePtr value = &size;
    ATSUSetAttributes(large, 1, &tag, &bytes, &value);
    UniCharArrayPtr where = (UniCharArrayPtr)&size;
    UniCharCount whole = 9, text_length = 9, run_length = 9;
    UniCharArrayOffset text_offset = 9, run_at = 9;
    Boolean handle = 9;
    OSStatus err = ATSUGetTextLocation(layout, (void **)&where, &handle, &text_offset, &text_length, &whole);
    printf(" empty: %d text %d length %d of %d\n", (int)err, where != NULL, (int)text_length, (int)whole);
    UniCharArrayOffset next = 9;
    printf("without text: idle %d measure %d break %d run %d cache %d refcon %d controls %d\n", (int)ATSUIdle(layout),
           (int)ATSUGetUnjustifiedBounds(layout, 0, 1, NULL, NULL, NULL, NULL), (int)ATSUBreakLine(layout, 0, 100 << 16, false, &next),
           (int)ATSUSetRunStyle(layout, plain, 0, 1), (int)ATSUClearLayoutCache(layout, 0), (int)ATSUSetTextLayoutRefCon(layout, 5),
           (int)ATSUClearLayoutControls(layout, 0, NULL));
    printf("null layout: idle %d run %d refcon %d dispose %d\n", (int)ATSUIdle(NULL), (int)ATSUSetRunStyle(NULL, plain, 0, 1),
           (int)ATSUSetTextLayoutRefCon(NULL, 5), (int)ATSUDisposeTextLayout(NULL));
    static const UniChar text[10] = {'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j'};
    printf("text %d", (int)ATSUSetTextPointerLocation(layout, text, 2, 6, 10));
    err = ATSUGetTextLocation(layout, (void **)&where, &handle, &text_offset, &text_length, &whole);
    printf(" read back %d same %d handle %d at %d length %d of %d\n", (int)err, where == text, handle, (int)text_offset, (int)text_length, (int)whole);
    printf("run %d", (int)ATSUSetRunStyle(layout, plain, 2, 6));
    printf(" second %d", (int)ATSUSetRunStyle(layout, large, 4, 2));
    printf(" outside %d", (int)ATSUSetRunStyle(layout, large, 20, 2));
    printf(" partly outside %d", (int)ATSUSetRunStyle(layout, large, 6, 4));
    printf(" empty %d", (int)ATSUSetRunStyle(layout, large, 5, 0));
    printf(" no layout %d\n", (int)ATSUSetRunStyle(NULL, large, 4, 2));
    for (UniCharArrayOffset at = 2; at < 8; at += 2) {
        ATSUStyle style = NULL;
        err = ATSUGetRunStyle(layout, at, &style, &run_at, &run_length);
        printf("run at %d: %d %s from %d length %d\n", (int)at, (int)err, style == plain ? "plain" : style == large ? "large" : "?", (int)run_at, (int)run_length);
    }
    ATSUTextMeasurement before = 0, after = 0, ascent = 0, descent = 0;
    err = ATSUGetUnjustifiedBounds(layout, 2, 6, &before, &after, &ascent, &descent);
    printf("measured %d wide %d tall %d\n", (int)err, after > (50 << 16), ascent > (20 << 16));
    printf("too long %d no text %d\n", (int)ATSUSetTextPointerLocation(layout, text, 8, 6, 10), (int)ATSUSetTextPointerLocation(layout, NULL, 0, 6, 10));
    ATSUTextLayout made = NULL;
    ATSUStyle none = NULL;
    run_length = 6;
    printf("made with a run %d", (int)ATSUCreateTextLayoutWithTextPtr(text, 0, 6, 10, 1, &run_length, &plain, &made));
    ATSUDisposeTextLayout(made);
    printf(" no style %d", (int)ATSUCreateTextLayoutWithTextPtr(text, 0, 6, 10, 1, &run_length, &none, &made));
    printf(" too long %d\n", (int)ATSUCreateTextLayoutWithTextPtr(text, 8, 6, 10, 1, &run_length, &plain, &made));
    ATSUDisposeTextLayout(layout);
    ATSUDisposeStyle(plain);
    ATSUDisposeStyle(large);
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    activation();
    layouts();
    printf("text markers %d %d\n", AXTextMarkerGetTypeID() != 0, AXTextMarkerRangeGetTypeID() != AXTextMarkerGetTypeID());
    return 0;
}
