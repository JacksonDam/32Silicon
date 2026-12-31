// sdk: 10.6
/* A nib's view of a class that the program registered: made by that class, started with the parameters of the nib. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <sys/stat.h>

#define MINE CFSTR("com.example.gauge")

struct gauge {
    HIViewRef view;
    SInt32 number;
    char text[32];
    int frames;
};

static OSStatus handler(EventHandlerCallRef next, EventRef event, void *data)
{
    struct gauge *me = data;
    if (GetEventClass(event) == kEventClassHIObject && GetEventKind(event) == kEventHIObjectConstruct) {
        me = calloc(1, sizeof(*me));
        GetEventParameter(event, kEventParamHIObjectInstance, typeHIObjectRef, NULL, sizeof(me->view), NULL, &me->view);
        return SetEventParameter(event, kEventParamHIObjectInstance, typeVoidPtr, sizeof(me), &me);
    }
    if (GetEventClass(event) == kEventClassHIObject && GetEventKind(event) == kEventHIObjectInitialize) {
        CFStringRef text = NULL;
        OSStatus err = CallNextEventHandler(next, event);
        if (err) return err;
        GetEventParameter(event, 'Numb', typeSInt32, NULL, sizeof(me->number), NULL, &me->number);
        if (!GetEventParameter(event, 'Text', typeCFStringRef, NULL, sizeof(text), NULL, &text)) CFStringGetCString(text, me->text, sizeof(me->text), kCFStringEncodingUTF8);
        return noErr;
    }
    if (GetEventClass(event) == kEventClassHIObject && GetEventKind(event) == kEventHIObjectDestruct) {
        free(me);
        return noErr;
    }
    return eventNotHandledErr;
}

static const char *xml =
    "<?xml version=\"1.0\" standalone=\"yes\"?>\n<object class=\"NSIBObjectData\">"
    "<object name=\"rootObject\" class=\"NSCustomObject\" id=\"1\"/><array count=\"2\" name=\"allObjects\">"
    "<object class=\"IBCarbonRootControl\" id=\"20\"><string name=\"bounds\">0 0 200 200</string><array count=\"3\" name=\"subviews\">"
    "<object class=\"IBCarbonHIView\" id=\"21\"><ostype name=\"controlSignature\">Gaug</ostype><int name=\"controlID\">1</int>"
    "<ostype name=\"command\">gogo</ostype><string name=\"classID\">com.example.gauge</string><dictionary count=\"3\" name=\"parameters\">"
    "<string>names</string><array count=\"2\"><string>Numb</string><string>Text</string></array>"
    "<string>types</string><array count=\"2\"><string>long</string><string>cfst</string></array>"
    "<string>values</string><array count=\"2\"><string>-42</string><string>Documents</string></array></dictionary>"
    "<string name=\"viewFrame\">20 10 100 30 </string><string name=\"bounds\">10 20 40 120 </string></object>"
    "<object class=\"IBCarbonHIView\" id=\"22\"><ostype name=\"controlSignature\">Gaug</ostype><int name=\"controlID\">2</int>"
    "<string name=\"classID\">com.example.gauge</string><string name=\"viewFrame\">20 50 100 30 </string><string name=\"bounds\">50 20 80 120 </string></object>"
    "<object class=\"IBCarbonHIView\" id=\"23\"><ostype name=\"controlSignature\">Gaug</ostype><int name=\"controlID\">3</int>"
    "<string name=\"classID\">com.example.unknown</string><string name=\"viewFrame\">20 90 100 30 </string><string name=\"bounds\">90 20 120 120 </string></object>"
    "</array></object><object class=\"IBCarbonWindow\" id=\"30\"><string name=\"windowRect\">100 100 300 300</string>"
    "<boolean name=\"compositing\">TRUE</boolean><reference name=\"rootControl\" idRef=\"20\"/></object></array>"
    "<dictionary count=\"1\" name=\"nameTable\"><string>Controls</string><reference idRef=\"30\"/></dictionary></object>\n";

static CFBundleRef make_bundle(void)
{
    const char *tmp = getenv("TMPDIR"), *parts[] = {"", "/Contents", "/Contents/Resources", "/Contents/Resources/Test.nib"};
    char dir[512], path[600];
    snprintf(dir, sizeof(dir), "%s/s32-nib-custom.bundle", tmp && *tmp ? tmp : "/tmp");
    for (int k = 0; k < 4; ++k) {
        snprintf(path, sizeof(path), "%s%s", dir, parts[k]);
        mkdir(path, 0755);
    }
    snprintf(path, sizeof(path), "%s/Contents/Resources/Test.nib/objects.xib", dir);
    FILE *f = fopen(path, "w");
    if (!f) return NULL;
    fputs(xml, f);
    fclose(f);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)dir, (CFIndex)strlen(dir), true);
    return CFBundleCreate(NULL, url);
}

int main(void)
{
    const EventTypeSpec events[] = {{kEventClassHIObject, kEventHIObjectConstruct}, {kEventClassHIObject, kEventHIObjectInitialize}, {kEventClassHIObject, kEventHIObjectDestruct}};
    IBNibRef nib = NULL;
    WindowRef window = NULL;
    printf("class %d\n", (int)HIObjectRegisterSubclass(MINE, kHIViewClassID, 0, handler, 3, events, NULL, NULL));
    CreateNibReferenceWithCFBundle(make_bundle(), CFSTR("Test"), &nib);
    printf("window %d\n", (int)CreateWindowFromNib(nib, CFSTR("Controls"), &window));
    for (int k = 1; window && k <= 3; ++k) {
        ControlID id = {'Gaug', k}, back = {0, 0};
        ControlRef view = NULL;
        HIRect frame = {{0, 0}, {0, 0}};
        UInt32 command = 0;
        GetControlByID(window, &id, &view);
        struct gauge *me = view ? HIObjectDynamicCast((HIObjectRef)view, MINE) : NULL;
        HIViewGetFrame(view, &frame);
        GetControlID(view, &back);
        GetControlCommandID(view, &command);
        printf("%d: found %d, of the class %d, itself %d, id %d, command %08x, frame %.0f %.0f %.0f %.0f, visible %d\n", k, view != NULL, me != NULL,
               me && me->view == view, (int)back.id, (unsigned)command, frame.origin.x, frame.origin.y, frame.size.width, frame.size.height, IsControlVisible(view));
        if (me) printf("   told %d \"%s\"\n", (int)me->number, me->text);
    }
    return 0;
}
