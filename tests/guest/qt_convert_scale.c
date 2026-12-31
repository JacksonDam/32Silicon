// sdk: 10.6
// The time scale of the file ConvertMovieToFile writes, and what the movie it came from looks like afterwards.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>

static Handle memory(void)
{
    Handle bytes = NewHandle(0), ref = NULL;
    PtrToHand(&bytes, &ref, sizeof bytes);
    return ref;
}

static void about(const char *what, Movie m)
{
    Track t = GetMovieIndTrack(m, 1);
    printf("  %s scale %ld lasts %ld media %ld %ld", what, (long)GetMovieTimeScale(m), (long)GetMovieDuration(m), (long)GetMediaTimeScale(GetTrackMedia(t)),
           (long)GetMediaDuration(GetTrackMedia(t)));
    TimeValue at = 0, lasts = 0;
    for (int k = 0; k < 6 && at >= 0; ++k) {
        GetTrackNextInterestingTime(t, k ? nextTimeTrackEdit : nextTimeTrackEdit | nextTimeEdgeOK, at, fixed1, &at, &lasts);
        if (at >= 0) printf(" %ld+%ld", (long)at, (long)lasts);
    }
    TimeValue poster = GetMoviePosterTime(m), sel = 0, wide = 0;
    GetMovieSelection(m, &sel, &wide);
    printf(" poster %ld selection %ld %ld\n", (long)poster, (long)sel, (long)wide);
}

int main(void)
{
    setbuf(stdout, NULL);
    EnterMovies();
    static const TimeScale scales[] = {300, 600, 1000, 1200, 44100};
    char path[1024];
    snprintf(path, sizeof path, "%s/converted.mov", getenv("TMPDIR"));
    for (int k = 0; k < 5; ++k) {
        Movie m = NewMovie(newMovieActive);
        SetMovieTimeScale(m, scales[k]);
        Track t = NewMovieTrack(m, 16 << 16, 16 << 16, kNoVolume);
        Media media = NewTrackMedia(t, VideoMediaType, 600, memory(), HandleDataHandlerSubType);
        ImageDescriptionHandle d = (ImageDescriptionHandle)NewHandleClear(sizeof(ImageDescription));
        (**d).idSize = sizeof(ImageDescription);
        (**d).cType = kRawCodecType;
        (**d).width = (**d).height = 16;
        (**d).depth = 32;
        (**d).clutID = -1;
        (**d).frameCount = 1;
        Handle data = NewHandleClear(16 * 16 * 4);
        BeginMediaEdits(media);
        for (int n = 0; n < 4; ++n) AddMediaSample(media, data, 0, GetHandleSize(data), 150, (SampleDescriptionHandle)d, 1, 0, NULL);
        EndMediaEdits(media);
        InsertMediaIntoTrack(t, 0, 0, 600, fixed1);
        SetMoviePosterTime(m, scales[k] / 2);
        SetMovieSelection(m, scales[k] / 4, scales[k] / 2);
        printf("%ld:\n", (long)scales[k]);
        about("before", m);
        FSRef ref;
        FSSpec spec;
        FILE *f = fopen(path, "wb");
        if (f) fclose(f);
        FSPathMakeRef((const UInt8 *)path, &ref, NULL);
        FSGetCatalogInfo(&ref, kFSCatInfoNone, NULL, NULL, &spec, NULL);
        short id = 0, file = 0;
        printf("  convert %d\n", ConvertMovieToFile(m, NULL, &spec, 'MooV', 'TVOD', smSystemScript, &id, createMovieFileDeleteCurFile, NULL));
        about("after", m);
        Movie back = NULL;
        Boolean changed;
        id = 0;
        OpenMovieFile(&spec, &file, fsRdPerm);
        NewMovieFromFile(&back, file, &id, NULL, newMovieActive, &changed);
        CloseMovieFile(file);
        if (back) about("file", back), DisposeMovie(back);
        DisposeMovie(m);
        unlink(path);
    }
    return 0;
}
