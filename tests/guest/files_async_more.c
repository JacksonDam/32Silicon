// sdk: 10.6
// More asynchronous file calls: the desktop database, servers' calls, and copies and moves that report their progress.
#pragma clang diagnostic ignored "-Wpointer-sign"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/acl.h>
#include <sys/stat.h>
#include <unistd.h>

static volatile int completions, seen;
static void *volatile block;

static void done(ParmBlkPtr pb)
{
    block = pb;
    seen = pb->ioParam.ioResult;
    ++completions;
}

static void wait_for(void *p)
{
    for (int n = 0; !completions && n < 3000; ++n) usleep(1000);
}

#define T(call, pb)                                                                                                    \
    do {                                                                                                               \
        completions = 0;                                                                                               \
        block = NULL;                                                                                                  \
        seen = 1;                                                                                                      \
        ((ParmBlkPtr)&pb)->ioParam.ioCompletion = (IOCompletionUPP)done;                                               \
        OSErr e = call(&pb);                                                                                           \
        if (!e) wait_for(&pb);                                                                                               \
        printf(#call " returns %d result %d completions %d saw %d the block %d\n", e, ((ParmBlkPtr)&pb)->ioParam.ioResult, \
               completions, seen, block == &pb);                                                                       \
    } while (0)

static long dirid(const char *p)
{
    FSRef r;
    FSCatalogInfo i;
    FSPathMakeRef((void *)p, &r, 0);
    FSGetCatalogInfo(&r, kFSCatInfoNodeID, &i, 0, 0, 0);
    return i.nodeID;
}

static int calls, last_stage, last_error, running, info_ok, items, has_status;
static int retains, releases;
static int tag;

static const void *keep(const void *info)
{
    ++retains;
    return info;
}

static void let_go(const void *info) { releases += info == &tag; }

static CFStringRef describe(const void *info) { return CFSTR("a tag"); }

static void note(FSFileOperationStage stage, OSStatus error, CFDictionaryRef status, void *info)
{
    ++calls;
    running += stage == kFSOperationStageRunning;
    last_stage = stage;
    last_error = error;
    info_ok = info == &tag;
    has_status = status && CFGetTypeID(status) == CFDictionaryGetTypeID();
}

static void by_ref(FSFileOperationRef op, const FSRef *item, FSFileOperationStage stage, OSStatus error, CFDictionaryRef status, void *info)
{
    HFSUniStr255 name;
    if (item && !FSGetCatalogInfo(item, 0, NULL, &name, NULL, NULL)) items += name.length > 0;
    note(stage, error, status, info);
    if (stage == kFSOperationStageComplete) CFRunLoopStop(CFRunLoopGetCurrent());
}

static void by_path(FSFileOperationRef op, const char *item, FSFileOperationStage stage, OSStatus error, CFDictionaryRef status, void *info)
{
    items += item && item[0] == '/';
    note(stage, error, status, info);
    if (stage == kFSOperationStageComplete) CFRunLoopStop(CFRunLoopGetCurrent());
}

static void report(const char *what, OSStatus err)
{
    if (!err) CFRunLoopRunInMode(kCFRunLoopDefaultMode, 40, false);
    printf("%s: returns %d", what, (int)err);
    if (!err)
        printf(" called %d item %d stage %d error %d info %d status %d", calls > 0, items > 0, last_stage, last_error, info_ok, has_status);
    printf("\n");
    calls = items = last_error = info_ok = has_status = 0;
    last_stage = -1;
}

static void where(const char *what, const FSRef *ref)
{
    char path[1024] = "";
    OSStatus err = FSRefMakePath(ref, (UInt8 *)path, sizeof(path));
    printf("%s: %d %s\n", what, (int)err, strrchr(path, '/') ? strrchr(path, '/') + 1 : path);
}

static FSFileOperationRef operation(void)
{
    FSFileOperationRef op = FSFileOperationCreate(NULL);
    OSStatus e = FSFileOperationScheduleWithRunLoop(op, CFRunLoopGetCurrent(), kCFRunLoopDefaultMode);
    if (e) printf("schedule %d\n", (int)e);
    return op;
}

static void put(const char *path, int size)
{
    FILE *f = fopen(path, "w");
    for (int i = 0; i < size; ++i) fputc(i, f);
    fclose(f);
}

int main(void)
{
    char base[600], a[700], b[700], sub[700];
    snprintf(base, sizeof(base), "%s/asm-%d", getenv("TMPDIR"), (int)getpid());
    snprintf(sub, sizeof(sub), "%s/sub", base);
    mkdir(base, 0755);
    mkdir(sub, 0755);
    snprintf(a, sizeof(a), "%s/one.bin", base);
    put(a, 3000);
    long dir = dirid(base);

    HParamBlockRec h;
    memset(&h, 0, sizeof(h));
    h.accessParam.ioVRefNum = -100;
    h.accessParam.ioDirID = dirid(sub);
    PBHGetDirAccessSync(&h);
    h.accessParam.ioACAccess = (h.accessParam.ioACAccess & 0xffff0000u) | 0x0707;
    T(PBHSetDirAccessAsync, h);
    struct stat st;
    stat(sub, &st);
    printf("mode %o\n", st.st_mode & 0777);
    h.accessParam.ioDirID = 0x7ffffff0;
    T(PBHSetDirAccessAsync, h);

    Str31 user = "";
    memset(&h, 0, sizeof(h));
    h.objParam.ioObjType = 1;
    h.objParam.ioObjID = (SInt32)getuid();
    h.objParam.ioObjNamePtr = user;
    T(PBHMapIDAsync, h);
    struct passwd *pw = getpwuid(getuid());
    printf("the user's name %d\n", user[0] == strlen(pw->pw_name) && !memcmp(user + 1, pw->pw_name, user[0]));
    h.objParam.ioObjType = 3;
    h.objParam.ioObjID = -1;
    T(PBHMapNameAsync, h);
    printf("and back %d\n", h.objParam.ioObjID == (SInt32)getuid());
    memset(&h, 0, sizeof(h));
    h.volumeParam.ioVRefNum = -7;
    T(PBSetVInfoAsync, h);

    Str255 name = "\007one.bin";
    XCInfoPBRec xc;
    memset(&xc, 0, sizeof(xc));
    xc.ioNamePtr = name;
    xc.ioVRefNum = -100;
    xc.ioDirID = dir;
    T(PBGetXCatInfoAsync, xc);
    memset(&h, 0, sizeof(h));
    h.copyParam.ioNamePtr = name;
    h.copyParam.ioVRefNum = -100;
    h.copyParam.ioDirID = dir;
    h.copyParam.ioDstVRefNum = -100;
    h.copyParam.ioNewDirID = dir;
    h.copyParam.ioCopyName = (StringPtr)"\007two.bin";
    T(PBHCopyFileAsync, h);
    snprintf(b, sizeof(b), "%s/two.bin", base);
    printf("copied %d again %d\n", access(b, F_OK) == 0, PBHCopyFileSync(&h));
    T(PBHMoveRenameAsync, h);
    memset(&h, 0, sizeof(h));
    h.ioParam.ioVRefNum = -100;
    T(PBGetUGEntryAsync, h);
    T(PBHGetLogInInfoAsync, h);
    T(PBShareAsync, h);
    T(PBUnshareAsync, h);
    T(PBGetForeignPrivsAsync, h);
    T(PBSetForeignPrivsAsync, h);

    CSParam cs;
    FSSpec matches[4];
    CInfoPBRec first, second;
    memset(&cs, 0, sizeof(cs));
    memset(&first, 0, sizeof(first));
    memset(&second, 0, sizeof(second));
    first.hFileInfo.ioNamePtr = name;
    cs.ioVRefNum = -7;
    cs.ioMatchPtr = matches;
    cs.ioReqMatchCount = 4;
    cs.ioSearchBits = fsSBFullName;
    cs.ioSearchInfo1 = &first;
    cs.ioSearchInfo2 = &second;
    T(PBCatSearchAsync, cs);

    DTPBRec dt;
    memset(&dt, 0, sizeof(dt));
    dt.ioVRefNum = -100;
    printf("desktop path %d\n", PBDTGetPath(&dt));
    dt.ioNamePtr = name;
    dt.ioDirID = dir;
    dt.ioFileCreator = 'zZqx';
    T(PBDTAddAPPLAsync, dt);
    dt.ioIndex = 0;
    T(PBDTGetAPPLAsync, dt);
    dt.ioDirID = dir;
    T(PBDTRemoveAPPLAsync, dt);
    char icon[256], back[256];
    memset(icon, 0x5a, sizeof(icon));
    memset(back, 0, sizeof(back));
    dt.ioDTBuffer = icon;
    dt.ioDTReqCount = 256;
    dt.ioIconType = 1;
    dt.ioFileType = 'qQzx';
    T(PBDTAddIconAsync, dt);
    dt.ioDTBuffer = back;
    T(PBDTGetIconAsync, dt);
    printf("desktop icon same %d\n", !memcmp(icon, back, 256));
    dt.ioIndex = 1;
    T(PBDTGetIconInfoAsync, dt);
    T(PBDTGetInfoAsync, dt);
    T(PBDTResetAsync, dt);
    dt.ioVRefNum = -7;
    dt.ioDTRefNum = 0;
    T(PBDTDeleteAsync, dt);

    UniChar wide[] = {'t', 'h', 'r', 'e', 'e'};
    FSRef base_ref, made, source, target;
    FSPathMakeRef((UInt8 *)base, &base_ref, NULL);
    FSRefForkIOParam create;
    memset(&create, 0, sizeof(create));
    create.parentRef = &base_ref;
    create.nameLength = 5;
    create.name = wide;
    create.permissions = fsRdWrPerm;
    create.newRef = &made;
    create.ioCompletion = (IOCompletionUPP)done;
    completions = 0;
    PBCreateFileAndOpenForkUnicodeAsync(&create);
    wait_for(&create);
    printf("create and open: result %d fork %d completions %d\n", create.ioResult, create.forkRefNum > 0, completions);
    printf("close %d\n", FSCloseFork(create.forkRefNum));
    completions = 0;
    PBCreateFileAndOpenForkUnicodeAsync(&create);
    wait_for(&create);
    printf("again: result %d completions %d\n", create.ioResult, completions);

    FSVolumeInfoParam volume;
    FSVolumeInfo about;
    memset(&volume, 0, sizeof(volume));
    memset(&about, 0, sizeof(about));
    volume.ioVRefNum = -7;
    volume.whichInfo = kFSVolInfoFinderInfo;
    volume.volumeInfo = &about;
    volume.ioCompletion = (IOCompletionUPP)done;
    completions = 0;
    PBSetVolumeInfoAsync(&volume);
    wait_for(&volume);
    printf("set volume info: result %d completions %d, sync %d, plain %d\n", volume.ioResult, completions, PBSetVolumeInfoSync(&volume),
           FSSetVolumeInfo(-7, kFSVolInfoFinderInfo, &about));

    FSFileOperationClientContext context = {0, &tag, keep, let_go, describe};
    FSPathMakeRef((UInt8 *)sub, &target, NULL);
    FSPathMakeRef((UInt8 *)a, &source, NULL);
    FSFileOperationRef op = operation();
    report("copy", FSCopyObjectAsync(op, &source, &target, CFSTR("copied"), 0, by_ref, 0.1, &context));
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
    CFRelease(op);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    printf("retained %d released %d\n", retains, releases);
    retains = releases = 0;
    op = operation();
    report("move", FSMoveObjectAsync(op, &source, &target, CFSTR("moved"), 0, by_ref, 0.1, &context));
    snprintf(b, sizeof(b), "%s/moved", sub);
    printf("gone %d there %d\n", access(a, F_OK) != 0, access(b, F_OK) == 0);
    where("the reference", &source);
    FSRef item;
    FSFileOperationStage stage = 9;
    OSStatus error = 9;
    CFDictionaryRef status = NULL;
    void *info = NULL;
    OSStatus e = FSFileOperationCopyStatus(op, &item, &stage, &error, &status, &info);
    printf("status %d stage %d error %d info %d dictionary %d\n", (int)e, (int)stage, (int)error, info == &tag, status != NULL);
    printf("cancel when done %d\n", (int)FSFileOperationCancel(op));
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
    CFRelease(op);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    printf("retained %d released %d\n", retains, releases);
    retains = releases = 0;

    put(a, 10);
    FSPathMakeRef((UInt8 *)a, &source, NULL);
    op = operation();
    report("path move", FSPathMoveObjectAsync(op, a, sub, CFSTR("by path"), 0, by_path, 0.1, &context));
    snprintf(b, sizeof(b), "%s/by path", sub);
    printf("gone %d there %d\n", access(a, F_OK) != 0, access(b, F_OK) == 0);
    where("the reference", &source);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.2, false);
    CFRelease(op);
    CFRunLoopRunInMode(kCFRunLoopDefaultMode, 0.05, false);
    printf("retained %d released %d\n", retains, releases);
    retains = releases = 0;
    put(a, 10);
    op = operation();
    report("move onto one that exists", FSPathMoveObjectAsync(op, a, sub, CFSTR("by path"), 0, by_path, 0.1, &context));
    CFRelease(op);
    op = operation();
    report("move over it", FSPathMoveObjectAsync(op, a, sub, CFSTR("by path"), kFSFileOperationOverwrite, by_path, 0.1, &context));
    CFRelease(op);
    op = operation();
    report("move a missing file", FSPathMoveObjectAsync(op, a, sub, NULL, 0, by_path, 0.1, &context));
    CFRelease(op);
    op = operation();
    report("trash a missing file", FSPathMoveObjectToTrashAsync(op, a, 0, by_path, 0.1, &context));
    CFRelease(op);
    char *trashed = (char *)1;
    put(a, 10);
    FSPathMakeRef((UInt8 *)a, &source, NULL);
    snprintf(b, sizeof(b), "%s/renamed", sub);
    printf("rename %d\n", rename(a, b));
    where("the reference", &source);
    unlink(b);
    where("removed", &source);
    printf("trash it now %d", (int)FSPathMoveObjectToTrashSync(a, &trashed, 0));
    FSRef junk;
    memset(&junk, 0x77, sizeof(junk));
    printf(" junk %d\n", (int)FSMoveObjectToTrashSync(&junk, NULL, 0));
    op = operation();
    report("move junk", FSMoveObjectAsync(op, &junk, &target, NULL, 0, by_ref, 0.1, &context));
    CFRelease(op);
    op = operation();
    report("copy junk", FSCopyObjectAsync(op, &junk, &target, NULL, 0, by_ref, 0.1, &context));
    CFRelease(op);
    put(a, 10);
    FSPathMakeRef((UInt8 *)a, &source, NULL);
    op = operation();
    report("move to junk", FSMoveObjectAsync(op, &source, &junk, NULL, 0, by_ref, 0.1, &context));
    CFRelease(op);
    printf("sync copy junk %d to junk %d move junk %d to junk %d\n", (int)FSCopyObjectSync(&junk, &target, NULL, NULL, 0),
           (int)FSCopyObjectSync(&source, &junk, NULL, NULL, 0), (int)FSMoveObjectSync(&junk, &target, NULL, NULL, 0),
           (int)FSMoveObjectSync(&source, &junk, NULL, NULL, 0));
    op = operation();
    report("trash junk", FSMoveObjectToTrashAsync(op, &junk, 0, by_ref, 0.1, &context));
    CFRelease(op);

    FSFileSecurityRef security = FSFileSecurityCreate(NULL);
    CFUUIDBytes one = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}, two;
    memset(&two, 0, sizeof(two));
    printf("owner uuid %d", (int)FSFileSecurityGetOwnerUUID(security, &two));
    printf(" set %d", (int)FSFileSecuritySetOwnerUUID(security, &one));
    printf(" get %d", (int)FSFileSecurityGetOwnerUUID(security, &two));
    printf(" same %d\n", !memcmp(&one, &two, 16));
    one.byte0 = 99;
    printf("group uuid %d", (int)FSFileSecurityGetGroupUUID(security, &two));
    printf(" set %d", (int)FSFileSecuritySetGroupUUID(security, &one));
    printf(" get %d", (int)FSFileSecurityGetGroupUUID(security, &two));
    printf(" same %d\n", !memcmp(&one, &two, 16));
    acl_t acl = (acl_t)1;
    e = FSFileSecurityCopyAccessControlList(security, &acl);
    printf("list %d %s\n", (int)e, acl == (acl_t)1 ? "untouched" : acl ? "one" : "none");
    acl = acl_init(1);
    printf("set list %d", (int)FSFileSecuritySetAccessControlList(security, acl));
    acl_t copy = NULL;
    e = FSFileSecurityCopyAccessControlList(security, &copy);
    printf(" copy %d %d\n", (int)e, copy != NULL && copy != acl);
    FSFileSecuritySetMode(security, 0640);
    FSFileSecurityRef twin = FSFileSecurityRefCreateCopy(NULL, security);
    UInt16 mode = 0;
    memset(&two, 0, sizeof(two));
    printf("twin %d", twin != NULL && twin != security);
    if (twin) {
        FSFileSecurityGetMode(twin, &mode);
        FSFileSecurityGetGroupUUID(twin, &two);
        printf(" mode %o group %d", mode, !memcmp(&one, &two, 16));
    }
    printf("\n");

    FSRef spec_dir;
    FSSpec spec;
    FSPathMakeRef((UInt8 *)sub, &spec_dir, NULL);
    long sub_id = dirid(sub);
    FSCatalogInfo at;
    FSGetCatalogInfo(&spec_dir, kFSCatInfoVolume, &at, NULL, NULL, NULL);
    short disk = at.volume;
    HCreateResFile(-100, sub_id, "\011resources");
    printf("made %d\n", ResError());
    printf("set volume %d\n", HSetVol(NULL, disk, sub_id));
    short file = OpenRFPerm("\011resources", 0, fsRdPerm);
    printf("read only %d error %d attributes %x\n", file > 0, ResError(), GetResFileAttrs(file));
    CloseResFile(file);
    file = OpenRFPerm("\011resources", disk, fsRdWrPerm);
    printf("volume and no folder %d error %d\n", file > 0, ResError());
    if (file > 0) CloseResFile(file);
    file = HOpenResFile(disk, 0, "\011resources", fsRdPerm);
    printf("hopen the same way %d error %d, spec %d\n", file > 0, ResError(), FSMakeFSSpec(disk, 0, "\011resources", &spec));
    if (file > 0) CloseResFile(file);
    file = OpenRFPerm("\011resources", -7, fsRdPerm);
    printf("another volume %d error %d\n", file > 0, ResError());
    file = OpenRFPerm("\007missing", 0, fsCurPerm);
    printf("missing %d error %d\n", file, ResError());
    file = OpenRFPerm("\011resources", 0, fsRdWrPerm);
    Handle data = NewHandle(4);
    AddResource(data, 'TEST', 128, "\005named");
    printf("writable %d add %d\n", file > 0, ResError());
    CloseResFile(file);
    file = OpenRFPerm("\011resources", 0, 0);
    printf("count %d\n", Count1Resources('TEST'));
    CloseResFile(file);
    static const short drives[] = {0, 1, 2, 8, -101};
    int two_disks = !FSGetVolumeInfo(-101, 0, NULL, kFSVolInfoNone, NULL, NULL, NULL);
    HSetVol(NULL, -100, 2);
    for (int i = 0; i < 5; ++i) {
        short drive = !two_disks || drives[i] == 1 ? drives[i] : drives[i] * 40; /* 2 and -101 stand for a disk that is not there */
        FSSpec spec;
        Str255 name = "";
        short now = 0;
        long directory = 0;
        HParamBlockRec h;
        memset(&h, 0, sizeof(h));
        h.volumeParam.ioVRefNum = drive;
        h.volumeParam.ioNamePtr = name;
        e = FSMakeFSSpec(drive, 2, (ConstStr255Param)"\007Library", &spec);
        printf("drive %d: spec %d %d", drives[i], (int)e, e ? 0 : spec.vRefNum);
        e = PBHGetVInfoSync(&h);
        printf(" info %d", (int)e);
        e = HSetVol(NULL, drive, 2);
        HGetVol(NULL, &now, &directory);
        printf(" set %d now %d %d\n", (int)e, now, (int)directory);
    }
    return 0;
}
