// sdk: 10.6
// Forks, folders, copies and alias files through file references.
#include <Carbon/Carbon.h>
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static FSRef root;
static char base[1024];

static UniCharCount uni(const char *s, UniChar *out)
{
    UniCharCount n = 0;
    for (; s[n]; ++n)
        out[n] = (UniChar)(unsigned char)s[n];
    return n;
}

static int make_dir(const FSRef *parent, const char *name, FSRef *out, UInt32 *id)
{
    UniChar u[64];
    return FSCreateDirectoryUnicode(parent, uni(name, u), u, kFSCatInfoNone, NULL, out, NULL, id);
}

static int make_file(const FSRef *parent, const char *name, const char *text, FSRef *out)
{
    UniChar u[64];
    HFSUniStr255 data;
    SInt16 fork = 0;
    FSRef made;
    if (!out)
        out = &made;
    FSGetDataForkName(&data);
    int err = FSCreateFileUnicode(parent, uni(name, u), u, kFSCatInfoNone, NULL, out, NULL);
    if (err)
        return err;
    err = FSOpenFork(out, data.length, data.unicode, fsRdWrPerm, &fork);
    if (!err && text[0])
        err = FSWriteFork(fork, fsFromStart, 0, strlen(text), text, NULL);
    FSCloseFork(fork);
    return err;
}

static const char *leaf(const FSRef *ref)
{
    static char path[1024];
    if (FSRefMakePath(ref, (UInt8 *)path, sizeof(path)))
        return "(none)";
    return strrchr(path, '/') + 1;
}

static void forks(void)
{
    FSRef file;
    HFSUniStr255 data, resource;
    SInt16 fork = 0;
    SInt64 position = -1, size = -1;
    ByteCount done = 99;
    char buffer[32] = "";
    FSGetDataForkName(&data);
    FSGetResourceForkName(&resource);
    printf("make file %d\n", make_file(&root, "forks", "0123456789", &file));
    printf("open %d ref %d\n", FSOpenFork(&file, data.length, data.unicode, fsRdWrPerm, &fork), fork > 0);
    int err = FSGetForkPosition(fork, &position);
    printf("position %d %lld\n", err, position);
    printf("set from start %d", FSSetForkPosition(fork, fsFromStart, 4));
    FSGetForkPosition(fork, &position);
    printf(" %lld", position);
    printf(", from mark %d", FSSetForkPosition(fork, fsFromMark, 3));
    FSGetForkPosition(fork, &position);
    printf(" %lld", position);
    printf(", from end %d", FSSetForkPosition(fork, fsFromLEOF, -2));
    FSGetForkPosition(fork, &position);
    printf(" %lld\n", position);
    err = FSReadFork(fork, fsAtMark, 0, 10, buffer, &done);
    printf("read at mark %d %lu %.2s\n", err, done, buffer);
    printf("before start %d", FSSetForkPosition(fork, fsFromMark, -20));
    FSGetForkPosition(fork, &position);
    printf(" %lld", position);
    printf(", past end %d", FSSetForkPosition(fork, fsFromStart, 40));
    FSGetForkPosition(fork, &position);
    printf(" %lld", position);
    printf(", at mark %d\n", FSSetForkPosition(fork, fsAtMark, 0));
    printf("grow %d", FSSetForkSize(fork, fsFromStart, 20));
    FSGetForkSize(fork, &size);
    printf(" %lld", size);
    printf(", shrink from end %d", FSSetForkSize(fork, fsFromLEOF, -15));
    FSGetForkSize(fork, &size);
    printf(" %lld", size);
    FSGetForkPosition(fork, &position);
    printf(" position %lld", position);
    printf(", negative %d\n", FSSetForkSize(fork, fsFromStart, -1));
    FSSetForkPosition(fork, fsFromStart, 2);
    printf("size from mark %d", FSSetForkSize(fork, fsFromMark, 1));
    FSGetForkSize(fork, &size);
    printf(" %lld, at mark %d", size, FSSetForkSize(fork, fsAtMark, 0));
    FSGetForkSize(fork, &size);
    printf(" %lld\n", size);
    printf("flush %d", FSFlushFork(fork));
    printf(" close %d flush closed %d position closed %d %d size closed %d\n", FSCloseFork(fork), FSFlushFork(fork),
           FSGetForkPosition(fork, &position), FSSetForkPosition(fork, fsFromStart, 0),
           FSSetForkSize(fork, fsFromStart, 0));
    FSOpenFork(&file, data.length, data.unicode, fsRdPerm, &fork);
    printf("read only size %d flush %d\n", FSSetForkSize(fork, fsFromStart, 1), FSFlushFork(fork));
    FSCloseFork(fork);

    err = FSCreateFork(&file, resource.length, resource.unicode);
    printf("resource fork %d", err);
    FSOpenFork(&file, resource.length, resource.unicode, fsRdWrPerm, &fork);
    FSForkIOParam pb;
    memset(&pb, 0, sizeof(pb));
    pb.forkRefNum = fork;
    pb.positionMode = fsFromStart;
    pb.requestCount = 6;
    pb.buffer = "abcdef";
    PBWriteForkAsync(&pb);
    for (int k = 0; k < 200 && pb.ioResult > 0; ++k)
        usleep(5000);
    FSGetForkSize(fork, &size);
    printf(", async write %d %lu size %lld\n", pb.ioResult, pb.actualCount, size);
    FSCloseFork(fork);
    memset(&pb, 0, sizeof(pb));
    pb.forkRefNum = fork;
    pb.requestCount = 6;
    pb.buffer = "abcdef";
    PBWriteForkAsync(&pb);
    for (int k = 0; k < 200 && pb.ioResult > 0; ++k)
        usleep(5000);
    printf("async write to a closed fork %d %lu\n", pb.ioResult, pb.actualCount);
    FSDeleteObject(&file);
}

static void folders(void)
{
    FSRef dir, inner, again, file, renamed;
    UInt32 id = 0;
    FSCatalogInfo info;
    UniChar u[64];
    printf("directory %d", make_dir(&root, "folder", &dir, &id));
    FSGetCatalogInfo(&dir, kFSCatInfoNodeID | kFSCatInfoNodeFlags | kFSCatInfoValence, &info, NULL, NULL, NULL);
    printf(" id ok %d folder %d valence %lu\n", id == info.nodeID, (info.nodeFlags & kFSNodeIsDirectoryMask) != 0,
           info.valence);
    printf("same name %d in a missing one %d empty name %d\n", make_dir(&root, "folder", &again, NULL),
           make_dir(&again, "x", NULL, NULL), FSCreateDirectoryUnicode(&dir, 0, u, 0, NULL, NULL, NULL, NULL));
    make_dir(&dir, "inner", &inner, NULL);
    make_file(&dir, "b.txt", "bb", &file);
    make_file(&dir, "A.txt", "a", &again);
    make_file(&dir, "c.txt", "ccc", NULL);

    UniCharCount n = uni("renamed.txt", u);
    printf("rename %d", FSRenameUnicode(&file, n, u, kTextEncodingUnknown, &renamed));
    printf(" %s", leaf(&renamed));
    n = uni("A.txt", u);
    printf(", to a taken name %d", FSRenameUnicode(&renamed, n, u, kTextEncodingUnknown, NULL));
    n = uni("RENAMED.txt", u);
    printf(", case only %d", FSRenameUnicode(&renamed, n, u, kTextEncodingUnknown, &renamed));
    printf(" %s\n", leaf(&renamed));

    FSIterator it = NULL;
    printf("iterator %d\n", FSOpenIterator(&dir, kFSIterateFlat, &it));
    int err = noErr;
    for (int round = 0; !err && round < 5; ++round) {
        FSCatalogInfo infos[3];
        HFSUniStr255 names[3];
        FSRef refs[3];
        ItemCount got = 99;
        Boolean changed = 9;
        err = FSGetCatalogInfoBulk(it, 3, &got, &changed, kFSCatInfoNodeFlags | kFSCatInfoDataSizes, infos, refs, NULL,
                                   names);
        printf("bulk %d %lu changed %d:", err, got, changed);
        for (ItemCount k = 0; k < got && k < 3; ++k) {
            printf(" ");
            for (int c = 0; c < names[k].length; ++c)
                putchar(names[k].unicode[c]);
            if (infos[k].nodeFlags & kFSNodeIsDirectoryMask)
                printf("/");
            else
                printf("=%lld", infos[k].dataLogicalSize);
            if (strcmp(leaf(&refs[k]), "RENAMED.txt") == 0)
                printf(" (ref)");
        }
        printf("\n");
    }
    printf("close iterator %d, on a file %d\n", FSCloseIterator(it), FSOpenIterator(&again, kFSIterateFlat, &it));

    memset(&info, 0, sizeof(info));
    ((FileInfo *)info.finderInfo)->fileType = 'TEXT';
    ((FileInfo *)info.finderInfo)->fileCreator = 'ttxt';
    info.nodeFlags = kFSNodeLockedMask;
    info.contentModDate.lowSeconds = 3000000000UL;
    info.createDate.lowSeconds = 2900000000UL;
    printf("set info %d",
           FSSetCatalogInfo(&again,
                            kFSCatInfoFinderInfo | kFSCatInfoNodeFlags | kFSCatInfoContentMod | kFSCatInfoCreateDate,
                            &info));
    memset(&info, 0, sizeof(info));
    FSGetCatalogInfo(&again, kFSCatInfoFinderInfo | kFSCatInfoNodeFlags | kFSCatInfoContentMod | kFSCatInfoCreateDate,
                     &info, NULL, NULL, NULL);
    printf(" type %d creator %d locked %d dates %lu %lu\n", ((FileInfo *)info.finderInfo)->fileType == 'TEXT',
           ((FileInfo *)info.finderInfo)->fileCreator == 'ttxt', info.nodeFlags & kFSNodeLockedMask,
           info.contentModDate.lowSeconds, info.createDate.lowSeconds);
    printf("delete locked %d", FSDeleteObject(&again));
    info.nodeFlags = 0;
    printf(" unlock %d delete %d", FSSetCatalogInfo(&again, kFSCatInfoNodeFlags, &info), FSDeleteObject(&again));
    printf(" gone %d set info on it %d\n", FSGetCatalogInfo(&again, 0, NULL, NULL, NULL, NULL),
           FSSetCatalogInfo(&again, kFSCatInfoNodeFlags, &info));
    printf("delete a full folder %d\n", FSDeleteObject(&dir));
}

static void parameters(void)
{
    FSRef parent, ref, dir;
    UniChar u[64];
    FSRefParam pb;
    make_dir(&root, "pb", &parent, NULL);
    make_dir(&parent, "sub", &dir, NULL);
    memset(&pb, 0, sizeof(pb));
    pb.ref = &parent;
    pb.name = u;
    pb.nameLength = uni("sub", u);
    pb.newRef = &ref;
    printf("make ref %d %s", PBMakeFSRefUnicodeSync(&pb), leaf(&ref));
    pb.nameLength = uni("none", u);
    printf(" missing %d\n", PBMakeFSRefUnicodeSync(&pb));

    FSSpec spec;
    FSRefParam old;
    memset(&old, 0, sizeof(old));
    FSGetCatalogInfo(&dir, kFSCatInfoNone, NULL, NULL, &spec, NULL);
    old.ioVRefNum = spec.vRefNum;
    old.ioDirID = spec.parID;
    old.ioNamePtr = spec.name;
    old.newRef = &ref;
    printf("make ref from a spec %d same %d", PBMakeFSRefSync(&old), FSCompareFSRefs(&ref, &dir));
    old.ioNamePtr = (StringPtr) "\004nope";
    printf(" missing %d\n", PBMakeFSRefSync(&old));

    FSVolumeInfo volume;
    HFSUniStr255 name;
    FSVolumeRefNum actual = 0;
    FSRef top;
    memset(&volume, 0, sizeof(volume));
    int err = FSGetVolumeInfo(spec.vRefNum, 0, &actual, kFSVolInfoGettableInfo, &volume, &name, &top);
    FSCatalogInfo root;
    FSGetCatalogInfo(&top, kFSCatInfoNodeID, &root, NULL, NULL, NULL);
    printf("volume %d same %d blocks %d sizes %d signature %x root %d\n", err, actual == spec.vRefNum,
           volume.totalBlocks > 0, volume.freeBytes > 0 && volume.totalBytes > volume.freeBytes, volume.signature,
           root.nodeID == fsRtDirID && name.length > 0);
    actual = 0;
    err = FSGetVolumeInfo(kFSInvalidVolumeRefNum, 1, &actual, kFSVolInfoNone, NULL, NULL, NULL);
    printf("first volume %d %d, volume 9999 %d, not mounted %d\n", err, actual != 0,
           FSGetVolumeInfo(kFSInvalidVolumeRefNum, 9999, NULL, kFSVolInfoNone, NULL, NULL, NULL),
           FSGetVolumeInfo(-9999, 0, NULL, kFSVolInfoNone, NULL, NULL, NULL));
    FSVolumeInfoParam vpb;
    memset(&vpb, 0, sizeof(vpb));
    vpb.ioVRefNum = spec.vRefNum;
    vpb.whichInfo = kFSVolInfoBlocks | kFSVolInfoFSInfo;
    memset(&volume, 0, sizeof(volume));
    vpb.volumeInfo = &volume;
    printf("volume by parameters %d %d %x\n", PBGetVolumeInfoSync(&vpb), volume.blockSize >= 512, volume.signature);
    vpb.ioVRefNum = -9999;
    printf("not mounted %d\n", PBGetVolumeInfoSync(&vpb));
}

static void copies(void)
{
    FSRef from, to, file, copy;
    make_dir(&root, "from", &from, NULL);
    make_dir(&root, "to", &to, NULL);
    make_file(&from, "one.txt", "one", &file);
    FSRef inner;
    make_dir(&from, "deep", &inner, NULL);
    make_file(&inner, "two.txt", "two", NULL);
    int err = FSCopyObjectSync(&file, &to, NULL, &copy, kFSFileOperationDefaultOptions);
    printf("copy %d %s", err, leaf(&copy));
    printf(" again %d", FSCopyObjectSync(&file, &to, NULL, &copy, kFSFileOperationDefaultOptions));
    printf(" overwrite %d", FSCopyObjectSync(&file, &to, NULL, &copy, kFSFileOperationOverwrite));
    err = FSCopyObjectSync(&file, &to, CFSTR("other.txt"), &copy, kFSFileOperationDefaultOptions);
    printf(" with a name %d %s\n", err, leaf(&copy));
    err = FSCopyObjectSync(&from, &to, CFSTR("tree"), &copy, kFSFileOperationDefaultOptions);
    char path[1200];
    snprintf(path, sizeof(path), "%s/to/tree/deep/two.txt", base);
    printf("copy a folder %d %s inside %d\n", err, leaf(&copy), access(path, F_OK) == 0);
    err = FSMoveObjectSync(&file, &to, CFSTR("moved.txt"), &copy, kFSFileOperationDefaultOptions);
    snprintf(path, sizeof(path), "%s/from/one.txt", base);
    printf("move %d %s gone %d\n", err, leaf(&copy), access(path, F_OK) != 0);
    make_file(&from, "one.txt", "new", &file);
    printf("move onto a file %d\n",
           FSMoveObjectSync(&file, &to, CFSTR("moved.txt"), NULL, kFSFileOperationDefaultOptions));
    FSDeleteObject(&file);
    printf("copy a missing file %d\n", FSCopyObjectSync(&file, &to, NULL, NULL, 0));

    FSFileOperationRef op = FSFileOperationCreate(NULL);
    printf("schedule %d", FSFileOperationScheduleWithRunLoop(op, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode));
    err = FSCopyObjectAsync(op, &inner, &to, CFSTR("async"), 0, NULL, 0, NULL);
    FSFileOperationStage stage = 99;
    for (int k = 0; !err && stage != kFSOperationStageComplete && k < 200; ++k) {
        CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
        FSFileOperationCopyStatus(op, NULL, &stage, NULL, NULL, NULL);
    }
    OSStatus status = 99;
    CFDictionaryRef details = NULL;
    FSRef item;
    printf(" async %d status %d", err, (int)FSFileOperationCopyStatus(op, &item, &stage, &status, &details, NULL));
    printf(" stage %lu result %d item %s", stage, (int)status, leaf(&item));
    SInt32 objects = -1;
    CFNumberRef number = details ? CFDictionaryGetValue(details, kFSOperationObjectsCompleteKey) : NULL;
    if (number)
        CFNumberGetValue(number, kCFNumberSInt32Type, &objects);
    printf(" objects counted %d\n", objects > 0);
    CFRelease(op);
}

static void aliases(void)
{
    FSRef dir, target, link, resolved;
    make_dir(&root, "aliases", &dir, NULL);
    make_file(&dir, "target", "t", &target);
    AliasHandle alias = NULL;
    int err = FSNewAlias(&dir, &target, &alias);
    printf("alias %d size ok %d", err, alias && GetHandleSize((Handle)alias) > 100);
    Boolean changed = 9;
    err = FSResolveAlias(&dir, alias, &resolved, &changed);
    printf(" resolves %d %s changed %d", err, leaf(&resolved), changed);
    err = FSNewAlias(NULL, &target, &alias);
    printf(" without a base %d", err);
    FSRef missing = target;
    FSDeleteObject(&target);
    err = FSResolveAlias(&dir, alias, &resolved, &changed);
    printf(" target gone %d alias of it %d\n", err, FSNewAlias(NULL, &missing, &alias));

    make_file(&dir, "target", "t", &target);
    FSNewAlias(&dir, &target, &alias);
    UniChar u[64];
    FSCatalogInfo info;
    memset(&info, 0, sizeof(info));
    ((FileInfo *)info.finderInfo)->fileType = 'TEXT';
    ((FileInfo *)info.finderInfo)->fileCreator = 'MACS';
    ((FileInfo *)info.finderInfo)->finderFlags = kIsAlias;
    HFSUniStr255 fork;
    FSGetResourceForkName(&fork);
    err = FSCreateResourceFile(&dir, uni("link", u), u, kFSCatInfoFinderInfo, &info, fork.length, fork.unicode, &link,
                               NULL);
    printf("alias file %d", err);
    ResFileRefNum file = FSOpenResFile(&link, fsRdWrPerm);
    printf(" open %d error %d", file > 0, ResError());
    AddResource((Handle)alias, rAliasType, 0, "\004link");
    UpdateResFile(file);
    printf(" add %d", ResError());
    CloseResFile(file);
    Boolean folder = 9, aliased = 9;
    resolved = link;
    err = FSResolveAliasFile(&resolved, true, &folder, &aliased);
    printf(" resolve %d %s folder %d aliased %d\n", err, leaf(&resolved), folder, aliased);
    resolved = target;
    err = FSResolveAliasFile(&resolved, true, &folder, &aliased);
    printf("a plain file %d %s folder %d aliased %d\n", err, leaf(&resolved), folder, aliased);
    resolved = dir;
    err = FSResolveAliasFile(&resolved, true, &folder, &aliased);
    printf("a folder %d folder %d aliased %d\n", err, folder, aliased);
    FSDeleteObject(&target);
    resolved = link;
    err = FSResolveAliasFile(&resolved, true, &folder, &aliased);
    printf("target gone %d %s folder %d aliased %d\n", err, leaf(&resolved), folder, aliased);
    printf("open without resources %d", FSOpenResFile(&dir, fsRdPerm));
    printf(" %d", ResError());
    make_file(&dir, "plain", "text", &target);
    file = FSOpenResFile(&target, fsRdPerm);
    printf(", plain %d %d", file, ResError());
    FSDeleteObject(&target);
    file = FSOpenResFile(&target, fsRdPerm);
    printf(", missing %d %d\n", file, ResError());
}

static void backups(void)
{
    char path[1100];
    snprintf(path, sizeof(path), "%s/to", base);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, strlen(path), true);
    Boolean by_path = 9;
    printf("excluded %d", CSBackupIsItemExcluded(url, &by_path));
    printf(" by path %d, set %d", by_path, (int)CSBackupSetItemExcluded(url, true, false));
    printf(" now %d", CSBackupIsItemExcluded(url, &by_path));
    printf(" by path %d, clear %d", by_path, (int)CSBackupSetItemExcluded(url, false, false));
    printf(" now %d\n", CSBackupIsItemExcluded(url, NULL));
    snprintf(path, sizeof(path), "%s/none", base);
    url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, strlen(path), true);
    printf("missing %d set %d\n", CSBackupIsItemExcluded(url, NULL), (int)CSBackupSetItemExcluded(url, true, false));
}

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);
    snprintf(base, sizeof(base), "%s/forks-test", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    mkdir(base, 0755);
    printf("root %d\n", (int)FSPathMakeRef((const UInt8 *)base, &root, NULL));
    forks();
    folders();
    parameters();
    copies();
    aliases();
    backups();
    return 0;
}
