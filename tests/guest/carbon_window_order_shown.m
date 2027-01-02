// sdk: 10.6
// The order of windows on the screen follows the order of their groups, whichever call brings one to the front, also
// with dialogs, panels and the lists that programs open over them. The windows are transparent, with one pixel inside the screen.
#import <AppKit/AppKit.h>
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>

static struct {
    const char *name;
    WindowRef window;
} all[8];
static int count;

static WindowRef make(const char *name, WindowClass class, WindowGroupRef group)
{
    Rect r = {-39, -39, 1, 1};
    WindowRef w = NULL;
    CreateNewWindow(class, kWindowNoShadowAttribute | kWindowNoConstrainAttribute, &r, &w);
    SetWindowAlpha(w, 0);
    if (group) SetWindowGroup(w, group);
    all[count].name = name;
    all[count++].window = w;
    return w;
}

static void on_screen(char *out)
{
    CFArrayRef list = CGWindowListCopyWindowInfo(kCGWindowListOptionOnScreenOnly, kCGNullWindowID);
    *out = 0;
    for (CFIndex i = 0; list && i < CFArrayGetCount(list); ++i) {
        int number = 0;
        CFNumberGetValue(CFDictionaryGetValue(CFArrayGetValueAtIndex(list, i), kCGWindowNumber), kCFNumberIntType, &number);
        for (int k = 0; k < count; ++k)
            if ((int)HIWindowGetCGWindowID(all[k].window) == number) strcat(strcat(out, " "), all[k].name);
    }
    if (list) CFRelease(list);
}

static void look(const char *what)
{
    char groups[200] = "", screen[200] = "";
    for (WindowRef w = GetFrontWindowOfClass(kAllWindowClasses, true); w; w = GetNextWindowOfClass(w, kAllWindowClasses, true))
        for (int k = 0; k < count; ++k)
            if (all[k].window == w) strcat(strcat(groups, " "), all[k].name);
    for (int k = 0; k < 20 && (!k || strcmp(groups, screen)); ++k) {
        RunCurrentEventLoop(0.1);
        on_screen(screen);
    }
    printf("%s:%s, on the screen%s\n", what, groups, screen);
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    [NSApplication sharedApplication];
    [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
    WindowGroupRef back = NULL, front = NULL, layer = NULL;
    CreateWindowGroup(0, &back);
    CreateWindowGroup(0, &front);
    CreateWindowGroup(kWindowGroupAttrLayerTogether, &layer);
    SendWindowGroupBehind(back, front);
    SendWindowGroupBehind(layer, back);
    WindowRef one = make("one", kSimpleWindowClass, back), two = make("two", kSimpleWindowClass, back);
    WindowRef cover = make("cover", kSimpleWindowClass, front), third = make("third", kSimpleWindowClass, layer), fourth = make("fourth", kSimpleWindowClass, layer);
    ShowWindow(one);
    ShowWindow(cover);
    ShowWindow(two);
    ShowWindow(third);
    ShowWindow(fourth);
    look("shown");
    BringToFront(one);
    look("one to the front");
    SelectWindow(two);
    look("two selected");
    BringToFront(fourth);
    look("fourth to the front");
    SelectWindow(third);
    look("third selected");
    HideWindow(cover);
    SelectWindow(one);
    look("without the cover, one selected");
    ShowWindow(cover);
    look("the cover shown");
    for (int k = 0; k < count; ++k) DisposeWindow(all[k].window);

    count = 0;
    WindowRef document = make("document", kDocumentWindowClass, NULL), dialog = make("dialog", kMovableModalWindowClass, NULL);
    ShowWindow(document);
    ShowWindow(dialog);
    look("a dialog");
    SelectWindow(document);
    look("the document selected");
    BringToFront(document);
    look("the document to the front");
    WindowRef panel = make("panel", kSimpleWindowClass, GetWindowGroupOfClass(kFloatingWindowClass));
    ShowWindow(panel);
    look("a floating panel");
    WindowRef list = make("list", kSimpleWindowClass, GetWindowGroupOfClass(kUtilityWindowClass));
    ShowWindow(list);
    look("a list in the utility group");
    BringToFront(dialog);
    look("the dialog to the front");
    HideWindow(list);
    look("the list hidden");
    WindowGroupRef lists = NULL;
    CreateWindowGroup(0, &lists);
    SetWindowGroup(list, lists);
    ShowWindow(list);
    look("the list in a group in front");
    HideWindow(panel);
    look("without the panel");
    ShowWindow(panel);
    look("with the panel");
    HideWindow(panel);
    SendWindowGroupBehind(lists, GetWindowGroupOfClass(kMovableModalWindowClass));
    BringToFront(list);
    look("its group behind the dialogs");
    [pool release];
    return 0;
}
