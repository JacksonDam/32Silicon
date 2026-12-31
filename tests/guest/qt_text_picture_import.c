// sdk: 10.6
// Text and pictures brought in as movies: the importers for 'TEXT' and 'PICT', from a handle and from a file.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>

static const char *code(OSType t)
{
    static char text[4][5];
    static int n;
    char *out = text[n++ & 3];
    for (int k = 0; k < 4; ++k) {
        char c = (char)(t >> (24 - 8 * k));
        out[k] = c >= 32 && c < 127 ? c : '.';
    }
    return out;
}

static void describe(Movie m)
{
    printf("  scale %ld duration %ld tracks %ld", (long)GetMovieTimeScale(m), (long)GetMovieDuration(m), GetMovieTrackCount(m));
    Rect box;
    GetMovieBox(m, &box);
    printf(" box %d %d %d %d\n", box.top, box.left, box.bottom, box.right);
    for (long k = 1; k <= GetMovieTrackCount(m); ++k) {
        Track t = GetMovieIndTrack(m, k);
        Media media = GetTrackMedia(t);
        OSType type = 0;
        GetMediaHandlerDescription(media, &type, NULL, NULL);
        Fixed w, h;
        GetTrackDimensions(t, &w, &h);
        printf("  track %ld %s scale %ld duration %ld samples %ld size %ld %ld\n", k, code(type), (long)GetMediaTimeScale(media), (long)GetMediaDuration(media),
               GetMediaSampleCount(media), (long)(w >> 16), (long)(h >> 16));
        for (long s = 1; s <= GetMediaSampleCount(media) && s < 5; ++s) {
            TimeValue at = 0, lasts = 0;
            Handle data = NewHandle(0);
            long size = 0;
            SampleDescriptionHandle d = (SampleDescriptionHandle)NewHandle(0);
            SampleNumToMediaTime(media, s, &at, &lasts);
            long err = GetMediaSample(media, data, 0, &size, at, NULL, NULL, d, NULL, 0, NULL, NULL);
            printf("    %ld: %ld at %ld lasts %ld %s", s, err, (long)at, (long)lasts, code((**d).dataFormat));
            if (type == TextMediaType && size > 1) printf(" '%.*s'", (int)EndianU16_BtoN(*(UInt16 *)(void *)*data), *data + 2);
            printf("\n");
            if (s == 1 && type == TextMediaType) {
                TextDescription *x = *(TextDescriptionHandle)d;
                printf("    flags %lx just %ld back %04x %04x %04x box %d %d %d %d\n", x->displayFlags, x->textJustification, x->bgColor.red, x->bgColor.green, x->bgColor.blue,
                       x->defaultTextBox.top, x->defaultTextBox.left, x->defaultTextBox.bottom, x->defaultTextBox.right);
                printf("    font %d size %d face %d height %d color %04x %04x %04x\n", x->defaultStyle.scrpFont, x->defaultStyle.scrpSize, x->defaultStyle.scrpFace & 0xff,
                       x->defaultStyle.scrpHeight > x->defaultStyle.scrpAscent, x->defaultStyle.scrpColor.red, x->defaultStyle.scrpColor.green, x->defaultStyle.scrpColor.blue);
            }
            if (s == 1 && type == VideoMediaType) {
                ImageDescription *x = *(ImageDescriptionHandle)d;
                printf("    depth %d size %d %d bytes %d\n", x->depth, x->width, x->height, size > 50);
            }
            DisposeHandle(data);
            DisposeHandle((Handle)d);
        }
    }
}

static void frame(Movie m)
{
    GWorldPtr world = NULL;
    Rect box = {0, 0, 40, 60};
    QTNewGWorld(&world, k32ARGBPixelFormat, &box, NULL, NULL, 0);
    SetMovieGWorld(m, world, NULL);
    SetMovieActive(m, true);
    SetMovieTimeValue(m, 10);
    UpdateMovie(m);
    MoviesTask(m, 0);
    PixMapHandle p = GetGWorldPixMap(world);
    UInt32 v = EndianU32_BtoN(*(UInt32 *)(void *)(GetPixBaseAddr(p) + 20 * QTGetPixMapHandleRowBytes(p) + 4 * 30));
    printf("  drawn %06lx error %d\n", (unsigned long)(v & 0xffffff), GetMoviesError());
}

static void import(const char *what, OSType type, Handle data)
{
    MovieImportComponent ci = OpenDefaultComponent(MovieImportType, type);
    printf("%s: open %d\n", what, ci != NULL);
    if (!ci) return;
    Movie m = NewMovie(0);
    Track used = NULL;
    TimeValue added = -1;
    long flags = 0;
    printf("  handle %ld", (long)MovieImportHandle(ci, data, m, NULL, &used, 0, &added, 0, &flags));
    printf(" track %d added %ld several %d\n", used != NULL, (long)added, (flags & movieImportResultUsedMultipleTracks) != 0);
    describe(m);
    DisposeMovie(m);
    CloseComponent(ci);
}

static void from_file(const char *what, const char *name, const void *bytes, size_t size, OSType type)
{
    char path[1024];
    snprintf(path, sizeof path, "%s/%s", getenv("TMPDIR"), name);
    FILE *f = fopen(path, "wb");
    fwrite(bytes, 1, size, f);
    fclose(f);
    FSRef ref;
    FSSpec spec;
    FSPathMakeRef((const UInt8 *)path, &ref, NULL);
    FSGetCatalogInfo(&ref, kFSCatInfoNone, NULL, NULL, &spec, NULL);
    if (type) {
        FInfo info;
        FSpGetFInfo(&spec, &info);
        info.fdType = type;
        FSpSetFInfo(&spec, &info);
    }
    short file = 0, id = 0;
    printf("%s: open %d", what, OpenMovieFile(&spec, &file, fsRdPerm));
    Movie m = NULL;
    Boolean changed = false;
    printf(" movie %d", NewMovieFromFile(&m, file, &id, NULL, 0, &changed));
    printf(" %d\n", m != NULL);
    if (m && !strcmp(what, "picture file")) frame(m);
    if (m) describe(m), DisposeMovie(m);
    if (file) CloseMovieFile(file);
    unlink(path);
}

int main(void)
{
    setbuf(stdout, NULL);
    EnterMovies();
    Handle text = NULL;
    const char *plain = "First line\rSecond line\rThird";
    PtrToHand(plain, &text, strlen(plain));
    import("text", 'TEXT', text);
    Rect box = {0, 0, 40, 60};
    GWorldPtr world = NULL;
    QTNewGWorld(&world, k32ARGBPixelFormat, &box, NULL, NULL, 0);
    SetGWorld(world, NULL);
    PicHandle picture = OpenPicture(&box);
    RGBColor red = {0xffff, 0, 0};
    RGBForeColor(&red);
    PaintRect(&box);
    ClosePicture();
    from_file("text file", "words.txt", plain, strlen(plain), 'TEXT');
    from_file("no type", "words.txt", plain, strlen(plain), 0);
    from_file("line feeds", "words.txt", "one\ntwo\n\nthree\n", 15, 'TEXT');
    static const char styled[] = "{QTtext}{font:Times}{bold}{size:18}{textColor:65535,0,0}{backColor:0,0,65535}{justify:left}{timeScale:600}{width:200}{height:50}{timeStamps:relative}\r[00:00:01.300]\rTwo\rlines\r[00:00:02.00]\r\r[00:00:01.00]\r";
    from_file("styled text", "styled.txt", styled, sizeof styled - 1, 'TEXT');
    static const char timed[] = "{QTtext}{font:Geneva}{plain}{size:12}{timeScale:100}{width:160}{height:32}{timeStamps:absolute}\r[00:00:00.00]\rOne\r[00:00:02.00]\rTwo\r[00:00:05.00]\r";
    from_file("timed text", "timed.txt", timed, sizeof timed - 1, 'TEXT');
    char file[4000] = {0};
    long size = GetHandleSize((Handle)picture);
    memcpy(file + 512, *picture, size);
    from_file("picture file", "drawing.pct", file, 512 + size, 'PICT');
    from_file("picture by name", "drawing.pct", file, 512 + size, 0);
    return 0;
}
