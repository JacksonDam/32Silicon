/* The kinds, sizes, ranges, visibility and state that CreateWindowFromNib gives the controls of an archive. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct control_id { unsigned signature; int id; };
extern int CreateNibReferenceWithCFBundle(CFBundleRef bundle, CFStringRef name, void **nib);
extern int CreateWindowFromNib(void *nib, CFStringRef name, void **window);
extern int GetControlByID(void *window, const struct control_id *id, void **control);
extern int GetControlKind(void *control, unsigned kind[2]);
extern int GetControlData(void *control, short part, unsigned tag, long size, void *data, long *actual);
extern int GetControlFeatures(void *control, unsigned *features);
extern int EmbedControl(void *control, void *container);
extern int CountSubControls(void *control, unsigned short *count);
extern int GetControl32BitValue(void *control);
extern int GetControl32BitMinimum(void *control);
extern int GetControl32BitMaximum(void *control);
extern unsigned char IsControlVisible(void *control);
extern unsigned char IsControlEnabled(void *control);

#define C(cls, id, more) "<object class=\"IBCarbon" cls "\" id=\"1" #id "\"><int name=\"controlID\">" #id "</int>" \
                         "<string name=\"bounds\">10 10 40 110</string>" more "</object>\n"
#define I(name, n) "<int name=\"" name "\">" #n "</int>"
#define B(name, v) "<boolean name=\"" name "\">" v "</boolean>"

static const char *xml =
    "<?xml version=\"1.0\" standalone=\"yes\"?>\n<object class=\"NSIBObjectData\">"
    "<object name=\"rootObject\" class=\"NSCustomObject\" id=\"1\"/><array count=\"2\" name=\"allObjects\">"
    "<object class=\"IBCarbonRootControl\" id=\"20\"><string name=\"bounds\">0 0 200 200</string>"
    "<array count=\"17\" name=\"subviews\">\n"
    C("StaticText", 1, I("controlSize", 3)) C("StaticText", 2, I("controlSize", 1)) C("StaticText", 3, I("controlSize", 2))
    C("CheckBox", 4, B("hidden", "TRUE") I("controlSize", 1)) C("RadioButton", 5, B("enabled", "FALSE"))
    C("BevelButton", 6, I("bevelThickness", 1) I("textAlignment", -1) I("textOffset", 1))
    C("Slider", 7, I("numTickMarks", 5) I("minimumValue", 2) I("maximumValue", 18) I("initialValue", 5))
    C("ProgressBar", 8, B("indeterminate", "FALSE")) C("GroupBox", 9, "") C("GroupBox", 10, I("titleType", 1))
    C("PopupButton", 11, I("selectedItem", 2)
      "<object class=\"IBCarbonMenu\" name=\"menu\" id=\"40\"><array count=\"3\" name=\"items\">"
      "<object class=\"IBCarbonMenuItem\" id=\"41\"><string name=\"title\">One</string></object>"
      "<object class=\"IBCarbonMenuItem\" id=\"42\"><string name=\"title\">Two</string></object>"
      "<object class=\"IBCarbonMenuItem\" id=\"43\"><string name=\"title\">Three</string></object></array></object>")
    C("UserPane", 12, "")
    C("Tab", 13, I("size", 1) "<array count=\"2\" name=\"tabItems\">"
      "<dictionary count=\"2\"><string>tabEnabled</string><string>1</string><string>tabName</string><string>First</string></dictionary>"
      "<dictionary count=\"2\"><string>tabEnabled</string><string>0</string><string>tabName</string><string>Second</string></dictionary>"
      "</array>")
    C("RadioGroup", 14, I("numRows", 3) I("selectedRow", 2) "<array count=\"3\" name=\"radioTitles\">"
      "<array count=\"1\"><string>A</string></array><array count=\"1\"><string>B</string></array>"
      "<array count=\"1\"><string>C</string></array></array>")
    C("RoundButton", 15, "") C("UserPane", 16, I("featureBits", 2))
    "</array></object>"
    "<object class=\"IBCarbonWindow\" id=\"30\"><string name=\"windowRect\">100 100 300 300</string>"
    "<reference name=\"rootControl\" idRef=\"20\"/></object></array>"
    "<dictionary count=\"1\" name=\"nameTable\"><string>Controls</string><reference idRef=\"30\"/></dictionary></object>\n";

static CFBundleRef make_bundle(void)
{
    const char *tmp = getenv("TMPDIR"), *parts[] = {"", "/Contents", "/Contents/Resources", "/Contents/Resources/Test.nib"};
    char dir[512], path[600];
    snprintf(dir, sizeof(dir), "%s/s32-nib-controls.bundle", tmp && *tmp ? tmp : "/tmp");
    for (int k = 0; k < 4; ++k) {
        snprintf(path, sizeof(path), "%s%s", dir, parts[k]);
        mkdir(path, 0755);
    }
    snprintf(path, sizeof(path), "%s/Contents/Resources/Test.nib/objects.xib", dir);
    FILE *f = fopen(path, "w");
    if (!f) return NULL;
    fputs(xml, f);
    fclose(f);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)dir, (CFIndex)strlen(dir), true);
    return url ? CFBundleCreate(NULL, url) : NULL;
}

int main(void)
{
    void *nib = NULL, *window = NULL;
    CFBundleRef bundle = make_bundle();
    int err = bundle ? CreateNibReferenceWithCFBundle(bundle, CFSTR("Test"), &nib) : -1;
    printf("nib %d, window %d\n", err, nib ? CreateWindowFromNib(nib, CFSTR("Controls"), &window) : -1);
    for (int k = 1; window && k <= 16; ++k) {
        struct control_id id = {0, k};
        void *control = NULL;
        unsigned kind[2] = {0, 0};
        if (GetControlByID(window, &id, &control) || !control) {
            printf("%d missing\n", k);
            continue;
        }
        GetControlKind(control, kind);
        printf("%d %c%c%c%c", k, kind[1] >> 24, kind[1] >> 16 & 255, kind[1] >> 8 & 255, kind[1] & 255);
        short size = -1;
        if (!GetControlData(control, 0, 'size', 2, &size, NULL)) printf(" size %d", size);
        printf(" value %d of %d-%d visible %d enabled %d\n", GetControl32BitValue(control), GetControl32BitMinimum(control),
               GetControl32BitMaximum(control), IsControlVisible(control), IsControlEnabled(control));
        unsigned short count = 0;
        if (k == 14 && !CountSubControls(control, &count)) printf("14 has %d buttons\n", count);
        for (short tab = 1; k == 13 && tab <= 2; ++tab) {
            struct { short version, icon; unsigned char name[256]; } info = {0, 0, {0}};
            unsigned char enabled = 9;
            GetControlData(control, tab, 'tabi', sizeof(info), &info, NULL);
            GetControlData(control, tab, 'enab', 1, &enabled, NULL);
            printf("tab %d \"%.*s\" enabled %d\n", tab, info.name[0], (char *)info.name + 1, enabled);
        }
    }
    for (int k = 12; window && k <= 16; k += 4) {
        struct control_id id = {0, k}, button = {0, 15};
        void *pane = NULL, *inside = NULL;
        unsigned features = 0;
        GetControlByID(window, &id, &pane);
        GetControlByID(window, &button, &inside);
        int err = GetControlFeatures(pane, &features);
        printf("pane %d: features %d, embeds %u, a button in it %d\n", k, err, features >> 1 & 1, EmbedControl(inside, pane));
    }
    return 0;
}
