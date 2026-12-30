#include "carbon_files.h"
#include "cf.h"
#include "qt_internal.h"

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum {
    GraphicsImporterComponentType = QT_FOURCC('g', 'r', 'i', 'p'),
    GraphicsExporterComponentType = QT_FOURCC('g', 'r', 'e', 'x'),
    ditherCopy = 64,
    kGraphicsImporterDrawsAllPixels = 0,
    kGraphicsImporterDoesntDrawAllPixels = 1,
    codecLosslessQuality = 0x400,
    codecMaxQuality = 0x3ff,
    codecHighQuality = 0x300,
    codecNormalQuality = 0x200,
    codecBadDataErr = -8969,
    codecErr = -8960,
    noThumbnailFoundErr = -8994,
    IMAGE_DESC_SIZE = 86,
};

struct format {
    uint32_t type;
    const char *uti;
    const char *extension;
    uint32_t codec;
    const char *name;
    int read, write;
};

static struct format formats[] = {
    {QT_FOURCC('J', 'P', 'E', 'G'), "public.jpeg", "jpg ", QT_FOURCC('j', 'p', 'e', 'g'), "Photo - JPEG", 0, 0},
    {QT_FOURCC('P', 'N', 'G', 'f'), "public.png", "png ", QT_FOURCC('p', 'n', 'g', ' '), "PNG", 0, 0},
    {QT_FOURCC('T', 'I', 'F', 'F'), "public.tiff", "tif ", QT_FOURCC('t', 'i', 'f', 'f'), "TIFF", 0, 0},
    {QT_FOURCC('G', 'I', 'F', 'f'), "com.compuserve.gif", "gif ", QT_FOURCC('g', 'i', 'f', ' '), "GIF", 0, 0},
    {QT_FOURCC('B', 'M', 'P', 'f'), "com.microsoft.bmp", "bmp ", QT_FOURCC('r', 'a', 'w', ' '), "BMP", 0, 0},
    {QT_FOURCC('8', 'B', 'P', 'S'), "com.adobe.photoshop-image", "psd ", QT_FOURCC('r', 'a', 'w', ' '), "Photoshop", 0, 0},
    {QT_FOURCC('j', 'p', '2', ' '), "public.jpeg-2000", "jp2 ", QT_FOURCC('r', 'a', 'w', ' '), "JPEG 2000", 0, 0},
    {QT_FOURCC('T', 'P', 'I', 'C'), "com.truevision.tga-image", "tga ", QT_FOURCC('r', 'a', 'w', ' '), "TGA", 0, 0},
    {QT_FOURCC('.', 'S', 'G', 'I'), "com.sgi.sgi-image", "sgi ", QT_FOURCC('r', 'a', 'w', ' '), "SGI", 0, 0},
    {QT_FOURCC('q', 't', 'i', 'f'), NULL, "qtif", 0, "QuickTime Image", 1, 0},
    {QT_FOURCC('P', 'I', 'C', 'T'), NULL, "pict", QT_FOURCC('r', 'a', 'w', ' '), "Picture", 1, 0},
};

enum { FORMAT_COUNT = sizeof(formats) / sizeof(formats[0]) };

static struct format *format_of(uint32_t type)
{
    for (int k = 0; k < FORMAT_COUNT; ++k)
        if (formats[k].type == type) return &formats[k];
    return NULL;
}

static int has_type(CFArrayRef types, const char *uti)
{
    if (!types || !uti) return 0;
    CFStringRef wanted = CFStringCreateWithCString(NULL, uti, kCFStringEncodingASCII);
    int found = CFArrayContainsValue(types, CFRangeMake(0, CFArrayGetCount(types)), wanted);
    CFRelease(wanted);
    return found;
}

struct importer {
    uint32_t type;
    uint8_t *whole;
    size_t whole_size;
    uint8_t *bytes;
    size_t size;
    uint64_t offset, limit;
    uint32_t progress, progress_refcon;
    uint32_t dataref, dataref_type, data_handle;
    char path[PATH_MAX];
    size_t index, count;
    struct qt_image image;
    int decoded;
    uint32_t desc;
    uint32_t port, device;
    int16_t source[4];
    int has_source;
    int32_t matrix[9];
    uint32_t clip;
    uint32_t quality;
    int16_t mode;
    uint16_t op_color[3];
    uint32_t flags;
};

static void drop_image(struct importer *s)
{
    if (s->decoded) qt_image_free(&s->image);
    s->decoded = 0;
    if (s->desc) s32_handle_dispose(s->desc);
    s->desc = 0;
}

static int is_qtif(const uint8_t *b, size_t n)
{
    return n >= 16 && (qt_be32(b + 4) == QT_FOURCC('i', 'd', 's', 'c') || qt_be32(b + 4) == QT_FOURCC('i', 'd', 'a', 't'));
}

static uint32_t sniff(const uint8_t *bytes, size_t size)
{
    if (is_qtif(bytes, size)) return QT_FOURCC('q', 't', 'i', 'f');
    if (qt_is_picture(bytes, size)) return QT_FOURCC('P', 'I', 'C', 'T');
    CFDataRef data = CFDataCreateWithBytesNoCopy(NULL, bytes, (CFIndex)size, kCFAllocatorNull);
    CGImageSourceRef source = CGImageSourceCreateWithData(data, NULL);
    CFRelease(data);
    if (!source) return 0;
    CFStringRef type = CGImageSourceGetType(source);
    uint32_t found = 0;
    for (int k = 0; type && k < FORMAT_COUNT && !found; ++k) {
        if (!formats[k].uti || !formats[k].read) continue;
        CFStringRef uti = CFStringCreateWithCString(NULL, formats[k].uti, kCFStringEncodingASCII);
        if (CFEqual(uti, type)) found = formats[k].type;
        CFRelease(uti);
    }
    CFRelease(source);
    return found;
}

static void swap_desc(const uint8_t *be, uint32_t size, uint8_t *d)
{
    memcpy(d, be, size);
    uint32_t v32[] = {0, 4, 8, 20, 24, 28, 36, 40, 44};
    for (size_t k = 0; k < sizeof(v32) / sizeof(v32[0]); ++k) {
        uint32_t v = qt_be32(be + v32[k]);
        memcpy(d + v32[k], &v, 4);
    }
    uint32_t v16[] = {12, 14, 16, 18, 32, 34, 48, 82, 84};
    for (size_t k = 0; k < sizeof(v16) / sizeof(v16[0]); ++k) {
        uint16_t v = qt_be16(be + v16[k]);
        memcpy(d + v16[k], &v, 2);
    }
}

static int32_t decode_qtif(struct importer *s)
{
    const uint8_t *idsc = NULL, *idat = NULL;
    uint32_t idsc_size = 0, idat_size = 0;
    for (size_t at = 0; at + 8 <= s->size;) {
        uint32_t size = qt_be32(s->bytes + at), type = qt_be32(s->bytes + at + 4);
        if (size < 8 || at + size > s->size) break;
        if (type == QT_FOURCC('i', 'd', 's', 'c')) {
            idsc = s->bytes + at + 8;
            idsc_size = size - 8;
        } else if (type == QT_FOURCC('i', 'd', 'a', 't')) {
            idat = s->bytes + at + 8;
            idat_size = size - 8;
        }
        at += size;
    }
    if (!idsc || !idat || idsc_size < IMAGE_DESC_SIZE) return codecBadDataErr;
    uint32_t desc = s32_handle_new(idsc_size, 1);
    swap_desc(idsc, idsc_size, qt_handle_data(desc));
    int32_t err = qt_decode_frame(desc, idat, idat_size, &s->image);
    if (err) s32_handle_dispose(desc);
    else s->desc = desc;
    return err;
}

static int32_t decode(struct importer *s)
{
    if (s->decoded) return noErr;
    if (!s->bytes) return dataNoDataRef;
    int32_t err = s->type == QT_FOURCC('q', 't', 'i', 'f')   ? decode_qtif(s)
                  : s->type == QT_FOURCC('P', 'I', 'C', 'T') ? qt_picture_decode(s->bytes, s->size, &s->image)
                                                             : qt_imageio_decode(s->bytes, s->size, s->index, &s->image);
    if (!err) s->decoded = 1;
    return err;
}

static void apply_limits(struct importer *s)
{
    drop_image(s);
    uint64_t end = s->limit < s->whole_size ? s->limit : s->whole_size, start = s->offset < end ? s->offset : end;
    s->bytes = s->whole ? s->whole + start : NULL;
    s->size = (size_t)(end - start);
    s->index = 0;
    s->count = !s->bytes                                                                              ? 0
               : s->type == QT_FOURCC('q', 't', 'i', 'f') || s->type == QT_FOURCC('P', 'I', 'C', 'T') ? 1
                                                                                                      : qt_imageio_count(s->bytes, s->size);
}

static void set_bytes(struct importer *s, uint8_t *bytes, size_t size)
{
    free(s->whole);
    s->whole = bytes;
    s->whole_size = size;
    s->offset = 0;
    s->limit = INT64_MAX;
    apply_limits(s);
}

static void set_dataref(struct importer *s, uint32_t ref, uint32_t type)
{
    if (s->dataref) s32_handle_dispose(s->dataref);
    s->dataref = ref;
    s->dataref_type = type;
}

static int plain_bitmap(const struct importer *s, uint32_t *offset, uint32_t *size)
{
    const uint8_t *b = s->bytes;
    if (s->type != QT_FOURCC('B', 'M', 'P', 'f') || !b || s->size < 54 || b[0] != 'B' || b[1] != 'M') return 0;
    uint32_t at, header, compression, width, bits = b[28] | (uint32_t)b[29] << 8;
    int32_t height;
    memcpy(&at, b + 10, 4);
    memcpy(&header, b + 14, 4);
    memcpy(&width, b + 18, 4);
    memcpy(&height, b + 22, 4);
    memcpy(&compression, b + 30, 4);
    if (header < 40 || compression || (bits != 24 && bits != 32) || height <= 0 || !width || width > 0x7fff || height > 0x7fff) return 0;
    uint32_t bytes = ((width * bits / 8 + 3) & ~3u) * (uint32_t)height;
    if ((uint64_t)at + bytes > s->size) return 0;
    *offset = at;
    *size = bytes;
    return 1;
}

static uint8_t *read_file(const char *path, size_t *size)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *bytes = n > 0 ? malloc((size_t)n) : NULL;
    if (bytes && fread(bytes, 1, (size_t)n, f) != (size_t)n) {
        free(bytes);
        bytes = NULL;
    }
    fclose(f);
    *size = bytes ? (size_t)n : 0;
    return bytes;
}

static uint8_t *read_dataref(uint32_t ref, uint32_t type, size_t *size, char *path, size_t room)
{
    *size = 0;
    if (type == HandleDataHandlerSubType) {
        uint32_t h = ref && s32_handle_size(ref) >= 4 ? gr32(gr32(ref)) : 0;
        uint32_t n = h && gr32(h) ? s32_handle_size(h) : 0;
        uint8_t *bytes = n ? malloc(n) : NULL;
        if (bytes) memcpy(bytes, qt_handle_data(h), n);
        *size = bytes ? n : 0;
        return bytes;
    }
    if (type == PointerDataHandlerSubType) {
        uint32_t record = ref && gr32(ref) && s32_handle_size(ref) >= 8 ? gr32(ref) : 0;
        uint32_t n = record && gr32(record) ? gr32(record + 4) : 0;
        uint8_t *bytes = n ? malloc(n) : NULL;
        if (bytes) memcpy(bytes, g2h(gr32(record)), n);
        *size = bytes ? n : 0;
        return bytes;
    }
    if (!qt_dataref_path(ref, type, path, room)) return NULL;
    return read_file(path, size);
}

static uint32_t copy_handle(uint32_t h)
{
    return h && gr32(h) ? qt_handle_from(qt_handle_data(h), s32_handle_size(h)) : 0;
}

static void natural(struct importer *s, int16_t r[4])
{
    r[0] = r[1] = 0;
    r[2] = (int16_t)(s->decoded ? s->image.height : 0);
    r[3] = (int16_t)(s->decoded ? s->image.width : 0);
}

static void write_rect(uint32_t a, const int16_t r[4])
{
    for (int k = 0; k < 4; ++k) gw16(a + 2 * (uint32_t)k, (uint16_t)r[k]);
}

static void read_rect(uint32_t a, int16_t r[4])
{
    for (int k = 0; k < 4; ++k) r[k] = (int16_t)gr16(a + 2 * (uint32_t)k);
}

static void through_matrix(const struct importer *s, const int16_t in[4], int16_t out[4])
{
    int32_t fin[4] = {in[1] * 65536, in[0] * 65536, in[3] * 65536, in[2] * 65536}, fout[4];
    qt_matrix_transform_rect(s->matrix, fin, fout);
    out[0] = (int16_t)((fout[1] + 0x8000) >> 16);
    out[1] = (int16_t)((fout[0] + 0x8000) >> 16);
    out[2] = (int16_t)((fout[3] + 0x8000) >> 16);
    out[3] = (int16_t)((fout[2] + 0x8000) >> 16);
}

static void source_rect(struct importer *s, int16_t r[4])
{
    if (s->has_source) memcpy(r, s->source, 8);
    else natural(s, r);
}

static void map_onto(struct importer *s, const int16_t from[4], uint32_t to)
{
    int16_t r[4];
    if (!to) {
        qt_matrix_identity(s->matrix);
        return;
    }
    uint32_t block = gcalloc(1, 52);
    read_rect(to, r);
    write_rect(block + 36, from);
    write_rect(block + 44, r);
    const uint32_t args[] = {block, block + 36, block + 44};
    qt_toolbox("_RectMatrix", args, 3);
    for (int k = 0; k < 9; ++k) s->matrix[k] = (int32_t)gr32(block + 4 * (uint32_t)k);
    gfree(block);
}

static uint32_t image_desc(struct importer *s)
{
    if (s->desc) return copy_handle(s->desc);
    struct format *f = format_of(s->type);
    uint32_t desc = s32_handle_new(IMAGE_DESC_SIZE, 1), d = gr32(desc);
    gw32(d, IMAGE_DESC_SIZE);
    gw32(d + 4, f && f->codec ? f->codec : QT_FOURCC('r', 'a', 'w', ' '));
    gw32(d + 20, QT_FOURCC('a', 'p', 'p', 'l'));
    gw32(d + 28, codecNormalQuality);
    gw16(d + 32, (uint16_t)s->image.width);
    gw16(d + 34, (uint16_t)s->image.height);
    gw32(d + 36, 72 << 16);
    gw32(d + 40, 72 << 16);
    uint32_t at, bytes;
    int bitmap = plain_bitmap(s, &at, &bytes);
    if (bitmap) gw32(d + 4, QT_FOURCC('W', 'R', 'L', 'E'));
    gw32(d + 44, bitmap ? 0 : (uint32_t)s->size);
    gw16(d + 48, 1);
    const char *name = f ? f->name : "None";
    gw8(d + 50, (uint8_t)strlen(name));
    memcpy(g2h(d + 51), name, strlen(name));
    gw16(d + 82, (uint16_t)(s->image.alpha ? 32 : 24));
    gw16(d + 84, 0xffff);
    return desc;
}

static void tell_progress(struct importer *s, int message, uint32_t done)
{
    if (!s->progress || s->progress == (uint32_t)-1) return;
    const uint32_t args[] = {(uint32_t)message, done, s->progress_refcon};
    cpu_call(s->progress, args, 3);
}

static int32_t draw(struct importer *s)
{
    int32_t err = decode(s);
    if (err) return err;
    uint32_t port = s->port ? s->port : qt_current_port();
    struct qt_pixels dst, view;
    if (!qt_port_pixels(port, &dst)) return paramErr;
    qt_image_view(&s->image, &view);
    int16_t sr[4], dr[4];
    source_rect(s, sr);
    through_matrix(s, sr, dr);
    tell_progress(s, 0, 0);
    qt_draw_frame(&s->image, sr, &dst, dr, s->mode, s->op_color, s->clip, s->quality >= codecHighQuality);
    qt_port_drawn(port, dr);
    tell_progress(s, 2, 0x10000);
    return noErr;
}

static uint32_t as_picture(struct importer *s)
{
    int16_t sr[4], dr[4];
    if (decode(s)) return 0;
    source_rect(s, sr);
    through_matrix(s, sr, dr);
    return dr[2] > dr[0] && dr[3] > dr[1] ? qt_picture_scaled(&s->image, sr, dr[0], dr[1], dr[2] - dr[0], dr[3] - dr[1]) : 0;
}

static int32_t save_bytes(const char *path, uint32_t handle, const uint8_t *bytes, size_t size)
{
    if (handle) return qt_handle_set(handle, bytes, (uint32_t)size);
    FILE *f = fopen(path, "wb");
    if (!f) return permErr;
    size_t wrote = fwrite(bytes, 1, size, f);
    fclose(f);
    return wrote == size ? noErr : ioErr;
}

static int target_of(uint32_t ref, uint32_t type, char *path, size_t room, uint32_t *handle)
{
    *handle = type == HandleDataHandlerSubType && ref && s32_handle_size(ref) >= 4 ? gr32(gr32(ref)) : 0;
    return *handle || qt_dataref_path(ref, type, path, room);
}

static int32_t save_picture(struct importer *s, const char *path, uint32_t handle)
{
    int32_t err = decode(s);
    if (err) return err;
    uint32_t pic = qt_picture_from_image(&s->image);
    size_t n = s32_handle_size(pic);
    uint8_t *bytes = calloc(1, n + 512);
    memcpy(bytes + 512, qt_handle_data(pic), n);
    s32_handle_dispose(pic);
    err = save_bytes(path, handle, bytes, n + 512);
    free(bytes);
    return err;
}

static int32_t save_qtif(struct importer *s, const char *path, uint32_t handle)
{
    int32_t err = decode(s);
    if (err) return err;
    if (s->type == QT_FOURCC('q', 't', 'i', 'f')) return save_bytes(path, handle, s->bytes, s->size);
    uint32_t desc = image_desc(s), d = gr32(desc), type = gr32(d + 4);
    int as_is = type == QT_FOURCC('j', 'p', 'e', 'g') || type == QT_FOURCC('p', 'n', 'g', ' ') || type == QT_FOURCC('t', 'i', 'f', 'f') || type == QT_FOURCC('g', 'i', 'f', ' ');
    size_t row = (size_t)s->image.width * 4, data = as_is ? s->size : row * (size_t)s->image.height, n = s32_handle_size(desc);
    if (!as_is) {
        gw32(d + 4, QT_FOURCC('r', 'a', 'w', ' '));
        gw16(d + 82, 32);
    }
    gw32(d + 44, (uint32_t)data);
    uint8_t *bytes = calloc(1, 16 + n + data);
    qt_put32(bytes, (uint32_t)n + 8);
    memcpy(bytes + 4, "idsc", 4);
    swap_desc(qt_handle_data(desc), (uint32_t)n, bytes + 8);
    qt_put32(bytes + 8 + n, (uint32_t)data + 8);
    memcpy(bytes + 12 + n, "idat", 4);
    if (as_is) memcpy(bytes + 16 + n, s->bytes, data);
    for (int y = 0; !as_is && y < s->image.height; ++y)
        memcpy(bytes + 16 + n + row * (size_t)y, s->image.argb + (size_t)s->image.row_bytes * (size_t)y, row);
    s32_handle_dispose(desc);
    err = save_bytes(path, handle, bytes, 16 + n + data);
    free(bytes);
    return err;
}

static int32_t export_as(uint32_t importer, uint32_t type, uint32_t ref, uint32_t ref_type)
{
    uint32_t exporter = qt_open_default(GraphicsExporterComponentType, type);
    if (!exporter) return cantFindHandler;
    const uint32_t out[] = {ref, ref_type};
    int32_t err = qt_component_call(exporter, 0x002d, &importer, 1);
    if (!err) err = qt_component_call(exporter, 0x003e, out, 2);
    uint32_t none = 0;
    if (!err) err = qt_component_call(exporter, 0x0001, &none, 1);
    qt_close_component(exporter);
    return err;
}

static void add_leaf(uint32_t container, uint32_t parent, uint32_t type, const void *bytes, uint32_t size)
{
    uint32_t block = gmalloc(size ? size : 1);
    memcpy(g2h(block), bytes, size);
    const uint32_t args[] = {container, parent, type, 0, 0, size, block, 0};
    qt_toolbox("_QTInsertChild", args, 8);
    gfree(block);
}

static int32_t type_list(int exports, uint32_t out)
{
    if (!out) return paramErr;
    const uint32_t made[] = {out};
    int32_t err = (int16_t)qt_toolbox("_QTNewAtomContainer", made, 1);
    uint32_t container = gr32(out), slot = gcalloc(1, 4);
    for (int k = 0; !err && k < FORMAT_COUNT; ++k) {
        const struct format *f = &formats[k];
        if (exports ? !f->write : !f->read) continue;
        const uint32_t args[] = {container, 0, exports ? QT_FOURCC('e', 'x', 'p', 'o') : QT_FOURCC('g', 'r', 'o', 'p'), 0, 0, 0, 0, slot};
        qt_toolbox("_QTInsertChild", args, 8);
        uint8_t type[4], extension[4];
        qt_put32(type, f->type);
        memcpy(extension, f->extension, 4);
        char name[8] = "a.";
        for (int j = 0; j < 4 && f->extension[j] != ' '; ++j) name[2 + j] = f->extension[j];
        char *mime = s32_mime_for_name(name);
        const char *kind = mime ? mime : "application/octet-stream";
        if (exports) add_leaf(container, gr32(slot), QT_FOURCC('f', 't', 'y', 'p'), type, 4);
        add_leaf(container, gr32(slot), QT_FOURCC('e', 'x', 't', ' '), extension, 4);
        add_leaf(container, gr32(slot), QT_FOURCC('d', 'e', 's', 'c'), f->name, (uint32_t)strlen(f->name));
        add_leaf(container, gr32(slot), QT_FOURCC('m', 'i', 'm', 'e'), kind, (uint32_t)strlen(kind));
        free(mime);
    }
    gfree(slot);
    return err;
}

static int32_t create_cgimage(struct importer *s, uint32_t out)
{
    int32_t err = decode(s);
    if (err) return err;
    if (out) gw32(out, cf_give(qt_image_cgimage(&s->image, s->image.alpha)));
    return noErr;
}

static int32_t color_profile(struct importer *s, uint32_t out)
{
    if (!out) return paramErr;
    gw32(out, 0);
    if (!s->bytes || s->type == QT_FOURCC('q', 't', 'i', 'f')) return noErr;
    CFDataRef data = CFDataCreateWithBytesNoCopy(NULL, s->bytes, (CFIndex)s->size, kCFAllocatorNull);
    CGImageSourceRef source = CGImageSourceCreateWithData(data, NULL);
    CFRelease(data);
    CGImageRef image = source ? CGImageSourceCreateImageAtIndex(source, s->index, NULL) : NULL;
    CFDataRef icc = image && CGImageGetColorSpace(image) ? CGColorSpaceCopyICCData(CGImageGetColorSpace(image)) : NULL;
    CFDictionaryRef props = source ? CGImageSourceCopyPropertiesAtIndex(source, s->index, NULL) : NULL;
    int tagged = props && CFDictionaryGetValue(props, kCGImagePropertyProfileName);
    if (icc && tagged) gw32(out, qt_handle_from(CFDataGetBytePtr(icc), (uint32_t)CFDataGetLength(icc)));
    if (props) CFRelease(props);
    if (icc) CFRelease(icc);
    if (image) CGImageRelease(image);
    if (source) CFRelease(source);
    return noErr;
}

static int32_t importer_component(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words)
{
    struct importer *s = self->state;
    uint32_t a0 = words > 0 ? args[0] : 0, a1 = words > 1 ? args[1] : 0, a2 = words > 2 ? args[2] : 0;
    switch (selector) {
    case kComponentOpenSelect: {
        uint32_t desc[5];
        qt_instance_description(self, desc);
        s = calloc(1, sizeof(*s));
        s->type = desc[1];
        s->mode = ditherCopy;
        s->op_color[0] = s->op_color[1] = s->op_color[2] = 0x8000;
        s->quality = codecHighQuality;
        qt_matrix_identity(s->matrix);
        self->state = s;
        return noErr;
    }
    case kComponentCloseSelect:
        if (s) {
            drop_image(s);
            free(s->whole);
            if (s->clip) qt_dispose_region(s->clip);
            if (s->dataref) s32_handle_dispose(s->dataref);
            free(s);
        }
        self->state = NULL;
        return noErr;
    case kComponentVersionSelect:
        return 0x00010000;
    case kComponentTargetSelect:
        return noErr;
    case kComponentCanDoSelect:
        return words && (((int16_t)a0 >= 0x0001 && (int16_t)a0 <= 0x0025) || ((int16_t)a0 >= 0x0029 && (int16_t)a0 <= 0x003A) ||
                         ((int16_t)a0 >= 0x003D && (int16_t)a0 <= 0x0042) || ((int16_t)a0 >= kComponentVersionSelect && (int16_t)a0 < 0));
    }
    if (!s) return badComponentInstance;
    switch (selector) {
    case 0x0001: {
        size_t size = 0;
        uint8_t *bytes = read_dataref(a0, a1, &size, s->path, sizeof(s->path));
        if (!bytes) return couldNotResolveDataRef;
        set_dataref(s, copy_handle(a0), a1);
        s->data_handle = a1 == HandleDataHandlerSubType ? gr32(gr32(a0)) : 0;
        set_bytes(s, bytes, size);
        return noErr;
    }
    case 0x0002:
        if (a0) gw32(a0, copy_handle(s->dataref));
        if (a1) gw32(a1, s->dataref_type);
        return noErr;
    case 0x0003: {
        char path[PATH_MAX];
        size_t size = 0;
        uint8_t *bytes = a0 && qt_fsspec_path(a0, path, sizeof(path)) ? read_file(path, &size) : NULL;
        if (!bytes) return fnfErr;
        memcpy(s->path, path, sizeof(path));
        set_dataref(s, qt_dataref_for_path(path), rAliasType);
        s->data_handle = 0;
        set_bytes(s, bytes, size);
        return noErr;
    }
    case 0x0004: {
        char path[PATH_MAX];
        if (!a0 || !s->dataref || !qt_dataref_path(s->dataref, s->dataref_type, path, sizeof(path))) return paramErr;
        s32_spec_store(a0, path);
        return noErr;
    }
    case 0x0005: {
        uint32_t n = a0 && gr32(a0) ? s32_handle_size(a0) : 0;
        uint8_t *bytes = n ? malloc(n) : NULL;
        if (bytes) memcpy(bytes, qt_handle_data(a0), n);
        s->data_handle = a0;
        uint8_t ref[4];
        memcpy(ref, &a0, 4);
        set_dataref(s, a0 ? qt_handle_from(ref, 4) : 0, HandleDataHandlerSubType);
        set_bytes(s, bytes, n);
        return noErr;
    }
    case 0x0006:
        if (a0) gw32(a0, s->data_handle);
        return s->data_handle ? noErr : paramErr;
    case 0x0007: {
        int32_t err = decode(s);
        if (!err && a0) gw32(a0, image_desc(s));
        return err;
    }
    case 0x0008:
    case 0x002E: {
        uint32_t offset = 0, size = (uint32_t)s->size;
        plain_bitmap(s, &offset, &size);
        if (selector == 0x0008) {
            if (a0) gw32(a0, offset);
            if (a1) gw32(a1, size);
        } else {
            if (a0) gw64(a0, offset);
            if (a1) gw64(a1, size);
        }
        return noErr;
    }
    case 0x003D:
        if (a0) gw64(a0, s->offset);
        if (a1) gw64(a1, s->size);
        return noErr;
    case 0x0009:
        if (!a0 || (uint64_t)a1 + a2 > s->size) return paramErr;
        memcpy(g2h(a0), s->bytes + a1, a2);
        return noErr;
    case 0x002F: {
        uint64_t at = a1 ? gr64(a1) : 0;
        if (!a0 || at + a2 > s->size) return paramErr;
        memcpy(g2h(a0), s->bytes + at, a2);
        return noErr;
    }
    case 0x000A:
        if (s->clip) qt_dispose_region(s->clip);
        s->clip = 0;
        if (a0) {
            s->clip = qt_new_region();
            qt_region_copy(a0, s->clip);
        }
        return noErr;
    case 0x000B:
        if (a0) {
            uint32_t r = 0;
            if (s->clip) {
                r = qt_new_region();
                qt_region_copy(s->clip, r);
            }
            gw32(a0, r);
        }
        return noErr;
    case 0x000C:
        s->has_source = a0 != 0;
        if (a0) read_rect(a0, s->source);
        return noErr;
    case 0x000D:
    case 0x0035: {
        int32_t err = decode(s);
        if (err) return err;
        int16_t r[4];
        if (s->has_source && selector == 0x000D) memcpy(r, s->source, 8);
        else natural(s, r);
        if (a0) write_rect(a0, r);
        return noErr;
    }
    case 0x000E: {
        int32_t err = decode(s);
        int16_t r[4];
        natural(s, r);
        if (a0) write_rect(a0, r);
        return err;
    }
    case 0x000F:
        return draw(s);
    case 0x0010:
        s->port = a0;
        s->device = a1;
        return noErr;
    case 0x0011:
        if (a0) gw32(a0, s->port ? s->port : qt_current_port());
        if (a1) gw32(a1, s->device);
        return noErr;
    case 0x0012:
        if (a0)
            for (int k = 0; k < 9; ++k) s->matrix[k] = (int32_t)gr32(a0 + 4 * (uint32_t)k);
        else
            qt_matrix_identity(s->matrix);
        return noErr;
    case 0x0013:
    case 0x0032:
        if (a0) {
            int32_t identity[9];
            qt_matrix_identity(identity);
            const int32_t *m = selector == 0x0013 ? s->matrix : identity;
            for (int k = 0; k < 9; ++k) gw32(a0 + 4 * (uint32_t)k, (uint32_t)m[k]);
        }
        return noErr;
    case 0x0014:
    case 0x0037:
    case 0x0015:
    case 0x0038: {
        int32_t err = decode(s);
        int16_t r[4], out[4];
        if (selector == 0x0014 || selector == 0x0015) natural(s, r);
        else source_rect(s, r);
        if (selector == 0x0014 || selector == 0x0037) {
            map_onto(s, r, a0);
            return err;
        }
        through_matrix(s, r, out);
        if (a0) write_rect(a0, out);
        return err;
    }
    case 0x0023: {
        int32_t err = decode(s);
        if (err) return err;
        if (!a0) return paramErr;
        gw32(a0, as_picture(s));
        return noErr;
    }
    case 0x0016:
    case 0x001B:
    case 0x0024:
    case 0x0040:
    case 0x0041:
    case 0x0042: {
        char path[PATH_MAX];
        uint32_t handle = 0;
        int to_type = selector == 0x0024 || selector == 0x0042;
        uint32_t where = to_type ? a2 : a0, where_type = to_type ? (words > 3 ? args[3] : 0) : a1;
        int file = selector == 0x0016 || selector == 0x001B || selector == 0x0024;
        int found = file ? where && qt_fsspec_path(where, path, sizeof(path)) : target_of(where, where_type, path, sizeof(path), &handle);
        if (!found) return fnfErr;
        if (selector == 0x0016 || selector == 0x0040) return save_picture(s, path, handle);
        if (selector == 0x001B || selector == 0x0041) return save_qtif(s, path, handle);
        if (!file) return export_as(self->handle, a0, where, where_type);
        uint32_t ref = qt_dataref_for_path(path);
        int32_t err = export_as(self->handle, a0, ref, rAliasType);
        s32_handle_dispose(ref);
        return err;
    }
    case 0x0017:
        s->mode = (int16_t)a0;
        if (a1)
            for (int k = 0; k < 3; ++k) s->op_color[k] = gr16(a1 + 2 * (uint32_t)k);
        return noErr;
    case 0x0018:
    case 0x0034:
        if (a0) gw32(a0, (uint32_t)(int32_t)(selector == 0x0018 ? s->mode : ditherCopy));
        if (a1)
            for (int k = 0; k < 3; ++k) gw16(a1 + 2 * (uint32_t)k, selector == 0x0018 ? s->op_color[k] : 0x8000);
        return noErr;
    case 0x0019:
        s->quality = a0;
        return noErr;
    case 0x001A:
        if (a0) gw32(a0, s->quality);
        return noErr;
    case 0x001C:
        s->offset = a0;
        s->limit = a1 == 0xffffffffu ? INT64_MAX : a1;
        apply_limits(s);
        return noErr;
    case 0x0030:
        s->offset = a0 ? gr64(a0) : 0;
        s->limit = a1 ? gr64(a1) : INT64_MAX;
        apply_limits(s);
        return noErr;
    case 0x001D:
        if (a0) gw32(a0, (uint32_t)s->offset);
        if (a1) gw32(a1, s->limit > 0xffffffffu ? 0xffffffffu : (uint32_t)s->limit);
        return noErr;
    case 0x0031:
        if (a0) gw64(a0, s->offset);
        if (a1) gw64(a1, s->limit);
        return noErr;
    case 0x0029:
        s->progress = a0 ? gr32(a0) : 0;
        s->progress_refcon = a0 ? gr32(a0 + 4) : 0;
        return noErr;
    case 0x002A:
        if (a0) gw32(a0, s->progress);
        if (a0) gw32(a0 + 4, s->progress_refcon);
        return noErr;
    case 0x0021:
    case 0x0025:
        return type_list(selector == 0x0025, a0);
    case 0x003E:
        return noThumbnailFoundErr;
    case 0x001E:
        if (a0) gw32(a0, copy_handle(s->dataref));
        if (a1) gw32(a1, s->dataref_type);
        return noErr;
    case 0x001F:
        if (a0) gw8(a0, (uint8_t)(decode(s) == noErr));
        return noErr;
    case 0x0020:
        return noErr;
    case 0x0022: {
        int32_t err = decode(s);
        if (a0) gw16(a0, (uint16_t)(s->image.alpha ? kGraphicsImporterDoesntDrawAllPixels : kGraphicsImporterDrawsAllPixels));
        return err;
    }
    case 0x002B:
        if (a0) gw32(a0, (uint32_t)s->count);
        return noErr;
    case 0x002C:
        if (!a0) return noErr;
        if ((size_t)a0 > s->count) return paramErr;
        drop_image(s);
        s->index = a0 - 1;
        return noErr;
    case 0x002D:
        if (a0) gw32(a0, (uint32_t)s->index + 1);
        return noErr;
    case 0x0033:
        if (a0) gw32(a0, 0);
        return noErr;
    case 0x0036:
        return color_profile(s, a0);
    case 0x0039:
        s->flags = a0;
        return noErr;
    case 0x003A:
        if (a0) gw32(a0, s->flags);
        return noErr;
    case 0x003F:
        return create_cgimage(s, a0);
    case kQTGetComponentPropertyInfoSelect:
    case kQTGetComponentPropertySelect:
    case kQTSetComponentPropertySelect:
        return kQTPropertyNotSupportedErr;
    }
    return badComponentSelector;
}

enum { INPUT_NONE, INPUT_PORT, INPUT_PIXMAP, INPUT_CGIMAGE, INPUT_CONTEXT, INPUT_IMPORTER, INPUT_PICTURE, INPUT_DATA };
enum { FROM_HANDLE = 1, FROM_POINTER, FROM_DATAREF };
enum { OUTPUT_NONE, OUTPUT_PATH, OUTPUT_HANDLE };

struct exporter {
    uint32_t type;
    int input, output;
    uint32_t input_ref, input_desc;
    const void *cgimage;
    uint8_t *data;
    uint32_t data_size;
    int from;
    uint32_t in_dataref, in_dataref_type, in_offset, in_limit;
    char path[PATH_MAX];
    uint32_t out_handle, mark, out_offset, out_most;
    int keep_rest;
    uint32_t quality, method, target_size, interlace, flags;
    int depth, dont_recompress, exif, thumbnail;
    uint32_t thumbnail_width, thumbnail_height;
    uint32_t hres, vres;
    uint32_t file_type, creator;
    uint32_t progress, progress_refcon, profile;
};

static int is_jpeg(const struct exporter *s) { return s->type == QT_FOURCC('J', 'P', 'E', 'G'); }
static int is_png(const struct exporter *s) { return s->type == QT_FOURCC('P', 'N', 'G', 'f'); }
static int is_tiff(const struct exporter *s) { return s->type == QT_FOURCC('T', 'I', 'F', 'F'); }

static int supported(const struct exporter *s, int16_t selector)
{
    switch (selector) {
    case 0x000F:
    case 0x0010:
    case 0x0015:
    case 0x0016:
    case 0x0019:
    case 0x001A:
        return is_jpeg(s);
    case 0x0011:
    case 0x0012:
        return is_png(s);
    case 0x0017:
    case 0x0018:
        return is_tiff(s);
    case 0x0013:
    case 0x0014:
    case 0x004C:
    case 0x004D:
    case 0x004E:
    case 0x004F:
        return is_jpeg(s) || is_tiff(s);
    }
    return 1;
}

static void clear_input(struct exporter *s)
{
    if (s->cgimage) CFRelease(s->cgimage);
    s->cgimage = NULL;
    free(s->data);
    s->data = NULL;
    if (s->input_desc) s32_handle_dispose(s->input_desc);
    s->input_desc = 0;
    if (s->in_dataref) s32_handle_dispose(s->in_dataref);
    s->in_dataref = 0;
    s->in_offset = 0;
    s->in_limit = 0xffffffffu;
    s->from = 0;
    s->input = INPUT_NONE;
}

static int32_t input_image(struct exporter *s, struct qt_image *img)
{
    memset(img, 0, sizeof(*img));
    struct qt_pixels src, view;
    switch (s->input) {
    case INPUT_PORT:
    case INPUT_PIXMAP: {
        int ok = s->input == INPUT_PORT ? qt_port_pixels(s->input_ref, &src) : qt_pixmap_pixels(s->input_ref, &src);
        if (!ok) return paramErr;
        int width = src.bounds[3] - src.bounds[1], height = src.bounds[2] - src.bounds[0];
        if (!qt_image_alloc(img, width, height)) return memFullErr;
        qt_image_view(img, &view);
        int16_t dr[4] = {0, 0, (int16_t)height, (int16_t)width};
        qt_copy_pixels(&src, src.bounds, &view, dr, 0, 0);
        img->alpha = 1;
        return noErr;
    }
    case INPUT_CGIMAGE:
        return qt_cgimage_to_image(s->cgimage, img);
    case INPUT_CONTEXT: {
        CGImageRef made = CGBitmapContextCreateImage((CGContextRef)s->cgimage);
        int32_t err = made ? qt_cgimage_to_image(made, img) : paramErr;
        if (made) CGImageRelease(made);
        return err;
    }
    case INPUT_PICTURE: {
        uint32_t n = s32_handle_size(s->input_ref);
        uint8_t *bytes = calloc(1, (size_t)n + 512);
        if (n) memcpy(bytes + 512, qt_handle_data(s->input_ref), n);
        int32_t err = qt_picture_decode(bytes, (size_t)n + 512, img);
        free(bytes);
        return err;
    }
    case INPUT_IMPORTER: {
        struct qt_instance *i = qt_instance_of(s->input_ref);
        struct importer *g = i ? i->state : NULL;
        uint32_t desc[5] = {0};
        if (i) qt_instance_description(i, desc);
        if (!g || desc[0] != GraphicsImporterComponentType) return paramErr;
        int32_t err = decode(g);
        if (err) return err;
        if (!qt_image_alloc(img, g->image.width, g->image.height)) return memFullErr;
        memcpy(img->argb, g->image.argb, (size_t)img->row_bytes * (size_t)img->height);
        img->alpha = g->image.alpha;
        return noErr;
    }
    case INPUT_DATA:
        if (s->in_offset > s->data_size) return codecBadDataErr;
        return qt_decode_frame(s->input_desc, s->data + s->in_offset, (s->in_limit < s->data_size ? s->in_limit : s->data_size) - s->in_offset, img);
    }
    return paramErr;
}

static struct importer *input_importer(const struct exporter *s)
{
    struct qt_instance *i = s->input == INPUT_IMPORTER ? qt_instance_of(s->input_ref) : NULL;
    return i ? i->state : NULL;
}

static uint32_t input_description(struct exporter *s, const struct qt_image *img)
{
    struct importer *g = input_importer(s);
    if (g) return decode(g) ? 0 : image_desc(g);
    if (s->input == INPUT_DATA) return copy_handle(s->input_desc);
    struct importer plain = {.type = 0, .image = *img, .limit = INT64_MAX};
    uint32_t desc = image_desc(&plain), d = gr32(desc);
    if (s->input == INPUT_PICTURE) gw32(d + 4, QT_FOURCC('q', 'd', 'r', 'w'));
    if (s->input == INPUT_CGIMAGE || s->input == INPUT_CONTEXT) gw32(d + 4, QT_FOURCC('c', 'g', 'i', 'm'));
    else gw16(d + 82, 24);
    return desc;
}

static const uint8_t *input_data(struct exporter *s, uint32_t *size)
{
    struct importer *g = input_importer(s);
    *size = g ? (uint32_t)g->size : s->input == INPUT_DATA ? s->data_size : 0;
    return g ? g->bytes : s->input == INPUT_DATA ? s->data : NULL;
}

static int32_t write_output(struct exporter *s, const uint8_t *bytes, size_t size)
{
    if (size > s->out_most || s->mark > s->out_most - size) return endOfDataReached;
    size_t at = (size_t)s->out_offset + s->mark, end = at + size;
    if (s->output == OUTPUT_HANDLE) {
        if (end > s32_handle_size(s->out_handle) && s32_handle_resize(s->out_handle, (uint32_t)end)) return memFullErr;
        memcpy((uint8_t *)qt_handle_data(s->out_handle) + at, bytes, size);
    } else if (s->output == OUTPUT_PATH) {
        FILE *f = fopen(s->path, "r+b");
        if (!f) f = fopen(s->path, "w+b");
        if (!f) return permErr;
        fseek(f, (long)at, SEEK_SET);
        size_t wrote = fwrite(bytes, 1, size, f);
        fclose(f);
        if (wrote != size) return ioErr;
    } else {
        return paramErr;
    }
    s->mark += (uint32_t)size;
    return noErr;
}

static int32_t read_output(struct exporter *s, uint8_t *out, uint32_t offset, uint32_t size)
{
    size_t at = (size_t)s->out_offset + offset;
    if (s->output == OUTPUT_HANDLE) {
        if (at + size > s32_handle_size(s->out_handle)) return eofErr;
        memcpy(out, (uint8_t *)qt_handle_data(s->out_handle) + at, size);
        return noErr;
    }
    FILE *f = s->output == OUTPUT_PATH ? fopen(s->path, "rb") : NULL;
    if (!f) return paramErr;
    fseek(f, (long)at, SEEK_SET);
    size_t got = fread(out, 1, size, f);
    fclose(f);
    return got == size ? noErr : eofErr;
}

static int32_t finish_output(struct exporter *s)
{
    size_t end = (size_t)s->out_offset + s->mark;
    if (s->output == OUTPUT_HANDLE) return s->keep_rest ? noErr : s32_handle_resize(s->out_handle, (uint32_t)end);
    if (!s->keep_rest && truncate(s->path, (off_t)end)) return ioErr;
    uint8_t info[32] = {0};
    s32_finder_info_read(s->path, info);
    for (int k = 0; k < 4; ++k) {
        info[k] = (uint8_t)(s->file_type >> (24 - 8 * k));
        info[4 + k] = (uint8_t)(s->creator >> (24 - 8 * k));
    }
    s32_finder_info_write(s->path, info);
    return noErr;
}

static int32_t draw_input(struct exporter *s, uint32_t port, uint32_t source, uint32_t place)
{
    struct qt_image img;
    struct qt_pixels dst;
    int32_t err = input_image(s, &img);
    if (err) return err;
    int16_t sr[4] = {0, 0, (int16_t)img.height, (int16_t)img.width}, dr[4];
    if (source) read_rect(source, sr);
    memcpy(dr, sr, 8);
    if (place) read_rect(place, dr);
    if (!port) port = qt_current_port();
    if (qt_port_pixels(port, &dst)) {
        qt_draw_frame(&img, sr, &dst, dr, 0, NULL, 0, 0);
        qt_port_drawn(port, dr);
    } else {
        err = paramErr;
    }
    qt_image_free(&img);
    return err;
}

static int32_t settings_out(struct exporter *s, uint32_t out)
{
    if (!out) return paramErr;
    const uint32_t made[] = {out};
    int32_t err = (int16_t)qt_toolbox("_QTNewAtomContainer", made, 1);
    if (err) return err;
    uint8_t v[8];
    qt_put32(v, (uint32_t)s->depth);
    add_leaf(gr32(out), 0, QT_FOURCC('d', 'e', 'p', 't'), v, 4);
    qt_put32(v, s->hres);
    qt_put32(v + 4, s->vres);
    add_leaf(gr32(out), 0, QT_FOURCC('r', 'e', 's', 'o'), v, 8);
    if (is_jpeg(s)) {
        qt_put32(v, s->quality);
        add_leaf(gr32(out), 0, QT_FOURCC('q', 'u', 'a', 'l'), v, 4);
    }
    return noErr;
}

static int setting(uint32_t container, uint32_t type, uint32_t *values, int count)
{
    uint32_t block = gcalloc(1, 12);
    const uint32_t find[] = {container, 0, type, 1, 0};
    uint32_t atom = qt_toolbox("_QTFindChildByIndex", find, 5);
    const uint32_t get[] = {container, atom, block, block + 4};
    int ok = atom && !(int16_t)qt_toolbox("_QTGetAtomDataPtr", get, 4) && gr32(block) >= 4u * (uint32_t)count;
    for (int k = 0; ok && k < count; ++k) values[k] = qt_be32((const uint8_t *)g2h(gr32(block + 4)) + 4 * k);
    gfree(block);
    return ok;
}

static int32_t settings_in(struct exporter *s, uint32_t container)
{
    uint32_t v[2];
    if (!container) return paramErr;
    if (setting(container, QT_FOURCC('d', 'e', 'p', 't'), v, 1)) s->depth = (int32_t)v[0];
    if (setting(container, QT_FOURCC('q', 'u', 'a', 'l'), v, 1)) s->quality = v[0];
    if (setting(container, QT_FOURCC('r', 'e', 's', 'o'), v, 2)) {
        s->hres = v[0];
        s->vres = v[1];
    }
    return noErr;
}

static int32_t settings_text(struct exporter *s, uint32_t out)
{
    char text[128];
    struct format *f = format_of(s->type);
    int n = snprintf(text, sizeof(text), "%s", f ? f->name : "");
    if (is_jpeg(s)) n += snprintf(text + n, sizeof(text) - (size_t)n, ", Quality: %u%%", s->quality * 100 / codecLosslessQuality);
    if (s->depth) n += snprintf(text + n, sizeof(text) - (size_t)n, ", Depth: %d", s->depth);
    if (!out) return paramErr;
    gw32(out, qt_handle_from((const uint8_t *)text, (uint32_t)n));
    return noErr;
}

static int32_t do_export(struct exporter *s, uint32_t written)
{
    struct format *f = format_of(s->type);
    if (!f || !f->write) return cantFindHandler;
    if (s->input == INPUT_NONE || s->output == OUTPUT_NONE) return paramErr;
    struct qt_image img;
    int32_t err = input_image(s, &img);
    if (err) return err;
    int lossless = s->type != QT_FOURCC('J', 'P', 'E', 'G');
    double quality = lossless ? -1 : (s->quality >= codecLosslessQuality ? 1.0 : s->quality / (double)codecMaxQuality);
    int alpha = s->depth == 32 && (s->type == QT_FOURCC('P', 'N', 'G', 'f') || s->type == QT_FOURCC('T', 'I', 'F', 'F'));
    size_t size = 0;
    uint8_t *bytes = qt_imageio_encode(&img, f->uti, quality, alpha, s->hres ? s->hres / 65536.0 : 72, &size);
    qt_image_free(&img);
    if (!bytes) return codecErr;
    s->mark = 0;
    err = write_output(s, bytes, size);
    free(bytes);
    if (!err) err = finish_output(s);
    if (!err && written) gw32(written, (uint32_t)size);
    return err;
}

static int32_t exporter_component(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words)
{
    struct exporter *s = self->state;
    uint32_t a0 = words > 0 ? args[0] : 0, a1 = words > 1 ? args[1] : 0, a2 = words > 2 ? args[2] : 0;
    switch (selector) {
    case kComponentOpenSelect: {
        uint32_t desc[5];
        qt_instance_description(self, desc);
        s = calloc(1, sizeof(*s));
        s->type = desc[1];
        s->quality = codecNormalQuality;
        s->hres = s->vres = 72 << 16;
        s->method = 32773;
        s->in_limit = s->out_most = 0xffffffffu;
        s->file_type = s->type;
        s->creator = QT_FOURCC('o', 'g', 'l', 'e');
        self->state = s;
        return noErr;
    }
    case kComponentCloseSelect:
        if (s) {
            clear_input(s);
            if (s->profile) s32_handle_dispose(s->profile);
            free(s);
        }
        self->state = NULL;
        return noErr;
    case kComponentVersionSelect:
        return 0x00010000;
    case kComponentTargetSelect:
        return noErr;
    case kComponentCanDoSelect:
        return words && ((int16_t)a0 < 0 ? (int16_t)a0 >= kComponentVersionSelect
                                         : (int16_t)a0 >= 0x0001 && (int16_t)a0 <= 0x0055 && (int16_t)a0 != 0x000A && (int16_t)a0 != 0x000B &&
                                               (int16_t)a0 != 0x001F && (int16_t)a0 != 0x0020 && supported(s, (int16_t)a0));
    }
    if (!s) return badComponentInstance;
    if (!supported(s, selector)) return badComponentSelector;
    switch (selector) {
    case 0x0001:
        return do_export(s, a0);
    case 0x0006:
        return do_export(s, 0);
    case 0x0002:
        if (a0) {
            struct importer *g = input_importer(s);
            gw8(a0, is_jpeg(s) && ((g && g->type == s->type) || (s->input == INPUT_DATA && gr32(gr32(s->input_desc) + 4) == QT_FOURCC('j', 'p', 'e', 'g'))));
        }
        return noErr;
    case 0x0003: {
        uint32_t n;
        const uint8_t *bytes = input_data(s, &n);
        if (!bytes) return badComponentSelector;
        if (s->output == OUTPUT_NONE) return paramErr;
        s->mark = 0;
        int32_t err = write_output(s, bytes, n);
        return err ? err : finish_output(s);
    }
    case 0x0004:
        if (a0) gw8(a0, 1);
        return noErr;
    case 0x0005:
        return a0 ? badComponentSelector : paramErr;
    case 0x0009:
        return type_list(0, a0);
    case 0x000C:
        return settings_in(s, a0);
    case 0x000D:
        return settings_out(s, a0);
    case 0x000E:
        return settings_text(s, a0);
    case 0x000F:
        s->dont_recompress = (uint8_t)a0 != 0;
        return noErr;
    case 0x0010:
        if (a0) gw8(a0, (uint8_t)s->dont_recompress);
        return noErr;
    case 0x0011:
        s->interlace = a0;
        return noErr;
    case 0x0012:
        if (a0) gw32(a0, s->interlace);
        return noErr;
    case 0x0013:
    case 0x0014:
        return noErr;
    case 0x0015:
        s->target_size = a0;
        return noErr;
    case 0x0016:
        if (a0) gw32(a0, s->target_size);
        return noErr;
    case 0x0017:
        s->method = a0;
        return noErr;
    case 0x0018:
        if (a0) gw32(a0, s->method);
        return noErr;
    case 0x0021:
        if (s->profile) s32_handle_dispose(s->profile);
        s->profile = copy_handle(a0);
        return noErr;
    case 0x0022:
        if (a0) gw32(a0, copy_handle(s->profile));
        return noErr;
    case 0x0023:
        s->progress = a0 ? gr32(a0) : 0;
        s->progress_refcon = a0 ? gr32(a0 + 4) : 0;
        return noErr;
    case 0x0024:
        if (a0) gw32(a0, s->progress);
        if (a0) gw32(a0 + 4, s->progress_refcon);
        return noErr;
    case 0x0026:
        if (s->from != FROM_DATAREF) return paramErr;
        if (a0) gw32(a0, copy_handle(s->in_dataref));
        if (a1) gw32(a1, s->in_dataref_type);
        return noErr;
    case 0x0028: {
        char path[PATH_MAX];
        if (!a0 || s->from != FROM_DATAREF || !qt_dataref_path(s->in_dataref, s->in_dataref_type, path, sizeof(path))) return paramErr;
        s32_spec_store(a0, path);
        return noErr;
    }
    case 0x002A:
        if (s->from != FROM_HANDLE) return nilHandleErr;
        if (a0) gw32(a0, s->input_ref);
        return noErr;
    case 0x002C:
        if (s->from != FROM_POINTER) return paramErr;
        if (a0) gw32(a0, s->input_ref);
        if (a1) gw32(a1, s->data_size);
        return noErr;
    case 0x002F:
        clear_input(s);
        s->input = INPUT_PICTURE;
        s->input_ref = a0;
        return noErr;
    case 0x0030:
        if (s->input != INPUT_PICTURE) return paramErr;
        if (a0) gw32(a0, s->input_ref);
        return noErr;
    case 0x0035:
        s->in_offset = a0;
        s->in_limit = a1;
        return noErr;
    case 0x0036:
        if (a0) gw32(a0, s->in_offset);
        if (a1) gw32(a1, s->in_limit);
        return noErr;
    case 0x0037:
        if (a0) gw8(a0, s->input == INPUT_IMPORTER || s->input == INPUT_DATA);
        return noErr;
    case 0x0038: {
        uint32_t n;
        if (!input_data(s, &n)) return paramErr;
        if (a0) gw32(a0, n);
        return noErr;
    }
    case 0x0039: {
        uint32_t n;
        const uint8_t *bytes = input_data(s, &n);
        if (!bytes || !a0) return paramErr;
        if ((uint64_t)a1 + a2 > n) return eofErr;
        memcpy(g2h(a0), bytes + a1, a2);
        return noErr;
    }
    case 0x003A:
    case 0x003C: {
        struct qt_image img;
        int32_t err = input_image(s, &img);
        if (err) return err;
        uint32_t desc = input_description(s, &img);
        qt_image_free(&img);
        if (!desc) return paramErr;
        if (a0) gw32(a0, selector == 0x003A ? desc : gr16(gr32(desc) + 82));
        if (selector == 0x003C || !a0) s32_handle_dispose(desc);
        return noErr;
    }
    case 0x003D:
        return draw_input(s, a0, a2, words > 3 ? args[3] : 0);
    case 0x003F: {
        uint8_t ref[4];
        memcpy(ref, &s->out_handle, 4);
        if (s->output == OUTPUT_NONE) return paramErr;
        if (a0) gw32(a0, s->output == OUTPUT_HANDLE ? qt_handle_from(ref, 4) : qt_dataref_for_path(s->path));
        if (a1) gw32(a1, s->output == OUTPUT_HANDLE ? HandleDataHandlerSubType : rAliasType);
        return noErr;
    }
    case 0x0041:
        if (!a0 || s->output != OUTPUT_PATH) return paramErr;
        s32_spec_store(a0, s->path);
        return access(s->path, F_OK) ? fnfErr : noErr;
    case 0x0044:
        s->out_offset = a0;
        s->out_most = a1;
        s->keep_rest = !(uint8_t)a2;
        return noErr;
    case 0x0045:
        if (a0) gw32(a0, s->out_offset);
        if (a1) gw32(a1, s->out_most);
        if (a2) gw8(a2, !s->keep_rest);
        return noErr;
    case 0x0048:
        return a0 ? write_output(s, g2h(a0), a1) : paramErr;
    case 0x0049:
        s->mark = a0;
        return noErr;
    case 0x004A:
        if (a0) gw32(a0, s->mark);
        return noErr;
    case 0x004B:
        return a0 ? read_output(s, g2h(a0), a1, a2) : paramErr;
    case 0x004C:
        s->thumbnail = (uint8_t)a0 != 0;
        s->thumbnail_width = a1;
        s->thumbnail_height = a2;
        return noErr;
    case 0x004D:
        if (a0) gw8(a0, (uint8_t)s->thumbnail);
        if (a1) gw32(a1, s->thumbnail_width);
        if (a2) gw32(a2, s->thumbnail_height);
        return noErr;
    case 0x004E:
        s->exif = (uint8_t)a0 != 0;
        return noErr;
    case 0x004F:
        if (a0) gw8(a0, (uint8_t)s->exif);
        return noErr;
    case 0x0052: {
        clear_input(s);
        const void *context = s32_cf_from_guest(a0);
        if (!context) return paramErr;
        s->cgimage = CFRetain(context);
        s->input = INPUT_CONTEXT;
        return noErr;
    }
    case 0x0053:
        if (s->input != INPUT_CONTEXT) return paramErr;
        if (a0) gw32(a0, s32_cf_to_guest(s->cgimage));
        return noErr;
    case 0x0054:
        s->flags = a0;
        return noErr;
    case 0x0055:
        if (a0) gw32(a0, s->flags);
        return noErr;
    case 0x0007:
        if (a0) gw32(a0, s->type);
        if (a1) gw32(a1, QT_FOURCC('o', 'g', 'l', 'e'));
        return noErr;
    case 0x0047:
        if (a0) gw32(a0, s->file_type);
        if (a1) gw32(a1, s->creator);
        return noErr;
    case 0x0046:
        s->file_type = a0;
        s->creator = a1;
        return noErr;
    case 0x0008: {
        struct format *f = format_of(s->type);
        const char *e = f ? f->extension : "    ";
        if (a0) gw32(a0, QT_FOURCC(toupper(e[0]), toupper(e[1]), toupper(e[2]), toupper(e[3])));
        return noErr;
    }
    case 0x0019:
        s->quality = a0;
        return noErr;
    case 0x001A:
        if (a0) gw32(a0, s->quality);
        return noErr;
    case 0x001B:
        s->hres = a0;
        s->vres = a1;
        return noErr;
    case 0x001C:
        if (a0) gw32(a0, s->hres);
        if (a1) gw32(a1, s->vres);
        return noErr;
    case 0x001D:
        s->depth = (int32_t)a0;
        return noErr;
    case 0x001E:
        if (a0) gw32(a0, (uint32_t)s->depth);
        return noErr;
    case 0x0025:
    case 0x0027: {
        clear_input(s);
        size_t size = 0;
        char path[PATH_MAX];
        uint8_t *bytes = selector == 0x0025 ? read_dataref(a0, a1, &size, path, sizeof(path))
                         : a0 && qt_fsspec_path(a0, path, sizeof(path)) ? read_file(path, &size)
                                                                        : NULL;
        if (!bytes) return couldNotResolveDataRef;
        s->data = bytes;
        s->data_size = (uint32_t)size;
        s->input_desc = copy_handle(selector == 0x0025 ? a2 : a1);
        s->input = INPUT_DATA;
        s->from = FROM_DATAREF;
        s->in_dataref = selector == 0x0025 ? copy_handle(a0) : qt_dataref_for_path(path);
        s->in_dataref_type = selector == 0x0025 ? a1 : rAliasType;
        return noErr;
    }
    case 0x0029:
    case 0x002B: {
        clear_input(s);
        uint32_t n = selector == 0x0029 ? (a0 && gr32(a0) ? s32_handle_size(a0) : 0) : a1;
        const void *from = selector == 0x0029 ? qt_handle_data(a0) : (a0 ? g2h(a0) : NULL);
        if (!from || !n) return paramErr;
        s->data = malloc(n);
        memcpy(s->data, from, n);
        s->data_size = n;
        s->input_desc = copy_handle(selector == 0x0029 ? a1 : a2);
        s->input = INPUT_DATA;
        s->input_ref = a0;
        s->from = selector == 0x0029 ? FROM_HANDLE : FROM_POINTER;
        return noErr;
    }
    case 0x002D:
        clear_input(s);
        s->input = INPUT_IMPORTER;
        s->input_ref = a0;
        return noErr;
    case 0x002E:
        if (s->input != INPUT_IMPORTER) return paramErr;
        if (a0) gw32(a0, s->input_ref);
        return noErr;
    case 0x0031:
    case 0x0033:
        clear_input(s);
        s->input = selector == 0x0031 ? INPUT_PORT : INPUT_PIXMAP;
        s->input_ref = a0;
        return noErr;
    case 0x0032:
    case 0x0034:
        if (s->input != (selector == 0x0032 ? INPUT_PORT : INPUT_PIXMAP)) return paramErr;
        if (a0) gw32(a0, s->input_ref);
        return noErr;
    case 0x0050: {
        clear_input(s);
        const void *image = s32_cf_from_guest(a0);
        if (!image) return paramErr;
        s->cgimage = CFRetain(image);
        s->input = INPUT_CGIMAGE;
        return noErr;
    }
    case 0x0051:
        if (s->input != INPUT_CGIMAGE) return paramErr;
        if (a0) gw32(a0, s32_cf_to_guest(s->cgimage));
        return noErr;
    case 0x003B: {
        struct qt_image img;
        int32_t err = input_image(s, &img);
        if (!err && a0) {
            int16_t r[4] = {0, 0, (int16_t)img.height, (int16_t)img.width};
            write_rect(a0, r);
        }
        qt_image_free(&img);
        return err;
    }
    case 0x003E:
        if (a1 == HandleDataHandlerSubType && a0 && s32_handle_size(a0) >= 4) {
            s->out_handle = gr32(gr32(a0));
            s->output = OUTPUT_HANDLE;
            return noErr;
        }
        if (!qt_dataref_path(a0, a1, s->path, sizeof(s->path))) return couldNotResolveDataRef;
        s->output = OUTPUT_PATH;
        return noErr;
    case 0x0040:
        if (!a0 || !qt_fsspec_path(a0, s->path, sizeof(s->path))) return fnfErr;
        s->output = OUTPUT_PATH;
        return noErr;
    case 0x0042:
        if (!a0) return paramErr;
        s->out_handle = a0;
        s->output = OUTPUT_HANDLE;
        return noErr;
    case 0x0043:
        if (a0) gw32(a0, s->output == OUTPUT_HANDLE ? s->out_handle : 0);
        return noErr;
    case kQTGetComponentPropertyInfoSelect:
    case kQTGetComponentPropertySelect:
    case kQTSetComponentPropertySelect:
        return kQTPropertyNotSupportedErr;
    }
    return badComponentSelector;
}

static uint32_t importers[FORMAT_COUNT];

static int32_t open_importer(const uint8_t *bytes, size_t size, uint32_t *out)
{
    qt_ensure_builtins();
    uint32_t type = bytes ? sniff(bytes, size) : 0;
    for (int k = 0; k < FORMAT_COUNT; ++k) {
        if (formats[k].type == type && importers[k]) return qt_open_component(importers[k], out);
    }
    return cantFindHandler;
}

static int32_t importer_for(uint8_t *bytes, size_t size, uint32_t ref, uint32_t ref_type, uint32_t out)
{
    if (!out) {
        free(bytes);
        return paramErr;
    }
    gw32(out, 0);
    if (!bytes) return couldNotResolveDataRef;
    uint32_t instance = 0;
    int32_t err = open_importer(bytes, size, &instance);
    if (err) {
        free(bytes);
        return err;
    }
    struct importer *s = qt_instance_of(instance)->state;
    s->dataref = ref;
    s->dataref_type = ref_type;
    set_bytes(s, bytes, size);
    gw32(out, instance);
    return noErr;
}

BRIDGE(b_GetGraphicsImporterForDataRef)
{
    char path[PATH_MAX];
    size_t size = 0;
    uint8_t *bytes = read_dataref(A(c, 0), A(c, 1), &size, path, sizeof(path));
    R32(c, (uint32_t)importer_for(bytes, size, copy_handle(A(c, 0)), A(c, 1), A(c, 2)));
}

BRIDGE(b_GetGraphicsImporterForFile)
{
    char path[PATH_MAX];
    size_t size = 0;
    uint8_t *bytes = A(c, 0) && qt_fsspec_path(A(c, 0), path, sizeof(path)) ? read_file(path, &size) : NULL;
    if (!bytes && A(c, 1)) {
        gw32(A(c, 1), 0);
        R32(c, (uint32_t)fnfErr);
        return;
    }
    R32(c, (uint32_t)importer_for(bytes, size, qt_dataref_for_path(path), rAliasType, A(c, 1)));
}

static const struct bridge_def defs[] = {
    BFN("_GetGraphicsImporterForDataRef", b_GetGraphicsImporterForDataRef),
    BFN("_GetGraphicsImporterForDataRefWithFlags", b_GetGraphicsImporterForDataRef),
    BFN("_GetGraphicsImporterForFile", b_GetGraphicsImporterForFile),
    BFN("_GetGraphicsImporterForFileWithFlags", b_GetGraphicsImporterForFile),
};

void qt_graphics_init(void)
{
    CFArrayRef readable = CGImageSourceCopyTypeIdentifiers(), writable = CGImageDestinationCopyTypeIdentifiers();
    const uint32_t appl = QT_FOURCC('a', 'p', 'p', 'l');
    for (int k = 0; k < FORMAT_COUNT; ++k) {
        struct format *f = &formats[k];
        if (f->uti) {
            f->read = has_type(readable, f->uti);
            f->write = has_type(writable, f->uti);
        }
        if (f->read)
            importers[k] = qt_register_builtin(GraphicsImporterComponentType, f->type, appl, 0, f->name, f->name,
                                               importer_component);
        if (f->write) qt_register_builtin(GraphicsExporterComponentType, f->type, appl, 0, f->name, f->name, exporter_component);
    }
    if (readable) CFRelease(readable);
    if (writable) CFRelease(writable);
}

void qt_graphics_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
