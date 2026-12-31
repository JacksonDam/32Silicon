// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wpointer-sign"
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static volatile int completions;
static SInt32 folder, inner;
static FSRef parent;
static HParamBlockRec h;
static CInfoPBRec cat;
static FSRefParam pb;
static FSForkIOParam io;

static void done(ParmBlkPtr p) { ++completions; }

static void report(const char *name, int err, void *block, int async)
{
    ParmBlkPtr p = block;
    for (int n = 0; async && (p->ioParam.ioResult == 1 || !completions) && n < 1000; ++n)
        usleep(1000);
    printf("%s %d result %d", name, err, p->ioParam.ioResult);
    if (async)
        printf(" completed %d", completions);
    printf("\n");
}

#define SYNC(call, block)                                                                                                                 \
    do {                                                                                                                                  \
        ((ParmBlkPtr)&block)->ioParam.ioCompletion = NULL;                                                                                \
        int e = call((void *)&block);                                                                                                     \
        report(#call, e, &block, 0);                                                                                                      \
    } while (0)
#define ASYNC(call, block)                                                                                                                \
    do {                                                                                                                                  \
        completions = 0;                                                                                                                  \
        ((ParmBlkPtr)&block)->ioParam.ioCompletion = (IOCompletionUPP)done;                                                               \
        int e = call((void *)&block);                                                                                                     \
        report(#call, e, &block, 1);                                                                                                      \
    } while (0)
#define VASYNC(call, block)                                                                                                               \
    do {                                                                                                                                  \
        completions = 0;                                                                                                                  \
        ((ParmBlkPtr)&block)->ioParam.ioCompletion = (IOCompletionUPP)done;                                                               \
        call((void *)&block);                                                                                                             \
        report(#call, 0, &block, 1);                                                                                                      \
    } while (0)

static HParamBlockRec *file(const char *name)
{
    memset(&h, 0, sizeof(h));
    h.fileParam.ioVRefNum = -100;
    h.fileParam.ioDirID = folder;
    h.fileParam.ioNamePtr = (StringPtr)name;
    return &h;
}

static SInt32 id_of(const FSRef *ref)
{
    FSCatalogInfo info;
    FSGetCatalogInfo(ref, kFSCatInfoNodeID, &info, NULL, NULL, NULL);
    return info.nodeID;
}

static void classic(void)
{
    file("\5inner");
    SYNC(PBDirCreateSync, h);
    inner = h.fileParam.ioDirID;
    file("\5other");
    ASYNC(PBDirCreateAsync, h);
    file("\3one");
    SYNC(PBHCreateSync, h);
    SYNC(PBHCreateSync, h);
    file("\3two");
    ASYNC(PBHCreateAsync, h);
    file("\3one");
    SYNC(PBHGetFInfoSync, h);
    h.fileParam.ioFlFndrInfo.fdType = 'TEXT';
    h.fileParam.ioFlFndrInfo.fdCreator = 'ttxt';
    h.fileParam.ioDirID = folder;
    SYNC(PBHSetFInfoSync, h);
    file("\3one");
    ASYNC(PBHGetFInfoAsync, h);
    printf("  type %08x creator %08x\n", (unsigned)h.fileParam.ioFlFndrInfo.fdType, (unsigned)h.fileParam.ioFlFndrInfo.fdCreator);
    h.fileParam.ioFlFndrInfo.fdType = 'data';
    h.fileParam.ioDirID = folder;
    ASYNC(PBHSetFInfoAsync, h);
    file("\3one");
    h.ioParam.ioPermssn = fsRdWrPerm;
    SYNC(PBHOpenSync, h);
    ParamBlockRec data;
    memset(&data, 0, sizeof(data));
    data.ioParam.ioRefNum = h.ioParam.ioRefNum;
    data.ioParam.ioBuffer = "hello";
    data.ioParam.ioReqCount = 5;
    PBWriteSync(&data);
    SYNC(PBFlushFileSync, data);
    FCBPBRec control;
    Str255 name = "";
    memset(&control, 0, sizeof(control));
    control.ioNamePtr = name;
    control.ioRefNum = h.ioParam.ioRefNum;
    ASYNC(PBGetFCBInfoAsync, control);
    printf("  name %.*s end %d mark %d parent %d\n", name[0], (char *)name + 1, (int)control.ioFCBEOF, (int)control.ioFCBCrPs, control.ioFCBParID == folder);
    SYNC(PBCloseSync, data);
    SYNC(PBCloseSync, data);
    file("\3one");
    h.ioParam.ioPermssn = fsRdPerm;
    ASYNC(PBHOpenAsync, h);
    data.ioParam.ioRefNum = h.ioParam.ioRefNum;
    PBCloseSync(&data);
    file("\3one");
    h.ioParam.ioPermssn = fsRdPerm;
    SYNC(PBHOpenDFSync, h);
    data.ioParam.ioRefNum = h.ioParam.ioRefNum;
    PBCloseSync(&data);
    file("\3one");
    h.ioParam.ioPermssn = fsRdWrPerm;
    SYNC(PBHOpenRFSync, h);
    data.ioParam.ioRefNum = h.ioParam.ioRefNum;
    PBCloseSync(&data);
    file("\3one");
    h.ioParam.ioPermssn = fsRdPerm;
    ASYNC(PBHOpenRFAsync, h);
    data.ioParam.ioRefNum = h.ioParam.ioRefNum;
    PBCloseSync(&data);
    file("\3one");
    h.accessParam.ioDenyModes = 1;
    ASYNC(PBHOpenDenyAsync, h);
    data.ioParam.ioRefNum = h.ioParam.ioRefNum;
    PBCloseSync(&data);
    file("\3one");
    h.accessParam.ioDenyModes = 1;
    ASYNC(PBHOpenRFDenyAsync, h);
    data.ioParam.ioRefNum = h.ioParam.ioRefNum;
    PBCloseSync(&data);
    file("\3one");
    SYNC(PBHSetFLockSync, h);
    file("\3one");
    SYNC(PBHDeleteSync, h);
    file("\3one");
    ASYNC(PBHRstFLockAsync, h);
    file("\3two");
    ASYNC(PBHSetFLockAsync, h);
    file("\3two");
    SYNC(PBHRstFLockSync, h);
    file("\3one");
    h.ioParam.ioMisc = "\3uno";
    SYNC(PBHRenameSync, h);
    file("\3uno");
    h.ioParam.ioMisc = "\3one";
    ASYNC(PBHRenameAsync, h);
    file("\3one");
    h.ioParam.ioMisc = "\3two";
    SYNC(PBHRenameSync, h);
    FSSpec spec;
    memset(&spec, 0, sizeof(spec));
    file("\3one");
    h.ioParam.ioMisc = (Ptr)&spec;
    SYNC(PBMakeFSSpecSync, h);
    FSCatalogInfo at; /* the disk of these files is shown as the startup disk, wherever the temporary folder is */
    FSGetCatalogInfo(&parent, kFSCatInfoVolume, &at, NULL, NULL, NULL);
    printf("  volume %d parent %d name %.*s\n", spec.vRefNum == at.volume ? -100 : spec.vRefNum, spec.parID == folder, spec.name[0], (char *)spec.name + 1);
    file("\7missing");
    h.ioParam.ioMisc = (Ptr)&spec;
    ASYNC(PBMakeFSSpecAsync, h);
    for (int k = 0; k < 2; ++k) {
        memset(&cat, 0, sizeof(cat));
        cat.hFileInfo.ioNamePtr = "\3one";
        cat.hFileInfo.ioVRefNum = -100;
        cat.hFileInfo.ioDirID = folder;
        PBGetCatInfoSync(&cat);
        cat.hFileInfo.ioFlFndrInfo.fdType = k ? 'aaaa' : 'bbbb';
        cat.hFileInfo.ioDirID = folder;
        if (k)
            ASYNC(PBSetCatInfoAsync, cat);
        else
            SYNC(PBSetCatInfoSync, cat);
        file("\3one");
        PBHGetFInfoSync(&h);
        printf("  type %08x\n", (unsigned)h.fileParam.ioFlFndrInfo.fdType);
    }
    for (int k = 0; k < 2; ++k) {
        CMovePBRec move;
        memset(&move, 0, sizeof(move));
        move.ioNamePtr = "\3one";
        move.ioVRefNum = -100;
        move.ioDirID = k ? inner : folder;
        move.ioNewDirID = k ? folder : inner;
        if (k)
            ASYNC(PBCatMoveAsync, move);
        else
            SYNC(PBCatMoveSync, move);
    }
    for (int k = 0; k < 2; ++k) {
        file("\3one");
        h.fidParam.ioDestNamePtr = "\3two";
        h.fidParam.ioDestDirID = folder;
        h.fidParam.ioSrcDirID = folder;
        if (k)
            ASYNC(PBExchangeFilesAsync, h);
        else
            SYNC(PBExchangeFilesSync, h);
        file("\3one");
        PBHGetFInfoSync(&h);
        printf("  length %d\n", (int)h.fileParam.ioFlLgLen);
    }
    file("\3one");
    h.fidParam.ioSrcDirID = folder;
    ASYNC(PBCreateFileIDRefAsync, h);
    SInt32 number = h.fidParam.ioFileID;
    memset(name, 0, sizeof(name));
    file((char *)name);
    h.fidParam.ioFileID = number;
    ASYNC(PBResolveFileIDRefAsync, h);
    printf("  name %.*s folder %d\n", name[0], (char *)name + 1, h.fidParam.ioSrcDirID == folder);
    file(NULL);
    h.fidParam.ioFileID = number;
    ASYNC(PBDeleteFileIDRefAsync, h);
    for (int k = 0; k < 2; ++k) {
        XVolumeParam volume;
        memset(&volume, 0, sizeof(volume));
        volume.ioVRefNum = -100;
        if (k)
            ASYNC(PBXGetVolInfoAsync, volume);
        else
            SYNC(PBXGetVolInfoSync, volume);
        printf("  signature %04x room %d\n", volume.ioVSigWord, volume.ioVTotalBytes > volume.ioVFreeBytes);
    }
    file("\5inner");
    ASYNC(PBHGetDirAccessAsync, h);
    DTPBRec desk;
    memset(&desk, 0, sizeof(desk));
    desk.ioVRefNum = -100;
    PBDTGetPath(&desk);
    printf("desktop %d\n", desk.ioResult);
    desk.ioNamePtr = "\3one";
    desk.ioDirID = folder;
    desk.ioDTBuffer = "note";
    desk.ioDTReqCount = 4;
    ASYNC(PBDTSetCommentAsync, desk);
    static char text[256];
    desk.ioDTBuffer = text;
    ASYNC(PBDTGetCommentAsync, desk);
    printf("  comment %.*s\n", (int)desk.ioDTActCount, text);
    ASYNC(PBDTRemoveCommentAsync, desk);
    ASYNC(PBDTFlushAsync, desk);
}

static UniChar text[4][16];

static const UniChar *unicode(int slot, const char *s)
{
    for (unsigned k = 0; k <= strlen(s); ++k)
        text[slot][k] = s[k];
    return text[slot];
}

static FSRef made;

static FSRefParam *item(const char *name)
{
    memset(&pb, 0, sizeof(pb));
    pb.ref = &parent;
    if (name) {
        pb.name = unicode(0, name);
        pb.nameLength = strlen(name);
    }
    return &pb;
}

static FSForkIOParam *fork_of(const FSRef *ref, const char *name)
{
    memset(&io, 0, sizeof(io));
    io.ref = ref;
    io.forkName = unicode(1, name);
    io.forkNameLength = strlen(name);
    io.permissions = fsRdWrPerm;
    return &io;
}

static void modern(void)
{
    FSRef a, b, c, moved;
    item("alpha");
    pb.newRef = &a;
    VASYNC(PBCreateFileUnicodeAsync, pb);
    item("beta");
    pb.newRef = &b;
    PBCreateFileUnicodeSync(&pb);
    item("gamma");
    pb.newRef = &c;
    VASYNC(PBCreateDirectoryUnicodeAsync, pb);
    memset(&pb, 0, sizeof(pb));
    pb.ref = &a;
    pb.parentRef = &b;
    VASYNC(PBCompareFSRefsAsync, pb);
    item("alpha");
    pb.newRef = &made;
    VASYNC(PBMakeFSRefUnicodeAsync, pb);
    printf("  same %d\n", FSCompareFSRefs(&made, &a));
    memset(&pb, 0, sizeof(pb));
    pb.ioNamePtr = "\4beta";
    pb.ioVRefNum = -100;
    pb.ioDirID = folder;
    pb.newRef = &made;
    VASYNC(PBMakeFSRefAsync, pb);
    printf("  same %d\n", FSCompareFSRefs(&made, &b));
    fork_of(&a, "EXTRA");
    SYNC(PBCreateForkSync, io);
    fork_of(&a, "RESOURCE_FORK");
    VASYNC(PBCreateForkAsync, io);
    fork_of(&a, "");
    SYNC(PBOpenForkSync, io);
    FSIORefNum ref = io.forkRefNum;
    for (int k = 0; k < 2; ++k) {
        memset(&io, 0, sizeof(io));
        io.forkRefNum = ref;
        io.positionMode = fsFromStart;
        io.positionOffset = 0;
        io.allocationFlags = kFSAllocDefaultFlags;
        io.allocationAmount = 4096;
        if (k)
            VASYNC(PBAllocateForkAsync, io);
        else
            SYNC(PBAllocateForkSync, io);
        printf("  allocated %d\n", io.allocationAmount >= 4096);
    }
    memset(&io, 0, sizeof(io));
    io.forkRefNum = ref;
    io.positionMode = fsFromStart;
    io.positionOffset = 100;
    VASYNC(PBSetForkSizeAsync, io);
    io.positionOffset = 40;
    VASYNC(PBSetForkPositionAsync, io);
    io.positionOffset = 0;
    VASYNC(PBGetForkPositionAsync, io);
    printf("  position %d\n", (int)io.positionOffset);
    VASYNC(PBFlushForkAsync, io);
    FSForkCBInfoParam control;
    FSForkInfo info;
    HFSUniStr255 name;
    memset(&control, 0, sizeof(control));
    memset(&info, 0, sizeof(info));
    control.desiredRefNum = ref;
    control.ref = &made;
    control.forkInfo = &info;
    control.forkName = &name;
    VASYNC(PBGetForkCBInfoAsync, control);
    printf("  end %d position %d name %d same %d\n", (int)info.logicalEOF, (int)info.currentPosition, name.length, FSCompareFSRefs(&made, &a));
    SYNC(PBCloseForkSync, io);
    memset(&io, 0, sizeof(io));
    io.ref = &a;
    io.outForkName = &name;
    VASYNC(PBIterateForksAsync, io);
    printf("  size %d name %d\n", (int)io.positionOffset, name.length);
    fork_of(&a, "RESOURCE_FORK");
    SYNC(PBDeleteForkSync, io);
    fork_of(&a, "RESOURCE_FORK");
    VASYNC(PBDeleteForkAsync, io);
    for (int k = 0; k < 2; ++k) {
        memset(&pb, 0, sizeof(pb));
        pb.ref = k ? &moved : &a;
        pb.parentRef = k ? &parent : &c;
        pb.newRef = k ? &a : &moved;
        if (k)
            VASYNC(PBMoveObjectAsync, pb);
        else
            SYNC(PBMoveObjectSync, pb);
    }
    for (int k = 0; k < 2; ++k) {
        memset(&pb, 0, sizeof(pb));
        pb.ref = &a;
        pb.name = unicode(0, k ? "alpha" : "omega");
        pb.nameLength = 5;
        pb.newRef = &a;
        if (k)
            VASYNC(PBRenameUnicodeAsync, pb);
        else
            SYNC(PBRenameUnicodeSync, pb);
    }
    for (int k = 0; k < 2; ++k) {
        memset(&pb, 0, sizeof(pb));
        pb.ref = &a;
        pb.parentRef = &b;
        if (k)
            VASYNC(PBExchangeObjectsAsync, pb);
        else
            SYNC(PBExchangeObjectsSync, pb);
    }
    FSCatalogInfo catalog;
    memset(&catalog, 0, sizeof(catalog));
    ((FileInfo *)catalog.finderInfo)->fileType = 'abcd';
    memset(&pb, 0, sizeof(pb));
    pb.ref = &b;
    pb.whichInfo = kFSCatInfoFinderInfo;
    pb.catInfo = &catalog;
    VASYNC(PBSetCatalogInfoAsync, pb);
    memset(&catalog, 0, sizeof(catalog));
    FSGetCatalogInfo(&b, kFSCatInfoFinderInfo, &catalog, NULL, NULL, NULL);
    printf("  type %08x\n", (unsigned)((FileInfo *)catalog.finderInfo)->fileType);
    FSVolumeInfoParam volume;
    FSVolumeInfo about;
    memset(&volume, 0, sizeof(volume));
    volume.ioVRefNum = -100;
    volume.whichInfo = kFSVolInfoSizes;
    volume.volumeInfo = &about;
    VASYNC(PBGetVolumeInfoAsync, volume);
    printf("  room %d\n", about.totalBytes > about.freeBytes);
    memset(&pb, 0, sizeof(pb));
    pb.ref = &c;
    VASYNC(PBDeleteObjectAsync, pb);
    pb.ref = &a;
    SYNC(PBDeleteObjectSync, pb);
    SYNC(PBDeleteObjectSync, pb);
    pb.ref = &b;
    SYNC(PBUnlinkObjectSync, pb);
    VASYNC(PBUnlinkObjectAsync, pb);
}

static void high_level(void)
{
    SInt32 made_folder = 0;
    FSIORefNum ref = 0, again = 0;
    FInfo info = {'abcd', 'efgh', 0, {0, 0}, 0};
    printf("DirCreate %d", DirCreate(-100, folder, "\4deep", &made_folder));
    SInt32 same_folder = 77;
    printf(" new %d again %d", made_folder != 0 && made_folder != folder, DirCreate(-100, folder, "\4deep", &same_folder));
    printf("\n");
    printf("HCreate %d again %d\n", HCreate(-100, folder, "\3hic", 'ttxt', 'TEXT'), HCreate(-100, folder, "\3hic", 'ttxt', 'TEXT'));
    printf("HOpen %d", HOpen(-100, folder, "\3hic", fsRdWrPerm, &ref));
    printf(" twice %d", HOpenDF(-100, folder, "\3hic", fsRdWrPerm, &again));
    FSClose(ref);
    printf(" after closing %d", HOpenDF(-100, folder, "\3hic", fsRdPerm, &ref));
    FSClose(ref);
    printf(" resource %d missing %d\n", HOpenRF(-100, folder, "\3hic", fsRdPerm, &ref), HOpen(-100, folder, "\4none", fsRdPerm, &again));
    FSClose(ref);
    printf("HSetFInfo %d", HSetFInfo(-100, folder, "\3hic", &info));
    memset(&info, 0, sizeof(info));
    printf(" get %d", HGetFInfo(-100, folder, "\3hic", &info));
    printf(" %08x lock %d", (unsigned)info.fdType, HSetFLock(-100, folder, "\3hic"));
    printf(" delete %d", HDelete(-100, folder, "\3hic"));
    printf(" unlock %d", HRstFLock(-100, folder, "\3hic"));
    printf(" rename %d", HRename(-100, folder, "\3hic", "\4haec"));
    printf(" delete %d again %d\n", HDelete(-100, folder, "\4haec"), HDelete(-100, folder, "\4haec"));
    FSSpec one, two, into;
    FSMakeFSSpec(-100, folder, "\3one", &one);
    FSMakeFSSpec(-100, folder, "\3two", &two);
    FSMakeFSSpec(-100, folder, "\4deep", &into);
    printf("FSpExchangeFiles %d FSpCatMove %d", FSpExchangeFiles(&one, &two), FSpCatMove(&one, &into));
    one.parID = made_folder;
    FSRef ref_one;
    printf(" found %d", FSpMakeFSRef(&one, &ref_one));
    one.parID = folder;
    printf(" still there %d\n", FSpMakeFSRef(&one, &ref_one));
}

int main(void)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/blocks", getenv("TMPDIR"));
    mkdir(path, 0755);
    FSPathMakeRef((const UInt8 *)path, &parent, NULL);
    folder = id_of(&parent);
    classic();
    modern();
    high_level();
    return 0;
}
