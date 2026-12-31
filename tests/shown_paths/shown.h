#include <limits.h>
#include <stdio.h>
#include <string.h>

static const char *shown;
static int asked, wrong;

static void say(const char *how, const char *path)
{
    ++asked;
    if (path && !strncmp(path, shown, strlen(shown))) return;
    ++wrong;
    printf("%s: %s\n", how, path ? path : "nothing");
}

static void say_name(const char *how, NSString *name) { say(how, [name length] ? [name fileSystemRepresentation] : NULL); }
static void say_url(const char *how, NSURL *url) { say_name(how, [url path]); }

static void say_ref(const char *how, OSStatus error, const FSRef *ref)
{
    char path[PATH_MAX];
    say(how, error || FSRefMakePath(ref, (UInt8 *)path, sizeof(path)) ? NULL : path);
}
