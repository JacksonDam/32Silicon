// sdk: 10.6
// framework: Carbon
/* Deus Ex: Human Revolution attaches images with its data hidden and in its folder of settings, not in /Volumes. macOS lists them
   with the other disks and gives each a number. A folder stands for the disk here, see S32_TEST_DISK. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static FSVolumeRefNum find(char *path, size_t size)
{
    FSVolumeRefNum volume;
    HFSUniStr255 name;
    FSRef root;
    for (int k = 1; !FSGetVolumeInfo(kFSInvalidVolumeRefNum, k, &volume, kFSVolInfoNone, NULL, &name, &root); ++k) {
        CFStringRef s = CFStringCreateWithCharacters(NULL, name.unicode, name.length);
        int same = CFEqual(s, CFSTR("Game Data"));
        CFRelease(s);
        if (same && !FSRefMakePath(&root, (UInt8 *)path, size)) return volume;
    }
    return 0;
}

static FSVolumeRefNum home;

static void look(const char *what, const char *path, FSVolumeRefNum disk)
{
    FSRef ref, back;
    FSCatalogInfo info;
    FSSpec spec;
    OSErr err = FSPathMakeRef((const UInt8 *)path, &ref, NULL);
    if (!err) err = FSGetCatalogInfo(&ref, kFSCatInfoVolume | kFSCatInfoNodeID | kFSCatInfoParentDirID, &info, NULL, &spec, NULL);
    if (err) {
        printf("%s: %d\n", what, err);
        return;
    }
    printf("%s: on the disk %d, on the home folder's disk %d, root %d, in the root %d, \"%.*s\", leads back %d\n", what, info.volume == disk, info.volume == home,
           info.nodeID == fsRtDirID, info.parentDirID == fsRtDirID, spec.name[0], spec.name + 1, !FSpMakeFSRef(&spec, &back) && !FSCompareFSRefs(&ref, &back));
}

static void by_name(const char *text)
{
    Str255 name;
    FSSpec spec;
    FSRef ref;
    char path[1024] = "";
    name[0] = strlen(text);
    memcpy(name + 1, text, name[0]);
    OSErr err = FSMakeFSSpec(0, 0, name, &spec);
    if (!err && !(err = FSpMakeFSRef(&spec, &ref))) FSRefMakePath(&ref, (UInt8 *)path, sizeof(path));
    printf("%s: %d %s\n", text, err, err ? "" : strstr(path, "/Library/"));
}

int main(void)
{
    char library[1024], folder[1024], path[1024] = "", file[1024], inside[1024];
    snprintf(folder, sizeof(folder), "%s/Library/A Game/Data.pack", getenv("HOME"));
    printf("before: %d\n", find(path, sizeof(path)) != 0);
    usleep(20000);
    snprintf(path, sizeof(path), "/bin/mkdir -p '%s/Maps' && /usr/bin/touch '%s/Maps/one' '%s/bigfile.000'", folder, folder, folder);
    if (system(path)) return 1;

    FSRef ref;
    FSCatalogInfo at;
    if (FSPathMakeRef((const UInt8 *)getenv("HOME"), &ref, NULL) || FSGetCatalogInfo(&ref, kFSCatInfoVolume, &at, NULL, NULL, NULL)) return 1;
    home = at.volume;

    FSVolumeRefNum disk = find(path, sizeof(path));
    printf("listed %d at %s\n", disk < -100, disk ? strstr(path, "/Library/") : "");
    look("the disk", folder, disk);
    snprintf(file, sizeof(file), "%s/bigfile.000", folder);
    look("a file", file, disk);
    snprintf(inside, sizeof(inside), "%s/Maps/one", folder);
    snprintf(library, sizeof(library), "%s/Library", getenv("HOME"));
    look("a file in a folder", inside, disk);
    look("the settings folder", library, disk);
    snprintf(path, sizeof(path), "%s/Library/A Game", getenv("HOME"));
    look("the folder around it", path, disk);
    by_name("Game Data:bigfile.000");
    by_name("Game Data:Maps:one");

    FSVolumeInfo info;
    CFURLRef url = NULL;
    printf("asked for %d, has a size %d\n", FSGetVolumeInfo(disk, 0, NULL, kFSVolInfoSizes, &info, NULL, NULL), info.totalBytes > 0);
    printf("address %d\n", FSCopyURLForVolume(disk, &url));
    if (url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, sizeof(path))) printf("  %s\n", strstr(path, "/Library/"));

    unlink(inside);
    unlink(file);
    snprintf(path, sizeof(path), "%s/Maps", folder);
    rmdir(path);
    rmdir(folder);
    usleep(20000);
    printf("after: %d, asked for %d\n", find(path, sizeof(path)) != 0, FSGetVolumeInfo(disk, 0, NULL, kFSVolInfoSizes, &info, NULL, NULL));
    return 0;
}
