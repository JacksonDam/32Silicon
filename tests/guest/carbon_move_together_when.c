// sdk: 10.6
// When the other windows of a group that moves together follow: at once or in the event loop, by the kinds of both windows
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static const struct {
    const char *name;
    WindowClass class;
    WindowAttributes attributes;
} kinds[] = {
    {"simple", kSimpleWindowClass, 0},
    {"simple, compositing", kSimpleWindowClass, kWindowCompositingAttribute},
    {"plain", kPlainWindowClass, 0},
    {"overlay", kOverlayWindowClass, 0},
    {"document", kDocumentWindowClass, 0},
    {"document, all attributes", kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute},
    {"document, compositing", kDocumentWindowClass, kWindowCompositingAttribute},
    {"document, no title bar", kDocumentWindowClass, kWindowNoTitleBarAttribute | kWindowCompositingAttribute},
    {"floating", kFloatingWindowClass, 0},
    {"utility", kUtilityWindowClass, 0},
    {"movable modal", kMovableModalWindowClass, 0},
};
enum { KINDS = sizeof(kinds) / sizeof(kinds[0]) };

static WindowRef made(int kind, int top)
{
    Rect r = {top, 200, top + 80, 400};
    WindowRef w = NULL;
    OSStatus err = CreateNewWindow(kinds[kind].class, kinds[kind].attributes, &r, &w);
    if (err) printf("no window %s: %d\n", kinds[kind].name, (int)err);
    return w;
}

static char moved(WindowRef w, const Rect *was)
{
    Rect r;
    GetWindowBounds(w, kWindowContentRgn, &r);
    return r.left - was->left == 30 && r.top - was->top == 40 ? 'x' : r.left == was->left && r.top == was->top ? '.' : '?';
}

int main(void)
{
    WindowRef others[KINDS];
    printf("moved by SetWindowBounds, others in the same order: at once, after the event loop\n");
    for (int k = 0; k < KINDS; ++k) {
        WindowGroupRef g;
        CreateWindowGroup(0, &g);
        SetWindowGroupParent(g, GetWindowGroupOfClass(kDocumentWindowClass));
        WindowRef w = made(k, 200);
        if (!w) continue;
        SetWindowGroup(w, g);
        ShowWindow(w);
        Rect was[KINDS];
        for (int n = 0; n < KINDS; ++n) {
            others[n] = made(n, 320);
            SetWindowGroup(others[n], g);
            ShowWindow(others[n]);
        }
        RunCurrentEventLoop(0.2);
        for (int n = 0; n < KINDS; ++n) GetWindowBounds(others[n], kWindowContentRgn, &was[n]);
        ChangeWindowGroupAttributes(g, kWindowGroupAttrMoveTogether, 0);
        Rect r = {240, 230, 320, 430};
        SetWindowBounds(w, kWindowContentRgn, &r);
        printf("%-26s", kinds[k].name);
        for (int n = 0; n < KINDS; ++n) putchar(moved(others[n], &was[n]));
        RunCurrentEventLoop(0.3);
        printf("  ");
        for (int n = 0; n < KINDS; ++n) putchar(moved(others[n], &was[n]));
        printf("\n");
        fflush(stdout);
        for (int n = 0; n < KINDS; ++n) DisposeWindow(others[n]);
        DisposeWindow(w);
    }
    return 0;
}
