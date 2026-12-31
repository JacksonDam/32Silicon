#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#pragma clang diagnostic ignored "-Wpointer-sign"
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void name_line(const char *label, ConstStr255Param name)
{
    printf("%s %.*s\n", label, name[0], (const char *)name + 1);
}

static const char *tail(const FSSpec *spec, char *buffer)
{
    FSRef ref;
    buffer[0] = 0;
    if (FSpMakeFSRef(spec, &ref) || FSRefMakePath(&ref, (UInt8 *)buffer, 1024)) return "?";
    const char *last = strrchr(buffer, '/');
    return last ? last + 1 : buffer;
}

/* The disk of these files is shown as the startup disk, so that the answers are the same wherever the temporary folder is. */
static int shown(short volume, short of_files) { return volume == of_files ? -100 : volume; }

int main(void)
{
    char base[1024], path[1024];
    snprintf(base, sizeof(base), "%s/fsspec-test", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
    mkdir(base, 0755);

    FSRef dir_ref;
    FSCatalogInfo info;
    FSSpec dir_spec;
    OSErr err = FSPathMakeRef((const UInt8 *)base, &dir_ref, NULL);
    err = err ? err : FSGetCatalogInfo(&dir_ref, kFSCatInfoNodeID | kFSCatInfoVolume, &info, NULL, &dir_spec, NULL);
    long dir_id = (long)info.nodeID;
    printf("catalog %d volume %d dir id ok %d\n", err, shown(info.volume, dir_spec.vRefNum), dir_id >= 16);
    name_line("dir spec name", dir_spec.name);

    FSSpec note;
    err = FSMakeFSSpec(-100, dir_id, "\011note.text", &note);
    printf("missing %d parent ok %d\n", err, note.parID == dir_id);
    name_line("spec name", note.name);
    printf("create %d\n", FSpCreate(&note, 'S32c', 'TEXT', smSystemScript));
    printf("existing %d\n", FSMakeFSSpec(-100, dir_id, "\011note.text", &note));
    FInfo finder;
    err = FSpGetFInfo(&note, &finder);
    printf("finder info %d type %.4s creator %.4s\n", err, (char *)&(OSType){CFSwapInt32HostToBig(finder.fdType)},
           (char *)&(OSType){CFSwapInt32HostToBig(finder.fdCreator)});
    finder.fdType = 'TXT2';
    printf("set finder info %d\n", FSpSetFInfo(&note, &finder));
    FSpGetFInfo(&note, &finder);
    printf("type now %.4s\n", (char *)&(OSType){CFSwapInt32HostToBig(finder.fdType)});

    short ref = 0;
    printf("open %d\n", FSpOpenDF(&note, fsRdWrPerm, &ref));
    long count = 5;
    err = FSWrite(ref, &count, "hello");
    printf("write %d count %ld\n", err, count);
    SetFPos(ref, fsFromStart, 0);
    char buffer[8] = {0};
    count = 5;
    err = FSRead(ref, &count, buffer);
    long eof = 0;
    GetEOF(ref, &eof);
    printf("read %d %s eof %ld\n", err, buffer, eof);
    Str255 fcb_name;
    FCBPBRec fcb;
    memset(&fcb, 0, sizeof(fcb));
    fcb.ioRefNum = ref;
    fcb.ioNamePtr = fcb_name;
    err = PBGetFCBInfoSync(&fcb);
    printf("fcb %d parent ok %d eof %ld\n", err, fcb.ioFCBParID == dir_id, (long)fcb.ioFCBEOF);
    name_line("fcb name", fcb_name);
    printf("close %d\n", FSClose(ref));

    FSSpec folder;
    printf("folder missing %d\n", FSMakeFSSpec(-100, dir_id, "\006folder", &folder));
    long folder_id = 0;
    err = FSpDirCreate(&folder, smSystemScript, &folder_id);
    printf("dir create %d new id ok %d\n", err, folder_id >= 16 && folder_id != dir_id);
    FSSpec itself;
    err = FSMakeFSSpec(-100, folder_id, "\000", &itself);
    printf("folder by id %d parent ok %d\n", err, itself.parID == dir_id);
    name_line("folder name", itself.name);
    printf("finder info of folder %d\n", FSpGetFInfo(&folder, &finder));

    for (short index = 1; index <= 3; ++index) {
        CInfoPBRec pb;
        Str255 item;
        memset(&pb, 0, sizeof(pb));
        pb.hFileInfo.ioNamePtr = item;
        pb.hFileInfo.ioVRefNum = -100;
        pb.hFileInfo.ioDirID = dir_id;
        pb.hFileInfo.ioFDirIndex = index;
        err = PBGetCatInfoSync(&pb);
        if (err) {
            printf("index %d err %d\n", index, err);
            continue;
        }
        int directory = (pb.hFileInfo.ioFlAttrib & kioFlAttribDirMask) != 0;
        printf("index %d %.*s directory %d", index, item[0], (const char *)item + 1, directory);
        if (directory) printf(" id ok %d\n", pb.dirInfo.ioDrDirID == folder_id);
        else printf(" length %ld\n", (long)pb.hFileInfo.ioFlLgLen);
    }

    printf("rename %d\n", FSpRename(&note, "\010memo.txt"));
    printf("old name %d\n", FSMakeFSSpec(-100, dir_id, "\011note.text", &note));
    FSSpec memo;
    printf("new name %d\n", FSMakeFSSpec(-100, dir_id, "\010memo.txt", &memo));
    printf("path ends %s\n", tail(&memo, path));

    HParamBlockRec volume;
    Str255 volume_name;
    memset(&volume, 0, sizeof(volume));
    volume.volumeParam.ioNamePtr = volume_name;
    volume.volumeParam.ioVRefNum = -100;
    err = PBHGetVInfoSync(&volume);
    printf("volume info %d refnum %d named %d\n", err, volume.volumeParam.ioVRefNum, volume_name[0] > 0);

    short found_volume = 0;
    long found_dir = 0;
    err = FindFolder(kUserDomain, kPreferencesFolderType, kDontCreateFolder, &found_volume, &found_dir);
    FSSpec prefs;
    OSErr made = FSMakeFSSpec(found_volume, found_dir, "\000", &prefs);
    printf("find folder %d volume %d spec %d\n", err, shown(found_volume, prefs.vRefNum), made);
    name_line("preferences", prefs.name);

    FSRef memo_ref;
    FSpMakeFSRef(&memo, &memo_ref);
    AliasHandle alias = NULL;
    printf("alias %d\n", FSNewAliasMinimal(&memo_ref, &alias));
    Boolean is_alias = true, is_folder = true;
    printf("is alias file %d %d %d\n", FSIsAliasFile(&memo_ref, &is_alias, &is_folder), is_alias, is_folder);
    FSpRename(&memo, "\011moved.txt");
    FSRef resolved;
    Boolean changed = false;
    err = FSResolveAlias(NULL, alias, &resolved, &changed);
    FSRefMakePath(&resolved, (UInt8 *)path, sizeof(path));
    printf("resolve after rename %d ends %s\n", err, strrchr(path, '/') ? strrchr(path, '/') + 1 : path);

    FSSpec resources;
    FSMakeFSSpec(-100, dir_id, "\010res.file", &resources);
    FSpCreateResFile(&resources, 'S32c', 'rsrc', smSystemScript);
    printf("create res file %d\n", ResError());
    short res_ref = FSpOpenResFile(&resources, fsRdWrPerm);
    printf("open res file %d\n", res_ref > 0);
    Handle data = NewHandle(4);
    memcpy(*data, "DATA", 4);
    AddResource(data, 'TEST', 128, "\004name");
    printf("add resource %d\n", ResError());
    UpdateResFile(res_ref);
    CloseResFile(res_ref);
    res_ref = FSpOpenResFile(&resources, fsRdPerm);
    UseResFile(res_ref);
    Handle again = Get1IndResource('TEST', 1);
    short id = 0;
    ResType type = 0;
    Str255 res_name;
    if (again) GetResInfo(again, &id, &type, res_name);
    printf("reopened count %d found %d size %ld bytes %.4s id %d\n", Count1Resources('TEST'), again != NULL,
           again ? (long)GetHandleSize(again) : 0L, again ? *again : "", id);
    if (again) name_line("resource name", res_name);
    CloseResFile(res_ref);

    FSSpec moved;
    FSMakeFSSpec(-100, dir_id, "\011moved.txt", &moved);
    printf("delete %d %d %d\n", FSpDelete(&moved), FSpDelete(&folder), FSpDelete(&resources));
    printf("gone %d\n", FSMakeFSSpec(-100, dir_id, "\011moved.txt", &moved));
    rmdir(base);
    return 0;
}
