// sdk: 10.6
// Apple ProRes: what programs hear about its codecs, a frame decoded in a sequence, and a film drawn into a pixel buffer.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <CoreVideo/CoreVideo.h>
#include <QuickTime/QuickTime.h>
#include "qt_memory.h"
#include "qt_prores_frames.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { WIDTH = 64, HEIGHT = 32 };
#define MAX(a, b) ((a) > (b) ? (a) : (b))

#define KIND(type, name) {type, name, sizeof(name)}
static const struct {
    OSType type;
    const UInt8 *frame;
    long size;
} kinds[] = {KIND('apcn', prores_apcn), KIND('apch', prores_apch), KIND('apcs', prores_apcs), KIND('apco', prores_apco), KIND('ap4h', prores_ap4h)};

static const UInt8 bars[4][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {128, 128, 128}};
static const UInt8 packed[4][4] = {{90, 81, 240, 81}, {54, 145, 34, 145}, {240, 41, 110, 41}, {128, 126, 128, 126}};

static ImageDescriptionHandle description(int k)
{
    ImageDescriptionHandle d = (ImageDescriptionHandle)NewHandleClear(sizeof(ImageDescription));
    (*d)->idSize = sizeof(ImageDescription);
    (*d)->cType = kinds[k].type;
    (*d)->width = WIDTH;
    (*d)->height = HEIGHT;
    (*d)->hRes = (*d)->vRes = 72 << 16;
    (*d)->frameCount = 1;
    (*d)->depth = 24;
    (*d)->clutID = -1;
    static const UInt8 video[] = {'n', 'c', 'l', 'c', 0, 1, 0, 1, 0, 1};
    Handle colors = NULL;
    PtrToHand(video, &colors, sizeof video);
    AddImageDescriptionExtension(d, colors, kColorInfoImageDescriptionExtension);
    DisposeHandle(colors);
    return d;
}

static void codec(int k)
{
    CodecInfo info;
    CodecNameSpecListPtr list = NULL;
    CompressorComponent compressor = 0;
    DecompressorComponent decompressor = 0;
    int listed = 0, err = FindCodec(kinds[k].type, anyCodec, &compressor, &decompressor);
    printf("find %d %s%s", err, compressor ? "compressor " : "", decompressor ? "decompressor" : "none");
    memset(&info, 0, sizeof info);
    err = GetCodecInfo(&info, kinds[k].type, decompressor);
    printf(", info %d %.*s accuracy %d", err, info.typeName[0], info.typeName + 1, info.decompressionAccuracy);
    GetCodecNameList(&list, 1);
    for (int i = 0; list && i < list->count; ++i) listed += list->list[i].cType == kinds[k].type;
    DisposeCodecNameList(list);
    printf(", listed %d\n", listed);
}

static void sequence(int k)
{
    Rect r = {0, 0, HEIGHT, WIDTH};
    GWorldPtr world = NULL;
    QTNewGWorld(&world, k32ARGBPixelFormat, &r, NULL, NULL, 0);
    PixMapHandle map = GetGWorldPixMap(world);
    LockPixels(map);
    ImageDescriptionHandle d = description(k);
    ImageSequence sequence = 0;
    CodecFlags out = 0;
    int begin = DecompressSequenceBegin(&sequence, d, world, NULL, NULL, NULL, srcCopy, NULL, 0, codecNormalQuality, anyCodec);
    int frame = DecompressSequenceFrameS(sequence, (Ptr)kinds[k].frame, kinds[k].size, 0, &out, NULL), most = 0;
    for (int b = 0; b < 4; ++b) {
        const UInt8 *p = (const UInt8 *)GetPixBaseAddr(map) + 16 * GetPixRowBytes(map) + 4 * (16 * b + 8);
        for (int c = 0; c < 3; ++c) most = MAX(most, abs(p[c + 1] - bars[b][c]));
    }
    printf("  sequence %d %d, bars %s", begin, frame, most <= 8 ? "right" : "wrong");
    if (most > 8) printf(" by %d", most);
    printf("\n");
    CDSequenceEnd(sequence);
    DisposeGWorld(world);
    DisposeHandle((Handle)d);
}

static void film(int k)
{
    Movie movie = NewMovie(newMovieActive);
    qt_keep_media_in_memory(movie);
    Track track = NewMovieTrack(movie, FixRatio(WIDTH, 1), FixRatio(HEIGHT, 1), kNoVolume);
    Media media = NewTrackMedia(track, VideoMediaType, 600, NULL, 0);
    ImageDescriptionHandle d = description(k);
    Handle data = NULL;
    PtrToHand(kinds[k].frame, &data, kinds[k].size);
    BeginMediaEdits(media);
    int added = AddMediaSample(media, data, 0, kinds[k].size, 100, (SampleDescriptionHandle)d, 1, 0, NULL);
    EndMediaEdits(media);
    InsertMediaIntoTrack(track, 0, 0, 100, fixed1);

    int format = k2vuyPixelFormat;
    const void *key = kCVPixelBufferPixelFormatTypeKey, *value = CFNumberCreate(NULL, kCFNumberIntType, &format);
    CFDictionaryRef buffers = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    key = kQTVisualContextPixelBufferAttributesKey, value = buffers;
    CFDictionaryRef attributes = CFDictionaryCreate(NULL, &key, &value, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    QTVisualContextRef context = NULL;
    QTPixelBufferContextCreate(NULL, attributes, &context);
    SetMovieVisualContext(movie, context);
    SetMovieTimeValue(movie, 50);
    MoviesTask(movie, 0);
    CVImageBufferRef image = NULL;
    int copied = QTVisualContextCopyImageForTime(context, NULL, NULL, &image), most = 255;
    if (image && !CVPixelBufferLockBaseAddress(image, 0)) {
        most = 0;
        for (int b = 0; b < 4; ++b) {
            const UInt8 *p = (const UInt8 *)CVPixelBufferGetBaseAddress(image) + 16 * CVPixelBufferGetBytesPerRow(image) + 2 * (16 * b + 8);
            for (int c = 0; c < 4; ++c) most = MAX(most, abs(p[c] - packed[b][c]));
        }
        CVPixelBufferUnlockBaseAddress(image, 0);
    }
    printf("  film %d %d, bars %s", added, copied, most <= 4 ? "right" : "wrong");
    if (most > 4) printf(" by %d", most);
    printf("\n");
    CVBufferRelease(image);
    QTVisualContextRelease(context);
    DisposeMovie(movie);
    DisposeHandle(data);
    DisposeHandle((Handle)d);
}

int main(void)
{
    EnterMovies();
    for (int k = 0; k < (int)(sizeof kinds / sizeof kinds[0]); ++k) {
        codec(k);
        sequence(k);
        film(k);
    }
    return 0;
}
