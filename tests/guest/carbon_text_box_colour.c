/* The colour of DrawThemeTextBox in a port. Appearance.h: "None of DrawThemeTextBox's parameters imply a color", "a color based on
   the current Quickdraw port's foreground color and the grayishTextOr mode (if set) will be used to draw the text". */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>

typedef struct { unsigned short red, green, blue; } RGBColor;
extern int QTNewGWorld(void **world, unsigned format, const short *bounds, void *table, void *device, unsigned flags);
extern void SetGWorld(void *world, void *device);
extern void **GetGWorldPixMap(void *world);
extern unsigned char LockPixels(void **map);
extern unsigned char *GetPixBaseAddr(void **map);
extern long GetPixRowBytes(void **map);
extern void RGBForeColor(const RGBColor *color);
extern void EraseRect(const short rect[4]);
extern void TextMode(short mode);
extern int DrawThemeTextBox(CFStringRef text, unsigned short font, unsigned state, unsigned char wrap, const short box[4],
                            short just, void *context);

static void *world;
static const short all[4] = {0, 0, 40, 200};

/* The pixel furthest from the white background */
static void draw(const char *what, unsigned state, short mode, RGBColor color)
{
    EraseRect(all);
    RGBForeColor(&color);
    TextMode(mode);
    int err = DrawThemeTextBox(CFSTR("MMMM"), 0, state, 0, all, 0, NULL);
    void **map = GetGWorldPixMap(world);
    int darkest = 3 * 255, r = 255, g = 255, b = 255;
    for (int y = 0; y < 40; ++y) {
        const unsigned char *p = GetPixBaseAddr(map) + y * GetPixRowBytes(map);
        for (int x = 0; x < 200; ++x, p += 4) {
            if (p[1] + p[2] + p[3] >= darkest) continue;
            darkest = p[1] + p[2] + p[3];
            r = p[1], g = p[2], b = p[3];
        }
    }
    printf("%s: %d, %s\n", what, err,
           r > 200 && g < 60 && b < 60     ? "red"
           : r < 60 && g < 60 && b > 200   ? "blue"
           : r < 60 && g < 60 && b < 60    ? "black"
           : r > 200 && g > 90 && g < 180 && b > 90 && b < 180 ? "half red"
                                           : "another colour");
}

int main(void)
{
    static const RGBColor red = {0xffff, 0, 0}, blue = {0, 0, 0xffff}, black = {0, 0, 0};
    enum { INACTIVE, ACTIVE, SRC_OR = 1, GRAYISH = 49 };
    QTNewGWorld(&world, 32, all, NULL, NULL, 0);
    LockPixels(GetGWorldPixMap(world));
    SetGWorld(world, NULL);
    draw("active, red", ACTIVE, SRC_OR, red);
    draw("inactive, blue", INACTIVE, SRC_OR, blue);
    draw("inactive, black", INACTIVE, SRC_OR, black);
    draw("greyed, red", ACTIVE, GRAYISH, red);
    return 0;
}
