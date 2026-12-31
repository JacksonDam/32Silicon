// sdk: 10.6
/* The menu bar has a window group from the moment that the program comes to the front. The groups above it are promoted to its level (MacWindows.h, kWindowGroupLevelPromoted). */
#include <Carbon/Carbon.h>
#include <stdio.h>

static struct {
    const char *name;
    WindowGroupRef group;
} known[12];
static int count;

static void know(const char *name, WindowGroupRef group)
{
    known[count].name = name;
    known[count++].group = group;
}

static void look(const char *what)
{
    WindowGroupRef g = known[0].group;
    for (WindowGroupRef before; (before = GetWindowGroupSibling(g, false));) g = before;
    printf("%s:", what);
    for (; g; g = GetWindowGroupSibling(g, true)) {
        const char *name = "the menu bar";
        CGWindowLevel active = -1, inactive = -1, promoted = -1;
        SInt32 level = -1;
        for (int k = 0; k < count; ++k)
            if (known[k].group == g) name = known[k].name;
        GetWindowGroupLevel(g, &level);
        GetWindowGroupLevelOfType(g, kWindowGroupLevelActive, &active);
        GetWindowGroupLevelOfType(g, kWindowGroupLevelInactive, &inactive);
        GetWindowGroupLevelOfType(g, kWindowGroupLevelPromoted, &promoted);
        printf(" %s %d (%d %d %d)", name, (int)level, (int)active, (int)inactive, (int)promoted);
    }
    printf("\n");
}

static WindowGroupRef make(const char *name, WindowGroupAttributes attributes)
{
    WindowGroupRef g = NULL;
    CreateWindowGroup(attributes, &g);
    know(name, g);
    look(name);
    return g;
}

int main(void)
{
    ProcessSerialNumber me = {0, kCurrentProcess};
    make("before", 0);
    TransformProcessType(&me, kProcessTransformToForegroundApplication);
    SetFrontProcess(&me);
    RunCurrentEventLoop(0.5);
    look("in front");
    make("after", 0);
    make("fixed", kWindowGroupAttrFixedLevel);
    know("document", GetWindowGroupOfClass(kDocumentWindowClass));
    know("floating", GetWindowGroupOfClass(kFloatingWindowClass));
    know("help", GetWindowGroupOfClass(kHelpWindowClass));
    look("others");
    WindowGroupRef last = make("last", 0);
    SendWindowGroupBehind(last, GetWindowGroupOfClass(kFloatingWindowClass));
    look("behind the floating windows");
    return 0;
}
