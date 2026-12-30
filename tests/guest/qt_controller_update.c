// sdk: 10.6
// A movie controller answers an update event by drawing the movie as well as its bar, playing or not
// (QuickTime Component Creation Guide: "MCDraw", "MCIsPlayerEvent", "mcActionDraw").
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>
#include <stdio.h>

static WindowRef window;

static Movie make_movie(void)
{
    Movie m = NewMovie(newMovieActive);
    SetMovieTimeScale(m, 600);
    Track t = NewMovieTrack(m, Long2Fix(80), Long2Fix(60), kNoVolume);
    Handle where = NewHandle(0);
    PtrToHand(&(Handle){NULL}, &where, sizeof(Handle));
    Media media = NewTrackMedia(t, VideoMediaType, 600, where, HandleDataHandlerSubType);
    BeginMediaEdits(media);
    CGrafPtr port;
    GDHandle device;
    GWorldPtr g;
    Rect r = {0, 0, 60, 80};
    GetGWorld(&port, &device);
    NewGWorld(&g, 32, &r, NULL, NULL, 0);
    SetGWorld(g, NULL);
    LockPixels(GetGWorldPixMap(g));
    RGBColor blue = {0, 0, 0xFFFF};
    RGBForeColor(&blue);
    PaintRect(&r);
    long size = 0;
    GetMaxCompressionSize(GetGWorldPixMap(g), &r, 0, codecHighQuality, kAnimationCodecType, anyCodec, &size);
    Handle data = NewHandle(size);
    HLock(data);
    ImageDescriptionHandle id = (ImageDescriptionHandle)NewHandle(4);
    CompressImage(GetGWorldPixMap(g), &r, codecHighQuality, kAnimationCodecType, id, *data);
    AddMediaSample(media, data, 0, (*id)->dataSize, 600, (SampleDescriptionHandle)id, 1, 0, NULL);
    EndMediaEdits(media);
    InsertMediaIntoTrack(t, 0, 0, GetMediaDuration(media), fixed1);
    SetGWorld(port, device);
    DisposeGWorld(g);
    return m;
}

static int shown(void)
{
    RGBColor c;
    SetPortWindowPort(window);
    GetCPixel(50, 40, &c);
    return c.red < 0x4000 && c.blue > 0xC000;
}

static void wipe(void)
{
    Rect r;
    SetPortWindowPort(window);
    BackColor(whiteColor);
    EraseRect(GetWindowPortBounds(window, &r));
}

int main(void)
{
    EnterMovies();
    Rect r = {60, 60, 260, 360}, box = {10, 10, 70, 90};
    window = NewCWindow(NULL, &r, (ConstStr255Param) "\001m", true, documentProc, (WindowRef)-1, true, 0);
    SetPortWindowPort(window);
    Movie m = make_movie();
    SetMovieGWorld(m, GetWindowPort(window), NULL);
    MovieController mc = NewMovieController(m, &box, mcTopLeftMovie | mcScaleMovieToFit);
    for (int k = 0; k < 10; ++k) MCIdle(mc);
    printf("idle shows it %d\n", shown());
    wipe();
    printf("wiped %d\n", shown());
    MCDraw(mc, window);
    printf("MCDraw %d\n", shown());
    wipe();
    EventRecord e = {.what = updateEvt, .message = (UInt32)window};
    MCIsPlayerEvent(mc, &e);
    printf("update event %d\n", shown());
    wipe();
    MCDoAction(mc, mcActionDraw, window);
    printf("mcActionDraw %d\n", shown());
    DisposeMovieController(mc);
    DisposeMovie(m);
    return 0;
}
