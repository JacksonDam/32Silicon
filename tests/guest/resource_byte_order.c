// sdk: 10.6
// The types macOS turns round itself, a program's flipper, and types that stay as they are.
#pragma clang diagnostic ignored "-Wpointer-sign"
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
#include <Carbon/Carbon.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct {
    OSType type;
    short id;
    UInt8 size, bytes[20];
} items[] = {
    {'Mcmd', 128, 6, {0, 1, 0, 0, 0xe1, 0x40}},
    {'Mcmd', 129, 10, {0, 2, 0, 0, 0, 5, 0xff, 0xff, 0xff, 0xfe}},
    {'nrct', 128, 10, {0, 1, 0, 2, 0, 3, 0, 4, 0, 5}},
    {'Cust', 7, 6, {0, 9, 0, 0, 0, 12}},
    {'Priv', 1, 4, {1, 2, 3, 4}},
    {'STR ', 1, 4, {3, 'a', 'b', 'c'}},
};
enum { COUNT = sizeof(items) / sizeof(items[0]) };

static UInt8 file[2048];
static void put(UInt32 at, UInt32 v, int size)
{
    for (int k = 0; k < size; ++k) file[at + k] = v >> 8 * (size - 1 - k);
}

static UInt32 build(void)
{
    UInt32 data = 256, length = 0, map, types = 0, refs;
    OSType seen[COUNT];
    for (int k = 0; k < COUNT; ++k) {
        put(data + length, items[k].size, 4);
        memcpy(file + data + length + 4, items[k].bytes, items[k].size);
        length += 4 + items[k].size;
        int n = 0;
        while (n < types && seen[n] != items[k].type) ++n;
        if (n == types) seen[types++] = items[k].type;
    }
    map = data + length;
    refs = 2 + 8 * types;
    put(map + 24, 28, 2);
    put(map + 26, refs + 28 + 12 * COUNT, 2);
    put(map + 28, types - 1, 2);
    for (int n = 0; n < types; ++n) {
        int count = 0;
        put(map + 30 + 8 * n, seen[n], 4);
        put(map + 36 + 8 * n, refs, 2);
        for (UInt32 k = 0, at = 0; k < COUNT; at += 4 + items[k].size, ++k) {
            if (items[k].type != seen[n]) continue;
            put(map + 28 + refs, (UInt16)items[k].id, 2);
            put(map + 30 + refs, 0xffff, 2);
            put(map + 32 + refs, at, 4);
            refs += 12;
            ++count;
        }
        put(map + 34 + 8 * n, count - 1, 2);
    }
    put(0, data, 4);
    put(4, map, 4);
    put(8, length, 4);
    put(12, 28 + refs, 4);
    return map + 28 + refs;
}

static int calls;
static OSStatus flipper(OSType domain, OSType type, SInt16 id, void *data, ByteCount size, Boolean native, void *context)
{
    ++calls;
    printf("flipper: '%.4s' %d, %lu bytes, %s, %s\n", (char *)&(OSType){EndianU32_NtoB(type)}, id, size, native ? "to the file" : "from the file", (char *)context);
    ((UInt16 *)data)[0] = Endian16_Swap(((UInt16 *)data)[0]);
    *(UInt32 *)((char *)data + 2) = Endian32_Swap(*(UInt32 *)((char *)data + 2));
    return noErr;
}

static void show(OSType type, short id)
{
    Handle h = GetResource(type, id);
    printf("'%.4s' %d:", (char *)&(OSType){EndianU32_NtoB(type)}, id);
    for (long k = 0; h && k < GetHandleSize(h); ++k) printf(" %02x", ((UInt8 *)*h)[k]);
    printf(" (%d)\n", ResError());
}

int main(void)
{
    char path[1024];
    snprintf(path, sizeof(path), "%s/order.rsrc", getenv("TMPDIR"));
    UInt32 size = build();
    FILE *f = fopen(path, "wb");
    fwrite(file, 1, size, f);
    fclose(f);

    printf("install %d\n", (int)CoreEndianInstallFlipper(kCoreEndianResourceManagerDomain, 'Cust', flipper, "mine"));
    FSRef ref;
    HFSUniStr255 fork;
    FSPathMakeRef((UInt8 *)path, &ref, NULL);
    FSGetDataForkName(&fork);
    ResFileRefNum file_ref = 0;
    OSStatus err = FSOpenResourceFile(&ref, fork.length, fork.unicode, fsRdWrPerm, &file_ref);
    printf("open %d\n", (int)err);
    for (int k = 0; k < COUNT; ++k) show(items[k].type, items[k].id);

    Handle commands = GetResource('Mcmd', 128);
    *(UInt32 *)(*commands + 2) = 0x01020304;
    ChangedResource(commands);
    Handle mine = GetResource('Cust', 7);
    *(UInt32 *)(*mine + 2) = 0x0a0b0c0d;
    ChangedResource(mine);
    CloseResFile(file_ref);
    f = fopen(path, "rb");
    size = fread(file, 1, sizeof(file), f);
    fclose(f);
    const UInt8 want[2][6] = {{0, 1, 1, 2, 3, 4}, {0, 9, 10, 11, 12, 13}};
    for (int n = 0; n < 2; ++n) {
        int found = 0;
        for (UInt32 k = 0; k + 6 <= size; ++k) found |= !memcmp(file + k, want[n], 6);
        printf("written back in the file's order: %d\n", found);
    }
    remove(path);
    return 0;
}
