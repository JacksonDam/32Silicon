#ifndef S32_QT_INTERNAL_H
#define S32_QT_INTERNAL_H

#include "bridge.h"
#include "handles.h"

#include <MacTypes.h>
#include <stdint.h>

#ifndef __MACERRORS__
enum {
    noScrapErr = -100,
    noTypeErr = -102,
    memFullErr = -108,
    nilHandleErr = -109,
    paramErr = -50,
    fnfErr = -43,
    ioErr = -36,
    eofErr = -39,
    permErr = -54,
    cDepthErr = -157,
    resFNotFound = -193,
    couldNotResolveDataRef = -2000,
    badImageDescription = -2001,
    cantFindHandler = -2003,
    cantOpenHandler = -2004,
    badComponentType = -2005,
    noMediaHandler = -2006,
    noDataHandler = -2007,
    invalidMedia = -2008,
    invalidTrack = -2009,
    invalidMovie = -2010,
    invalidDataRef = -2012,
    invalidHandler = -2013,
    invalidDuration = -2014,
    invalidTime = -2015,
    badEditList = -2017,
    mediaTypesDontMatch = -2018,
    progressProcAborted = -2019,
    movieToolboxUninitialized = -2020,
    userDataItemNotFound = -2026,
    maxSizeToGrowTooSmall = -2027,
    badTrackIndex = -2028,
    trackIDNotFound = -2029,
    timeNotInTrack = -2031,
    timeNotInMedia = -2032,
    badEditIndex = -2033,
    internalQuickTimeError = -2034,
    invalidSampleNum = -2037,
    invalidSampleDescIndex = -2039,
    invalidSampleDescription = -2041,
    dataNotOpenForRead = -2042,
    dataNotOpenForWrite = -2043,
    dataAlreadyOpenForWrite = -2044,
    dataAlreadyClosed = -2045,
    endOfDataReached = -2046,
    dataNoDataRef = -2047,
    noMovieFound = -2048,
    invalidDataRefContainer = -2049,
    badDataRefIndex = -2050,
    cannotFindAtomErr = -2101,
    notLeafAtomErr = -2102,
    atomsNotOfSameTypeErr = -2103,
    atomIndexInvalidErr = -2104,
    duplicateAtomTypeAndIDErr = -2105,
    invalidAtomErr = -2106,
    invalidAtomContainerErr = -2107,
    invalidAtomTypeErr = -2108,
    unknownFormatErr = -2114,
    invalidComponentID = -3000,
    validInstancesExist = -3001,
    componentNotCaptured = -3002,
    codecUnimpErr = -8962,
};

#define badComponentInstance ((int32_t)0x80008001)
#define badComponentSelector ((int32_t)0x80008002)
#endif

enum {
    kQTPropertyBadValueSizeErr = -2184,
    kQTPropertyReadOnlyErr = -2191,
    kQTIncompatibleDescriptionErr = -2166,
    kQTPropertyNotSupportedErr = -2195,
    kQTPropertyAskLaterErr = -2200,
};

#define QT_FOURCC(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

#ifndef __COMPONENTS__
enum {
    kComponentOpenSelect = -1,
    kComponentCloseSelect = -2,
    kComponentCanDoSelect = -3,
    kComponentVersionSelect = -4,
    kComponentRegisterSelect = -5,
    kComponentTargetSelect = -6,
    kComponentUnregisterSelect = -7,
    kComponentGetPublicResourceSelect = -10,
};
#endif

enum {
    kQTGetComponentPropertyInfoSelect = -11,
    kQTGetComponentPropertySelect = -12,
    kQTSetComponentPropertySelect = -13,
};

#ifndef __QUICKDRAW__
enum {
    k32ARGBPixelFormat = 0x20,
    k24RGBPixelFormat = 0x18,
    k24BGRPixelFormat = QT_FOURCC('2', '4', 'B', 'G'),
    k16BE555PixelFormat = 0x10,
    k8IndexedPixelFormat = 0x08,
    k8IndexedGrayPixelFormat = 0x28,
    k32BGRAPixelFormat = QT_FOURCC('B', 'G', 'R', 'A'),
    k32RGBAPixelFormat = QT_FOURCC('R', 'G', 'B', 'A'),
    k32ABGRPixelFormat = QT_FOURCC('A', 'B', 'G', 'R'),
    k2vuyPixelFormat = QT_FOURCC('2', 'v', 'u', 'y'),
    kYUVSPixelFormat = QT_FOURCC('y', 'u', 'v', 's'),
};
#endif

static inline uint16_t qt_be16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static inline uint32_t qt_be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static inline uint64_t qt_be64(const uint8_t *p) { return (uint64_t)qt_be32(p) << 32 | qt_be32(p + 4); }
static inline void qt_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}
static inline void qt_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}
static inline void qt_put64(uint8_t *p, uint64_t v)
{
    qt_put32(p, (uint32_t)(v >> 32));
    qt_put32(p + 4, (uint32_t)v);
}

static inline uint32_t qt_toolbox(const char *name, const uint32_t *args, unsigned count)
{
    uint32_t function = bridge_lookup(name);
    return function ? (uint32_t)cpu_call(function, args, count) : 0;
}

void qt_set_error(int32_t error);
void qt_set_error_proc(uint32_t proc, uint32_t refcon);
int32_t qt_last_error(void);

static inline void *qt_handle_data(uint32_t h) { return h && gr32(h) ? g2h(gr32(h)) : NULL; }
static inline uint32_t qt_handle_from(const void *bytes, uint32_t size)
{
    uint32_t h = s32_handle_new(size, 0);
    if (h && size) memcpy(g2h(gr32(h)), bytes, size);
    return h;
}
static inline int32_t qt_handle_set(uint32_t h, const void *bytes, uint32_t size)
{
    int32_t err = s32_handle_resize(h, size);
    if (!err && size) memmove(g2h(gr32(h)), bytes, size);
    return err;
}

struct qt_component;
struct qt_instance;
typedef int32_t (*qt_component_fn)(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words);

struct qt_instance {
    uint32_t magic;
    uint32_t handle;
    struct qt_component *component;
    uint32_t storage;
    void *state;
    int32_t error;
    uint32_t target;
};

uint32_t qt_register_builtin(uint32_t type, uint32_t subtype, uint32_t manufacturer, uint32_t flags, const char *name,
                             const char *info, qt_component_fn fn);
struct qt_instance *qt_instance_of(uint32_t handle);
void qt_instance_description(const struct qt_instance *i, uint32_t desc[5]);
int qt_instance_is(uint32_t handle, qt_component_fn fn);
int qt_component_is_guest(uint32_t component);
int32_t qt_component_call(uint32_t instance, int16_t selector, const uint32_t *args, unsigned words);
uint32_t qt_find_component(uint32_t previous, uint32_t type, uint32_t subtype, uint32_t manufacturer);
int32_t qt_open_component(uint32_t component, uint32_t *instance);
int32_t qt_close_component(uint32_t instance);
uint32_t qt_open_default(uint32_t type, uint32_t subtype);
int qt_component_description(uint32_t component, uint32_t desc[5]);
int qt_component_icon_family(uint32_t component, int16_t *family, int16_t *res_file);
void qt_ensure_builtins(void);
int s32_au_kind(uint32_t handle);
uint32_t s32_au_find_next(uint32_t previous, uint32_t description);
void s32_au_prewarm(void);
uint32_t s32_au_count(uint32_t description);
int32_t s32_au_info(uint32_t component, uint32_t cd, uint32_t name_handle, uint32_t info_handle);
int32_t s32_au_open(uint32_t component, uint32_t *instance);
int32_t s32_au_close(uint32_t instance);
uint32_t s32_au_version(uint32_t handle);
uint32_t s32_au_instance_component(uint32_t instance);
void qt_components_register(void);

int qt_upp_known(uint32_t upp);

uint64_t qt_microseconds(void);
void qt_time_init(void);
void qt_time_register(void);
uint32_t qt_new_timebase(void);
uint64_t qt_this_thread(void);
int32_t qt_change_thread(uint64_t *thread, int attach);
void qt_tell_thread(uint64_t thread, uint32_t here, uint32_t anywhere);
void qt_dispose_timebase(uint32_t tb);
int64_t qt_timebase_value(uint32_t tb, int32_t scale);
void qt_timebase_set_value(uint32_t tb, int64_t value, int32_t scale);
int32_t qt_timebase_rate(uint32_t tb);
void qt_timebase_set_rate(uint32_t tb, int32_t rate);
void qt_timebase_set_bounds(uint32_t tb, int64_t start, int64_t stop, int32_t scale);
void qt_timebase_task(void);
uint32_t qt_wall_timebase(void);
uint32_t qt_timebase_clock(uint32_t tb);
int qt_callbacks_due(int64_t *us);
int64_t qt_rescale(int64_t value, int32_t from, int32_t to);

struct qt_pixels {
    uint8_t *base;
    uint32_t base_guest;
    int32_t row_bytes;
    int16_t bounds[4];
    uint32_t format;
    uint32_t ctab;
    int by_place, opaque;
};

uint32_t qt_current_port(void);
uint32_t qt_raw_port(void);
void qt_forget_port(uint32_t port);
void qt_set_current_port(uint32_t port);
int qt_port_pixels(uint32_t port, struct qt_pixels *out);
int qt_bitmap_pixels(uint32_t bitmap, struct qt_pixels *out);
uint32_t qt_new_region(void);
void qt_dispose_region(uint32_t rgn);
void qt_region_set_rect(uint32_t rgn, const int16_t r[4]);
void qt_region_bounds(uint32_t rgn, int16_t r[4]);
void qt_region_copy(uint32_t from, uint32_t to);
int qt_region_contains(uint32_t rgn, int v, int h);
void qt_quickdraw_register(void);

struct qt_text_style {
    int16_t font, face, mode, size;
    int32_t space_extra, char_extra;
};
struct qt_pen {
    int16_t h, v, width, height, mode, visible;
};
enum { QT_COMPOSITE_OVER, QT_COMPOSITE_XOR };
void qt_port_text_style(uint32_t port, struct qt_text_style *out);
void qt_set_port_extra(uint32_t port, int character, int32_t value);
void qt_port_pen(uint32_t port, struct qt_pen *out);
void qt_set_port_pen(uint32_t port, const struct qt_pen *pen);
void qt_port_rgb(uint32_t port, int background, uint16_t out[3]);
int qt_port_has_pixels(uint32_t port);
void qt_port_fill(uint32_t port, const int16_t r[4], const uint16_t color[3]);
int qt_port_composite(uint32_t port, const uint8_t *src, int width, int height, int32_t stride, int left, int top,
                      int how);

struct qt_port_state {
    uint32_t thread_port, global_port, device;
    int set;
};
void qt_port_save(struct qt_port_state *s);
void qt_copy_pixels(const struct qt_pixels *src, const int16_t sr[4], const struct qt_pixels *dst, const int16_t dr[4],
                    int mode, uint32_t mask);
int qt_pixmap_pixels(uint32_t pixmap, struct qt_pixels *out);
void qt_port_drawn(uint32_t port, const int16_t r[4]);
void qt_port_display(uint32_t port);
uint32_t qt_standard_ctab(int gray);
uint32_t qt_port_pixmap(uint32_t port);

struct qt_image {
    uint8_t *argb;
    int width, height;
    int32_t row_bytes;
    int alpha;
};
int qt_image_alloc(struct qt_image *img, int width, int height);
void qt_image_free(struct qt_image *img);
void qt_image_view(const struct qt_image *img, struct qt_pixels *out);
void qt_draw_frame(const struct qt_image *img, const int16_t sr[4], const struct qt_pixels *dst, const int16_t dr[4], int mode,
                   const uint16_t op[3], uint32_t mask, int smooth);
int qt_mode_blends(int mode);
int32_t qt_imageio_decode(const void *bytes, size_t size, size_t index, struct qt_image *out);
size_t qt_imageio_count(const void *bytes, size_t size);
uint8_t *qt_imageio_encode(const struct qt_image *img, const char *uti, double quality, int alpha, double dpi,
                           size_t *size);
int32_t qt_decode_frame(uint32_t desc, const uint8_t *data, uint32_t size, struct qt_image *out);
void *qt_image_cgimage(const struct qt_image *img, int alpha);
int qt_window_port_is_cocoa(uint32_t port);
void qt_window_port_show(uint32_t port, uint32_t movie, const struct qt_image *img, const int16_t box[4]);
void qt_window_port_release(uint32_t movie);
void *qt_image_cgimage_in(const struct qt_image *img, int alpha, const void *space);
int32_t qt_cgimage_to_image(const void *cgimage, struct qt_image *out);
struct qt_decoder;
int qt_codec_temporal(uint32_t type);
int qt_desc_dimensions(uint32_t desc, uint32_t id, int32_t out[2]);
struct qt_decoder *qt_decoder_open(uint32_t desc);
int32_t qt_decoder_decode(struct qt_decoder *d, const uint8_t *data, uint32_t size, struct qt_image *out);
void qt_decoder_close(struct qt_decoder *d);
enum {
    QT_DV_WIDE = 1,
    QT_DV_PROGRESSIVE = 2,
    kQTPropertyClass_DVCompressor = QT_FOURCC('d', 'v', 'c', 'o'),
    kDVCompressorPropertyID_AspectRatio16x9 = QT_FOURCC('1', '6', 'x', '9'),
    kDVCompressorPropertyID_ProgressiveScan = QT_FOURCC('p', 'r', 'o', 'g'),
};
static inline int qt_is_dv_type(uint32_t type)
{
    return type == QT_FOURCC('d', 'v', 'c', ' ') || type == QT_FOURCC('d', 'v', 'c', 'p') ||
           type == QT_FOURCC('d', 'v', 'p', 'p') || type == QT_FOURCC('d', 'v', '5', 'n') ||
           type == QT_FOURCC('d', 'v', '5', 'p');
}
unsigned qt_codec_dv_flags(uint32_t component);
int32_t qt_encode_image(uint32_t type, const struct qt_image *img, int depth, uint32_t quality, int32_t key_rate,
                        void **session, int key, uint8_t **data, uint32_t *size, uint32_t desc, int *sync, unsigned dv);
void qt_encode_end(void *session);
int qt_codec_can_encode(uint32_t type);
const char *qt_image_format_name(uint32_t type);
const struct __CFString *qt_image_summary(const uint8_t *desc, int multiplication_sign);
uint32_t qt_codec_max_size(uint32_t type, int width, int height, int depth);
void *qt_encode_session(uint32_t type, int width, int height, uint32_t quality, int32_t key_rate, uint32_t data_rate,
                        double fps, unsigned dv);
void qt_icm_register(void);
int qt_visual_context_put(uint32_t handle, const struct qt_image *img);
void qt_codecs_register(void);
void qt_codecs_init(void);
void qt_codecs_prewarm(void);
void qt_graphics_register(void);
void qt_graphics_init(void);
void qt_pict_register(void);
void qt_playback_register(void);
void qt_sc_init(void);
void qt_mediaio_init(void);
void qt_music_init(void);
struct qt_flames;
int qt_effect_type(uint32_t type);
int32_t qt_curve_call(int16_t selector, const uint32_t *args, unsigned words);
int32_t qt_curve_draw(const uint8_t *data, uint32_t size, int width, int height, struct qt_image *out);
uint32_t qt_effect_source(uint32_t container, uint32_t index);
int32_t qt_effect_frame(uint32_t type, uint32_t container, double at, const struct qt_image *a, const struct qt_image *b, struct qt_flames **state, struct qt_image *out);
void qt_effect_forget(struct qt_flames *f);
void qt_data_parts_init(void);
int32_t qt_sc_audio_component(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words);
void qt_tune_init(void);
void qt_sound_mixer_init(void);
void qt_tweens_init(void);
void qt_mediaio_register(void);
int qt_import_can(const char *path);
int qt_import_can_bytes(const uint8_t *bytes, uint32_t size);
int32_t qt_import_path(const char *path, int16_t flags, uint32_t *movie);
int32_t qt_import_bytes(const uint8_t *bytes, uint32_t size, const char *name, uint32_t ref_type, const uint8_t *ref,
                        uint32_t ref_size, int16_t flags, uint32_t *movie);
int qt_export_known(uint32_t type);
int qt_is_picture(const uint8_t *p, size_t n);
void qt_play_picture(const uint8_t *p, size_t n, const int16_t dr[4]);
int32_t qt_picture_frame(const uint8_t *p, size_t n, int16_t frame[4]);
int32_t qt_picture_decode(const uint8_t *p, size_t n, struct qt_image *out);
int32_t qt_picture_render(const uint8_t *bytes, uint32_t size, struct qt_image *out);
uint32_t qt_picture_from_image(const struct qt_image *img);
uint32_t qt_picture_at(const struct qt_image *img, int top, int left);
uint32_t qt_picture_scaled(const struct qt_image *img, const int16_t source[4], int top, int left, int height, int width);
void qt_port_restore(const struct qt_port_state *s);
uint32_t qt_gworld_new(uint32_t format, const int16_t r[4], uint32_t ctab);
void qt_gworld_dispose(uint32_t port);
uint32_t qt_view_port_new(const int16_t rect[4], const int16_t memory[4]);
void qt_view_port_resize(uint32_t port, const int16_t rect[4], const int16_t memory[4]);
void qt_view_port_dispose(uint32_t port);
void qt_view_port_origin(uint32_t port, int *left, int *top);
int qt_is_view_port(uint32_t port);
int qt_port_flush(uint32_t port, uint32_t rgn);
void qt_view_flush(uint32_t port, const int16_t box[4]);

void qt_atoms_register(void);
void qt_rest_register(void);

void qt_userdata_register(void);
uint32_t qt_userdata_new(void);
void qt_userdata_dispose(uint32_t ud);
int qt_userdata_valid(uint32_t ud);
int qt_userdata_changed(uint32_t ud);
void qt_userdata_saved(uint32_t ud);
uint8_t *qt_userdata_serialize(uint32_t ud, uint32_t *size);
int qt_userdata_parse(uint32_t ud, const uint8_t *bytes, uint32_t size);
int qt_userdata_count_all(uint32_t ud);
int qt_userdata_at(uint32_t ud, int k, uint64_t *id, uint32_t *type, uint8_t **data, uint32_t *size);
int qt_userdata_find_id(uint32_t ud, uint64_t id);
int qt_userdata_index_in_type(uint32_t ud, int k);
void qt_userdata_replace_at(uint32_t ud, int k, const void *data, uint32_t size);
void qt_userdata_remove_at(uint32_t ud, int k);
uint64_t qt_userdata_append(uint32_t ud, uint32_t type, const void *data, uint32_t size);

#ifndef __ALIASES__
enum { rAliasType = QT_FOURCC('a', 'l', 'i', 's') };
#endif

enum {
    HandleDataHandlerSubType = QT_FOURCC('h', 'n', 'd', 'l'),
    PointerDataHandlerSubType = QT_FOURCC('p', 't', 'r', ' '),
    URLDataHandlerSubType = QT_FOURCC('u', 'r', 'l', ' '),
    QT_DATA_HANDLER_TYPE = QT_FOURCC('d', 'h', 'l', 'r'),
};

uint8_t *qt_alias_record(const char *path, uint32_t *size);
uint32_t qt_dataref_for_path(const char *path);
int qt_dataref_bytes_path(uint32_t type, const uint8_t *bytes, uint32_t size, char *out, size_t out_size);
int qt_dataref_path(uint32_t dataref, uint32_t type, char *out, size_t out_size);
int qt_fsspec_path(uint32_t spec, char *out, size_t out_size);
uint32_t qt_dh_data_ref(uint32_t dh, uint32_t *type);
int qt_dh_path(uint32_t dh, char *out, size_t out_size);
int qt_dh_writable(uint32_t dh);
void qt_dataref_register(void);
int qt_path_is_movie(const char *path);
const char *const *qt_movie_extensions(void);
void qt_qtkit_register(void);
void qt_qtkit_objects_register(void);
uint32_t qt_movie_controller_new(uint32_t movie, const int16_t *rect, int32_t flags);
void qt_movie_controller_dispose(uint32_t controller);
int qt_movie_controller_do(uint32_t movie, int16_t action, uint32_t params);
void qt_controller_register(void);
void qt_controller_init(void);
void qt_dataref_init(void);

int qt_file_append(const char *path, const void *bytes, uint32_t size, int64_t *offset);
int qt_file_write_movie(uint32_t movie, const char *path, int32_t *movie_offset);
void qt_file_close(const char *path);
void qt_file_forget(const char *path);
int qt_file_read(const char *path, int64_t offset, void *bytes, uint32_t size);
int32_t qt_movie_from_file(const char *path, uint32_t dataref_type, const uint8_t *dataref, uint32_t dataref_size,
                           int16_t flags, uint32_t *movie);
void qt_file_register(void);

void qt_movies_register(void);
void qt_movies_init(void);
void qt_matrix_register(void);
void qt_matrix_identity(int32_t m[9]);
void qt_matrix_transform_rect(const int32_t m[9], const int32_t in[4], int32_t out[4]);
void qt_matrix_rect(int32_t m[9], const int32_t from[4], const int32_t to[4]);
int32_t qt_userdata_copy(uint32_t from, uint32_t to, uint32_t rule);

#endif
