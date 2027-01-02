// sdk: 10.6
#include <CoreServices/CoreServices.h>
#include <stdio.h>
#include <string.h>

CFStringRef CFCopySystemVersionString(void);
CFDictionaryRef _CFCopySystemVersionDictionary(void);

static void show(const char *what, CFStringRef text)
{
    char out[128] = "none";
    if (text) CFStringGetCString(text, out, sizeof(out), kCFStringEncodingUTF8);
    printf("%s: %s\n", what, out);
}

int main(void)
{
    SInt32 v = 0, major = 0, minor = 0, bugfix = 0;
    Gestalt(gestaltSystemVersion, &v);
    Gestalt(gestaltSystemVersionMajor, &major);
    Gestalt(gestaltSystemVersionMinor, &minor);
    Gestalt(gestaltSystemVersionBugFix, &bugfix);
    printf("sysv %x, %d.%d.%d\n", (unsigned)v, (int)major, (int)minor, (int)bugfix);
    FILE *f = fopen("/System/Library/CoreServices/SystemVersion.plist", "r");
    char line[256];
    int next = 0;
    while (f && fgets(line, sizeof(line), f)) {
        if (next) {
            printf("plist %s", strchr(line, '<'));
            next = 0;
        }
        if (strstr(line, "<key>ProductVersion</key>") || strstr(line, "<key>ProductBuildVersion</key>")) next = 1;
    }
    if (f) fclose(f);
    show("string", CFCopySystemVersionString());
    CFDictionaryRef all = _CFCopySystemVersionDictionary();
    show("name", CFDictionaryGetValue(all, CFSTR("ProductName")));
    show("version", CFDictionaryGetValue(all, CFSTR("ProductVersion")));
    show("build", CFDictionaryGetValue(all, CFSTR("ProductBuildVersion")));
    return 0;
}
