// sdk: 10.6
// The remaining FSSpec-era File Manager calls (Files.h). Expected results come from
// Inside Macintosh: Files (GetVRefNum, FlushVol, UnmountVol, CatMove, PBHGetVol/PBHSetVol,
// PBCatSearch, file ID references, PBHOpenDeny, PBLockRange "does nothing if the file is
// not located on a remote server volume", PBHGetDirAccess and the access-rights bytes,
// PBHMapID/PBHMapName, PBHGetVolParms and its attribute bits), Inside Macintosh: More
// Macintosh Toolbox chapter 9 "Desktop Manager" (PBDTGetPath, comments of at most 200
// bytes, afpItemNotFound, APPL and icon entries), and the MacOSX10.6.sdk Files.h comments
// (PBGetXCatInfo, PBHMoveRename, PBGetUGEntry, PBHGetLogInInfo, PBShare, PBUnshare and
// the foreign privilege calls "were never implemented on OS X"). Choices the documents
// leave open are recorded in docs/specs/file-manager.md, Phase 2. Files are made only
// under $TMPDIR.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wpointer-sign"
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pwd.h>

static volatile int completions;

static void wait_for(int count)
{
    for (int k = 0; completions < count && k < 5000; ++k) usleep(1000);
}

static void completion(ParmBlkPtr pb)
{
    (void)pb;
    ++completions;
}

static void pstr(Str255 out, const char *text)
{
    size_t n = strlen(text);
    out[0] = (unsigned char)n;
    memcpy(out + 1, text, n);
}

static void show_name(const char *label, ConstStr255Param name)
{
    printf("%s %.*s\n", label, name[0], (const char *)name + 1);
}

/* The disk of these files is shown as the startup disk, so that the answers are the same wherever the temporary folder is. */
static int shown(short volume, short of_files) { return volume == of_files ? -100 : volume; }

static long directory_id(const char *path)
{
    FSRef ref;
    FSCatalogInfo info;
    if (FSPathMakeRef((const UInt8 *)path, &ref, NULL)) return 0;
    if (FSGetCatalogInfo(&ref, kFSCatInfoNodeID, &info, NULL, NULL, NULL)) return 0;
    return (long)info.nodeID;
}

int main(void)
{
    const char *tmp = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    char base[1024], sub[1024], path[1024];
    snprintf(base, sizeof(base), "%s/cc-files", tmp);
    snprintf(sub, sizeof(sub), "%s/cc-files/inner", tmp);
    mkdir(base, 0755);
    mkdir(sub, 0755);
    long dir = directory_id(base), inner = directory_id(sub);
    printf("directories %d %d\n", dir >= 16, inner >= 16);

    Str255 name;
    FSSpec spec;
    pstr(name, "data.bin");
    FSMakeFSSpec(-100, dir, name, &spec);
    FSpDelete(&spec);
    printf("create %d\n", FSpCreate(&spec, 'S32c', 'BINA', smSystemScript));
    short ref = 0;
    printf("open %d\n", FSpOpenDF(&spec, fsRdWrPerm, &ref));

    FSVolumeRefNum vref = 0;
    OSErr err = GetVRefNum(ref, &vref);
    printf("get vrefnum %d %d\n", err, shown(vref, spec.vRefNum));
    printf("get vrefnum of a closed file %d\n", GetVRefNum(31000, &vref));
    SInt32 count = 1000;
    err = AllocContig(ref, &count);
    printf("alloc contig %d at least asked %d\n", err, count >= 1000);
    ParamBlockRec io;
    memset(&io, 0, sizeof(io));
    io.ioParam.ioRefNum = ref;
    io.ioParam.ioReqCount = 2000;
    io.ioParam.ioCompletion = (IOCompletionUPP)completion;
    err = PBAllocContigAsync(&io);
    wait_for(1);
    printf("pb alloc contig async %d %d at least asked %d, completions %d\n", err, io.ioParam.ioResult,
           io.ioParam.ioActCount >= 2000, completions);

    memset(&io, 0, sizeof(io));
    io.ioParam.ioRefNum = ref;
    io.ioParam.ioReqCount = 10;
    io.ioParam.ioPosMode = fsFromStart;
    io.ioParam.ioPosOffset = 0;
    printf("lock range %d\n", PBLockRangeSync(&io));
    printf("lock it again %d\n", PBLockRangeSync(&io));
    printf("unlock range %d\n", PBUnlockRangeSync(&io));
    io.ioParam.ioReqCount = -5;
    printf("lock a negative count %d\n", PBLockRangeSync(&io));
    io.ioParam.ioRefNum = 31000;
    io.ioParam.ioReqCount = 10;
    printf("lock a closed file %d\n", PBLockRangeSync(&io));
    FSClose(ref);

    printf("flush vol %d %d %d\n", FlushVol(NULL, 0), FlushVol(NULL, -100), FlushVol(NULL, -7));
    memset(&io, 0, sizeof(io));
    io.volumeParam.ioVRefNum = -100;
    printf("pb flush vol %d\n", PBFlushVolSync(&io));
    printf("unmount the startup volume %d, another %d\n", UnmountVol(NULL, -100), UnmountVol(NULL, -7));
    memset(&io, 0, sizeof(io));
    io.volumeParam.ioVRefNum = -100;
    printf("pb unmount the startup volume %d\n", PBUnmountVol(&io));

    WDPBRec wd;
    Str255 volume;
    memset(&wd, 0, sizeof(wd));
    wd.ioNamePtr = volume;
    err = PBHGetVolSync(&wd);
    short hv = 0;
    long hdir = 0;
    HGetVol(NULL, &hv, &hdir);
    printf("pb hget vol %d vref %d wdvref %d dir matches hgetvol %d proc %d name length %d\n", err, shown(wd.ioVRefNum, hv),
           shown(wd.ioWDVRefNum, hv), wd.ioWDDirID == hdir, (int)wd.ioWDProcID, volume[0] > 0);
    memset(&wd, 0, sizeof(wd));
    wd.ioVRefNum = -100;
    wd.ioWDDirID = inner;
    wd.ioCompletion = (IOCompletionUPP)completion;
    completions = 0;
    err = PBHSetVolAsync(&wd);
    wait_for(1);
    HGetVol(NULL, &hv, &hdir);
    printf("pb hset vol %d, default dir is inner %d, completions %d\n", err, hdir == inner, completions);
    memset(&wd, 0, sizeof(wd));
    wd.ioVRefNum = -100;
    wd.ioWDDirID = 0x7ffffff0;
    printf("pb hset vol to a missing dir %d\n", PBHSetVolSync(&wd));
    HSetVol(NULL, -100, dir);

    pstr(name, "moved.txt");
    FSMakeFSSpec(-100, dir, name, &spec);
    FSpCreate(&spec, 'S32c', 'TEXT', smSystemScript);
    printf("cat move %d\n", CatMove(-100, dir, name, inner, NULL));
    FSSpec moved;
    printf("moved file is in inner %d\n", FSMakeFSSpec(-100, inner, name, &moved));
    Str255 inner_name;
    pstr(inner_name, "inner");
    printf("cat move back %d\n", CatMove(-100, inner, name, dir, NULL));
    printf("cat move by parent and name %d\n", CatMove(-100, dir, name, dir, inner_name));
    printf("moved file is in inner %d\n", FSMakeFSSpec(-100, inner, name, &moved));
    CatMove(-100, inner, name, dir, NULL);
    printf("cat move into itself %d\n", CatMove(-100, dir, inner_name, inner, NULL));

    HParamBlockRec h;
    pstr(name, "data.bin");
    memset(&h, 0, sizeof(h));
    h.fidParam.ioNamePtr = name;
    h.fidParam.ioVRefNum = -100;
    h.fidParam.ioSrcDirID = dir;
    err = PBCreateFileIDRefSync(&h);
    long file_id = h.fidParam.ioFileID;
    snprintf(path, sizeof(path), "%s/data.bin", base);
    long node = directory_id(path);
    printf("create file id ref %d, id is the node id %d\n", err, file_id == node);
    Str255 resolved;
    memset(&h, 0, sizeof(h));
    resolved[0] = 0;
    h.fidParam.ioNamePtr = resolved;
    h.fidParam.ioVRefNum = -100;
    h.fidParam.ioFileID = file_id;
    err = PBResolveFileIDRefSync(&h);
    printf("resolve %d parent ok %d ", err, h.fidParam.ioSrcDirID == dir);
    show_name("name", resolved);
    memset(&h, 0, sizeof(h));
    h.fidParam.ioNamePtr = name;
    h.fidParam.ioVRefNum = -100;
    h.fidParam.ioSrcDirID = dir;
    h.fidParam.ioFileID = file_id;
    printf("delete file id ref %d\n", PBDeleteFileIDRefSync(&h));
    memset(&h, 0, sizeof(h));
    h.fidParam.ioVRefNum = -100;
    h.fidParam.ioFileID = file_id;
    printf("still resolves %d\n", PBResolveFileIDRefSync(&h));
    h.fidParam.ioFileID = inner;
    printf("resolve a directory %d\n", PBResolveFileIDRefSync(&h));
    h.fidParam.ioFileID = 0x7ffffff0;
    printf("resolve an unknown id %d\n", PBResolveFileIDRefSync(&h));

    memset(&h, 0, sizeof(h));
    h.accessParam.ioNamePtr = name;
    h.accessParam.ioVRefNum = -100;
    h.accessParam.ioDirID = dir;
    h.accessParam.ioDenyModes = 0x0003;
    err = PBHOpenDenySync(&h);
    short deny_ref = h.accessParam.ioRefNum;
    printf("open deny shared read write %d refnum %d\n", err, deny_ref != 0);
    if (!err) {
        long bytes = 4;
        printf("write through it %d\n", FSWrite(deny_ref, &bytes, "abcd"));
        FSClose(deny_ref);
    }
    h.accessParam.ioDenyModes = 0x0001;
    h.accessParam.ioRefNum = 0;
    err = PBHOpenRFDenySync(&h);
    printf("open resource fork deny read only %d\n", err);
    if (!err) {
        long bytes = 1;
        printf("write to a read-only fork %d\n", FSWrite(h.accessParam.ioRefNum, &bytes, "x"));
        FSClose(h.accessParam.ioRefNum);
    }

    chmod(sub, 0750);
    memset(&h, 0, sizeof(h));
    h.accessParam.ioVRefNum = -100;
    h.accessParam.ioDirID = inner;
    err = PBHGetDirAccessSync(&h);
    printf("dir access %d owner is me %d group ok %d access 0x%08x\n", err, h.accessParam.ioACOwnerID == (SInt32)getuid(),
           h.accessParam.ioACGroupID >= 0, (unsigned)h.accessParam.ioACAccess);
    h.accessParam.ioACAccess = (h.accessParam.ioACAccess & 0xffffff00u) | 0x07;
    h.accessParam.ioACAccess = (h.accessParam.ioACAccess & 0xffff00ffu) | 0x0700;
    err = PBHSetDirAccessSync(&h);
    struct stat st;
    stat(sub, &st);
    printf("set dir access %d mode %o\n", err, (unsigned)(st.st_mode & 0777));

    Str31 user;
    memset(&h, 0, sizeof(h));
    h.objParam.ioObjType = 1;
    h.objParam.ioObjID = (SInt32)getuid();
    h.objParam.ioObjNamePtr = user;
    err = PBHMapIDSync(&h);
    struct passwd *pw = getpwuid(getuid());
    printf("map id %d matches the user name %d\n", err,
           !err && pw && user[0] == strlen(pw->pw_name) && !memcmp(user + 1, pw->pw_name, user[0]));
    h.objParam.ioObjType = 3;
    h.objParam.ioObjID = -1;
    err = PBHMapNameSync(&h);
    printf("map name back %d %d\n", err, h.objParam.ioObjID == (SInt32)getuid());
    h.objParam.ioObjType = 1;
    h.objParam.ioObjID = 0x7ffffff0;
    printf("map an unknown id %d\n", PBHMapIDSync(&h));

    GetVolParmsInfoBuffer parms;
    memset(&parms, 0, sizeof(parms));
    memset(&h, 0, sizeof(h));
    h.ioParam.ioVRefNum = -100;
    h.ioParam.ioBuffer = (Ptr)&parms;
    h.ioParam.ioReqCount = sizeof(parms);
    err = PBHGetVolParmsSync(&h);
    printf("vol parms %d version %d count ok %d\n", err, parms.vMVersion, h.ioParam.ioActCount == sizeof(parms));
    SInt32 a = parms.vMAttrib;
    printf("attributes: file ids %d desktop %d open deny %d catsearch %d copyfile %d moverename %d extfs %d nominifndr %d\n",
           (int)((a >> bHasFileIDs) & 1), (int)((a >> bHasDesktopMgr) & 1), (int)((a >> bHasOpenDeny) & 1), (int)((a >> bHasCatSearch) & 1),
           (int)((a >> bHasCopyFile) & 1), (int)((a >> bHasMoveRename) & 1), (int)((a >> bHasExtFSVol) & 1), (int)((a >> bNoMiniFndr) & 1));
    SInt32 x = parms.vMExtendedAttributes;
    printf("extended: hfs plus apis %d long names %d symlinks %d exchange %d, server 0x%x\n", (int)((x >> bSupportsHFSPlusAPIs) & 1),
           (int)((x >> bSupportsLongNames) & 1), (int)((x >> bSupportsSymbolicLinks) & 1), (int)((x >> bSupportsFSExchangeObjects) & 1),
           (unsigned)parms.vMServerAdr);
    memset(&parms, 0, sizeof(parms));
    h.ioParam.ioReqCount = 6;
    h.ioParam.ioCompletion = (IOCompletionUPP)completion;
    completions = 0;
    err = PBHGetVolParmsAsync(&h);
    wait_for(1);
    printf("short vol parms async %d count %d version %d, completions %d\n", err, (int)h.ioParam.ioActCount,
           parms.vMVersion, completions);
    h.ioParam.ioVRefNum = -7;
    printf("vol parms of another volume %d\n", PBHGetVolParmsSync(&h));

    CSParam cs;
    FSSpec matches[4];
    CInfoPBRec spec1, spec2;
    memset(&cs, 0, sizeof(cs));
    memset(&spec1, 0, sizeof(spec1));
    memset(&spec2, 0, sizeof(spec2));
    spec1.hFileInfo.ioNamePtr = name;
    cs.ioVRefNum = -100;
    cs.ioMatchPtr = matches;
    cs.ioReqMatchCount = 4;
    cs.ioSearchBits = fsSBFullName;
    cs.ioSearchInfo1 = &spec1;
    cs.ioSearchInfo2 = &spec2;
    cs.ioActMatchCount = 9;
    err = PBCatSearchSync(&cs);
    printf("cat search %d matches %d\n", err, (int)cs.ioActMatchCount);

    XCInfoPBRec xc;
    Str63 short_name;
    memset(&xc, 0, sizeof(xc));
    xc.ioNamePtr = name;
    xc.ioVRefNum = -100;
    xc.ioDirID = dir;
    xc.ioShortNamePtr = short_name;
    printf("never implemented on OS X: xcatinfo %d", PBGetXCatInfoSync(&xc));
    memset(&h, 0, sizeof(h));
    h.copyParam.ioNamePtr = name;
    h.copyParam.ioVRefNum = -100;
    h.copyParam.ioDirID = dir;
    h.copyParam.ioNewDirID = inner;
    printf(" moverename %d", PBHMoveRenameSync(&h));
    printf(" copyfile %d", PBHCopyFileSync(&h));
    memset(&h, 0, sizeof(h));
    h.objParam.ioObjNamePtr = user;
    printf(" ugentry %d", PBGetUGEntrySync(&h));
    h.objParam.ioVRefNum = -100;
    printf(" logininfo %d", PBHGetLogInInfoSync(&h));
    memset(&h, 0, sizeof(h));
    h.fileParam.ioVRefNum = -100;
    h.fileParam.ioDirID = inner;
    printf(" share %d unshare %d", PBShareSync(&h), PBUnshareSync(&h));
    printf(" foreign privs %d %d\n", PBGetForeignPrivsSync(&h), PBSetForeignPrivsSync(&h));

    short mount_size = 0;
    memset(&io, 0, sizeof(io));
    io.ioParam.ioVRefNum = -100;
    io.ioParam.ioBuffer = (Ptr)&mount_size;
    printf("volume mount info size %d, info %d, mount %d\n", PBGetVolMountInfoSize(&io), PBGetVolMountInfo(&io),
           PBVolumeMount(&io));
    memset(&h, 0, sizeof(h));
    h.volumeParam.ioVRefNum = -100;
    printf("set volume info %d\n", PBSetVInfoSync(&h));

    DTPBRec dt;
    memset(&dt, 0, sizeof(dt));
    dt.ioVRefNum = -100;
    err = PBDTGetPath(&dt);
    short dtref = dt.ioDTRefNum;
    printf("desktop path %d refnum set %d\n", err, dtref != 0);
    memset(&dt, 0, sizeof(dt));
    dt.ioVRefNum = -100;
    err = PBDTOpenInform(&dt);
    printf("open inform %d same refnum %d\n", err, dt.ioDTRefNum == dtref);

    pstr(name, "data.bin");
    memset(&dt, 0, sizeof(dt));
    dt.ioDTRefNum = dtref;
    dt.ioNamePtr = name;
    dt.ioDirID = dir;
    printf("no comment yet %d\n", PBDTGetCommentSync(&dt));
    char long_comment[300];
    memset(long_comment, 'c', sizeof(long_comment));
    memcpy(long_comment, "A comment", 9);
    dt.ioDTBuffer = long_comment;
    dt.ioDTReqCount = sizeof(long_comment);
    printf("set comment %d\n", PBDTSetCommentSync(&dt));
    char back[300];
    memset(back, 0, sizeof(back));
    dt.ioDTBuffer = back;
    dt.ioDTReqCount = sizeof(back);
    err = PBDTGetCommentSync(&dt);
    printf("get comment %d length %d starts %.9s\n", err, (int)dt.ioDTActCount, back);
    OSErr removed = PBDTRemoveCommentSync(&dt);
    OSErr then = PBDTGetCommentSync(&dt);
    printf("remove comment %d, then get %d, remove again %d\n", removed, then, PBDTRemoveCommentSync(&dt));

    pstr(name, "Fake App");
    FSMakeFSSpec(-100, dir, name, &spec);
    FSpCreate(&spec, 'S32a', 'APPL', smSystemScript);
    memset(&dt, 0, sizeof(dt));
    dt.ioDTRefNum = dtref;
    dt.ioNamePtr = name;
    dt.ioDirID = dir;
    dt.ioFileCreator = 'S32a';
    printf("add appl %d\n", PBDTAddAPPLSync(&dt));
    Str255 app_name;
    memset(&dt, 0, sizeof(dt));
    app_name[0] = 0;
    dt.ioDTRefNum = dtref;
    dt.ioNamePtr = app_name;
    dt.ioIndex = 0;
    dt.ioFileCreator = 'S32a';
    err = PBDTGetAPPLSync(&dt);
    printf("get appl %d parent ok %d ", err, dt.ioAPPLParID == dir);
    show_name("name", app_name);
    dt.ioIndex = 2;
    printf("second appl %d\n", PBDTGetAPPLSync(&dt));
    memset(&dt, 0, sizeof(dt));
    dt.ioDTRefNum = dtref;
    dt.ioNamePtr = name;
    dt.ioDirID = dir;
    dt.ioFileCreator = 'S32a';
    removed = PBDTRemoveAPPLSync(&dt);
    printf("remove appl %d, again %d\n", removed, PBDTRemoveAPPLSync(&dt));
    memset(&dt, 0, sizeof(dt));
    dt.ioDTRefNum = dtref;
    dt.ioNamePtr = app_name;
    dt.ioFileCreator = 'S32a';
    printf("get removed appl %d\n", PBDTGetAPPLSync(&dt));

    unsigned char icon[256], icon_back[256];
    for (int k = 0; k < 256; ++k) icon[k] = (unsigned char)k;
    memset(&dt, 0, sizeof(dt));
    dt.ioDTRefNum = dtref;
    dt.ioDTBuffer = (Ptr)icon;
    dt.ioDTReqCount = 256;
    dt.ioIconType = kLargeIcon;
    dt.ioFileCreator = 'S32a';
    dt.ioFileType = 'S32d';
    printf("add icon %d\n", PBDTAddIconSync(&dt));
    memset(icon_back, 0, sizeof(icon_back));
    dt.ioDTBuffer = (Ptr)icon_back;
    dt.ioDTActCount = 0;
    err = PBDTGetIconSync(&dt);
    printf("get icon %d count %d same %d\n", err, (int)dt.ioDTActCount, !memcmp(icon, icon_back, 256));
    memset(&dt, 0, sizeof(dt));
    dt.ioDTRefNum = dtref;
    dt.ioIndex = 1;
    dt.ioFileCreator = 'S32a';
    err = PBDTGetIconInfoSync(&dt);
    printf("icon info 1: %d type %d file type ok %d size %d\n", err, dt.ioIconType, dt.ioFileType == 'S32d',
           (int)dt.ioDTActCount);
    dt.ioIndex = 2;
    printf("icon info 2: %d\n", PBDTGetIconInfoSync(&dt));
    memset(&dt, 0, sizeof(dt));
    dt.ioDTRefNum = dtref;
    dt.ioIconType = kSmallIcon;
    dt.ioFileCreator = 'S32a';
    dt.ioFileType = 'S32d';
    dt.ioDTBuffer = (Ptr)icon_back;
    dt.ioDTReqCount = 64;
    printf("missing icon %d\n", PBDTGetIconSync(&dt));
    memset(&dt, 0, sizeof(dt));
    dt.ioDTRefNum = dtref;
    OSErr flushed = PBDTFlushSync(&dt);
    OSErr reset = PBDTResetSync(&dt);
    dt.ioIndex = 1;
    dt.ioFileCreator = 'S32a';
    printf("flush %d reset %d, icon after reset %d\n", flushed, reset, PBDTGetIconInfoSync(&dt));
    memset(&dt, 0, sizeof(dt));
    dt.ioDTRefNum = dtref;
    err = PBDTGetInfoSync(&dt);
    printf("dt info %d vref %d\n", err, dt.ioVRefNum);
    memset(&dt, 0, sizeof(dt));
    dt.ioDTRefNum = dtref;
    printf("close down %d\n", PBDTCloseDown(&dt));
    memset(&dt, 0, sizeof(dt));
    dt.ioVRefNum = -100;
    printf("delete the startup volume's database %d\n", PBDTDeleteSync(&dt));
    dt.ioVRefNum = -7;
    err = PBDTGetPath(&dt);
    printf("desktop path of another volume %d refnum %d\n", err, dt.ioDTRefNum);

    memset(&io, 0, sizeof(io));
    io.ioParam.ioResult = noErr;
    printf("wait for a finished request %d\n", PBWaitIOComplete(&io, kDurationForever));
    return 0;
}
