/* The application's 'pltt' resource 0 is its default palette: GetPalette((WindowRef)-1) gives it, and the Palette Manager uses
   its entries for windows without a palette of their own (Inside Macintosh, the Palette Manager). */
#include <stdio.h>
#include <string.h>
#include <CoreFoundation/CoreFoundation.h>
#include <stdlib.h>

typedef struct FSRef { unsigned char hidden[80]; } FSRef;
typedef struct { unsigned short red, green, blue; } RGBColor;
typedef void *Ref;
extern Boolean CFURLGetFSRef(CFURLRef url, struct FSRef *ref);
extern int FSCreateResFile(const FSRef *parent, unsigned long length, const UniChar *name, unsigned long info, const void *c,
                           FSRef *ref, void *spec);
extern short FSOpenResFile(const FSRef *ref, signed char permission);
extern char **NewHandleClear(long size);
extern void AddResource(char **data, unsigned type, short id, const unsigned char *name);
extern void UpdateResFile(short file);
extern short ResError(void);
extern int CreateNewWindow(unsigned cls, unsigned attributes, const Rect *bounds, Ref *window);
extern void SetPortWindowPort(Ref window);
extern Ref GetPalette(Ref window);
extern void SetPalette(Ref window, Ref palette, unsigned char updates);
extern Ref NewPalette(short entries, Ref colors, short usage, short tolerance);
extern void GetEntryColor(Ref palette, short entry, RGBColor *color);
extern void SetEntryColor(Ref palette, short entry, const RGBColor *color);
extern void PmForeColor(short entry);
extern void PmBackColor(short entry);
extern void GetForeColor(RGBColor *color);
extern void GetBackColor(RGBColor *color);

static void show(const char *what, RGBColor c) { printf("%s: %04x %04x %04x\n", what, c.red, c.green, c.blue); }

static int resource_file(void)
{
    const char *tmp = getenv("TMPDIR");
    FSRef parent, file;
    UniChar name[] = {'s', '3', '2', '-', 'p', 'l', 't', 't'};
    char path[1024];
    snprintf(path, sizeof(path), "%s/s32-pltt", tmp && *tmp ? tmp : "/tmp");
    remove(path);
    *strrchr(path, '/') = 0;
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), true);
    if (!url || !CFURLGetFSRef(url, &parent)) return -1;
    FSCreateResFile(&parent, 8, name, 0, NULL, &file, NULL);
    return FSOpenResFile(&file, 3);
}

int main(void)
{
    static const RGBColor colors[3] = {{0xffff, 0xffff, 0xffff}, {0xcccc, 0x1111, 0x2222}, {0x3333, 0x4444, 0xeeee}};
    int file = resource_file();
    char **data = NewHandleClear(16 + 3 * 16);
    *(short *)*data = 3;
    for (int k = 0; k < 3; ++k) memcpy(*data + 16 + 16 * k, &colors[k], 6);
    AddResource(data, 'pltt', 0, (const unsigned char *)"");
    UpdateResFile((short)file);
    printf("file %d, added %d\n", file > 0, ResError());

    Rect r = {100, 100, 200, 200};
    Ref window = NULL;
    RGBColor c = {1, 2, 3};
    CreateNewWindow(6, 0, &r, &window);
    SetPortWindowPort(window);
    PmForeColor(1);
    PmBackColor(2);
    GetForeColor(&c);
    show("fore 1", c);
    GetBackColor(&c);
    show("back 2", c);
    printf("window's own: %s\n", GetPalette(window) ? "a palette" : "none");
    Ref application = GetPalette((Ref)-1);
    GetEntryColor(application, 2, &c);
    show("application 2", c);
    printf("the same again %d\n", application == GetPalette((Ref)-1));

    Ref other = NewPalette(2, NULL, 0, 0);
    SetEntryColor(other, 1, &colors[2]);
    SetPalette((Ref)-1, other, 0);
    PmForeColor(1);
    GetForeColor(&c);
    show("after another is set, fore 1", c);
    return 0;
}
