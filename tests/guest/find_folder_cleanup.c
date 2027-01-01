/* A program writes a script for starting itself again into the folder that is emptied at startup, and gets that folder
   without naming the user's domain. */
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void look(const char *name, short domain)
{
    FSRef ref;
    char path[1024] = "", expected[1024], file[1100], command[2400];
    const char *temporary = getenv("TMPDIR");
    snprintf(expected, sizeof(expected), "%s%sCleanup At Startup", temporary, temporary[strlen(temporary) - 1] == '/' ? "" : "/");
    rmdir(expected);
    OSErr before = FSFindFolder(domain, kChewableItemsFolderType, kDontCreateFolder, &ref);
    OSErr made = FSFindFolder(domain, kChewableItemsFolderType, kCreateFolder, &ref);
    OSErr after = FSFindFolder(domain, kChewableItemsFolderType, kDontCreateFolder, &ref);
    if (!after) FSRefMakePath(&ref, (UInt8 *)path, sizeof(path));
    struct stat a, b;
    int same = !stat(path, &a) && !stat(expected, &b) && a.st_ino == b.st_ino;
    snprintf(file, sizeof(file), "%s/again", path);
    FILE *f = fopen(file, "w");
    if (f) fputs("#!/bin/sh\nexit 7\n", f), fclose(f);
    snprintf(command, sizeof(command), "chmod 777 \"%s\" && \"%s\"", file, file);
    int status = f ? system(command) : -1;
    printf("%s: not made %d, made %d, there %d, in the temporary folder %d, script %d\n", name, before, made, after, same, status >> 8);
    unlink(file);
    rmdir(expected);
}

int main(void)
{
    look("any", 0);
    look("system disk", kOnSystemDisk);
    look("appropriate disk", kOnAppropriateDisk);
    look("system", kSystemDomain);
    look("local", kLocalDomain);
    return 0;
}
