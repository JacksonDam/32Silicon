// sdk: 10.6
/* The bounds in a nib count from the window's corner. In a compositing window a view's frame counts from the view around it,
   and the nib names that as viewFrame. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define VIEWS \
    "<array count=\"2\" name=\"subviews\">" \
    "<object class=\"IBCarbonUserPane\" id=\"21\"><string name=\"bounds\">50 40 250 340 </string>" \
    "<string name=\"viewFrame\">40 50 300 200 </string><int name=\"controlID\">1</int>" \
    "<array count=\"3\" name=\"subviews\">" \
    "<object class=\"IBCarbonButton\" id=\"22\"><string name=\"bounds\">70 60 90 140 </string>" \
    "<string name=\"viewFrame\">20 20 80 20 </string><int name=\"controlID\">2</int></object>" \
    "<object class=\"IBCarbonButton\" id=\"23\"><string name=\"bounds\">100 60 120 140 </string><int name=\"controlID\">3</int></object>" \
    "<object class=\"IBCarbonRadioGroup\" id=\"24\"><string name=\"bounds\">130 60 170 160 </string>" \
    "<string name=\"viewFrame\">20 80 100 40 </string><int name=\"controlID\">4</int><int name=\"numRows\">2</int>" \
    "<array count=\"2\" name=\"radioTitles\"><array count=\"1\"><string>A</string></array>" \
    "<array count=\"1\"><string>B</string></array></array></object>" \
    "</array></object>" \
    "<object class=\"IBCarbonButton\" id=\"25\"><string name=\"bounds\">260 40 280 120 </string>" \
    "<string name=\"viewFrame\">40 260 80 20 </string><int name=\"controlID\">5</int></object>" \
    "</array>"
#define WINDOW(id, root, more) \
    "<object class=\"IBCarbonRootControl\" id=\"" root "\"><string name=\"bounds\">0 0 300 400 </string>" VIEWS "</object>" \
    "<object class=\"IBCarbonWindow\" id=\"" id "\"><string name=\"windowRect\">100 100 400 500 </string>" \
    "<reference name=\"rootControl\" idRef=\"" root "\"/>" more "</object>"

static const char *nib_xml =
    "<?xml version=\"1.0\" standalone=\"yes\"?>\n<object class=\"NSIBObjectData\">"
    "<object name=\"rootObject\" class=\"NSCustomObject\" id=\"1\"/><array count=\"4\" name=\"allObjects\">"
    WINDOW("30", "20", "<boolean name=\"compositing\">TRUE</boolean>") WINDOW("31", "19", "")
    "</array><dictionary count=\"2\" name=\"nameTable\"><string>New</string><reference idRef=\"30\"/>"
    "<string>Old</string><reference idRef=\"31\"/></dictionary></object>\n";

static CFBundleRef make_bundle(void)
{
    const char *tmp = getenv("TMPDIR"), *parts[] = {"", "/Contents", "/Contents/Resources", "/Contents/Resources/Test.nib"};
    char dir[512], path[600];
    snprintf(dir, sizeof(dir), "%s/s32-nib-frames.bundle", tmp && *tmp ? tmp : "/tmp");
    for (int k = 0; k < 4; ++k) {
        snprintf(path, sizeof(path), "%s%s", dir, parts[k]);
        mkdir(path, 0755);
    }
    snprintf(path, sizeof(path), "%s/Contents/Resources/Test.nib/objects.xib", dir);
    FILE *f = fopen(path, "w");
    if (!f) return NULL;
    fputs(nib_xml, f);
    fclose(f);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)dir, (CFIndex)strlen(dir), true);
    return url ? CFBundleCreate(NULL, url) : NULL;
}

int main(void)
{
    IBNibRef nib = NULL;
    CFBundleRef bundle = make_bundle();
    if (!bundle || CreateNibReferenceWithCFBundle(bundle, CFSTR("Test"), &nib)) return 1;
    const CFStringRef names[] = {CFSTR("New"), CFSTR("Old")};
    for (int k = 0; k < 2; ++k) {
        WindowRef window = NULL;
        printf("%s window %d\n", k ? "an old" : "a compositing", (int)CreateWindowFromNib(nib, names[k], &window));
        for (int id = 1; window && id <= 5; ++id) {
            ControlID which = {0, id};
            ControlRef control = NULL;
            Rect r;
            if (GetControlByID(window, &which, &control)) continue;
            GetControlBounds(control, &r);
            printf("  %d at %d %d, %d by %d\n", id, r.left, r.top, r.right - r.left, r.bottom - r.top);
            UInt16 count = 0;
            if (id == 4) CountSubControls(control, &count);
            for (UInt16 n = 1; n <= count; ++n) {
                ControlRef button;
                GetIndexedSubControl(control, n, &button);
                GetControlBounds(button, &r);
                printf("    button at %d %d, %d by %d\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
            }
        }
        if (window) DisposeWindow(window);
    }
    return 0;
}
