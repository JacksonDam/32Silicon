#include <CoreFoundation/CoreFoundation.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

#define APP CFSTR("com.example.s32.installed")

static void show(const char *what, CFPropertyListRef v)
{
    char text[100] = "nothing";
    if (v) CFStringGetCString(v, text, sizeof(text), kCFStringEncodingUTF8);
    printf("%s: %s\n", what, text);
    if (v) CFRelease(v);
}

int main(void)
{
    char path[1024];
    const char *tmp = getenv("TMPDIR");
    snprintf(path, sizeof(path), "%s/s32 installed", tmp ? tmp : "/tmp");
    mkdir(path, 0755);
    setenv("S32_INSTALL_ROOT", path, 1);
    snprintf(path, sizeof(path), "%s/s32 installed/Library", tmp ? tmp : "/tmp");
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/s32 installed/Library/Preferences", tmp ? tmp : "/tmp");
    mkdir(path, 0755);
    snprintf(path, sizeof(path), "%s/s32 installed/Library/Preferences/com.example.s32.installed.plist", tmp ? tmp : "/tmp");
    FILE *f = fopen(path, "w");
    fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict><key>Mode</key><string>from the installer</string>"
          "<key>Place</key><string>for everyone</string></dict></plist>\n", f);
    fclose(f);
    show("everyone, this Mac", CFPreferencesCopyValue(CFSTR("Mode"), APP, kCFPreferencesAnyUser, kCFPreferencesCurrentHost));
    show("this user", CFPreferencesCopyValue(CFSTR("Mode"), APP, kCFPreferencesCurrentUser, kCFPreferencesAnyHost));
    show("all places", CFPreferencesCopyAppValue(CFSTR("Mode"), APP));
    CFPreferencesSetAppValue(CFSTR("Mode"), CFSTR("from the user"), APP);
    show("all places after a change", CFPreferencesCopyAppValue(CFSTR("Mode"), APP));
    show("everyone after a change", CFPreferencesCopyValue(CFSTR("Mode"), APP, kCFPreferencesAnyUser, kCFPreferencesCurrentHost));
    show("another key", CFPreferencesCopyAppValue(CFSTR("Place"), APP));
    show("a missing key", CFPreferencesCopyAppValue(CFSTR("Nowhere"), APP));
    CFPreferencesSetAppValue(CFSTR("Mode"), NULL, APP);
    show("all places after the change is taken back", CFPreferencesCopyAppValue(CFSTR("Mode"), APP));
    remove(path);
    return 0;
}
