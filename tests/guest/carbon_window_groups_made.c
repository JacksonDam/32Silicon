// sdk: 10.6
/* The Window Manager makes the group of a window class when it is first needed, right behind that of the next higher class. A program's group comes in front of all. */
#include <Carbon/Carbon.h>
#include <stdio.h>

static struct {
    const char *name;
    WindowGroupRef group;
} known[24];
static int count;

static void know(const char *name, WindowGroupRef group)
{
    for (int k = 0; k < count; ++k)
        if (known[k].group == group) return;
    known[count].name = name;
    known[count++].group = group;
}

static void look(const char *what)
{
    WindowGroupRef g = known[0].group;
    for (WindowGroupRef before; (before = GetWindowGroupSibling(g, false));) g = before;
    printf("%s:", what);
    for (; g; g = GetWindowGroupSibling(g, true)) {
        const char *name = "?";
        for (int k = 0; k < count; ++k)
            if (known[k].group == g) name = known[k].name;
        printf(" %s", name);
    }
    printf("\n");
}

static WindowGroupRef make(const char *name)
{
    WindowGroupRef g = NULL;
    CreateWindowGroup(0, &g);
    know(name, g);
    look(name);
    return g;
}

int main(void)
{
    static const struct {
        const char *name;
        WindowClass class;
    } classes[] = {{"document", kDocumentWindowClass}, {"toolbar", kToolbarWindowClass}, {"modal", kModalWindowClass}, {"alert", kAlertWindowClass},
                   {"floating", kFloatingWindowClass}, {"help", kHelpWindowClass}, {"utility", kUtilityWindowClass}, {"overlay", kOverlayWindowClass}, {"plain", kPlainWindowClass}};
    Rect r = {100, 100, 200, 200};
    WindowRef one = NULL, two = NULL, first = NULL, second = NULL;
    make("first");
    WindowGroupRef mine = make("second");
    CreateNewWindow(kSimpleWindowClass, 0, &r, &one);
    know("simple", GetWindowGroup(one));
    look("a simple window");
    for (int k = 0; k < 9; ++k) {
        know(classes[k].name, GetWindowGroupOfClass(classes[k].class));
        look(classes[k].name);
    }
    WindowGroupRef last = make("last");
    SInt32 level = -1;
    GetWindowGroupLevelOfType(last, kWindowGroupLevelActive, &level);
    printf("its level %d\n", (int)level);
    SendWindowGroupBehind(last, GetWindowGroupOfClass(kDocumentWindowClass));
    look("behind the documents");

    CreateNewWindow(kSimpleWindowClass, 0, &r, &two);
    SetWindowGroup(one, mine);
    SetWindowGroup(two, mine);
    GetIndexedWindow(mine, 1, kWindowGroupContentsReturnWindows, &first);
    printf("from a group in front: %s one comes first\n", first == one ? "the first" : "the second");
    SetWindowGroup(one, last);
    SetWindowGroup(two, last);
    GetIndexedWindow(last, 1, kWindowGroupContentsReturnWindows, &second);
    printf("into the one behind: %s one comes first\n", second == one ? "the first" : "the second");
    return 0;
}
