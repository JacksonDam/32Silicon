#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint8_t hidden[80]; } FSRef;
typedef int16_t OSErr;
typedef int32_t OSStatus;

extern OSErr FSFindFolder(int16_t domain, uint32_t type, uint8_t create, FSRef *ref);
extern OSStatus FSRefMakePath(const FSRef *ref, uint8_t *path, uint32_t max);

enum { kOnSystemDisk = -32768, kOnAppropriateDisk = -32767, kSystemDomain = -32766, kLocalDomain = -32765, kNetworkDomain = -32764, kUserDomain = -32763 };

static void show(const char *label, int16_t domain, uint32_t type)
{
    FSRef ref;
    OSErr err = FSFindFolder(domain, type, 0, &ref);
    uint8_t path[1024] = "";
    if (!err) FSRefMakePath(&ref, path, sizeof(path));
    printf("%s: %d%s%s\n", label, err, path[0] ? " " : "", (char *)path);
}

static void under(const char *label, int16_t domain, uint32_t type, const char *variable)
{
    FSRef ref;
    OSErr err = FSFindFolder(domain, type, 0, &ref);
    uint8_t path[1024] = "";
    if (!err) FSRefMakePath(&ref, path, sizeof(path));
    char resolved[1024];
    const char *base = getenv(variable) && realpath(getenv(variable), resolved) ? resolved : NULL;
    size_t n = base ? strlen(base) : 0;
    while (n > 1 && base[n - 1] == '/') --n;
    printf("%s: %d, under %s %d\n", label, err, variable, n && !strncmp((char *)path, base, n));
}

int main(void)
{
    show("local application support", kLocalDomain, 'asup');
    show("local preferences", kLocalDomain, 'pref');
    show("local library", kLocalDomain, 'dlib');
    show("system library", kSystemDomain, 'dlib');
    show("system fonts", kSystemDomain, 'font');
    show("local documents", kLocalDomain, 'docs');
    show("network application support", kNetworkDomain, 'asup');
    under("user application support", kUserDomain, 'asup', "HOME");
    /* a Mac answers with the shared one, where programs can't write any more */
    under("system disk application support", kOnSystemDisk, 'asup', "HOME");
    under("appropriate disk application support", kOnAppropriateDisk, 'asup', "HOME");
    under("any application support", 0, 'asup', "HOME");
    under("system disk preferences", kOnSystemDisk, 'pref', "HOME");
    under("local temporary items", kLocalDomain, 'temp', "TMPDIR");
    return 0;
}
