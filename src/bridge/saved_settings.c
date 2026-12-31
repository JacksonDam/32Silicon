#include "bridge.h"
#include "cf.h"
#include "../log.h"

#include <ctype.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <xlocale.h>

/* The two numbers of a size stand a few lines apart in every game's settings looked at, some 150 bytes at most. Those of a table or
   a text can be anywhere. */
enum { LARGEST = 1 << 18, APART = 256, APART_IN_LIST = 1024 };

static int has_both(const char *text, uint32_t width, uint32_t height, int apart)
{
    const char *w = NULL, *h = NULL;
    for (const char *p = text; *p;) {
        if (!isdigit((unsigned char)*p)) {
            ++p;
            continue;
        }
        char *end;
        double value = strtod_l(p, &end, NULL);
        if (value == width) w = p;
        if (value == height) h = p;
        if (w && h && labs(w - h) <= apart) return 1;
        p = end;
    }
    return 0;
}

static int list_has_both(CFPropertyListRef list, uint32_t width, uint32_t height)
{
    CFDataRef xml = CFPropertyListCreateData(NULL, list, kCFPropertyListXMLFormat_v1_0, 0, NULL);
    char *text = xml ? strndup((const char *)CFDataGetBytePtr(xml), (size_t)CFDataGetLength(xml)) : NULL;
    int found = text && has_both(text, width, height, APART_IN_LIST);
    free(text);
    if (xml) CFRelease(xml);
    return found;
}

static int file_has_both(const char *path, uint32_t width, uint32_t height)
{
    struct stat st;
    int fd = open(path, O_RDONLY | O_NONBLOCK), found = 0;
    if (fd < 0) return 0;
    char *text = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= LARGEST ? malloc((size_t)st.st_size + 1) : NULL;
    ssize_t n = text ? read(fd, text, (size_t)st.st_size) : 0;
    close(fd);
    if (n > 8 && !memcmp(text, "bplist", 6)) {
        CFDataRef data = CFDataCreate(NULL, (const UInt8 *)text, n);
        CFPropertyListRef list = CFPropertyListCreateWithData(NULL, data, 0, NULL, NULL);
        found = list && list_has_both(list, width, height);
        if (list) CFRelease(list);
        CFRelease(data);
    } else if (n > 0) {
        size_t length = 0; /* UTF-16 without its zeros is as good */
        for (ssize_t k = 0; k < n; ++k)
            if (text[k]) text[length++] = text[k];
        text[length] = 0;
        found = has_both(text, width, height, APART);
    }
    free(text);
    return found;
}

/* AppKit's keys hold the frames of windows and screens */
static int preferences_have_both(uint32_t width, uint32_t height)
{
    CFArrayRef keys = s32_prefs_copy_key_list(kCFPreferencesCurrentApplication, kCFPreferencesCurrentUser, kCFPreferencesAnyHost);
    CFMutableDictionaryRef values = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    for (CFIndex k = 0; keys && k < CFArrayGetCount(keys); ++k) {
        CFStringRef key = CFArrayGetValueAtIndex(keys, k);
        CFPropertyListRef value = CFStringHasPrefix(key, CFSTR("NS")) ? NULL : s32_prefs_copy_app_value(key, kCFPreferencesCurrentApplication);
        if (value) CFDictionarySetValue(values, key, value), CFRelease(value);
    }
    int found = list_has_both(values, width, height);
    CFRelease(values);
    if (keys) CFRelease(keys);
    return found;
}

int s32_settings_name(uint32_t width, uint32_t height)
{
    int found = preferences_have_both(width, height);
    char *path;
    for (unsigned k = 0; !found && (path = s32_settings_file(k)); ++k) {
        found = file_has_both(path, width, height);
        if (found) s32_debug("display: %s names the whole screen's %ux%u", path, width, height);
        free(path);
    }
    return found;
}
