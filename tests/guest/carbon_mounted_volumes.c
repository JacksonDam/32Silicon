// sdk: 10.6
// framework: Carbon
/* A game that looks for its disc goes through the volumes; one on another drive asks how much room is left there. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>

static int same_volume(const FSVolumeInfo *info, const struct statfs *fs)
{
    UInt64 total = (UInt64)fs->f_blocks * fs->f_bsize;
    return info->totalBytes == total && info->freeBytes <= total;
}

/* The way old programs make a path: up from the file until the folder is the root */
static int walk(FSSpec spec, char *out, size_t size)
{
    char path[1024], next[1024];
    CInfoPBRec info;
    Str255 name;
    snprintf(path, sizeof(path), "%.*s", spec.name[0], spec.name + 1);
    if (spec.parID == fsRtParID) {
        snprintf(out, size, "%s:", path);
        return 1;
    }
    long folder = spec.parID;
    for (int up = 0; up < 100; ++up) {
        memset(&info, 0, sizeof(info));
        info.dirInfo.ioNamePtr = name;
        info.dirInfo.ioVRefNum = spec.vRefNum;
        info.dirInfo.ioFDirIndex = -1;
        info.dirInfo.ioDrDirID = folder;
        if (PBGetCatInfoSync(&info)) return 0;
        snprintf(next, sizeof(next), "%.*s:%s", name[0], name + 1, path);
        strcpy(path, next);
        if (info.dirInfo.ioDrDirID == fsRtDirID) {
            snprintf(out, size, "%s", path);
            return 1;
        }
        folder = info.dirInfo.ioDrParID;
    }
    return 0;
}

int main(int argc, char **argv)
{
    struct statfs *mounted;
    int count = getmntinfo(&mounted, MNT_NOWAIT), expected = 0, found = 0, wrong = 0, twice = 0, old = 0;
    for (int k = 0; k < count; ++k) {
        const char *path = mounted[k].f_mntonname;
        expected += !strcmp(path, "/") || (!strncmp(path, "/Volumes/", 9) && !strchr(path + 9, '/') && !(mounted[k].f_flags & MNT_DONTBROWSE));
    }
    FSVolumeRefNum seen[256], volume;
    FSVolumeInfo info;
    HFSUniStr255 name;
    FSRef root;
    for (int k = 1; k < 256 && !FSGetVolumeInfo(kFSInvalidVolumeRefNum, k, &volume, kFSVolInfoGettableInfo, &info, &name, &root); ++k) {
        char path[1024] = "", text[256] = "";
        struct statfs fs;
        FSVolumeInfo again;
        FSCatalogInfo catalog;
        GetVolParmsInfoBuffer parms;
        FSSpec spec;
        FSRef back;
        for (int j = 0; j < found; ++j) twice += seen[j] == volume;
        seen[found++] = volume;
        if (FSRefMakePath(&root, (UInt8 *)path, sizeof(path)) || statfs(path, &fs) || strcmp(fs.f_mntonname, path)) ++wrong;
        else if (!same_volume(&info, &fs)) ++wrong;
        else if (FSGetVolumeParms(volume, &parms, sizeof(parms)) || (!strncmp(fs.f_mntfromname, "/dev/", 5) && strcmp(parms.vMDeviceID, fs.f_mntfromname + 5))) ++wrong;
        if (FSGetVolumeInfo(volume, 0, NULL, kFSVolInfoSizes, &again, NULL, NULL) || again.totalBytes != info.totalBytes) ++wrong;
        if (FSGetCatalogInfo(&root, kFSCatInfoVolume | kFSCatInfoNodeID | kFSCatInfoParentDirID, &catalog, NULL, &spec, NULL) ||
            catalog.volume != volume || catalog.nodeID != fsRtDirID || catalog.parentDirID != fsRtParID)
            ++wrong;
        if (spec.vRefNum != volume || spec.parID != fsRtParID || FSpMakeFSRef(&spec, &back) || FSCompareFSRefs(&root, &back)) ++wrong;
        if (FSMakeFSSpec(volume, fsRtDirID, NULL, &spec) || FSpMakeFSRef(&spec, &back) || FSCompareFSRefs(&root, &back)) ++wrong;

        HParamBlockRec block;
        Str255 old_name;
        memset(&block, 0, sizeof(block));
        block.volumeParam.ioNamePtr = old_name;
        block.volumeParam.ioVolIndex = k;
        if (PBHGetVInfoSync(&block) || block.volumeParam.ioVRefNum != volume) ++old;
        CFStringRef a = CFStringCreateWithCharacters(NULL, name.unicode, name.length), b = CFStringCreateWithPascalString(NULL, old_name, kCFStringEncodingMacRoman);
        if (CFStringGetLength(a) < 28 && CFStringGetCString(a, text, sizeof(text), kCFStringEncodingMacRoman) && CFStringCompare(a, b, 0)) ++old;
        CFRelease(a);
        CFRelease(b);
    }
    printf("volumes: all %d, wrong %d, twice %d, old call wrong %d\n", found == expected, wrong, twice, old);
    printf("one more %d, no such %d\n", FSGetVolumeInfo(kFSInvalidVolumeRefNum, found + 1, NULL, kFSVolInfoNone, NULL, NULL, NULL),
           FSGetVolumeInfo(-4000, 0, NULL, kFSVolInfoNone, NULL, NULL, NULL));

    char mine[1024], up[1024] = "", again[1024] = "";
    FSRef ref;
    FSSpec spec;
    FSCatalogInfo catalog;
    struct statfs fs;
    realpath(argv[0], mine);
    statfs(mine, &fs);
    OSStatus status = FSPathMakeRef((const UInt8 *)mine, &ref, NULL);
    if (!status) status = FSGetCatalogInfo(&ref, kFSCatInfoVolume, &catalog, NULL, &spec, NULL);
    printf("this program %d: same volume %d", (int)status, spec.vRefNum == catalog.volume);
    printf(" its size %d", !FSGetVolumeInfo(catalog.volume, 0, NULL, kFSVolInfoSizes, &info, NULL, &root) &&
           (same_volume(&info, &fs) || !strcmp(fs.f_mntonname, "/System/Volumes/Data")));
    Str255 colon;
    int walked = walk(spec, up, sizeof(up));
    colon[0] = strlen(up) > 255 ? 255 : strlen(up);
    memcpy(colon + 1, up, colon[0]);
    if (walked && !FSMakeFSSpec(0, 0, colon, &spec) && !FSpMakeFSRef(&spec, &ref)) FSRefMakePath(&ref, (UInt8 *)again, sizeof(again));
    printf(" the walk up leads back %d\n", !strcmp(again, mine));
    return 0;
}
