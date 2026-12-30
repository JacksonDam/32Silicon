// sdk: 10.6
#import <Cocoa/Cocoa.h>
#include <Carbon/Carbon.h>
#include <fts.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/attr.h>
#include <sys/stat.h>
#include <sys/vnode.h>
#include <unistd.h>

/* The folder of an exported app goes by a link. The program is to see a folder there, whichever way it asks. */
static const char *kind(NSDictionary *attributes)
{
    NSString *type = [attributes fileType];
    return [type isEqualToString:NSFileTypeSymbolicLink] ? "link" : [type isEqualToString:NSFileTypeDirectory] ? "folder" : "neither";
}

static const char *launch_services(OSStatus error, const LSItemInfoRecord *info)
{
    int link = (info->flags & (kLSItemInfoIsSymlink | kLSItemInfoIsAliasFile)) != 0, folder = (info->flags & kLSItemInfoIsContainer) != 0;
    return error ? "error" : link && !folder ? "link" : folder && !link ? "folder" : "neither";
}

static int below(NSArray *urls, const char *path)
{
    int count = 0;
    for (NSURL *url in urls) count += !strncmp([[url path] fileSystemRepresentation], path, strlen(path));
    return count;
}

static void look(const char *how, const char *path)
{
    NSFileManager *files = [NSFileManager defaultManager];
    NSString *name = [files stringWithFileSystemRepresentation:path length:strlen(path)];
    NSURL *url = [NSURL fileURLWithPath:name isDirectory:YES];
    NSError *error = nil;
    char target[PATH_MAX];
    struct stat st;
    printf("%s\n", how);
    printf("  lstat %s, readlink %s\n", lstat(path, &st) ? "error" : S_ISLNK(st.st_mode) ? "link" : "folder",
           readlink(path, target, sizeof(target)) < 0 ? "none" : "found");

    struct attrlist list = {ATTR_BIT_MAP_COUNT, 0, ATTR_CMN_NAME | ATTR_CMN_OBJTYPE, 0, 0, 0, 0};
    struct {
        uint32_t length;
        attrreference_t name;
        fsobj_type_t type;
        char text[256];
    } got;
    memset(&got, 0, sizeof(got));
    int r = getattrlist(path, &list, &got, sizeof(got), FSOPT_NOFOLLOW);
    printf("  getattrlist %s, name %s\n", r ? "error" : got.type == VLNK ? "link" : got.type == VDIR ? "folder" : "neither",
           (char *)&got.name + got.name.attr_dataoffset);

    printf("  attributes %s, %s\n", kind([files attributesOfItemAtPath:name error:NULL]), kind([files fileAttributesAtPath:name traverseLink:NO]));
    NSString *end = [files destinationOfSymbolicLinkAtPath:name error:&error];
    NSError *reason = [[error userInfo] objectForKey:NSUnderlyingErrorKey];
    printf("  destination %s, error %d %d, %s\n", end ? "found" : "none", end ? 0 : (int)[error code], end ? 0 : (int)[reason code],
           [files pathContentOfSymbolicLinkAtPath:name] ? "found" : "none");

    FSRef ref;
    Boolean alias = 0, folder = 0;
    LSItemInfoRecord info;
    FSPathMakeRefWithOptions((const UInt8 *)path, kFSPathMakeRefDoNotFollowLeafSymlink, &ref, NULL);
    OSErr failed = FSIsAliasFile(&ref, &alias, &folder);
    printf("  FSIsAliasFile %s", failed ? "error" : alias ? "link" : folder ? "folder" : "neither");
    memset(&info, 0, sizeof(info));
    printf(", LSCopyItemInfoForRef %s", launch_services(LSCopyItemInfoForRef(&ref, kLSRequestBasicFlagsOnly, &info), &info));
    memset(&info, 0, sizeof(info));
    printf(", LSCopyItemInfoForURL %s\n", launch_services(LSCopyItemInfoForURL((CFURLRef)url, kLSRequestBasicFlagsOnly, &info), &info));

    char *roots[] = {(char *)path, NULL};
    FTS *walk = fts_open(roots, FTS_PHYSICAL | FTS_NOCHDIR, NULL);
    int first = -1, count = 0, inside = 0;
    for (FTSENT *e; (e = fts_read(walk)); ++count) {
        if (!count) first = e->fts_info;
        inside += !strncmp(e->fts_path, path, strlen(path));
    }
    fts_close(walk);
    printf("  fts %s, %d entries, %d below the path\n", first == FTS_SL ? "link" : first == FTS_D ? "folder" : "neither", count, inside);

    NSArray *items = [files contentsOfDirectoryAtURL:url includingPropertiesForKeys:nil options:0 error:NULL];
    NSArray *all = [[files enumeratorAtURL:url includingPropertiesForKeys:nil options:0 errorHandler:nil] allObjects];
    NSString *file = [name stringByAppendingPathComponent:@"a.txt"];
    printf("  resolved in %s, %s\n", [[[[file stringByResolvingSymlinksInPath] stringByDeletingLastPathComponent] lastPathComponent] UTF8String],
           [[[[[[NSURL fileURLWithPath:file] URLByResolvingSymlinksInPath] path] stringByDeletingLastPathComponent] lastPathComponent] UTF8String]);
    printf("  URLs in it %d, %d below the path; all %d, %d\n", (int)[items count], below(items, path), (int)[all count], below(all, path));
}

int main(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    char at[] = "/tmp/shown_folder_links.XXXXXX", base[PATH_MAX], real[PATH_MAX], sub[PATH_MAX], shown[PATH_MAX], other[PATH_MAX], file[PATH_MAX];
    if (!mkdtemp(at) || !realpath(at, base)) return 1;
    snprintf(real, sizeof(real), "%s/Folder", base);
    snprintf(sub, sizeof(sub), "%s/sub", real);
    snprintf(shown, sizeof(shown), "%s/1a2b3c4d", base);
    snprintf(other, sizeof(other), "%s/other", base);
    mkdir(real, 0755);
    mkdir(sub, 0755);
    symlink(real, shown);
    symlink(real, other);
    snprintf(file, sizeof(file), "%s/a.txt", real);
    fclose(fopen(file, "w"));
    snprintf(file, sizeof(file), "%s/b.txt", sub);
    fclose(fopen(file, "w"));

    look("a folder", real);
    setenv("S32_GUEST_FOLDER", real, 1);
    setenv("S32_SHOWN_FOLDER", shown, 1);
    look("the folder of an exported app", shown);
    look("another link", other);

    unlink(file);
    snprintf(file, sizeof(file), "%s/a.txt", real);
    unlink(file);
    rmdir(sub);
    rmdir(real);
    unlink(shown);
    unlink(other);
    rmdir(base);
    [pool drain];
    return 0;
}
