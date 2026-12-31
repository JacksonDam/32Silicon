/* A disk image that a program attaches in a shell command shows no window in the Finder, which would take the front from it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static void run(const char *command)
{
    char line[512];
    printf("[%s]\n", command);
    fflush(stdout);
    system(command);
    FILE *f = popen(command, "r");
    while (f && fgets(line, sizeof(line), f)) printf("  read: %s", line);
    pclose(f);
}

int main(void)
{
    char tool[1024], path[4096];
    snprintf(tool, sizeof(tool), "%s/hdiutil", getenv("TMPDIR"));
    FILE *f = fopen(tool, "w");
    fputs("#!/bin/sh\nfor each; do printf '<%s> ' \"$each\"; done\necho\n", f);
    fclose(f);
    chmod(tool, 0755);
    snprintf(path, sizeof(path), "%s:%s", getenv("TMPDIR"), getenv("PATH"));
    setenv("PATH", path, 1);
    run("hdiutil attach -noverify -noautoopen \"/a folder/Data.dmg\"");
    run("cd / && hdiutil mount it\\'s.dmg | cat; echo attach");
    run("NAME=x hdiutil attach a.dmg -autoopen; hdiutil attach b.dmg");
    run("hdiutil attach -nobrowse a.dmg");
    run("hdiutil attach -autoopenro a.dmg && hdiutil 'attach' b.dmg 2>/dev/null");
    run("hdiutil detach /Volumes/attach");
    run("hdiutil info attach");
    run("echo hdiutil attach a.dmg");
    return 0;
}
