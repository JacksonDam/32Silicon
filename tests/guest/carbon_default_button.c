// sdk: 10.6
// SetWindowDefaultButton makes a push button the default one, which it shows as with
// kControlPushButtonDefaultTag, and takes that from the button before it (HIButtonViews.h).
#include <Carbon/Carbon.h>
#include <stdio.h>

static int shown(ControlRef c)
{
    Boolean on = 9;
    GetControlData(c, 0, kControlPushButtonDefaultTag, sizeof(on), &on, NULL);
    return on;
}

int main(void)
{
    Rect r = {60, 60, 260, 360};
    WindowRef w;
    ControlRef a, b, box, found;
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes, &r, &w);
    SetRect(&r, 20, 20, 90, 40);
    CreatePushButtonControl(w, &r, CFSTR("OK"), &a);
    SetRect(&r, 20, 60, 90, 80);
    CreatePushButtonControl(w, &r, CFSTR("Cancel"), &b);
    SetRect(&r, 20, 100, 90, 120);
    CreateCheckBoxControl(w, &r, CFSTR("Box"), 0, true, &box);
    printf("new %d %d\n", shown(a), shown(b));
    SetWindowDefaultButton(w, a);
    printf("first %d %d\n", shown(a), shown(b));
    SetWindowDefaultButton(w, b);
    printf("second %d %d\n", shown(a), shown(b));
    printf("not a push button %d", (int)SetWindowDefaultButton(w, box));
    GetWindowDefaultButton(w, &found);
    printf(" %d\n", found == box);
    SetWindowDefaultButton(w, a);
    SetWindowDefaultButton(w, NULL);
    printf("none %d %d\n", shown(a), shown(b));
    return 0;
}
