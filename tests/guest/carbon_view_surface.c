// sdk: 10.6
// link: $SDK/usr/lib/libsqlite3.0.dylib
/* A board game's way to its window, as Scrabble goes: one image of the game's memory, made with a size that counts pixels and
   not bytes, a bitmap context with the image's colour space on the same memory, a view that draws the image whenever a
   timer has changed something, and a second surface that comes and goes over the first. The words come from a database. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <sqlite3.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum { W = 320, H = 240 };

struct surface {
    unsigned *pixels;
    CGImageRef image;
    CGContextRef context;
    int width, height;
};

static struct surface *board, *dialog;
static WindowRef window;
static HIViewRef view;
static int ticks, draws, keys, freed;
static char typed[16];

static void surface_freed(void *info, const void *data, size_t size)
{
    (void)info, (void)size;
    ++freed;
    free((void *)data);
}

static struct surface *surface_new(int width, int height)
{
    struct surface *s = calloc(1, sizeof(*s));
    s->width = width;
    s->height = height;
    s->pixels = calloc(height, width * 4);
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef provider = CGDataProviderCreateWithData(s, s->pixels, width * height, surface_freed);
    s->image = CGImageCreate(width, height, 8, 32, width * 4, space, kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host, provider,
                             NULL, false, kCGRenderingIntentDefault);
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(space);
    s->context = CGBitmapContextCreate(s->pixels, width, height, 8, width * 4, CGImageGetColorSpace(s->image),
                                       kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Host);
    printf("surface %d x %d: image %d, context %d\n", width, height, s->image != NULL, s->context != NULL);
    return s;
}

static void surface_delete(struct surface *s)
{
    CGContextRelease(s->context);
    CGImageRelease(s->image);
    free(s);
}

static void box(struct surface *s, int left, int top, int width, int height, unsigned value)
{
    int x, y;
    for (y = top; y < top + height; ++y)
        for (x = left; x < left + width; ++x) s->pixels[y * s->width + x] = value;
}

static OSStatus drawn(EventHandlerCallRef call, EventRef event, void *user)
{
    (void)call, (void)user;
    CGContextRef context = NULL;
    HIRect bounds;
    ++draws;
    GetEventParameter(event, kEventParamCGContextRef, typeCGContextRef, NULL, sizeof(context), NULL, &context);
    HIViewGetBounds(view, &bounds);
    CGContextTranslateCTM(context, 0, bounds.size.height);
    CGContextScaleCTM(context, 1, -1);
    CGContextDrawImage(context, CGRectMake(0, 0, W, H), board->image);
    if (dialog) CGContextDrawImage(context, CGRectMake(60, H - 40 - dialog->height, dialog->width, dialog->height), dialog->image);
    return noErr;
}

static OSStatus made(EventHandlerCallRef call, EventRef event, void *user) { (void)call, (void)event, (void)user; return noErr; }

static OSStatus key(EventHandlerCallRef call, EventRef event, void *user)
{
    (void)call, (void)user;
    char character = 0;
    GetEventParameter(event, kEventParamKeyMacCharCodes, typeChar, NULL, sizeof(character), NULL, &character);
    if (keys < 15) typed[keys++] = character;
    return noErr;
}

static void press(char character)
{
    EventRef event;
    UInt32 code = 0;
    CreateEvent(NULL, kEventClassKeyboard, kEventRawKeyDown, GetCurrentEventTime(), kEventAttributeUserEvent, &event);
    SetEventParameter(event, kEventParamKeyMacCharCodes, typeChar, sizeof(character), &character);
    SetEventParameter(event, kEventParamKeyCode, typeUInt32, sizeof(code), &code);
    SendEventToEventTarget(event, GetWindowEventTarget(window));
    ReleaseEvent(event);
}

static unsigned pixel(int x, int y)
{
    RGBColor c = {1, 1, 1};
    SetPortWindowPort(window);
    GetCPixel(x, y, &c);
    return (unsigned)(c.red >> 8) << 16 | (c.green >> 8) << 8 | c.blue >> 8;
}

static void show(const char *label)
{
    HIWindowFlush(window);
    printf("%s: %06x %06x %06x\n", label, pixel(20, 20), pixel(80, 60), pixel(300, 220));
}

static int found(void *user, int columns, char **values, char **names)
{
    (void)names;
    if (columns == 1 && values[0]) ++*(int *)user;
    return 0;
}

static int is_word(sqlite3 *words, const char *word)
{
    char question[80], *message = NULL;
    int count = 0;
    snprintf(question, sizeof(question), "SELECT word FROM words WHERE word = \"%s\"", word);
    if (sqlite3_exec(words, question, found, &count, &message)) printf("%s\n", message);
    sqlite3_free(message);
    return count;
}

static void tick(EventLoopTimerRef timer, void *user)
{
    sqlite3 *words = user;
    switch (ticks++) {
    case 0:
        show("nothing drawn yet");
        box(board, 0, 0, W, H, 0xff204060);
        break;
    case 1:
        show("board");
        dialog = surface_new(200, 100);
        box(dialog, 0, 0, 200, 100, 0xffa0a0a0);
        CGContextSetRGBFillColor(dialog->context, 1, 0, 0, 1);
        CGContextFillRect(dialog->context, CGRectMake(10, 60, 30, 30));
        break;
    case 2:
        show("dialog");
        press('q'), press('i');
        printf("typed %s: %s\n", typed, is_word(words, typed) ? "a word" : "no word");
        press('x');
        printf("typed %s: %s\n", typed, is_word(words, typed) ? "a word" : "no word");
        box(dialog, 0, 0, 200, 100, 0xff00ff00);
        break;
    case 3:
        show("dialog painted again");
        surface_delete(dialog);
        dialog = NULL;
        printf("surfaces freed: %d\n", freed);
        box(board, 200, 150, 120, 90, 0xffffffff);
        break;
    case 4:
        show("dialog gone");
        RemoveEventLoopTimer(timer);
        QuitApplicationEventLoop();
        return;
    }
    HIViewSetNeedsDisplay(view, true);
}

int main(void)
{
    static const EventTypeSpec making[] = {{kEventClassHIObject, kEventHIObjectConstruct}, {kEventClassHIObject, kEventHIObjectDestruct}};
    static const EventTypeSpec draw = {kEventClassControl, kEventControlDraw}, down = {kEventClassKeyboard, kEventRawKeyDown};
    char path[] = "/tmp/s32_words.XXXXXX";
    Rect bounds = {100, 100, 100 + H, 100 + W};
    HIRect frame = {{0, 0}, {W, H}};
    HIViewRef content;
    HIObjectRef object;
    HIObjectClassRef class;
    sqlite3 *words;
    close(mkstemp(path));
    sqlite3_open(path, &words);
    sqlite3_exec(words, "CREATE TABLE words (word TEXT); INSERT INTO words VALUES ('qi'); INSERT INTO words VALUES ('za')", NULL, NULL, NULL);
    CreateNewWindow(kDocumentWindowClass, kWindowCloseBoxAttribute | kWindowCollapseBoxAttribute | kWindowCompositingAttribute |
                    kWindowStandardHandlerAttribute, &bounds, &window);
    HIObjectRegisterSubclass(CFSTR("test.board"), kHIViewClassID, 0, NewEventHandlerUPP(made), 2, making, NULL, &class);
    HIObjectCreate(CFSTR("test.board"), NULL, &object);
    view = (HIViewRef)object;
    HIViewFindByID(HIViewGetRoot(window), kHIViewWindowContentID, &content);
    HIViewAddSubview(content, view);
    HIViewSetFrame(view, &frame);
    HIViewSetVisible(view, true);
    HIViewInstallEventHandler(view, NewEventHandlerUPP(drawn), 1, &draw, NULL, NULL);
    InstallWindowEventHandler(window, NewEventHandlerUPP(key), 1, &down, NULL, NULL);
    board = surface_new(W, H);
    ShowWindow(window);
    InstallEventLoopTimer(GetMainEventLoop(), 0.06, 0.06, NewEventLoopTimerUPP(tick), words, NULL);
    RunApplicationEventLoop();
    printf("drawn at least 5 times: %d\n", draws >= 5);
    surface_delete(board);
    printf("surfaces freed: %d\n", freed);
    sqlite3_close(words);
    unlink(path);
    return 0;
}
