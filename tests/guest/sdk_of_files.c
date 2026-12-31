// sdk: 10.6
// link: -headerpad 64
/* Which SDK a program was linked with: the file says it, or the version of libSystem does. */
#include <CoreFoundation/CoreFoundation.h>
#include <mach-o/loader.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const struct {
    const char *what;
    uint32_t sdk, libsystem;
} files[] = {
    {"SDK 10.7", 0x0a0700, 0}, {"SDK 10.8", 0x0a0800, 0}, {"SDK 10.9 and an older libSystem", 0x0a0900, 125 << 16},
    {"SDK 10.10", 0x0a0a00, 0}, {"SDK 10.13", 0x0a0d00, 0}, {"libSystem of 10.6", 0, 125 << 16 | 2 << 8},
    {"libSystem of 10.7", 0, 159 << 16 | 1 << 8}, {"libSystem of 10.8", 0, 169 << 16 | 3 << 8}, {"libSystem of 10.9", 0, 1197 << 16 | 1 << 8},
};

enum { VERSION_MIN_MACOSX = 0x24 }; /* its command, size, system and SDK */

static int copy_program(const char *from, const char *to, uint32_t sdk, uint32_t libsystem)
{
    FILE *in = fopen(from, "rb"), *out = fopen(to, "wb");
    static union {
        struct mach_header header;
        char bytes[1 << 20];
    } file;
    size_t size = in ? fread(file.bytes, 1, sizeof(file), in) : 0;
    if (!size || size == sizeof(file) || !out) return 1;
    struct load_command *command = (struct load_command *)(&file.header + 1);
    int named = 0;
    for (uint32_t k = 0; k < file.header.ncmds; ++k) {
        struct dylib_command *library = (struct dylib_command *)command;
        if (command->cmd == VERSION_MIN_MACOSX) ((uint32_t *)command)[3] = sdk, named = 1;
        if (command->cmd == LC_LOAD_DYLIB && libsystem && strstr((char *)command + library->dylib.name.offset, "libSystem"))
            library->dylib.current_version = libsystem;
        command = (struct load_command *)((char *)command + command->cmdsize);
    }
    uint32_t minimum[] = {VERSION_MIN_MACOSX, 16, 0x0a0600, sdk};
    if (!named && sdk) {
        memcpy(command, minimum, sizeof(minimum));
        ++file.header.ncmds;
        file.header.sizeofcmds += sizeof(minimum);
    }
    fclose(in);
    return fwrite(file.bytes, 1, size, out) != size || fclose(out) || chmod(to, 0755);
}

static void show(CFStringRef text)
{
    char line[256] = "";
    CFStringGetCString(text, line, sizeof(line), kCFStringEncodingUTF8);
    printf(" %s", line);
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        CFURLRef url = CFURLCreateWithFileSystemPath(NULL, CFSTR("/tmp"), kCFURLPOSIXPathStyle, false);
        CFLocaleRef us = CFLocaleCreate(NULL, CFSTR("en_US"));
        show(CFURLGetString(url));
        show(CFStringCreateWithFormat(NULL, (CFDictionaryRef)us, CFSTR("%d"), 12345));
        printf("\n");
        return 0;
    }
    char path[1024], command[1100];
    snprintf(path, sizeof(path), "%s/program", getenv("TMPDIR"));
    snprintf(command, sizeof(command), "'%s' show", path);
    for (size_t k = 0; k < sizeof(files) / sizeof(files[0]); ++k) {
        remove(path);
        if (copy_program(argv[0], path, files[k].sdk, files[k].libsystem)) return 2;
        printf("%s:", files[k].what);
        fflush(stdout);
        if (system(command)) return 3;
    }
    return 0;
}
