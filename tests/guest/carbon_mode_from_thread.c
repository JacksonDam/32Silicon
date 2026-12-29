// sdk: 10.6
// framework: Carbon
// framework: AGL
// Full screen and back from a second thread while a Carbon window is open.
#include <AGL/agl.h>
#include <Carbon/Carbon.h>
#include <pthread.h>
#include <stdio.h>

static WindowRef window;

static void report(const char *when)
{
    Rect r;
    GetWindowBounds(window, kWindowContentRgn, &r);
    printf("%s: display %lux%lu, window at %d,%d %dx%d\n", when, CGDisplayPixelsWide(kCGDirectMainDisplay),
           CGDisplayPixelsHigh(kCGDirectMainDisplay), r.left, r.top, r.right - r.left, r.bottom - r.top);
}

static void *work(void *unused)
{
    static const GLint wanted[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_FULLSCREEN, AGL_NONE};
    static const GLint plain[] = {AGL_RGBA, AGL_DOUBLEBUFFER, AGL_NONE};
    AGLPixelFormat format = aglChoosePixelFormat(NULL, 0, wanted);
    if (!format) format = aglChoosePixelFormat(NULL, 0, plain);
    AGLContext context = aglCreateContext(format, NULL);
    CFDictionaryRef before = CGDisplayCurrentMode(kCGDirectMainDisplay);
    printf("full screen %d\n", aglSetFullScreen(context, 800, 600, 0, 0));
    report("switched");
    aglSetDrawable(context, NULL);
    aglDestroyContext(context);
    aglDestroyPixelFormat(format);
    printf("back %d\n", CGDisplaySwitchToMode(kCGDirectMainDisplay, before));
    Rect r;
    GetWindowBounds(window, kWindowContentRgn, &r);
    printf("window at %d,%d %dx%d\n", r.left, r.top, r.right - r.left, r.bottom - r.top);
    QuitApplicationEventLoop();
    return unused;
}

int main(void)
{
    Rect bounds = {100, 120, 400, 520};
    CreateNewWindow(kDocumentWindowClass, kWindowStandardDocumentAttributes | kWindowStandardHandlerAttribute, &bounds, &window);
    ShowWindow(window);
    pthread_t thread;
    pthread_create(&thread, NULL, work, NULL);
    RunApplicationEventLoop();
    pthread_join(thread, NULL);
    puts("done");
    return 0;
}
