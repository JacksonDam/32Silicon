#include "qt_movie.h"
#include "carbon_files.h"
#include "cf.h"

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#include <CoreFoundation/CoreFoundation.h>
#include <ImageIO/ImageIO.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>

enum {
    kQTNativeDefaultPathStyle = -1,
    kQTPOSIXPathStyle = 0,
    kQTHFSPathStyle = 1,
    kQTWindowsPathStyle = 2,
    kQTAllowOpeningStillImagesAsMovies = 1 << 2,
    kDataHCanRead = 1 << 0,
    kDataHSpecialRead = 1 << 1,
    kDataHCanWrite = 1 << 3,
    kDataHSpecialWrite = 1 << 4,
    kDataHGetDataSelect = 0x0002,
    kDataHPutDataSelect = 0x0003,
    kDataHFlushDataSelect = 0x0004,
    kDataHOpenForWriteSelect = 0x0005,
    kDataHCloseForWriteSelect = 0x0006,
    kDataHOpenForReadSelect = 0x0008,
    kDataHCloseForReadSelect = 0x0009,
    kDataHSetDataRefSelect = 0x000a,
    kDataHGetDataRefSelect = 0x000b,
    kDataHCompareDataRefSelect = 0x000c,
    kDataHTaskSelect = 0x000d,
    kDataHScheduleDataSelect = 0x000e,
    kDataHFinishDataSelect = 0x000f,
    kDataHResolveDataRefSelect = 0x0011,
    kDataHGetVolumeListSelect = 0x0014,
    kDataHAddMovieSelect = 0x0022,
    kDataHSetDataRefWithAnchorSelect = 0x0029,
    kDataHReadAsyncSelect = 0x0035,
    kDataHPollReadSelect = 0x0036,
    kDataHGetInfoSelect = 0x0043,
    kDataHUseTemporaryDataRefSelect = 0x0047,
    kDataHGetFileSizeSelect = 0x0012,
    kDataHCanUseDataRefSelect = 0x0013,
    kDataHWriteSelect = 0x0015,
    kDataHSetFileSizeSelect = 0x0017,
    kDataHGetFreeSpaceSelect = 0x0018,
    kDataHCreateFileSelect = 0x0019,
    kDataHGetPreferredBlockSizeSelect = 0x001a,
    kDataHIsStreamingDataHandlerSelect = 0x001c,
    kDataHGetFileNameSelect = 0x0025,
    kDataHGetAvailableFileSizeSelect = 0x0026,
    kDataHGetFileSize64Select = 0x0030,
    kDataHSetFileSize64Select = 0x0032,
    kDataHGetFreeSpace64Select = 0x0033,
    kDataHScheduleData64Select = 0x002e,
    kDataHWrite64Select = 0x002f,
    kDataHGetDataRefAsTypeSelect = 0x003b,
    kDataHCreateFileWithFlagsSelect = 0x0041,
    kDataHDeleteFileSelect = 0x0045,
    kDataHGetAvailableFileSize64Select = 0x004e,
    kDataHFlushCacheSelect = 0x0010,
    kDataHSetCacheSizeLimitSelect = 0x001f,
    kDataHGetCacheSizeLimitSelect = 0x0020,
    kDataHGetMacOSFileTypeSelect = 0x0027,
    kDataHGetMIMETypeSelect = 0x0028,
    kDataHSetMacOSFileTypeSelect = 0x002b,
    kDataHSetTimeBaseSelect = 0x002c,
    kDataHGetInfoFlagsSelect = 0x002d,
    kDataHAppend64Select = 0x0034,
    kDataHGetTemporaryDataRefCapabilitiesSelect = 0x0048,
    kDataHRenameFileSelect = 0x0049,
    kDataHPlaybackHintsSelect = 0x0103,
    kDataHInfoFlagNeverStreams = 1 << 0,
};

uint8_t *qt_alias_record(const char *path, uint32_t *size) { return s32_alias_record(path, NULL, size); }

static int url_path(const char *text, char *out, size_t out_size)
{
    CFURLRef url = CFURLCreateWithBytes(NULL, (const UInt8 *)text, (CFIndex)strlen(text), kCFStringEncodingUTF8, NULL);
    int ok = 0;
    if (url) {
        CFStringRef scheme = CFURLCopyScheme(url);
        if (scheme && CFStringCompare(scheme, CFSTR("file"), kCFCompareCaseInsensitive) == kCFCompareEqualTo)
            ok = CFURLGetFileSystemRepresentation(url, true, (UInt8 *)out, (CFIndex)out_size);
        if (scheme) CFRelease(scheme);
        CFRelease(url);
    }
    return ok;
}

int qt_dataref_bytes_path(uint32_t type, const uint8_t *bytes, uint32_t size, char *out, size_t out_size)
{
    if (!bytes || !size) return 0;
    if (type == rAliasType)
        return s32_alias_record_target(bytes, size, NULL, out, out_size);
    if (type == URLDataHandlerSubType) {
        char *text = calloc(1, size + 1);
        memcpy(text, bytes, size);
        int ok = url_path(text, out, out_size);
        free(text);
        return ok;
    }
    return 0;
}

int qt_dataref_path(uint32_t dataref, uint32_t type, char *out, size_t out_size)
{
    return qt_dataref_bytes_path(type, qt_handle_data(dataref), s32_handle_size(dataref), out, out_size);
}

uint32_t qt_dataref_for_path(const char *path)
{
    uint32_t size;
    uint8_t *r = qt_alias_record(path, &size);
    uint32_t h = qt_handle_from(r, size);
    free(r);
    return h;
}

int qt_fsspec_path(uint32_t spec, char *out, size_t out_size)
{
    int16_t err = s32_spec_path(spec, out, out_size);
    return err == noErr || err == fnfErr;
}

static CFStringRef host_string(uint32_t guest) { return (CFStringRef)s32_cf_from_guest(guest); }

static int string_path(CFStringRef text, int style, char *out, size_t out_size)
{
    if (!text) return 0;
    CFURLPathStyle path_style = style == kQTHFSPathStyle ? kCFURLHFSPathStyle
                                : style == kQTWindowsPathStyle ? kCFURLWindowsPathStyle
                                                               : kCFURLPOSIXPathStyle;
    CFURLRef url = CFURLCreateWithFileSystemPath(NULL, text, path_style, false);
    int ok = url && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)out, (CFIndex)out_size);
    if (url) CFRelease(url);
    return ok;
}

static int32_t output_dataref(uint32_t h, uint32_t type, uint32_t out_ref, uint32_t out_type)
{
    if (out_ref) gw32(out_ref, h);
    if (out_type) gw32(out_type, h ? type : 0);
    return h ? noErr : memFullErr;
}

static int32_t path_dataref(const char *path, uint32_t out_ref, uint32_t out_type)
{
    return output_dataref(qt_dataref_for_path(path), rAliasType, out_ref, out_type);
}

static int32_t url_dataref(CFStringRef text, uint32_t out_ref, uint32_t out_type)
{
    if (!text) return paramErr;
    char buffer[4096];
    if (!CFStringGetCString(text, buffer, sizeof(buffer), kCFStringEncodingUTF8)) return paramErr;
    char path[PATH_MAX];
    if (url_path(buffer, path, sizeof(path))) return path_dataref(path, out_ref, out_type);
    return output_dataref(qt_handle_from(buffer, (uint32_t)strlen(buffer) + 1), URLDataHandlerSubType, out_ref,
                          out_type);
}

static void finish(struct gcall *c, int32_t err)
{
    qt_set_error(err);
    R32(c, (uint32_t)err);
}

BRIDGE(b_QTNewDataReferenceFromFullPathCFString)
{
    char path[PATH_MAX];
    if (!string_path(host_string(A(c, 0)), (int32_t)A(c, 1), path, sizeof(path))) {
        finish(c, paramErr);
        return;
    }
    finish(c, path_dataref(path, A(c, 3), A(c, 4)));
}

BRIDGE(b_QTNewDataReferenceFromCFURL)
{
    CFURLRef url = (CFURLRef)s32_cf_from_guest(A(c, 0));
    if (!url || CFGetTypeID(url) != CFURLGetTypeID()) {
        finish(c, paramErr);
        return;
    }
    CFURLRef absolute = CFURLCopyAbsoluteURL(url);
    CFStringRef text = CFURLGetString(absolute);
    finish(c, url_dataref(text, A(c, 2), A(c, 3)));
    CFRelease(absolute);
}

BRIDGE(b_QTNewDataReferenceFromURLCFString) { finish(c, url_dataref(host_string(A(c, 0)), A(c, 2), A(c, 3))); }

BRIDGE(b_QTNewDataReferenceFromFSRef)
{
    const char *path = A(c, 0) ? s32_fsref_path(A(c, 0)) : NULL;
    finish(c, !A(c, 0) ? paramErr : path && !access(path, F_OK) ? path_dataref(path, A(c, 2), A(c, 3)) : fnfErr);
}

static int join(char *out, size_t size, const char *directory, CFStringRef name)
{
    char leaf[1024] = "";
    if (name && !CFStringGetFileSystemRepresentation(name, leaf, sizeof(leaf))) return 0;
    if (!leaf[0]) return snprintf(out, size, "%s", directory) < (int)size;
    size_t length = strlen(directory);
    return snprintf(out, size, "%s%s%s", directory, length && directory[length - 1] == '/' ? "" : "/", leaf) <
           (int)size;
}

BRIDGE(b_QTNewDataReferenceFromFSRefCFString)
{
    const char *directory = A(c, 0) ? s32_fsref_path(A(c, 0)) : NULL;
    char path[PATH_MAX];
    if (!directory || !join(path, sizeof(path), directory, host_string(A(c, 1)))) {
        finish(c, paramErr);
        return;
    }
    finish(c, path_dataref(path, A(c, 3), A(c, 4)));
}

BRIDGE(b_QTNewDataReferenceFromFSSpec)
{
    char path[PATH_MAX];
    finish(c, qt_fsspec_path(A(c, 0), path, sizeof(path)) ? path_dataref(path, A(c, 2), A(c, 3)) : fnfErr);
}

static void parent_of(const char *path, char *out, size_t size)
{
    strlcpy(out, path, size);
    size_t length = strlen(out);
    while (length > 1 && out[length - 1] == '/') out[--length] = '\0';
    char *slash = strrchr(out, '/');
    if (slash == out) out[1] = '\0';
    else if (slash) *slash = '\0';
}

BRIDGE(b_QTNewDataReferenceWithDirectoryCFString)
{
    char base[PATH_MAX], path[PATH_MAX];
    if (!qt_dataref_path(A(c, 0), A(c, 1), base, sizeof(base))) {
        finish(c, paramErr);
        return;
    }
    struct stat st;
    if (stat(base, &st) || !S_ISDIR(st.st_mode)) {
        char directory[PATH_MAX];
        parent_of(base, directory, sizeof(directory));
        strlcpy(base, directory, sizeof(base));
    }
    if (!join(path, sizeof(path), base, host_string(A(c, 2)))) {
        finish(c, paramErr);
        return;
    }
    finish(c, path_dataref(path, A(c, 4), A(c, 5)));
}

static CFURLRef url_of(uint32_t dataref)
{
    uint32_t size = s32_handle_size(dataref);
    const uint8_t *bytes = qt_handle_data(dataref);
    if (!bytes || !size) return NULL;
    return CFURLCreateWithBytes(NULL, bytes, (CFIndex)strnlen((const char *)bytes, size), kCFStringEncodingUTF8, NULL);
}

BRIDGE(b_QTGetDataReferenceDirectoryDataReference)
{
    char path[PATH_MAX], directory[PATH_MAX];
    if (!qt_dataref_path(A(c, 0), A(c, 1), path, sizeof(path))) {
        CFURLRef url = A(c, 1) == URLDataHandlerSubType ? url_of(A(c, 0)) : NULL;
        CFURLRef folder = url ? CFURLCreateCopyDeletingLastPathComponent(NULL, url) : NULL;
        finish(c, folder ? url_dataref(CFURLGetString(folder), A(c, 3), A(c, 4)) : paramErr);
        if (folder) CFRelease(folder);
        if (url) CFRelease(url);
        return;
    }
    parent_of(path, directory, sizeof(directory));
    finish(c, path_dataref(directory, A(c, 3), A(c, 4)));
}

static int32_t url_full_path(CFURLRef url, int style, uint32_t out)
{
    CFURLPathStyle path_style = style == kQTHFSPathStyle ? kCFURLHFSPathStyle
                                : style == kQTWindowsPathStyle ? kCFURLWindowsPathStyle
                                                               : kCFURLPOSIXPathStyle;
    CFStringRef text = cf_copy_file_system_path(url, path_style);
    if (out) gw32(out, text ? s32_cf_to_guest(text) : 0);
    else if (text) CFRelease(text);
    return text ? noErr : paramErr;
}

static int32_t full_path(const char *path, int style, uint32_t out)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    if (!url) return paramErr;
    int32_t err = url_full_path(url, style, out);
    CFRelease(url);
    return err;
}

static int32_t target_name(const char *path, uint32_t out)
{
    char copy[PATH_MAX];
    strlcpy(copy, path, sizeof(copy));
    size_t length = strlen(copy);
    while (length > 1 && copy[length - 1] == '/') copy[--length] = '\0';
    const char *slash = strrchr(copy, '/');
    CFStringRef name = CFStringCreateWithFileSystemRepresentation(NULL, slash ? slash + 1 : copy);
    if (out) gw32(out, name ? s32_cf_to_guest(name) : 0);
    else if (name) CFRelease(name);
    return name ? noErr : paramErr;
}

static int32_t url_target_name(uint32_t dataref, uint32_t out)
{
    CFURLRef url = url_of(dataref);
    CFStringRef name = url ? CFURLCopyLastPathComponent(url) : NULL;
    if (url) CFRelease(url);
    if (out) gw32(out, name ? s32_cf_to_guest(name) : 0);
    else if (name) CFRelease(name);
    return name ? noErr : paramErr;
}

BRIDGE(b_QTGetDataReferenceFullPathCFString)
{
    char path[PATH_MAX];
    if (qt_dataref_path(A(c, 0), A(c, 1), path, sizeof(path))) {
        finish(c, full_path(path, (int32_t)A(c, 2), A(c, 3)));
        return;
    }
    CFURLRef url = A(c, 1) == URLDataHandlerSubType ? url_of(A(c, 0)) : NULL;
    finish(c, url ? url_full_path(url, (int32_t)A(c, 2), A(c, 3)) : paramErr);
    if (url) CFRelease(url);
}

BRIDGE(b_QTGetDataReferenceTargetNameCFString)
{
    char path[PATH_MAX];
    if (qt_dataref_path(A(c, 0), A(c, 1), path, sizeof(path))) finish(c, target_name(path, A(c, 2)));
    else if (A(c, 1) == URLDataHandlerSubType) finish(c, url_target_name(A(c, 0), A(c, 2)));
    else finish(c, paramErr);
}

struct dh_state {
    uint32_t type;
    uint8_t *ref;
    uint32_t ref_size;
    char path[PATH_MAX];
    int has_path;
    int fd;
    int writing;
    uint32_t cache_limit;
};

static struct dh_state *dh_of(uint32_t dh)
{
    struct qt_instance *i = qt_instance_of(dh);
    if (!i || !i->state) return NULL;
    uint32_t desc[5];
    qt_instance_description(i, desc);
    return desc[0] == QT_DATA_HANDLER_TYPE ? i->state : NULL;
}

uint32_t qt_dh_data_ref(uint32_t dh, uint32_t *type)
{
    struct dh_state *s = dh_of(dh);
    if (!s || !s->ref) return 0;
    if (type) *type = s->type;
    return qt_handle_from(s->ref, s->ref_size);
}

int qt_dh_writable(uint32_t dh)
{
    struct dh_state *s = dh_of(dh);
    return s && s->writing;
}

int qt_dh_path(uint32_t dh, char *out, size_t out_size)
{
    struct dh_state *s = dh_of(dh);
    if (!s || !s->has_path) return 0;
    strlcpy(out, s->path, out_size);
    return 1;
}

BRIDGE(b_QTGetDataHandlerDirectoryDataReference)
{
    char path[PATH_MAX], directory[PATH_MAX];
    if (!qt_dh_path(A(c, 0), path, sizeof(path))) {
        finish(c, paramErr);
        return;
    }
    parent_of(path, directory, sizeof(directory));
    finish(c, path_dataref(directory, A(c, 2), A(c, 3)));
}

BRIDGE(b_QTGetDataHandlerTargetNameCFString)
{
    char path[PATH_MAX];
    finish(c, qt_dh_path(A(c, 0), path, sizeof(path)) ? target_name(path, A(c, 1)) : paramErr);
}

BRIDGE(b_QTGetDataHandlerFullPathCFString)
{
    char path[PATH_MAX];
    finish(c, qt_dh_path(A(c, 0), path, sizeof(path)) ? full_path(path, (int32_t)A(c, 1), A(c, 2)) : paramErr);
}

static int extension_in(const char *path, const char *const *list)
{
    const char *dot = strrchr(path, '.'), *slash = strrchr(path, '/');
    if (!dot || (slash && dot < slash)) return 0;
    for (; *list; ++list) {
        if (!strcasecmp(dot + 1, *list)) return 1;
    }
    return 0;
}

static const char *const movie_extensions[] = {"mov", "qt", "mp4", "m4v", "m4a", "m4b", "3gp", "3g2", "mp3", "wav",
                                               "wave", "aif", "aiff", "aifc", "caf", "avi", "dv", "dif", "mpg",
                                               "mpeg", "m1v", "m2v", "mpa", "aac", "ac3", "au", "snd", "amr", NULL};

static int looks_like_movie(const char *path)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 0;
    uint8_t head[12];
    ssize_t n = read(fd, head, sizeof(head));
    close(fd);
    if (n < 8) return 0;
    static const char *const atoms[] = {"ftyp", "moov", "mdat", "wide", "free", "skip", "pnot", NULL};
    for (int k = 0; atoms[k]; ++k) {
        if (!memcmp(head + 4, atoms[k], 4)) return 1;
    }
    return !memcmp(head, "RIFF", 4) || !memcmp(head, "FORM", 4);
}

static int image_file(const char *path)
{
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    if (!url) return 0;
    CGImageSourceRef source = CGImageSourceCreateWithURL(url, NULL);
    CFRelease(url);
    if (!source) return 0;
    int ok = CGImageSourceGetType(source) != NULL && CGImageSourceGetCount(source) > 0;
    CFRelease(source);
    return ok;
}

int qt_path_is_movie(const char *path) { return looks_like_movie(path) || extension_in(path, movie_extensions); }

const char *const *qt_movie_extensions(void) { return movie_extensions; }

static void can_open(const char *path, uint32_t flags, uint32_t graphics, uint32_t movie, uint32_t prefer)
{
    int is_movie = looks_like_movie(path) || extension_in(path, movie_extensions);
    int is_image = !is_movie && image_file(path);
    if (is_image && (flags & kQTAllowOpeningStillImagesAsMovies)) is_movie = 1;
    if (graphics) gw8(graphics, (uint8_t)is_image);
    if (movie) gw8(movie, (uint8_t)is_movie);
    if (prefer) gw8(prefer, (uint8_t)is_image);
}

BRIDGE(b_CanQuickTimeOpenDataRef)
{
    char path[PATH_MAX];
    if (!qt_dataref_path(A(c, 0), A(c, 1), path, sizeof(path))) {
        if (A(c, 2)) gw8(A(c, 2), 0);
        if (A(c, 3)) gw8(A(c, 3), A(c, 1) == URLDataHandlerSubType);
        if (A(c, 4)) gw8(A(c, 4), 0);
        finish(c, noErr);
        return;
    }
    can_open(path, A(c, 5), A(c, 2), A(c, 3), A(c, 4));
    finish(c, noErr);
}

BRIDGE(b_CanQuickTimeOpenFile)
{
    char path[PATH_MAX];
    if (!qt_fsspec_path(A(c, 0), path, sizeof(path))) {
        uint32_t ext = A(c, 2);
        char name[16];
        snprintf(name, sizeof(name), "x.%c%c%c%c", (char)(ext >> 24), (char)(ext >> 16), (char)(ext >> 8), (char)ext);
        for (char *p = name + 2; *p; ++p) {
            if (*p == ' ') *p = '\0';
        }
        int is_movie = A(c, 1) == QT_FOURCC('M', 'o', 'o', 'V') || extension_in(name, movie_extensions);
        if (A(c, 3)) gw8(A(c, 3), 0);
        if (A(c, 4)) gw8(A(c, 4), (uint8_t)is_movie);
        if (A(c, 5)) gw8(A(c, 5), 0);
        finish(c, A(c, 0) ? fnfErr : noErr);
        return;
    }
    can_open(path, A(c, 6), A(c, 3), A(c, 4), A(c, 5));
    finish(c, noErr);
}

static int open_fd(struct dh_state *s, int write)
{
    if (!s->has_path) return -1;
    if (s->fd >= 0 && (!write || s->writing)) return s->fd;
    if (s->fd >= 0) close(s->fd);
    s->fd = open(s->path, write ? O_RDWR | O_CREAT : O_RDONLY, 0644);
    s->writing = write && s->fd >= 0;
    return s->fd;
}

static uint32_t referenced_handle(struct dh_state *s)
{
    return s->type == HandleDataHandlerSubType && s->ref_size >= 4 ? (uint32_t)s->ref[0] | (uint32_t)s->ref[1] << 8 |
                                                                         (uint32_t)s->ref[2] << 16 |
                                                                         (uint32_t)s->ref[3] << 24
                                                                   : 0;
}

static int64_t data_size(struct dh_state *s)
{
    if (s->type == HandleDataHandlerSubType) return s32_handle_size(referenced_handle(s));
    if (s->type == PointerDataHandlerSubType && s->ref_size >= 8) {
        uint32_t length;
        memcpy(&length, s->ref + 4, 4);
        return length;
    }
    struct stat st;
    if (s->has_path && !stat(s->path, &st)) return st.st_size;
    return -1;
}

static int32_t read_data(struct dh_state *s, int64_t offset, void *out, uint32_t size)
{
    if (!size) return noErr;
    if (s->type == HandleDataHandlerSubType) {
        uint32_t h = referenced_handle(s);
        if (!qt_handle_data(h) || offset < 0 || offset + size > s32_handle_size(h)) return eofErr;
        memcpy(out, (uint8_t *)qt_handle_data(h) + offset, size);
        return noErr;
    }
    if (s->type == PointerDataHandlerSubType && s->ref_size >= 8) {
        uint32_t base, length;
        memcpy(&base, s->ref, 4);
        memcpy(&length, s->ref + 4, 4);
        if (offset < 0 || offset + size > length) return eofErr;
        memcpy(out, g2h(base + (uint32_t)offset), size);
        return noErr;
    }
    int fd = open_fd(s, 0);
    if (fd < 0) return dataNotOpenForRead;
    ssize_t n = pread(fd, out, size, offset);
    return n < 0 ? ioErr : noErr;
}

static int32_t write_data(struct dh_state *s, int64_t offset, const void *bytes, uint32_t size)
{
    if (s->type == HandleDataHandlerSubType) {
        uint32_t h = referenced_handle(s);
        if (!h) return dataNotOpenForWrite;
        if ((uint64_t)offset + size > s32_handle_size(h) && s32_handle_resize(h, (uint32_t)offset + size))
            return memFullErr;
        memmove((uint8_t *)qt_handle_data(h) + offset, bytes, size);
        return noErr;
    }
    int fd = open_fd(s, 1);
    if (fd < 0) return dataNotOpenForWrite;
    return pwrite(fd, bytes, size, offset) == (ssize_t)size ? noErr : ioErr;
}

static void complete(uint32_t proc, uint32_t request, uint32_t refcon, int32_t err)
{
    if (!proc) return;
    uint32_t args[3] = {request, refcon, (uint32_t)(int32_t)(int16_t)err};
    cpu_call(proc, args, 3);
}

static int32_t set_ref(struct dh_state *s, uint32_t handle)
{
    free(s->ref);
    s->ref = NULL;
    s->ref_size = s32_handle_size(handle);
    if (s->ref_size) {
        s->ref = malloc(s->ref_size);
        memcpy(s->ref, qt_handle_data(handle), s->ref_size);
    }
    if (s->fd >= 0) close(s->fd);
    s->fd = -1;
    s->writing = 0;
    s->has_path = qt_dataref_bytes_path(s->type, s->ref, s->ref_size, s->path, sizeof(s->path));
    return s->type == rAliasType && (!s->has_path || access(s->path, F_OK)) ? couldNotResolveDataRef : noErr;
}

static int32_t put_bytes(struct dh_state *s, const void *bytes, uint32_t size, int64_t *at)
{
    if (s->type != HandleDataHandlerSubType && !s->writing) return dataNotOpenForWrite;
    int64_t end = data_size(s);
    if (end < 0) end = 0;
    *at = end;
    uint8_t *copy = malloc((size_t)size + 1);
    memcpy(copy, bytes, size);
    int32_t err = write_data(s, end, copy, size);
    free(copy);
    return err;
}

static int32_t mac_file_type(const struct dh_state *s, uint32_t *type)
{
    uint8_t info[32] = {0};
    if (!s->has_path) return paramErr;
    if (access(s->path, F_OK)) return fnfErr;
    *type = s32_finder_info_read(s->path, info) ? (uint32_t)info[0] << 24 | (uint32_t)info[1] << 16 | (uint32_t)info[2] << 8 | info[3] : 0;
    if (!*type) *type = s32_type_for_name(s->path);
    return noErr;
}

static int32_t rename_file(struct dh_state *s, uint32_t dataref)
{
    char path[PATH_MAX];
    if (!s->has_path || !qt_dataref_bytes_path(s->type, qt_handle_data(dataref), s32_handle_size(dataref), path, sizeof(path)))
        return couldNotResolveDataRef;
    if (rename(s->path, path)) return errno == ENOENT ? fnfErr : ioErr;
    qt_file_forget(s->path);
    qt_file_forget(path);
    int writing = s->writing;
    set_ref(s, dataref);
    if (writing) open_fd(s, 1);
    return noErr;
}

static int32_t volume_list(uint32_t out)
{
    if (!out) return paramErr;
    uint32_t list = s32_handle_new(0, 0), block = gcalloc(1, 4), count = 0;
    for (uint32_t index = 1;; ++index) {
        const uint32_t args[] = {0, index, block, 0, 0, 0, 0};
        if ((int16_t)qt_toolbox("_FSGetVolumeInfo", args, 7) || s32_handle_resize(list, 6 * (count + 1))) break;
        gw16(gr32(list) + 6 * count, gr16(block));
        gw32(gr32(list) + 6 * count + 2, kDataHCanRead | kDataHCanWrite);
        ++count;
    }
    gfree(block);
    gw32(out, list);
    return noErr;
}

static int32_t add_movie(const struct dh_state *s, uint32_t movie, uint32_t id)
{
    struct qt_movie *m = qt_movie_of(movie);
    if (!s->has_path) return badComponentSelector;
    if (!m) return paramErr;
    uint32_t size = 0;
    int64_t offset = 0;
    uint8_t *bytes = qt_movie_serialize(m, &size);
    int err = !bytes || !qt_file_append(s->path, bytes, size, &offset);
    free(bytes);
    if (id) gw16(id, 0xffff);
    return err ? couldNotResolveDataRef : noErr;
}

static int32_t data_handler(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words)
{
    struct dh_state *s = self->state;
    uint32_t desc[5];
    qt_instance_description(self, desc);
    switch (selector) {
    case kComponentOpenSelect:
        s = calloc(1, sizeof(*s));
        s->type = desc[1];
        s->fd = -1;
        self->state = s;
        return noErr;
    case kComponentCloseSelect:
        if (s) {
            if (s->fd >= 0) close(s->fd);
            free(s->ref);
            free(s);
            self->state = NULL;
        }
        return noErr;
    case kComponentVersionSelect:
        return 0x00020000;
    case kComponentTargetSelect:
        return noErr;
    case kComponentCanDoSelect:
        switch ((int16_t)args[0]) {
        case kDataHGetDataSelect:
        case kDataHPutDataSelect:
        case kDataHFlushDataSelect:
        case kDataHOpenForWriteSelect:
        case kDataHCloseForWriteSelect:
        case kDataHOpenForReadSelect:
        case kDataHCloseForReadSelect:
        case kDataHSetDataRefSelect:
        case kDataHGetDataRefSelect:
        case kDataHCompareDataRefSelect:
        case kDataHTaskSelect:
        case kDataHScheduleDataSelect:
        case kDataHFinishDataSelect:
        case kDataHResolveDataRefSelect:
        case kDataHGetFileSizeSelect:
        case kDataHCanUseDataRefSelect:
        case kDataHWriteSelect:
        case kDataHSetFileSizeSelect:
        case kDataHCreateFileSelect:
        case kDataHGetPreferredBlockSizeSelect:
        case kDataHGetFileSize64Select:
        case kDataHScheduleData64Select:
        case kDataHWrite64Select:
        case kDataHGetDataRefAsTypeSelect:
        case kDataHCreateFileWithFlagsSelect:
        case kDataHDeleteFileSelect:
        case kDataHGetFileNameSelect:
        case kDataHGetInfoFlagsSelect:
            return 1;
        case kDataHFlushCacheSelect:
        case kDataHSetCacheSizeLimitSelect:
        case kDataHGetCacheSizeLimitSelect:
        case kDataHGetMacOSFileTypeSelect:
        case kDataHGetMIMETypeSelect:
        case kDataHSetMacOSFileTypeSelect:
        case kDataHSetTimeBaseSelect:
        case kDataHAppend64Select:
        case kDataHGetTemporaryDataRefCapabilitiesSelect:
        case kDataHRenameFileSelect:
        case kDataHPlaybackHintsSelect:
        case kDataHGetVolumeListSelect:
        case kDataHAddMovieSelect:
        case kDataHSetDataRefWithAnchorSelect:
        case kDataHReadAsyncSelect:
        case kDataHPollReadSelect:
        case kDataHGetInfoSelect:
        case kDataHUseTemporaryDataRefSelect:
            return desc[1] == rAliasType;
        }
        return 0;
    }
    if (!s) return badComponentInstance;
    if (s->type != rAliasType) {
        switch (selector) {
        case kDataHGetCacheSizeLimitSelect:
        case kDataHSetCacheSizeLimitSelect:
        case kDataHSetTimeBaseSelect:
        case kDataHPlaybackHintsSelect:
        case kDataHGetTemporaryDataRefCapabilitiesSelect:
        case kDataHRenameFileSelect:
            return badComponentSelector;
        case kDataHGetDataRefAsTypeSelect:
            if (args[0] != s->type) return badComponentSelector;
        }
    }
    switch (selector) {
    case kDataHSetDataRefSelect:
        return set_ref(s, args[0]);
    case kDataHGetDataRefSelect:
        if (args[0]) gw32(args[0], s->ref ? qt_handle_from(s->ref, s->ref_size) : 0);
        return noErr;
    case kDataHGetDataRefAsTypeSelect:
        if (args[0] == URLDataHandlerSubType && s->has_path) {
            CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)s->path, (CFIndex)strlen(s->path), false);
            if (!url) return paramErr;
            CFIndex length = CFURLGetBytes(url, NULL, 0);
            uint8_t *bytes = calloc(1, (size_t)length + 1);
            CFURLGetBytes(url, bytes, length);
            CFRelease(url);
            if (args[1]) gw32(args[1], qt_handle_from(bytes, (uint32_t)length + 1));
            free(bytes);
            return noErr;
        }
        if (args[0] != s->type) return paramErr;
        if (args[1]) gw32(args[1], s->ref ? qt_handle_from(s->ref, s->ref_size) : 0);
        return s->ref ? noErr : dataNoDataRef;
    case kDataHCompareDataRefSelect: {
        char path[PATH_MAX];
        int equal =
            qt_dataref_bytes_path(s->type, qt_handle_data(args[0]), s32_handle_size(args[0]), path, sizeof(path))
                ? s->has_path && !strcmp(path, s->path)
                : s32_handle_size(args[0]) == s->ref_size && s->ref &&
                      !memcmp(qt_handle_data(args[0]), s->ref, s->ref_size);
        if (args[1]) gw8(args[1], (uint8_t)equal);
        return noErr;
    }
    case kDataHOpenForReadSelect:
        if (!s->ref && s->type != HandleDataHandlerSubType) return dataNoDataRef;
        if (s->type == HandleDataHandlerSubType || s->type == PointerDataHandlerSubType) return noErr;
        return open_fd(s, 0) >= 0 ? noErr : couldNotResolveDataRef;
    case kDataHOpenForWriteSelect:
        if (s->type == HandleDataHandlerSubType) return noErr;
        if (!s->ref) return dataNoDataRef;
        if (s->writing) return dataAlreadyOpenForWrite;
        return open_fd(s, 1) >= 0 ? noErr : couldNotResolveDataRef;
    case kDataHCloseForWriteSelect:
        if (s->type != HandleDataHandlerSubType && !s->writing) return dataAlreadyClosed;
    case kDataHCloseForReadSelect:
        if (s->fd >= 0) close(s->fd);
        s->fd = -1;
        s->writing = 0;
        return noErr;
    case kDataHFlushDataSelect:
    case kDataHTaskSelect:
    case kDataHFinishDataSelect:
        return noErr;
    case kDataHResolveDataRefSelect: {
        char path[PATH_MAX];
        if (args[1]) gw8(args[1], 0);
        return s->type != rAliasType || qt_dataref_path(args[0], s->type, path, sizeof(path)) ? noErr : couldNotResolveDataRef;
    }
    case kDataHGetVolumeListSelect:
        if (s->type != rAliasType) return badComponentSelector;
        return volume_list(args[0]);
    case kDataHAddMovieSelect:
        return add_movie(s, args[0], args[1]);
    case kDataHSetDataRefWithAnchorSelect: {
        uint32_t ref = args[2];
        if (args[1] != s->type) return paramErr;
        return data_handler(self, kDataHSetDataRefSelect, &ref, 1);
    }
    case kDataHReadAsyncSelect: {
        int32_t err = args[0] && args[2] ? read_data(s, (int64_t)gr64(args[2]), g2h(args[0]), args[1]) : paramErr;
        if (!err) complete(args[3], args[0], args[4], err);
        return err;
    }
    case kDataHPollReadSelect:
    case kDataHGetInfoSelect:
        return paramErr;
    case kDataHUseTemporaryDataRefSelect:
        return noErr;
    case kDataHGetFileSizeSelect:
    case kDataHGetAvailableFileSizeSelect: {
        int64_t size = data_size(s);
        if (args[0]) gw32(args[0], (uint32_t)(size < 0 ? 0 : size > 0x7fffffff ? 0x7fffffff : size));
        return size < 0 ? couldNotResolveDataRef : noErr;
    }
    case kDataHGetFileSize64Select:
    case kDataHGetAvailableFileSize64Select: {
        int64_t size = data_size(s);
        if (args[0]) gw64(args[0], (uint64_t)(size < 0 ? 0 : size));
        return size < 0 ? couldNotResolveDataRef : noErr;
    }
    case kDataHGetFreeSpaceSelect:
    case kDataHGetFreeSpace64Select: {
        struct statvfs v;
        uint64_t free_bytes = 1u << 30;
        char directory[PATH_MAX];
        if (s->has_path) {
            parent_of(s->path, directory, sizeof(directory));
            if (!statvfs(directory, &v)) free_bytes = (uint64_t)v.f_bavail * v.f_frsize;
        }
        if (args[0]) {
            if (selector == kDataHGetFreeSpaceSelect)
                gw32(args[0], (uint32_t)(free_bytes > 0xffffffffu ? 0xffffffffu : free_bytes));
            else gw64(args[0], free_bytes);
        }
        return noErr;
    }
    case kDataHGetPreferredBlockSizeSelect:
        if (args[0]) gw32(args[0], 65536);
        return noErr;
    case kDataHIsStreamingDataHandlerSelect:
        if (args[0]) gw8(args[0], 0);
        return noErr;
    case kDataHCanUseDataRefSelect: {
        uint32_t flags = 0;
        char path[PATH_MAX];
        if (s->type == HandleDataHandlerSubType || s->type == PointerDataHandlerSubType)
            flags = kDataHCanRead | kDataHSpecialRead;
        else if (qt_dataref_bytes_path(s->type, qt_handle_data(args[0]), s32_handle_size(args[0]), path, sizeof(path)))
            flags = kDataHCanRead | kDataHCanWrite;
        if (s->type == HandleDataHandlerSubType) flags |= kDataHCanWrite | kDataHSpecialWrite;
        if (args[1]) gw32(args[1], flags);
        return noErr;
    }
    case kDataHGetDataSelect: {
        uint32_t h = args[0];
        int32_t h_offset = (int32_t)args[1], offset = (int32_t)args[2], size = (int32_t)args[3];
        if (!h || size < 0) return paramErr;
        if ((uint32_t)(h_offset + size) > s32_handle_size(h) && s32_handle_resize(h, (uint32_t)(h_offset + size)))
            return memFullErr;
        return read_data(s, offset, (uint8_t *)qt_handle_data(h) + h_offset, (uint32_t)size);
    }
    case kDataHScheduleDataSelect:
    case kDataHScheduleData64Select: {
        uint32_t place = args[0];
        int64_t offset = selector == kDataHScheduleDataSelect ? (int32_t)args[1] : (int64_t)gr64(args[1]);
        int32_t size = (int32_t)args[2];
        int32_t err = place && size > 0 ? read_data(s, offset, g2h(place), (uint32_t)size) : noErr;
        complete(args[5], place, args[3], err);
        return args[5] ? noErr : err;
    }
    case kDataHPutDataSelect: {
        uint32_t h = args[0];
        int32_t h_offset = (int32_t)args[1], size = (int32_t)args[3];
        if (!h || size < 0 || (uint32_t)(h_offset + size) > s32_handle_size(h)) return paramErr;
        int64_t at = -1;
        int32_t err = put_bytes(s, (uint8_t *)qt_handle_data(h) + h_offset, (uint32_t)size, &at);
        if (!err && args[2]) gw32(args[2], (uint32_t)at);
        return err;
    }
    case kDataHAppend64Select: {
        int64_t at = -1;
        if (!args[0] || (int32_t)args[2] < 0) return paramErr;
        int32_t err = put_bytes(s, g2h(args[0]), args[2], &at);
        if (!err && args[1]) gw64(args[1], (uint64_t)at);
        return err;
    }
    case kDataHGetInfoFlagsSelect:
        if (args[0]) gw32(args[0], s->type == URLDataHandlerSubType && !s->has_path ? 0 : kDataHInfoFlagNeverStreams);
        return noErr;
    case kDataHGetMacOSFileTypeSelect: {
        uint32_t type = 0;
        int32_t err = mac_file_type(s, &type);
        if (!err && args[0]) gw32(args[0], type);
        return err;
    }
    case kDataHSetMacOSFileTypeSelect: {
        uint8_t info[32] = {0};
        if (!s->has_path) return paramErr;
        s32_finder_info_read(s->path, info);
        for (int k = 0; k < 4; ++k) info[k] = (uint8_t)(args[0] >> (24 - 8 * k));
        return s32_finder_info_write(s->path, info) ? ioErr : noErr;
    }
    case kDataHGetMIMETypeSelect: {
        uint32_t type = 0;
        int32_t err = mac_file_type(s, &type);
        if (err || !args[0]) return err ? err : paramErr;
        char *mime = type == QT_FOURCC('M', 'o', 'o', 'V') ? strdup("video/quicktime") : s32_mime_for_name(s->path);
        size_t length = mime ? strlen(mime) : 0;
        if (length > 255) length = 255;
        gw8(args[0], (uint8_t)length);
        if (length) memcpy(g2h(args[0] + 1), mime, length);
        free(mime);
        return noErr;
    }
    case kDataHFlushCacheSelect:
    case kDataHSetTimeBaseSelect:
    case kDataHPlaybackHintsSelect:
        return noErr;
    case kDataHSetCacheSizeLimitSelect:
        s->cache_limit = args[0];
        return noErr;
    case kDataHGetCacheSizeLimitSelect:
        if (args[0]) gw32(args[0], s->cache_limit);
        return noErr;
    case kDataHGetTemporaryDataRefCapabilitiesSelect:
        if (args[0]) gw32(args[0], 0xf);
        return noErr;
    case kDataHRenameFileSelect:
        return rename_file(s, args[0]);
    case kDataHWriteSelect:
    case kDataHWrite64Select: {
        int64_t offset = selector == kDataHWriteSelect ? (int32_t)args[1] : (int64_t)gr64(args[1]);
        int32_t size = (int32_t)args[2];
        if (s->type != HandleDataHandlerSubType && !s->writing) return dataNotOpenForWrite;
        int32_t err = size > 0 && args[0] ? write_data(s, offset, g2h(args[0]), (uint32_t)size) : noErr;
        complete(args[3], args[0], args[4], err);
        return err;
    }
    case kDataHSetFileSizeSelect:
    case kDataHSetFileSize64Select: {
        int64_t size = selector == kDataHSetFileSizeSelect ? (int32_t)args[0] : (int64_t)gr64(args[0]);
        if (s->type == HandleDataHandlerSubType) return s32_handle_resize(referenced_handle(s), (uint32_t)size);
        int fd = open_fd(s, 1);
        return fd >= 0 && !ftruncate(fd, size) ? noErr : ioErr;
    }
    case kDataHCreateFileSelect:
    case kDataHCreateFileWithFlagsSelect: {
        if (s->type == HandleDataHandlerSubType) return noErr;
        if (!s->has_path) return couldNotResolveDataRef;
        int delete_existing = (uint8_t)args[1] != 0;
        if (s->fd >= 0) close(s->fd);
        s->fd = -1;
        int fd = open(s->path, O_RDWR | O_CREAT | (delete_existing ? O_TRUNC : O_EXCL), 0644);
        if (fd < 0 && errno == EEXIST && !delete_existing) return noErr;
        if (fd < 0) return ioErr;
        close(fd);
        uint8_t info[32] = {'M', 'o', 'o', 'V'};
        for (int k = 0; k < 4; ++k) info[4 + k] = (uint8_t)(args[0] >> (24 - 8 * k));
        s32_finder_info_write(s->path, info);
        qt_file_forget(s->path);
        return noErr;
    }
    case kDataHDeleteFileSelect:
        if (!s->has_path) return couldNotResolveDataRef;
        if (s->fd >= 0) close(s->fd);
        s->fd = -1;
        qt_file_forget(s->path);
        return unlink(s->path) ? fnfErr : noErr;
    case kDataHGetFileNameSelect: {
        if (args[0]) gw8(args[0], 0);
        if (!args[0] || !s->has_path) return paramErr;
        const char *slash = s->has_path ? strrchr(s->path, '/') : NULL;
        const char *name = slash ? slash + 1 : s->has_path ? s->path : "";
        size_t length = strlen(name);
        if (length > 255) length = 255;
        gw8(args[0], (uint8_t)length);
        memcpy(g2h(args[0] + 1), name, length);
        return noErr;
    }
    case 0x0044:
        return noErr;
    case kQTGetComponentPropertyInfoSelect:
    case kQTGetComponentPropertySelect:
    case kQTSetComponentPropertySelect:
        return kQTPropertyNotSupportedErr;
    }
    return badComponentSelector;
}

BRIDGE(b_GetDataHandler)
{
    uint32_t subtype = A(c, 1);
    uint32_t component = qt_find_component(0, QT_DATA_HANDLER_TYPE, subtype, 0);
    qt_set_error(component ? noErr : noDataHandler);
    R32(c, component);
}

static const struct bridge_def defs[] = {
    BFN("_QTNewDataReferenceFromFullPathCFString", b_QTNewDataReferenceFromFullPathCFString),
    BFN("_QTNewDataReferenceFromCFURL", b_QTNewDataReferenceFromCFURL),
    BFN("_QTNewDataReferenceFromURLCFString", b_QTNewDataReferenceFromURLCFString),
    BFN("_QTNewDataReferenceFromFSRef", b_QTNewDataReferenceFromFSRef),
    BFN("_QTNewDataReferenceFromFSRefCFString", b_QTNewDataReferenceFromFSRefCFString),
    BFN("_QTNewDataReferenceFromFSSpec", b_QTNewDataReferenceFromFSSpec),
    BFN("_QTNewDataReferenceWithDirectoryCFString", b_QTNewDataReferenceWithDirectoryCFString),
    BFN("_QTGetDataReferenceDirectoryDataReference", b_QTGetDataReferenceDirectoryDataReference),
    BFN("_QTGetDataReferenceFullPathCFString", b_QTGetDataReferenceFullPathCFString),
    BFN("_QTGetDataReferenceTargetNameCFString", b_QTGetDataReferenceTargetNameCFString),
    BFN("_QTGetDataHandlerDirectoryDataReference", b_QTGetDataHandlerDirectoryDataReference),
    BFN("_QTGetDataHandlerTargetNameCFString", b_QTGetDataHandlerTargetNameCFString),
    BFN("_QTGetDataHandlerFullPathCFString", b_QTGetDataHandlerFullPathCFString),
    BFN("_CanQuickTimeOpenDataRef", b_CanQuickTimeOpenDataRef),
    BFN("_CanQuickTimeOpenFile", b_CanQuickTimeOpenFile),
    BFN("_GetDataHandler", b_GetDataHandler),
};

void qt_dataref_init(void)
{
    const uint32_t appl = QT_FOURCC('a', 'p', 'p', 'l');
    qt_register_builtin(QT_DATA_HANDLER_TYPE, rAliasType, appl, 0, "File Data Handler", "Reads and writes files",
                        data_handler);
    qt_register_builtin(QT_DATA_HANDLER_TYPE, HandleDataHandlerSubType, appl, 0, "Handle Data Handler",
                        "Reads and writes handles", data_handler);
    qt_register_builtin(QT_DATA_HANDLER_TYPE, PointerDataHandlerSubType, appl, 0, "Pointer Data Handler",
                        "Reads memory", data_handler);
    qt_register_builtin(QT_DATA_HANDLER_TYPE, URLDataHandlerSubType, appl, 0, "URL Data Handler", "Reads file URLs",
                        data_handler);
}

void qt_dataref_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
