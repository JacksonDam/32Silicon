/* The window list of a standard Window menu, from an archive (the menu Interface Builder names _NSWindowsMenu) and from
   CreateStandardWindowMenu. MacWindows.h: GetIndMenuItemWithCommandID fills the menu; CarbonEvents.h: a program finds the
   list's ends by kHICommandWindowListSeparator and kHICommandWindowListTerminator and puts its own items outside them. */
#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef void *Ref;
extern int CreateNibReferenceWithCFBundle(CFBundleRef bundle, CFStringRef name, Ref *nib);
extern int SetMenuBarFromNib(Ref nib, CFStringRef name);
extern int CreateStandardWindowMenu(unsigned options, Ref *menu);
extern int GetIndMenuItemWithCommandID(Ref menu, unsigned command, unsigned nth, Ref *found, unsigned short *index);
extern unsigned short CountMenuItems(Ref menu);
extern int CopyMenuItemTextAsCFString(Ref menu, unsigned short item, CFStringRef *text);
extern int InsertMenuItemTextWithCFString(Ref menu, CFStringRef text, unsigned short after, unsigned attributes, unsigned command);
extern int GetMenuItemAttributes(Ref menu, unsigned short item, unsigned *attributes);
extern int SetMenuItemCommandKey(Ref menu, unsigned short item, unsigned char is_virtual, unsigned short key);
extern int GetMenuItemCommandKey(Ref menu, unsigned short item, unsigned char is_virtual, unsigned short *key);
extern int CreateNewWindow(unsigned window_class, unsigned attributes, const short bounds[4], Ref *window);
extern int ChangeWindowAttributes(Ref window, unsigned set, unsigned clear);
extern int SetWindowTitleWithCFString(Ref window, CFStringRef title);
extern void ShowWindow(Ref window);
extern void SelectWindow(Ref window);
extern void DisposeWindow(Ref window);

enum { DOCUMENT = 6, IN_WINDOW_MENU = 1 << 27, SEPARATOR = 1 << 6, HIDDEN = 1 << 5 };

static const char *xml =
    "<?xml version=\"1.0\" standalone=\"yes\"?>\n<object class=\"NSIBObjectData\">"
    "<object name=\"rootObject\" class=\"NSCustomObject\" id=\"1\"/><array count=\"1\" name=\"allObjects\">"
    "<object class=\"IBCarbonMenu\" id=\"2\"><array count=\"2\" name=\"items\">"
    "<object class=\"IBCarbonMenuItem\" id=\"3\"><string name=\"title\">Test</string>"
    "<object name=\"submenu\" class=\"IBCarbonMenu\" id=\"4\"><string name=\"title\">Test</string></object></object>"
    "<object class=\"IBCarbonMenuItem\" id=\"5\"><string name=\"title\">Window</string>"
    "<object name=\"submenu\" class=\"IBCarbonMenu\" id=\"6\"><string name=\"title\">Window</string>"
    "<array count=\"1\" name=\"items\"><object class=\"IBCarbonMenuItem\" id=\"7\"><string name=\"title\">Front</string>"
    "<ostype name=\"command\">bfrt</ostype></object></array><string name=\"name\">_NSWindowsMenu</string></object></object>"
    "</array></object></array><dictionary count=\"1\" name=\"nameTable\"><string>MenuBar</string><reference idRef=\"2\"/>"
    "</dictionary></object>\n";

static CFBundleRef make_bundle(void)
{
    const char *tmp = getenv("TMPDIR"), *parts[] = {"", "/Contents", "/Contents/Resources", "/Contents/Resources/Test.nib"};
    char dir[512], path[600];
    snprintf(dir, sizeof(dir), "%s/s32-window-menu.bundle", tmp && *tmp ? tmp : "/tmp");
    for (int k = 0; k < 4; ++k) {
        snprintf(path, sizeof(path), "%s%s", dir, parts[k]);
        mkdir(path, 0755);
    }
    strcat(path, "/objects.xib");
    FILE *f = fopen(path, "w");
    if (f) {
        fputs(xml, f);
        fclose(f);
    }
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)dir, (CFIndex)strlen(dir), true);
    return CFBundleCreate(NULL, url);
}

static Ref window(CFStringRef title, unsigned listed)
{
    short bounds[4] = {100, 100, 200, 300};
    Ref w = NULL;
    CreateNewWindow(DOCUMENT, 0, bounds, &w);
    ChangeWindowAttributes(w, listed, IN_WINDOW_MENU & ~listed);
    SetWindowTitleWithCFString(w, title);
    ShowWindow(w);
    SelectWindow(w);
    return w;
}

/* Looks the separator up and lists the menu it is in: -- a separator, () hidden, the command key after a slash. */
static unsigned short list(const char *what, Ref in, Ref *menu)
{
    unsigned short first = 0;
    int err = GetIndMenuItemWithCommandID(in, 'wldv', 1, menu, &first);
    printf("%s: %d", what, err);
    for (unsigned short k = 1; !err && k <= CountMenuItems(*menu); ++k) {
        unsigned attributes = 0;
        unsigned short key = 0;
        CFStringRef text = NULL;
        char name[64] = "";
        GetMenuItemAttributes(*menu, k, &attributes);
        GetMenuItemCommandKey(*menu, k, 0, &key);
        CopyMenuItemTextAsCFString(*menu, k, &text);
        if (text) CFStringGetCString(text, name, sizeof(name), kCFStringEncodingUTF8);
        if (attributes & SEPARATOR) strcpy(name, "--");
        printf(attributes & HIDDEN ? " (%s)" : " %s", name);
        if (key) printf("/%c", key);
    }
    printf("\n");
    return first;
}

int main(void)
{
    Ref nib = NULL, menu = NULL, standard = NULL, found = NULL;
    CreateNibReferenceWithCFBundle(make_bundle(), CFSTR("Test"), &nib);
    printf("menu bar %d\n", SetMenuBarFromNib(nib, CFSTR("MenuBar")));
    list("no window", NULL, &menu);

    Ref table = window(CFSTR("Table"), IN_WINDOW_MENU);
    unsigned short first = list("one window", NULL, &menu), last = 0;
    printf("key %d\n", SetMenuItemCommandKey(menu, first + 1, 0, 'T'));
    printf("terminator %d", GetIndMenuItemWithCommandID(NULL, 'wlst', 1, &found, &last));
    printf(" same menu %d\n", found == menu);
    InsertMenuItemTextWithCFString(menu, CFSTR("After"), last, 0, 'aftr');
    InsertMenuItemTextWithCFString(menu, CFSTR("Before"), first - 1, 0, 'befr');
    list("own items", NULL, &menu);

    window(CFSTR("Not listed"), 0);
    Ref other = window(CFSTR("Other"), IN_WINDOW_MENU);
    list("two windows", NULL, &menu);
    SetWindowTitleWithCFString(table, CFSTR("Renamed"));
    DisposeWindow(other);
    list("renamed", NULL, &menu);
    CreateStandardWindowMenu(0, &standard);
    first = list("standard", standard, &found);
    int same = GetIndMenuItemWithCommandID(standard, 'swin', 1, &found, &last);
    printf("window item %d, after the separator %d\n", same, last == first + 1);
    DisposeWindow(table);
    list("none left", NULL, &menu);
    return 0;
}
