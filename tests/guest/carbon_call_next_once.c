// sdk: 10.6
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <string.h>

static const char *plan;

/* Each handler has a letter. In the plan, "a:np" means that handler a calls the next one ("n")
   and passes ("p"); "h" handles the event, "e" returns an error, and "k" keeps what the next one said. */
static OSStatus handler(EventHandlerCallRef next, EventRef event, void *name)
{
    char key[3] = {*(char *)name, ':', 0};
    const char *steps = strstr(plan, key);
    OSStatus said = eventNotHandledErr;
    printf(" %s", (char *)name);
    for (steps = steps ? steps + 2 : "p"; *steps && *steps != ' '; ++steps) switch (*steps) {
        case 'n': printf("("); said = CallNextEventHandler(next, event); printf(" %d)", (int)said); break;
        case 'h': return noErr;
        case 'e': return paramErr;
        case 'k': return said;
        default: return eventNotHandledErr;
        }
    return eventNotHandledErr;
}

static void run(EventTargetRef target, const char *what, OptionBits options)
{
    EventRef e;
    plan = what;
    CreateEvent(NULL, 'Test', 1, GetCurrentEventTime(), kEventAttributeNone, &e);
    printf("%s, options %u:", what, (unsigned)options);
    OSStatus status = SendEventToEventTargetWithOptions(e, target, options);
    printf(" = %d\n", (int)status);
    ReleaseEvent(e);
}

int main(void)
{
    WindowRef window;
    HIViewRef content, view;
    Rect bounds = {100, 100, 300, 500}, r = {20, 20, 40, 220};
    EventTypeSpec type = {'Test', 1};
    CreateNewWindow(kDocumentWindowClass, kWindowCompositingAttribute | kWindowStandardHandlerAttribute, &bounds, &window);
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    CreateUserPaneControl(window, &r, 0, &view);
    HIViewAddSubview(content, view);
    InstallEventHandler(GetControlEventTarget(view), handler, 1, &type, "b", NULL);
    InstallEventHandler(GetControlEventTarget(view), handler, 1, &type, "a", NULL);
    InstallEventHandler(GetWindowEventTarget(window), handler, 1, &type, "w", NULL);
    InstallEventHandler(GetApplicationEventTarget(), handler, 1, &type, "x", NULL);
    static const char *const plans[] = {"",         "a:np",       "a:nh",       "a:ne",       "b:np",          "a:np b:np",   "a:np b:np w:np x:np",
                                        "a:np b:h", "a:nk b:h",   "a:np w:h",   "a:np x:h",   "a:nnp",         "a:np b:nnp",  "a:np b:e",
                                        "b:e",      "a:nk b:nk w:nk x:h", "w:np", "w:np x:h", "b:np w:np"};
    for (int k = 0; k < (int)(sizeof(plans) / sizeof(*plans)); ++k) run(GetControlEventTarget(view), plans[k], 0);
    for (int k = 0; k < 10; ++k) run(GetControlEventTarget(view), plans[k], kEventTargetSendToAllHandlers);
    for (int k = 0; k < 6; ++k) run(GetControlEventTarget(view), plans[k], kEventTargetDontPropagate);
    DisposeWindow(window);
    return 0;
}
