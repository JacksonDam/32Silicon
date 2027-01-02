// sdk: 10.6
// The log says what is mounted where the program has attached a disk image, and says it again when the program shows a message.
// An hdiutil of the test takes the place of the one of macOS: no disk is attached. /dev and the disk that macOS starts from are always there.
#include <Carbon/Carbon.h>
#include <dirent.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void attach(const char *folder, const char *answer, const char *output)
{
    char command[4096];
    snprintf(command, sizeof(command), "ANSWER='%s' hdiutil attach -noverify -plist -nobrowse -mountpoint %s Data\\ 1.dmg %s", answer, folder, output);
    if (system(command)) printf("failed\n");
}

static int act(const char *folder)
{
    char output[1200], disk[1200], start_disk[1200];
    snprintf(output, sizeof(output), "> \"%s/the answer\" 2>/dev/null", folder);
    snprintf(disk, sizeof(disk), "\"%s/Game Data\"/Pack.data", folder);
    attach("/dev", "mounted at /dev", output);
    attach(disk, "", output);
    snprintf(start_disk, sizeof(start_disk), "\"%s/Start\"", folder);
    attach(start_disk, "mounted at Start", output);
    attach(disk, "", "> /dev/null 2>&1");
    attach("Game\\ Data", "", output);
    FSRef ref;
    if (opendir("Closed") || !FSPathMakeRef((const UInt8 *)"Closed/file", &ref, NULL)) return 8;
    CFOptionFlags answer;
    CFUserNotificationDisplayAlert(0, kCFUserNotificationStopAlertLevel, NULL, NULL, NULL, CFSTR("Can't find the data"), CFSTR("Install it again."), NULL, NULL, NULL, &answer);
    return 7;
}

int main(int argc, char **argv)
{
    if (argc == 2) return act(argv[1]);
    char runtime[1024] = "", folder[1024], command[4096], path[1200], line[4096];
    FILE *f = popen("ps -o comm= -p $PPID", "r");
    if (!f || !fgets(runtime, sizeof(runtime), f)) return 1;
    pclose(f);
    runtime[strcspn(runtime, "\n")] = 0;
    if (!realpath(getenv("TMPDIR"), path)) return 2;
    snprintf(folder, sizeof(folder), "%s/Disk game", path);
    snprintf(command, sizeof(command), "mkdir -p '%s/32Silicon' && cp '%s' '%s/32Silicon/game' && ln -s '%s' '%s/game'", folder, argv[0], folder, runtime, folder);
    if (system(command) || chdir(folder)) return 3;
    mkdir("bin", 0755);
    mkdir("Game Data", 0755);
    mkdir("Game Data/Pack.data", 0755);
    glob_t found = {0};
    glob("/System/Volumes/Preboot/*/restore/SystemVersion.plist", 0, NULL, &found);
    glob("/System/Volumes/Preboot/*/System/Library/CoreServices/SystemVersion.plist", GLOB_APPEND, NULL, &found);
    if (!found.gl_pathc) return 4;
    *strrchr(found.gl_pathv[0], '/') = 0;
    symlink(found.gl_pathv[0], "Start");
    mkdir("Closed", 0755);
    f = fopen("bin/hdiutil", "w");
    fprintf(f, "#!/bin/sh\necho \"$ANSWER\"\n");
    fclose(f);
    chmod("bin/hdiutil", 0755);
    fclose(fopen("Closed/file", "w"));
    chmod("Closed", 0);
    snprintf(path, sizeof(path), "%s/bin:%s", folder, getenv("PATH"));
    setenv("PATH", path, 1);
    unsetenv("S32_NO_LOG_FILE");
    unsetenv("S32_RECORD");
    unsetenv("S32_RECORD_PID");
    snprintf(command, sizeof(command), "'%s/game' '%s' 2>/dev/null", folder, folder);
    fflush(stdout);
    int status = system(command);
    chmod("Closed", 0755);
    printf("ended with %d\n", WEXITSTATUS(status));
    snprintf(path, sizeof(path), "%s/Library/Logs/32Silicon/Disk game.log", getenv("HOME"));
    f = fopen(path, "r");
    while (f && fgets(line, sizeof(line), f)) {
        char *text = strstr(line, "32silicon: "), *count;
        if (!text || (!strstr(text, "disk") && !strstr(text, "answer in") && !strstr(text, "message") && !strstr(text, "could not read"))) continue;
        if (strstr(text, "the program ran")) continue;
        if ((count = strstr(text, " items: ")) && atoi(strstr(text, " has ") + 5) > 1) strcpy(strstr(text, " has "), " has many items\n");
        char *says = strstr(text, " says: ");
        if (says) {
            printf("a property list on that disk says %s\n", strlen(says) > 30 ? "what it holds" : says);
            continue;
        }
        char *place = strstr(text, folder);
        if (place) memmove(place, place + strlen(folder) + 1, strlen(place + strlen(folder)));
        printf("%s", text + 11);
    }
    return 0;
}
