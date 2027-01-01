#include "qt_rest.h"
#include "qt_shapes.h"

#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

enum {
    MOVIE_MAGIC = 0x71746d76,
    TRACK_MAGIC = 0x71747472,
    MEDIA_MAGIC = 0x71746d64,
    newMovieActive = 1 << 0,
    mediaSampleNotSync = 1 << 0,
    nextTimeMediaSample = 1 << 0,
    nextTimeMediaEdit = 1 << 1,
    nextTimeTrackEdit = 1 << 2,
    nextTimeSyncSample = 1 << 3,
    nextTimeStep = 1 << 4,
    nextTimeEdgeOK = 1 << 14,
    nextTimeIgnoreActiveSegment = 1 << 15,
    movieTrackMediaType = 1 << 0,
    movieTrackCharacteristic = 1 << 1,
    movieTrackEnabledOnly = 1 << 2,
    kQTCloneShareSamples = 1 << 0,
    kQTCloneDontCopyEdits = 1 << 1,
    kMovieLoadStateComplete = 100000,
    kQTPropertyClass_Audio = QT_FOURCC('a', 'u', 'd', 'i'),
    kQTAudioPropertyID_Gain = QT_FOURCC('g', 'a', 'i', 'n'),
    kQTAudioPropertyID_Mute = QT_FOURCC('m', 'u', 't', 'e'),
    kQTAudioPropertyID_Balance = QT_FOURCC('b', 'a', 'l', 'a'),
    kQTPropertyClass_Visual = QT_FOURCC('v', 'i', 's', 'u'),
    kQTVisualPropertyID_Hue = QT_FOURCC('v', 'h', 'u', 'e'),
    kQTVisualPropertyID_Saturation = QT_FOURCC('v', 's', 'a', 't'),
    kQTVisualPropertyID_Brightness = QT_FOURCC('v', 'b', 'r', 't'),
    kQTVisualPropertyID_Contrast = QT_FOURCC('v', 'c', 'o', 'n'),
    kQTApertureMode_Classic = QT_FOURCC('c', 'l', 'a', 's'),
    kQTApertureMode_CleanAperture = QT_FOURCC('c', 'l', 'e', 'a'),
    kQTApertureMode_ProductionAperture = QT_FOURCC('p', 'r', 'o', 'd'),
    kQTApertureMode_EncodedPixels = QT_FOURCC('e', 'n', 'c', 'o'),
    kMediaSetSoundOutputComponentSelect = 0x052f,
    movieHasNoVisualContext = -9458,
    codecErr = -8960,
    VideoMediaType = QT_FOURCC('v', 'i', 'd', 'e'),
    SoundMediaType = QT_FOURCC('s', 'o', 'u', 'n'),
    MediaHandlerType = QT_FOURCC('m', 'h', 'l', 'r'),
    VisualMediaCharacteristic = QT_FOURCC('e', 'y', 'e', 's'),
    AudioMediaCharacteristic = QT_FOURCC('e', 'a', 'r', 's'),
};

uint32_t qt_mac_time(void) { return (uint32_t)(time(NULL) + 2082844800); }

void qt_blob_set(struct qt_blob *b, const void *bytes, uint32_t size)
{
    free(b->bytes);
    b->bytes = NULL;
    b->size = 0;
    if (!size) return;
    b->bytes = malloc(size);
    memcpy(b->bytes, bytes, size);
    b->size = size;
}

struct qt_movie *qt_movie_of(uint32_t handle)
{
    struct qt_movie *m = handle ? handle_host(handle) : NULL;
    return m && m->magic == MOVIE_MAGIC ? m : NULL;
}

struct qt_track *qt_track_of(uint32_t handle)
{
    struct qt_track *t = handle ? handle_host(handle) : NULL;
    return t && t->magic == TRACK_MAGIC ? t : NULL;
}

struct qt_media *qt_media_of(uint32_t handle)
{
    struct qt_media *md = handle ? handle_host(handle) : NULL;
    return md && md->magic == MEDIA_MAGIC ? md : NULL;
}

enum {
    VISUAL = 1 << 0,
    AUDIBLE = 1 << 1,
    SENDS_VIDEO = 1 << 2,
    STEPS = 1 << 3,
    FRAME_RATE = 1 << 4,
    APERTURES = 1 << 5,
    KEY_FOCUS = 1 << 6,
    SKIN = 1 << 7,
    IF_FILLED = 1 << 8,
};

static const struct {
    uint32_t type;
    unsigned characteristics;
    const char *name;
} media_kinds[] = {
    {QT_FOURCC('v', 'i', 'd', 'e'), VISUAL | SENDS_VIDEO | STEPS | FRAME_RATE | APERTURES, "Apple Video Media Handler"},
    {QT_FOURCC('s', 'o', 'u', 'n'), AUDIBLE, "Apple Sound Media Handler"},
    {QT_FOURCC('t', 'e', 'x', 't'), VISUAL | SENDS_VIDEO | STEPS, "Apple Text Media Handler"},
    {QT_FOURCC('t', 'm', 'c', 'd'), 0, "Time Code Media Handler"},
    {QT_FOURCC('M', 'P', 'E', 'G'), VISUAL | AUDIBLE | IF_FILLED, "Apple MPEG Media Handler"},
    {QT_FOURCC('m', '1', 'v', ' '), VISUAL | IF_FILLED, "Apple elementary video MPEG Media Handler"},
    {QT_FOURCC('m', '1', 'a', ' '), AUDIBLE | IF_FILLED, "Apple elementary audio MPEG Media Handler"},
    {QT_FOURCC('m', 'u', 's', 'i'), AUDIBLE, "Apple Music Media Handler"},
    {QT_FOURCC('s', 'p', 'r', 't'), VISUAL | SENDS_VIDEO | STEPS, "Sprite Animation Media Handler"},
    {QT_FOURCC('t', 'w', 'e', 'n'), STEPS, "Apple Tween Media Handler"},
    {QT_FOURCC('m', 'o', 'o', 'v'), VISUAL | SENDS_VIDEO | STEPS, "Apple Movie Media Handler"},
    {QT_FOURCC('f', 'l', 's', 'h'), VISUAL | AUDIBLE | SENDS_VIDEO | STEPS | KEY_FOCUS, "Flash Media Handler"},
    {QT_FOURCC('q', 't', 'z', ' '), VISUAL | SENDS_VIDEO | STEPS | APERTURES, "Quartz Composer Media Handler"},
    {QT_FOURCC('p', 'a', 'n', 'o'), VISUAL | SENDS_VIDEO | STEPS, "QTVR Panorama Media Handler"},
    {QT_FOURCC('o', 'b', 'j', 'e'), 0, "QTVR Object Media Handler"},
    {QT_FOURCC('q', 't', 'v', 'r'), 0, "QTVR Media Handler"},
    {QT_FOURCC('s', 't', 'r', 'm'), SENDS_VIDEO | FRAME_RATE, "stream media handler"},
    {QT_FOURCC('h', 'i', 'n', 't'), 0, "hint media handler"},
    {QT_FOURCC('s', 'b', 't', 'l'), VISUAL, "Apple Subtitle Media Handler"},
    {QT_FOURCC('c', 'l', 'c', 'p'), VISUAL, "Apple Closed Caption Media Handler"},
    {QT_FOURCC('s', 'k', 'i', 'n'), SKIN, "Apple Skin Media Handler"},
    {QT_FOURCC('o', 'd', 's', 'm'), 0, "Apple MPEG-4 ODSM Media Handler"},
    {QT_FOURCC('s', 'd', 's', 'm'), 0, "Apple MPEG-4 Scene Media Handler"},
    {QT_FOURCC('g', 'n', 'r', 'c'), 0, "Apple Generic Media Handler"},
};

static unsigned media_characteristics(uint32_t type)
{
    for (size_t k = 0; k < sizeof(media_kinds) / sizeof(media_kinds[0]); ++k)
        if (media_kinds[k].type == type) return media_kinds[k].characteristics;
    return type == QT_FOURCC('t', 'x', '3', 'g') ? VISUAL : 0;
}

const char *qt_media_handler_name(uint32_t type)
{
    for (size_t k = 0; k < sizeof(media_kinds) / sizeof(media_kinds[0]); ++k)
        if (media_kinds[k].type == type) return media_kinds[k].name;
    return "Apple Generic Media Handler";
}

int qt_media_visual(uint32_t type) { return (media_characteristics(type) & VISUAL) != 0; }
int qt_media_audible(uint32_t type) { return (media_characteristics(type) & AUDIBLE) != 0; }

static void finish(struct gcall *c, int32_t err)
{
    qt_set_error(err);
    R32(c, (uint32_t)err);
}

static void ok(void) { qt_set_error(noErr); }

static int64_t convert_units(int64_t value, int32_t from, int32_t to)
{
    if (from <= 0 || to <= 0 || from == to) return value;
    __int128 v = (__int128)value * to, d = from;
    return (int64_t)((to > from ? v + d - 1 : v) / d);
}

static int64_t to_movie(int64_t media_units, int32_t media_scale, int32_t movie_scale, int32_t rate)
{
    if (!rate) rate = 0x10000;
    if (rate < 0) rate = -rate;
    return convert_units((media_units * 65536 + rate / 2) / rate, media_scale, movie_scale);
}

static int64_t to_media(int64_t movie_units, int32_t media_scale, int32_t movie_scale, int32_t rate)
{
    if (!rate) rate = 0x10000;
    if (rate < 0) rate = -rate;
    return (int64_t)(((__int128)convert_units(movie_units, movie_scale, media_scale) * rate) >> 16);
}

int64_t qt_track_duration(const struct qt_track *t)
{
    int64_t total = 0;
    for (int k = 0; k < t->nedits; ++k) total += t->edits[k].duration;
    return total;
}

int64_t qt_movie_duration(const struct qt_movie *m)
{
    int64_t longest = 0;
    for (int k = 0; k < m->ntracks; ++k) {
        int64_t d = qt_track_duration(m->tracks[k]);
        if (d > longest) longest = d;
    }
    return longest;
}

int qt_movie_is_changed(const struct qt_movie *m)
{
    int changed = m->changed || qt_userdata_changed(m->userdata);
    for (int k = 0; !changed && k < m->ntracks; ++k) {
        const struct qt_track *t = m->tracks[k];
        changed = qt_userdata_changed(t->userdata) || (t->media && qt_userdata_changed(t->media->userdata));
    }
    return changed;
}

void qt_movie_mark_saved(struct qt_movie *m)
{
    m->changed = 0;
    qt_userdata_saved(m->userdata);
    for (int k = 0; k < m->ntracks; ++k) {
        qt_userdata_saved(m->tracks[k]->userdata);
        if (m->tracks[k]->media) qt_userdata_saved(m->tracks[k]->media->userdata);
    }
}

int64_t qt_movie_first(const struct qt_movie *m) { return m->active_start >= 0 ? m->active_start : 0; }

int64_t qt_movie_last(const struct qt_movie *m)
{
    int64_t end = qt_movie_duration(m);
    return m->active_start >= 0 && (int64_t)m->active_start + m->active_duration < end ? m->active_start + m->active_duration : end;
}

void qt_movie_set_bounds(struct qt_movie *m)
{
    qt_timebase_set_bounds(m->timebase, qt_movie_first(m), qt_movie_last(m), m->scale);
}

void qt_movie_set_active_segment(struct qt_movie *m, int32_t start, int32_t duration)
{
    int64_t left = qt_movie_duration(m) - start;
    m->active_start = start < 0 ? -1 : start;
    m->active_duration = start < 0 ? -1 : duration > left ? (int32_t)left : duration;
    qt_movie_set_bounds(m);
}

void qt_movie_touch(struct qt_movie *m)
{
    if (!m) return;
    m->changed = 1;
    m->modified = qt_mac_time();
    int64_t now = qt_timebase_value(m->timebase, m->scale);
    qt_movie_set_bounds(m);
    qt_timebase_set_value(m->timebase, now, m->scale);
}

struct qt_movie *qt_movie_new(int active)
{
    struct qt_movie *m = calloc(1, sizeof(*m));
    m->magic = MOVIE_MAGIC;
    m->scale = 600;
    m->next_track_id = 1;
    m->timebase = qt_new_timebase();
    qt_timebase_set_bounds(m->timebase, 0, 0, 600);
    m->preferred_rate = 0x10000;
    m->preferred_volume = 0x100;
    qt_matrix_identity(m->matrix);
    m->active = active;
    m->active_start = m->active_duration = -1;
    m->userdata = qt_userdata_new();
    m->created = m->modified = qt_mac_time();
    m->gain = 1;
    m->saturation = m->contrast = 1;
    m->thread = qt_this_thread();
    /* as QuickTime does, a new movie draws into the port that is current */
    m->gworld = qt_raw_port();
    m->handle = handle_for_opaque(m);
    return m;
}

struct qt_track *qt_track_new(struct qt_movie *m, uint32_t id)
{
    struct qt_track *t = calloc(1, sizeof(*t));
    t->magic = TRACK_MAGIC;
    t->movie = m;
    if (!id) id = m->next_track_id;
    for (int k = 0; k < m->ntracks; ++k) {
        if (m->tracks[k]->id == id) id = m->next_track_id;
    }
    t->id = id;
    if (id >= m->next_track_id) m->next_track_id = id + 1;
    t->enabled = 1;
    t->usage = 0xE;
    qt_matrix_identity(t->matrix);
    t->userdata = qt_userdata_new();
    t->created = t->modified = qt_mac_time();
    t->handle = handle_for_opaque(t);
    m->tracks = realloc(m->tracks, (size_t)(m->ntracks + 1) * sizeof(*m->tracks));
    m->tracks[m->ntracks++] = t;
    return t;
}

struct qt_media *qt_media_new(struct qt_track *t, uint32_t type, int32_t scale)
{
    struct qt_media *md = calloc(1, sizeof(*md));
    md->magic = MEDIA_MAGIC;
    md->track = t;
    md->type = type;
    md->scale = scale > 0 ? scale : 600;
    md->default_dref = 1;
    md->graphics_mode = 64;
    md->op_color[0] = md->op_color[1] = md->op_color[2] = 0x8000;
    md->userdata = qt_userdata_new();
    md->created = md->modified = qt_mac_time();
    md->handle = handle_for_opaque(md);
    if (t) t->media = md;
    return md;
}

struct memref {
    uint32_t handle;
    int extra;
};

static pthread_mutex_t memref_lock = PTHREAD_MUTEX_INITIALIZER;
static struct memref *memrefs;
static int nmemrefs;

void qt_memref_retain(uint32_t h)
{
    if (!h) return;
    pthread_mutex_lock(&memref_lock);
    int k = 0;
    while (k < nmemrefs && memrefs[k].handle != h) ++k;
    if (k == nmemrefs) {
        memrefs = realloc(memrefs, (size_t)(nmemrefs + 1) * sizeof(*memrefs));
        memrefs[nmemrefs++] = (struct memref){h, 0};
    }
    ++memrefs[k].extra;
    pthread_mutex_unlock(&memref_lock);
}

int qt_memref_release(uint32_t h)
{
    if (!h) return 0;
    pthread_mutex_lock(&memref_lock);
    for (int k = 0; k < nmemrefs; ++k) {
        if (memrefs[k].handle != h) continue;
        if (--memrefs[k].extra <= 0) memrefs[k] = memrefs[--nmemrefs];
        pthread_mutex_unlock(&memref_lock);
        return 0;
    }
    pthread_mutex_unlock(&memref_lock);
    s32_handle_dispose(h);
    return 1;
}

static void free_dref(struct qt_dref *d)
{
    if (d->fd >= 0) close(d->fd);
    if (d->handler) qt_close_component(d->handler);
    if (d->owned && d->type == HandleDataHandlerSubType && d->size >= 4) {
        uint32_t h;
        memcpy(&h, d->bytes, 4);
        qt_memref_release(h);
    }
    free(d->bytes);
}

static void frames_free(struct qt_media *md);
static void frames_reset(struct qt_media *md);
static int64_t media_size_between(const struct qt_media *md, int64_t start, int64_t end);

static void dispose_media(struct qt_media *md)
{
    if (!md) return;
    qt_metadata_forget(md->handle);
    frames_free(md);
    free(md->shown);
    for (int k = 0; k < md->ndrefs; ++k) free_dref(&md->drefs[k]);
    free(md->drefs);
    for (int k = 0; k < md->ndescs; ++k) free(md->descs[k].bytes);
    free(md->descs);
    free(md->runs);
    free(md->shadows);
    free(md->music);
    qt_sprite_state_free(md);
    qt_media_state_free(md);
    if (md->input_map) s32_handle_dispose(md->input_map);
    qt_effect_forget(md->flames);
    qt_userdata_dispose(md->userdata);
    if (md->handler) qt_close_component(md->handler);
    free(md->extra.bytes);
    free(md->minf_extra.bytes);
    if (md->track && md->track->media == md) md->track->media = NULL;
    handle_drop(md->handle);
    md->magic = 0;
    free(md);
}

static void dispose_track(struct qt_track *t)
{
    struct qt_movie *m = t->movie;
    qt_editstate_track_gone(t);
    qt_track_rest_dispose(t);
    for (int k = 0; m && k < m->ntracks; ++k) {
        if (m->tracks[k] == t) {
            memmove(m->tracks + k, m->tracks + k + 1, (size_t)(m->ntracks - k - 1) * sizeof(*m->tracks));
            --m->ntracks;
            break;
        }
    }
    dispose_media(t->media);
    free(t->edits);
    for (int k = 0; k < t->ntrefs; ++k) free(t->trefs[k].ids);
    free(t->trefs);
    qt_userdata_dispose(t->userdata);
    if (t->clip) qt_dispose_region(t->clip);
    free(t->extra.bytes);
    handle_drop(t->handle);
    t->magic = 0;
    free(t);
}

void qt_track_dispose(struct qt_track *t) { dispose_track(t); }
void qt_media_dispose(struct qt_media *md) { dispose_media(md); }

void qt_movie_dispose(struct qt_movie *m)
{
    qt_editstate_movie_gone(m);
    qt_wired_movie_gone(m);
    qt_movie_rest_dispose(m);
    qt_playback_forget(m);
    qt_movie_set_context(m, 0);
    while (m->ntracks) dispose_track(m->tracks[m->ntracks - 1]);
    free(m->tracks);
    qt_dispose_timebase(m->timebase);
    qt_userdata_dispose(m->userdata);
    if (m->clip) qt_dispose_region(m->clip);
    if (m->display_clip) qt_dispose_region(m->display_clip);
    free(m->default_ref.bytes);
    free(m->extra.bytes);
    handle_drop(m->handle);
    m->magic = 0;
    free(m);
}

void qt_movie_set_default_ref(struct qt_movie *m, uint32_t type, const uint8_t *bytes, uint32_t size, int writable)
{
    m->default_type = type;
    qt_blob_set(&m->default_ref, bytes, size);
    char path[PATH_MAX];
    m->has_path = qt_dataref_bytes_path(type, bytes, size, path, sizeof(path));
    if (m->has_path) strlcpy(m->path, path, sizeof(m->path));
    m->writable = writable;
}

static int same_path(const char *a, const char *b)
{
    char ra[PATH_MAX], rb[PATH_MAX];
    if (!strcmp(a, b)) return 1;
    return realpath(a, ra) && realpath(b, rb) && !strcmp(ra, rb);
}

void qt_movie_allow_writes(struct qt_movie *m)
{
    m->writable = 1;
    for (int k = 0; m->has_path && k < m->ntracks; ++k) {
        struct qt_media *md = m->tracks[k]->media;
        for (int d = 0; md && d < md->ndrefs; ++d)
            if (md->drefs[d].has_path && same_path(md->drefs[d].path, m->path)) md->drefs[d].writable = 1;
    }
}

void qt_media_protect(struct qt_media *md)
{
    for (int d = 0; md && d < md->ndrefs; ++d) md->drefs[d].writable = 0;
}

int qt_media_add_dref(struct qt_media *md, uint32_t type, const uint8_t *bytes, uint32_t size)
{
    for (int k = 0; k < md->ndrefs; ++k) {
        struct qt_dref *d = &md->drefs[k];
        if (d->type == type && d->size == size && (!size || !memcmp(d->bytes, bytes, size))) return k + 1;
    }
    md->drefs = realloc(md->drefs, (size_t)(md->ndrefs + 1) * sizeof(*md->drefs));
    struct qt_dref *d = &md->drefs[md->ndrefs++];
    memset(d, 0, sizeof(*d));
    d->type = type;
    d->fd = -1;
    if (size) {
        d->bytes = malloc(size);
        memcpy(d->bytes, bytes, size);
        d->size = size;
    }
    d->has_path = qt_dataref_bytes_path(type, bytes, size, d->path, sizeof(d->path));
    return md->ndrefs;
}

int qt_media_add_dref_raw(struct qt_media *md, uint32_t type, const uint8_t *bytes, uint32_t size)
{
    md->drefs = realloc(md->drefs, (size_t)(md->ndrefs + 1) * sizeof(*md->drefs));
    struct qt_dref *d = &md->drefs[md->ndrefs++];
    memset(d, 0, sizeof(*d));
    d->type = type;
    d->fd = -1;
    if (size) {
        d->bytes = malloc(size);
        memcpy(d->bytes, bytes, size);
        d->size = size;
    }
    d->has_path = qt_dataref_bytes_path(type, bytes, size, d->path, sizeof(d->path));
    return md->ndrefs;
}

uint32_t qt_media_add_desc_raw(struct qt_media *md, const uint8_t *bytes, uint32_t size)
{
    md->descs = realloc(md->descs, (size_t)(md->ndescs + 1) * sizeof(*md->descs));
    md->descs[md->ndescs].bytes = NULL;
    md->descs[md->ndescs].size = 0;
    qt_blob_set(&md->descs[md->ndescs], bytes, size);
    return (uint32_t)++md->ndescs;
}

static int add_memory_dref(struct qt_media *md)
{
    uint32_t h = s32_handle_new(0, 0);
    uint8_t bytes[4];
    memcpy(bytes, &h, 4);
    int index = qt_media_add_dref(md, HandleDataHandlerSubType, bytes, 4);
    md->drefs[index - 1].owned = 1;
    return index;
}

static int dref_writable(const struct qt_dref *d)
{
    return d->type == HandleDataHandlerSubType || d->type == PointerDataHandlerSubType || d->writable;
}

static uint32_t asked_dref(const struct qt_media *md, uint32_t desc_handle)
{
    int16_t index = 0;
    if (qt_handle_data(desc_handle) && s32_handle_size(desc_handle) >= 16) memcpy(&index, (const uint8_t *)qt_handle_data(desc_handle) + 14, 2);
    return index >= 1 && index <= md->ndrefs ? (uint32_t)index : 0;
}

static uint32_t write_dref(struct qt_media *md)
{
    if (md->default_dref < 1 || md->default_dref > md->ndrefs) md->default_dref = md->ndrefs ? 1 : add_memory_dref(md);
    if (dref_writable(&md->drefs[md->default_dref - 1])) return (uint32_t)md->default_dref;
    for (int k = 0; k < md->ndrefs; ++k)
        if (md->drefs[k].owned && md->drefs[k].type == HandleDataHandlerSubType) return (uint32_t)k + 1;
    return (uint32_t)add_memory_dref(md);
}

static uint32_t dref_handle(const struct qt_dref *d)
{
    uint32_t h = 0;
    if (d->type == HandleDataHandlerSubType && d->size >= 4) memcpy(&h, d->bytes, 4);
    return h;
}

int32_t qt_media_read(struct qt_media *md, uint32_t dref, int64_t offset, void *out, uint32_t size)
{
    if (!size) return noErr;
    if (!dref || (int)dref > md->ndrefs) return badDataRefIndex;
    struct qt_dref *d = &md->drefs[dref - 1];
    if (d->type == HandleDataHandlerSubType) {
        uint32_t h = dref_handle(d);
        if (!qt_handle_data(h) || offset < 0 || (uint64_t)offset + size > s32_handle_size(h)) return endOfDataReached;
        memcpy(out, (uint8_t *)qt_handle_data(h) + offset, size);
        return noErr;
    }
    if (d->type == PointerDataHandlerSubType && d->size >= 8) {
        uint32_t base, length;
        memcpy(&base, d->bytes, 4);
        memcpy(&length, d->bytes + 4, 4);
        if (offset < 0 || (uint64_t)offset + size > length) return endOfDataReached;
        memcpy(out, g2h(base + (uint32_t)offset), size);
        return noErr;
    }
    if (!d->has_path) return couldNotResolveDataRef;
    if (d->fd < 0) d->fd = open(d->path, O_RDONLY);
    if (d->fd < 0) return couldNotResolveDataRef;
    ssize_t n = pread(d->fd, out, size, offset);
    if (n != (ssize_t)size) {
        close(d->fd);
        d->fd = open(d->path, O_RDONLY);
        n = d->fd >= 0 ? pread(d->fd, out, size, offset) : -1;
    }
    return n == (ssize_t)size ? noErr : endOfDataReached;
}

static int32_t media_write(struct qt_media *md, uint32_t dref, const void *bytes, uint32_t size, int64_t *offset)
{
    if (!dref || (int)dref > md->ndrefs) return badDataRefIndex;
    struct qt_dref *d = &md->drefs[dref - 1];
    if (d->type == HandleDataHandlerSubType) {
        uint32_t h = dref_handle(d);
        if (!h && d->size >= 4) {
            h = s32_handle_new(0, 0);
            memcpy(d->bytes, &h, 4);
            d->owned = 1;
        }
        uint32_t at = s32_handle_size(h);
        if (!h) return memFullErr;
        /* a long sound comes in thousands of samples: room for more than this one saves moving it each time */
        if (at >= 65536 && at <= INT32_MAX / 2 && (at + size > d->room || qt_handle_data(h) != d->block)) {
            uint32_t room = at + size + at / 4;
            if (!s32_handle_resize(h, room)) d->room = room;
            d->block = qt_handle_data(h);
        }
        if (s32_handle_resize(h, at + size)) return memFullErr;
        if (size) memcpy((uint8_t *)qt_handle_data(h) + at, bytes, size);
        *offset = at;
        return noErr;
    }
    if (!d->has_path) return dataNotOpenForWrite;
    if (d->fd >= 0) {
        close(d->fd);
        d->fd = -1;
    }
    return qt_file_append(d->path, bytes, size, offset) ? noErr : ioErr;
}

int qt_media_unit(const struct qt_media *md, uint32_t desc, uint32_t *samples, uint32_t *bytes)
{
    if (md->type != SoundMediaType || !desc || (int)desc > md->ndescs) return 0;
    const struct qt_blob *b = &md->descs[desc - 1];
    if (b->size < 36) return 0;
    uint32_t format, v1[3];
    int16_t version, channels, bits, compression;
    memcpy(&format, b->bytes + 4, 4);
    memcpy(&version, b->bytes + 16, 2);
    memcpy(&channels, b->bytes + 24, 2);
    memcpy(&bits, b->bytes + 26, 2);
    memcpy(&compression, b->bytes + 28, 2);
    if (channels < 1) channels = 1;
    if (version == 1 && b->size >= 52) {
        memcpy(v1, b->bytes + 36, sizeof(v1));
        if (v1[0] && v1[2]) {
            if (compression && compression != -1 && v1[0] != 1) return 0;
            *samples = v1[0];
            *bytes = v1[2];
            return 1;
        }
        if (qt_sound_compressed(format)) return 0;
    } else if (version) {
        return 0;
    }
    if (compression == -2) return 0;
    *samples = 1;
    switch (format) {
    case QT_FOURCC('i', 'm', 'a', '4'):
        *samples = 64;
        *bytes = 34u * (uint32_t)channels;
        return 1;
    case QT_FOURCC('M', 'A', 'C', '3'):
    case QT_FOURCC('M', 'A', 'C', '6'):
        *samples = 6;
        *bytes = (format == QT_FOURCC('M', 'A', 'C', '3') ? 2u : 1u) * (uint32_t)channels;
        return 1;
    case QT_FOURCC('u', 'l', 'a', 'w'):
    case QT_FOURCC('a', 'l', 'a', 'w'):
        *bytes = (uint32_t)channels;
        return 1;
    }
    *bytes = (uint32_t)(channels * ((bits + 7) / 8));
    return *bytes != 0;
}

int64_t qt_media_sample_count(const struct qt_media *md)
{
    int64_t n = md->samples;
    for (int k = 0; k < md->nruns; ++k) n += (int64_t)md->runs[k].count * (qt_run_each(&md->runs[k]) - 1);
    return n;
}

static int64_t samples_before(const struct qt_media *md, int run)
{
    int64_t n = 0;
    for (int k = 0; k < run; ++k) n += (int64_t)md->runs[k].count * qt_run_each(&md->runs[k]);
    return n;
}

static uint32_t sample_duration(const struct qt_run *r) { return (uint32_t)r->duration / qt_run_each(r); }

void qt_media_append_run(struct qt_media *md, const struct qt_run *run)
{
    if (!run->count) return;
    if (run->display_offset) md->offsets = 1;
    if (md->nruns) {
        struct qt_run *p = &md->runs[md->nruns - 1];
        if (p->size == run->size && p->duration == run->duration && p->desc == run->desc && p->dref == run->dref &&
            p->flags == run->flags && p->display_offset == run->display_offset && p->each == run->each &&
            p->offset + (int64_t)p->size * p->count == run->offset) {
            p->count += run->count;
            md->samples += run->count;
            md->duration += (int64_t)run->count * run->duration;
            return;
        }
    }
    if (md->nruns == md->run_capacity) {
        md->run_capacity = md->run_capacity ? md->run_capacity * 2 : 16;
        md->runs = realloc(md->runs, (size_t)md->run_capacity * sizeof(*md->runs));
    }
    struct qt_run *r = &md->runs[md->nruns++];
    *r = *run;
    r->first = md->samples;
    r->start = md->duration;
    md->samples += run->count;
    md->duration += (int64_t)run->count * run->duration;
}

uint32_t qt_media_add_desc(struct qt_media *md, const uint8_t *bytes, uint32_t size)
{
    for (int k = md->ndescs - 1; k >= 0; --k) {
        if (md->descs[k].size == size && !memcmp(md->descs[k].bytes, bytes, size)) return (uint32_t)k + 1;
    }
    md->descs = realloc(md->descs, (size_t)(md->ndescs + 1) * sizeof(*md->descs));
    md->descs[md->ndescs].bytes = NULL;
    md->descs[md->ndescs].size = 0;
    qt_blob_set(&md->descs[md->ndescs], bytes, size);
    return (uint32_t)++md->ndescs;
}

static uint32_t desc_from_handle(struct qt_media *md, uint32_t h, uint32_t dref)
{
    uint32_t size = s32_handle_size(h);
    if (!h || size < 16 || !qt_handle_data(h)) return md->nruns ? md->runs[md->nruns - 1].desc : 0;
    uint8_t *copy = malloc(size);
    memcpy(copy, qt_handle_data(h), size);
    int16_t index = (int16_t)dref;
    memcpy(copy + 14, &index, 2);
    uint32_t desc = qt_media_add_desc(md, copy, size);
    free(copy);
    return desc;
}

static int find_run_time(const struct qt_media *md, int64_t t)
{
    int low = 0, high = md->nruns - 1, found = -1;
    while (low <= high) {
        int mid = (low + high) / 2;
        const struct qt_run *r = &md->runs[mid];
        if (r->start <= t) {
            found = mid;
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }
    while (found >= 0 && found < md->nruns) {
        const struct qt_run *r = &md->runs[found];
        if (t < r->start + (int64_t)r->count * r->duration) return found;
        if (r->duration > 0) return -1;
        ++found;
    }
    return -1;
}

static int find_run_number(const struct qt_media *md, int64_t sample)
{
    int low = 0, high = md->nruns - 1;
    while (low <= high) {
        int mid = (low + high) / 2;
        const struct qt_run *r = &md->runs[mid];
        if (sample < r->first) high = mid - 1;
        else if (sample >= r->first + r->count) low = mid + 1;
        else return mid;
    }
    return -1;
}

static int sample_at(const struct qt_media *md, int64_t t, int *run, int64_t *index)
{
    if (t < 0) return 0;
    int k = find_run_time(md, t);
    if (k < 0) return 0;
    const struct qt_run *r = &md->runs[k];
    *run = k;
    *index = r->duration > 0 ? (t - r->start) / r->duration : 0;
    return 1;
}

int qt_media_place(const struct qt_media *md, int64_t time, struct qt_sample_place *out)
{
    int run;
    int64_t index;
    if (!sample_at(md, time, &run, &index)) return 0;
    const struct qt_run *r = &md->runs[run];
    *out = (struct qt_sample_place){r->start + index * r->duration, r->offset + (int64_t)r->size * index, r->size, r->dref, r->desc};
    return 1;
}

int qt_media_sample(const struct qt_media *md, int64_t n, struct qt_sample_place *out, int32_t *length)
{
    for (int k = 0; k < md->nruns; ++k) {
        const struct qt_run *r = &md->runs[k];
        if (n < r->count) {
            *out = (struct qt_sample_place){r->start + n * r->duration, r->offset + n * r->size, r->size, r->dref, r->desc};
            *length = r->duration;
            return 1;
        }
        n -= r->count;
    }
    return 0;
}

static int is_sync(const struct qt_run *r) { return !(r->flags & mediaSampleNotSync); }

struct qt_shown {
    int64_t start, end, sample;
};

static pthread_mutex_t shown_lock = PTHREAD_MUTEX_INITIALIZER;

static int ordered(const struct qt_media *md) { return md->offsets && qt_media_visual(md->type); }

static int by_shown(const void *a, const void *b)
{
    const struct qt_shown *x = a, *y = b;
    if (x->start != y->start) return x->start < y->start ? -1 : 1;
    return x->sample < y->sample ? -1 : x->sample > y->sample;
}

static const struct qt_shown *shown_index(struct qt_media *md)
{
    if (!ordered(md)) return NULL;
    pthread_mutex_lock(&shown_lock);
    if (!md->shown || md->nshown != md->samples) {
        free(md->shown);
        md->shown = malloc(sizeof(*md->shown) * (size_t)(md->samples ? md->samples : 1));
        int64_t n = 0;
        for (int k = 0; k < md->nruns; ++k) {
            const struct qt_run *r = &md->runs[k];
            for (uint32_t i = 0; i < r->count; ++i) {
                int64_t at = r->start + (int64_t)i * r->duration + r->display_offset;
                md->shown[n++] = (struct qt_shown){at, at + r->duration, r->first + i};
            }
        }
        qsort(md->shown, (size_t)n, sizeof(*md->shown), by_shown);
        for (int64_t i = n - 2; i >= 0; --i) {
            const struct qt_shown *next = &md->shown[i + 1];
            md->shown[i].end = next->start > md->shown[i].start ? next->start : next->end;
        }
        md->nshown = n;
    }
    pthread_mutex_unlock(&shown_lock);
    return md->shown;
}

static int64_t last_shown_before(const struct qt_shown *v, int64_t n, int64_t t, int inclusive)
{
    int64_t low = 0, high = n - 1, found = -1;
    while (low <= high) {
        int64_t mid = (low + high) / 2;
        if (v[mid].start < t || (inclusive && v[mid].start == t)) {
            found = mid;
            low = mid + 1;
        } else {
            high = mid - 1;
        }
    }
    return found;
}

static int sample_run(const struct qt_media *md, int64_t sample, int *run, int64_t *index)
{
    int k = find_run_number(md, sample);
    if (k < 0) return 0;
    *run = k;
    *index = sample - md->runs[k].first;
    return 1;
}

static int shown_at(struct qt_media *md, int64_t t, int *run, int64_t *index)
{
    const struct qt_shown *v = shown_index(md);
    if (!v) return sample_at(md, t, run, index);
    int64_t i = last_shown_before(v, md->nshown, t, 1);
    if (i < 0 || t >= v[i].end) return 0;
    return sample_run(md, v[i].sample, run, index);
}

static void shown_span(const struct qt_media *md, int run, int64_t index, int64_t *start, int64_t *end)
{
    const struct qt_run *r = &md->runs[run];
    *start = r->start + index * r->duration + (ordered(md) ? r->display_offset : 0);
    *end = *start + r->duration;
}

static void display_bounds(const struct qt_media *md, int64_t *start, int64_t *end)
{
    *start = 0;
    *end = md->duration;
    if (!md->offsets) return;
    for (int k = 0; k < md->nruns; ++k) {
        const struct qt_run *r = &md->runs[k];
        int64_t a = r->start + r->display_offset, b = a + (int64_t)r->count * r->duration;
        if (!k || a < *start) *start = a;
        if (!k || b > *end) *end = b;
    }
}

int64_t qt_media_display_start(struct qt_media *md)
{
    int64_t start, end;
    display_bounds(md, &start, &end);
    return start;
}

int64_t qt_media_display_end(struct qt_media *md)
{
    int64_t start, end;
    display_bounds(md, &start, &end);
    return end;
}

static int64_t previous_sync(const struct qt_media *md, int64_t sample)
{
    int k = find_run_number(md, sample);
    if (k < 0) return sample;
    int start = k;
    while (k > 0 && !is_sync(&md->runs[k])) --k;
    if (!is_sync(&md->runs[k])) return md->runs[k].first;
    return k == start ? sample : md->runs[k].first + md->runs[k].count - 1;
}

static int64_t sample_shown(const struct qt_media *md, int64_t sample)
{
    int run;
    int64_t index, start, end;
    if (!sample_run(md, sample, &run, &index)) return 0;
    shown_span(md, run, index, &start, &end);
    return start;
}

static int64_t decode_from(const struct qt_media *md, int64_t sample)
{
    int64_t key = previous_sync(md, sample);
    if (ordered(md)) {
        int64_t shown = sample_shown(md, sample);
        while (key > 0 && shown < sample_shown(md, key)) key = previous_sync(md, key - 1);
    }
    return key;
}

static int samples_shown_in(struct qt_media *md, int64_t m0, int64_t m1, int64_t *first, int64_t *last)
{
    const struct qt_shown *v = shown_index(md);
    if (!v) {
        int run, end_run;
        int64_t index, end_index;
        if (!sample_at(md, m0, &run, &index)) return 0;
        *first = md->runs[run].first + index;
        *last = sample_at(md, m1 - 1, &end_run, &end_index) ? md->runs[end_run].first + end_index : md->samples - 1;
        return *last >= *first;
    }
    *first = -1;
    *last = -1;
    for (int64_t i = 0; i < md->nshown && v[i].start < m1; ++i) {
        if (v[i].end <= m0) continue;
        if (*first < 0 || v[i].sample < *first) *first = v[i].sample;
        if (v[i].sample > *last) *last = v[i].sample;
    }
    return *first >= 0;
}

static int next_shown(struct qt_media *md, const struct qt_shown *v, int flags, int64_t t, int32_t rate, int64_t *found)
{
    int edge = (flags & nextTimeEdgeOK) != 0, sync = (flags & nextTimeSyncSample) != 0;
    int64_t n = md->nshown, i = last_shown_before(v, n, t, rate >= 0 ? !edge : edge);
    for (i = rate >= 0 ? i + 1 : i; i >= 0 && i < n; i += rate >= 0 ? 1 : -1) {
        int run = find_run_number(md, v[i].sample);
        if (sync && run >= 0 && !is_sync(&md->runs[run])) continue;
        *found = v[i].start;
        return 1;
    }
    return 0;
}

static int nearest_in_media(struct qt_media *md, int flags, int64_t t, int32_t rate, int64_t *found, int decode_order)
{
    int forward = rate >= 0;
    int edge = (flags & nextTimeEdgeOK) != 0;
    int sync = (flags & nextTimeSyncSample) != 0;
    if (!md->nruns) return 0;
    const struct qt_shown *v = decode_order ? NULL : shown_index(md);
    if (v) return next_shown(md, v, flags, t, rate, found);
    if (forward) {
        int k = 0;
        int64_t i = 0;
        if (t >= 0 && !sample_at(md, t, &k, &i)) return 0;
        if (t < 0) t = -1;
        for (; k < md->nruns; ++k, i = 0) {
            const struct qt_run *r = &md->runs[k];
            if (sync && !is_sync(r)) continue;
            for (; i < r->count; ++i) {
                int64_t s = r->start + i * r->duration;
                if (s > t || (edge && s == t)) {
                    *found = s;
                    return 1;
                }
                if (r->duration <= 0) break;
                int64_t skip = (t - r->start) / r->duration;
                if (skip > i) i = skip - 1;
            }
        }
        return 0;
    }
    for (int k = md->nruns - 1; k >= 0; --k) {
        const struct qt_run *r = &md->runs[k];
        if (sync && !is_sync(r)) continue;
        if (r->start >= t && !(edge && r->start == t)) continue;
        int64_t last = r->duration > 0 ? (t - r->start) / r->duration : 0;
        if (last >= r->count) last = r->count - 1;
        for (int64_t i = last; i >= 0; --i) {
            int64_t s = r->start + i * r->duration;
            if (s < t || (edge && s == t)) {
                *found = s;
                return 1;
            }
        }
    }
    return 0;
}

static int next_interesting(struct qt_media *md, int flags, int64_t t, int32_t rate, int64_t *found, int64_t *duration,
                            int decode_order, int wide)
{
    int64_t start = 0, end = md->duration;
    int edge = flags & nextTimeEdgeOK, kind = flags & (nextTimeSyncSample | nextTimeMediaSample | nextTimeStep);
    if (!decode_order) display_bounds(md, &start, &end);
    if (t < start || t >= end) return 0;
    if (kind & nextTimeStep) kind = nextTimeMediaSample;
    if (rate >= 0) {
        if (!nearest_in_media(md, kind | edge, t, rate, found, decode_order)) return 0;
        int64_t next;
        *duration = (nearest_in_media(md, kind, *found, rate, &next, decode_order) ? next : end) - *found;
        return 1;
    }
    int from = wide && (kind & nextTimeSyncSample) ? nextTimeMediaSample : kind;
    if (!nearest_in_media(md, (edge ? kind : from) | nextTimeEdgeOK, t, rate, found, decode_order)) return 0;
    if (!edge && !nearest_in_media(md, kind, *found, rate, found, decode_order)) return 0;
    int64_t before;
    *duration = nearest_in_media(md, kind, *found, rate, &before, decode_order) ? *found - before : 0;
    return 1;
}

static int split_at(struct qt_track *t, int64_t at)
{
    int32_t mscale = t->movie->scale, dscale = t->media ? t->media->scale : mscale;
    int64_t position = 0;
    for (int k = 0; k < t->nedits; ++k) {
        if (position == at) return k;
        struct qt_edit *e = &t->edits[k];
        if (at < position + e->duration) {
            int64_t d = at - position;
            struct qt_edit second = *e;
            second.duration = e->duration - d;
            if (second.media_time >= 0)
                second.media_time = e->media_time + (int32_t)to_media(d, dscale, mscale, e->rate);
            e->duration = d;
            t->edits = realloc(t->edits, (size_t)(t->nedits + 1) * sizeof(*t->edits));
            memmove(t->edits + k + 2, t->edits + k + 1, (size_t)(t->nedits - k - 1) * sizeof(*t->edits));
            t->edits[k + 1] = second;
            ++t->nedits;
            return k + 1;
        }
        position += e->duration;
    }
    return t->nedits;
}

static void insert_edit(struct qt_track *t, int index, struct qt_edit e)
{
    t->edits = realloc(t->edits, (size_t)(t->nedits + 1) * sizeof(*t->edits));
    memmove(t->edits + index + 1, t->edits + index, (size_t)(t->nedits - index) * sizeof(*t->edits));
    t->edits[index] = e;
    ++t->nedits;
}

static void coalesce(struct qt_track *t)
{
    int32_t mscale = t->movie->scale, dscale = t->media ? t->media->scale : mscale;
    for (int k = 0; k < t->nedits; ++k) {
        if (t->edits[k].duration <= 0) {
            memmove(t->edits + k, t->edits + k + 1, (size_t)(t->nedits - k - 1) * sizeof(*t->edits));
            --t->nedits;
            --k;
            continue;
        }
        if (k > 0) {
            struct qt_edit *a = &t->edits[k - 1], *b = &t->edits[k];
            int both_empty = a->media_time < 0 && b->media_time < 0;
            int continuous = a->media_time >= 0 && b->media_time >= 0 && a->rate == b->rate &&
                             a->media_time + to_media(a->duration, dscale, mscale, a->rate) == b->media_time;
            if (both_empty || continuous) {
                a->duration += b->duration;
                memmove(t->edits + k, t->edits + k + 1, (size_t)(t->nedits - k - 1) * sizeof(*t->edits));
                --t->nedits;
                --k;
            }
        }
    }
    while (t->nedits && t->edits[t->nedits - 1].media_time < 0) --t->nedits;
}

static int32_t insert_segment(struct qt_track *t, int64_t at, struct qt_edit e)
{
    if (e.duration <= 0) return noErr;
    int64_t total = qt_track_duration(t);
    if (at < 0) at = total;
    if (at > total) {
        struct qt_edit gap = {at - total, -1, 0x10000};
        insert_edit(t, t->nedits, gap);
    }
    insert_edit(t, split_at(t, at), e);
    coalesce(t);
    qt_movie_touch(t->movie);
    return noErr;
}

static int32_t delete_segment(struct qt_track *t, int64_t start, int64_t duration)
{
    if (start < 0 || duration < 0) return invalidTime;
    int64_t total = qt_track_duration(t);
    if (start >= total || !duration) return noErr;
    if (start + duration > total) duration = total - start;
    int a = split_at(t, start);
    int b = split_at(t, start + duration);
    memmove(t->edits + a, t->edits + b, (size_t)(t->nedits - b) * sizeof(*t->edits));
    t->nedits -= b - a;
    coalesce(t);
    qt_movie_touch(t->movie);
    return noErr;
}

static int32_t scale_segment(struct qt_track *t, int64_t start, int64_t old_duration, int64_t new_duration)
{
    if (start < 0 || old_duration <= 0 || new_duration < 0) return invalidDuration;
    int64_t total = qt_track_duration(t);
    if (start >= total) return noErr;
    if (start + old_duration > total) {
        new_duration = new_duration * (total - start) / old_duration;
        old_duration = total - start;
    }
    int a = split_at(t, start);
    int b = split_at(t, start + old_duration);
    int64_t consumed = 0, assigned = 0;
    for (int k = a; k < b; ++k) {
        struct qt_edit *e = &t->edits[k];
        consumed += e->duration;
        int64_t target = consumed * new_duration / old_duration;
        int64_t length = target - assigned;
        if (e->media_time >= 0 && length > 0)
            e->rate = (int32_t)((int64_t)e->rate * e->duration / length);
        e->duration = length;
        assigned = target;
    }
    coalesce(t);
    qt_movie_touch(t->movie);
    return noErr;
}

static int64_t track_to_media(const struct qt_track *t, int64_t at, int *edit, int64_t *edit_start)
{
    if (!t->media) return -1;
    int64_t position = 0;
    for (int k = 0; k < t->nedits; ++k) {
        const struct qt_edit *e = &t->edits[k];
        if (at >= position && at < position + e->duration) {
            if (edit) *edit = k;
            if (edit_start) *edit_start = position;
            if (e->media_time < 0) return -1;
            return e->media_time + to_media(at - position, t->media->scale, t->movie->scale, e->rate);
        }
        position += e->duration;
    }
    return -1;
}

static int64_t track_to_shown_media(const struct qt_track *t, int64_t at)
{
    int64_t mt = track_to_media(t, at, NULL, NULL);
    if (mt >= 0 || at <= 0 || !t->nedits || t->edits[t->nedits - 1].media_time < 0) return mt;
    if (at != qt_track_duration(t) || at != qt_movie_duration(t->movie)) return mt;
    return track_to_media(t, at - 1, NULL, NULL);
}

static int track_covers(const struct qt_track *t, int64_t at, int64_t *edit_start)
{
    int64_t position = 0;
    for (int k = 0; k < t->nedits; position += t->edits[k++].duration) {
        if (at < position || at >= position + t->edits[k].duration) continue;
        *edit_start = position;
        return t->edits[k].media_time >= 0;
    }
    return 0;
}

enum { SAMPLE_END = 1 << 24 };

static int nearest_in_track(const struct qt_track *t, int flags, int64_t at, int forward, int edge, int64_t *found)
{
    int64_t best = -1, position = 0;
    if (flags & (nextTimeMediaEdit | nextTimeTrackEdit)) {
        for (int k = 0; k <= t->nedits; ++k) {
            int64_t s = position;
            int hit = forward ? s > at : s < at;
            if ((hit || (edge && s == at)) && (best < 0 || (forward ? s < best : s > best))) best = s;
            if (k < t->nedits) position += t->edits[k].duration;
        }
        *found = best;
        return best >= 0;
    }
    if (!(flags & (nextTimeMediaSample | nextTimeSyncSample | nextTimeStep)) || !t->media) return 0;
    struct qt_media *md = t->media;
    int32_t ms = md->scale, vs = t->movie->scale, rate = forward ? 0x10000 : -0x10000;
    int kind = flags & nextTimeSyncSample ? nextTimeSyncSample : nextTimeMediaSample;
    if (!forward) position = qt_track_duration(t);
    for (int step = 0; step < t->nedits && best < 0; ++step) {
        const struct qt_edit *e = &t->edits[forward ? step : t->nedits - 1 - step];
        if (!forward) position -= e->duration;
        int64_t s = position, f = s + e->duration, mt;
        if (forward) position = f;
        if (e->media_time < 0 || e->duration <= 0) continue;
        if (forward ? f <= at : (s > at || (s == at && !edge))) continue;
        int64_t m0 = e->media_time, m1 = m0 + to_media(e->duration, ms, vs, e->rate);
        if (forward ? at < s || (edge && at == s) : edge && at == s) {
            best = s;
            break;
        }
        int inside = at < f;
        int64_t probe = inside ? m0 + to_media(at - s, ms, vs, e->rate) : m1;
        int media_flags = kind | (edge && inside ? nextTimeEdgeOK : 0);
        while (nearest_in_media(md, media_flags, probe, rate, &mt, 0)) {
            if (forward && mt >= m1) break;
            if (!forward && mt < m0) {
                int run;
                int64_t index;
                if (kind == nextTimeSyncSample && !(shown_at(md, m0, &run, &index) && is_sync(&md->runs[run]))) break;
                mt = m0;
            }
            int64_t hit = s + to_movie(mt - m0, ms, vs, e->rate);
            if (!(flags & SAMPLE_END) && m0 + to_media(hit - s, ms, vs, e->rate) < mt) ++hit;
            if (edge || (forward ? hit > at : hit < at)) {
                best = hit;
                break;
            }
            if (!forward && mt <= m0) break;
            media_flags = kind;
            probe = mt;
        }
    }
    *found = best;
    return best >= 0;
}

static int previous_in_track(const struct qt_track *t, int flags, int64_t at, int edge, int64_t *found)
{
    int64_t start, now = at;
    if (flags & nextTimeTrackEdit) return nearest_in_track(t, flags, at, 0, edge, found);
    if (!edge && track_covers(t, at, &start) && (!nearest_in_track(t, flags, at, 0, 1, &now) || now < start)) now = start;
    return nearest_in_track(t, flags, now, 0, edge, found);
}

static int track_next_interesting(const struct qt_track *t, int flags, int64_t at, int32_t rate, int64_t *found,
                                  int64_t *duration)
{
    int edge = (flags & nextTimeEdgeOK) != 0;
    int64_t end = qt_track_duration(t), other;
    if (at < 0 || at > end) return 0;
    if (rate >= 0) {
        if (!nearest_in_track(t, flags, at, 1, edge, found)) return 0;
        *duration = (nearest_in_track(t, flags | SAMPLE_END, *found, 1, 0, &other) ? other : end) - *found;
        return 1;
    }
    int64_t now = at;
    if ((flags & nextTimeTrackEdit) && !edge) nearest_in_track(t, flags, at, 0, 1, &now);
    if (!previous_in_track(t, flags, now, edge, found)) return 0;
    *duration = nearest_in_track(t, flags, *found, 0, 0, &other) ? *found - other : 0;
    return 1;
}

int32_t qt_movie_progress(struct qt_movie *m, int16_t message, int16_t operation, int32_t percent)
{
    if (!m || !m->progress_proc || m->progress_proc == (uint32_t)-1) return noErr;
    uint32_t args[5] = {m->handle, (uint32_t)(int32_t)message, (uint32_t)(int32_t)operation, (uint32_t)percent,
                        m->progress_refcon};
    return (int16_t)cpu_call(m->progress_proc, args, 5);
}

static void clipped_shape(const struct qt_movie *m, struct qrgn *out)
{
    qt_movie_shape(m, out);
    struct qrgn clip;
    qrgn_init(&clip);
    if (m->clip && qd_rgn_read(m->clip, &clip)) qrgn_op(out, &clip, RGN_SECT, out);
    qrgn_free(&clip);
}

void qt_movie_natural_bounds(const struct qt_movie *m, int32_t out[4])
{
    int any = 0;
    memset(out, 0, 4 * sizeof(int32_t));
    if (qt_movie_clipped(m)) {
        struct qrgn shape;
        qrgn_init(&shape);
        clipped_shape(m, &shape);
        for (int k = 0; k < 4; ++k) out[k] = shape.box[k ^ 1] * 65536;
        qrgn_free(&shape);
        return;
    }
    for (int k = 0; k < m->ntracks; ++k) {
        const struct qt_track *t = m->tracks[k];
        int32_t w, h;
        qt_track_size(t, &w, &h);
        if (!t->enabled || !w || !h) continue;
        int32_t in[4] = {0, 0, w, h}, r[4];
        qt_matrix_transform_rect(t->matrix, in, r);
        if (!any) {
            memcpy(out, r, sizeof(r));
            any = 1;
            continue;
        }
        if (r[0] < out[0]) out[0] = r[0];
        if (r[1] < out[1]) out[1] = r[1];
        if (r[2] > out[2]) out[2] = r[2];
        if (r[3] > out[3]) out[3] = r[3];
    }
}

static void movie_box(const struct qt_movie *m, int16_t r[4])
{
    int32_t natural[4], box[4];
    qt_movie_natural_bounds(m, natural);
    qt_matrix_transform_rect(m->matrix, natural, box);
    r[0] = (int16_t)((box[1] + 0x8000) >> 16);
    r[1] = (int16_t)((box[0] + 0x8000) >> 16);
    r[2] = (int16_t)((box[3] + 0x8000) >> 16);
    r[3] = (int16_t)((box[2] + 0x8000) >> 16);
}

static void write_rect(uint32_t a, const int16_t r[4])
{
    for (int k = 0; k < 4; ++k) gw16(a + 2 * (uint32_t)k, (uint16_t)r[k]);
}

static uint32_t copy_region(uint32_t rgn)
{
    if (!rgn) return 0;
    uint32_t copy = qt_new_region();
    qt_region_copy(rgn, copy);
    return copy;
}

static struct qt_movie *movie_arg(struct gcall *c, unsigned i)
{
    struct qt_movie *m = qt_movie_of(A(c, i));
    qt_set_error(m ? noErr : invalidMovie);
    return m;
}

static struct qt_track *track_arg(struct gcall *c, unsigned i)
{
    struct qt_track *t = qt_track_of(A(c, i));
    qt_set_error(t ? noErr : invalidTrack);
    return t;
}

static struct qt_media *media_arg(struct gcall *c, unsigned i)
{
    struct qt_media *md = qt_media_of(A(c, i));
    qt_set_error(md ? noErr : invalidMedia);
    return md;
}

BRIDGE(b_NewMovie)
{
    struct qt_movie *m = qt_movie_new((A(c, 0) & newMovieActive) != 0);
    ok();
    R32(c, m->handle);
}

BRIDGE(b_DisposeMovie)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (m) qt_movie_dispose(m);
}

BRIDGE(b_NewMovieTrack)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) {
        R32(c, 0);
        return;
    }
    struct qt_track *t = qt_track_new(m, 0);
    t->width = (int32_t)A(c, 1);
    t->height = (int32_t)A(c, 2);
    t->volume = (int16_t)A(c, 3);
    qt_movie_touch(m);
    ok();
    R32(c, t->handle);
}

BRIDGE(b_DisposeMovieTrack)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t) return;
    struct qt_movie *m = t->movie;
    dispose_track(t);
    qt_movie_touch(m);
}

static void attach_dref(struct qt_media *md, uint32_t dataref, uint32_t type)
{
    struct qt_movie *m = md->track ? md->track->movie : NULL;
    if (dataref && s32_handle_size(dataref)) {
        uint32_t size = s32_handle_size(dataref);
        uint8_t *bytes = malloc(size);
        memcpy(bytes, qt_handle_data(dataref), size);
        md->default_dref = qt_media_add_dref(md, type, bytes, size);
        md->drefs[md->default_dref - 1].writable = 1;
        free(bytes);
    } else if (m && m->default_ref.size) {
        md->default_dref = qt_media_add_dref(md, m->default_type, m->default_ref.bytes, m->default_ref.size);
        md->drefs[md->default_dref - 1].writable = m->writable;
    } else {
        md->default_dref = add_memory_dref(md);
    }
}

BRIDGE(b_NewTrackMedia)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t) {
        R32(c, 0);
        return;
    }
    if (!qt_find_component(0, MediaHandlerType, A(c, 1), 0)) {
        qt_set_error(cantFindHandler);
        R32(c, 0);
        return;
    }
    if (t->media) dispose_media(t->media);
    struct qt_media *md = qt_media_new(t, A(c, 1), (int32_t)A(c, 2));
    attach_dref(md, A(c, 3), A(c, 4));
    ok();
    R32(c, md->handle);
}

BRIDGE(b_DisposeTrackMedia)
{
    struct qt_media *md = media_arg(c, 0);
    if (md) dispose_media(md);
}

BRIDGE(b_GetMovieTrackCount)
{
    struct qt_movie *m = movie_arg(c, 0);
    R32(c, m ? (uint32_t)m->ntracks : 0);
}

BRIDGE(b_GetMovieIndTrack)
{
    struct qt_movie *m = movie_arg(c, 0);
    int32_t index = (int32_t)A(c, 1);
    if (m && (index < 1 || index > m->ntracks)) qt_set_error(badTrackIndex);
    R32(c, m && index >= 1 && index <= m->ntracks ? m->tracks[index - 1]->handle : 0);
}

int qt_media_has_characteristic(struct qt_media *md, uint32_t characteristic);

static int track_matches(const struct qt_track *t, uint32_t type, int32_t flags)
{
    if ((flags & movieTrackEnabledOnly) && !t->enabled) return 0;
    uint32_t media = t->media ? t->media->type : 0;
    if (flags & movieTrackMediaType) return media == type;
    if (flags & movieTrackCharacteristic) return qt_media_has_characteristic(t->media, type);
    return 1;
}

BRIDGE(b_GetMovieIndTrackType)
{
    struct qt_movie *m = movie_arg(c, 0);
    int32_t index = (int32_t)A(c, 1), n = 0;
    for (int k = 0; m && k < m->ntracks; ++k) {
        if (track_matches(m->tracks[k], A(c, 2), (int32_t)A(c, 3)) && ++n == index) {
            R32(c, m->tracks[k]->handle);
            return;
        }
    }
    R32(c, 0);
}

BRIDGE(b_GetMovieTrack)
{
    struct qt_movie *m = movie_arg(c, 0);
    for (int k = 0; m && k < m->ntracks; ++k) {
        if (m->tracks[k]->id == A(c, 1)) {
            R32(c, m->tracks[k]->handle);
            return;
        }
    }
    if (m) qt_set_error(trackIDNotFound);
    R32(c, 0);
}

BRIDGE(b_GetTrackID)
{
    struct qt_track *t = track_arg(c, 0);
    R32(c, t ? t->id : 0);
}

BRIDGE(b_GetTrackMovie)
{
    struct qt_track *t = track_arg(c, 0);
    R32(c, t ? t->movie->handle : 0);
}

BRIDGE(b_GetTrackMedia)
{
    struct qt_track *t = track_arg(c, 0);
    if (t && !t->media) qt_set_error(invalidMedia);
    R32(c, t && t->media ? t->media->handle : 0);
}

BRIDGE(b_GetMediaTrack)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md && md->track ? md->track->handle : 0);
}

BRIDGE(b_GetMovieTimeScale)
{
    struct qt_movie *m = movie_arg(c, 0);
    R32(c, m ? (uint32_t)m->scale : 0);
}

BRIDGE(b_SetMovieTimeScale)
{
    struct qt_movie *m = movie_arg(c, 0);
    int32_t scale = (int32_t)A(c, 1);
    if (!m || scale <= 0 || scale == m->scale) return;
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_track *t = m->tracks[k];
        for (int e = 0; e < t->nedits; ++e) t->edits[e].duration = qt_rescale(t->edits[e].duration, m->scale, scale);
    }
    m->poster = (int32_t)qt_rescale(m->poster, m->scale, scale);
    m->selection_time = (int32_t)qt_rescale(m->selection_time, m->scale, scale);
    m->selection_duration = (int32_t)qt_rescale(m->selection_duration, m->scale, scale);
    m->preview_time = (int32_t)qt_rescale(m->preview_time, m->scale, scale);
    m->preview_duration = (int32_t)qt_rescale(m->preview_duration, m->scale, scale);
    int64_t now = qt_timebase_value(m->timebase, scale);
    m->scale = scale;
    qt_movie_touch(m);
    qt_timebase_set_value(m->timebase, now, scale);
}

BRIDGE(b_GetMovieDuration)
{
    struct qt_movie *m = movie_arg(c, 0);
    R32(c, m ? (uint32_t)qt_movie_duration(m) : 0);
}

BRIDGE(b_GetTrackDuration)
{
    struct qt_track *t = track_arg(c, 0);
    R32(c, t ? (uint32_t)qt_track_duration(t) : 0);
}

BRIDGE(b_GetMediaTimeScale)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md ? (uint32_t)md->scale : 0);
}

BRIDGE(b_SetMediaTimeScale)
{
    struct qt_media *md = media_arg(c, 0);
    if (md && (int32_t)A(c, 1) > 0) {
        for (int k = 0; md->track && k < md->track->nedits; ++k) {
            struct qt_edit *e = &md->track->edits[k];
            if (e->media_time >= 0) e->rate = (int32_t)((int64_t)e->rate * md->scale / (int32_t)A(c, 1));
        }
        md->scale = (int32_t)A(c, 1);
        if (md->track) qt_movie_touch(md->track->movie);
    }
}

BRIDGE(b_GetMediaDuration)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md ? (uint32_t)md->duration : 0);
}

BRIDGE(b_GetMediaDecodeDuration)
{
    struct qt_media *md = media_arg(c, 0);
    R64(c, md ? (uint64_t)md->duration : 0);
}

BRIDGE(b_GetMediaDisplayStartTime)
{
    struct qt_media *md = media_arg(c, 0);
    R64(c, md ? (uint64_t)qt_media_display_start(md) : 0);
}

BRIDGE(b_GetMediaDisplayEndTime)
{
    struct qt_media *md = media_arg(c, 0);
    R64(c, md ? (uint64_t)qt_media_display_end(md) : 0);
}

BRIDGE(b_GetMediaDisplayDuration)
{
    struct qt_media *md = media_arg(c, 0);
    R64(c, md ? (uint64_t)(qt_media_display_end(md) - qt_media_display_start(md)) : 0);
}

BRIDGE(b_GetMediaAdvanceDecodeTime)
{
    struct qt_media *md = media_arg(c, 0);
    int64_t advance = 0;
    for (int k = 0; md && k < md->nruns; ++k)
        if (-(int64_t)md->runs[k].display_offset > advance) advance = -(int64_t)md->runs[k].display_offset;
    R64(c, (uint64_t)advance);
}

BRIDGE(b_GetMediaSampleCount)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md ? (uint32_t)qt_media_sample_count(md) : 0);
}

BRIDGE(b_GetMediaSyncSampleCount)
{
    struct qt_media *md = media_arg(c, 0);
    int64_t n = 0;
    for (int k = 0; md && k < md->nruns; ++k) n += is_sync(&md->runs[k]) ? md->runs[k].count * qt_run_each(&md->runs[k]) : 0;
    R32(c, (uint32_t)n);
}

BRIDGE(b_BeginMediaEdits)
{
    struct qt_media *md = media_arg(c, 0);
    if (md) md->writing = 1;
    finish(c, md ? noErr : invalidMedia);
}

BRIDGE(b_EndMediaEdits)
{
    struct qt_media *md = media_arg(c, 0);
    if (md) md->writing = 0;
    if (md && md->track) qt_movie_touch(md->track->movie);
    finish(c, md ? noErr : invalidMedia);
}

static int32_t add_samples(struct qt_media *md, const uint8_t *data, uint32_t size, int64_t *offset_in,
                           int32_t duration, uint32_t desc_handle, int64_t count, uint32_t flags,
                           int32_t display_offset, int64_t *start)
{
    if (!offset_in && !md->writing) return dataNotOpenForWrite;
    if (duration <= 0) return invalidDuration;
    if (count <= 0) count = 1;
    if (md->default_dref < 1 || md->default_dref > md->ndrefs) md->default_dref = md->ndrefs ? 1 : add_memory_dref(md);
    uint32_t dref = asked_dref(md, desc_handle);
    if (!dref) dref = (uint32_t)md->default_dref;
    if (!offset_in && !dref_writable(&md->drefs[dref - 1])) dref = write_dref(md);
    uint32_t desc = desc_from_handle(md, desc_handle, dref);
    if (!desc) return invalidSampleDescription;
    int64_t offset;
    if (offset_in) {
        offset = *offset_in;
    } else {
        int32_t err = media_write(md, dref, data, size, &offset);
        if (err) return err;
    }
    *start = md->duration;
    struct qt_run run = {offset, (uint32_t)(size / (uint64_t)count), duration, (uint32_t)count, desc, dref, flags,
                         display_offset, 0, 0, 0};
    uint32_t each, bytes;
    if (count > 1 && qt_media_unit(md, desc, &each, &bytes) && each > 1 && count % each == 0 && size == count / each * bytes) {
        run.size = bytes;
        run.count = (uint32_t)(count / each);
        run.duration = duration * (int32_t)each;
        run.each = each;
    } else if (!offset_in && run.size * (uint64_t)count != size) {
        run.size = size;
        run.count = 1;
        run.duration = (int32_t)(duration * count);
    }
    qt_media_append_run(md, &run);
    md->modified = qt_mac_time();
    if (md->track) md->track->movie->changed = 1;
    return noErr;
}

BRIDGE(b_AddMediaSample)
{
    struct qt_media *md = media_arg(c, 0);
    uint32_t h = A(c, 1), in_offset = A(c, 2), size = A(c, 3);
    if (!md) {
        finish(c, invalidMedia);
        return;
    }
    if (!h || !size || !qt_handle_data(h) || (uint64_t)in_offset + size > s32_handle_size(h)) {
        finish(c, paramErr);
        return;
    }
    uint8_t *copy = malloc(size ? size : 1);
    memcpy(copy, (uint8_t *)qt_handle_data(h) + in_offset, size);
    int64_t start = 0;
    int32_t err = add_samples(md, copy, size, NULL, (int32_t)A(c, 4), A(c, 5), (int32_t)A(c, 6), (uint16_t)A(c, 7), 0,
                              &start);
    free(copy);
    if (!err && A(c, 8)) gw32(A(c, 8), (uint32_t)start);
    finish(c, err);
}

BRIDGE(b_AddMediaSample2)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        finish(c, invalidMedia);
        return;
    }
    uint32_t size = A(c, 2);
    uint8_t *copy = malloc(size ? size : 1);
    if (size && A(c, 1)) memcpy(copy, AP(c, 1), size);
    int64_t start = 0;
    int32_t err = add_samples(md, copy, size, NULL, (int32_t)AQ(c, 3), A(c, 7), (int32_t)A(c, 8), A(c, 9),
                              (int32_t)AQ(c, 5), &start);
    free(copy);
    if (!err && A(c, 10)) gw64(A(c, 10), (uint64_t)start);
    finish(c, err);
}

BRIDGE(b_AddMediaSampleReference)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        finish(c, invalidMedia);
        return;
    }
    int64_t offset = (int32_t)A(c, 1), start = 0;
    int32_t err = add_samples(md, NULL, A(c, 2), &offset, (int32_t)A(c, 3), A(c, 4), (int32_t)A(c, 5),
                              (uint16_t)A(c, 6), 0, &start);
    if (!err && A(c, 7)) gw32(A(c, 7), (uint32_t)start);
    finish(c, err);
}

static void add_references(struct gcall *c, int wide)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        finish(c, invalidMedia);
        return;
    }
    int32_t n = (int32_t)A(c, 2);
    uint32_t refs = A(c, 3);
    int64_t first = -1;
    int32_t err = noErr;
    for (int32_t k = 0; k < n && !err; ++k) {
        uint32_t r = refs + (uint32_t)k * (wide ? 22 : 18);
        int64_t offset = wide ? (int64_t)gr64(r) : (int32_t)gr32(r), start = 0;
        uint32_t size = gr32(r + (wide ? 8 : 4));
        int32_t duration = (int32_t)gr32(r + (wide ? 12 : 8));
        int32_t count = (int32_t)gr32(r + (wide ? 16 : 12));
        uint16_t flags = gr16(r + (wide ? 20 : 16));
        err = add_samples(md, NULL, size, &offset, duration, A(c, 1), count, flags, 0, &start);
        if (first < 0) first = start;
    }
    if (!err && A(c, 4)) gw32(A(c, 4), (uint32_t)(first < 0 ? md->duration : first));
    finish(c, err);
}

BRIDGE(b_AddMediaSampleReferences) { add_references(c, 0); }
BRIDGE(b_AddMediaSampleReferences64) { add_references(c, 1); }

static void copy_desc_out(struct qt_media *md, uint32_t desc, uint32_t h)
{
    if (!h || !desc || (int)desc > md->ndescs) return;
    struct qt_blob *b = &md->descs[desc - 1];
    qt_handle_set(h, b->bytes, b->size);
}

struct sample_result {
    int run;
    int64_t index;
    int64_t count;
};

static int32_t locate(struct qt_media *md, int64_t t, int64_t max_samples, int64_t max_bytes, struct sample_result *out)
{
    int run;
    int64_t index;
    if (!sample_at(md, t, &run, &index)) return invalidTime;
    const struct qt_run *r = &md->runs[run];
    int64_t count = r->count - index;
    max_samples = max_samples > 0 && max_samples < qt_run_each(r) ? 1 : max_samples / qt_run_each(r);
    if (max_samples > 0 && count > max_samples) count = max_samples;
    if (max_samples <= 0 && count > 1 && r->size > 0 && (int64_t)r->size * count > (1 << 20))
        count = (1 << 20) / r->size ? (1 << 20) / r->size : 1;
    if (max_bytes > 0 && r->size > 0) {
        if ((int64_t)r->size > max_bytes) return maxSizeToGrowTooSmall;
        if ((int64_t)r->size * count > max_bytes) count = max_bytes / r->size;
    }
    out->run = run;
    out->index = index;
    out->count = count;
    return noErr;
}

BRIDGE(b_GetMediaSample)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        finish(c, invalidMedia);
        return;
    }
    struct sample_result s;
    int32_t err = locate(md, (int32_t)A(c, 4), (int32_t)A(c, 9), (int32_t)A(c, 2), &s);
    if (err) {
        finish(c, err);
        return;
    }
    const struct qt_run *r = &md->runs[s.run];
    uint32_t bytes = (uint32_t)(r->size * s.count);
    if (A(c, 1)) {
        uint8_t *buffer = malloc(bytes ? bytes : 1);
        err = qt_media_read(md, r->dref, r->offset + (int64_t)r->size * s.index, buffer, bytes);
        if (!err) err = qt_handle_set(A(c, 1), buffer, bytes);
        free(buffer);
        if (err) {
            finish(c, err);
            return;
        }
    }
    if (A(c, 3)) gw32(A(c, 3), bytes);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)(r->start + s.index * r->duration));
    if (A(c, 6)) gw32(A(c, 6), sample_duration(r));
    copy_desc_out(md, r->desc, A(c, 7));
    if (A(c, 8)) gw32(A(c, 8), r->desc);
    if (A(c, 10)) gw32(A(c, 10), (uint32_t)s.count * qt_run_each(r));
    if (A(c, 11)) gw16(A(c, 11), (uint16_t)r->flags);
    finish(c, noErr);
}

BRIDGE(b_GetMediaSample2)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        finish(c, invalidMedia);
        return;
    }
    struct sample_result s;
    int32_t err = locate(md, AQ(c, 4), (int32_t)A(c, 11), A(c, 1) ? (int64_t)A(c, 2) : 0, &s);
    if (err) {
        finish(c, err);
        return;
    }
    const struct qt_run *r = &md->runs[s.run];
    uint32_t bytes = (uint32_t)(r->size * s.count);
    if (A(c, 1)) err = qt_media_read(md, r->dref, r->offset + (int64_t)r->size * s.index, AP(c, 1), bytes);
    if (err) {
        finish(c, err);
        return;
    }
    if (A(c, 3)) gw32(A(c, 3), bytes);
    if (A(c, 6)) gw64(A(c, 6), (uint64_t)(r->start + s.index * r->duration));
    if (A(c, 7)) gw64(A(c, 7), sample_duration(r));
    if (A(c, 8)) gw64(A(c, 8), (uint64_t)(int64_t)r->display_offset);
    copy_desc_out(md, r->desc, A(c, 9));
    if (A(c, 10)) gw32(A(c, 10), r->desc);
    if (A(c, 12)) gw32(A(c, 12), (uint32_t)s.count * qt_run_each(r));
    if (A(c, 13)) gw32(A(c, 13), r->flags);
    finish(c, noErr);
}

BRIDGE(b_GetMediaSampleReference)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        finish(c, invalidMedia);
        return;
    }
    struct sample_result s;
    int32_t err = locate(md, (int32_t)A(c, 3), (int32_t)A(c, 8), 0, &s);
    if (err) {
        finish(c, err);
        return;
    }
    const struct qt_run *r = &md->runs[s.run];
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)(r->offset + (int64_t)r->size * s.index));
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(r->size * s.count));
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)(r->start + s.index * r->duration));
    if (A(c, 5)) gw32(A(c, 5), sample_duration(r));
    copy_desc_out(md, r->desc, A(c, 6));
    if (A(c, 7)) gw32(A(c, 7), r->desc);
    if (A(c, 9)) gw32(A(c, 9), (uint32_t)s.count * qt_run_each(r));
    if (A(c, 10)) gw16(A(c, 10), (uint16_t)r->flags);
    finish(c, noErr);
}

static void sample_references(struct gcall *c, int wide)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        finish(c, invalidMedia);
        return;
    }
    int run;
    int64_t index;
    if (!sample_at(md, (int32_t)A(c, 1), &run, &index)) {
        finish(c, invalidTime);
        return;
    }
    const struct qt_run *first = &md->runs[run];
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(first->start + index * first->duration));
    copy_desc_out(md, first->desc, A(c, 3));
    if (A(c, 4)) gw32(A(c, 4), first->desc);
    int32_t max = (int32_t)A(c, 5), n = 0;
    uint32_t refs = A(c, 7);
    for (int k = run; k < md->nruns && n < max && md->runs[k].desc == first->desc; ++k, index = 0) {
        const struct qt_run *r = &md->runs[k];
        uint32_t e = refs + (uint32_t)n * (wide ? 22 : 18);
        int64_t offset = r->offset + (int64_t)r->size * index;
        if (refs) {
            if (wide) gw64(e, (uint64_t)offset);
            else gw32(e, (uint32_t)offset);
            gw32(e + (wide ? 8 : 4), r->size * (uint32_t)(r->count - index));
            gw32(e + (wide ? 12 : 8), sample_duration(r));
            gw32(e + (wide ? 16 : 12), (uint32_t)(r->count - index) * qt_run_each(r));
            gw16(e + (wide ? 20 : 16), (uint16_t)r->flags);
        }
        ++n;
    }
    if (A(c, 6)) gw32(A(c, 6), (uint32_t)n);
    finish(c, noErr);
}

BRIDGE(b_GetMediaSampleReferences) { sample_references(c, 0); }
BRIDGE(b_GetMediaSampleReferences64) { sample_references(c, 1); }

BRIDGE(b_SampleNumToMediaTime)
{
    struct qt_media *md = media_arg(c, 0);
    int64_t n = (int32_t)A(c, 1) - 1;
    int64_t before = 0;
    int k = md && n >= 0 && n < qt_media_sample_count(md) ? 0 : -1;
    for (int64_t in; k >= 0 && before + (in = (int64_t)md->runs[k].count * qt_run_each(&md->runs[k])) <= n; ++k) before += in;
    if (k < 0) {
        if (md) qt_set_error(invalidSampleNum);
        if (A(c, 2)) gw32(A(c, 2), (uint32_t)-1);
        if (A(c, 3)) gw32(A(c, 3), 0);
        return;
    }
    const struct qt_run *r = &md->runs[k];
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(r->start + (n - before) * sample_duration(r)));
    if (A(c, 3)) gw32(A(c, 3), sample_duration(r));
}

BRIDGE(b_MediaTimeToSampleNum)
{
    struct qt_media *md = media_arg(c, 0);
    int run;
    int64_t index;
    if (!md || !sample_at(md, (int32_t)A(c, 1), &run, &index)) {
        if (md) qt_set_error(invalidTime);
        if (A(c, 2)) gw32(A(c, 2), 0);
        if (A(c, 3)) gw32(A(c, 3), (uint32_t)-1);
        if (A(c, 4)) gw32(A(c, 4), 0);
        return;
    }
    const struct qt_run *r = &md->runs[run];
    int32_t each = (int32_t)sample_duration(r) > 0 ? (int32_t)sample_duration(r) : 1;
    int64_t into = r->each > 1 ? ((int32_t)A(c, 1) - r->start) / each : index;
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(samples_before(md, run) + index * qt_run_each(r) + 1));
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)(r->start + into * each));
    if (A(c, 4)) gw32(A(c, 4), sample_duration(r));
}

BRIDGE(b_GetMediaNextInterestingTime)
{
    struct qt_media *md = media_arg(c, 0);
    int64_t found = -1, duration = 0;
    int64_t t = (int32_t)A(c, 2);
    if (md && !next_interesting(md, (int16_t)A(c, 1), t, (int32_t)A(c, 3), &found, &duration, 0, 0)) found = -1;
    if (md && (t < 0 || t > qt_media_display_end(md))) qt_set_error(invalidTime);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)found);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)(found < 0 ? 0 : duration));
}

BRIDGE(b_GetTrackNextInterestingTime)
{
    struct qt_track *t = track_arg(c, 0);
    int64_t found = -1, duration = 0;
    if (t && !track_next_interesting(t, (int16_t)A(c, 1), (int32_t)A(c, 2), (int32_t)A(c, 3), &found, &duration))
        found = -1;
    if (t && ((int32_t)A(c, 2) < 0 || (int32_t)A(c, 2) > qt_track_duration(t))) qt_set_error(invalidTime);
    if (A(c, 4)) gw32(A(c, 4), (uint32_t)found);
    if (A(c, 5)) gw32(A(c, 5), (uint32_t)(found < 0 ? 0 : duration));
}

static void write_times64(uint32_t at, uint32_t duration, int64_t t, int64_t d)
{
    if (at) gw64(at, (uint64_t)t);
    if (duration) gw64(duration, (uint64_t)d);
}

static int64_t shown_entry(struct qt_media *md, int64_t sample)
{
    const struct qt_shown *v = shown_index(md);
    if (!v) return -1;
    int64_t i = last_shown_before(v, md->nshown, sample_shown(md, sample), 1);
    for (; i >= 0; --i)
        if (v[i].sample == sample) return i;
    for (i = 0; i < md->nshown; ++i)
        if (v[i].sample == sample) return i;
    return -1;
}

int64_t qt_media_sample_display(struct qt_media *md, int64_t sample, int64_t *duration)
{
    int run;
    int64_t index;
    if (!sample_run(md, sample, &run, &index)) {
        *duration = -1;
        return -1;
    }
    int64_t i = shown_entry(md, sample);
    if (i >= 0) {
        *duration = md->shown[i].end - md->shown[i].start;
        return md->shown[i].start;
    }
    const struct qt_run *r = &md->runs[run];
    *duration = r->duration;
    return r->start + index * r->duration;
}

BRIDGE(b_SampleNumToMediaDecodeTime)
{
    struct qt_media *md = media_arg(c, 0);
    int64_t n = AQ(c, 1) - 1;
    int run;
    int64_t index;
    if (!md || !sample_run(md, n, &run, &index)) {
        if (md) qt_set_error(invalidSampleNum);
        write_times64(A(c, 3), A(c, 4), -1, 0);
        return;
    }
    const struct qt_run *r = &md->runs[run];
    write_times64(A(c, 3), A(c, 4), r->start + index * r->duration, r->duration);
}

BRIDGE(b_SampleNumToMediaDisplayTime)
{
    struct qt_media *md = media_arg(c, 0);
    int64_t duration = 0, at = md ? qt_media_sample_display(md, AQ(c, 1) - 1, &duration) : -1;
    if (duration < 0) {
        qt_set_error(invalidSampleNum);
        duration = 0;
    }
    write_times64(A(c, 3), A(c, 4), at, duration);
}

static void sample_out(struct gcall *c, int64_t n, int64_t at, int64_t duration)
{
    if (A(c, 3)) gw64(A(c, 3), (uint64_t)n);
    write_times64(A(c, 4), A(c, 5), at, duration);
}

BRIDGE(b_MediaDecodeTimeToSampleNum)
{
    struct qt_media *md = media_arg(c, 0);
    int run;
    int64_t index;
    if (!md || !sample_at(md, AQ(c, 1), &run, &index)) {
        if (md) qt_set_error(invalidTime);
        sample_out(c, 0, -1, 0);
        return;
    }
    const struct qt_run *r = &md->runs[run];
    sample_out(c, r->first + index + 1, r->start + index * r->duration, r->duration);
}

BRIDGE(b_MediaDisplayTimeToSampleNum)
{
    struct qt_media *md = media_arg(c, 0);
    int run;
    int64_t index;
    if (!md || !shown_at(md, AQ(c, 1), &run, &index)) {
        if (md) qt_set_error(invalidTime);
        sample_out(c, 0, -1, 0);
        return;
    }
    int64_t sample = md->runs[run].first + index, duration = 0;
    int64_t at = qt_media_sample_display(md, sample, &duration);
    sample_out(c, sample + 1, at, duration);
}

static void interesting64(struct gcall *c, int decode_order)
{
    struct qt_media *md = media_arg(c, 0);
    int64_t found = -1, duration = 0;
    if (md && !next_interesting(md, (int16_t)A(c, 1), AQ(c, 2), (int32_t)A(c, 4), &found, &duration, decode_order, 1))
        found = -1;
    write_times64(A(c, 5), A(c, 6), found, found < 0 ? 0 : duration);
}

BRIDGE(b_GetMediaNextInterestingDecodeTime) { interesting64(c, 1); }
BRIDGE(b_GetMediaNextInterestingDisplayTime) { interesting64(c, 0); }

BRIDGE(b_MediaContainsDisplayOffsets)
{
    struct qt_media *md = media_arg(c, 0);
    int any = 0;
    for (int k = 0; md && k < md->nruns && !any; ++k) any = md->runs[k].display_offset != 0;
    R32(c, (uint32_t)any);
}

void qt_media_changed_samples(struct qt_media *md)
{
    pthread_mutex_lock(&shown_lock);
    free(md->shown);
    md->shown = NULL;
    md->nshown = 0;
    pthread_mutex_unlock(&shown_lock);
    frames_reset(md);
    md->offsets = 0;
    for (int k = 0; k < md->nruns && !md->offsets; ++k) md->offsets = md->runs[k].display_offset != 0;
    md->modified = qt_mac_time();
    if (md->track && md->track->movie) md->track->movie->changed = 1;
}

BRIDGE(b_ExtendMediaDecodeDurationToDisplayEndTime)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        if (A(c, 1)) gw8(A(c, 1), 0);
        finish(c, invalidMedia);
        return;
    }
    int64_t end = qt_media_display_end(md), extra = end - md->duration;
    int changed = extra > 0 && md->nruns;
    if (changed) {
        struct qt_run *r = &md->runs[md->nruns - 1];
        if (r->count > 1) {
            struct qt_run last = *r;
            --r->count;
            --md->samples;
            md->duration -= last.duration;
            last.offset += (int64_t)last.size * r->count;
            last.count = 1;
            last.duration += (int32_t)extra;
            if (md->nruns == md->run_capacity) {
                md->run_capacity *= 2;
                md->runs = realloc(md->runs, (size_t)md->run_capacity * sizeof(*md->runs));
            }
            last.first = md->samples;
            last.start = md->duration;
            md->runs[md->nruns++] = last;
            ++md->samples;
            md->duration += last.duration;
        } else {
            r->duration += (int32_t)extra;
            md->duration += extra;
        }
        qt_media_changed_samples(md);
    }
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)changed);
    finish(c, noErr);
}

BRIDGE(b_GetMediaDataSizeTime64)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        qt_clear64(A(c, 5));
        finish(c, invalidMedia);
        return;
    }
    int64_t start = AQ(c, 1), end = start + AQ(c, 3), total = 0;
    if (!shown_index(md)) {
        total = media_size_between(md, start, end);
    } else {
        int64_t first, last;
        int run, any;
        int64_t index;
        if (start < qt_media_display_start(md)) {
            any = sample_at(md, start, &run, &index);
            first = any ? md->runs[run].first + index : 0;
            last = sample_at(md, end - 1, &run, &index) ? md->runs[run].first + index : md->samples - 1;
        } else {
            any = samples_shown_in(md, start, end, &first, &last);
        }
        for (int64_t k = any ? previous_sync(md, first) : 0; any && k <= last; ++k)
            total += md->runs[find_run_number(md, k)].size;
    }
    if (A(c, 5)) gw64(A(c, 5), (uint64_t)total);
    finish(c, noErr);
}

double qt_track_media_time(const struct qt_track *t, int64_t at)
{
    int edit;
    int64_t position;
    if (track_to_media(t, at, &edit, &position) < 0) return -1;
    const struct qt_edit *e = &t->edits[edit];
    return (double)(e->media_time + to_media(at - position, t->media->scale, t->movie->scale, e->rate));
}

int64_t qt_track_sample_start(const struct qt_track *t, int64_t at)
{
    int64_t mt = t->media ? track_to_shown_media(t, at) : -1;
    int run;
    int64_t index, start, end;
    if (mt < 0 || !shown_at(t->media, mt, &run, &index)) return -1;
    shown_span(t->media, run, index, &start, &end);
    return start;
}

int qt_track_is_effect(const struct qt_track *t)
{
    const struct qt_media *md = t->media;
    uint32_t codec = 0;
    if (!md || md->type != VideoMediaType || !md->ndescs || md->descs[0].size < 86) return 0;
    memcpy(&codec, md->descs[0].bytes + 4, 4);
    return qt_effect_type(codec);
}

int64_t qt_track_frame_key(const struct qt_track *t, int64_t at)
{
    int64_t start = qt_track_sample_start(t, at);
    return start < 0 || !qt_track_is_effect(t) ? start : at * 30 / (t->movie->scale > 0 ? t->movie->scale : 1);
}

uint32_t qt_media_read_frames(struct qt_media *md, int64_t at, uint32_t frames, uint32_t frame_bytes, uint8_t *out)
{
    memset(out, 0, (size_t)frames * frame_bytes);
    uint32_t done = 0;
    int64_t skip = at < 0 ? -at : 0;
    if (skip >= frames) return frames;
    done = (uint32_t)skip;
    at += skip;
    int run;
    int64_t index;
    if (!sample_at(md, at, &run, &index)) return frames;
    while (done < frames && run < md->nruns) {
        const struct qt_run *r = &md->runs[run];
        if (r->size != frame_bytes || r->duration != 1) break;
        uint32_t take = (uint32_t)(r->count - index);
        if (take > frames - done) take = frames - done;
        if (qt_media_read(md, r->dref, r->offset + (int64_t)r->size * index, out + (size_t)done * frame_bytes,
                          take * frame_bytes))
            break;
        done += take;
        ++run;
        index = 0;
    }
    return frames;
}

int32_t qt_track_sample(const struct qt_track *t, int64_t at, uint8_t **data, uint32_t *size, uint32_t *desc)
{
    *data = NULL;
    *size = 0;
    if (!t->media) return invalidMedia;
    int64_t mt = track_to_shown_media(t, at);
    int run;
    int64_t index;
    if (mt < 0 || !shown_at(t->media, mt, &run, &index)) return invalidTime;
    const struct qt_run *r = &t->media->runs[run];
    *data = malloc(r->size ? r->size : 1);
    int32_t err = qt_media_read(t->media, r->dref, r->offset + (int64_t)r->size * index, *data, r->size);
    if (err) {
        free(*data);
        *data = NULL;
        return err;
    }
    *size = r->size;
    *desc = r->desc;
    return noErr;
}

enum { FRAME_SLOTS = 8, LIVE_DECODERS = 16 };

struct qt_slot {
    int64_t sample, shown, offset;
    uint32_t dref, size;
    uint8_t *bytes;
    struct qt_image image;
};

struct qt_frames {
    pthread_mutex_t lock;
    struct qt_decoder *decoder;
    struct qt_blob desc;
    int64_t position;
    struct qt_slot slots[FRAME_SLOTS];
    int nslots;
    int live;
    struct qt_frames *newer, *older;
};

static pthread_mutex_t live_lock = PTHREAD_MUTEX_INITIALIZER;
static struct qt_frames *live_newest, *live_oldest;
static int live_count;

static void live_unlink(struct qt_frames *f)
{
    if (!f->live) return;
    if (f->newer) f->newer->older = f->older;
    else live_newest = f->older;
    if (f->older) f->older->newer = f->newer;
    else live_oldest = f->newer;
    f->newer = f->older = NULL;
    f->live = 0;
    --live_count;
}

static void close_decoder(struct qt_frames *f)
{
    qt_decoder_close(f->decoder);
    f->decoder = NULL;
    f->position = -1;
    free(f->desc.bytes);
    f->desc.bytes = NULL;
    f->desc.size = 0;
}

static void drop_slot(struct qt_frames *f, int k);

static void live_touch(struct qt_frames *f)
{
    pthread_mutex_lock(&live_lock);
    live_unlink(f);
    f->older = live_newest;
    if (live_newest) live_newest->newer = f;
    live_newest = f;
    if (!live_oldest) live_oldest = f;
    f->live = 1;
    ++live_count;
    for (struct qt_frames *o = live_oldest; o && live_count > LIVE_DECODERS;) {
        struct qt_frames *next = o->newer;
        if (o != f && !pthread_mutex_trylock(&o->lock)) {
            live_unlink(o);
            close_decoder(o);
            while (o->nslots) drop_slot(o, 0);
            pthread_mutex_unlock(&o->lock);
        }
        o = next;
    }
    pthread_mutex_unlock(&live_lock);
}

static struct qt_frames *frames_of(struct qt_media *md)
{
    pthread_mutex_lock(&live_lock);
    if (!md->frames) {
        md->frames = calloc(1, sizeof(*md->frames));
        pthread_mutex_init(&md->frames->lock, NULL);
        md->frames->position = -1;
    }
    pthread_mutex_unlock(&live_lock);
    return md->frames;
}

static void drop_slot(struct qt_frames *f, int k)
{
    free(f->slots[k].bytes);
    qt_image_free(&f->slots[k].image);
    f->slots[k] = f->slots[--f->nslots];
}

static void frames_reset(struct qt_media *md)
{
    struct qt_frames *f = md->frames;
    if (!f) return;
    pthread_mutex_lock(&f->lock);
    pthread_mutex_lock(&live_lock);
    live_unlink(f);
    pthread_mutex_unlock(&live_lock);
    close_decoder(f);
    while (f->nslots) drop_slot(f, 0);
    pthread_mutex_unlock(&f->lock);
}

static void frames_free(struct qt_media *md)
{
    if (!md->frames) return;
    frames_reset(md);
    pthread_mutex_destroy(&md->frames->lock);
    free(md->frames);
    md->frames = NULL;
}

static int same_decoding(const struct qt_blob *a, const struct qt_blob *b)
{
    if (a->size != b->size || a->size < 86) return 0;
    return !memcmp(a->bytes + 4, b->bytes + 4, 4) && !memcmp(a->bytes + 32, b->bytes + 32, 4) &&
           !memcmp(a->bytes + 82, b->bytes + 82, a->size - 82);
}

static int copy_image(const struct qt_image *from, struct qt_image *to)
{
    if (!qt_image_alloc(to, from->width, from->height)) return memFullErr;
    for (int y = 0; y < from->height; ++y)
        memcpy(to->argb + (size_t)to->row_bytes * (size_t)y, from->argb + (size_t)from->row_bytes * (size_t)y,
               (size_t)from->width * 4);
    return noErr;
}

static uint8_t *read_sample(struct qt_media *md, int64_t sample, const struct qt_run **run, int64_t *offset)
{
    int k;
    int64_t index;
    if (!sample_run(md, sample, &k, &index)) return NULL;
    const struct qt_run *r = &md->runs[k];
    uint8_t *bytes = malloc(r->size ? r->size : 1);
    *offset = r->offset + (int64_t)r->size * index;
    if (qt_media_read(md, r->dref, *offset, bytes, r->size)) {
        free(bytes);
        return NULL;
    }
    *run = r;
    return bytes;
}

static void keep_slot(struct qt_frames *f, int ordered_media, int64_t sample, int64_t shown, const struct qt_run *r,
                      int64_t offset, uint8_t *bytes, struct qt_image *image)
{
    for (int k = 0; k < f->nslots; ++k)
        if (f->slots[k].sample == sample) drop_slot(f, k--);
    if (!ordered_media)
        while (f->nslots) drop_slot(f, 0);
    if (f->nslots == FRAME_SLOTS) {
        int lowest = 0;
        for (int k = 1; k < f->nslots; ++k)
            if (f->slots[k].shown < f->slots[lowest].shown) lowest = k;
        drop_slot(f, lowest);
    }
    f->slots[f->nslots++] = (struct qt_slot){sample, shown, offset, r->dref, r->size, bytes, *image};
}

static int32_t decode_sample(struct qt_media *md, struct qt_frames *f, int64_t target, struct qt_image *out)
{
    const struct qt_run *r;
    int64_t offset;
    uint8_t *bytes = read_sample(md, target, &r, &offset);
    if (!bytes) return endOfDataReached;
    for (int k = 0; k < f->nslots; ++k) {
        struct qt_slot *slot = &f->slots[k];
        if (slot->sample == target && slot->dref == r->dref && slot->offset == offset && slot->size == r->size &&
            !memcmp(slot->bytes, bytes, r->size)) {
            free(bytes);
            return copy_image(&slot->image, out);
        }
    }
    uint32_t desc_index = r->desc;
    if (!desc_index || (int)desc_index > md->ndescs) {
        free(bytes);
        return badImageDescription;
    }
    const struct qt_blob *want = &md->descs[desc_index - 1];
    if (!f->decoder || !same_decoding(&f->desc, want)) {
        close_decoder(f);
        uint32_t desc = qt_handle_from(want->bytes, want->size);
        f->decoder = qt_decoder_open(desc);
        s32_handle_dispose(desc);
        if (!f->decoder) {
            free(bytes);
            return codecUnimpErr;
        }
        qt_blob_set(&f->desc, want->bytes, want->size);
    }
    live_touch(f);
    uint32_t type = 0;
    if (want->size >= 8) memcpy(&type, want->bytes + 4, 4);
    int64_t from = qt_codec_temporal(type) ? decode_from(md, target) : target;
    if (f->position >= from && f->position < target) from = f->position + 1;
    int keep_all = ordered(md);
    int64_t target_shown = sample_shown(md, target);
    int32_t err = noErr;
    for (int64_t sample = from; sample <= target; ++sample) {
        const struct qt_run *x = r;
        int64_t at = offset;
        uint8_t *data = sample == target ? bytes : read_sample(md, sample, &x, &at);
        if (!data) continue;
        int usable = x->desc == desc_index ||
                     ((int)x->desc <= md->ndescs && x->desc && same_decoding(&f->desc, &md->descs[x->desc - 1]));
        int64_t shown = sample == target ? target_shown : sample_shown(md, sample);
        int keep = sample == target || (keep_all && shown > target_shown);
        struct qt_image image;
        memset(&image, 0, sizeof(image));
        int32_t e = usable ? qt_decoder_decode(f->decoder, data, x->size, keep ? &image : NULL) : noErr;
        if (usable) f->position = sample;
        if (sample == target) err = usable ? e : codecErr;
        if (keep && usable && !e && image.argb) keep_slot(f, keep_all, sample, shown, x, at, data, &image);
        else {
            qt_image_free(&image);
            free(data);
        }
    }
    if (err) {
        f->position = -1;
        return err;
    }
    for (int k = 0; k < f->nslots; ++k)
        if (f->slots[k].sample == target) return copy_image(&f->slots[k].image, out);
    return codecErr;
}

static int64_t shown_media_time(const struct qt_track *t, int64_t value, int64_t scale)
{
    int32_t ms = t->movie->scale, ds = t->media->scale;
    if (scale == ms || ms <= 0 || scale <= 0) return track_to_shown_media(t, scale == ms ? value : value * ms / scale);
    __int128 at = (__int128)value * ms;
    int64_t position = 0;
    for (int k = 0; k < t->nedits; ++k) {
        const struct qt_edit *e = &t->edits[k];
        __int128 s = (__int128)position * scale, f = (__int128)(position + e->duration) * scale;
        position += e->duration;
        if (at < s || at >= f) continue;
        if (e->media_time < 0) return -1;
        int32_t rate = !e->rate ? 0x10000 : e->rate < 0 ? -e->rate : e->rate;
        return e->media_time + (int64_t)((at - s) * ds * rate / ((__int128)scale * ms * 65536));
    }
    return at == (__int128)position * scale ? track_to_shown_media(t, position) : -1;
}

enum { TRACK_INPUT = 0x696e, TRACK_INPUT_TYPE = 0x7479, SOURCE = QT_FOURCC('s', 's', 'r', 'c') };

static uint32_t input_value(uint32_t map, uint32_t input, uint32_t type)
{
    const uint32_t find[] = {map, input, type, 1, 0};
    uint32_t atom = qt_toolbox("_QTFindChildByIndex", find, 5), cell = gcalloc(1, 8), value = 0;
    const uint32_t get[] = {map, atom, cell, cell + 4};
    if (atom && !(int16_t)qt_toolbox("_QTGetAtomDataPtr", get, 4) && gr32(cell) >= 4) value = qt_be32(g2h(gr32(cell + 4)));
    gfree(cell);
    return value;
}

static const struct qt_track *effect_input(const struct qt_track *t, uint32_t index, uint32_t *name)
{
    const struct qt_tref *refs = NULL;
    for (int k = 0; k < t->ntrefs; ++k)
        if (t->trefs[k].type == SOURCE) refs = &t->trefs[k];
    if (!refs || !t->media || !t->media->input_map || index >= (uint32_t)refs->count) return NULL;
    const uint32_t find[] = {t->media->input_map, 0, TRACK_INPUT, index + 1, 0};
    uint32_t input = qt_toolbox("_QTFindChildByID", find, 5);
    if (!input || input_value(find[0], input, TRACK_INPUT_TYPE) != VideoMediaType) return NULL;
    if (name) *name = input_value(find[0], input, QT_FOURCC('d', 't', 's', 't'));
    for (int k = 0; k < t->movie->ntracks; ++k)
        if (t->movie->tracks[k]->id == refs->ids[index]) return t->movie->tracks[k];
    return NULL;
}

static int feeds_another(const struct qt_track *t)
{
    for (int k = 0; t->movie && k < t->movie->ntracks; ++k) {
        const struct qt_track *user = t->movie->tracks[k], *input;
        if (user == t || !user->enabled || !user->ntrefs || !user->media || !user->media->input_map) continue;
        for (uint32_t i = 0; i < 16; ++i) {
            input = effect_input(user, i, NULL);
            if (input == t) return 1;
        }
    }
    return 0;
}

static int32_t effect_track_frame(const struct qt_track *t, uint32_t type, int64_t value, int64_t scale, int64_t media_time, struct qt_image *out)
{
    static _Thread_local int depth;
    struct qt_media *md = t->media;
    struct qt_sample_place at;
    struct qt_image from[2] = {{0}};
    int run;
    int64_t index, start = 0, end = 0;
    if (depth > 4 || !qt_media_place(md, media_time, &at) || !shown_at(md, media_time, &run, &index)) return invalidTime;
    shown_span(md, run, index, &start, &end);
    uint32_t container = s32_handle_new(at.size, 1);
    int32_t err = container ? qt_media_read(md, at.dref, at.offset, qt_handle_data(container), at.size) : memFullErr;
    const uint8_t *desc = md->descs[at.desc - 1].bytes;
    int16_t width, height;
    memcpy(&width, desc + 32, 2);
    memcpy(&height, desc + 34, 2);
    if (!err && (width <= 0 || height <= 0)) err = badImageDescription;
    ++depth;
    for (uint32_t k = 0; !err && k < 2; ++k) {
        uint32_t wanted = qt_effect_source(container, k + 1), name = 0;
        const struct qt_track *source = NULL;
        for (uint32_t i = 0; wanted && i < 16 && !(source && name == wanted); ++i) source = effect_input(t, i, &name);
        if (source && name == wanted) qt_track_frame_scaled(source, value, scale, &from[k]);
    }
    --depth;
    if (!err && !qt_image_alloc(out, width, height)) err = memFullErr;
    if (!err) err = qt_effect_frame(type, container, end > start ? (double)(media_time - start) / (double)(end - start) : 1, &from[0], &from[1], &md->flames, out);
    for (int k = 0; k < 2; ++k) qt_image_free(&from[k]);
    if (container) s32_handle_dispose(container);
    return err;
}

int32_t qt_track_frame(const struct qt_track *t, int64_t at, struct qt_image *out)
{
    return qt_track_frame_scaled(t, at, t->movie->scale, out);
}

int32_t qt_track_frame_scaled(const struct qt_track *t, int64_t value, int64_t scale, struct qt_image *out)
{
    memset(out, 0, sizeof(*out));
    struct qt_media *md = t->media;
    if (!md) return invalidMedia;
    int64_t mt = shown_media_time(t, value, scale);
    if (md->type == QT_FOURCC('s', 'p', 'r', 't')) return qt_sprite_frame(t, mt, out);
    if (md->type == QT_FOURCC('t', 'e', 'x', 't')) return qt_text_frame(t, mt, out);
    int run;
    int64_t index;
    if (mt < 0 || !shown_at(md, mt, &run, &index)) return invalidTime;
    uint32_t desc_index = md->runs[run].desc;
    if (!desc_index || (int)desc_index > md->ndescs) return badImageDescription;
    uint32_t codec = 0;
    if (md->descs[desc_index - 1].size >= 86) memcpy(&codec, md->descs[desc_index - 1].bytes + 4, 4);
    if (md->type == VideoMediaType && qt_effect_type(codec)) return effect_track_frame(t, codec, value, scale, mt, out);
    struct qt_frames *f = frames_of(md);
    pthread_mutex_lock(&f->lock);
    int32_t err = decode_sample(md, f, md->runs[run].first + index, out);
    pthread_mutex_unlock(&f->lock);
    return err;
}

int qt_track_selected(const struct qt_track *t, int select)
{
    if (!t->enabled || !t->media || !qt_media_visual(t->media->type)) return 0;
    if (feeds_another(t)) return 0;
    if (select == QT_SELECT_POSTER) return (t->usage & 8) != 0;
    if (select == QT_SELECT_DISPLAY) {
        if (t->port) return 0;
        if (t->movie && t->movie->preview_mode) return (t->usage & 4) != 0;
    }
    return 1;
}

int qt_compositing_order(struct qt_movie *m, struct qt_track **order, int select)
{
    int count = 0;
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_track *t = m->tracks[k];
        if (!qt_track_selected(t, select)) continue;
        int at = count++;
        while (at > 0 && order[at - 1]->layer < t->layer) {
            order[at] = order[at - 1];
            --at;
        }
        order[at] = t;
    }
    return count;
}

static void selected_bounds(const struct qt_movie *m, int select, int32_t out[4])
{
    if (select == QT_SELECT_ALL || select == QT_SELECT_DISPLAY) {
        qt_movie_natural_bounds(m, out);
        return;
    }
    int any = 0;
    memset(out, 0, 4 * sizeof(int32_t));
    for (int k = 0; k < m->ntracks; ++k) {
        const struct qt_track *t = m->tracks[k];
        int32_t w, h;
        qt_track_size(t, &w, &h);
        if (!qt_track_selected(t, select) || !w || !h) continue;
        int32_t in[4] = {0, 0, w, h}, r[4];
        qt_matrix_transform_rect(t->matrix, in, r);
        if (!any) {
            memcpy(out, r, sizeof(r));
            any = 1;
            continue;
        }
        if (r[0] < out[0]) out[0] = r[0];
        if (r[1] < out[1]) out[1] = r[1];
        if (r[2] > out[2]) out[2] = r[2];
        if (r[3] > out[3]) out[3] = r[3];
    }
}

static void matte_blend(const struct qt_image *track, const struct qt_image *matte, struct qt_image *dst, const int16_t dr[4])
{
    int w = dr[3] - dr[1], h = dr[2] - dr[0];
    if (w <= 0 || h <= 0) return;
    struct qt_image scaled;
    if (!qt_image_alloc(&scaled, w, h)) return;
    struct qt_pixels from, to;
    qt_image_view(track, &from);
    qt_image_view(&scaled, &to);
    qt_copy_pixels(&from, from.bounds, &to, to.bounds, 0, 0);
    for (int y = 0; y < h; ++y) {
        int dy = dr[0] + y;
        if (dy < 0 || dy >= dst->height) continue;
        int my = matte->height ? y * matte->height / h : 0;
        for (int x = 0; x < w; ++x) {
            int dx = dr[1] + x;
            if (dx < 0 || dx >= dst->width) continue;
            int mx = matte->width ? x * matte->width / w : 0;
            const uint8_t *mp = matte->argb + (size_t)my * (size_t)matte->row_bytes + 4 * (size_t)mx;
            int weight = (mp[1] * 30 + mp[2] * 59 + mp[3] * 11) / 100;
            const uint8_t *sp = scaled.argb + (size_t)y * (size_t)scaled.row_bytes + 4 * (size_t)x;
            uint8_t *dp = dst->argb + (size_t)dy * (size_t)dst->row_bytes + 4 * (size_t)dx;
            for (int k = 1; k < 4; ++k) dp[k] = (uint8_t)((sp[k] * weight + dp[k] * (255 - weight) + 127) / 255);
        }
    }
    qt_image_free(&scaled);
}

static uint32_t track_mask(const struct qt_track *t, const int32_t from[4], const int32_t to[4], const int16_t box[4])
{
    struct qrgn shape;
    qrgn_init(&shape);
    int32_t matrix[9];
    qt_track_movie_shape(t, &shape);
    qt_matrix_rect(matrix, from, to);
    qt_region_transform(&shape, matrix);
    qrgn_sect_rect(&shape, box);
    uint32_t rgn = qt_new_region();
    qd_rgn_write(rgn, &shape);
    qrgn_free(&shape);
    return rgn;
}

int32_t qt_movie_frame(struct qt_movie *m, int64_t at, int width, int height, struct qt_image *out)
{
    return qt_movie_frame_scaled(m, at, m->scale, width, height, out);
}

int32_t qt_movie_frame_scaled(struct qt_movie *m, int64_t value, int64_t scale, int width, int height,
                              struct qt_image *out)
{
    return qt_movie_frame_ex(m, value, scale, width, height, out, QT_SELECT_ALL);
}

int qt_movie_blends(const struct qt_movie *m)
{
    for (int k = 0; k < m->ntracks; ++k)
        if (m->tracks[k]->media && qt_mode_blends(m->tracks[k]->media->graphics_mode)) return 1;
    return 0;
}

int32_t qt_movie_frame_ex(struct qt_movie *m, int64_t value, int64_t scale, int width, int height,
                          struct qt_image *out, int select)
{
    return qt_movie_frame_over(m, value, scale, width, height, out, select, NULL);
}

int32_t qt_movie_frame_over(struct qt_movie *m, int64_t value, int64_t scale, int width, int height,
                            struct qt_image *out, int select, struct qt_covered *covered)
{
    memset(out, 0, sizeof(*out));
    int32_t natural[4];
    selected_bounds(m, select, natural);
    double nl = natural[0] / 65536.0, nt = natural[1] / 65536.0;
    double nw = (natural[2] - natural[0]) / 65536.0, nh = (natural[3] - natural[1]) / 65536.0;
    if (nw <= 0 || nh <= 0) return invalidMovie;
    if (width <= 0) width = (int)lround(nw);
    if (height <= 0) height = (int)lround(nh);
    if (!qt_image_alloc(out, width, height)) return memFullErr;
    uint8_t ground[4] = {255, 0, 0, 0};
    for (int k = 0; covered && k < 3; ++k) ground[k + 1] = (uint8_t)(covered->background[k] >> 8);
    for (size_t k = 0; k < (size_t)out->row_bytes * (size_t)height; k += 4) memcpy(out->argb + k, ground, 4);
    if (covered) covered->count = 0;
    struct qt_track **order = malloc(sizeof(*order) * (size_t)(m->ntracks + 1));
    int count = qt_compositing_order(m, order, select);
    struct qt_pixels dst;
    qt_image_view(out, &dst);
    int32_t result = count ? noErr : invalidTrack;
    for (int k = 0; k < count; ++k) {
        struct qt_track *t = order[k];
        struct qt_image img;
        int32_t err = qt_track_frame_scaled(t, value, scale, &img);
        if (err == invalidTime) continue;
        if (err) {
            result = err;
            continue;
        }
        int32_t tw, th;
        qt_track_size(t, &tw, &th);
        int32_t box[4] = {0, 0, tw ? tw : img.width * 65536, th ? th : img.height * 65536}, r[4];
        qt_matrix_transform_rect(t->matrix, box, r);
        int16_t dr[4] = {(int16_t)lround((r[1] / 65536.0 - nt) * height / nh), (int16_t)lround((r[0] / 65536.0 - nl) * width / nw),
                         (int16_t)lround((r[3] / 65536.0 - nt) * height / nh), (int16_t)lround((r[2] / 65536.0 - nl) * width / nw)};
        uint32_t mask = 0;
        if (t->clip) {
            const int32_t natural_box[4] = {0, 0, width * 65536, height * 65536};
            mask = track_mask(t, natural, natural_box, dr);
        }
        if (t->matte) {
            matte_blend(&img, t->matte, out, dr);
        } else {
            const int16_t whole[4] = {0, 0, (int16_t)img.height, (int16_t)img.width};
            int keyed = img.alpha && t->media->type == QT_FOURCC('t', 'e', 'x', 't');
            qt_draw_frame(&img, whole, &dst, dr, keyed ? 0x100 : t->media->graphics_mode, t->media->op_color, mask,
                          (m->play_hints & QT_HINT_HIGH_QUALITY) != 0);
        }
        if (mask) {
            qt_region_bounds(mask, dr);
            qt_dispose_region(mask);
        }
        if (covered && covered->count < 8) memcpy(covered->rects[covered->count], dr, sizeof(dr));
        if (covered) ++covered->count;
        qt_image_free(&img);
        result = noErr;
    }
    free(order);
    if (result) qt_image_free(out);
    return result;
}

static int64_t nearest_frame(struct qt_movie *m, int64_t at, int forward, int whole)
{
    int64_t best = -1;
    int any = 0;
    for (int visual = 1; visual >= 0 && !any; --visual) {
        for (int k = 0; k < m->ntracks; ++k) {
            struct qt_track *t = m->tracks[k];
            int64_t found;
            if (!t->enabled || !t->media || (visual && !qt_media_visual(t->media->type))) continue;
            any = 1;
            if (!(whole ? previous_in_track(t, nextTimeMediaSample, at, 0, &found)
                        : nearest_in_track(t, nextTimeMediaSample, at, forward, 0, &found)))
                continue;
            if (best < 0 || (forward ? found < best : found > best)) best = found;
        }
    }
    return best < 0 ? at : best;
}

int64_t qt_movie_step(struct qt_movie *m, int64_t at, int forward) { return nearest_frame(m, at, forward, !forward); }

int64_t qt_movie_frame_edge(struct qt_movie *m, int64_t at, int forward) { return nearest_frame(m, at, forward, 0); }

struct interest {
    struct qt_movie *movie;
    int flags;
    int16_t types;
    uint32_t type_list;
};

static int interests(const struct interest *w, const struct qt_track *t)
{
    if (!t->enabled) return 0;
    if (w->types <= 0 || !w->type_list) return 1;
    for (int16_t j = 0; j < w->types; ++j) {
        uint32_t type = gr32(w->type_list + 4 * (uint32_t)j);
        if (t->media && (type == t->media->type || qt_media_has_characteristic(t->media, type))) return 1;
    }
    return 0;
}

static int nearest_in_movie(const struct interest *w, int64_t at, int forward, int edge, int whole, int64_t *found)
{
    int64_t best = -1, movie_end = qt_movie_duration(w->movie);
    for (int k = 0; k < w->movie->ntracks; ++k) {
        struct qt_track *t = w->movie->tracks[k];
        if (!interests(w, t)) continue;
        int64_t end = qt_track_duration(t), hit = -1;
        if (!forward && at > end) hit = end;
        else if (whole) previous_in_track(t, w->flags, at, edge, &hit);
        else nearest_in_track(t, w->flags, at, forward, edge, &hit);
        if (hit < 0 && forward && at < end && end < movie_end) hit = end;
        if (hit >= 0 && (best < 0 || (forward ? hit < best : hit > best))) best = hit;
    }
    *found = best;
    return best >= 0;
}

BRIDGE(b_GetMovieNextInterestingTime)
{
    struct qt_movie *m = movie_arg(c, 0);
    struct interest w = {m, (int16_t)A(c, 1), (int16_t)A(c, 2), A(c, 3)};
    int64_t at = (int32_t)A(c, 4), found = -1, duration = 0, other, start = 0, end = m ? qt_movie_duration(m) : 0;
    int forward = (int32_t)A(c, 5) >= 0, edge = (w.flags & nextTimeEdgeOK) != 0;
    if (m && (at < 0 || at > end)) {
        qt_set_error(invalidTime);
    } else if (m) {
        if (!(w.flags & nextTimeIgnoreActiveSegment) && m->active_start >= 0 && m->active_duration > 0) {
            start = m->active_start;
            if (start + m->active_duration < end) end = start + m->active_duration;
        }
        if (forward) {
            nearest_in_movie(&w, at, 1, edge, 0, &found);
            if (found > end) found = -1;
            if (found >= 0 && found < start) found = start;
            w.flags |= SAMPLE_END;
            if (found >= 0) duration = (nearest_in_movie(&w, found, 1, 0, 0, &other) && other < end ? other : end) - found;
        } else {
            nearest_in_movie(&w, at, 0, edge, 1, &found);
            if (found > end) nearest_in_movie(&w, end, 0, 1, 0, &found);
            if (found < start) found = -1;
            if (found >= 0) duration = found - (nearest_in_movie(&w, found, 0, 0, 0, &other) && other > start ? other : start);
        }
    }
    if (A(c, 6)) gw32(A(c, 6), (uint32_t)found);
    if (A(c, 7)) gw32(A(c, 7), (uint32_t)(found < 0 ? 0 : duration));
}

BRIDGE(b_InsertMediaIntoTrack)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t || !t->media) {
        finish(c, t ? invalidMedia : invalidTrack);
        return;
    }
    int32_t start = (int32_t)A(c, 1), media_time = (int32_t)A(c, 2), duration = (int32_t)A(c, 3),
            rate = (int32_t)A(c, 4);
    if (!rate) rate = 0x10000;
    if (duration < 0 || (media_time < 0 && media_time != -1)) {
        finish(c, invalidDuration);
        return;
    }
    if (media_time >= 0 && media_time + (int64_t)duration > qt_media_display_end(t->media)) {
        finish(c, invalidDuration);
        return;
    }
    struct qt_edit e = {to_movie(duration, t->media->scale, t->movie->scale, rate), media_time, rate};
    if (duration && !e.duration) e.duration = 1;
    finish(c, insert_segment(t, start, e));
}

BRIDGE(b_InsertEmptyTrackSegment)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t) {
        finish(c, invalidTrack);
        return;
    }
    struct qt_edit e = {(int32_t)A(c, 2), -1, 0x10000};
    finish(c, insert_segment(t, (int32_t)A(c, 1), e));
}

BRIDGE(b_InsertEmptyMovieSegment)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) {
        finish(c, invalidMovie);
        return;
    }
    int inside = (int32_t)A(c, 1) < qt_movie_duration(m);
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_edit e = {(int32_t)A(c, 2), -1, 0x10000};
        if ((int32_t)A(c, 1) < qt_track_duration(m->tracks[k])) insert_segment(m->tracks[k], (int32_t)A(c, 1), e);
    }
    finish(c, inside ? noErr : invalidTime);
}

BRIDGE(b_DeleteTrackSegment)
{
    struct qt_track *t = track_arg(c, 0);
    finish(c, t ? delete_segment(t, (int32_t)A(c, 1), (int32_t)A(c, 2)) : invalidTrack);
}

BRIDGE(b_DeleteMovieSegment)
{
    struct qt_movie *m = movie_arg(c, 0);
    int32_t err = m ? noErr : invalidMovie;
    for (int k = 0; m && k < m->ntracks && !err; ++k)
        err = delete_segment(m->tracks[k], (int32_t)A(c, 1), (int32_t)A(c, 2));
    finish(c, err);
}

BRIDGE(b_ScaleTrackSegment)
{
    struct qt_track *t = track_arg(c, 0);
    finish(c, t ? scale_segment(t, (int32_t)A(c, 1), (int32_t)A(c, 2), (int32_t)A(c, 3)) : invalidTrack);
}

BRIDGE(b_ScaleMovieSegment)
{
    struct qt_movie *m = movie_arg(c, 0);
    int32_t err = m ? noErr : invalidMovie;
    for (int k = 0; m && k < m->ntracks && !err; ++k)
        err = scale_segment(m->tracks[k], (int32_t)A(c, 1), (int32_t)A(c, 2), (int32_t)A(c, 3));
    finish(c, err);
}

static int same_dref(const struct qt_dref *a, const struct qt_dref *b)
{
    if (a->has_path && b->has_path) return !strcmp(a->path, b->path);
    return a->type == b->type && a->size == b->size && (!a->size || !memcmp(a->bytes, b->bytes, a->size));
}

static int shareable(const struct qt_dref *d)
{
    return d->type != PointerDataHandlerSubType && (d->type != HandleDataHandlerSubType || !d->owned);
}

static int same_sample(const struct qt_media *a, const struct qt_run *ra, int64_t ia, const struct qt_media *b,
                       const struct qt_run *rb, int64_t ib)
{
    const struct qt_blob *da = &a->descs[ra->desc - 1], *db = &b->descs[rb->desc - 1];
    return ra->offset + ra->size * ia == rb->offset + rb->size * ib && ra->size == rb->size && ra->duration == rb->duration &&
           ra->flags == rb->flags && ra->display_offset == rb->display_offset && ra->each == rb->each &&
           da->size == db->size && da->size >= 16 && !memcmp(da->bytes, db->bytes, 14) &&
           !memcmp(da->bytes + 16, db->bytes + 16, da->size - 16) &&
           same_dref(&a->drefs[ra->dref - 1], &b->drefs[rb->dref - 1]);
}

static int has_samples(const struct qt_media *from, int run, int64_t index, int64_t count, const struct qt_media *to, int to_run,
                       int64_t to_index)
{
    while (count > 0) {
        if (to_run >= to->nruns) return 0;
        const struct qt_run *a = &from->runs[run], *b = &to->runs[to_run];
        if (!same_sample(from, a, index, to, b, to_index)) return 0;
        int64_t step = a->count - index < b->count - to_index ? a->count - index : b->count - to_index;
        count -= step;
        if ((index += step) == a->count) ++run, index = 0;
        if ((to_index += step) == b->count) ++to_run, to_index = 0;
    }
    return 1;
}

static int64_t find_samples(const struct qt_media *from, int run, int64_t index, int64_t count, const struct qt_media *to)
{
    const struct qt_run *a = &from->runs[run];
    if (from->scale != to->scale || !shareable(&from->drefs[a->dref - 1])) return -1;
    int64_t offset = a->offset + a->size * index;
    for (int k = 0; k < to->nruns; ++k) {
        const struct qt_run *b = &to->runs[k];
        if (b->size != a->size || offset < b->offset) continue;
        int64_t at = b->size ? (offset - b->offset) / b->size : 0;
        if (at < b->count && has_samples(from, run, index, count, to, k, at)) return b->start + at * b->duration;
    }
    return -1;
}

static int32_t copy_media_range(struct qt_media *from, int64_t m0, int64_t m1, struct qt_media *to, int64_t *to_time)
{
    int64_t first, last;
    if (!samples_shown_in(from, m0, m1, &first, &last)) return invalidTime;
    if (qt_media_visual(from->type)) first = decode_from(from, first);
    int run;
    int64_t index;
    if (!sample_run(from, first, &run, &index)) return invalidTime;
    const struct qt_run *r0 = &from->runs[run];
    int64_t there = find_samples(from, run, index, last - first + 1, to);
    *to_time = (there >= 0 ? there : to->duration) + m0 - (r0->start + index * r0->duration);
    if (there >= 0) return noErr;
    for (int k = run; k < from->nruns; ++k, index = 0) {
        const struct qt_run *r = &from->runs[k];
        int64_t count = r->count - index;
        if (count > last - (r->first + index) + 1) count = last - (r->first + index) + 1;
        if (count <= 0) break;
        const struct qt_dref *source = &from->drefs[r->dref - 1];
        uint32_t desc_size = from->descs[r->desc - 1].size;
        uint8_t *desc = malloc(desc_size);
        memcpy(desc, from->descs[r->desc - 1].bytes, desc_size);
        struct qt_run copy = *r;
        copy.count = (uint32_t)count;
        copy.offset = r->offset + (int64_t)r->size * index;
        if (!shareable(source)) {
            copy.dref = write_dref(to);
            uint32_t bytes = (uint32_t)(r->size * count);
            uint8_t *buffer = malloc(bytes ? bytes : 1);
            int32_t err = qt_media_read(from, r->dref, copy.offset, buffer, bytes);
            if (!err) err = media_write(to, copy.dref, buffer, bytes, &copy.offset);
            free(buffer);
            if (err) {
                free(desc);
                return err;
            }
        } else {
            int found = 0;
            for (int d = 0; d < to->ndrefs && !found; ++d) {
                if (same_dref(&to->drefs[d], source)) found = d + 1;
            }
            copy.dref = (uint32_t)(found ? found : qt_media_add_dref(to, source->type, source->bytes, source->size));
        }
        int16_t dref_index = (int16_t)copy.dref;
        if (desc_size >= 16) memcpy(desc + 14, &dref_index, 2);
        copy.desc = qt_media_add_desc(to, desc, desc_size);
        free(desc);
        qt_media_append_run(to, &copy);
    }
    return noErr;
}

static struct qt_media *media_like(struct qt_track *t, const struct qt_media *model)
{
    struct qt_media *md = qt_media_new(t, model->type, model->scale);
    md->language = model->language;
    md->quality = model->quality;
    if (t->movie->default_ref.size) {
        md->default_dref =
            qt_media_add_dref(md, t->movie->default_type, t->movie->default_ref.bytes, t->movie->default_ref.size);
        md->drefs[md->default_dref - 1].writable = t->movie->writable;
    }
    return md;
}

static int32_t insert_track_segment(struct qt_track *src, struct qt_track *dst, int64_t in, int64_t duration,
                                    int64_t at)
{
    if (!src->media) return invalidMedia;
    if (!dst->media) media_like(dst, src->media);
    if (dst->media->type != src->media->type) return mediaTypesDontMatch;
    if (in < 0 || duration < 0) return invalidTime;
    if (at < 0) at = qt_track_duration(dst);
    struct qt_edit *pieces = NULL;
    int npieces = 0;
    int64_t position = 0, end = in + duration;
    for (int k = 0; k < src->nedits; ++k) {
        const struct qt_edit *e = &src->edits[k];
        int64_t s = position, f = position + e->duration;
        position = f;
        if (f <= in || s >= end) continue;
        int64_t a = s > in ? s : in, b = f < end ? f : end;
        struct qt_edit piece = {qt_rescale(b - a, src->movie->scale, dst->movie->scale), -1, e->rate};
        if (e->media_time >= 0) {
            int64_t m0 = e->media_time + to_media(a - s, src->media->scale, src->movie->scale, e->rate);
            int64_t m1 = e->media_time + to_media(b - s, src->media->scale, src->movie->scale, e->rate);
            if (src->media == dst->media) {
                piece.media_time = (int32_t)m0;
            } else {
                int64_t to_time = 0;
                int32_t err = copy_media_range(src->media, m0, m1 > m0 ? m1 : m0 + 1, dst->media, &to_time);
                if (err) {
                    free(pieces);
                    return err;
                }
                piece.media_time = (int32_t)to_time;
            }
        } else {
            piece.rate = 0x10000;
        }
        pieces = realloc(pieces, (size_t)(npieces + 1) * sizeof(*pieces));
        pieces[npieces++] = piece;
    }
    for (int k = npieces - 1; k >= 0; --k) insert_segment(dst, at, pieces[k]);
    free(pieces);
    return noErr;
}

BRIDGE(b_InsertTrackSegment)
{
    struct qt_track *src = qt_track_of(A(c, 0)), *dst = qt_track_of(A(c, 1));
    finish(c, src && dst ? insert_track_segment(src, dst, (int32_t)A(c, 2), (int32_t)A(c, 3), (int32_t)A(c, 4))
                         : invalidTrack);
}

static void copy_track_settings(const struct qt_track *src, struct qt_track *dst)
{
    dst->width = src->width;
    dst->height = src->height;
    memcpy(dst->matrix, src->matrix, sizeof(dst->matrix));
    dst->layer = src->layer;
    dst->alternate = src->alternate;
    dst->volume = src->volume;
    dst->enabled = src->enabled;
    if (dst->clip) qt_dispose_region(dst->clip);
    dst->clip = copy_region(src->clip);
    if (src->media && dst->media) {
        dst->media->language = src->media->language;
        dst->media->quality = src->media->quality;
        dst->media->balance = src->media->balance;
        dst->media->graphics_mode = src->media->graphics_mode;
        memcpy(dst->media->op_color, src->media->op_color, sizeof(dst->media->op_color));
    }
}

static struct qt_track *add_empty_track(struct qt_track *src, struct qt_movie *dst, uint32_t dataref, uint32_t type)
{
    struct qt_track *t = qt_track_new(dst, 0);
    if (src->media) {
        struct qt_media *md = qt_media_new(t, src->media->type, src->media->scale);
        attach_dref(md, dataref, type);
    }
    copy_track_settings(src, t);
    return t;
}

static int32_t insert_movie_segment(struct qt_movie *src, struct qt_movie *dst, int64_t in, int64_t duration,
                                    int64_t at)
{
    if (at < 0) at = qt_movie_duration(dst);
    int64_t inserted = qt_rescale(duration, src->scale, dst->scale);
    int *used = calloc((size_t)dst->ntracks + 1, sizeof(int));
    int original = dst->ntracks;
    for (int k = 0; k < src->ntracks; ++k) {
        struct qt_track *s = src->tracks[k], *d = NULL;
        for (int j = 0; j < original && !d; ++j) {
            struct qt_track *candidate = dst->tracks[j];
            if (!used[j] && candidate->media && s->media && candidate->media->type == s->media->type) {
                d = candidate;
                used[j] = 1;
            }
        }
        if (!d) {
            d = add_empty_track(s, dst, 0, 0);
            if (at > 0) {
                struct qt_edit gap = {at, -1, 0x10000};
                insert_segment(d, 0, gap);
            }
        }
        int32_t err = insert_track_segment(s, d, in, duration, at);
        if (err) {
            free(used);
            return err;
        }
    }
    for (int j = 0; j < original; ++j) {
        if (used[j] || at >= qt_track_duration(dst->tracks[j])) continue;
        struct qt_edit gap = {inserted, -1, 0x10000};
        insert_segment(dst->tracks[j], at, gap);
    }
    free(used);
    qt_movie_touch(dst);
    return noErr;
}

BRIDGE(b_InsertMovieSegment)
{
    struct qt_movie *src = qt_movie_of(A(c, 0)), *dst = qt_movie_of(A(c, 1));
    finish(c, src && dst ? insert_movie_segment(src, dst, (int32_t)A(c, 2), (int32_t)A(c, 3), (int32_t)A(c, 4))
                         : invalidMovie);
}

static void copy_movie_settings(const struct qt_movie *src, struct qt_movie *dst)
{
    dst->preferred_rate = src->preferred_rate;
    dst->preferred_volume = src->preferred_volume;
    memcpy(dst->matrix, src->matrix, sizeof(dst->matrix));
    if (dst->clip) qt_dispose_region(dst->clip);
    dst->clip = copy_region(src->clip);
    qt_userdata_copy(src->userdata, dst->userdata, QT_FOURCC('r', 'p', 'l', 'c'));
    if (dst->color_table) s32_handle_dispose(dst->color_table);
    dst->color_table = src->color_table ? qt_handle_from(qt_handle_data(src->color_table), s32_handle_size(src->color_table)) : 0;
}

static struct qt_movie *copy_selection(struct qt_movie *m, int64_t start, int64_t duration)
{
    struct qt_movie *copy = qt_movie_new(0);
    copy->scale = m->scale;
    qt_timebase_set_bounds(copy->timebase, 0, 0, m->scale);
    copy_movie_settings(m, copy);
    if (m->default_ref.size)
        qt_movie_set_default_ref(copy, m->default_type, m->default_ref.bytes, m->default_ref.size, m->writable);
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_track *s = m->tracks[k];
        struct qt_track *d = add_empty_track(s, copy, 0, 0);
        if (s->media) {
            for (int j = 0; j < s->media->ndrefs; ++j) {
                if (s->media->drefs[j].has_path)
                    qt_media_add_dref(d->media, s->media->drefs[j].type, s->media->drefs[j].bytes,
                                      s->media->drefs[j].size);
            }
        }
        insert_track_segment(s, d, start, duration, 0);
        qt_userdata_copy(s->userdata, d->userdata, QT_FOURCC('r', 'p', 'l', 'c'));
    }
    qt_movie_touch(copy);
    qt_movie_mark_saved(copy);
    return copy;
}

struct qt_movie *qt_movie_copy(struct qt_movie *m)
{
    struct qt_movie *copy = copy_selection(m, 0, qt_movie_duration(m));
    copy->active = m->active;
    copy->selection_time = m->selection_time;
    copy->selection_duration = m->selection_duration;
    copy->poster = m->poster;
    copy->preview_time = m->preview_time;
    copy->preview_duration = m->preview_duration;
    return copy;
}

BRIDGE(b_CopyMovieSelection)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) {
        R32(c, 0);
        return;
    }
    int64_t duration = m->selection_duration ? m->selection_duration : 0;
    struct qt_movie *copy = copy_selection(m, m->selection_time, duration);
    ok();
    R32(c, copy->handle);
}

static void clear_selection(struct qt_movie *m)
{
    int64_t start = m->selection_time, length = m->selection_duration, now = qt_timebase_value(m->timebase, m->scale);
    for (int k = m->ntracks - 1; k >= 0; --k) {
        struct qt_track *t = m->tracks[k];
        int had = t->nedits;
        delete_segment(t, start, length);
        if (had && !t->nedits) dispose_track(t);
    }
    m->selection_duration = 0;
    if (length > 0 && now > start) qt_timebase_set_value(m->timebase, now >= start + length ? now - length : start, m->scale);
    qt_movie_touch(m);
}

BRIDGE(b_CutMovieSelection)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) {
        R32(c, 0);
        return;
    }
    struct qt_movie *copy = copy_selection(m, m->selection_time, m->selection_duration);
    clear_selection(m);
    ok();
    R32(c, copy->handle);
}

BRIDGE(b_ClearMovieSelection)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (m) clear_selection(m);
}

BRIDGE(b_PasteMovieSelection)
{
    struct qt_movie *m = qt_movie_of(A(c, 0)), *src = qt_movie_of(A(c, 1));
    if (!m || !src) {
        qt_set_error(invalidMovie);
        return;
    }
    int64_t now = qt_timebase_value(m->timebase, m->scale);
    for (int k = 0; k < m->ntracks; ++k) delete_segment(m->tracks[k], m->selection_time, m->selection_duration);
    int64_t duration = qt_movie_duration(src);
    int32_t err = insert_movie_segment(src, m, 0, duration, m->selection_time);
    if (m->selection_duration > 0 && qt_timebase_value(m->timebase, m->scale) < now) qt_timebase_set_value(m->timebase, now, m->scale);
    m->selection_duration = (int32_t)qt_rescale(duration, src->scale, m->scale);
    qt_set_error(err);
}

BRIDGE(b_AddMovieSelection)
{
    struct qt_movie *m = qt_movie_of(A(c, 0)), *src = qt_movie_of(A(c, 1));
    if (!m || !src) {
        qt_set_error(invalidMovie);
        return;
    }
    int64_t duration = qt_movie_duration(src);
    for (int k = 0; k < src->ntracks; ++k) {
        struct qt_track *d = add_empty_track(src->tracks[k], m, 0, 0);
        insert_track_segment(src->tracks[k], d, 0, duration, m->selection_time);
        if (m->selection_duration > 0)
            scale_segment(d, m->selection_time, qt_rescale(duration, src->scale, m->scale), m->selection_duration);
    }
    qt_movie_touch(m);
    ok();
}

BRIDGE(b_AddEmptyTrackToMovie)
{
    struct qt_track *src = qt_track_of(A(c, 0));
    struct qt_movie *dst = qt_movie_of(A(c, 1));
    if (!src || !dst) {
        if (A(c, 4)) gw32(A(c, 4), 0);
        finish(c, src ? invalidMovie : invalidTrack);
        return;
    }
    struct qt_track *t = add_empty_track(src, dst, A(c, 2), A(c, 3));
    qt_movie_touch(dst);
    if (A(c, 4)) gw32(A(c, 4), t->handle);
    finish(c, noErr);
}

BRIDGE(b_AddClonedTrackToMovie)
{
    struct qt_track *src = qt_track_of(A(c, 0));
    struct qt_movie *dst = qt_movie_of(A(c, 1));
    if (!src || !dst || !src->media) {
        if (A(c, 3)) gw32(A(c, 3), 0);
        finish(c, !src ? invalidTrack : !dst ? invalidMovie : invalidMedia);
        return;
    }
    if (dst != src->movie) {
        if (A(c, 3)) gw32(A(c, 3), 0);
        finish(c, invalidMovie);
        return;
    }
    struct qt_track *t = qt_track_new(dst, 0);
    struct qt_media *md = qt_media_new(t, src->media->type, src->media->scale);
    copy_track_settings(src, t);
    t->layer = 0;
    md->language = src->media->language;
    md->quality = src->media->quality;
    md->balance = src->media->balance;
    if (src->media->nruns) {
        int64_t to_time = 0;
        int64_t end = qt_media_display_end(src->media);
        copy_media_range(src->media, 0, end > src->media->duration ? end : src->media->duration, md, &to_time);
    }
    if (!(A(c, 2) & kQTCloneDontCopyEdits)) {
        int32_t scale = src->movie->scale;
        for (int k = 0; k < src->nedits; ++k) {
            struct qt_edit e = src->edits[k];
            e.duration = qt_rescale(e.duration, scale, dst->scale);
            insert_edit(t, t->nedits, e);
        }
    }
    qt_movie_touch(dst);
    if (A(c, 3)) gw32(A(c, 3), t->handle);
    finish(c, noErr);
}

BRIDGE(b_CopyTrackSettings)
{
    struct qt_track *src = qt_track_of(A(c, 0)), *dst = qt_track_of(A(c, 1));
    if (src && dst) {
        int32_t width = dst->width, height = dst->height;
        int16_t layer = dst->layer;
        copy_track_settings(src, dst);
        dst->width = width;
        dst->height = height;
        dst->layer = layer;
        dst->usage = src->usage;
        qt_userdata_copy(src->userdata, dst->userdata, QT_FOURCC('r', 'p', 'l', 'c'));
        qt_movie_touch(dst->movie);
    }
    finish(c, src && dst ? noErr : invalidTrack);
}

BRIDGE(b_CopyMovieSettings)
{
    struct qt_movie *src = qt_movie_of(A(c, 0)), *dst = qt_movie_of(A(c, 1));
    if (src && dst) copy_movie_settings(src, dst);
    finish(c, src && dst ? noErr : invalidMovie);
}

BRIDGE(b_GetTrackEditRate)
{
    struct qt_track *t = track_arg(c, 0);
    int edit = -1;
    if (t) track_to_media(t, (int32_t)A(c, 1), &edit, NULL);
    if (t && edit < 0) {
        int64_t position = 0;
        for (int k = 0; k < t->nedits; ++k) {
            if ((int32_t)A(c, 1) >= position && (int32_t)A(c, 1) < position + t->edits[k].duration) edit = k;
            position += t->edits[k].duration;
        }
    }
    if (t && edit < 0) qt_set_error(invalidTime);
    R32(c, t && edit >= 0 ? (uint32_t)t->edits[edit].rate : 0);
}

BRIDGE(b_GetTrackEditRate64)
{
    struct qt_track *t = track_arg(c, 0);
    int edit = -1;
    int64_t at = AQ(c, 1), position = 0;
    for (int k = 0; t && k < t->nedits; ++k) {
        if (at >= position && at < position + t->edits[k].duration) edit = k;
        position += t->edits[k].duration;
    }
    R32(c, t && edit >= 0 ? (uint32_t)t->edits[edit].rate : 0);
}

BRIDGE(b_TrackTimeToMediaTime)
{
    struct qt_track *t = track_arg(c, 1);
    R32(c, t ? (uint32_t)track_to_media(t, (int32_t)A(c, 0), NULL, NULL) : (uint32_t)-1);
}

BRIDGE(b_TrackTimeToMediaDisplayTime)
{
    struct qt_track *t = track_arg(c, 2);
    R64(c, t ? (uint64_t)track_to_media(t, AQ(c, 0), NULL, NULL) : (uint64_t)-1);
}

BRIDGE(b_GetTrackOffset)
{
    struct qt_track *t = track_arg(c, 0);
    R32(c, t && t->nedits && t->edits[0].media_time < 0 ? (uint32_t)t->edits[0].duration : 0);
}

BRIDGE(b_SetTrackOffset)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t) return;
    if (t->nedits && t->edits[0].media_time < 0) {
        memmove(t->edits, t->edits + 1, (size_t)(t->nedits - 1) * sizeof(*t->edits));
        --t->nedits;
    }
    int32_t offset = (int32_t)A(c, 1);
    if (offset > 0) {
        struct qt_edit gap = {offset, -1, 0x10000};
        insert_edit(t, 0, gap);
    }
    qt_movie_touch(t->movie);
}

static struct qt_tref *find_tref(struct qt_track *t, uint32_t type, int create)
{
    for (int k = 0; k < t->ntrefs; ++k) {
        if (t->trefs[k].type == type) return &t->trefs[k];
    }
    if (!create) return NULL;
    t->trefs = realloc(t->trefs, (size_t)(t->ntrefs + 1) * sizeof(*t->trefs));
    struct qt_tref *r = &t->trefs[t->ntrefs++];
    r->type = type;
    r->ids = NULL;
    r->count = 0;
    return r;
}

BRIDGE(b_AddTrackReference)
{
    struct qt_track *t = qt_track_of(A(c, 0)), *ref = qt_track_of(A(c, 1));
    if (!t || !ref || ref->movie != t->movie) {
        if (A(c, 3)) gw32(A(c, 3), 0);
        finish(c, invalidTrack);
        return;
    }
    struct qt_tref *r = find_tref(t, A(c, 2), 1);
    for (int k = 0; k < r->count; ++k) {
        if (r->ids[k] == ref->id) {
            if (A(c, 3)) gw32(A(c, 3), (uint32_t)k + 1);
            finish(c, noErr);
            return;
        }
    }
    r->ids = realloc(r->ids, (size_t)(r->count + 1) * sizeof(*r->ids));
    r->ids[r->count++] = ref->id;
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)r->count);
    qt_movie_touch(t->movie);
    finish(c, noErr);
}

BRIDGE(b_SetTrackReference)
{
    struct qt_track *t = qt_track_of(A(c, 0)), *ref = qt_track_of(A(c, 1));
    int32_t index = (int32_t)A(c, 3);
    if (!t || index < 1) {
        finish(c, !t ? invalidTrack : badEditIndex);
        return;
    }
    struct qt_tref *r = find_tref(t, A(c, 2), 1);
    if (index > r->count) {
        r->ids = realloc(r->ids, (size_t)index * sizeof(*r->ids));
        while (r->count < index) r->ids[r->count++] = 0;
    }
    r->ids[index - 1] = ref ? ref->id : 0;
    qt_movie_touch(t->movie);
    finish(c, noErr);
}

BRIDGE(b_DeleteTrackReference)
{
    struct qt_track *t = qt_track_of(A(c, 0));
    int32_t index = (int32_t)A(c, 2);
    struct qt_tref *r = t ? find_tref(t, A(c, 1), 0) : NULL;
    if (!t || !r || index < 1 || index > r->count) {
        finish(c, !t ? invalidTrack : badEditIndex);
        return;
    }
    r->ids[index - 1] = 0;
    while (r->count && !r->ids[r->count - 1]) --r->count;
    qt_movie_touch(t->movie);
    finish(c, noErr);
}

BRIDGE(b_GetTrackReference)
{
    struct qt_track *t = track_arg(c, 0);
    int32_t index = (int32_t)A(c, 2);
    struct qt_tref *r = t ? find_tref(t, A(c, 1), 0) : NULL;
    if (!r || index < 1 || index > r->count || !r->ids[index - 1]) {
        R32(c, 0);
        return;
    }
    for (int k = 0; k < t->movie->ntracks; ++k) {
        if (t->movie->tracks[k]->id == r->ids[index - 1]) {
            R32(c, t->movie->tracks[k]->handle);
            return;
        }
    }
    R32(c, 0);
}

BRIDGE(b_GetTrackReferenceCount)
{
    struct qt_track *t = track_arg(c, 0);
    struct qt_tref *r = t ? find_tref(t, A(c, 1), 0) : NULL;
    R32(c, r ? (uint32_t)r->count : 0);
}

BRIDGE(b_GetNextTrackReferenceType)
{
    struct qt_track *t = track_arg(c, 0);
    uint32_t current = A(c, 1);
    int passed = !current;
    for (int k = 0; t && k < t->ntrefs; ++k) {
        if (!t->trefs[k].count) continue;
        if (passed) {
            R32(c, t->trefs[k].type);
            return;
        }
        if (t->trefs[k].type == current) passed = 1;
    }
    R32(c, 0);
}

BRIDGE(b_GetMovieBox)
{
    struct qt_movie *m = movie_arg(c, 0);
    int16_t r[4] = {0, 0, 0, 0};
    if (m) movie_box(m, r);
    if (A(c, 1)) write_rect(A(c, 1), r);
}

BRIDGE(b_SetMovieBox)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m || !A(c, 1)) return;
    int32_t natural[4], box[4];
    qt_movie_natural_bounds(m, natural);
    box[0] = (int16_t)gr16(A(c, 1) + 2) * 65536;
    box[1] = (int16_t)gr16(A(c, 1)) * 65536;
    box[2] = (int16_t)gr16(A(c, 1) + 6) * 65536;
    box[3] = (int16_t)gr16(A(c, 1) + 4) * 65536;
    if (natural[2] <= natural[0] || natural[3] <= natural[1]) {
        qt_matrix_identity(m->matrix);
        m->matrix[6] = box[0];
        m->matrix[7] = box[1];
    } else {
        qt_matrix_rect(m->matrix, natural, box);
    }
}

BRIDGE(b_GetMovieNaturalBoundsRect)
{
    struct qt_movie *m = movie_arg(c, 0);
    int32_t n[4] = {0, 0, 0, 0};
    if (m) qt_movie_natural_bounds(m, n);
    int16_t r[4] = {(int16_t)((n[1] + 0x8000) >> 16), (int16_t)((n[0] + 0x8000) >> 16),
                    (int16_t)((n[3] + 0x8000) >> 16), (int16_t)((n[2] + 0x8000) >> 16)};
    if (A(c, 1)) write_rect(A(c, 1), r);
}

static void matrix_out(const int32_t m[9], uint32_t address)
{
    if (address) memcpy(g2h(address), m, 36);
}

static void matrix_in(int32_t m[9], uint32_t address)
{
    if (address) memcpy(m, g2h(address), 36);
    else qt_matrix_identity(m);
}

BRIDGE(b_GetMovieMatrix)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (m) matrix_out(m->matrix, A(c, 1));
}

static int replace_matrix(int32_t matrix[9], uint32_t from)
{
    int32_t before[9];
    memcpy(before, matrix, sizeof(before));
    matrix_in(matrix, from);
    return memcmp(before, matrix, sizeof(before)) != 0;
}

BRIDGE(b_SetMovieMatrix)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    if (replace_matrix(m->matrix, A(c, 1))) qt_movie_touch(m);
}

BRIDGE(b_GetTrackMatrix)
{
    struct qt_track *t = track_arg(c, 0);
    if (t) matrix_out(t->matrix, A(c, 1));
}

BRIDGE(b_SetTrackMatrix)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t) return;
    if (replace_matrix(t->matrix, A(c, 1))) qt_movie_touch(t->movie);
}

BRIDGE(b_GetTrackDisplayMatrix)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t) {
        finish(c, invalidTrack);
        return;
    }
    matrix_out(t->matrix, A(c, 1));
    if (A(c, 1)) {
        uint32_t concat = bridge_lookup("_ConcatMatrix");
        uint32_t movie = gmalloc(36);
        memcpy(g2h(movie), t->movie->matrix, 36);
        uint32_t args[2] = {movie, A(c, 1)};
        if (concat) cpu_call(concat, args, 2);
        gfree(movie);
    }
    finish(c, noErr);
}

void qt_track_size(const struct qt_track *t, int32_t *width, int32_t *height)
{
    *width = t->width;
    *height = t->height;
    uint32_t mode = t->movie ? t->movie->aperture_mode : 0;
    if (!t->has_aperture || !mode || mode == kQTApertureMode_Classic) return;
    const int32_t *d = mode == kQTApertureMode_CleanAperture        ? t->clean
                       : mode == kQTApertureMode_ProductionAperture ? t->production
                       : mode == kQTApertureMode_EncodedPixels      ? t->encoded
                                                                    : NULL;
    if (!d) return;
    *width = d[0];
    *height = d[1];
}

BRIDGE(b_GetTrackDimensions)
{
    struct qt_track *t = track_arg(c, 0);
    int32_t w = 0, h = 0;
    if (t) qt_track_size(t, &w, &h);
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)w);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)h);
}

BRIDGE(b_SetTrackDimensions)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t) return;
    t->width = (int32_t)A(c, 1);
    t->height = (int32_t)A(c, 2);
    if (t->movie) t->movie->aperture_mode = kQTApertureMode_Classic;
    qt_movie_touch(t->movie);
}

BRIDGE(b_GetTrackLayer)
{
    struct qt_track *t = track_arg(c, 0);
    R32(c, t ? (uint32_t)(int32_t)t->layer : 0);
}

BRIDGE(b_SetTrackLayer)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t || t->layer == (int16_t)A(c, 1)) return;
    t->layer = (int16_t)A(c, 1);
    qt_movie_touch(t->movie);
}

static uint32_t *movie_region_slot(struct qt_movie *m, int display) { return display ? &m->display_clip : &m->clip; }

static void get_clip(struct gcall *c, uint32_t rgn) { R32(c, copy_region(rgn)); }

static void set_clip(uint32_t *slot, uint32_t rgn)
{
    if (*slot) qt_dispose_region(*slot);
    *slot = copy_region(rgn);
}

BRIDGE(b_GetMovieClipRgn)
{
    struct qt_movie *m = movie_arg(c, 0);
    get_clip(c, m ? m->clip : 0);
}

BRIDGE(b_SetMovieClipRgn)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    if (m->clip || A(c, 1)) qt_movie_touch(m);
    set_clip(movie_region_slot(m, 0), A(c, 1));
    m->invalid = 1;
}

BRIDGE(b_GetMovieDisplayClipRgn)
{
    struct qt_movie *m = movie_arg(c, 0);
    get_clip(c, m ? m->display_clip : 0);
}

BRIDGE(b_SetMovieDisplayClipRgn)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    set_clip(movie_region_slot(m, 1), A(c, 1));
    m->invalid = 1;
}

BRIDGE(b_GetTrackClipRgn)
{
    struct qt_track *t = track_arg(c, 0);
    get_clip(c, t ? t->clip : 0);
}

BRIDGE(b_SetTrackClipRgn)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t) return;
    set_clip(&t->clip, A(c, 1));
    t->movie->invalid = 1;
    qt_movie_touch(t->movie);
}

static uint32_t shape_region(struct qrgn *shape)
{
    uint32_t rgn = qt_new_region();
    qd_rgn_write(rgn, shape);
    qrgn_free(shape);
    return rgn;
}

static int64_t movie_now(const struct qt_movie *m) { return qt_timebase_value(m->timebase, m->scale); }

static int track_now(const struct qt_track *t) { return qt_track_current(t, movie_now(t->movie)); }

BRIDGE(b_GetMovieBoundsRgn)
{
    struct qt_movie *m = movie_arg(c, 0);
    struct qrgn shape;
    qrgn_init(&shape);
    if (m) qt_movie_shape(m, &shape);
    R32(c, m ? shape_region(&shape) : 0);
}

BRIDGE(b_GetTrackBoundsRgn)
{
    struct qt_track *t = track_arg(c, 0);
    struct qrgn shape;
    qrgn_init(&shape);
    if (t && track_now(t)) qt_track_shape(t, &shape);
    R32(c, t ? shape_region(&shape) : 0);
}

BRIDGE(b_GetTrackMovieBoundsRgn)
{
    struct qt_track *t = track_arg(c, 0);
    struct qrgn shape;
    qrgn_init(&shape);
    if (t && track_now(t)) qt_track_movie_shape(t, &shape);
    R32(c, t ? shape_region(&shape) : 0);
}

BRIDGE(b_GetTrackDisplayBoundsRgn)
{
    struct qt_track *t = track_arg(c, 0);
    struct qrgn shape;
    qrgn_init(&shape);
    if (t && track_now(t)) qt_track_screen_shape(t, movie_now(t->movie), 1, &shape);
    R32(c, t && t->enabled ? shape_region(&shape) : 0);
}

BRIDGE(b_GetMovieDisplayBoundsRgn)
{
    struct qt_movie *m = movie_arg(c, 0);
    struct qrgn shape;
    qrgn_init(&shape);
    if (m) qt_movie_screen_shape(m, movie_now(m), &shape);
    R32(c, m ? shape_region(&shape) : 0);
}

BRIDGE(b_GetMovieSegmentDisplayBoundsRgn)
{
    struct qt_movie *m = movie_arg(c, 0);
    struct qrgn shape, one;
    qrgn_init(&shape);
    qrgn_init(&one);
    for (int k = 0; m && k < m->ntracks; ++k) {
        if (!qt_track_in_segment(m->tracks[k], (int32_t)A(c, 1), (int32_t)A(c, 2))) continue;
        qt_track_screen_shape(m->tracks[k], 0, 0, &one);
        qrgn_op(&shape, &one, RGN_UNION, &shape);
    }
    qrgn_free(&one);
    R32(c, m ? shape_region(&shape) : 0);
}

BRIDGE(b_GetTrackSegmentDisplayBoundsRgn)
{
    struct qt_track *t = track_arg(c, 0);
    struct qrgn shape;
    qrgn_init(&shape);
    if (t && qt_track_in_segment(t, (int32_t)A(c, 1), (int32_t)A(c, 2))) qt_track_screen_shape(t, 0, 0, &shape);
    R32(c, t ? shape_region(&shape) : 0);
}

static int shape_hit(struct qrgn *shape, const struct qt_movie *m, uint32_t point)
{
    int16_t v = (int16_t)(point & 0xffff), h = (int16_t)(point >> 16);
    int hit = qrgn_contains(shape, v, h) && (!m->display_clip || qt_region_contains(m->display_clip, v, h));
    qrgn_free(shape);
    return hit;
}

BRIDGE(b_PtInMovie)
{
    struct qt_movie *m = movie_arg(c, 0);
    struct qrgn shape;
    qrgn_init(&shape);
    if (m) qt_movie_screen_shape(m, movie_now(m), &shape);
    R32(c, m && shape_hit(&shape, m, A(c, 1)));
}

BRIDGE(b_PtInTrack)
{
    struct qt_track *t = track_arg(c, 0);
    struct qrgn shape;
    qrgn_init(&shape);
    if (t && track_now(t)) qt_track_screen_shape(t, movie_now(t->movie), 1, &shape);
    R32(c, t && shape_hit(&shape, t->movie, A(c, 1)));
}

#define MOVIE_FIELD_GET(name, field)                                                                                   \
    BRIDGE(name)                                                                                                       \
    {                                                                                                                  \
        struct qt_movie *m = movie_arg(c, 0);                                                                          \
        R32(c, m ? (uint32_t)(int32_t)m->field : 0);                                                                   \
    }
#define MOVIE_FIELD_SET(name, field, type)                                                                             \
    BRIDGE(name)                                                                                                       \
    {                                                                                                                  \
        struct qt_movie *m = movie_arg(c, 0);                                                                          \
        if (m && m->field != (type)A(c, 1)) {                                                                          \
            m->field = (type)A(c, 1);                                                                                  \
            m->changed = 1;                                                                                            \
        }                                                                                                              \
    }
#define TRACK_FIELD_GET(name, field)                                                                                   \
    BRIDGE(name)                                                                                                       \
    {                                                                                                                  \
        struct qt_track *t = track_arg(c, 0);                                                                          \
        R32(c, t ? (uint32_t)(int32_t)t->field : 0);                                                                   \
    }
#define TRACK_FIELD_SET(name, field, type)                                                                             \
    BRIDGE(name)                                                                                                       \
    {                                                                                                                  \
        struct qt_track *t = track_arg(c, 0);                                                                          \
        if (t && t->field != (type)A(c, 1)) {                                                                          \
            t->field = (type)A(c, 1);                                                                                  \
            qt_movie_touch(t->movie);                                                                                  \
        }                                                                                                              \
    }

MOVIE_FIELD_GET(b_GetMoviePreferredRate, preferred_rate)
MOVIE_FIELD_SET(b_SetMoviePreferredRate, preferred_rate, int32_t)
MOVIE_FIELD_GET(b_GetMoviePreferredVolume, preferred_volume)
MOVIE_FIELD_SET(b_SetMoviePreferredVolume, preferred_volume, int16_t)
MOVIE_FIELD_GET(b_GetMoviePosterTime, poster)
MOVIE_FIELD_SET(b_SetMoviePosterTime, poster, int32_t)
MOVIE_FIELD_GET(b_GetMovieCreationTime, created)
MOVIE_FIELD_GET(b_GetMovieModificationTime, modified)
TRACK_FIELD_GET(b_GetTrackVolume, volume)
TRACK_FIELD_SET(b_SetTrackVolume, volume, int16_t)
TRACK_FIELD_GET(b_GetTrackEnabled, enabled)
TRACK_FIELD_SET(b_SetTrackEnabled, enabled, uint8_t)
TRACK_FIELD_GET(b_GetTrackUsage, usage)
TRACK_FIELD_SET(b_SetTrackUsage, usage, uint32_t)
TRACK_FIELD_GET(b_GetTrackCreationTime, created)
TRACK_FIELD_GET(b_GetTrackModificationTime, modified)

int16_t qt_movie_volume(const struct qt_movie *m)
{
    int volume = (int)(m->gain * 256);
    if (volume > INT16_MAX) volume = INT16_MAX;
    return (int16_t)(m->mute ? -volume : volume);
}

void qt_movie_set_volume(struct qt_movie *m, int16_t volume)
{
    m->gain = (float)abs(volume) / 256;
    m->mute = volume < 0;
}

static float clamped_gain(float gain) { return gain > 0 ? fminf(gain, 128) : 0; }

void qt_movie_set_gain(struct qt_movie *m, float gain) { m->gain = clamped_gain(gain); }

static void set_track_gain(struct qt_track *t, float gain)
{
    t->gain = clamped_gain(gain);
    t->has_gain = 1;
}

float qt_track_gain(const struct qt_track *t)
{
    return t->has_gain ? t->gain : t->volume > 0 ? t->volume / 256.0f : 0;
}

BRIDGE(b_SetMovieVolume)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (m) qt_movie_set_volume(m, (int16_t)A(c, 1));
}

BRIDGE(b_GetMovieVolume)
{
    struct qt_movie *m = movie_arg(c, 0);
    R32(c, m ? (uint32_t)(int32_t)qt_movie_volume(m) : 0);
}

BRIDGE(b_GetMovieActive)
{
    struct qt_movie *m = movie_arg(c, 0);
    R32(c, m ? (uint32_t)m->active : 0);
}

BRIDGE(b_SetMovieActive)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    m->active = (uint8_t)A(c, 1) != 0;
    qt_playback_changed(m);
    qt_task_sooner();
}

BRIDGE(b_HasMovieChanged)
{
    struct qt_movie *m = movie_arg(c, 0);
    R32(c, m && qt_movie_is_changed(m));
}

BRIDGE(b_ClearMovieChanged)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (m) qt_movie_mark_saved(m);
}

BRIDGE(b_GetMovieSelection)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), m ? (uint32_t)m->selection_time : 0);
    if (A(c, 2)) gw32(A(c, 2), m ? (uint32_t)m->selection_duration : 0);
}

BRIDGE(b_SetMovieSelection)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    m->selection_time = (int32_t)A(c, 1);
    m->selection_duration = (int32_t)A(c, 2);
}

BRIDGE(b_GetMoviePreviewTime)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), m ? (uint32_t)m->preview_time : 0);
    if (A(c, 2)) gw32(A(c, 2), m ? (uint32_t)m->preview_duration : 0);
}

BRIDGE(b_SetMoviePreviewTime)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    m->preview_time = (int32_t)A(c, 1);
    m->preview_duration = (int32_t)A(c, 2);
    m->changed = 1;
}

BRIDGE(b_GetMovieActiveSegment)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), m ? (uint32_t)m->active_start : (uint32_t)-1);
    if (A(c, 2)) gw32(A(c, 2), m ? (uint32_t)m->active_duration : (uint32_t)-1);
}

BRIDGE(b_SetMovieActiveSegment)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    qt_movie_set_active_segment(m, (int32_t)A(c, 1), (int32_t)A(c, 2));
    qt_playback_changed(m);
}

BRIDGE(b_GetMovieUserData)
{
    struct qt_movie *m = movie_arg(c, 0);
    R32(c, m ? m->userdata : 0);
}

BRIDGE(b_GetTrackUserData)
{
    struct qt_track *t = track_arg(c, 0);
    R32(c, t ? t->userdata : 0);
}

BRIDGE(b_GetMediaUserData)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md ? md->userdata : 0);
}

BRIDGE(b_CopyMovieUserData)
{
    struct qt_movie *a = qt_movie_of(A(c, 0)), *b = qt_movie_of(A(c, 1));
    finish(c, a && b ? qt_userdata_copy(a->userdata, b->userdata, A(c, 2)) : invalidMovie);
}

BRIDGE(b_CopyTrackUserData)
{
    struct qt_track *a = qt_track_of(A(c, 0)), *b = qt_track_of(A(c, 1));
    finish(c, a && b ? qt_userdata_copy(a->userdata, b->userdata, A(c, 2)) : invalidTrack);
}

BRIDGE(b_CopyMediaUserData)
{
    struct qt_media *a = qt_media_of(A(c, 0)), *b = qt_media_of(A(c, 1));
    finish(c, a && b ? qt_userdata_copy(a->userdata, b->userdata, A(c, 2)) : invalidMedia);
}

BRIDGE(b_GetMovieStatus)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), 0);
    R32(c, m ? noErr : (uint32_t)invalidMovie);
}

BRIDGE(b_GetTrackStatus) { R32(c, track_arg(c, 0) ? noErr : (uint32_t)invalidTrack); }

BRIDGE(b_GetMovieLoadState) { R32(c, movie_arg(c, 0) ? kMovieLoadStateComplete : (uint32_t)-1); }

BRIDGE(b_SetTrackLoadSettings)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t) return;
    t->preload_time = (int32_t)A(c, 1);
    t->preload_duration = (int32_t)A(c, 2);
    t->preload_flags = (int32_t)A(c, 3);
    t->default_hints = (int32_t)A(c, 4);
}

BRIDGE(b_GetTrackLoadSettings)
{
    struct qt_track *t = track_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), t ? (uint32_t)t->preload_time : 0);
    if (A(c, 2)) gw32(A(c, 2), t ? (uint32_t)t->preload_duration : 0);
    if (A(c, 3)) gw32(A(c, 3), t ? (uint32_t)t->preload_flags : 0);
    if (A(c, 4)) gw32(A(c, 4), t ? (uint32_t)t->default_hints : 0);
}

BRIDGE(b_SetMoviePlayHints)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    m->play_hints = (m->play_hints & ~A(c, 2)) | (A(c, 1) & A(c, 2));
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_media *md = m->tracks[k]->media;
        if (md) md->play_hints = (md->play_hints & ~A(c, 2)) | (A(c, 1) & A(c, 2));
    }
}

BRIDGE(b_SetMediaPlayHints)
{
    struct qt_media *md = media_arg(c, 0);
    if (md) md->play_hints = (md->play_hints & ~A(c, 2)) | (A(c, 1) & A(c, 2));
}

BRIDGE(b_GetMediaPlayHints)
{
    struct qt_media *md = media_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), md ? md->play_hints : 0);
}

enum { DEFAULT_CHUNK = 32768 };

BRIDGE(b_SetMediaPreferredChunkSize)
{
    struct qt_media *md = media_arg(c, 0);
    if (md) md->chunk_size = A(c, 1) ? (int32_t)A(c, 1) : DEFAULT_CHUNK;
    finish(c, md ? noErr : invalidMedia);
}

BRIDGE(b_GetMediaPreferredChunkSize)
{
    struct qt_media *md = media_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), !md ? 0 : md->chunk_size ? (uint32_t)md->chunk_size : DEFAULT_CHUNK);
    finish(c, md ? noErr : invalidMedia);
}

BRIDGE(b_SetMovieCoverProcs)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    m->cover_uncover = A(c, 1);
    m->cover_cover = A(c, 2);
    m->cover_refcon = A(c, 3);
}

BRIDGE(b_GetMovieCoverProcs)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), m ? m->cover_uncover : 0);
    if (A(c, 2)) gw32(A(c, 2), m ? m->cover_cover : 0);
    if (A(c, 3)) gw32(A(c, 3), m ? m->cover_refcon : 0);
    finish(c, m ? noErr : invalidMovie);
}

BRIDGE(b_SetMovieProgressProc)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    m->progress_proc = A(c, 1);
    m->progress_refcon = A(c, 2);
}

BRIDGE(b_GetMovieProgressProc)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), m ? m->progress_proc : 0);
    if (A(c, 2)) gw32(A(c, 2), m ? m->progress_refcon : 0);
}

BRIDGE(b_GetMediaLanguage)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md ? (uint32_t)(int32_t)md->language : 0);
}

BRIDGE(b_SetMediaLanguage)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) return;
    md->language = (int16_t)A(c, 1);
    if (md->track) md->track->movie->changed = 1;
}

BRIDGE(b_GetMediaQuality)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md ? (uint32_t)(int32_t)md->quality : 0);
}

BRIDGE(b_SetMediaQuality)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) return;
    md->quality = (int16_t)A(c, 1);
    if (md->track) md->track->movie->changed = 1;
}

BRIDGE(b_GetMediaCreationTime)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md ? md->created : 0);
}

BRIDGE(b_GetMediaModificationTime)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md ? md->modified : 0);
}

BRIDGE(b_GetMediaSampleDescriptionCount)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md ? (uint32_t)md->ndescs : 0);
}

BRIDGE(b_GetMediaSampleDescription)
{
    struct qt_media *md = media_arg(c, 0);
    int32_t index = (int32_t)A(c, 1);
    if (!md) return;
    if (index < 1 || index > md->ndescs) {
        qt_set_error(invalidSampleDescIndex);
        return;
    }
    copy_desc_out(md, (uint32_t)index, A(c, 2));
}

BRIDGE(b_SetMediaSampleDescription)
{
    struct qt_media *md = media_arg(c, 0);
    int32_t index = (int32_t)A(c, 1);
    if (!md || index < 1 || index > md->ndescs || !A(c, 2)) {
        finish(c, md ? invalidSampleDescIndex : invalidMedia);
        return;
    }
    uint32_t size = s32_handle_size(A(c, 2));
    uint8_t *copy = malloc(size ? size : 1);
    memcpy(copy, qt_handle_data(A(c, 2)), size);
    qt_blob_set(&md->descs[index - 1], copy, size);
    free(copy);
    frames_reset(md);
    if (md->track) md->track->movie->changed = 1;
    finish(c, noErr);
}

BRIDGE(b_GetMediaDataRef)
{
    struct qt_media *md = media_arg(c, 0);
    int16_t index = (int16_t)A(c, 1);
    if (!md || index < 1 || index > md->ndrefs) {
        if (A(c, 2)) gw32(A(c, 2), 0);
        finish(c, md ? badDataRefIndex : invalidMedia);
        return;
    }
    struct qt_dref *d = &md->drefs[index - 1];
    if (A(c, 2)) gw32(A(c, 2), qt_handle_from(d->bytes, d->size));
    if (A(c, 3)) gw32(A(c, 3), d->type);
    if (A(c, 4)) gw32(A(c, 4), d->attributes);
    finish(c, noErr);
}

BRIDGE(b_GetMediaDataRefCount)
{
    struct qt_media *md = media_arg(c, 0);
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)(md ? md->ndrefs : 0));
    finish(c, md ? noErr : invalidMedia);
}

static uint8_t *dataref_bytes(uint32_t h, uint32_t *size)
{
    *size = s32_handle_size(h);
    uint8_t *bytes = malloc(*size ? *size : 1);
    if (*size) memcpy(bytes, qt_handle_data(h), *size);
    return bytes;
}

BRIDGE(b_AddMediaDataRef)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md || !A(c, 2)) {
        finish(c, md ? paramErr : invalidMedia);
        return;
    }
    uint32_t size;
    uint8_t *bytes = dataref_bytes(A(c, 2), &size);
    int index = qt_media_add_dref(md, A(c, 3), bytes, size);
    md->drefs[index - 1].writable = 1;
    free(bytes);
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)index);
    finish(c, noErr);
}

BRIDGE(b_SetMediaDataRef)
{
    struct qt_media *md = media_arg(c, 0);
    int16_t index = (int16_t)A(c, 1);
    if (!md || index < 1 || index > md->ndrefs || !A(c, 2)) {
        finish(c, md ? badDataRefIndex : invalidMedia);
        return;
    }
    uint32_t size;
    uint8_t *bytes = dataref_bytes(A(c, 2), &size);
    struct qt_dref *d = &md->drefs[index - 1];
    if (d->fd >= 0) close(d->fd);
    if (d->handler) qt_close_component(d->handler);
    free(d->bytes);
    d->bytes = bytes;
    d->size = size;
    d->type = A(c, 3);
    d->fd = -1;
    d->handler = 0;
    d->owned = 0;
    d->writable = 1;
    d->has_path = qt_dataref_bytes_path(d->type, bytes, size, d->path, sizeof(d->path));
    if (md->track) md->track->movie->changed = 1;
    finish(c, noErr);
}

BRIDGE(b_SetMediaDataRefAttributes)
{
    struct qt_media *md = media_arg(c, 0);
    int16_t index = (int16_t)A(c, 1);
    if (!md || index < 1 || index > md->ndrefs) {
        finish(c, md ? badDataRefIndex : invalidMedia);
        return;
    }
    md->drefs[index - 1].attributes = A(c, 2);
    finish(c, noErr);
}

BRIDGE(b_SetMediaDefaultDataRefIndex)
{
    struct qt_media *md = media_arg(c, 0);
    int16_t index = (int16_t)A(c, 1);
    if (!md || index < 1 || index > md->ndrefs) {
        finish(c, md ? badDataRefIndex : invalidMedia);
        return;
    }
    md->default_dref = index;
    finish(c, noErr);
}

BRIDGE(b_GetMediaDataHandler)
{
    struct qt_media *md = media_arg(c, 0);
    int16_t index = (int16_t)A(c, 1);
    qt_set_error(!md ? invalidMedia : index < 1 || index > md->ndrefs ? badDataRefIndex : noErr);
    if (!md || index < 1 || index > md->ndrefs) {
        R32(c, 0);
        return;
    }
    struct qt_dref *d = &md->drefs[index - 1];
    if (!d->handler) {
        uint32_t component = qt_find_component(0, QT_DATA_HANDLER_TYPE, d->type, 0);
        if (component && !qt_open_component(component, &d->handler)) {
            uint32_t h = qt_handle_from(d->bytes, d->size);
            qt_component_call(d->handler, 0x000a, &h, 1);
            s32_handle_dispose(h);
        }
    }
    R32(c, d->handler);
}

BRIDGE(b_SetMediaDataHandler) { finish(c, media_arg(c, 0) ? noErr : invalidMedia); }

static void write_pascal(uint32_t address, const char *text)
{
    if (!address) return;
    size_t n = strlen(text);
    gw8(address, (uint8_t)n);
    memcpy(g2h(address + 1), text, n);
}

BRIDGE(b_GetMediaDataHandlerDescription)
{
    struct qt_media *md = media_arg(c, 0);
    int16_t index = (int16_t)A(c, 1);
    int valid = md && index >= 1 && index <= md->ndrefs;
    if (A(c, 2)) gw32(A(c, 2), valid ? md->drefs[index - 1].type : 0);
    uint32_t type = valid ? md->drefs[index - 1].type : 0;
    write_pascal(A(c, 3), !valid                             ? ""
                          : type == HandleDataHandlerSubType ? "Apple Handle Data Handler"
                          : type == rAliasType               ? "Apple Alias Data Handler"
                                                             : "Apple Data Handler");
    if (A(c, 4)) gw32(A(c, 4), valid ? QT_FOURCC('a', 'p', 'p', 'l') : 0);
}

enum { kMediaHasCharacteristicSelect = 0x051a };

static int builtin_characteristic(uint32_t type, const struct qt_media *md, uint32_t characteristic)
{
    static const struct {
        uint32_t id;
        unsigned flag;
    } names[] = {
        {VisualMediaCharacteristic, VISUAL},
        {AudioMediaCharacteristic, AUDIBLE},
        {QT_FOURCC('v', 's', 'n', 'd'), SENDS_VIDEO},
        {QT_FOURCC('s', 't', 'e', 'p'), STEPS},
        {QT_FOURCC('v', 'f', 'r', 'r'), FRAME_RATE},
        {QT_FOURCC('a', 'p', 'm', 'd'), APERTURES},
        {QT_FOURCC('k', 'e', 'y', 'f'), KEY_FOCUS},
        {QT_FOURCC('s', 'k', 'i', 'n'), SKIN},
    };
    unsigned has = media_characteristics(type);
    if ((has & IF_FILLED) && !(md && md->ndescs)) return 0;
    for (size_t k = 0; k < sizeof(names) / sizeof(names[0]); ++k)
        if (names[k].id == characteristic) return (has & names[k].flag) != 0;
    return 0;
}

static int32_t movie_property(struct qt_movie *m, struct qt_track *t, uint32_t cls, uint32_t id, uint32_t size,
                              uint32_t value, uint32_t used, int set);
static int32_t property_info(struct qt_movie *m, struct qt_track *t, uint32_t cls, uint32_t id, uint32_t type_out,
                             uint32_t size_out, uint32_t flags_out);

static int32_t media_handler(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words)
{
    uint32_t hdesc[5];
    qt_instance_description(self, hdesc);
    int handled = 0;
    struct qt_media *md = qt_media_of((uint32_t)(uintptr_t)self->state);
    int32_t rest = qt_media_handler_calls(md, hdesc[1], selector, args, words, &handled);
    if (handled) return rest;
    rest = qt_media_handler_rest(md, hdesc[1], selector, args, words, &handled);
    if (handled) return rest;
    switch (selector) {
    case kMediaHasCharacteristicSelect:
        if (words >= 2 && args[1]) gw8(args[1], (uint8_t)builtin_characteristic(hdesc[1], md, args[0]));
        return noErr;
    case kComponentOpenSelect:
    case kComponentCloseSelect:
    case kComponentTargetSelect:
        return noErr;
    case kComponentVersionSelect:
        return 0x00070000;
    case kComponentCanDoSelect:
        return words && (((int16_t)args[0] <= kComponentOpenSelect && (int16_t)args[0] >= kComponentTargetSelect) ||
                         (int16_t)args[0] == kMediaSetSoundOutputComponentSelect ||
                         (int16_t)args[0] == kMediaHasCharacteristicSelect || (int16_t)args[0] == 0x0528 ||
                         (int16_t)args[0] == 0x0545 || (int16_t)args[0] == 0x057c || (int16_t)args[0] == 0x0579 ||
                         (int16_t)args[0] == 0x0553 || (int16_t)args[0] == 0x0554 || (int16_t)args[0] == 0x0555 ||
                         (int16_t)args[0] == 0x0105 || (int16_t)args[0] == 0x051d ||
                         (hdesc[1] == VideoMediaType && ((int16_t)args[0] == 0x0110 || (int16_t)args[0] == 0x0550 || (int16_t)args[0] == 0x0564)) ||
                         (hdesc[1] == QT_FOURCC('t', 'm', 'c', 'd') && (int16_t)args[0] >= 0x0101 && (int16_t)args[0] <= 0x0113) ||
                         (hdesc[1] == QT_FOURCC('t', 'e', 'x', 't') && (int16_t)args[0] >= 0x0101 && (int16_t)args[0] <= 0x010d) ||
                         (hdesc[1] == QT_FOURCC('s', 'p', 'r', 't') && (int16_t)args[0] >= 0x0101 && (int16_t)args[0] <= 0x011e) ||
                         (hdesc[1] == QT_FOURCC('m', 'u', 's', 'i') && (int16_t)args[0] == 0x0101) ||
                         (hdesc[1] != SoundMediaType && ((int16_t)args[0] == 0x0511 || (int16_t)args[0] == 0x0512)));
    case kMediaSetSoundOutputComponentSelect:
        return noErr;
    case kQTGetComponentPropertyInfoSelect:
    case kQTGetComponentPropertySelect:
    case kQTSetComponentPropertySelect:
        if (!md || !md->track || words < 5 - (selector == kQTSetComponentPropertySelect) ||
            args[0] != kQTPropertyClass_Visual || args[1] != QT_FOURCC('a', 'p', 'm', 'd') ||
            !(media_characteristics(hdesc[1]) & VISUAL))
            return kQTPropertyNotSupportedErr;
        if (selector == kQTGetComponentPropertyInfoSelect)
            return property_info(md->track->movie, md->track, args[0], args[1], args[2], args[3], args[4]);
        return movie_property(md->track->movie, md->track, args[0], args[1], args[2], args[3],
                              selector == kQTGetComponentPropertySelect ? args[4] : 0,
                              selector == kQTSetComponentPropertySelect);
    }
    return badComponentSelector;
}

BRIDGE(b_GetMediaHandler)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        R32(c, 0);
        return;
    }
    if (!md->handler) {
        uint32_t component = qt_find_component(0, MediaHandlerType, md->type, 0);
        if (!component) component = qt_find_component(0, MediaHandlerType, QT_FOURCC('g', 'n', 'r', 'c'), 0);
        if (component) qt_open_component(component, &md->handler);
        struct qt_instance *inst = md->handler && qt_instance_is(md->handler, media_handler) ? qt_instance_of(md->handler) : NULL;
        if (inst) inst->state = (void *)(uintptr_t)md->handle;
    }
    if (!md->handler) qt_set_error(noMediaHandler);
    R32(c, md->handler);
}

int qt_media_has_characteristic(struct qt_media *md, uint32_t characteristic)
{
    if (!md) return 0;
    if (!md->handler || qt_instance_is(md->handler, media_handler)) return builtin_characteristic(md->type, md, characteristic);
    uint32_t cell = qt_guest_cell();
    gw8(cell, 0);
    uint32_t args[2] = {characteristic, cell};
    if (qt_component_call(md->handler, kMediaHasCharacteristicSelect, args, 2)) return builtin_characteristic(md->type, md, characteristic);
    return gr8(cell) != 0;
}

BRIDGE(b_SetMediaHandler)
{
    struct qt_media *md = media_arg(c, 0);
    if (md && A(c, 1)) {
        uint32_t instance = 0;
        if (!qt_instance_of(A(c, 1)) && !qt_open_component(A(c, 1), &instance)) {
            if (md->handler) qt_close_component(md->handler);
            md->handler = instance;
        }
    }
    finish(c, md ? noErr : invalidMedia);
}

static uint32_t handler_maker(uint32_t type)
{
    return type == QT_FOURCC('t', 'e', 'x', 't') ? QT_FOURCC('a', 'p', 'p', '2') : QT_FOURCC('a', 'p', 'p', 'l');
}

BRIDGE(b_GetMediaHandlerDescription)
{
    struct qt_media *md = media_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), md ? md->type : 0);
    write_pascal(A(c, 2), md ? qt_media_handler_name(md->type) : "");
    if (A(c, 3)) gw32(A(c, 3), md ? handler_maker(md->type) : 0);
}

BRIDGE(b_GetMediaInputMap)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md || !A(c, 1)) {
        finish(c, md ? paramErr : invalidMedia);
        return;
    }
    uint32_t h = 0;
    if (md->input_map) {
        uint32_t size = s32_handle_size(md->input_map);
        uint8_t *copy = malloc(size ? size : 1);
        memcpy(copy, qt_handle_data(md->input_map), size);
        h = qt_handle_from(copy, size);
        free(copy);
    } else {
        uint8_t empty[32] = {0};
        qt_put32(empty + 12, 20);
        qt_put32(empty + 16, QT_FOURCC('s', 'e', 'a', 'n'));
        qt_put32(empty + 20, 1);
        h = qt_handle_from(empty, sizeof(empty));
    }
    gw32(A(c, 1), h);
    finish(c, noErr);
}

BRIDGE(b_SetMediaInputMap)
{
    struct qt_media *md = media_arg(c, 0);
    if (!md) {
        finish(c, invalidMedia);
        return;
    }
    if (md->input_map) s32_handle_dispose(md->input_map);
    md->input_map = 0;
    if (A(c, 1)) {
        uint32_t size = s32_handle_size(A(c, 1));
        uint8_t *copy = malloc(size ? size : 1);
        memcpy(copy, qt_handle_data(A(c, 1)), size);
        md->input_map = qt_handle_from(copy, size);
        free(copy);
    }
    if (md->track) md->track->movie->changed = 1;
    finish(c, noErr);
}

static int64_t media_size_between(const struct qt_media *md, int64_t start, int64_t end)
{
    int64_t total = 0;
    for (int k = 0; k < md->nruns; ++k) {
        const struct qt_run *r = &md->runs[k];
        int64_t rs = r->start, re = r->start + (int64_t)r->count * r->duration;
        if (re <= start || rs >= end) continue;
        if (r->each > 1 && r->duration > 0) {
            total += ((end < re ? end : re) - (start > rs ? start : rs)) / r->duration * r->size;
            continue;
        }
        int64_t first = r->duration > 0 && start > rs ? (start - rs) / r->duration : 0;
        int64_t last = r->duration > 0 && end < re ? (end - rs + r->duration - 1) / r->duration : r->count;
        total += (last - first) * r->size;
    }
    return total;
}

static int64_t track_size_between(const struct qt_track *t, int64_t start, int64_t duration)
{
    if (!t->media) return 0;
    int64_t total = 0, position = 0, end = start + duration;
    for (int k = 0; k < t->nedits; ++k) {
        const struct qt_edit *e = &t->edits[k];
        int64_t s = position, f = position + e->duration;
        position = f;
        if (e->media_time < 0 || f <= start || s >= end) continue;
        int64_t a = s > start ? s : start, b = f < end ? f : end;
        int64_t m0 = e->media_time + to_media(a - s, t->media->scale, t->movie->scale, e->rate);
        int64_t m1 = e->media_time + to_media(b - s, t->media->scale, t->movie->scale, e->rate);
        total += media_size_between(t->media, m0, m1);
    }
    return total;
}

BRIDGE(b_GetMediaDataSize)
{
    struct qt_media *md = media_arg(c, 0);
    R32(c, md ? (uint32_t)media_size_between(md, (int32_t)A(c, 1), (int32_t)A(c, 1) + (int64_t)(int32_t)A(c, 2)) : 0);
}

BRIDGE(b_GetMediaDataSize64)
{
    struct qt_media *md = media_arg(c, 0);
    if (A(c, 3))
        gw64(A(c, 3),
             md ? (uint64_t)media_size_between(md, (int32_t)A(c, 1), (int32_t)A(c, 1) + (int64_t)(int32_t)A(c, 2)) : 0);
    finish(c, md ? noErr : invalidMedia);
}

BRIDGE(b_GetTrackDataSize)
{
    struct qt_track *t = track_arg(c, 0);
    R32(c, t ? (uint32_t)track_size_between(t, (int32_t)A(c, 1), (int32_t)A(c, 2)) : 0);
}

BRIDGE(b_GetTrackDataSize64)
{
    struct qt_track *t = track_arg(c, 0);
    if (A(c, 3)) gw64(A(c, 3), t ? (uint64_t)track_size_between(t, (int32_t)A(c, 1), (int32_t)A(c, 2)) : 0);
    finish(c, t ? noErr : invalidTrack);
}

static int64_t movie_size_between(const struct qt_movie *m, int64_t start, int64_t duration)
{
    int64_t total = 0;
    for (int k = 0; k < m->ntracks; ++k) total += track_size_between(m->tracks[k], start, duration);
    return total;
}

BRIDGE(b_GetMovieDataSize)
{
    struct qt_movie *m = movie_arg(c, 0);
    R32(c, m ? (uint32_t)movie_size_between(m, (int32_t)A(c, 1), (int32_t)A(c, 2)) : 0);
}

BRIDGE(b_GetMovieDataSize64)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (A(c, 3)) gw64(A(c, 3), m ? (uint64_t)movie_size_between(m, (int32_t)A(c, 1), (int32_t)A(c, 2)) : 0);
    finish(c, m ? noErr : invalidMovie);
}

BRIDGE(b_GetMovieTimeBase)
{
    struct qt_movie *m = movie_arg(c, 0);
    R32(c, m ? m->timebase : 0);
}

BRIDGE(b_GetMovieTime)
{
    struct qt_movie *m = movie_arg(c, 0);
    int64_t v = m ? qt_timebase_value(m->timebase, m->scale) : 0;
    if (A(c, 1)) {
        gw64(A(c, 1), (uint64_t)v);
        gw32(A(c, 1) + 8, m ? (uint32_t)m->scale : 0);
        gw32(A(c, 1) + 12, m ? m->timebase : 0);
    }
    R32(c, (uint32_t)v);
}

BRIDGE(b_SetMovieTime)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m || !A(c, 1)) return;
    qt_timebase_set_value(m->timebase, (int64_t)gr64(A(c, 1)), (int32_t)gr32(A(c, 1) + 8));
    qt_task_sooner();
}

BRIDGE(b_SetMovieTimeValue)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    qt_timebase_set_value(m->timebase, (int32_t)A(c, 1), m->scale);
    qt_task_sooner();
}

BRIDGE(b_GetMovieRate)
{
    struct qt_movie *m = movie_arg(c, 0);
    R32(c, m ? (uint32_t)qt_timebase_rate(m->timebase) : 0);
}

BRIDGE(b_SetMovieRate)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    qt_timebase_set_rate(m->timebase, (int32_t)A(c, 1));
    qt_playback_changed(m);
    qt_task_sooner();
}

BRIDGE(b_StartMovie)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    m->active = 1;
    qt_timebase_set_rate(m->timebase, m->preferred_rate);
    qt_playback_changed(m);
    qt_task_sooner();
}

BRIDGE(b_StopMovie)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    qt_timebase_set_rate(m->timebase, 0);
    qt_playback_changed(m);
}

BRIDGE(b_GoToBeginningOfMovie)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    qt_timebase_set_value(m->timebase, qt_movie_first(m), m->scale);
    qt_task_sooner();
}

BRIDGE(b_GoToEndOfMovie)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    qt_timebase_set_value(m->timebase, qt_movie_last(m), m->scale);
    qt_task_sooner();
}

BRIDGE(b_IsMovieDone)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) {
        R32(c, 1);
        return;
    }
    int64_t now = qt_timebase_value(m->timebase, m->scale);
    int32_t rate = qt_timebase_rate(m->timebase);
    R32(c, rate >= 0 ? now >= qt_movie_last(m) : now <= qt_movie_first(m));
}

BRIDGE(b_MoviesTask)
{
    struct qt_movie *m = A(c, 0) ? qt_movie_of(A(c, 0)) : NULL;
    qt_timebase_task();
    if (A(c, 0) && !m) {
        finish(c, invalidMovie);
        return;
    }
    qt_playback_task(m);
    qt_handlers_task(m);
    qt_tasks_done();
    ok();
}

BRIDGE(b_PrerollMovie) { finish(c, movie_arg(c, 0) ? noErr : invalidMovie); }

BRIDGE(b_PrePrerollMovie)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (m && A(c, 3)) {
        uint32_t args[3] = {A(c, 0), noErr, A(c, 4)};
        cpu_call(A(c, 3), args, 3);
    }
    finish(c, m ? noErr : invalidMovie);
}

BRIDGE(b_UpdateMovie)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (m) qt_playback_update(m);
    finish(c, m ? noErr : invalidMovie);
}

BRIDGE(b_GetMovieGWorld)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), m ? m->gworld : 0);
    if (A(c, 2)) gw32(A(c, 2), m ? m->gdevice : 0);
}

BRIDGE(b_SetMovieGWorld)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    m->gworld = A(c, 1) ? A(c, 1) : qt_current_port();
    qt_movie_set_context(m, 0);
    m->has_context = 0;
    m->gdevice = A(c, 2);
    qt_playback_changed(m);
    qt_task_sooner();
}

BRIDGE(b_SetMovieVisualContext)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (m) {
        qt_movie_set_context(m, A(c, 1));
        m->has_context = 1;
        qt_playback_changed(m);
    }
    R32(c, m ? noErr : (uint32_t)invalidMovie);
}

BRIDGE(b_GetMovieVisualContext)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (A(c, 1)) gw32(A(c, 1), m && m->has_context ? m->visual_context : 0);
    R32(c, (uint32_t)(!m ? invalidMovie : m->has_context ? noErr : movieHasNoVisualContext));
}

BRIDGE(b_SetMovieMasterClock)
{
    struct qt_movie *m = movie_arg(c, 0);
    uint32_t set = bridge_lookup("_SetTimeBaseMasterClock");
    if (!m || !set) return;
    uint32_t args[3] = {m->timebase, A(c, 1), A(c, 2)};
    cpu_call(set, args, 3);
}

BRIDGE(b_SetMovieMasterTimeBase)
{
    struct qt_movie *m = movie_arg(c, 0);
    uint32_t set = bridge_lookup("_SetTimeBaseMasterTimeBase");
    if (!m || !set) return;
    uint32_t args[3] = {m->timebase, A(c, 1), A(c, 2)};
    cpu_call(set, args, 3);
}

BRIDGE(b_ChooseMovieClock) { movie_arg(c, 0); }

BRIDGE(b_SetMovieDefaultDataRef)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) {
        finish(c, invalidMovie);
        return;
    }
    uint32_t size;
    uint8_t *bytes = dataref_bytes(A(c, 1), &size);
    qt_movie_set_default_ref(m, A(c, 2), bytes, size, 1);
    free(bytes);
    finish(c, noErr);
}

BRIDGE(b_GetMovieDefaultDataRef)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) {
        finish(c, invalidMovie);
        return;
    }
    if (A(c, 1)) gw32(A(c, 1), m->default_ref.size ? qt_handle_from(m->default_ref.bytes, m->default_ref.size) : 0);
    if (A(c, 2)) gw32(A(c, 2), m->default_ref.size ? m->default_type : 0);
    finish(c, noErr);
}

static float read_float(uint32_t address)
{
    float v;
    memcpy(&v, g2h(address), 4);
    return v;
}

enum {
    kQTVisualPropertyID_ApertureMode = QT_FOURCC('a', 'p', 'm', 'd'),
    kQTVisualPropertyID_HasApertureModeDimensions = QT_FOURCC('h', 'a', 'm', 'd'),
    kQTVisualPropertyID_ClassicDimensions = QT_FOURCC('c', 'l', 'd', 'i'),
    kQTVisualPropertyID_CleanApertureDimensions = QT_FOURCC('c', 'a', 'd', 'i'),
    kQTVisualPropertyID_ProductionApertureDimensions = QT_FOURCC('p', 'r', 'd', 'i'),
    kQTVisualPropertyID_EncodedPixelsDimensions = QT_FOURCC('e', 'n', 'd', 'i'),
    kQTAudioPropertyID_DeviceChannelLayout = QT_FOURCC('d', 'c', 'l', 'y'),
    kQTAudioPropertyID_DeviceASBD = QT_FOURCC('d', 'a', 's', 'd'),
    kQTAudioPropertyID_SummaryChannelLayout = QT_FOURCC('c', 'l', 'a', 'y'),
    kQTAudioPropertyID_SummaryASBD = QT_FOURCC('s', 'a', 's', 'd'),
};

static void notify_listeners(struct qt_movie *m, struct qt_track *t, uint32_t cls, uint32_t id)
{
    for (struct qt_listener *l = t ? t->listeners : m->listeners; l; l = l->next) {
        if (l->cls != cls || l->id != id || !l->proc) continue;
        uint32_t args[4] = {t ? t->handle : m->handle, cls, id, l->refcon};
        cpu_call(l->proc, args, 4);
    }
}

static int32_t *aperture_slot(struct qt_track *t, uint32_t id)
{
    switch (id) {
    case kQTVisualPropertyID_CleanApertureDimensions: return t->clean;
    case kQTVisualPropertyID_ProductionApertureDimensions: return t->production;
    case kQTVisualPropertyID_EncodedPixelsDimensions: return t->encoded;
    }
    return NULL;
}

static int movie_has_aperture(const struct qt_movie *m)
{
    for (int k = 0; k < m->ntracks; ++k)
        if (m->tracks[k]->has_aperture) return 1;
    return 0;
}

static uint32_t track_aperture_mode(const struct qt_track *t)
{
    if (t->own_aperture_mode) return t->own_aperture_mode;
    return t->has_aperture && t->movie && t->movie->aperture_mode ? t->movie->aperture_mode : kQTApertureMode_Classic;
}

static void follow_movie_aperture(struct qt_movie *m)
{
    for (int k = 0; k < m->ntracks; ++k) m->tracks[k]->own_aperture_mode = 0;
}

struct property_value {
    uint32_t type, size;
    int settable;
    uint8_t bytes[64];
    uint8_t *large;
    int later;
};

static int needs_sound(struct qt_movie *m, struct qt_track *t, uint32_t cls, uint32_t id)
{
    double rate;
    int channels;
    return !t && cls == kQTPropertyClass_Audio &&
           (id == kQTAudioPropertyID_Balance || id == kQTAudioPropertyID_DeviceChannelLayout) &&
           !qt_movie_summary_format(m, &rate, &channels);
}

static int describe_property(struct qt_movie *m, struct qt_track *t, uint32_t cls, uint32_t id, struct property_value *v)
{
    memset(v, 0, sizeof(*v));
    if (cls == kQTPropertyClass_Audio) {
        if (id == kQTAudioPropertyID_Gain || (id == kQTAudioPropertyID_Balance && !t)) {
            float f = id == kQTAudioPropertyID_Balance ? m->balance : t ? qt_track_gain(t) : m->gain;
            *v = (struct property_value){QT_PT_FLOAT32, 4, 1, {0}, NULL, 0};
            memcpy(v->bytes, &f, 4);
            return 1;
        }
        if (id == kQTAudioPropertyID_Mute) {
            *v = (struct property_value){QT_PT_BOOL, 1, 1, {(uint8_t)(t ? t->mute : m->mute)}, NULL, 0};
            return 1;
        }
        if (t) return 0;
        double rate = 0;
        int channels = 0, device = id == kQTAudioPropertyID_DeviceASBD || id == kQTAudioPropertyID_DeviceChannelLayout;
        if (id == kQTAudioPropertyID_SummaryASBD || id == kQTAudioPropertyID_DeviceASBD) {
            if (device) qt_audio_device_format(&rate, &channels);
            else if (!qt_movie_summary_format(m, &rate, &channels)) v->later = 1;
            uint32_t words[8] = {QT_FOURCC('l', 'p', 'c', 'm'), 1 | 8 | 32, 4, 1, 4, (uint32_t)channels, 32, 0};
            memcpy(v->bytes, &rate, 8);
            memcpy(v->bytes + 8, words, 32);
            v->type = QT_PT_ASBD;
            v->size = 40;
            return 1;
        }
        if (id == kQTAudioPropertyID_SummaryChannelLayout || id == kQTAudioPropertyID_DeviceChannelLayout) {
            if (device) qt_audio_device_format(&rate, &channels);
            else if (!qt_movie_summary_format(m, &rate, &channels)) v->later = 1;
            uint32_t tag = channels == 1 ? 0x640001 : channels == 2 ? 0x650002 : 0x930000 | (uint32_t)channels;
            memcpy(v->bytes, &tag, 4);
            v->type = QT_PT_LAYOUT;
            v->size = 12;
            if (channels != 2) return 1;
            for (uint32_t k = 0; k < 2; ++k) {
                uint32_t where[2] = {k + 1, device ? 0 : 2};
                float place[3] = {device ? 0 : k ? 30 : -30, 0, device ? 0 : 1};
                memcpy(v->bytes + 12 + 20 * k, where, 8);
                memcpy(v->bytes + 20 + 20 * k, place, 12);
            }
            v->bytes[8] = 2;
            v->size = 52;
            return 1;
        }
        return 0;
    }
    if (cls != kQTPropertyClass_Visual) return 0;
    if (id == kQTVisualPropertyID_HasApertureModeDimensions) {
        *v = (struct property_value){QT_PT_BOOL, 1, 0, {(uint8_t)(t ? t->has_aperture : movie_has_aperture(m))}, NULL, 0};
        return 1;
    }
    if (!t) {
        float *f = NULL;
        if (id == kQTVisualPropertyID_Hue) f = &m->hue;
        else if (id == kQTVisualPropertyID_Saturation) f = &m->saturation;
        else if (id == kQTVisualPropertyID_Brightness) f = &m->brightness;
        else if (id == kQTVisualPropertyID_Contrast) f = &m->contrast;
        if (f) {
            *v = (struct property_value){QT_PT_FLOAT32, 4, 1, {0}, NULL, 0};
            memcpy(v->bytes, f, 4);
            return 1;
        }
        if (id == kQTVisualPropertyID_ApertureMode) {
            uint32_t mode = m->aperture_mode ? m->aperture_mode : kQTApertureMode_Classic;
            *v = (struct property_value){QT_PT_CODE, 4, 1, {0}, NULL, 0};
            memcpy(v->bytes, &mode, 4);
            return 1;
        }
        return 0;
    }
    if (id == kQTVisualPropertyID_ApertureMode) {
        uint32_t mode = track_aperture_mode(t);
        *v = (struct property_value){QT_PT_CODE, 4, 1, {0}, NULL, 0};
        memcpy(v->bytes, &mode, 4);
        return 1;
    }
    int32_t pair[2];
    if (id == kQTVisualPropertyID_ClassicDimensions) {
        pair[0] = t->width;
        pair[1] = t->height;
    } else {
        int32_t *slot = aperture_slot(t, id);
        if (!slot) return 0;
        pair[0] = t->has_aperture ? slot[0] : t->width;
        pair[1] = t->has_aperture ? slot[1] : t->height;
    }
    *v = (struct property_value){QT_PT_POINT, 8, 1, {0}, NULL, 0};
    memcpy(v->bytes, pair, 8);
    return 1;
}

static int32_t movie_property(struct qt_movie *m, struct qt_track *t, uint32_t cls, uint32_t id, uint32_t size,
                              uint32_t value, uint32_t used, int set)
{
    struct property_value v;
    if (!describe_property(m, t, cls, id, &v)) return kQTPropertyNotSupportedErr;
    if (needs_sound(m, t, cls, id)) return set ? kQTPropertyReadOnlyErr : kQTPropertyAskLaterErr;
    if (!set) {
        if (v.later) return kQTPropertyAskLaterErr;
        if (size < v.size) return kQTPropertyBadValueSizeErr;
        if (!value) return paramErr;
        memcpy(g2h(value), v.bytes, v.size);
        if (used) gw32(used, v.size);
        return noErr;
    }
    if (!v.settable) return kQTPropertyReadOnlyErr;
    if (size < v.size || !value) return kQTPropertyBadValueSizeErr;
    if (cls == kQTPropertyClass_Audio) {
        if (id == kQTAudioPropertyID_Gain) {
            if (t) set_track_gain(t, read_float(value));
            else qt_movie_set_gain(m, read_float(value));
        } else if (id == kQTAudioPropertyID_Balance) {
            float balance = read_float(value);
            if (fabsf(balance) > 1) return paramErr;
            m->balance = balance;
        } else {
            if (t) t->mute = gr8(value) != 0;
            else m->mute = gr8(value);
        }
    } else if (id == kQTVisualPropertyID_ApertureMode) {
        uint32_t mode = gr32(value);
        if (mode != kQTApertureMode_Classic && mode != kQTApertureMode_CleanAperture &&
            mode != kQTApertureMode_ProductionAperture && mode != kQTApertureMode_EncodedPixels)
            return paramErr;
        if (t) {
            t->own_aperture_mode = mode;
            return noErr;
        }
        m->aperture_mode = mode;
        follow_movie_aperture(m);
        qt_movie_touch(m);
    } else if (!t) {
        float f = read_float(value);
        if (id == kQTVisualPropertyID_Hue) m->hue = f;
        else if (id == kQTVisualPropertyID_Saturation) m->saturation = f;
        else if (id == kQTVisualPropertyID_Brightness) m->brightness = f;
        else m->contrast = f;
    } else if (id == kQTVisualPropertyID_ClassicDimensions) {
        t->width = (int32_t)gr32(value);
        t->height = (int32_t)gr32(value + 4);
        qt_movie_touch(m);
    } else {
        int32_t *slot = aperture_slot(t, id);
        if (!t->has_aperture) {
            for (int k = 0; k < 3; ++k) {
                int32_t *d = k == 0 ? t->clean : k == 1 ? t->production : t->encoded;
                d[0] = t->width;
                d[1] = t->height;
            }
        }
        slot[0] = (int32_t)gr32(value);
        slot[1] = (int32_t)gr32(value + 4);
        t->has_aperture = 1;
        t->own_aperture_mode = 0;
        qt_movie_touch(m);
    }
    notify_listeners(m, t, cls, id);
    return noErr;
}

static int32_t property_info(struct qt_movie *m, struct qt_track *t, uint32_t cls, uint32_t id, uint32_t type_out,
                             uint32_t size_out, uint32_t flags_out)
{
    struct property_value v;
    if (!describe_property(m, t, cls, id, &v)) return kQTPropertyNotSupportedErr;
    if (type_out) gw32(type_out, v.type);
    int listens = t ? cls == kQTPropertyClass_Audio : id != kQTVisualPropertyID_HasApertureModeDimensions;
    uint32_t flags = (v.later ? QT_PF_GET_LATER : QT_PF_GET_NOW) | (v.settable ? QT_PF_SET_NOW : 0);
    if (needs_sound(m, t, cls, id)) {
        flags = QT_PF_GET_LATER | QT_PF_SET_LATER;
        v.later = 1;
    }
    if (size_out) gw32(size_out, v.later && v.type == QT_PT_LAYOUT ? 0 : v.size);
    if (flags_out) gw32(flags_out, flags | (listens ? QT_PF_LISTEN : 0));
    return noErr;
}

void qt_movie_property_changed(struct qt_movie *m, struct qt_track *t, uint32_t cls, uint32_t id)
{
    if (m || t) notify_listeners(t ? t->movie : m, t, cls, id);
}

static int32_t add_listener(struct qt_listener **list, uint32_t cls, uint32_t id, uint32_t proc, uint32_t refcon)
{
    struct qt_listener *l = calloc(1, sizeof(*l));
    *l = (struct qt_listener){cls, id, proc, refcon, 0, NULL};
    while (*list) list = &(*list)->next;
    *list = l;
    return noErr;
}

static int32_t remove_listener(struct qt_listener **list, uint32_t cls, uint32_t id, uint32_t proc, uint32_t refcon)
{
    for (; *list; list = &(*list)->next) {
        struct qt_listener *l = *list;
        if (l->cls == cls && l->id == id && l->proc == proc && l->refcon == refcon) {
            *list = l->next;
            free(l);
            return noErr;
        }
    }
    return paramErr;
}

void qt_listeners_free(struct qt_listener **list)
{
    while (*list) {
        struct qt_listener *l = *list;
        *list = l->next;
        free(l);
    }
}

BRIDGE(b_QTAddMoviePropertyListener)
{
    struct qt_movie *m = movie_arg(c, 0);
    finish(c, m ? add_listener(&m->listeners, A(c, 1), A(c, 2), A(c, 3), A(c, 4)) : invalidMovie);
}

BRIDGE(b_QTRemoveMoviePropertyListener)
{
    struct qt_movie *m = movie_arg(c, 0);
    finish(c, m ? remove_listener(&m->listeners, A(c, 1), A(c, 2), A(c, 3), A(c, 4)) : invalidMovie);
}

BRIDGE(b_QTAddTrackPropertyListener)
{
    struct qt_track *t = track_arg(c, 0);
    finish(c, t ? add_listener(&t->listeners, A(c, 1), A(c, 2), A(c, 3), A(c, 4)) : invalidTrack);
}

BRIDGE(b_QTRemoveTrackPropertyListener)
{
    struct qt_track *t = track_arg(c, 0);
    finish(c, t ? remove_listener(&t->listeners, A(c, 1), A(c, 2), A(c, 3), A(c, 4)) : invalidTrack);
}

BRIDGE(b_QTGetMovieProperty)
{
    struct qt_movie *m = movie_arg(c, 0);
    finish(c, m ? movie_property(m, NULL, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), 0) : invalidMovie);
}

BRIDGE(b_QTSetMovieProperty)
{
    struct qt_movie *m = movie_arg(c, 0);
    finish(c, m ? movie_property(m, NULL, A(c, 1), A(c, 2), A(c, 3), A(c, 4), 0, 1) : invalidMovie);
}

BRIDGE(b_QTGetMoviePropertyInfo)
{
    struct qt_movie *m = movie_arg(c, 0);
    finish(c, m ? property_info(m, NULL, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5)) : invalidMovie);
}

BRIDGE(b_QTGetTrackProperty)
{
    struct qt_track *t = track_arg(c, 0);
    finish(c, t ? movie_property(t->movie, t, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), 0) : invalidTrack);
}

BRIDGE(b_QTSetTrackProperty)
{
    struct qt_track *t = track_arg(c, 0);
    finish(c, t ? movie_property(t->movie, t, A(c, 1), A(c, 2), A(c, 3), A(c, 4), 0, 1) : invalidTrack);
}

BRIDGE(b_QTGetTrackPropertyInfo)
{
    struct qt_track *t = track_arg(c, 0);
    finish(c, t ? property_info(t->movie, t, A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5)) : invalidTrack);
}


static void float_property(struct gcall *c, int set, int track)
{
    struct qt_movie *m = track ? NULL : qt_movie_of(A(c, 0));
    struct qt_track *t = track ? qt_track_of(A(c, 0)) : NULL;
    if (!m && !t) {
        R32(c, (uint32_t)(track ? invalidTrack : invalidMovie));
        return;
    }
    const char *name = bridge_current_name(c);
    float *f = NULL, gain = 0;
    uint32_t cls = kQTPropertyClass_Visual, id = 0;
    if (strstr(name, "Gain")) {
        f = &gain, cls = kQTPropertyClass_Audio, id = kQTAudioPropertyID_Gain;
        gain = t ? qt_track_gain(t) : m->gain;
    } else if (strstr(name, "Balance") && m) f = &m->balance, cls = kQTPropertyClass_Audio, id = kQTAudioPropertyID_Balance;
    else if (strstr(name, "Hue") && m) f = &m->hue, id = kQTVisualPropertyID_Hue;
    else if (strstr(name, "Saturation") && m) f = &m->saturation, id = kQTVisualPropertyID_Saturation;
    else if (strstr(name, "Brightness") && m) f = &m->brightness, id = kQTVisualPropertyID_Brightness;
    else if (strstr(name, "Contrast") && m) f = &m->contrast, id = kQTVisualPropertyID_Contrast;
    if (!f || !(set || A(c, 1)) || (cls == kQTPropertyClass_Audio && A(c, 2)) ||
        (set && id == kQTAudioPropertyID_Balance && cls == kQTPropertyClass_Audio && fabsf(AF(c, 1)) > 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (set) {
        if (f != &gain) *f = AF(c, 1);
        else if (t) set_track_gain(t, AF(c, 1));
        else qt_movie_set_gain(m, AF(c, 1));
        notify_listeners(t ? t->movie : m, t, cls, id);
    } else {
        memcpy(AP(c, 1), f, 4);
    }
    R32(c, noErr);
}

BRIDGE(b_SetMovieFloat) { float_property(c, 1, 0); }
BRIDGE(b_GetMovieFloat) { float_property(c, 0, 0); }
BRIDGE(b_SetTrackFloat) { float_property(c, 1, 1); }
BRIDGE(b_GetTrackFloat) { float_property(c, 0, 1); }

BRIDGE(b_SetMovieAudioMute)
{
    struct qt_movie *m = movie_arg(c, 0);
    int32_t err = !m ? invalidMovie : A(c, 2) ? paramErr : noErr;
    if (!err) {
        m->mute = (uint8_t)A(c, 1);
        notify_listeners(m, NULL, kQTPropertyClass_Audio, kQTAudioPropertyID_Mute);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_GetMovieAudioMute)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)(m ? m->mute : 0));
    R32(c, m ? noErr : (uint32_t)invalidMovie);
}

BRIDGE(b_SetTrackAudioMute)
{
    struct qt_track *t = track_arg(c, 0);
    if (t) {
        t->mute = (uint8_t)A(c, 1) != 0;
        notify_listeners(t->movie, t, kQTPropertyClass_Audio, kQTAudioPropertyID_Mute);
    }
    R32(c, t ? noErr : (uint32_t)invalidTrack);
}

BRIDGE(b_GetTrackAudioMute)
{
    struct qt_track *t = track_arg(c, 0);
    if (A(c, 1)) gw8(A(c, 1), (uint8_t)(t ? t->mute : 0));
    R32(c, t ? noErr : (uint32_t)invalidTrack);
}

BRIDGE(b_SetMovieVideoOutput) { movie_arg(c, 0); }
static int better_alternate(const struct qt_track *t, const struct qt_track *best)
{
    enum { PLAYS_AT_32_BITS = 1 << 5 };
    return !best || (t->media && (t->media->quality & PLAYS_AT_32_BITS) &&
                     !(best->media && (best->media->quality & PLAYS_AT_32_BITS)));
}

static void select_alternate(struct qt_movie *m, int16_t group, int any_language)
{
    struct qt_track *best = NULL, *first = NULL;
    int on = 0, same = 1;
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_track *t = m->tracks[k];
        if (t->alternate != group) continue;
        if (!first) first = t;
        on |= t->enabled;
        same &= t->media && first->media && t->media->language == first->media->language;
        if (t->media && t->media->language == m->language && better_alternate(t, best)) best = t;
    }
    for (int k = 0; !best && any_language && same && k < m->ntracks; ++k) {
        if (m->tracks[k]->alternate == group && better_alternate(m->tracks[k], best)) best = m->tracks[k];
    }
    if (!on || !best) return;
    for (int k = 0; k < m->ntracks; ++k) {
        struct qt_track *t = m->tracks[k];
        if (t->alternate != group || t->enabled == (t == best)) continue;
        t->enabled = t == best;
        qt_movie_touch(m);
    }
}

void qt_movie_select_alternates(struct qt_movie *m, int any_language)
{
    for (int k = 0; k < m->ntracks; ++k) {
        int seen = !m->tracks[k]->alternate;
        for (int j = 0; j < k && !seen; ++j) seen = m->tracks[j]->alternate == m->tracks[k]->alternate;
        if (!seen) select_alternate(m, m->tracks[k]->alternate, any_language);
    }
}

BRIDGE(b_SetMovieLanguage)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (!m) return;
    m->language = (int16_t)A(c, 1);
    qt_movie_select_alternates(m, 0);
}

BRIDGE(b_SetAutoTrackAlternatesEnabled) { movie_arg(c, 0); }

BRIDGE(b_SelectMovieAlternates)
{
    struct qt_movie *m = movie_arg(c, 0);
    if (m) qt_movie_select_alternates(m, 1);
}

BRIDGE(b_GetTrackAlternate)
{
    struct qt_track *t = track_arg(c, 0);
    if (!t) return;
    struct qt_movie *m = t->movie;
    int at = 0;
    while (at < m->ntracks && m->tracks[at] != t) ++at;
    struct qt_track *next = t;
    for (int k = 1; t->alternate && k < m->ntracks && next == t; ++k) {
        struct qt_track *other = m->tracks[(at + k) % m->ntracks];
        if (other->alternate == t->alternate) next = other;
    }
    R32(c, next->handle);
}

BRIDGE(b_SetTrackAlternate)
{
    struct qt_track *t = track_arg(c, 0), *with = A(c, 1) ? track_arg(c, 1) : NULL;
    if (!t || (A(c, 1) && !with) || (with && with->movie != t->movie)) return;
    struct qt_movie *m = t->movie;
    m->changed = 1;
    if (!with) t->alternate = 0;
    if (!with || with == t) return;
    int16_t group = with->alternate ? with->alternate : t->alternate, old = t->alternate;
    for (int k = 0; !with->alternate && !t->alternate && k < m->ntracks; ++k) {
        if (m->tracks[k]->alternate >= group) group = m->tracks[k]->alternate + 1;
    }
    for (int k = 0; old && k < m->ntracks; ++k) {
        if (m->tracks[k]->alternate == old) m->tracks[k]->alternate = group;
    }
    t->alternate = with->alternate = group;
    select_alternate(m, group, 0);
}

BRIDGE(b_GetMovieThreadAttachState)
{
    struct qt_movie *m = movie_arg(c, 0);
    qt_tell_thread(m ? m->thread : 0, A(c, 1), A(c, 2));
    finish(c, m ? noErr : invalidMovie);
}

static void change_thread(struct gcall *c, int attach)
{
    struct qt_movie *m = movie_arg(c, 0);
    finish(c, m ? qt_change_thread(&m->thread, attach) : invalidMovie);
}

BRIDGE(b_AttachMovieToCurrentThread) { change_thread(c, 1); }
BRIDGE(b_DetachMovieFromCurrentThread) { change_thread(c, 0); }

BRIDGE(b_LoadIntoRam) { finish(c, noErr); }

static const struct bridge_def defs[] = {
    BFN("_NewMovie", b_NewMovie),
    BFN("_DisposeMovie", b_DisposeMovie),
    BFN("_NewMovieTrack", b_NewMovieTrack),
    BFN("_DisposeMovieTrack", b_DisposeMovieTrack),
    BFN("_NewTrackMedia", b_NewTrackMedia),
    BFN("_DisposeTrackMedia", b_DisposeTrackMedia),
    BFN("_GetMovieTrackCount", b_GetMovieTrackCount),
    BFN("_GetMovieIndTrack", b_GetMovieIndTrack),
    BFN("_GetMovieIndTrackType", b_GetMovieIndTrackType),
    BFN("_GetMovieTrack", b_GetMovieTrack),
    BFN("_GetTrackID", b_GetTrackID),
    BFN("_GetTrackMovie", b_GetTrackMovie),
    BFN("_GetTrackMedia", b_GetTrackMedia),
    BFN("_GetMediaTrack", b_GetMediaTrack),
    BFN("_GetMovieTimeScale", b_GetMovieTimeScale),
    BFN("_SetMovieTimeScale", b_SetMovieTimeScale),
    BFN("_GetMovieDuration", b_GetMovieDuration),
    BFN("_GetTrackDuration", b_GetTrackDuration),
    BFN("_GetMediaTimeScale", b_GetMediaTimeScale),
    BFN("_SetMediaTimeScale", b_SetMediaTimeScale),
    BFN("_GetMediaDuration", b_GetMediaDuration),
    BFN("_GetMediaDecodeDuration", b_GetMediaDecodeDuration),
    BFN("_GetMediaDisplayDuration", b_GetMediaDisplayDuration),
    BFN("_GetMediaDisplayStartTime", b_GetMediaDisplayStartTime),
    BFN("_GetMediaDisplayEndTime", b_GetMediaDisplayEndTime),
    BFN("_GetMediaAdvanceDecodeTime", b_GetMediaAdvanceDecodeTime),
    BFN("_GetMediaSampleCount", b_GetMediaSampleCount),
    BFN("_GetMediaSyncSampleCount", b_GetMediaSyncSampleCount),
    BFN("_BeginMediaEdits", b_BeginMediaEdits),
    BFN("_EndMediaEdits", b_EndMediaEdits),
    BFN("_AddMediaSample", b_AddMediaSample),
    BFN("_AddMediaSample2", b_AddMediaSample2),
    BFN("_AddMediaSampleReference", b_AddMediaSampleReference),
    BFN("_AddMediaSampleReferences", b_AddMediaSampleReferences),
    BFN("_AddMediaSampleReferences64", b_AddMediaSampleReferences64),
    BFN("_GetMediaSample", b_GetMediaSample),
    BFN("_GetMediaSample2", b_GetMediaSample2),
    BFN("_GetMediaSampleReference", b_GetMediaSampleReference),
    BFN("_GetMediaSampleReferences", b_GetMediaSampleReferences),
    BFN("_GetMediaSampleReferences64", b_GetMediaSampleReferences64),
    BFN("_SampleNumToMediaTime", b_SampleNumToMediaTime),
    BFN("_MediaTimeToSampleNum", b_MediaTimeToSampleNum),
    BFN("_GetMediaNextInterestingTime", b_GetMediaNextInterestingTime),
    BFN("_GetMediaNextInterestingDecodeTime", b_GetMediaNextInterestingDecodeTime),
    BFN("_GetMediaNextInterestingDisplayTime", b_GetMediaNextInterestingDisplayTime),
    BFN("_MediaContainsDisplayOffsets", b_MediaContainsDisplayOffsets),
    BFN("_MediaDecodeTimeToSampleNum", b_MediaDecodeTimeToSampleNum),
    BFN("_MediaDisplayTimeToSampleNum", b_MediaDisplayTimeToSampleNum),
    BFN("_SampleNumToMediaDecodeTime", b_SampleNumToMediaDecodeTime),
    BFN("_SampleNumToMediaDisplayTime", b_SampleNumToMediaDisplayTime),
    BFN("_ExtendMediaDecodeDurationToDisplayEndTime", b_ExtendMediaDecodeDurationToDisplayEndTime),
    BFN("_GetMediaDataSizeTime64", b_GetMediaDataSizeTime64),
    BFN("_GetTrackNextInterestingTime", b_GetTrackNextInterestingTime),
    BFN("_GetMovieNextInterestingTime", b_GetMovieNextInterestingTime),
    BFN("_InsertMediaIntoTrack", b_InsertMediaIntoTrack),
    BFN("_InsertEmptyTrackSegment", b_InsertEmptyTrackSegment),
    BFN("_InsertEmptyMovieSegment", b_InsertEmptyMovieSegment),
    BFN("_DeleteTrackSegment", b_DeleteTrackSegment),
    BFN("_DeleteMovieSegment", b_DeleteMovieSegment),
    BFN("_ScaleTrackSegment", b_ScaleTrackSegment),
    BFN("_ScaleMovieSegment", b_ScaleMovieSegment),
    BFN("_InsertTrackSegment", b_InsertTrackSegment),
    BFN("_InsertMovieSegment", b_InsertMovieSegment),
    BFN("_CopyMovieSelection", b_CopyMovieSelection),
    BFN("_CutMovieSelection", b_CutMovieSelection),
    BFN("_ClearMovieSelection", b_ClearMovieSelection),
    BFN("_PasteMovieSelection", b_PasteMovieSelection),
    BFN("_AddMovieSelection", b_AddMovieSelection),
    BFN("_AddEmptyTrackToMovie", b_AddEmptyTrackToMovie),
    BFN("_AddClonedTrackToMovie", b_AddClonedTrackToMovie),
    BFN("_CopyTrackSettings", b_CopyTrackSettings),
    BFN("_CopyMovieSettings", b_CopyMovieSettings),
    BFN("_GetTrackEditRate", b_GetTrackEditRate),
    BFN("_GetTrackEditRate64", b_GetTrackEditRate64),
    BFN("_TrackTimeToMediaTime", b_TrackTimeToMediaTime),
    BFN("_TrackTimeToMediaDisplayTime", b_TrackTimeToMediaDisplayTime),
    BFN("_GetTrackOffset", b_GetTrackOffset),
    BFN("_SetTrackOffset", b_SetTrackOffset),
    BFN("_AddTrackReference", b_AddTrackReference),
    BFN("_SetTrackReference", b_SetTrackReference),
    BFN("_DeleteTrackReference", b_DeleteTrackReference),
    BFN("_GetTrackReference", b_GetTrackReference),
    BFN("_GetTrackReferenceCount", b_GetTrackReferenceCount),
    BFN("_GetNextTrackReferenceType", b_GetNextTrackReferenceType),
    BFN("_GetMovieBox", b_GetMovieBox),
    BFN("_SetMovieBox", b_SetMovieBox),
    BFN("_GetMovieNaturalBoundsRect", b_GetMovieNaturalBoundsRect),
    BFN("_GetMovieMatrix", b_GetMovieMatrix),
    BFN("_SetMovieMatrix", b_SetMovieMatrix),
    BFN("_GetTrackMatrix", b_GetTrackMatrix),
    BFN("_SetTrackMatrix", b_SetTrackMatrix),
    BFN("_GetTrackDisplayMatrix", b_GetTrackDisplayMatrix),
    BFN("_GetTrackDimensions", b_GetTrackDimensions),
    BFN("_SetTrackDimensions", b_SetTrackDimensions),
    BFN("_GetTrackLayer", b_GetTrackLayer),
    BFN("_SetTrackLayer", b_SetTrackLayer),
    BFN("_GetMovieClipRgn", b_GetMovieClipRgn),
    BFN("_SetMovieClipRgn", b_SetMovieClipRgn),
    BFN("_GetMovieDisplayClipRgn", b_GetMovieDisplayClipRgn),
    BFN("_SetMovieDisplayClipRgn", b_SetMovieDisplayClipRgn),
    BFN("_GetTrackClipRgn", b_GetTrackClipRgn),
    BFN("_SetTrackClipRgn", b_SetTrackClipRgn),
    BFN("_GetMovieBoundsRgn", b_GetMovieBoundsRgn),
    BFN("_GetMovieDisplayBoundsRgn", b_GetMovieDisplayBoundsRgn),
    BFN("_GetTrackBoundsRgn", b_GetTrackBoundsRgn),
    BFN("_GetTrackMovieBoundsRgn", b_GetTrackMovieBoundsRgn),
    BFN("_GetTrackDisplayBoundsRgn", b_GetTrackDisplayBoundsRgn),
    BFN("_GetMovieSegmentDisplayBoundsRgn", b_GetMovieSegmentDisplayBoundsRgn),
    BFN("_GetTrackSegmentDisplayBoundsRgn", b_GetTrackSegmentDisplayBoundsRgn),
    BFN("_PtInMovie", b_PtInMovie),
    BFN("_PtInTrack", b_PtInTrack),
    BFN("_GetMoviePreferredRate", b_GetMoviePreferredRate),
    BFN("_SetMoviePreferredRate", b_SetMoviePreferredRate),
    BFN("_GetMoviePreferredVolume", b_GetMoviePreferredVolume),
    BFN("_SetMoviePreferredVolume", b_SetMoviePreferredVolume),
    BFN("_GetMovieVolume", b_GetMovieVolume),
    BFN("_SetMovieVolume", b_SetMovieVolume),
    BFN("_GetMoviePosterTime", b_GetMoviePosterTime),
    BFN("_SetMoviePosterTime", b_SetMoviePosterTime),
    BFN("_GetMovieCreationTime", b_GetMovieCreationTime),
    BFN("_GetMovieModificationTime", b_GetMovieModificationTime),
    BFN("_GetTrackVolume", b_GetTrackVolume),
    BFN("_SetTrackVolume", b_SetTrackVolume),
    BFN("_GetTrackEnabled", b_GetTrackEnabled),
    BFN("_SetTrackEnabled", b_SetTrackEnabled),
    BFN("_GetTrackUsage", b_GetTrackUsage),
    BFN("_SetTrackUsage", b_SetTrackUsage),
    BFN("_GetTrackCreationTime", b_GetTrackCreationTime),
    BFN("_GetTrackModificationTime", b_GetTrackModificationTime),
    BFN("_GetMovieActive", b_GetMovieActive),
    BFN("_SetMovieActive", b_SetMovieActive),
    BFN("_HasMovieChanged", b_HasMovieChanged),
    BFN("_ClearMovieChanged", b_ClearMovieChanged),
    BFN("_GetMovieSelection", b_GetMovieSelection),
    BFN("_SetMovieSelection", b_SetMovieSelection),
    BFN("_GetMoviePreviewTime", b_GetMoviePreviewTime),
    BFN("_SetMoviePreviewTime", b_SetMoviePreviewTime),
    BFN("_GetMovieActiveSegment", b_GetMovieActiveSegment),
    BFN("_SetMovieActiveSegment", b_SetMovieActiveSegment),
    BFN("_GetMovieUserData", b_GetMovieUserData),
    BFN("_GetTrackUserData", b_GetTrackUserData),
    BFN("_GetMediaUserData", b_GetMediaUserData),
    BFN("_CopyMovieUserData", b_CopyMovieUserData),
    BFN("_CopyTrackUserData", b_CopyTrackUserData),
    BFN("_CopyMediaUserData", b_CopyMediaUserData),
    BFN("_GetMovieStatus", b_GetMovieStatus),
    BFN("_GetTrackStatus", b_GetTrackStatus),
    BFN("_GetMovieLoadState", b_GetMovieLoadState),
    BFN("_SetTrackLoadSettings", b_SetTrackLoadSettings),
    BFN("_GetTrackLoadSettings", b_GetTrackLoadSettings),
    BFN("_SetMoviePlayHints", b_SetMoviePlayHints),
    BFN("_SetMediaPlayHints", b_SetMediaPlayHints),
    BFN("_GetMediaPlayHints", b_GetMediaPlayHints),
    BFN("_SetMediaPreferredChunkSize", b_SetMediaPreferredChunkSize),
    BFN("_GetMediaPreferredChunkSize", b_GetMediaPreferredChunkSize),
    BFN("_SetMovieCoverProcs", b_SetMovieCoverProcs),
    BFN("_GetMovieCoverProcs", b_GetMovieCoverProcs),
    BFN("_SetMovieProgressProc", b_SetMovieProgressProc),
    BFN("_GetMovieProgressProc", b_GetMovieProgressProc),
    BFN("_GetMediaLanguage", b_GetMediaLanguage),
    BFN("_SetMediaLanguage", b_SetMediaLanguage),
    BFN("_GetMediaQuality", b_GetMediaQuality),
    BFN("_SetMediaQuality", b_SetMediaQuality),
    BFN("_GetMediaCreationTime", b_GetMediaCreationTime),
    BFN("_GetMediaModificationTime", b_GetMediaModificationTime),
    BFN("_GetMediaSampleDescriptionCount", b_GetMediaSampleDescriptionCount),
    BFN("_GetMediaSampleDescription", b_GetMediaSampleDescription),
    BFN("_SetMediaSampleDescription", b_SetMediaSampleDescription),
    BFN("_GetMediaDataRef", b_GetMediaDataRef),
    BFN("_GetMediaDataRefCount", b_GetMediaDataRefCount),
    BFN("_AddMediaDataRef", b_AddMediaDataRef),
    BFN("_SetMediaDataRef", b_SetMediaDataRef),
    BFN("_SetMediaDataRefAttributes", b_SetMediaDataRefAttributes),
    BFN("_SetMediaDefaultDataRefIndex", b_SetMediaDefaultDataRefIndex),
    BFN("_GetMediaDataHandler", b_GetMediaDataHandler),
    BFN("_SetMediaDataHandler", b_SetMediaDataHandler),
    BFN("_GetMediaDataHandlerDescription", b_GetMediaDataHandlerDescription),
    BFN("_GetMediaHandler", b_GetMediaHandler),
    BFN("_SetMediaHandler", b_SetMediaHandler),
    BFN("_GetMediaHandlerDescription", b_GetMediaHandlerDescription),
    BFN("_GetMediaInputMap", b_GetMediaInputMap),
    BFN("_SetMediaInputMap", b_SetMediaInputMap),
    BFN("_GetMediaDataSize", b_GetMediaDataSize),
    BFN("_GetMediaDataSize64", b_GetMediaDataSize64),
    BFN("_GetTrackDataSize", b_GetTrackDataSize),
    BFN("_GetTrackDataSize64", b_GetTrackDataSize64),
    BFN("_GetMovieDataSize", b_GetMovieDataSize),
    BFN("_GetMovieDataSize64", b_GetMovieDataSize64),
    BFN("_GetMovieTimeBase", b_GetMovieTimeBase),
    BFN("_GetMovieTime", b_GetMovieTime),
    BFN("_SetMovieTime", b_SetMovieTime),
    BFN("_SetMovieTimeValue", b_SetMovieTimeValue),
    BFN("_GetMovieRate", b_GetMovieRate),
    BFN("_SetMovieRate", b_SetMovieRate),
    BFN("_StartMovie", b_StartMovie),
    BFN("_StopMovie", b_StopMovie),
    BFN("_GoToBeginningOfMovie", b_GoToBeginningOfMovie),
    BFN("_GoToEndOfMovie", b_GoToEndOfMovie),
    BFN("_IsMovieDone", b_IsMovieDone),
    BFN("_MoviesTask", b_MoviesTask),
    BFN("_PrerollMovie", b_PrerollMovie),
    BFN("_PrePrerollMovie", b_PrePrerollMovie),
    BFN("_UpdateMovie", b_UpdateMovie),
    BFN("_GetMovieGWorld", b_GetMovieGWorld),
    BFN("_SetMovieGWorld", b_SetMovieGWorld),
    BFN("_SetMovieVisualContext", b_SetMovieVisualContext),
    BFN("_GetMovieVisualContext", b_GetMovieVisualContext),
    BFN("_SetMovieMasterClock", b_SetMovieMasterClock),
    BFN("_SetMovieMasterTimeBase", b_SetMovieMasterTimeBase),
    BFN("_ChooseMovieClock", b_ChooseMovieClock),
    BFN("_SetMovieDefaultDataRef", b_SetMovieDefaultDataRef),
    BFN("_GetMovieDefaultDataRef", b_GetMovieDefaultDataRef),
    BFN("_QTGetMovieProperty", b_QTGetMovieProperty),
    BFN("_QTSetMovieProperty", b_QTSetMovieProperty),
    BFN("_QTGetMoviePropertyInfo", b_QTGetMoviePropertyInfo),
    BFN("_QTGetTrackProperty", b_QTGetTrackProperty),
    BFN("_QTSetTrackProperty", b_QTSetTrackProperty),
    BFN("_QTGetTrackPropertyInfo", b_QTGetTrackPropertyInfo),
    BFN("_QTAddMoviePropertyListener", b_QTAddMoviePropertyListener),
    BFN("_QTRemoveMoviePropertyListener", b_QTRemoveMoviePropertyListener),
    BFN("_QTAddTrackPropertyListener", b_QTAddTrackPropertyListener),
    BFN("_QTRemoveTrackPropertyListener", b_QTRemoveTrackPropertyListener),
    BFN("_SetMovieAudioGain", b_SetMovieFloat),
    BFN("_GetMovieAudioGain", b_GetMovieFloat),
    BFN("_SetMovieAudioBalance", b_SetMovieFloat),
    BFN("_GetMovieAudioBalance", b_GetMovieFloat),
    BFN("_SetMovieVisualHue", b_SetMovieFloat),
    BFN("_GetMovieVisualHue", b_GetMovieFloat),
    BFN("_SetMovieVisualSaturation", b_SetMovieFloat),
    BFN("_GetMovieVisualSaturation", b_GetMovieFloat),
    BFN("_SetMovieVisualBrightness", b_SetMovieFloat),
    BFN("_GetMovieVisualBrightness", b_GetMovieFloat),
    BFN("_SetMovieVisualContrast", b_SetMovieFloat),
    BFN("_GetMovieVisualContrast", b_GetMovieFloat),
    BFN("_SetTrackAudioGain", b_SetTrackFloat),
    BFN("_GetTrackAudioGain", b_GetTrackFloat),
    BFN("_SetMovieAudioMute", b_SetMovieAudioMute),
    BFN("_GetMovieAudioMute", b_GetMovieAudioMute),
    BFN("_SetTrackAudioMute", b_SetTrackAudioMute),
    BFN("_GetTrackAudioMute", b_GetTrackAudioMute),
    BFN("_SetMovieVideoOutput", b_SetMovieVideoOutput),
    BFN("_SetMovieLanguage", b_SetMovieLanguage),
    BFN("_SetAutoTrackAlternatesEnabled", b_SetAutoTrackAlternatesEnabled),
    BFN("_SelectMovieAlternates", b_SelectMovieAlternates),
    BFN("_GetTrackAlternate", b_GetTrackAlternate),
    BFN("_SetTrackAlternate", b_SetTrackAlternate),
    BFN("_GetMovieThreadAttachState", b_GetMovieThreadAttachState),
    BFN("_AttachMovieToCurrentThread", b_AttachMovieToCurrentThread),
    BFN("_DetachMovieFromCurrentThread", b_DetachMovieFromCurrentThread),
    BFN("_LoadMovieIntoRam", b_LoadIntoRam),
    BFN("_LoadTrackIntoRam", b_LoadIntoRam),
    BFN("_LoadMediaIntoRam", b_LoadIntoRam),
};

void qt_movies_init(void)
{
    for (size_t k = 0; k < sizeof(media_kinds) / sizeof(media_kinds[0]); ++k)
        qt_register_builtin(MediaHandlerType, media_kinds[k].type, handler_maker(media_kinds[k].type), 0, media_kinds[k].name,
                            "", media_handler);
}

void qt_movies_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
