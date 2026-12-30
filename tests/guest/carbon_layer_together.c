// sdk: 10.6
// The order of windows in a group whose windows keep their order among themselves
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef win[5];
static const char *const names[5] = {"frame", "left", "right", "document", "beside"};

static const char *name(WindowRef w)
{
    for (int k = 0; k < 5; ++k)
        if (win[k] == w) return names[k];
    return "?";
}

static void order(const char *what)
{
    printf("%-40s", what);
    for (WindowRef w = GetFrontWindowOfClass(kDocumentWindowClass, false); w; w = GetNextWindowOfClass(w, kDocumentWindowClass, false))
        printf(" %s", name(w));
    printf("\n");
}

static WindowRef make(int k, WindowGroupRef group)
{
    Rect r = {100 + 10 * k, 100 + 10 * k, 300, 300};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &r, &win[k]);
    if (group) SetWindowGroup(win[k], group);
    ShowWindow(win[k]);
    return win[k];
}

int main(void)
{
    static const WindowGroupAttributes kinds[] = {0, kWindowGroupAttrLayerTogether, 0x3e};
    for (int k = 0; k < 3; ++k) {
        WindowGroupRef group;
        char title[40];
        CreateWindowGroup(0, &group);
        SetWindowGroupParent(group, GetWindowGroupOfClass(kDocumentWindowClass));
        for (int n = 0; n < 3; ++n) make(n, group);
        make(4, NULL);
        snprintf(title, sizeof(title), "attributes 0x%x", (unsigned)kinds[k]);
        order(title);
        ChangeWindowGroupAttributes(group, kinds[k], 0);
        BringToFront(win[0]);
        order("  frame to the front");
        BringToFront(win[4]);
        order("  beside to the front");
        SelectWindow(win[1]);
        order("  left selected");
        BringToFront(win[4]);
        SendBehind(win[2], win[0]);
        order("  right behind the frame");
        SendBehind(win[2], NULL);
        order("  right to the back");
        SelectWindow(win[0]);
        SendBehind(win[2], win[4]);
        order("  right behind beside, from the front");
        SelectWindow(win[0]);
        SendBehind(win[2], NULL);
        order("  right to the back, from the front");
        BringToFront(win[4]);
        ActivateWindow(win[0], true);
        order("  frame activated");
        BringToFront(win[4]);
        make(3, NULL);
        SetWindowGroup(win[3], group);
        order("  document added");
        SendBehind(win[3], win[0]);
        order("  document behind the frame");
        ChangeWindowGroupAttributes(group, 0, kWindowGroupAttrLayerTogether);
        SendBehind(win[3], win[0]);
        order("  the same without the attribute");
        ChangeWindowGroupAttributes(group, kinds[k], 0);
        HideWindow(win[0]);
        ShowWindow(win[0]);
        order("  frame hidden and shown");
        for (int n = 0; n < 5; ++n) DisposeWindow(win[n]);
        ReleaseWindowGroup(group);
    }
    return 0;
}
