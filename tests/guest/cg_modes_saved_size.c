// framework: ApplicationServices
#include <ApplicationServices/ApplicationServices.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* The list of modes ends below the camera, but a program whose settings name the whole screen finds that size in it. */
static int number(CFDictionaryRef mode, CFStringRef key)
{
    int value = 0;
    CFNumberGetValue(CFDictionaryGetValue(mode, key), kCFNumberIntType, &value);
    return value;
}

static void list(const char *when)
{
    CGDirectDisplayID display = CGMainDisplayID();
    CFArrayRef old = CGDisplayAvailableModes(display), modes = CGDisplayCopyAllDisplayModes(display, NULL);
    CFDictionaryRef last = CFArrayGetValueAtIndex(old, CFArrayGetCount(old) - 1);
    size_t width = 0, height = 0;
    int whole = 0;
    for (CFIndex k = 0; k < CFArrayGetCount(modes); ++k) {
        CGDisplayModeRef mode = (CGDisplayModeRef)CFArrayGetValueAtIndex(modes, k);
        if (CGDisplayModeGetHeight(mode) > height) width = CGDisplayModeGetWidth(mode), height = CGDisplayModeGetHeight(mode);
        whole += CGDisplayModeGetHeight(mode) == 1080 && CGDisplayModeGetWidth(mode) == 1670;
    }
    printf("%s: last %dx%d, largest %dx%d, whole points %d\n", when, number(last, kCGDisplayWidth), number(last, kCGDisplayHeight), (int)width, (int)height, whole != 0);
    CFRelease(modes);
}

static void write_file(const char *path, const void *bytes, size_t size)
{
    FILE *f = fopen(path, "w");
    fwrite(bytes, 1, size, f);
    fclose(f);
}

static void ask(const char *program, const char *what)
{
    char command[2048];
    fflush(stdout);
    snprintf(command, sizeof(command), "'%s' %s", program, what);
    system(command);
}

int main(int argc, char **argv)
{
    char path[1024], other[1024], line[256];
    snprintf(path, sizeof(path), "%s/Library/Application Support/Publisher/Game", getenv("HOME"));
    if (argc == 1) {
        for (char *p = path + strlen(getenv("HOME")) + 1; (p = strchr(p, '/')); *p++ = '/') *p = 0, mkdir(path, 0755);
        mkdir(path, 0755);
    }
    strcat(path, "/Preferences Data");
    snprintf(other, sizeof(other), "%s.ini", path);
    if (argc > 1) {
        FILE *f = !strcmp(argv[1], "preferences") ? NULL : fopen(!strcmp(argv[1], "wide") ? other : path, "r");
        if (f) fread(line, 1, sizeof(line), f), fclose(f);
        list(argv[1]);
        return 0;
    }
    int exact = 0;
    list("nothing saved");
    CFDictionaryRef asked = CGDisplayBestModeForParameters(CGMainDisplayID(), 32, 3340, 2160, &exact);
    printf("asked for: %dx%d, exact %d\n", number(asked, kCGDisplayWidth), number(asked, kCGDisplayHeight), exact);
    CFPreferencesSetAppValue(CFSTR("NSWindow Frame Main"), CFSTR("10 10 300 200 0 0 1670 1080 "), kCFPreferencesCurrentApplication);
    static const char below[] = "<value name=\"ScreenH\" type=\"integer\">2080</value>\n<value name=\"ScreenW\" type=\"integer\">3340</value>\n<value name=\"Id\">21601</value>";
    write_file(path, below, strlen(below));
    list("another size saved");
    ask(argv[0], "other");
    FILE *table = fopen(path, "w");
    for (int k = 1; k <= 2500; ++k) fprintf(table, "item %d price %d\n", k, 2 * k);
    fclose(table);
    ask(argv[0], "table");
    static const char saved[] = "<value name=\"ScreenH\" type=\"integer\">2160</value>\n<value name=\"ScreenR\" type=\"integer\">9437184</value>\n"
                                "<value name=\"ScreenW\" type=\"integer\">3340</value>\n";
    write_file(path, saved, strlen(saved));
    ask(argv[0], "saved");
    static const char ini[] = "ResX=1670\r\nResY=1080\r\n";
    char wide[2 * sizeof(ini)] = "\xff\xfe";
    for (size_t k = 0; k < sizeof(ini) - 1; ++k) wide[2 + 2 * k] = ini[k], wide[3 + 2 * k] = 0;
    write_file(other, wide, 2 * sizeof(ini));
    ask(argv[0], "wide");
    int width = 3340;
    CFNumberRef w = CFNumberCreate(NULL, kCFNumberIntType, &width);
    CFPreferencesSetAppValue(CFSTR("Width"), w, kCFPreferencesCurrentApplication);
    CFPreferencesSetAppValue(CFSTR("Size"), CFSTR("3340 x 2160"), kCFPreferencesCurrentApplication);
    CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication);
    ask(argv[0], "preferences");
    return 0;
}
