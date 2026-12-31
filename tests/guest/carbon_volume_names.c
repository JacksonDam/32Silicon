// sdk: 10.6
// framework: Carbon
/* Old calls know at most 27 letters of a disk's name, all of Mac Roman. Whatever they give leads back to the disk.
   The disks are folders here, see S32_TEST_VOLUMES. */
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

extern OSErr GetVol(StringPtr name, short *volume); /* left out of the headers, not of the library */
static char disks[1024];

static void c_text(ConstStr255Param from, char *to)
{
    memcpy(to, from + 1, from[0]);
    to[from[0]] = 0;
}

static void p_text(const char *from, Str255 to)
{
    size_t n = strlen(from);
    to[0] = n > 255 ? 255 : n;
    memcpy(to + 1, from, to[0]);
}

static int leads_to(const FSSpec *spec, const char *path)
{
    FSRef ref;
    char found[1024] = "";
    return !FSpMakeFSRef(spec, &ref) && !FSRefMakePath(&ref, (UInt8 *)found, sizeof(found)) && !strcmp(found, path);
}

/* The way old programs make a path: up from the file until the folder is the root */
static int walk(const FSSpec *spec, char *out)
{
    char next[1024];
    CInfoPBRec info;
    Str255 name;
    c_text(spec->name, out);
    long folder = spec->parID;
    for (int up = 0; up < 100; ++up) {
        memset(&info, 0, sizeof(info));
        info.dirInfo.ioNamePtr = name;
        info.dirInfo.ioVRefNum = spec->vRefNum;
        info.dirInfo.ioFDirIndex = -1;
        info.dirInfo.ioDrDirID = folder;
        if (PBGetCatInfoSync(&info)) return 0;
        snprintf(next, sizeof(next), "%.*s:%s", name[0], name + 1, out);
        strcpy(out, next);
        if (info.dirInfo.ioDrDirID == fsRtDirID) return 1;
        folder = info.dirInfo.ioDrParID;
    }
    return 0;
}

static void go_through(const char *name)
{
    char root[1024], file[1024], text[1024] = "";
    FSRef ref;
    FSSpec spec, back;
    FSCatalogInfo catalog;
    Str255 colon;
    snprintf(root, sizeof(root), "%s/%s", disks, name);
    snprintf(file, sizeof(file), "%s/Game/Data.txt", root);

    int status = FSPathMakeRef((const UInt8 *)file, &ref, NULL);
    if (!status) status = FSGetCatalogInfo(&ref, kFSCatInfoVolume, &catalog, NULL, &spec, NULL);
    int walked = walk(&spec, text);
    p_text(text, colon);
    status = FSMakeFSSpec(0, 0, colon, &back);
    printf("%s\n  path: walked %d made %d leads back %d", name, walked, status, leads_to(&back, file));
    char *end = strchr(text, ':');
    printf(", name of the disk fits %d\n", end && end - text <= 27);

    AliasHandle alias = NULL;
    HFSUniStr255 full, target;
    FSAliasInfoBitmap which;
    FSAliasInfo about;
    Str63 short_one;
    FSPathMakeRef((const UInt8 *)root, &ref, NULL);
    FSGetCatalogInfo(&ref, 0, NULL, &full, NULL, NULL);
    FSPathMakeRef((const UInt8 *)file, &ref, NULL);
    status = FSNewAlias(NULL, &ref, &alias);
    status |= FSCopyAliasInfo(alias, NULL, &target, NULL, &which, &about) | GetAliasInfo(alias, asiVolumeName, short_one);
    printf("  alias %d: disk %d %d, startup disk %d\n", status,
           full.length == target.length && !memcmp(full.unicode, target.unicode, full.length * sizeof(UniChar)),
           end && short_one[0] == end - text && !memcmp(short_one + 1, text, short_one[0]), about.volumeIsBootVolume);

    short volume = spec.vRefNum;
    HParamBlockRec block;
    Str255 known = "", again = "";
    memset(&block, 0, sizeof(block));
    block.volumeParam.ioNamePtr = known;
    block.volumeParam.ioVRefNum = volume;
    status = PBHGetVInfoSync(&block);
    c_text(known, text);
    printf("  information %d %d, name fits %d", status, block.volumeParam.ioVRefNum == volume, known[0] > 0 && known[0] <= 27);
    memset(&block, 0, sizeof(block));
    block.volumeParam.ioNamePtr = known;
    block.volumeParam.ioVolIndex = -1;
    status = PBHGetVInfoSync(&block);
    printf(", by name %d %d", status, block.volumeParam.ioVRefNum == volume);
    strcat(text, ":");
    p_text(text, colon);
    status = FSMakeFSSpec(0, 0, colon, &back);
    printf(", root %d %d\n", status, back.vRefNum == volume && back.parID == fsRtParID && leads_to(&back, root));

    struct {
        Str27 name;
        UInt8 behind[36];
    } small;
    struct {
        WDPBRec pb;
        char room[16];
    } vol;
    short v = 0, w = 0;
    long folder = 0;
    int written = 0;
    status = HSetVol(NULL, volume, fsRtDirID);
    for (int call = 0; call < 3; ++call) {
        memset(&small, 0xAA, sizeof(small));
        memset(&vol, 0, sizeof(vol));
        vol.pb.ioNamePtr = small.name;
        if (call == 0) status |= HGetVol(small.name, &v, &folder);
        else if (call == 1) status |= GetVol(small.name, &w);
        else status |= PBHGetVolSync(&vol.pb);
        for (size_t k = 0; k < sizeof(small.behind); ++k) written += small.behind[k] != 0xAA;
        c_text(small.name, text);
        c_text(known, (char *)again);
        status |= strcmp(text, (char *)again) != 0;
    }
    printf("  default: %d, volume %d %d %d, folder %ld %ld, written behind the name %d\n", status, v == volume, w == volume,
           vol.pb.ioVRefNum == volume, folder, vol.pb.ioWDDirID, written);

    long inside = 0, now = 0;
    status = FSMakeFSSpec(volume, fsRtDirID, (StringPtr)"\005:Game", &back);
    status |= HSetVol(NULL, back.vRefNum, back.parID) | HSetVol((StringPtr)"\005:Game", 0, 0) | HGetVol(small.name, &v, &inside);
    status |= HSetVol(NULL, -100, fsRtDirID) | HSetVol(small.name, v, inside) | HGetVol(NULL, &w, &now);
    printf("  set again by name: %d, volume %d folder %d\n", status, w == volume, now == inside && now != folder);
    HSetVol(NULL, volume, fsRtDirID);

    memset(&block, 0, sizeof(block));
    status = PBHGetVInfoSync(&block);
    printf("  volume 0: %d %d", status, block.volumeParam.ioVRefNum == volume);
    snprintf(file, sizeof(file), "%s/Game", root);
    status = FSMakeFSSpec(0, folder, (StringPtr)"\004Game", &back);
    printf(", folder in it %d %d", status, leads_to(&back, file));
    status = FSMakeFSSpec(-100, 0, (StringPtr)"\006System", &back);
    printf(", startup disk %d %d\n", status, leads_to(&back, "/System"));

    DTPBRec desktop;
    char comment[32] = "";
    memset(&desktop, 0, sizeof(desktop));
    desktop.ioVRefNum = volume;
    status = PBDTGetPath(&desktop);
    desktop.ioNamePtr = (StringPtr)"\004Game";
    desktop.ioDirID = fsRtDirID;
    desktop.ioDTBuffer = "good";
    desktop.ioDTReqCount = 4;
    printf("  comment: %d, %d", status, PBDTSetCommentSync(&desktop));
    desktop.ioDTBuffer = comment;
    desktop.ioDTReqCount = sizeof(comment);
    status = PBDTGetCommentSync(&desktop);
    printf(" %d %s", status, comment);
    status = PBDTGetInfoSync(&desktop);
    printf(", its disk %d %d\n", status, desktop.ioVRefNum == volume);

    Boolean enabled = 0;
    short found = 0;
    long directory = 0;
    status = FindFolder(volume, kVolumeRootFolderType, false, &found, &directory);
    printf("  root folder %d %d %ld", status, found == volume, directory);
    status = GetCustomIconsEnabled(volume, &enabled);
    printf(", icons %d %d", status, enabled);
    printf(" %d", (int)SetCustomIconsEnabled(volume, true));
    printf(", none %d\n", GetCustomIconsEnabled(-4000, &enabled));
}

int main(void)
{
    static const char *const names[] = {"Plain", "Dysk zewnętrzny", "Игры", "Игры 2", "Portable External Drive T7 Shield Games Disk",
                                        "Portable External Drive T7 Shield Second Disk", "Disc 1/2"};
    char home[1024], path[1024];
    setvbuf(stdout, NULL, _IONBF, 0);
    realpath(getenv("HOME"), home);
    snprintf(disks, sizeof(disks), "%s/disks", home);
    mkdir(disks, 0755);
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); ++k) {
        char name[256];
        strcpy(name, names[k]);
        for (char *p = name; *p; ++p) *p = *p == '/' ? ':' : *p;
        snprintf(path, sizeof(path), "%s/%s", disks, name);
        mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/%s/Game", disks, name);
        mkdir(path, 0755);
        snprintf(path, sizeof(path), "%s/%s/Game/Data.txt", disks, name);
        FILE *f = fopen(path, "w");
        fclose(f);
        go_through(name);
    }
    return 0;
}
