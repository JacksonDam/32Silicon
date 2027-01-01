// sdk: 10.6
#import <Cocoa/Cocoa.h>
#import <Carbon/Carbon.h>
#include <fcntl.h>
#include <sys/attr.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

enum { SIZE = 56098 };

static void say(const char *what, long long n)
{
    printf("%s: %lld\n", what, n);
    fflush(stdout);
}

static void size_of(const char *what, NSData *data)
{
    say(what, data ? (long long)[data length] : -2);
}

#define TRY(what, ...)                                                                                        \
    do {                                                                                                      \
        @try {                                                                                                \
            __VA_ARGS__;                                                                                      \
        } @catch (NSException *e) {                                                                           \
            printf("%s: %s\n", what, [[e name] UTF8String]);                                                  \
            fflush(stdout);                                                                                   \
        }                                                                                                     \
    } while (0)

static void posix(const char *path)
{
    struct stat st;
    say("stat", stat(path, &st) ? -1 : st.st_size);
    say("lstat", lstat(path, &st) ? -1 : st.st_size);
    int fd = open(path, O_RDONLY);
    say("fstat", fstat(fd, &st) ? -1 : st.st_size);
    say("lseek", lseek(fd, 0, SEEK_END));
    say("lseek back", lseek(fd, 0, SEEK_SET));
    char *buffer = malloc(SIZE + 100);
    say("read", read(fd, buffer, SIZE + 100));
    say("pread", pread(fd, buffer, SIZE, 98));
    void *map = mmap(NULL, SIZE, PROT_READ, MAP_PRIVATE, fd, 0);
    say("mmap", map != MAP_FAILED && !memcmp((char *)map + 98, buffer, SIZE - 98));
    munmap(map, SIZE);
    close(fd);
    struct attrlist list = {ATTR_BIT_MAP_COUNT, 0, 0, 0, 0, ATTR_FILE_TOTALSIZE | ATTR_FILE_DATALENGTH, 0};
    struct { uint32_t length; off_t total, data; } __attribute__((packed)) sizes;
    say("getattrlist", getattrlist(path, &list, &sizes, sizeof sizes, 0) ? -1 : sizes.data);
    FILE *f = fopen(path, "r");
    fseek(f, 0, SEEK_END);
    say("ftell", ftell(f));
    rewind(f);
    say("fread", fread(buffer, 1, SIZE + 100, f));
    say("ftello", ftello(f));
    fclose(f);
    free(buffer);
}

static void carbon(const char *path)
{
    FSRef ref;
    say("FSPathMakeRef", FSPathMakeRef((const UInt8 *)path, &ref, NULL));
    FSCatalogInfo info;
    say("FSGetCatalogInfo", FSGetCatalogInfo(&ref, kFSCatInfoDataSizes, &info, NULL, NULL, NULL) ? -1 : info.dataLogicalSize);
    HFSUniStr255 fork;
    FSGetDataForkName(&fork);
    SInt16 number;
    say("FSOpenFork", FSOpenFork(&ref, fork.length, fork.unicode, fsRdPerm, &number));
    SInt64 size = -3;
    say("FSGetForkSize", FSGetForkSize(number, &size) ? -1 : size);
    char *buffer = malloc(SIZE + 100);
    ByteCount got = 0;
    OSErr end = FSReadFork(number, fsFromStart, 0, SIZE + 100, buffer, &got);
    say("FSReadFork", got);
    say("FSReadFork result", end);
    FSCloseFork(number);
    say("FSOpenFork without a name", FSOpenFork(&ref, 0, NULL, fsRdPerm, &number));
    FSCloseFork(number);
    FSSpec spec;
    FSGetCatalogInfo(&ref, kFSCatInfoNone, NULL, NULL, &spec, NULL);
    say("FSpOpenDF", FSpOpenDF(&spec, fsRdPerm, &number));
    SInt32 eof = -3;
    say("GetEOF", GetEOF(number, &eof) ? -1 : eof);
    SInt32 count = SIZE + 100;
    end = FSRead(number, &count, buffer);
    say("FSRead", count);
    FSClose(number);
    free(buffer);
}

static void core_foundation(const char *path)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, strlen(path), false);
    CFDataRef data = NULL;
    SInt32 error = -3;
    say("CFURLCreateDataAndProperties", CFURLCreateDataAndPropertiesFromResource(NULL, url, &data, NULL, NULL, &error));
    say("its data", data ? CFDataGetLength(data) : -1);
    say("its error", error);
    CFNumberRef length = CFURLCreatePropertyFromResource(NULL, url, kCFURLFileLength, &error);
    SInt32 n = -3;
    if (length) CFNumberGetValue(length, kCFNumberSInt32Type, &n);
    say("kCFURLFileLength", n);
    CFReadStreamRef stream = CFReadStreamCreateWithFile(NULL, url);
    UInt8 *buffer = malloc(SIZE + 100);
    say("read before opening", CFReadStreamRead(stream, buffer, SIZE));
    say("CFReadStreamOpen", CFReadStreamOpen(stream));
    CFIndex all = 0, now;
    while ((now = CFReadStreamRead(stream, buffer + all, SIZE + 100 - all)) > 0) all += now;
    say("CFReadStreamRead", all);
    say("at its end", now);
    CFReadStreamClose(stream);
    FSRef ref;
    say("CFURLGetFSRef", CFURLGetFSRef(url, &ref));
    free(buffer);
}

static void foundation(const char *path)
{
    NSString *name = [NSString stringWithUTF8String:path];
    NSFileManager *files = [NSFileManager defaultManager];
    say("fileSize", [[files fileAttributesAtPath:name traverseLink:YES] fileSize]);
    say("NSFileSize", [[[files attributesOfItemAtPath:name error:NULL] objectForKey:NSFileSize] intValue]);
    size_of("contentsAtPath", [files contentsAtPath:name]);
    size_of("dataWithContentsOfFile", [NSData dataWithContentsOfFile:name]);
    size_of("dataWithContentsOfMappedFile", [NSData dataWithContentsOfMappedFile:name]);
    size_of("dataWithContentsOfURL", [NSData dataWithContentsOfURL:[NSURL fileURLWithPath:name]]);
    size_of("mutable", [NSMutableData dataWithContentsOfFile:name]);
    NSFileHandle *handle = [NSFileHandle fileHandleForReadingAtPath:name];
    say("seekToEndOfFile", [handle seekToEndOfFile]);
    say("offsetInFile", [handle offsetInFile]);
    [handle seekToFileOffset:0];
    size_of("readDataToEndOfFile", [handle readDataToEndOfFile]);
    [handle seekToFileOffset:98];
    size_of("readDataOfLength", [handle readDataOfLength:1000]);
    [handle seekToFileOffset:98];
    TRY("readDataOfLength of the most", size_of("readDataOfLength of the most", [handle readDataOfLength:NSUIntegerMax]));
    [handle seekToFileOffset:98];
    TRY("readDataOfLength of INT_MAX", size_of("readDataOfLength of INT_MAX", [handle readDataOfLength:INT_MAX]));
    [handle seekToFileOffset:0];
    size_of("availableData", [handle availableData]);
    NSInputStream *stream = [NSInputStream inputStreamWithFileAtPath:name];
    uint8_t *buffer = malloc(SIZE + 100);
    say("unopened read", [stream read:buffer maxLength:SIZE]);
    [stream open];
    say("stream read", [stream read:buffer maxLength:SIZE + 100]);
    say("stream end", [stream read:buffer maxLength:10]);
    [stream close];
    free(buffer);
}

static void too_long(void)
{
    char few[16] = "abcdefghijklmno";
    TRY("dataWithBytes", size_of("dataWithBytes", [NSData dataWithBytes:few length:NSUIntegerMax]));
    TRY("dataWithLength", size_of("dataWithLength", [NSMutableData dataWithLength:NSUIntegerMax]));
    TRY("increaseLengthBy", [[NSMutableData data] increaseLengthBy:NSUIntegerMax]; say("increaseLengthBy", 0));
    TRY("subdataWithRange", size_of("subdataWithRange", [[NSData dataWithBytes:few length:16] subdataWithRange:NSMakeRange(0, NSUIntegerMax)]));
    TRY("getBytes", [[NSData dataWithBytes:few length:0] getBytes:few length:NSUIntegerMax]; say("getBytes", few[0]));
}

int main(void)
{
    NSAutoreleasePool *pool = [NSAutoreleasePool new];
    char path[] = "/tmp/s32 sizes every way XXXXXX";
    int fd = mkstemp(path);
    char *bytes = malloc(SIZE);
    for (int i = 0; i < SIZE; ++i) bytes[i] = (char)(i * 7 ^ 0x5a);
    write(fd, bytes, SIZE);
    close(fd);
    posix(path);
    carbon(path);
    core_foundation(path);
    foundation(path);
    too_long();
    unlink(path);
    [pool release];
    return 0;
}
