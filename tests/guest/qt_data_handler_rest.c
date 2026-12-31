// sdk: 10.6
// Rarely used calls of the file data handler: its volumes, asynchronous questions, extensions and anchors.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <Carbon/Carbon.h>
#include <QuickTime/QuickTime.h>

static int completions;
static long done_error = 99;

static pascal void done(Ptr request, long refcon, OSErr err)
{
    ++completions;
    done_error = err;
}

#define SAY(text, call) printf(text " %ld\n", (long)(call))

int main(void)
{
    setbuf(stdout, NULL);
    EnterMovies();
    char path[1024];
    snprintf(path, sizeof path, "%s/data.bin", getenv("TMPDIR"));
    FILE *f = fopen(path, "wb");
    fwrite("0123456789abcdef", 1, 16, f);
    fclose(f);
    FSRef fs;
    Handle ref = NULL;
    OSType type = 0;
    FSPathMakeRef((const UInt8 *)path, &fs, NULL);
    QTNewDataReferenceFromFSRef(&fs, 0, &ref, &type);
    DataHandler dh = OpenComponent(GetDataHandler(ref, type, kDataHCanRead | kDataHCanWrite));
    printf("open %d\n", dh != NULL);
    DataHVolumeList list = NULL;
    long err = DataHGetVolumeList(dh, &list);
    printf("volume list %ld", err);
    int count = list ? GetHandleSize((Handle)list) / sizeof(DataHVolumeListRecord) : 0, readable = 0;
    for (int k = 0; k < count; ++k) readable += ((*list)[k].flags & kDataHCanRead) != 0;
    printf(" some %d all readable %d\n", count > 0, count > 0 && readable == count);
    fprintf(stderr, "volumes %d", count);
    for (int k = 0; k < count; ++k) fprintf(stderr, " %d:%lx", (*list)[k].vRefNum, (*list)[k].flags);
    fprintf(stderr, "\n");
    if (list) DisposeHandle((Handle)list);
    Boolean changed = 9;
    printf("resolve %ld", (long)DataHResolveDataRef(dh, ref, &changed, false));
    printf(" changed %d\n", changed);
    SAY("set", DataHSetDataRef(dh, ref));
    SAY("open for read", DataHOpenForRead(dh));
    wide size = {0};
    size.lo = 77;
    printf("size async %ld", (long)DataHGetFileSizeAsync(dh, &size, NewDataHCompletionUPP(done), 5));
    printf(" %ld done %d %ld\n", (long)size.lo, completions, done_error);
    char buffer[32] = {0};
    wide at = {0};
    at.lo = 4;
    completions = 0;
    printf("read async %ld", (long)DataHReadAsync(dh, buffer, 6, &at, NewDataHCompletionUPP(done), 5));
    DataHFinishData(dh, NULL, false);
    printf(" '%s' done %d %ld\n", buffer, completions, done_error);
    UInt32 sofar = 99;
    printf("poll %ld", (long)DataHPollRead(dh, buffer, &sofar));
    printf(" %ld\n", (long)sofar);
    long rate = -1;
    printf("data rate %ld", (long)DataHGetDataRate(dh, 0, &rate));
    printf(" %d\n", rate > 0);
    fprintf(stderr, "rate %ld\n", rate);
    Str255 mime = {0};
    completions = 0;
    printf("mime async %ld", (long)DataHGetMIMETypeAsync(dh, mime, NewDataHCompletionUPP(done), 5));
    printf(" '%.*s' done %d\n", mime[0], mime + 1, completions);
    Handle extension = NULL, anchored = NULL, name = NULL;
    PtrToHand("\010data.bin", &name, 9);
    printf("get extension %ld", (long)DataHGetDataRefExtension(dh, &extension, kDataRefExtensionFileName));
    printf(" %d\n", extension != NULL);
    SAY("set extension", DataHSetDataRefExtension(dh, name, kDataRefExtensionFileName));
    printf("get with anchor %ld", (long)DataHGetDataRefWithAnchor(dh, ref, type, &anchored));
    printf(" %d\n", anchored != NULL);
    SAY("set with anchor", DataHSetDataRefWithAnchor(dh, ref, type, ref));
    long info = 0;
    Handle head = NewHandle(4);
    at.lo = 0;
    printf("read after it %ld", (long)DataHGetData(dh, head, 0, 0, 4));
    printf(" '%.4s'\n", *head);
    SAY("info", DataHGetInfo(dh, 'none', &info));
    SAY("idle manager", DataHSetIdleManager(dh, NULL));
    Movie m = NULL;
    short id = 0;
    SAY("movie", DataHGetMovie(dh, &m, &id));
    SAY("movie with flags", DataHGetMovieWithFlags(dh, &m, &id, 0));
    SAY("close", DataHCloseForRead(dh));
    SAY("create with flags", DataHCreateFileWithFlags(dh, 'TVOD', true, 0));
    m = NewMovie(0);
    SAY("add movie", DataHAddMovie(dh, m, &id));
    SAY("update movie", DataHUpdateMovie(dh, m, id));
    SAY("temporary", DataHUseTemporaryDataRef(dh, 0));
    DisposeMovie(m);
    CloseComponent(dh);
    unlink(path);
    return 0;
}
