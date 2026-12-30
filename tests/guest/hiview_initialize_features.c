// sdk: 10.6
#include <Carbon/Carbon.h>
#include <stdio.h>

static UInt32 answer;
static int initialized, asked;
static HIViewRef inner;
static OSStatus added = 1;

static OSStatus handler(EventHandlerCallRef next, EventRef e, void *data)
{
    HIViewRef view = data;
    UInt32 class = GetEventClass(e), kind = GetEventKind(e);
    if (class == kEventClassHIObject && kind == kEventHIObjectConstruct) {
        GetEventParameter(e, kEventParamHIObjectInstance, typeHIObjectRef, NULL, sizeof(view), NULL, &view);
        return SetEventParameter(e, kEventParamHIObjectInstance, typeVoidPtr, sizeof(view), &view);
    }
    if (class == kEventClassHIObject && kind == kEventHIObjectInitialize) {
        OSStatus err = CallNextEventHandler(next, e);
        ++initialized;
        printf("  asked for features before the rest of the initialization %d\n", asked);
        HITextViewCreate(NULL, 0, 0, &inner);
        HIViewSetVisible(inner, true);
        added = HIViewAddSubview(view, inner);
        return err;
    }
    if (class == kEventClassControl && kind == kEventControlInitialize) {
        ControlRef direct = NULL;
        CallNextEventHandler(next, e);
        GetEventParameter(e, kEventParamDirectObject, typeControlRef, NULL, sizeof(direct), NULL, &direct);
        ++asked;
        printf("  about the view %d\n", direct == view);
        if (answer) SetEventParameter(e, kEventParamControlFeatures, typeUInt32, sizeof(answer), &answer);
        return noErr;
    }
    return eventNotHandledErr;
}

static void create(const char *what, CFStringRef id, UInt32 features)
{
    HIObjectRef o = NULL;
    HIViewFeatures has = 0;
    answer = features;
    initialized = asked = 0;
    printf("%s\n", what);
    OSStatus err = HIObjectCreate(id, NULL, &o);
    HIViewGetFeatures((HIViewRef)o, &has);
    printf("  create %d, initialized %d, asked %d, subview %d, inside %d, allows subviews %d\n", (int)err, initialized, asked,
           (int)added, HIViewGetSuperview(inner) == (HIViewRef)o, (has & kHIViewFeatureAllowsSubviews) != 0);
}

int main(void)
{
    EventTypeSpec all[] = {{kEventClassHIObject, kEventHIObjectConstruct}, {kEventClassHIObject, kEventHIObjectInitialize},
                           {kEventClassHIObject, kEventHIObjectDestruct}, {kEventClassControl, kEventControlInitialize}};
    HIObjectRegisterSubclass(CFSTR("com.example.s32.asked"), kHIViewClassID, 0, NewEventHandlerUPP(handler), 4, all, NULL, NULL);
    HIObjectRegisterSubclass(CFSTR("com.example.s32.unasked"), kHIViewClassID, 0, NewEventHandlerUPP(handler), 3, all, NULL, NULL);
    create("a view that supports embedding", CFSTR("com.example.s32.asked"), kControlSupportsEmbedding);
    create("a view that does not say", CFSTR("com.example.s32.asked"), 0);
    create("a view without a handler for it", CFSTR("com.example.s32.unasked"), kControlSupportsEmbedding);
    return 0;
}
