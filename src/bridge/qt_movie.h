#ifndef S32_QT_MOVIE_H
#define S32_QT_MOVIE_H

#include "qt_internal.h"

#include <limits.h>

struct qt_run {
    int64_t offset;
    uint32_t size;
    int32_t duration;
    uint32_t count;
    uint32_t desc;
    uint32_t dref;
    uint32_t flags;
    int32_t display_offset;
    int64_t first;
    int64_t start;
    uint32_t each;
};

static inline uint32_t qt_run_each(const struct qt_run *r) { return r->each > 1 ? r->each : 1; }

struct qt_dref {
    uint32_t type;
    uint8_t *bytes;
    uint32_t size;
    uint32_t attributes;
    uint32_t handler;
    int owned;
    int writable;
    int fd;
    int has_path;
    char path[PATH_MAX];
    const void *block; /* a growing handle's memory, and the size it has room for */
    uint32_t room;
};

struct qt_edit {
    int64_t duration;
    int32_t media_time;
    int32_t rate;
};

struct qt_tref {
    uint32_t type;
    uint32_t *ids;
    int count;
};

struct qt_blob {
    uint8_t *bytes;
    uint32_t size;
};

struct qt_movie;
struct qt_track;
struct qt_listener;
struct qt_metadata;
struct qt_shown;
struct qt_frames;

struct qt_media {
    uint32_t magic;
    uint32_t handle;
    struct qt_track *track;
    uint32_t type;
    int32_t scale;
    int16_t language;
    int16_t quality;
    int16_t balance;
    int16_t graphics_mode;
    uint16_t op_color[3];
    uint32_t created, modified;
    struct qt_dref *drefs;
    int ndrefs;
    int default_dref;
    struct qt_blob *descs;
    int ndescs;
    struct qt_run *runs;
    int nruns, run_capacity;
    int64_t duration;
    int64_t samples;
    int32_t chunk_size;
    uint32_t input_map;
    struct qt_flames *flames;
    uint32_t userdata;
    uint32_t handler;
    uint32_t play_hints;
    uint32_t handler_name_size;
    uint8_t handler_name[256];
    struct qt_blob extra;
    struct qt_blob minf_extra;
    int offsets;
    int writing;
    struct qt_shown *shown;
    int64_t nshown;
    struct qt_frames *frames;
    int32_t (*shadows)[2];
    int nshadows;
    struct qt_handler_state *state;
    struct qt_sprite_state *sprites;
    float *music;
    uint32_t music_frames;
    int64_t music_samples;
};

struct qt_sample_place {
    int64_t start, offset;
    uint32_t size, dref, desc;
};

struct qt_track {
    uint32_t magic;
    uint32_t handle;
    struct qt_movie *movie;
    uint32_t id;
    int enabled;
    int32_t width, height;
    int32_t matrix[9];
    int16_t layer, alternate, volume;
    uint32_t created, modified;
    struct qt_edit *edits;
    int nedits;
    struct qt_tref *trefs;
    int ntrefs;
    struct qt_media *media;
    uint32_t userdata;
    uint32_t clip;
    int32_t preload_time, preload_duration, preload_flags, default_hints;
    uint32_t usage;
    float gain;
    int has_gain, mute;
    struct qt_blob extra;
    uint32_t port, port_device, transfer_proc, transfer_refcon;
    struct qt_image *matte;
    int has_aperture;
    uint32_t own_aperture_mode;
    int32_t clean[2], production[2], encoded[2];
    int meter;
    struct qt_listener *listeners;
};

struct qt_movie {
    uint32_t magic;
    uint32_t handle;
    int32_t scale;
    struct qt_track **tracks;
    int ntracks;
    uint32_t next_track_id;
    uint32_t timebase;
    int32_t preferred_rate;
    int16_t preferred_volume;
    int32_t matrix[9];
    uint32_t clip, display_clip;
    int32_t poster, preview_time, preview_duration, selection_time, selection_duration;
    int32_t active_start, active_duration;
    int active, changed;
    uint32_t gworld, gdevice;
    uint32_t visual_context;
    int has_context;
    uint32_t userdata;
    uint32_t created, modified;
    uint32_t progress_proc, progress_refcon;
    uint32_t cover_uncover, cover_cover, cover_refcon;
    uint32_t default_type;
    struct qt_blob default_ref;
    uint32_t play_hints;
    int has_path;
    int writable;
    char path[PATH_MAX];
    int16_t language;
    int64_t moov_offset;
    uint32_t moov_size;
    float gain, balance, hue, saturation, brightness, contrast;
    uint8_t mute;
    struct qt_blob extra;
    int poster_box_set;
    int16_t poster_box[4];
    int preview_mode;
    int32_t saved_active_start, saved_active_duration;
    int invalid;
    uint32_t drawing_proc, drawing_refcon;
    int32_t drawing_flags;
    uint32_t color_table;
    int has_anchor;
    uint32_t anchor_type;
    struct qt_blob anchor_ref;
    uint32_t aperture_mode;
    uint32_t audio_context;
    int meter;
    uint32_t meter_bands_mix, meter_bands;
    struct qt_listener *listeners;
    struct qt_blob errors;
    struct qt_metadata *metadata;
    uint64_t thread;
};

struct qt_listener {
    uint32_t cls, id, proc, refcon;
    int pending;
    struct qt_listener *next;
};

struct qt_movie *qt_movie_of(uint32_t handle);
struct qt_track *qt_track_of(uint32_t handle);
struct qt_media *qt_media_of(uint32_t handle);
struct qt_movie *qt_movie_new(int active);
struct qt_track *qt_track_new(struct qt_movie *m, uint32_t id);
struct qt_media *qt_media_new(struct qt_track *t, uint32_t type, int32_t scale);
void qt_movie_dispose(struct qt_movie *m);
int qt_media_add_dref(struct qt_media *md, uint32_t type, const uint8_t *bytes, uint32_t size);
int qt_media_add_dref_raw(struct qt_media *md, uint32_t type, const uint8_t *bytes, uint32_t size);
uint32_t qt_media_add_desc_raw(struct qt_media *md, const uint8_t *bytes, uint32_t size);
void qt_media_append_run(struct qt_media *md, const struct qt_run *run);
int qt_media_unit(const struct qt_media *md, uint32_t desc, uint32_t *samples, uint32_t *bytes);
int64_t qt_media_sample_count(const struct qt_media *md);
uint32_t qt_media_add_desc(struct qt_media *md, const uint8_t *bytes, uint32_t size);
int qt_media_place(const struct qt_media *md, int64_t time, struct qt_sample_place *out);
int qt_media_sample(const struct qt_media *md, int64_t n, struct qt_sample_place *out, int32_t *length);
void qt_swap_image_description(uint8_t *d, uint32_t size);
void qt_sprite_state_free(struct qt_media *md);
int32_t qt_sprite_frame(const struct qt_track *t, int64_t media_time, struct qt_image *out);
uint8_t *qt_text_words(const struct qt_track *t, int64_t media_time, int64_t *start, uint32_t *length);
int32_t qt_text_frame(const struct qt_track *t, int64_t media_time, struct qt_image *out);
int32_t qt_sprite_media_calls(struct qt_media *md, int16_t selector, const uint32_t *args, unsigned words, int *handled);
void qt_sprite_draw(const struct qt_image *src, const int32_t matrix[9], struct qt_image *dst, int32_t mode, const uint16_t op[3]);
int qt_sprite_covers(const struct qt_image *src, const int32_t matrix[9], int x, int y, int opaque_only);
void qt_media_state_free(struct qt_media *md);
int32_t qt_media_handler_calls(struct qt_media *md, uint32_t type, int16_t selector, const uint32_t *args, unsigned words, int *handled);
void qt_handlers_task(struct qt_movie *m);
int32_t qt_media_read(struct qt_media *md, uint32_t dref, int64_t offset, void *out, uint32_t size);
int64_t qt_track_duration(const struct qt_track *t);
int64_t qt_movie_duration(const struct qt_movie *m);
int64_t qt_movie_first(const struct qt_movie *m);
int64_t qt_movie_last(const struct qt_movie *m);
void qt_movie_set_bounds(struct qt_movie *m);
void qt_movie_set_active_segment(struct qt_movie *m, int32_t start, int32_t duration);
void qt_movie_touch(struct qt_movie *m);
int qt_movie_is_changed(const struct qt_movie *m);
void qt_movie_select_alternates(struct qt_movie *m, int any_language);
void qt_movie_mark_saved(struct qt_movie *m);
void qt_movie_set_default_ref(struct qt_movie *m, uint32_t type, const uint8_t *bytes, uint32_t size, int writable);
void qt_movie_allow_writes(struct qt_movie *m);
void qt_media_protect(struct qt_media *md);
int64_t qt_media_display_start(struct qt_media *md);
int64_t qt_media_display_end(struct qt_media *md);
int qt_media_visual(uint32_t type);
int qt_media_audible(uint32_t type);
const char *qt_media_handler_name(uint32_t type);
uint32_t qt_mac_time(void);
void qt_blob_set(struct qt_blob *b, const void *bytes, uint32_t size);
int32_t qt_movie_progress(struct qt_movie *m, int16_t message, int16_t operation, int32_t percent);
void qt_movie_natural_bounds(const struct qt_movie *m, int32_t out[4]);
struct qt_movie *qt_movie_copy(struct qt_movie *m);
int64_t qt_movie_step(struct qt_movie *m, int64_t at, int forward);
int64_t qt_movie_frame_edge(struct qt_movie *m, int64_t at, int forward);
int32_t qt_track_sample(const struct qt_track *t, int64_t at, uint8_t **data, uint32_t *size, uint32_t *desc);
int32_t qt_movie_frame(struct qt_movie *m, int64_t at, int width, int height, struct qt_image *out);
int32_t qt_track_frame(const struct qt_track *t, int64_t at, struct qt_image *out);
int32_t qt_movie_frame_scaled(struct qt_movie *m, int64_t value, int64_t scale, int width, int height,
                              struct qt_image *out);
enum { QT_SELECT_ALL, QT_SELECT_DISPLAY, QT_SELECT_POSTER };
enum { QT_HINT_HIGH_QUALITY = 1 << 8 };
int32_t qt_movie_frame_ex(struct qt_movie *m, int64_t value, int64_t scale, int width, int height,
                          struct qt_image *out, int select);
struct qt_covered {
    uint16_t background[3];
    int count;
    int16_t rects[8][4];
};
int32_t qt_movie_frame_over(struct qt_movie *m, int64_t value, int64_t scale, int width, int height,
                            struct qt_image *out, int select, struct qt_covered *covered);
int qt_movie_blends(const struct qt_movie *m);
int qt_track_selected(const struct qt_track *t, int select);
int qt_compositing_order(struct qt_movie *m, struct qt_track **order, int select);
int32_t qt_track_frame_scaled(const struct qt_track *t, int64_t value, int64_t scale, struct qt_image *out);
double qt_track_media_time(const struct qt_track *t, int64_t at);
int64_t qt_track_sample_start(const struct qt_track *t, int64_t at);
int qt_track_is_effect(const struct qt_track *t);
int64_t qt_track_frame_key(const struct qt_track *t, int64_t at);
uint32_t qt_media_read_frames(struct qt_media *md, int64_t at, uint32_t frames, uint32_t frame_bytes, uint8_t *out);
void qt_playback_task(struct qt_movie *m);
void qt_playback_update(struct qt_movie *m);
void qt_playback_changed(struct qt_movie *m);
void qt_playback_forget(struct qt_movie *m);
void qt_movie_set_context(struct qt_movie *m, uint32_t context);
void qt_playback_register(void);
int32_t qt_export_path(struct qt_movie *m, uint32_t type, struct qt_track *only, int64_t start, int64_t duration,
                       const char *path);
uint8_t *qt_movie_serialize(struct qt_movie *m, uint32_t *size);
struct qt_sound;
int qt_sound_compressed(uint32_t type);
struct qt_sound *qt_sound_open(struct qt_media *md, uint32_t desc);
void qt_sound_format(const struct qt_sound *s, double *rate, int *channels);
void qt_sound_read(struct qt_sound *s, int64_t frame, uint32_t count, float *out);
enum { QT_PCM_S8, QT_PCM_U8, QT_PCM_S16BE, QT_PCM_S16LE, QT_PCM_S24BE, QT_PCM_S32BE, QT_PCM_F32BE, QT_PCM_F64BE, QT_PCM_F32,
       QT_PCM_S24LE, QT_PCM_S32LE, QT_PCM_F32LE, QT_PCM_F64LE };
int qt_pcm_format(const struct qt_blob *desc, int *channels, int *bytes, double *rate);
float qt_pcm_value(const uint8_t *s, int format);
int16_t qt_movie_volume(const struct qt_movie *m);
void qt_movie_set_volume(struct qt_movie *m, int16_t volume);
void qt_movie_set_gain(struct qt_movie *m, float gain);
float qt_track_gain(const struct qt_track *t);
void qt_mix_gains(int from, int to, float balance, float *gains);
void qt_sound_close(struct qt_sound *s);
struct qt_compression {
    int video, sound, has_video, has_sound, fast;
    uint32_t codec, quality, data_rate, sound_format;
    int16_t depth;
    int32_t frame_rate, key_rate;
    int width, height, channels, bits;
    double rate;
    unsigned dv;
};
int16_t *qt_remix(const int16_t *in, uint32_t frames, int from, int to);
double qt_export_frame_rate(struct qt_movie *m, int32_t wanted);
void qt_compression_read(uint32_t container, struct qt_compression *c);
int32_t qt_recompress(struct qt_movie *m, struct qt_track *only, int64_t start, int64_t duration, const char *path,
                      const struct qt_compression *c);
int32_t qt_convert_movie(uint32_t component, struct qt_movie *m, struct qt_track *only, const char *path);
int qt_movie_audio(struct qt_movie *m, struct qt_track *only, int64_t start, int64_t duration, int16_t **samples,
                   uint32_t *frames, int *channels, double *rate);
uint8_t *qt_metadata_atom(uint32_t owner, uint32_t format, uint32_t *size);
void qt_metadata_load(uint32_t owner, const uint8_t *body, uint32_t size);
void qt_metadata_take_itunes(uint32_t owner, uint32_t userdata);
void qt_metadata_forget(uint32_t owner);
int qt_metadata_common_key(unsigned index, uint32_t *common, uint32_t *udta);
int32_t qt_movie_from_memory(const uint8_t *bytes, uint32_t size, uint32_t self_type, const uint8_t *self_bytes,
                             uint32_t self_size, int16_t flags, uint32_t *movie);

#endif
