// sdk: 10.6
// HIViewFindByID and GetControlByID when the view to start from has the wanted ID itself
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

static HIViewRef content, root, outer, inner;

static const char *name(HIViewRef v)
{
    return !v ? "nothing" : v == content ? "content" : v == root ? "root" : v == outer ? "outer" : v == inner ? "inner" : "another view";
}

static void find(const char *what, HIViewRef start, HIViewID id)
{
    HIViewRef v = NULL;
    OSStatus err = HIViewFindByID(start, id, &v);
    printf("%s: %d %s\n", what, (int)err, name(v));
}

static void window(const char *what, WindowAttributes attributes)
{
    WindowRef w = NULL;
    Rect r = {100, 100, 300, 400};
    HIViewID id = {'test', 5}, other = {'test', 6};
    ControlRef control = NULL;
    printf("%s\n", what);
    CreateNewWindow(kDocumentWindowClass, attributes | kWindowStandardDocumentAttributes, &r, &w);
    root = HIViewGetRoot(w);
    content = outer = inner = NULL;
    find("  content from the root", root, kHIViewWindowContentID);
    HIViewFindByID(root, kHIViewWindowContentID, &content);
    find("  content from the content", content, kHIViewWindowContentID);
    if (attributes) {
        OSStatus err = GetRootControl(w, &control);
        printf("  root control %d %s\n", (int)err, name(control));
    }
    Rect a = {10, 10, 100, 100}, b = {20, 20, 50, 50};
    CreateUserPaneControl(w, &a, kControlSupportsEmbedding, &outer);
    CreateUserPaneControl(w, &b, 0, &inner);
    HIViewAddSubview(outer, inner);
    HIViewSetID(outer, id);
    find("  a view from itself", outer, id);
    find("  a view from its parent", HIViewGetSuperview(outer), id);
    find("  a view that is not there", outer, other);
    HIViewSetID(inner, id);
    find("  a view from itself with one inside that has the same ID", outer, id);
    ControlID c = {'test', 5};
    control = NULL;
    OSStatus err = GetControlByID(w, &c, &control);
    printf("  by control ID %d %s\n", (int)err, name(control));
    find("  both from the root", root, id);
    HIViewRef first = NULL, second = NULL;
    CreateUserPaneControl(w, &a, kControlSupportsEmbedding, &first);
    CreateUserPaneControl(w, &b, 0, &second);
    HIViewSetID(first, other);
    HIViewSetID(second, other);
    HIViewRef v = NULL;
    HIViewFindByID(root, other, &v);
    c.id = 6;
    GetControlByID(w, &c, &control);
    printf("  of two side by side: %s, by control ID %s\n", v == first ? "the first" : v == second ? "the second" : "neither",
           control == first ? "the first" : control == second ? "the second" : "neither");
    DisposeWindow(w);
}

int main(void)
{
    window("compositing", kWindowCompositingAttribute);
    window("not compositing", 0);
    return 0;
}
