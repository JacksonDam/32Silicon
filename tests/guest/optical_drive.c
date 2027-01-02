// sdk: 10.6
/* Mounted images of a CD and a DVD are in drives that answer SCSI commands. */
#include <CoreFoundation/CoreFoundation.h>
#include <DiskArbitration/DiskArbitration.h>
#include <IOKit/IOBSD.h>
#include <IOKit/IOCFPlugIn.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/scsi/SCSITaskLib.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static SCSITaskStatus status;
static SCSI_Sense_Data sense;
static UInt8 bytes[2052];

static void answer(const char *what, IOReturn r, int count)
{
    printf("%s: %x, status %d", what, r, status);
    if (status) printf(", sense %x %02x%02x", sense.SENSE_KEY, sense.ADDITIONAL_SENSE_CODE, sense.ADDITIONAL_SENSE_CODE_QUALIFIER);
    for (int k = 0; k < count; ++k) printf("%s%02x", k ? " " : ": ", bytes[k]);
    printf("\n");
    memset(bytes, 0, sizeof(bytes));
}

static void describe(const char *bsd)
{
    DASessionRef session = DASessionCreate(NULL);
    DADiskRef disk = DADiskCreateFromBSDName(NULL, session, bsd);
    CFDictionaryRef about = DADiskCopyDescription(disk);
    char kind[40] = "", type[40] = "none";
    CFStringGetCString(CFDictionaryGetValue(about, kDADiskDescriptionMediaKindKey), kind, 40, kCFStringEncodingUTF8);
    if (CFDictionaryGetValue(about, kDADiskDescriptionMediaTypeKey))
        CFStringGetCString(CFDictionaryGetValue(about, kDADiskDescriptionMediaTypeKey), type, 40, kCFStringEncodingUTF8);
    printf("described as %s, %s\n", kind, type);
    CFRelease(about);
    CFRelease(disk);
    CFRelease(session);
}

static void commands(io_service_t drive)
{
    IOCFPlugInInterface **plug = NULL;
    MMCDeviceInterface **mmc = NULL;
    SInt32 score;
    printf("plug-in %x\n", IOCreatePlugInInterfaceForService(drive, kIOMMCDeviceUserClientTypeID, kIOCFPlugInInterfaceID, &plug, &score));
    if (!plug) return;
    printf("interface %x\n", (int)(*plug)->QueryInterface(plug, CFUUIDGetUUIDBytes(kIOMMCDeviceInterfaceID), (void **)&mmc));
    answer("inquiry", (*mmc)->Inquiry(mmc, (void *)bytes, 36, &status, &sense), 5);
    answer("ready", (*mmc)->TestUnitReady(mmc, &status, &sense), 0);
    answer("contents", (*mmc)->ReadTableOfContents(mmc, 0, 0, 0, bytes, 100, &status, &sense), 20);
    answer("contents as times", (*mmc)->ReadTableOfContents(mmc, 1, 0, 0xAA, bytes, 100, &status, &sense), 12);
    answer("configuration", (*mmc)->GetConfiguration(mmc, 0, 0, bytes, 200, &status, &sense), 8);
    answer("structure", (*mmc)->ReadDVDStructure(mmc, 0, 0, 0, bytes, 2052, &status, &sense), 20);
    answer("disc", (*mmc)->ReadDiscInformation(mmc, bytes, 34, &status, &sense), 8);
    answer("track", (*mmc)->ReadTrackInformation(mmc, 1, 1, bytes, 36, &status, &sense), 28);
    SCSITaskDeviceInterface **scsi = (*mmc)->GetSCSITaskDeviceInterface(mmc);
    int available = (*scsi)->IsExclusiveAccessAvailable(scsi), obtained = (*scsi)->ObtainExclusiveAccess(scsi);
    printf("available %d, obtained %x, again %x\n", available, obtained, (*scsi)->ObtainExclusiveAccess(scsi));
    SCSITaskInterface **task = (*scsi)->CreateSCSITask(scsi);
    UInt8 command[10] = {0x28, 0, 0, 0, 0, 16, 0, 0, 1};
    SCSITaskSGElement to[2] = {{(IOVirtualAddress)bytes, 3}, {(IOVirtualAddress)bytes + 4, 2045}};
    UInt64 moved = 0;
    (*task)->SetCommandDescriptorBlock(task, command, 10);
    (*task)->SetScatterGatherEntries(task, to, 2, 2048, kSCSIDataTransfer_FromTargetToInitiator);
    answer("read", (*task)->ExecuteTaskSync(task, &sense, &status, &moved), 8);
    printf("%llu bytes, %llu\n", moved, (*task)->GetRealizedDataTransferCount(task));
    command[2] = 0x7F;
    (*task)->SetCommandDescriptorBlock(task, command, 10);
    answer("read past the end", (*task)->ExecuteTaskSync(task, &sense, &status, &moved), 0);
    command[0] = 0xC7;
    (*task)->SetCommandDescriptorBlock(task, command, 10);
    answer("unknown command", (*task)->ExecuteTaskSync(task, &sense, &status, &moved), 0);
    printf("released %lu\n", (*task)->Release(task));
    (*scsi)->ReleaseExclusiveAccess(scsi);
    (*scsi)->Release(scsi);
    (*mmc)->Release(mmc);
    printf("destroyed %x\n", IODestroyPlugInInterface(plug));
}

enum { NOTHING, LABEL, TOAST_MAP, DISK_MAP };

static void image(const char *name, off_t size, int holds)
{
    char path[1024], line[1200], bsd[64] = "";
    snprintf(path, sizeof(path), "%s/%s", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", name);
    int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
    ftruncate(fd, size);
    if (holds == LABEL) pwrite(fd, "\1CD001\1", 7, 16 * 2048);
    if (holds >= TOAST_MAP) {
        static const unsigned char entry[16] = {'P', 'M', 0, 0, 0, 0, 0, 1, 0, 0, 0, 36, 0, 0, 0, 64};
        pwrite(fd, "ER\2\0", 4, 0);
        pwrite(fd, entry, sizeof(entry), 512);
        pwrite(fd, holds == TOAST_MAP ? "Toast 7.1.3 HFS+ Builder" : "disk image", holds == TOAST_MAP ? 24 : 10, 512 + 16);
        pwrite(fd, "Apple_Free", 10, 512 + 48);
    }
    close(fd);
    snprintf(line, sizeof(line), "/usr/bin/hdiutil attach -readonly -nomount '%s' 2>/dev/null", path);
    FILE *out = popen(line, "r");
    if (fgets(line, sizeof(line), out)) sscanf(line, "/dev/%63s", bsd);
    pclose(out);
    printf("%s: %s\n", name, *bsd ? "attached" : "not attached");

    io_service_t media = IOServiceGetMatchingService(kIOMasterPortDefault, IOBSDNameMatching(kIOMasterPortDefault, 0, bsd));
    io_name_t class;
    IOObjectGetClass(media, class);
    printf("media %s, %d%d%d\n", class, IOObjectConformsTo(media, "IOMedia"), IOObjectConformsTo(media, "IOCDMedia"), IOObjectConformsTo(media, "IODVDMedia"));
    io_registry_entry_t at = media, drive = 0;
    IOObjectRetain(at);
    while (!IORegistryEntryGetParentEntry(at, kIOServicePlane, &at) && !drive) {
        IOObjectGetClass(at, class);
        if (IOObjectConformsTo(at, "IOCDBlockStorageDevice")) drive = at;
        if (drive) printf("in %s\n", class);
    }
    if (drive) {
        io_iterator_t all;
        int found = 0;
        IORegistryEntryCreateIterator(media, kIOServicePlane, kIORegistryIterateRecursively | kIORegistryIterateParents, &all);
        for (io_object_t o; (o = IOIteratorNext(all)); IOObjectRelease(o)) found |= IOObjectIsEqualTo(o, drive);
        IOObjectRelease(all);
        IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching("IODVDServices"), &all);
        for (io_object_t o; (o = IOIteratorNext(all)); IOObjectRelease(o)) found |= IOObjectIsEqualTo(o, drive) << 1;
        IOObjectRelease(all);
        IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching(strstr(name, "dvd") ? "IODVDMedia" : "IOCDMedia"), &all);
        for (io_object_t o; (o = IOIteratorNext(all)); IOObjectRelease(o)) found |= IOObjectIsEqualTo(o, media) << 2;
        IOObjectRelease(all);
        printf("found %d\n", found);
        describe(bsd);
        commands(drive);
    }
    snprintf(line, sizeof(line), "/usr/bin/hdiutil detach %s >/dev/null 2>&1", bsd);
    if (*bsd) system(line);
    unlink(path);
}

int main(void)
{
    image("s32 test cd.iso", 4 << 20, LABEL);
    image("s32 test dvd.cdr", (off_t)5 << 30, LABEL);
    image("s32 whole disc.dmg", 4 << 20, LABEL);
    image("s32 toast.dmg", 4 << 20, TOAST_MAP);
    image("s32 disk.dmg", 4 << 20, DISK_MAP);
    image("s32 empty.dmg", 4 << 20, NOTHING);
    image("s32 test.img", 4 << 20, LABEL);
}
