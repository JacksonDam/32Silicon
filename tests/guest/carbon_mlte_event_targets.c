// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>

/* Wolfenstein: Enemy Territory hands its text field the window's event target in a dictionary without value callbacks */
int main(void)
{
    WindowRef window;
    Rect bounds = {100, 100, 300, 500}, frame = {0, 0, 200, 400};
    TXNObject object;
    TXNFrameID id;
    CreateNewWindow(kDocumentWindowClass, kWindowStandardHandlerAttribute, &bounds, &window);
    printf("start %d\n", (int)TXNInitTextension(NULL, 0, kTXNDoNotInstallDragProcsMask));
    printf("object %d\n", (int)TXNNewObject(NULL, window, &frame, kTXNWantVScrollBarMask, kTXNTextEditStyleFrameType,
                                            kTXNTextensionFile, kTXNSystemDefaultEncoding, &object, &id, 0));
    const void *keys[] = {kTXNTextHandlerKey, kTXNWindowEventHandlerKey, kTXNWindowResizeEventHandlerKey,
                          kTXNTSMDocumentAccessHandlerKey};
    EventTargetRef target = GetWindowEventTarget(window);
    const void *values[] = {target, target, target, target};
    CFDictionaryRef targets = CFDictionaryCreate(NULL, keys, values, 4, &kCFCopyStringDictionaryKeyCallBacks, NULL);
    TXNCarbonEventInfo info = {true, 0, 0, targets};
    TXNControlTag tag = kTXNUseCarbonEvents;
    TXNControlData data;
    data.uValue = (UInt32)&info;
    printf("targets %d\n", (int)TXNSetTXNObjectControls(object, false, 1, &tag, &data));
    CFRelease(targets);
    printf("again %d\n", (int)TXNSetTXNObjectControls(object, true, 0, NULL, NULL));
    TXNDeleteObject(object);
    DisposeWindow(window);
    return 0;
}
