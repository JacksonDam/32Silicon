// framework: Carbon
// sdk: 10.6
/* A notice whose window grows with its text. The buttons were made first and keep their distance to its lower edge, which they
   take from the bounds the window event tells as HIRects, as the notices of Feral's games do. */
#include <Carbon/Carbon.h>
#include <stdio.h>

static WindowRef window;
static HIViewRef content, buttons[3];

static OSStatus hit(EventHandlerCallRef next, EventRef event, void *data)
{
    printf("  %s\n", (const char *)data);
    QuitAppModalLoopForWindow(window);
    return noErr;
}

static OSStatus grown(EventHandlerCallRef next, EventRef event, void *data)
{
    HIRect before = {{0}}, after = {{0}};
    GetEventParameter(event, kEventParamPreviousBounds, typeHIRect, NULL, sizeof(before), NULL, &before);
    GetEventParameter(event, kEventParamCurrentBounds, typeHIRect, NULL, sizeof(after), NULL, &after);
    for (int k = 0; k < 3; ++k)
        if (buttons[k]) HIViewMoveBy(buttons[k], after.size.width - before.size.width, after.size.height - before.size.height);
    return eventNotHandledErr;
}

static void press(EventLoopTimerRef timer, void *data)
{
    HIRect bounds;
    HIViewGetBounds(content, &bounds);
    for (int k = 0; k < 3; ++k) {
        if (!buttons[k]) continue;
        HIRect frame;
        HIViewRef found = NULL;
        HIViewGetFrame(buttons[k], &frame);
        HIPoint middle = {CGRectGetMidX(frame), CGRectGetMidY(frame)};
        HIViewGetSubviewHit(content, &middle, true, &found);
        printf("  button %d at %.0f,%.0f inside %d found %d\n", k, frame.origin.x, frame.origin.y, CGRectContainsRect(bounds, frame),
               found == buttons[k]);
    }
    HIPoint corner = {bounds.size.width - 30, bounds.size.height - 30};
    HIViewRef last = NULL;
    HIViewGetSubviewHit(content, &corner, true, &last);
    if (last) HIViewSimulateClick(last, kControlButtonPart, 0, NULL);
    else QuitAppModalLoopForWindow(window);
}

static void show(CFStringRef text, float height, int count)
{
    static const char *const names[] = {"default", "cancel", "alternative"};
    static const CFStringRef titles[] = {CFSTR("OK"), CFSTR("Quit"), CFSTR("View FAQs")};
    static const float lefts[] = {373, 263, 20};
    Rect none = {0, 0, 10, 474};
    HIRect frame;
    printf("%d buttons\n", count);
    CreateNewWindow(kMovableModalWindowClass, kWindowStandardHandlerAttribute | kWindowCompositingAttribute, &none, &window);
    static const EventTypeSpec changed = {kEventClassWindow, kEventWindowBoundsChanged}, pressed = {kEventClassControl, kEventControlHit};
    InstallWindowEventHandler(window, grown, 1, &changed, NULL, NULL);
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    for (int k = 0; k < 3; ++k) {
        buttons[k] = NULL;
        if (k >= count) continue;
        CreatePushButtonControl(window, &none, titles[k], &buttons[k]);
        HIViewAddSubview(content, buttons[k]);
        frame = CGRectMake(lefts[k], 10 - 20 - 20, 81, 20);
        HIViewSetFrame(buttons[k], &frame);
        InstallControlEventHandler(buttons[k], hit, 1, &pressed, (void *)names[k], NULL);
    }
    SetWindowDefaultButton(window, buttons[0]);
    HIViewRef words = NULL;
    CreateStaticTextControl(window, &none, text, NULL, &words);
    HIViewAddSubview(content, words);
    frame = CGRectMake(104, 20, 330, height);
    HIViewSetFrame(words, &frame);
    SizeWindow(window, 474, (short)(20 + height + 24 + 20 + 20), true);
    RepositionWindow(window, NULL, kWindowAlertPositionOnMainScreen);
    ShowWindow(window);
    InstallEventLoopTimer(GetMainEventLoop(), 0.2, 0, press, NULL, NULL);
    RunAppModalLoopForWindow(window);
    DisposeWindow(window);
}

int main(void)
{
    show(CFSTR("Known issue with Game Center"), 114, 3);
    show(CFSTR("Are you sure you want to quit?"), 60, 2);
    show(CFSTR("Welcome"), 262, 1);
    return 0;
}
