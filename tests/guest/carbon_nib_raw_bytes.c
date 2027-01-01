// sdk: 10.6
/* A nib as Interface Builder wrote it: commands that are small numbers stand there as raw bytes, which XML doesn't allow, and bytes
   above 127 as Mac Roman. With a data browser and its columns, an icon, arrows and a separator. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define C(cls, id, more) "<object class=\"IBCarbon" cls "\" id=\"1" #id "\"><int name=\"controlID\">" #id "</int>" \
                         "<string name=\"bounds\">10 10 110 410</string>" more "</object>\n"
#define I(name, n) "<int name=\"" name "\">" #n "</int>"
#define T(name, v) "<ostype name=\"" name "\">" v "</ostype>"
#define S(name, v) "<string name=\"" name "\">" v "</string>"

static const char xml[] =
    "<?xml version=\"1.0\" standalone=\"yes\"?>\n<object class=\"NSIBObjectData\">"
    "<object name=\"rootObject\" class=\"NSCustomObject\" id=\"1\"/><array count=\"2\" name=\"allObjects\">"
    "<object class=\"IBCarbonRootControl\" id=\"20\"><string name=\"bounds\">0 0 200 500</string>"
    "<array count=\"8\" name=\"subviews\">\n"
    C("Button", 1, T("command", "\0\0\x03\xc3\x88")) C("Button", 2, T("command", "\0\0\x13\xc3\xa2"))
    C("Button", 3, T("command", "\0\0\0\x0a")) C("Button", 4, T("command", "abou"))
    C("DBListView", 5, I("hiliteStyle", 1) I("selectionFlags", 10) "<array count=\"2\" name=\"listViewColumns\">"
      "<object class=\"IBCarbonDBListViewColumn\">" T("propertyID", "Acti") I("propertyFlags", 0) I("sortOrder", 1)
      I("minWidth", 200) I("maxWidth", 300) "</object>"
      "<object class=\"IBCarbonDBListViewColumn\">" T("propertyID", "Prim") T("propertyType", "????") I("propertyFlags", 65536)
      I("sortOrder", 2) I("minWidth", 100) I("maxWidth", 120) S("titleString", "First") "</object></array>")
    C("LittleArrows", 6, I("minimumValue", 1) I("maximumValue", 6) I("initialValue", 3)) C("Separator", 7, "")
    C("Icon", 8, I("contentType", 132) I("creator", 1835098995) I("contentResID", 1095782476))
    "</array></object>"
    "<object class=\"IBCarbonWindow\" id=\"30\"><string name=\"windowRect\">100 100 300 600</string>"
    "<reference name=\"rootControl\" idRef=\"20\"/></object></array>"
    "<dictionary count=\"1\" name=\"nameTable\"><string>Window</string><reference idRef=\"30\"/></dictionary></object>\n";

static CFBundleRef make_bundle(void)
{
    const char *tmp = getenv("TMPDIR"), *parts[] = {"", "/Contents", "/Contents/Resources", "/Contents/Resources/Test.nib"};
    char dir[512], path[600];
    snprintf(dir, sizeof(dir), "%s/s32-nib-raw.bundle", tmp && *tmp ? tmp : "/tmp");
    for (int k = 0; k < 4; ++k) {
        snprintf(path, sizeof(path), "%s%s", dir, parts[k]);
        mkdir(path, 0755);
    }
    snprintf(path, sizeof(path), "%s/Contents/Resources/Test.nib/objects.xib", dir);
    FILE *f = fopen(path, "w");
    if (!f) return NULL;
    fwrite(xml, 1, sizeof(xml) - 1, f);
    fclose(f);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)dir, (CFIndex)strlen(dir), true);
    return url ? CFBundleCreate(NULL, url) : NULL;
}

static void code(unsigned v) { printf(" %c%c%c%c", v >> 24, v >> 16 & 255, v >> 8 & 255, v & 255); }

static void browser(ControlRef control)
{
    DataBrowserSelectionFlags flags = 0;
    DataBrowserTableViewHiliteStyle hilite = 9;
    UInt32 columns = 0;
    GetDataBrowserSelectionFlags(control, &flags);
    GetDataBrowserTableViewHiliteStyle(control, &hilite);
    GetDataBrowserTableViewColumnCount(control, &columns);
    printf("  selection %u, hilite %u, %u columns\n", (unsigned)flags, (unsigned)hilite, (unsigned)columns);
    for (UInt32 k = 0; k < columns; ++k) {
        DataBrowserPropertyID property = 0;
        DataBrowserListViewHeaderDesc header = {.version = kDataBrowserListViewLatestHeaderDesc};
        UInt16 width = 0;
        char title[64] = "none";
        GetDataBrowserTableViewColumnProperty(control, k, &property);
        GetDataBrowserTableViewNamedColumnWidth(control, property, &width);
        GetDataBrowserListViewHeaderDesc(control, property, &header);
        if (header.titleString) CFStringGetCString(header.titleString, title, sizeof(title), kCFStringEncodingUTF8);
        printf(" ");
        code(property);
        printf(" %d to %d, within %d, order %d, title %s\n", header.minimumWidth, header.maximumWidth,
               width >= header.minimumWidth && width <= header.maximumWidth, header.initialOrder, title);
    }
}

int main(void)
{
    IBNibRef nib = NULL;
    WindowRef window = NULL;
    CFBundleRef bundle = make_bundle();
    int err = bundle ? CreateNibReferenceWithCFBundle(bundle, CFSTR("Test"), &nib) : -1;
    printf("nib %d, window %d\n", err, nib ? (int)CreateWindowFromNib(nib, CFSTR("Window"), &window) : -1);
    for (int k = 1; window && k <= 8; ++k) {
        ControlID id = {0, k};
        ControlRef control = NULL;
        ControlKind kind = {0, 0};
        UInt32 command = 0;
        if (GetControlByID(window, &id, &control) || !control) {
            printf("%d missing\n", k);
            continue;
        }
        GetControlKind(control, &kind);
        GetControlCommandID(control, &command);
        printf("%d", k);
        code(kind.kind);
        printf(", command %#x, value %d of %d to %d\n", (unsigned)command, (int)GetControl32BitValue(control),
               (int)GetControl32BitMinimum(control), (int)GetControl32BitMaximum(control));
        ControlButtonContentInfo content = {0};
        if (k == 5) browser(control);
        if (k == 8 && !GetControlData(control, 0, kControlIconContentTag, sizeof(content), &content, NULL))
            printf("  content %d, there %d\n", content.contentType, content.u.iconRef != NULL);
    }
    return 0;
}
