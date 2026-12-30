// sdk: 10.6
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static char root[512];
static ResFileRefNum before;

static void make_file(const char *folder, const char *name, int id, int value)
{
    char path[1024];
    FSRef parent, file;
    ResFileRefNum refnum = -1;
    UniChar text[64];
    for (size_t k = 0; k < strlen(name); ++k)
        text[k] = name[k];
    snprintf(path, sizeof(path), "%s/%s", root, folder);
    FSPathMakeRef((const UInt8 *)path, &parent, NULL);
    OSErr made = FSCreateResourceFile(&parent, strlen(name), text, 0, NULL, 0, NULL, &file, NULL);
    OSErr opened = FSOpenResourceFile(&file, 0, NULL, fsRdWrPerm, &refnum);
    if (made || opened) printf("%s: %d %d\n", name, made, opened);
    int ids[] = {id, 200};
    for (int k = 0; k < 2; ++k) {
        Handle h = NewHandle(sizeof(int));
        memcpy(*h, &value, sizeof(int));
        AddResource(h, 'Test', ids[k], (const UInt8 *)"");
    }
    CloseResFile(refnum);
}

static void make_folder(const char *name)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/%s", root, name);
    mkdir(path, 0755);
}

static CFBundleRef make_bundle(const char *name, const char *executable, int plain, const char *localized)
{
    char folder[512], path[1024];
    snprintf(folder, sizeof(folder), "%s.bundle", name);
    make_folder(folder);
    strlcat(folder, "/Contents", sizeof(folder));
    make_folder(folder);
    snprintf(path, sizeof(path), "%s/%s/Info.plist", root, folder);
    FILE *f = fopen(path, "w");
    fprintf(f, "<?xml version=\"1.0\"?><plist version=\"1.0\"><dict><key>CFBundleIdentifier</key><string>example.%s</string>", name);
    if (executable) fprintf(f, "<key>CFBundleExecutable</key><string>%s</string>", executable);
    fprintf(f, "</dict></plist>");
    fclose(f);
    strlcat(folder, "/Resources", sizeof(folder));
    make_folder(folder);
    snprintf(path, sizeof(path), "%s.rsrc", executable ? executable : name);
    if (plain) make_file(folder, path, 128, 1);
    strlcat(folder, "/en.lproj", sizeof(folder));
    make_folder(folder);
    if (localized) make_file(folder, localized, 129, 2);
    snprintf(path, sizeof(path), "%s/%s.bundle", root, name);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, strlen(path), true);
    CFBundleRef bundle = CFBundleCreate(NULL, url);
    CFRelease(url);
    return bundle;
}

static int value_of(Handle h) { return h && *h ? **(int **)h : 0; }

static int above(void)
{
    ResFileRefNum refnum = 0;
    int count = 0;
    if (GetTopResourceFile(&refnum)) return 0;
    while (refnum > 0 && refnum != before && count < 20) {
        ResFileRefNum next = 0;
        ++count;
        if (GetNextResourceFile(refnum, &next)) break;
        refnum = next;
    }
    return count;
}

static void look(ResFileRefNum refnum)
{
    printf("  %d more file(s), current %d, %d resources:", above(), CurResFile() == refnum, Count1Resources('Test'));
    for (int k = 1; k <= Count1Resources('Test'); ++k)
        printf(" %d", value_of(Get1IndResource('Test', k)));
    printf(", by ID:");
    for (int id = 128; id <= 200; id += id == 128 ? 1 : 71)
        printf(" %d %d", value_of(GetResource('Test', id)), value_of(Get1Resource('Test', id)));
    printf("\n");
}

static void show(const char *title, CFBundleRef bundle)
{
    printf("%s\n", title);
    CFBundleRefNum map = CFBundleOpenBundleResourceMap(bundle);
    printf(" map %d error %d\n", map > 0, ResError());
    if (map > 0) {
        look(map);
        Handle h = GetResource('Test', 129);
        if (h) {
            ResFileRefNum home = HomeResFile(h);
            UseResFile(before);
            UseResFile(home);
            printf("  home of the localized one is the map %d, and using it uses the map %d\n", home == map, CurResFile() == map);
        }
        CFBundleRefNum again = CFBundleOpenBundleResourceMap(bundle);
        printf("  opened again, another number %d, %d more files\n", again > 0 && again != map, above());
        CFBundleCloseBundleResourceMap(bundle, again);
        printf("  closed, current %d\n", CurResFile() == map);
        CFBundleCloseBundleResourceMap(bundle, map);
        printf("  closed, current %d, %d more files\n", CurResFile() == before, above());
    }
    CFBundleRefNum plain = 77, localized = 78;
    SInt32 error = CFBundleOpenBundleResourceFiles(bundle, &plain, &localized);
    printf(" files %d: plain %d localized %d\n", (int)error, plain > 0 ? 1 : plain, localized > 0 ? 1 : localized);
    if (!error) {
        look(localized > 0 ? localized : plain);
        if (localized > 0) CFBundleCloseBundleResourceMap(bundle, localized);
        if (plain > 0) CFBundleCloseBundleResourceMap(bundle, plain);
        printf("  closed, current %d, %d more files\n", CurResFile() == before, above());
    }
}

int main(void)
{
    snprintf(root, sizeof(root), "%s/bundles", getenv("TMPDIR"));
    mkdir(root, 0755);
    static const UniChar name[] = {'b', 'a', 's', 'e'};
    FSRef folder, file;
    FSPathMakeRef((const UInt8 *)root, &folder, NULL);
    FSCreateResourceFile(&folder, 4, name, 0, NULL, 0, NULL, &file, NULL);
    printf("base %d\n", FSOpenResourceFile(&file, 0, NULL, fsRdWrPerm, &before));
    show("a plain file", make_bundle("Plain", "Program", 1, NULL));
    show("a localized file", make_bundle("Localized", "Program", 0, "Localized.rsrc"));
    show("both", make_bundle("Both", "Program", 1, "Localized.rsrc"));
    show("a file of the program's name in a language", make_bundle("Named", "Program", 0, "Program.rsrc"));
    show("two of that name", make_bundle("Twice", "Program", 1, "Program.rsrc"));
    show("a bundle without a program", make_bundle("Empty", NULL, 1, NULL));
    show("no resource files", make_bundle("None", "Program", 0, NULL));
    return 0;
}
