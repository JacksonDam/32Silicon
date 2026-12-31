// sdk: 10.6
// framework: Carbon
/* A search through the folders of the startup disk comes to the place where other disks are. A disk's root folder has the number of
   the startup disk's root, and the search must not begin again there. The disks are folders here, see S32_TEST_VOLUMES. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int folders, files, again, lost;

/* the path of a folder, made upwards from it, has to lead to it */
static int leads_back(short volume, long folder)
{
    char path[1024] = "", next[1024];
    CInfoPBRec info;
    Str255 name;
    FSSpec spec;
    long at = folder;
    for (int up = 0; up < 100; ++up) {
        memset(&info, 0, sizeof(info));
        info.dirInfo.ioNamePtr = name;
        info.dirInfo.ioVRefNum = volume;
        info.dirInfo.ioFDirIndex = -1;
        info.dirInfo.ioDrDirID = at;
        if (PBGetCatInfoSync(&info)) return 0;
        snprintf(next, sizeof(next), "%.*s:%s", name[0], name + 1, path);
        strcpy(path, next);
        if (info.dirInfo.ioDrDirID == fsRtDirID) break;
        at = info.dirInfo.ioDrParID;
    }
    name[0] = strlen(path);
    memcpy(name + 1, path, name[0]);
    memset(&info, 0, sizeof(info));
    info.dirInfo.ioNamePtr = name;
    info.dirInfo.ioVRefNum = volume;
    return !FSMakeFSSpec(0, 0, name, &spec) && !PBGetCatInfoSync(&info) && info.dirInfo.ioDrDirID == folder;
}

static void search(short volume, long folder, int depth)
{
    CInfoPBRec info;
    Str255 name;
    for (short k = 1; k < 1000 && folders < 100; ++k) {
        memset(&info, 0, sizeof(info));
        info.dirInfo.ioNamePtr = name;
        info.dirInfo.ioVRefNum = volume;
        info.dirInfo.ioFDirIndex = k;
        info.dirInfo.ioDrDirID = folder;
        if (PBGetCatInfoSync(&info)) return;
        if (!(info.hFileInfo.ioFlAttrib & kioFlAttribDirMask)) {
            ++files;
            continue;
        }
        ++folders;
        lost += !leads_back(volume, info.dirInfo.ioDrDirID);
        if (info.dirInfo.ioDrDirID == fsRtDirID) ++again;
        else if (depth < 20) search(volume, info.dirInfo.ioDrDirID, depth + 1);
    }
}

int main(void)
{
    static const char *const made[] = {"disks", "disks/One", "disks/One/Game", "disks/Игры", "disks/Игры/Game"};
    char home[1024], path[1024];
    realpath(getenv("HOME"), home);
    chdir(home);
    for (int k = 0; k < 5; ++k) mkdir(made[k], 0755);
    fclose(fopen("disks/One/Game/a", "w"));
    fclose(fopen("disks/Игры/Game/b", "w"));

    FSRef ref;
    FSSpec spec;
    CInfoPBRec info;
    snprintf(path, sizeof(path), "%s/disks", home);
    FSPathMakeRef((const UInt8 *)path, &ref, NULL);
    FSGetCatalogInfo(&ref, 0, NULL, NULL, &spec, NULL);
    memset(&info, 0, sizeof(info));
    info.dirInfo.ioNamePtr = spec.name;
    info.dirInfo.ioVRefNum = spec.vRefNum;
    info.dirInfo.ioDrDirID = spec.parID;
    int status = PBGetCatInfoSync(&info);
    search(spec.vRefNum, info.dirInfo.ioDrDirID, 0);
    printf("place of the disks %d, begins again %d, ends %d, folders lost %d\n", status, again, folders < 100, lost);
    return 0;
}
