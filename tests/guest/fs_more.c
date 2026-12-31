// sdk: 10.6
// The FSRef parameter-block calls, forks, object moves and replacement, catalog search,
// volume queries, folder checks, file notifications and Launch Services on FSRefs. Lines
// not marked "doc" are what the host's own File Manager and Launch Services return for the
// same calls run natively (clang -arch arm64). Lines marked "doc" differ on the host's APFS
// volume (no exchange, no range locks, no catalog search, forks created without
// errFSForkExists) or depend on the one-volume model of docs/specs/file-manager.md
// (vRefNum -100, the scratch $HOME, no mount information); their values come from Files.h,
// Folders.h, MacErrors.h, the File Manager Reference and the choices recorded in
// docs/bridges/apple-events-ats-carbon.md. Everything happens in a scratch folder under
// $TMPDIR and $HOME; nothing is opened, mounted, ejected or moved to the Trash.
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if __LP64__
OSStatus LSInit(UInt32);
OSStatus LSTerm(void);
enum { kLSInitializeDefaults = 1 };
#endif

static void uni(const char *s, UniChar *out, UniCharCount *n)
{
    *n = (UniCharCount)strlen(s);
    for (UniCharCount k = 0; k < *n; ++k) out[k] = (unsigned char)s[k];
}

static void write_file(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    fputs(text, f);
    fclose(f);
}

static void read_file(const char *path, char *out, size_t size)
{
    memset(out, 0, size);
    FILE *f = fopen(path, "rb");
    if (!f) {
        strcpy(out, "(none)");
        return;
    }
    fread(out, 1, size - 1, f);
    fclose(f);
}

static const char *base(const FSRef *ref)
{
    static char path[1024];
    if (FSRefMakePath(ref, (UInt8 *)path, sizeof(path))) return "(bad)";
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int notified;

static void on_change(FNMessage message, OptionBits flags, void *refcon, FNSubscriptionRef subscription)
{
    if (message == kFNDirectoryModifiedMessage) ++notified;
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    char root[1024], path[1024], text[64];
    snprintf(root, sizeof(root), "%s/fs_more_test", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    snprintf(path, sizeof(path), "rm -rf '%s'", root);
    system(path);
    mkdir(root, 0755);
    FSRef dir, file, sub, other, ref;
    FSPathMakeRef((const UInt8 *)root, &dir, NULL);

    FSRefParam pb;
    memset(&pb, 0, sizeof(pb));
    UniChar name[64];
    UniCharCount n;
    uni("a.txt", name, &n);
    pb.ref = &dir;
    pb.nameLength = n;
    pb.name = name;
    pb.newRef = &file;
    printf("pb create file %d result %d\n", (int)PBCreateFileUnicodeSync(&pb), (int)pb.ioResult);
    uni("sub", name, &n);
    pb.nameLength = n;
    pb.newRef = &sub;
    pb.ioDirID = 0;
    printf("pb create directory %d dir id set %d\n", (int)PBCreateDirectoryUnicodeSync(&pb), pb.ioDirID > 2);
    FSCatalogInfo info;
    memset(&pb, 0, sizeof(pb));
    pb.ref = &sub;
    pb.whichInfo = kFSCatInfoNodeFlags | kFSCatInfoNodeID;
    pb.catInfo = &info;
    PBGetCatalogInfoSync(&pb);
    UInt32 sub_id = info.nodeID;
    printf("pb catalog directory %d\n", (info.nodeFlags & kFSNodeIsDirectoryMask) != 0);
    FileInfo *fi = (FileInfo *)info.finderInfo;
    memset(&info, 0, sizeof(info));
    fi->fileType = 'TEXT';
    fi->fileCreator = 'ttxt';
    pb.ref = &file;
    pb.whichInfo = kFSCatInfoFinderInfo;
    printf("pb set catalog %d", (int)PBSetCatalogInfoSync(&pb));
    memset(&info, 0, sizeof(info));
    PBGetCatalogInfoSync(&pb);
    printf(" type ok %d\n", fi->fileType == 'TEXT' && fi->fileCreator == 'ttxt');
    memset(&pb, 0, sizeof(pb));
    uni("a.txt", name, &n);
    pb.ref = &dir;
    pb.nameLength = n;
    pb.name = name;
    pb.newRef = &ref;
    PBMakeFSRefUnicodeSync(&pb);
    pb.ref = &ref;
    pb.parentRef = &file;
    printf("pb compare same %d", (int)PBCompareFSRefsSync(&pb));
    pb.parentRef = &dir;
    printf(" different %d\n", (int)PBCompareFSRefsSync(&pb));

    HFSUniStr255 rsrc, fork_name;
    FSGetResourceForkName(&rsrc);
    printf("create resource fork %d", (int)FSCreateFork(&file, rsrc.length, rsrc.unicode));
    printf(" again %d", (int)FSCreateFork(&file, rsrc.length, rsrc.unicode));
    printf(" data %d", (int)FSCreateFork(&file, 0, NULL));
    printf(" bad %d\n", (int)FSCreateFork(&file, 3, (UniChar[]){'x', 'y', 'z'}));
    FSIORefNum rref = 0;
    FSOpenFork(&file, rsrc.length, rsrc.unicode, fsRdWrPerm, &rref);
    ByteCount rwrote = 0;
    FSWriteFork(rref, fsFromStart, 0, 4, "rsrc", &rwrote);
    FSCloseFork(rref);
    printf("resource fork written %d\n", (int)rwrote);
    CatPositionRec it = {0};
    SInt64 size = -1;
    UInt64 physical = 0;
    OSErr e1 = FSIterateForks(&file, &it, &fork_name, &size, &physical);
    int first_data = fork_name.length == 0;
    OSErr e2 = FSIterateForks(&file, &it, &fork_name, &size, &physical);
    int second_rsrc = fork_name.length == 13;
    OSErr e3 = FSIterateForks(&file, &it, &fork_name, &size, &physical);
    printf("iterate forks %d data %d %d resource %d end %d\n", e1, first_data, e2, second_rsrc, e3);
    FSForkIOParam fpb;
    memset(&fpb, 0, sizeof(fpb));
    fpb.ref = &file;
    fpb.outForkName = &fork_name;
    int forks = 0;
    while (PBIterateForksSync(&fpb) == noErr && forks < 5) ++forks;
    printf("pb iterate forks %d end %d\n", forks, (int)fpb.ioResult);
    printf("doc delete resource fork %d again %d bad name %d\n", (int)FSDeleteFork(&file, rsrc.length, rsrc.unicode),
           (int)FSDeleteFork(&file, rsrc.length, rsrc.unicode), (int)FSDeleteFork(&file, 3, (UniChar[]){'x', 'y', 'z'}));

    FSIORefNum refnum = 0;
    uni("b.dat", name, &n);
    printf("doc create and open %d", (int)FSCreateFileAndOpenForkUnicode(&dir, n, name, kFSCatInfoNone, NULL, 0, NULL,
                                                                     fsRdWrPerm, &refnum, &other));
    ByteCount wrote = 0;
    FSWriteFork(refnum, fsFromStart, 0, 10, "0123456789", &wrote);
    UInt64 got = 0;
    printf(" allocate %d %d", (int)FSAllocateFork(refnum, kFSAllocDefaultFlags, fsFromLEOF, 0, 4096, &got), got == 4096);
    UInt64 start = 99;
    printf(" lock %d %d unlock %d\n", (int)FSLockRange(refnum, fsFromStart, 2, 4, &start), (int)start,
           (int)FSUnlockRange(refnum, fsFromStart, 2, 4, &start));
    FSForkInfo forkinfo;
    FSRef forkref;
    FSIORefNum actual = 0;
    printf("fork info %d", (int)FSGetForkCBInfo(refnum, 0, NULL, &actual, &forkinfo, &forkref, &fork_name));
    FSCatalogInfo at; /* the disk of these files is shown as the startup disk, wherever the temporary folder is */
    FSGetCatalogInfo(&dir, kFSCatInfoVolume, &at, NULL, NULL, NULL);
    printf(" same %d eof %d position %d volume %d name %s\n", actual == refnum, (int)forkinfo.logicalEOF,
           (int)forkinfo.currentPosition, forkinfo.volume == at.volume ? -100 : forkinfo.volume, base(&forkref));
    short index = 0;
    int listed = 0;
    while (FSGetForkCBInfo(0, 0, &index, &actual, NULL, NULL, NULL) == noErr && listed < 100) listed += actual == refnum;
    printf("fork info iterate found %d\n", listed);
    memset(&fpb, 0, sizeof(fpb));
    fpb.forkRefNum = refnum;
    PBGetForkSizeSync(&fpb);
    printf("pb fork size %d", (int)fpb.positionOffset);
    fpb.positionMode = fsFromStart;
    fpb.positionOffset = 4;
    PBSetForkSizeSync(&fpb);
    PBGetForkSizeSync(&fpb);
    printf(" %d", (int)fpb.positionOffset);
    fpb.positionMode = fsFromStart;
    fpb.positionOffset = 2;
    PBSetForkPositionSync(&fpb);
    fpb.positionOffset = 0;
    PBGetForkPositionSync(&fpb);
    printf(" position %d flush %d\n", (int)fpb.positionOffset, (int)PBFlushForkSync(&fpb));
    FSCloseFork(refnum);

    printf("move %d", (int)FSMoveObject(&other, &sub, &ref));
    printf(" name %s into itself %d not folder %d", base(&ref), (int)FSMoveObject(&sub, &sub, NULL),
           (int)FSMoveObject(&file, &ref, NULL));
    FSRef again;
    snprintf(path, sizeof(path), "%s/b.dat", root);
    write_file(path, "x");
    FSPathMakeRef((const UInt8 *)path, &again, NULL);
    printf(" duplicate %d\n", (int)FSMoveObject(&again, &sub, NULL));
    snprintf(path, sizeof(path), "%s/a.txt", root);
    write_file(path, "alpha");
    snprintf(path, sizeof(path), "%s/b.dat", root);
    write_file(path, "beta");
    printf("doc exchange %d", (int)FSExchangeObjects(&file, &again));
    snprintf(path, sizeof(path), "%s/a.txt", root);
    read_file(path, text, sizeof(text));
    printf(" a %s", text);
    snprintf(path, sizeof(path), "%s/b.dat", root);
    read_file(path, text, sizeof(text));
    printf(" b %s\n", text);

    snprintf(path, sizeof(path), "%s/a.txt", root);
    write_file(path, "alpha");
    snprintf(path, sizeof(path), "%s/b.dat", root);
    write_file(path, "beta");
    FSRef tempdir, result;
    printf("doc temporary directory %d %s\n", (int)FSGetTemporaryDirectoryForReplaceObject(&file, &tempdir, 0), base(&tempdir));
    printf("replace %d", (int)FSReplaceObject(&file, &again, NULL, NULL, NULL, 0, &result));
    snprintf(path, sizeof(path), "%s/a.txt", root);
    read_file(path, text, sizeof(text));
    snprintf(path, sizeof(path), "%s/b.dat", root);
    printf(" result %s content %s replacement gone %d\n", base(&result), text, access(path, F_OK) != 0);
    write_file(path, "gamma");
    FSPathMakeRef((const UInt8 *)path, &again, NULL);
    FSPathMakeRef((const UInt8 *)root, &dir, NULL);
    printf("replace with backup %d", (int)FSReplaceObject(&result, &again, CFSTR("c.txt"), CFSTR("a backup"), &dir,
                                                          kFSReplaceObjectSaveOriginalAsABackup, &result));
    snprintf(path, sizeof(path), "%s/a backup", root);
    read_file(path, text, sizeof(text));
    printf(" result %s backup %s\n", base(&result), text);

    snprintf(path, sizeof(path), "%s/link", root);
    symlink("c.txt", path);
    Boolean is_dir = 9;
    printf("path follow %d", (int)FSPathMakeRefWithOptions((const UInt8 *)path, 0, &ref, &is_dir));
    printf(" %s nofollow %d", base(&ref), (int)FSPathMakeRefWithOptions((const UInt8 *)path,
                                                                     kFSPathMakeRefDoNotFollowLeafSymlink, &ref, &is_dir));
    printf(" %s dir %d\n", base(&ref), is_dir);
    printf("unlink %d valid after %d\n", (int)FSUnlinkObject(&ref), FSIsFSRefValid(&ref));
    printf("resolve node %d", (int)FSResolveNodeID(-100, sub_id, &ref));
    printf(" %s bad %d\n", base(&ref), (int)FSResolveNodeID(-100, 0x7ffffff0, &ref));

    ItemCount found = 0;
#if !__LP64__
    FSIterator iterator = NULL;
    FSOpenIterator(&dir, kFSIterateSubtree, &iterator);
    FSSearchParams params;
    memset(&params, 0, sizeof(params));
    uni("a", name, &n);
    params.searchBits = fsSBPartialName;
    params.searchNameLength = n;
    params.searchName = name;
    FSRef hits[8];
    Boolean changed = 9;
    OSErr se = FSCatalogSearch(iterator, &params, 8, &found, &changed, kFSCatInfoNone, NULL, hits, NULL, NULL);
    printf("doc catalog search %d found %d changed %d\n", (int)se, (int)found, changed);
    FSCloseIterator(iterator);
#endif

    HFSUniStr255 hfs;
    printf("hfs string %d", (int)FSGetHFSUniStrFromString(CFSTR("Hello"), &hfs));
    CFStringRef back = FSCreateStringFromHFSUniStr(NULL, &hfs);
    printf(" length %d round trip %d\n", hfs.length, back && CFEqual(back, CFSTR("Hello")));

    GetVolParmsInfoBuffer parms;
    memset(&parms, 0, sizeof(parms));
    printf("volume parms %d version %d\n", (int)FSGetVolumeParms(-100, &parms, sizeof(parms)), parms.vMVersion);
    CFURLRef vurl = NULL;
    printf("volume url %d", (int)FSCopyURLForVolume(-100, &vurl));
    char vpath[1024] = "";
    printf(" root %d\n", vurl && CFURLGetFileSystemRepresentation(vurl, true, (UInt8 *)vpath, sizeof(vpath)) && !strcmp(vpath, "/"));
    CFStringRef disk = NULL;
    FSVolumeRefNum vref = 0;
    printf("disk id %d", (int)FSCopyDiskIDForVolume(-100, &disk));
    printf(" back %d %d bad %d\n", (int)FSGetVolumeForDiskID(disk, &vref), vref, (int)FSCopyDiskIDForVolume(-5, &disk));
    printf("doc flush %d mount info %d unmount %d eject %d mount %d\n", (int)FSFlushVolume(-100),
           (int)FSGetVolumeMountInfoSize(-100, &found), (int)FSUnmountVolumeSync(-100, 0, NULL),
           (int)FSEjectVolumeSync(-100, 0, NULL), (int)FSMountLocalVolumeSync(CFSTR("disk99"), NULL, &vref, 0));

    char docs[1024];
    snprintf(docs, sizeof(docs), "%s/Documents", getenv("HOME"));
    mkdir(docs, 0755);
    snprintf(path, sizeof(path), "%s/fs_more_doc", docs);
    write_file(path, "d");
    FSPathMakeRef((const UInt8 *)path, &ref, NULL);
    Boolean inside = 9, outside = 9;
    FSDetermineIfRefIsEnclosedByFolder(kUserDomain, kDocumentsFolderType, &ref, &inside);
    FSDetermineIfRefIsEnclosedByFolder(kUserDomain, kDocumentsFolderType, &dir, &outside);
    Boolean by_path = 9;
    DetermineIfPathIsEnclosedByFolder(kUserDomain, kDocumentsFolderType, (const UInt8 *)path, false, &by_path);
    printf("doc enclosed %d %d path %d release %d invalidate %d\n", inside, outside, by_path,
           (int)ReleaseFolder(kUserDomain, kDocumentsFolderType), (int)InvalidateFolderDescriptorCache(-100, 0));
    unlink(path);

    FNSubscriptionRef subscription = NULL;
    printf("subscribe %d", (int)FNSubscribe(&dir, on_change, NULL, kFNNoImplicitAllSubscription, &subscription));
    FSRef watched;
    printf(" directory %d same %d", (int)FNGetDirectoryForSubscription(subscription, &watched),
           FSCompareFSRefs(&watched, &dir) == noErr);
    printf(" notify %d", (int)FNNotify(&dir, kFNDirectoryModifiedMessage, kNilOptions));
    for (int k = 0; k < 20 && !notified; ++k) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.1, false);
    printf(" delivered %d\n", notified > 0);
    FNUnsubscribe(subscription);

    snprintf(path, sizeof(path), "%s/c.txt", root);
    FSPathMakeRef((const UInt8 *)path, &ref, NULL);
    CFStringRef display = NULL, kind = NULL;
    char dbuf[64] = "";
    printf("display %d", (int)LSCopyDisplayNameForRef(&ref, &display));
    if (display) CFStringGetCString(display, dbuf, 64, kCFStringEncodingUTF8);
    printf(" %s kind %d", dbuf, (int)LSCopyKindStringForRef(&ref, &kind));
    printf(" %d\n", kind != NULL);
    printf("hide %d", (int)LSSetExtensionHiddenForRef(&ref, true));
    CFTypeRef hidden = NULL;
    printf(" attribute %d %d", (int)LSCopyItemAttribute(&ref, kLSRolesAll, kLSItemExtensionIsHidden, &hidden),
           hidden == kCFBooleanTrue);
    display = NULL;
    LSCopyDisplayNameForRef(&ref, &display);
    dbuf[0] = 0;
    if (display) CFStringGetCString(display, dbuf, 64, kCFStringEncodingUTF8);
    printf(" display %s\n", dbuf);
    CFDictionaryRef attrs = NULL;
    CFStringRef names[1] = {kLSItemExtension};
    CFArrayRef list = CFArrayCreate(NULL, (const void **)names, 1, &kCFTypeArrayCallBacks);
    printf("attributes %d", (int)LSCopyItemAttributes(&ref, kLSRolesAll, list, &attrs));
    CFStringRef ext = attrs ? CFDictionaryGetValue(attrs, kLSItemExtension) : NULL;
    printf(" extension %d\n", ext && CFEqual(ext, CFSTR("txt")));
    printf("doc ls init %d term %d\n", (int)LSInit(kLSInitializeDefaults), (int)LSTerm());
    printf("type ids %d %d\n", FSFileOperationGetTypeID() != 0, FSFileSecurityGetTypeID() != 0);
    snprintf(path, sizeof(path), "rm -rf '%s'", root);
    system(path);
    return 0;
}
