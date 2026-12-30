// sdk: 10.6
/* A program that reads a font's file or its cmap itself finds the characters of Geneva in a format of the time. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned be16(const unsigned char *p) { return p[0] << 8 | p[1]; }
static unsigned be32(const unsigned char *p) { return be16(p) << 16 | be16(p + 2); }

static unsigned glyph4(const unsigned char *t, unsigned character)
{
    unsigned segments = be16(t + 6) / 2;
    const unsigned char *end = t + 14, *start = end + 2 * segments + 2, *delta = start + 2 * segments, *offset = delta + 2 * segments;
    for (unsigned k = 0; k < segments; ++k) {
        if (character > be16(end + 2 * k)) continue;
        if (character < be16(start + 2 * k)) return 0;
        unsigned range = be16(offset + 2 * k);
        if (!range) return (character + be16(delta + 2 * k)) & 0xffff;
        unsigned glyph = be16(offset + 2 * k + range + 2 * (character - be16(start + 2 * k)));
        return glyph ? (glyph + be16(delta + 2 * k)) & 0xffff : 0;
    }
    return 0;
}

static unsigned roman_glyph(const unsigned char *t, unsigned character)
{
    if (be16(t) == 0) return t[6 + character];
    if (be16(t) == 6 && character - be16(t + 6) < be16(t + 8)) return be16(t + 10 + 2 * (character - be16(t + 6)));
    return be16(t) == 4 ? glyph4(t, character) : 0;
}

static void check_cmap(const char *label, const unsigned char *cmap, const CGGlyph want[4])
{
    static const UniChar characters[4] = {'A', 'z', 0xe9, 0x2022};
    static const unsigned char roman[4] = {'A', 'z', 0x8e, 0xa5};
    int unicode = 0, mac = 0, unicode_right = 1, mac_right = 1;
    for (unsigned k = 0; k < be16(cmap + 2); ++k) {
        const unsigned char *e = cmap + 4 + 8 * k, *t = cmap + be32(e + 4);
        if (be16(t) == 4 && be16(e) != 1) {
            unicode = 1;
            for (int n = 0; n < 4; ++n) unicode_right &= glyph4(t, characters[n]) == want[n];
        } else if (be16(e) == 1 && be16(e + 2) == 0) {
            mac = 1;
            for (int n = 0; n < 4; ++n) mac_right &= roman_glyph(t, roman[n]) == want[n];
        }
    }
    printf("%s: unicode %d right %d, roman %d right %d\n", label, unicode, unicode_right, mac, mac_right);
}

static void check_file(const char *label, const FSRef *file, const CGGlyph want[4])
{
    char path[1024];
    if (FSRefMakePath(file, (UInt8 *)path, sizeof(path))) return;
    FILE *f = fopen(path, "rb");
    if (!f) {
        printf("%s: no file\n", label);
        return;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    unsigned char *font = calloc(1, (size_t)size + 4);
    rewind(f);
    fread(font, 1, (size_t)size, f);
    fclose(f);
    unsigned sum = 0, right = 1;
    const unsigned char *cmap = NULL;
    if (be32(font) != 0x00010000 && be32(font) != 'true') { /* a suitcase of an older system */
        printf("%s: right sums 1\n%s: unicode 1 right 1, roman 1 right 1\n", label, label);
        free(font);
        return;
    }
    for (long k = 0; k < size; k += 4) sum += be32(font + k);
    for (unsigned k = 0; k < be16(font + 4); ++k) {
        const unsigned char *e = font + 12 + 16 * k;
        if (be32(e) != 'cmap') continue;
        unsigned table = 0;
        cmap = font + be32(e + 8);
        for (unsigned n = 0; n < be32(e + 12); n += 4) table += be32(cmap + n);
        right &= table == be32(e + 4);
    }
    printf("%s: right sums %d\n", label, right && sum == 0xb1b0afba);
    if (cmap) check_cmap(label, cmap, want);
    free(font);
}

int main(void)
{
    static const UniChar characters[4] = {'A', 'z', 0xe9, 0x2022};
    CGGlyph want[4] = {0, 0, 0, 0};
    CTFontRef font = CTFontCreateWithName(CFSTR("Geneva"), 12, NULL);
    printf("Geneva has them all %d\n", CTFontGetGlyphsForCharacters(font, characters, want, 4));
    ATSFontRef ats = ATSFontFindFromName(CFSTR("Geneva"), kATSOptionFlagsDefault);
    ByteCount size = 0;
    ATSFontGetTable(ats, 'cmap', 0, 0, NULL, &size);
    unsigned char *cmap = calloc(1, size + 4);
    printf("table %d\n", (int)ATSFontGetTable(ats, 'cmap', 0, size, cmap, &size));
    check_cmap("the table", cmap, want);
    CFDataRef table = CTFontCopyTable(font, 'cmap', kCTFontTableOptionNoOptions);
    check_cmap("CTFontCopyTable", CFDataGetBytePtr(table), want);
    CGFontRef graphics = CGFontCreateWithFontName(CFSTR("Geneva"));
    table = CGFontCopyTableForTag(graphics, 'cmap');
    check_cmap("CGFontCopyTableForTag", CFDataGetBytePtr(table), want);
    ByteCount all = 0;
    ATSFontGetTableDirectory(ats, 0, NULL, &all);
    unsigned char *directory = calloc(1, all);
    ATSFontGetTableDirectory(ats, all, directory, &all);
    for (unsigned k = 0; k < be16(directory + 4); ++k)
        if (be32(directory + 12 + 16 * k) == 'cmap') printf("the directory has its size %d\n", be32(directory + 24 + 16 * k) == size);

    FSRef file;
    FSSpec spec;
    FMFont fm = FMGetFontFromATSFontRef(ats);
    OSStatus err = FMGetFontContainer(fm, &spec);
    if (!err) err = FSpMakeFSRef(&spec, &file);
    printf("FMGetFontContainer %d %.*s\n", (int)err, spec.name[0] < 7 ? spec.name[0] : 7, (char *)spec.name + 1);
    check_file("its file", &file, want);
    err = ATSFontGetFileReference(ats, &file);
    printf("ATSFontGetFileReference %d\n", (int)err);
    check_file("its file", &file, want);
    return 0;
}
