#include "qt_movie.h"

#include <stdlib.h>
#include <unistd.h>

enum {
    MovieControllerComponentType = QT_FOURCC('p', 'l', 'a', 'y'),
    kMCSetMovieSelect = 0x0002,
    kMCRemoveAMovieSelect = 0x0003,
    kMCGetIndMovieSelect = 0x0005,
    kMCGetInterfaceElementSelect = 0x0031,
    kMCGetDoActionsProcSelect = 0x0032,
    kMCRemoveAllMoviesSelect = 0x0006,
    kMCIsPlayerEventSelect = 0x0007,
    kMCSetActionFilterSelect = 0x0008,
    kMCDoActionSelect = 0x0009,
    kMCSetControllerAttachedSelect = 0x000a,
    kMCIsControllerAttachedSelect = 0x000b,
    kMCSetControllerPortSelect = 0x000c,
    kMCGetControllerPortSelect = 0x000d,
    kMCSetVisibleSelect = 0x000e,
    kMCGetVisibleSelect = 0x000f,
    kMCGetControllerBoundsRectSelect = 0x0010,
    kMCSetControllerBoundsRectSelect = 0x0011,
    kMCGetControllerBoundsRgnSelect = 0x0012,
    kMCGetWindowRgnSelect = 0x0013,
    kMCMovieChangedSelect = 0x0014,
    kMCSetDurationSelect = 0x0015,
    kMCGetCurrentTimeSelect = 0x0016,
    kMCNewAttachedControllerSelect = 0x0017,
    kMCDrawSelect = 0x0018,
    kMCActivateSelect = 0x0019,
    kMCIdleSelect = 0x001a,
    kMCKeySelect = 0x001b,
    kMCClickSelect = 0x001c,
    kMCEnableEditingSelect = 0x001d,
    kMCIsEditingEnabledSelect = 0x001e,
    kMCGetControllerInfoSelect = 0x0025,
    kMCSetActionFilterWithRefConSelect = 0x002d,
    kMCPtInControllerSelect = 0x002e,
    kMCInvalidateSelect = 0x002f,
    kMCCopySelect = 0x001f,
    kMCCutSelect = 0x0020,
    kMCPasteSelect = 0x0021,
    kMCClearSelect = 0x0022,
    kMCUndoSelect = 0x0023,
    kMCPositionControllerSelect = 0x0024,
    kMCSetClipSelect = 0x0028,
    kMCGetClipSelect = 0x0029,
    kMCDrawBadgeSelect = 0x002a,
    kMCSetUpEditMenuSelect = 0x002b,
    kMCGetMenuStringSelect = 0x002c,
    kMCAdjustCursorSelect = 0x0030,
    kMCAddMovieSegmentSelect = 0x0033,
    kMCTrimMovieSegmentSelect = 0x0034,
    kMCSetIdleManagerSelect = 0x0035,
    kMCSetControllerCapabilitiesSelect = 0x0036,
    mcActionIdle = 1,
    mcActionDraw = 2,
    mcActionActivate = 3,
    mcActionDeactivate = 4,
    mcActionMouseDown = 5,
    mcActionKey = 6,
    mcActionPlay = 8,
    mcActionGoToTime = 12,
    mcActionSetVolume = 14,
    mcActionGetVolume = 15,
    mcActionStep = 18,
    mcActionSetLooping = 21,
    mcActionGetLooping = 22,
    mcActionSetLoopIsPalindrome = 23,
    mcActionGetLoopIsPalindrome = 24,
    mcActionSetGrowBoxBounds = 25,
    mcActionControllerSizeChanged = 26,
    mcActionSetSelectionBegin = 29,
    mcActionSetSelectionDuration = 30,
    mcActionSetKeysEnabled = 32,
    mcActionGetKeysEnabled = 33,
    mcActionSetPlaySelection = 34,
    mcActionGetPlaySelection = 35,
    mcActionSetUseBadge = 36,
    mcActionGetUseBadge = 37,
    mcActionSetFlags = 38,
    mcActionGetFlags = 39,
    mcActionSetPlayEveryFrame = 40,
    mcActionGetPlayEveryFrame = 41,
    mcActionGetPlayRate = 42,
    mcActionSuspend = 46,
    mcActionResume = 47,
    mcActionSetControllerKeysEnabled = 48,
    mcActionGetTimeSliderRect = 49,
    mcActionMovieEdited = 50,
    mcActionGetDragEnabled = 51,
    mcActionSetDragEnabled = 52,
    mcActionGetSelectionBegin = 53,
    mcActionGetSelectionDuration = 54,
    mcActionPrerollAndPlay = 55,
    mcActionGetCursorSettingEnabled = 56,
    mcActionSetCursorSettingEnabled = 57,
    mcActionForceTimeTableUpdate = 61,
    mcActionMovieChanged = 77,
    mcActionAutoPlay = 83,
    mcActionGetMovieActive = 92,
    mcTopLeftMovie = 1 << 0,
    mcScaleMovieToFit = 1 << 1,
    mcWithBadge = 1 << 2,
    mcNotVisible = 1 << 3,
    mcInfoUndoAvailable = 1 << 0,
    mcInfoCutAvailable = 1 << 1,
    mcInfoCopyAvailable = 1 << 2,
    mcInfoPasteAvailable = 1 << 3,
    mcInfoClearAvailable = 1 << 4,
    mcInfoHasSound = 1 << 5,
    mcInfoIsPlaying = 1 << 6,
    mcInfoIsLooping = 1 << 7,
    mcInfoIsInPalindrome = 1 << 8,
    mcInfoEditingEnabled = 1 << 9,
    mcFlagSuppressMovieFrame = 1 << 0,
    mcMenuUndo = 1,
    mcMenuCut = 3,
    mcMenuCopy = 4,
    mcMenuPaste = 5,
    mcMenuClear = 6,
    editingNotAllowed = -9995,
    mouseDown = 1,
    keyDown = 3,
    updateEvt = 6,
    autoKey = 5,
    shiftKey = 1 << 9,
    optionKey = 1 << 11,
    BAR_HEIGHT = 16,
    EMPTY_WIDTH = 160,
    FIT_MARGIN = 4,
    VOLUME_STEP = 64,
    WIDE_OPEN = 32000,
};

struct controller {
    uint32_t self;
    uint32_t movie;
    uint32_t port;
    int16_t box[4];
    int16_t bar[4];
    int16_t grow[4];
    uint32_t clip, movie_clip;
    uint32_t undo;
    const char *undo_name;
    int undone;
    int attached, visible, looping, palindrome, play_selection, keys, badge, every_frame, drag, cursor, editing;
    int32_t flags;
    int32_t duration;
    uint32_t filter, refcon;
    int filter_with_refcon;
    int drawn, drawn_at, drawn_playing;
    struct controller *next;
};

static struct controller *controllers;

static void movie_box(uint32_t movie, int16_t r[4])
{
    uint32_t rect = gcalloc(1, 8);
    const uint32_t args[] = {movie, rect};
    qt_toolbox("_GetMovieBox", args, 2);
    for (int k = 0; k < 4; ++k) r[k] = (int16_t)gr16(rect + 2 * (uint32_t)k);
    gfree(rect);
}

static void set_movie_box(uint32_t movie, const int16_t r[4])
{
    uint32_t rect = gcalloc(1, 8);
    for (int k = 0; k < 4; ++k) gw16(rect + 2 * (uint32_t)k, (uint16_t)r[k]);
    const uint32_t args[] = {movie, rect};
    qt_toolbox("_SetMovieBox", args, 2);
    gfree(rect);
}

static void natural_box(uint32_t movie, int16_t r[4])
{
    struct qt_movie *m = qt_movie_of(movie);
    int32_t n[4] = {0, 0, 0, 0};
    if (m) qt_movie_natural_bounds(m, n);
    r[0] = 0;
    r[1] = 0;
    r[2] = (int16_t)((n[3] - n[1]) >> 16);
    r[3] = (int16_t)((n[2] - n[0]) >> 16);
}

static int bar(const struct controller *s) { return s->visible ? BAR_HEIGHT : 0; }

static void bounds(const struct controller *s, int16_t r[4])
{
    if (!s->attached) {
        memcpy(r, s->bar, 8);
        return;
    }
    memcpy(r, s->box, 8);
    r[2] = (int16_t)(r[2] + BAR_HEIGHT);
    if (r[3] == r[1]) r[3] = (int16_t)(r[1] + EMPTY_WIDTH);
}

static void on_screen(const struct controller *s, int16_t r[4])
{
    int16_t movie[4], own[4];
    memcpy(movie, s->box, 8);
    bounds(s, own);
    if (movie[0] >= movie[2] || movie[1] >= movie[3]) memset(movie, 0, 8);
    if (!s->visible) {
        memcpy(r, movie, 8);
        return;
    }
    memcpy(r, own, 8);
    if (!movie[2] && !movie[3]) return;
    for (int k = 0; k < 2; ++k) {
        if (movie[k] < r[k]) r[k] = movie[k];
        if (movie[k + 2] > r[k + 2]) r[k + 2] = movie[k + 2];
    }
}

static void place(struct controller *s, int16_t top, int16_t left)
{
    int16_t r[4];
    natural_box(s->movie, r);
    s->box[0] = top;
    s->box[1] = left;
    s->box[2] = (int16_t)(top + r[2]);
    s->box[3] = (int16_t)(left + r[3]);
    if (s->movie) set_movie_box(s->movie, s->box);
}

static void arrange(struct controller *s, const int16_t rect[4], int32_t flags)
{
    int16_t now[4], area[4];
    memcpy(area, rect, 8);
    if (!s->movie) return;
    movie_box(s->movie, now);
    int width = now[3] - now[1], height = now[2] - now[0];
    if (s->attached && !(flags & mcTopLeftMovie)) area[2] = (int16_t)(area[2] - BAR_HEIGHT < area[0] ? area[0] : area[2] - BAR_HEIGHT);
    int across = area[3] - area[1], down = area[2] - area[0];
    if (flags & mcScaleMovieToFit) {
        memcpy(s->box, area, 8);
    } else {
        if (width > across) {
            int fit = across > FIT_MARGIN ? across - FIT_MARGIN : 0;
            height = height * fit / width;
            width = fit;
        }
        if (height > down) {
            int fit = down > FIT_MARGIN ? down - FIT_MARGIN : 0;
            width = width * fit / height;
            height = fit;
        }
        s->box[0] = (int16_t)(flags & mcTopLeftMovie ? area[0] : area[0] + (down - height) / 2);
        s->box[1] = (int16_t)(flags & mcTopLeftMovie ? area[1] : area[1] + (across - width) / 2);
        s->box[2] = (int16_t)(s->box[0] + height);
        s->box[3] = (int16_t)(s->box[1] + width);
    }
    set_movie_box(s->movie, s->box);
}

static void refresh(struct controller *s)
{
    if (s->movie) movie_box(s->movie, s->box);
}

static int filtered(struct controller *s, int16_t action, uint32_t params)
{
    if (!s->filter) return 0;
    if (s->filter_with_refcon) {
        const uint32_t args[] = {s->self, (uint32_t)(int32_t)action, params, s->refcon};
        return (uint8_t)cpu_call(s->filter, args, 4) != 0;
    }
    uint32_t slot = gcalloc(1, 4);
    gw16(slot, (uint16_t)action);
    const uint32_t args[] = {s->self, slot, params};
    int handled = (uint8_t)cpu_call(s->filter, args, 3) != 0;
    gfree(slot);
    return handled;
}

static struct qt_movie *model(const struct controller *s) { return s->movie ? qt_movie_of(s->movie) : NULL; }

static void set_time_record(struct qt_movie *m, uint32_t record)
{
    if (!m || !record) return;
    int64_t value = (int64_t)gr64(record);
    int32_t scale = (int32_t)gr32(record + 8);
    if (scale <= 0) scale = m->scale;
    qt_timebase_set_value(m->timebase, value, scale);
}

static void write_time_record(struct qt_movie *m, uint32_t record, int64_t value)
{
    if (!record) return;
    gw64(record, (uint64_t)value);
    gw32(record + 8, m ? (uint32_t)m->scale : 600);
    gw32(record + 12, m ? m->timebase : 0);
}

static int32_t record_in_movie_scale(struct qt_movie *m, uint32_t record)
{
    int64_t value = (int64_t)gr64(record);
    int32_t scale = (int32_t)gr32(record + 8);
    return (int32_t)(scale > 0 && scale != m->scale ? qt_rescale(value, scale, m->scale) : value);
}

static void play(struct controller *s, int32_t rate)
{
    struct qt_movie *m = model(s);
    if (!m) return;
    if (rate > 0 && qt_timebase_value(m->timebase, m->scale) >= qt_movie_last(m))
        qt_timebase_set_value(m->timebase, qt_movie_first(m), m->scale);
    qt_timebase_set_rate(m->timebase, rate);
    qt_playback_changed(m);
}

static int32_t do_action(struct controller *s, int16_t action, uint32_t params);

static void go_to(struct controller *s, struct qt_movie *m, int64_t t)
{
    uint32_t record = gcalloc(1, 16);
    write_time_record(m, record, t);
    do_action(s, mcActionGoToTime, record);
    gfree(record);
}

static void step(struct controller *s, int direction)
{
    struct qt_movie *m = model(s);
    if (m) go_to(s, m, qt_movie_step(m, qt_timebase_value(m->timebase, m->scale), direction > 0));
}

static int32_t key(struct controller *s, int8_t code, int32_t modifiers)
{
    struct qt_movie *m = model(s);
    uint32_t event = gcalloc(1, 16);
    gw16(event, keyDown);
    gw32(event + 2, (uint8_t)code);
    gw16(event + 14, (uint16_t)modifiers);
    int taken = filtered(s, mcActionKey, event);
    gfree(event);
    if (taken) return 1;
    if (!m || !s->keys) return 0;
    switch (code) {
    case ' ':
    case '\r':
    case 3:
        do_action(s, mcActionPrerollAndPlay, qt_timebase_rate(m->timebase) ? 0 : (uint32_t)(m->preferred_rate ? m->preferred_rate : 0x10000));
        return 1;
    case 28:
    case 29:
        if (modifiers & optionKey) go_to(s, m, code == 29 ? qt_movie_last(m) : qt_movie_first(m));
        else do_action(s, mcActionStep, code == 29 ? 1 : (uint32_t)-1);
        return 1;
    case 30:
    case 31: {
        int volume = qt_movie_volume(m);
        if (volume < 0) volume = 0;
        volume += code == 30 ? VOLUME_STEP : -VOLUME_STEP;
        do_action(s, mcActionSetVolume, (uint32_t)(volume < 0 ? 0 : volume > 256 ? 256 : volume));
        return 1;
    }
    }
    return 0;
}

static uint32_t call_movie(const char *name, uint32_t a, uint32_t b)
{
    const uint32_t args[] = {a, b};
    return qt_toolbox(name, args, 2);
}

static uint32_t edit_state(struct controller *s, struct qt_movie *m)
{
    if (!m->selection_duration) m->selection_time = (int32_t)qt_timebase_value(m->timebase, m->scale);
    return call_movie("_NewMovieEditState", s->movie, 0);
}

static void drop_undo(struct controller *s)
{
    if (s->undo) call_movie("_DisposeMovieEditState", s->undo, 0);
    s->undo = 0;
    s->undo_name = NULL;
    s->undone = 0;
}

static void remember(struct controller *s, struct qt_movie *m, const char *name)
{
    drop_undo(s);
    s->undo = edit_state(s, m);
    s->undo_name = name;
}

static int32_t edited(struct controller *s)
{
    do_action(s, mcActionMovieEdited, 0);
    return noErr;
}

static int32_t undo(struct controller *s, struct qt_movie *m)
{
    if (!s->undo) return noErr;
    uint32_t now = edit_state(s, m);
    call_movie("_UseMovieEditState", s->movie, s->undo);
    call_movie("_DisposeMovieEditState", s->undo, 0);
    s->undo = now;
    s->undone = !s->undone;
    return edited(s);
}

static int32_t edit_movie(struct controller *s, int16_t selector, uint32_t source, int scaled)
{
    struct qt_movie *m = model(s);
    if (!s->editing || !m) return selector == kMCCutSelect || selector == kMCCopySelect ? 0 : editingNotAllowed;
    int64_t now = qt_timebase_value(m->timebase, m->scale);
    uint32_t own = 0;
    if ((selector == kMCPasteSelect || selector == kMCAddMovieSegmentSelect) && !source) {
        const uint32_t args[] = {0};
        source = own = qt_toolbox("_NewMovieFromScrap", args, 1);
        if (!source) return noErr;
    }
    switch (selector) {
    case kMCUndoSelect:
        return undo(s, m);
    case kMCCopySelect:
        return (int32_t)call_movie("_CopyMovieSelection", s->movie, 0);
    case kMCCutSelect: {
        remember(s, m, "Cut");
        uint32_t cut = call_movie("_CutMovieSelection", s->movie, 0);
        edited(s);
        return (int32_t)cut;
    }
    case kMCClearSelect:
        remember(s, m, "Clear");
        call_movie("_ClearMovieSelection", s->movie, 0);
        break;
    case kMCPasteSelect:
        m->selection_time = (int32_t)now;
        m->selection_duration = 0;
        remember(s, m, "Paste");
        call_movie("_PasteMovieSelection", s->movie, source);
        qt_timebase_set_value(m->timebase, (int64_t)m->selection_time + m->selection_duration, m->scale);
        break;
    case kMCAddMovieSegmentSelect:
        if (!scaled) {
            m->selection_time = (int32_t)now;
            m->selection_duration = 0;
        }
        remember(s, m, scaled ? "Add Scaled" : "Add");
        call_movie("_AddMovieSelection", s->movie, source);
        if (scaled) qt_timebase_set_value(m->timebase, (int64_t)m->selection_time + m->selection_duration, m->scale);
        break;
    case kMCTrimMovieSegmentSelect: {
        remember(s, m, "Trim");
        int32_t from = m->selection_time, end = from + m->selection_duration, whole = (int32_t)qt_movie_duration(m);
        const uint32_t tail[] = {s->movie, (uint32_t)end, (uint32_t)(whole > end ? whole - end : 0)};
        const uint32_t head[] = {s->movie, 0, (uint32_t)from};
        if (whole > end) qt_toolbox("_DeleteMovieSegment", tail, 3);
        if (from > 0) qt_toolbox("_DeleteMovieSegment", head, 3);
        m->selection_time = m->selection_duration = 0;
        whole = (int32_t)qt_movie_duration(m);
        qt_timebase_set_value(m->timebase, now > whole ? whole : now, m->scale);
        break;
    }
    }
    if (own) call_movie("_DisposeMovie", own, 0);
    return edited(s);
}

static void loop(struct controller *s)
{
    struct qt_movie *m = model(s);
    if (!m || !s->looping) return;
    int32_t rate = qt_timebase_rate(m->timebase);
    int64_t now = qt_timebase_value(m->timebase, m->scale), start = qt_movie_first(m), end = qt_movie_last(m);
    if (rate > 0 && now >= end) {
        if (s->palindrome) qt_timebase_set_rate(m->timebase, -rate);
        else qt_timebase_set_value(m->timebase, start, m->scale);
    } else if (rate < 0 && now <= start) {
        if (s->palindrome) qt_timebase_set_rate(m->timebase, -rate);
        else qt_timebase_set_value(m->timebase, end, m->scale);
    }
}

enum { PART_NONE, PART_PLAY, PART_SLIDER, PART_BACK, PART_FORWARD, PLAY_WIDTH = 22, STEPS_WIDTH = 38 };

static void bar_box(const struct controller *s, int16_t r[4])
{
    bounds(s, r);
    r[0] = (int16_t)(r[2] - BAR_HEIGHT);
}

static void slider_box(const struct controller *s, int16_t r[4])
{
    bar_box(s, r);
    r[1] = (int16_t)(r[1] + PLAY_WIDTH);
    r[3] = (int16_t)(r[3] - STEPS_WIDTH);
    if (r[3] < r[1]) r[3] = r[1];
}

static int part_at(const struct controller *s, int v, int h)
{
    int16_t bar[4], slider[4];
    bar_box(s, bar);
    slider_box(s, slider);
    if (!s->visible || v < bar[0] || v >= bar[2] || h < bar[1] || h >= bar[3]) return PART_NONE;
    if (h < slider[1]) return PART_PLAY;
    if (h < slider[3]) return PART_SLIDER;
    return h < bar[3] - STEPS_WIDTH / 2 ? PART_BACK : PART_FORWARD;
}

static int thumb_at(const struct controller *s, const int16_t slider[4])
{
    struct qt_movie *m = model(s);
    int64_t first = m ? qt_movie_first(m) : 0, length = m ? qt_movie_last(m) - first : 0;
    double part = length > 0 ? (double)(qt_timebase_value(m->timebase, m->scale) - first) / (double)length : 0;
    return slider[1] + 4 + (int)((slider[3] - slider[1] - 8) * (part < 0 ? 0 : part > 1 ? 1 : part));
}

static void paint(uint32_t block, uint16_t grey, int top, int left, int bottom, int right)
{
    for (uint32_t k = 0; k < 3; ++k) gw16(block + 2 * k, grey);
    const int16_t r[4] = {(int16_t)top, (int16_t)left, (int16_t)bottom, (int16_t)right};
    for (uint32_t k = 0; k < 4; ++k) gw16(block + 8 + 2 * k, (uint16_t)r[k]);
    const uint32_t rect = block + 8;
    qt_toolbox("_RGBForeColor", &block, 1);
    qt_toolbox("_PaintRect", &rect, 1);
}

static void paint_arrow(uint32_t block, int top, int left, int direction)
{
    for (int k = 0; k < 8; ++k) {
        int reach = k < 4 ? k + 1 : 8 - k;
        paint(block, 0x4000, top + k, direction > 0 ? left : left + 4 - reach, top + k + 1, direction > 0 ? left + reach : left + 4);
    }
}

static void draw(struct controller *s)
{
    int16_t bar[4], slider[4];
    struct qt_pixels port;
    struct qt_movie *m = model(s);
    refresh(s);
    bar_box(s, bar);
    slider_box(s, slider);
    if (!s->visible || !s->port || bar[3] <= bar[1] || !qt_port_pixels(s->port, &port)) return;
    struct qt_port_state saved;
    uint32_t block = gcalloc(1, 32);
    const int playing = m && qt_timebase_rate(m->timebase), thumb = thumb_at(s, slider), top = bar[0];
    qt_port_save(&saved);
    qt_set_current_port(s->port);
    qt_toolbox("_GetForeColor", (const uint32_t[]){block + 16}, 1);
    if (s->clip) {
        uint32_t clip = block + 24;
        gw32(clip, qt_toolbox("_NewRgn", NULL, 0));
        qt_toolbox("_GetClip", (const uint32_t[]){gr32(clip)}, 1);
        qt_toolbox("_SetClip", &s->clip, 1);
    }
    paint(block, 0xd200, top, bar[1], bar[2], bar[3]);
    paint(block, 0x8c00, top, bar[1], top + 1, bar[3]);
    if (playing) {
        paint(block, 0x4000, top + 4, bar[1] + 7, top + 12, bar[1] + 10);
        paint(block, 0x4000, top + 4, bar[1] + 12, top + 12, bar[1] + 15);
    } else {
        paint_arrow(block, top + 4, bar[1] + 9, 1);
    }
    if (slider[3] - slider[1] > 8) {
        paint(block, 0x9900, top + 6, slider[1] + 2, top + 10, slider[3] - 2);
        paint(block, 0x4000, top + 3, thumb - 2, top + 13, thumb + 2);
    }
    if (bar[3] - bar[1] > PLAY_WIDTH + STEPS_WIDTH) {
        paint_arrow(block, top + 4, bar[3] - 32, -1);
        paint(block, 0x4000, top + 4, bar[3] - 27, top + 12, bar[3] - 25);
        paint(block, 0x4000, top + 4, bar[3] - 15, top + 12, bar[3] - 13);
        paint_arrow(block, top + 4, bar[3] - 12, 1);
    }
    if (s->clip) {
        qt_toolbox("_SetClip", (const uint32_t[]){gr32(block + 24)}, 1);
        qt_toolbox("_DisposeRgn", (const uint32_t[]){gr32(block + 24)}, 1);
    }
    qt_toolbox("_RGBForeColor", (const uint32_t[]){block + 16}, 1);
    qt_port_restore(&saved);
    gfree(block);
    s->drawn = 1;
    s->drawn_at = thumb;
    s->drawn_playing = playing;
}

static void redraw(struct controller *s)
{
    int16_t slider[4];
    struct qt_movie *m = model(s);
    if (!s->drawn || !m) return;
    slider_box(s, slider);
    if (thumb_at(s, slider) != s->drawn_at || (qt_timebase_rate(m->timebase) != 0) != s->drawn_playing) draw(s);
}

static int mouse(const struct controller *s, int *v, int *h)
{
    struct qt_port_state saved;
    uint32_t point = gcalloc(1, 4);
    qt_port_save(&saved);
    qt_set_current_port(s->port);
    qt_toolbox("_GetMouse", &point, 1);
    qt_port_restore(&saved);
    *v = (int16_t)gr16(point);
    *h = (int16_t)gr16(point + 2);
    gfree(point);
    return (uint8_t)qt_toolbox("_StillDown", NULL, 0) != 0;
}

static void slide(struct controller *s, struct qt_movie *m, int h)
{
    int16_t r[4];
    slider_box(s, r);
    double part = (double)(h - r[1] - 4) / (r[3] - r[1] > 8 ? r[3] - r[1] - 8 : 1);
    int64_t first = qt_movie_first(m), length = qt_movie_last(m) - first;
    go_to(s, m, first + (int64_t)((double)length * (part < 0 ? 0 : part > 1 ? 1 : part)));
    qt_playback_task(m);
    redraw(s);
}

static int press(struct controller *s, int v, int h)
{
    struct qt_movie *m = model(s);
    const int part = part_at(s, v, h);
    if (part == PART_NONE || !m) return 0;
    int down = 1, last = PART_NONE;
    if (part == PART_SLIDER) slide(s, m, h);
    while (down) {
        down = mouse(s, &v, &h);
        last = part_at(s, v, h);
        if (down && part == PART_SLIDER) slide(s, m, h);
        if (down) usleep(10000);
    }
    if (last != part || part == PART_SLIDER) return 1;
    if (part == PART_PLAY) do_action(s, mcActionPlay, qt_timebase_rate(m->timebase) ? 0 : (uint32_t)(m->preferred_rate ? m->preferred_rate : 0x10000));
    else do_action(s, mcActionStep, part == PART_FORWARD ? 1 : (uint32_t)-1);
    qt_playback_task(m);
    redraw(s);
    return 1;
}

static int window_shown(uint32_t port)
{
    uint32_t window = port ? qt_toolbox("_GetWindowFromPort", &port, 1) : 0;
    return window && (uint8_t)qt_toolbox("_IsWindowVisible", &window, 1);
}

static int mouse_down(struct controller *s, uint32_t event)
{
    if (!window_shown(s->port)) return 0;
    struct qt_port_state saved;
    uint32_t point = gcalloc(1, 4);
    gw32(point, gr32(event + 10));
    qt_port_save(&saved);
    qt_set_current_port(s->port);
    qt_toolbox("_GlobalToLocal", &point, 1);
    qt_port_restore(&saved);
    const int v = (int16_t)gr16(point), h = (int16_t)gr16(point + 2);
    gfree(point);
    if (part_at(s, v, h) == PART_NONE) return 0;
    return filtered(s, mcActionMouseDown, event) || press(s, v, h);
}

static uint32_t element(int which)
{
    int width = 16, height = 16;
    struct qt_image img;
    if (which == 128) width = 15, height = 71;
    if (which == 129) width = 13, height = 14;
    if (!qt_image_alloc(&img, width, height)) return 0;
    for (int y = 0; y < height; ++y)
        for (int x = 0; x < width; ++x) {
            const int edge = !x || !y || x == width - 1 || y == height - 1;
            const uint8_t grey = edge ? 0x8c : which == 3 ? 0xa0 : which == 129 ? 0x60 : which == 128 && x > 5 && x < 9 && y > 3 && y < height - 4 ? 0x99 : 0xd2;
            uint8_t *p = img.argb + (size_t)img.row_bytes * (size_t)y + 4 * (size_t)x;
            p[0] = 255;
            p[1] = p[2] = p[3] = grey;
        }
    uint32_t picture = qt_picture_from_image(&img);
    qt_image_free(&img);
    return picture;
}

static void update(struct controller *s)
{
    if (model(s)) qt_playback_update(model(s));
    draw(s);
}

static void idle(struct controller *s)
{
    if (filtered(s, mcActionIdle, 0)) return;
    loop(s);
    if (model(s)) qt_playback_task(model(s));
    redraw(s);
}

static int menu_text(const struct controller *s, int32_t modifiers, int16_t item, char out[32])
{
    int option = s->editing && (modifiers & optionKey), shift = s->editing && (modifiers & shiftKey);
    switch (item) {
    case mcMenuUndo:
        snprintf(out, 32, "%s %s", s->editing && s->undone ? "Redo" : "Undo", s->editing && s->undo_name ? s->undo_name : "");
        return 1;
    case mcMenuCut:
        strcpy(out, "Cut");
        return 1;
    case mcMenuCopy:
        strcpy(out, "Copy");
        return 1;
    case mcMenuPaste:
        strcpy(out, option && shift ? "Add Scaled" : option ? "Add" : shift ? "Replace" : "Paste");
        return 1;
    case mcMenuClear:
        strcpy(out, option ? "Trim" : "Clear");
        return 1;
    }
    return 0;
}

static int32_t write_menu_text(const struct controller *s, int32_t modifiers, int16_t item, uint32_t out)
{
    char text[32];
    if (!out || !menu_text(s, modifiers, item, text)) return paramErr;
    gw8(out, (uint8_t)strlen(text));
    memcpy(g2h(out + 1), text, strlen(text));
    return noErr;
}

static int32_t controller_info(const struct controller *s)
{
    struct qt_movie *m = model(s);
    int32_t info = 0;
    if (!m) return 0;
    if (s->editing) {
        info |= mcInfoEditingEnabled | mcInfoPasteAvailable;
        if (qt_movie_duration(m) > 0) info |= mcInfoCutAvailable | mcInfoCopyAvailable | mcInfoClearAvailable;
        if (s->undo) info |= mcInfoUndoAvailable;
    }
    if (qt_timebase_rate(m->timebase)) info |= mcInfoIsPlaying;
    if (s->looping) info |= mcInfoIsLooping;
    if (s->looping && s->palindrome) info |= mcInfoIsInPalindrome;
    for (int k = 0; k < m->ntracks; ++k) {
        if (m->tracks[k]->media && qt_media_audible(m->tracks[k]->media->type)) info |= mcInfoHasSound;
    }
    return info;
}

static int32_t set_up_menu(struct controller *s, int32_t modifiers, uint32_t menu)
{
    static const struct {
        int16_t item;
        int32_t info;
    } items[] = {{mcMenuUndo, mcInfoUndoAvailable}, {mcMenuCut, mcInfoCutAvailable}, {mcMenuCopy, mcInfoCopyAvailable}, {mcMenuPaste, mcInfoPasteAvailable}, {mcMenuClear, mcInfoClearAvailable}};
    int32_t info = controller_info(s);
    if (!menu) return paramErr;
    for (size_t k = 0; k < sizeof(items) / sizeof(items[0]); ++k) {
        uint32_t text = gcalloc(1, 256);
        write_menu_text(s, modifiers, items[k].item, text);
        const uint32_t args[] = {menu, (uint32_t)items[k].item, text};
        qt_toolbox("_SetMenuItemText", args, 3);
        qt_toolbox(info & items[k].info ? "_EnableMenuItem" : "_DisableMenuItem", args, 2);
        gfree(text);
    }
    return noErr;
}

static uint32_t rect_region(const int16_t r[4])
{
    uint32_t rgn = qt_new_region();
    qt_region_set_rect(rgn, r);
    return rgn;
}

static uint32_t copy_region(uint32_t from)
{
    uint32_t rgn = qt_new_region();
    const int16_t open[4] = {-WIDE_OPEN, -WIDE_OPEN, WIDE_OPEN, WIDE_OPEN};
    if (from) call_movie("_CopyRgn", from, rgn);
    else qt_region_set_rect(rgn, open);
    return rgn;
}

static void set_clip(uint32_t *own, uint32_t clip)
{
    if (*own) call_movie("_DisposeRgn", *own, 0);
    *own = clip ? copy_region(clip) : 0;
}

static int32_t do_action(struct controller *s, int16_t action, uint32_t params)
{
    if (filtered(s, action, params)) return 1;
    struct qt_movie *m = model(s);
    switch (action) {
    case mcActionDraw:
        update(s);
        return noErr;
    case mcActionIdle:
    case mcActionActivate:
    case mcActionDeactivate:
    case mcActionMouseDown:
    case mcActionKey:
    case mcActionControllerSizeChanged:
    case mcActionSuspend:
    case mcActionResume:
    case mcActionMovieEdited:
    case mcActionForceTimeTableUpdate:
    case mcActionMovieChanged:
        if (action == mcActionMovieEdited || action == mcActionMovieChanged) refresh(s);
        return noErr;
    case mcActionPlay:
    case mcActionPrerollAndPlay:
    case mcActionAutoPlay:
        if (action != mcActionPlay) return do_action(s, mcActionPlay, params) < 0;
        play(s, (int32_t)params);
        return noErr;
    case mcActionGoToTime:
        set_time_record(m, params);
        return noErr;
    case mcActionSetVolume:
        if (m) qt_movie_set_volume(m, (int16_t)params);
        return noErr;
    case mcActionGetVolume:
        if (params) gw16(params, (uint16_t)(m ? qt_movie_volume(m) : 0));
        return noErr;
    case mcActionStep:
        do_action(s, mcActionPlay, 0);
        for (int n = (int16_t)params; n; n += n < 0 ? 1 : -1) step(s, n);
        return noErr;
    case mcActionSetLooping:
        s->looping = (uint8_t)params != 0;
        return noErr;
    case mcActionGetLooping:
        if (params) gw8(params, (uint8_t)s->looping);
        return noErr;
    case mcActionSetLoopIsPalindrome:
        s->palindrome = (uint8_t)params != 0;
        return noErr;
    case mcActionGetLoopIsPalindrome:
        if (params) gw8(params, (uint8_t)s->palindrome);
        return noErr;
    case mcActionSetGrowBoxBounds:
        if (params) memcpy(s->grow, g2h(params), 8);
        return noErr;
    case mcActionSetSelectionBegin:
        if (m && params) m->selection_time = record_in_movie_scale(m, params);
        return noErr;
    case mcActionSetSelectionDuration:
        if (m && params) m->selection_duration = record_in_movie_scale(m, params);
        return noErr;
    case mcActionGetSelectionBegin:
        if (params) write_time_record(m, params, m ? m->selection_time : 0);
        return noErr;
    case mcActionGetSelectionDuration:
        if (params) write_time_record(m, params, m ? m->selection_duration : 0);
        return noErr;
    case mcActionSetKeysEnabled:
    case mcActionSetControllerKeysEnabled:
        s->keys = (uint8_t)params != 0;
        return noErr;
    case mcActionGetKeysEnabled:
        if (params) gw8(params, (uint8_t)s->keys);
        return noErr;
    case mcActionSetPlaySelection:
        s->play_selection = (uint8_t)params != 0;
        return noErr;
    case mcActionGetPlaySelection:
        if (params) gw8(params, (uint8_t)s->play_selection);
        return noErr;
    case mcActionSetUseBadge:
        s->badge = (uint8_t)params != 0;
        return noErr;
    case mcActionGetUseBadge:
        if (params) gw8(params, (uint8_t)s->badge);
        return noErr;
    case mcActionSetFlags:
        s->flags = (int32_t)params;
        return noErr;
    case mcActionGetFlags:
        if (params) gw32(params, (uint32_t)s->flags);
        return noErr;
    case mcActionSetPlayEveryFrame:
        s->every_frame = (uint8_t)params != 0;
        return noErr;
    case mcActionGetPlayEveryFrame:
        if (params) gw8(params, (uint8_t)s->every_frame);
        return noErr;
    case mcActionGetPlayRate:
        if (params) gw32(params, m ? (uint32_t)qt_timebase_rate(m->timebase) : 0);
        return noErr;
    case mcActionGetTimeSliderRect:
        if (params) {
            int16_t r[4];
            slider_box(s, r);
            for (int k = 0; k < 4; ++k) gw16(params + 2 * (uint32_t)k, (uint16_t)r[k]);
        }
        return 1;
    case mcActionGetDragEnabled:
        if (params) gw8(params, (uint8_t)s->drag);
        return 1;
    case mcActionSetDragEnabled:
        s->drag = (uint8_t)params != 0;
        return noErr;
    case mcActionGetCursorSettingEnabled:
        if (params) gw8(params, (uint8_t)s->cursor);
        return noErr;
    case mcActionSetCursorSettingEnabled:
        s->cursor = (uint8_t)params != 0;
        return noErr;
    case mcActionGetMovieActive:
        if (params) gw8(params, (uint8_t)(m && m->active));
        return noErr;
    }
    return paramErr;
}

static void set_movie(struct controller *s, uint32_t movie, uint32_t port, uint32_t where)
{
    s->movie = qt_movie_of(movie) ? movie : 0;
    s->port = port;
    if (s->movie) place(s, (int16_t)(where & 0xffff), (int16_t)(where >> 16));
}

static int32_t controller_component(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words)
{
    struct controller *s = self->state;
    switch (selector) {
    case kComponentOpenSelect:
        s = calloc(1, sizeof(*s));
        s->self = self->handle;
        s->attached = s->visible = s->drag = s->cursor = 1;
        s->flags = mcFlagSuppressMovieFrame;
        self->state = s;
        s->next = controllers;
        controllers = s;
        return noErr;
    case kComponentCloseSelect:
        for (struct controller **p = &controllers; *p; p = &(*p)->next) {
            if (*p != s) continue;
            *p = s->next;
            break;
        }
        drop_undo(s);
        set_clip(&s->clip, 0);
        set_clip(&s->movie_clip, 0);
        free(s);
        self->state = NULL;
        return noErr;
    case kComponentVersionSelect:
        return 0x00070000;
    case kComponentTargetSelect:
        return noErr;
    case kComponentCanDoSelect:
        if (!words) return 0;
        switch ((int16_t)args[0]) {
        case kComponentOpenSelect:
        case kComponentCloseSelect:
        case kComponentCanDoSelect:
        case kComponentVersionSelect:
        case kMCSetMovieSelect:
        case kMCRemoveAMovieSelect:
        case kMCGetIndMovieSelect:
        case kMCGetInterfaceElementSelect:
        case kMCGetDoActionsProcSelect:
        case kMCRemoveAllMoviesSelect:
        case kMCIsPlayerEventSelect:
        case kMCSetActionFilterSelect:
        case kMCDoActionSelect:
        case kMCSetControllerAttachedSelect:
        case kMCIsControllerAttachedSelect:
        case kMCSetControllerPortSelect:
        case kMCGetControllerPortSelect:
        case kMCSetVisibleSelect:
        case kMCGetVisibleSelect:
        case kMCGetControllerBoundsRectSelect:
        case kMCSetControllerBoundsRectSelect:
        case kMCGetControllerBoundsRgnSelect:
        case kMCGetWindowRgnSelect:
        case kMCMovieChangedSelect:
        case kMCSetDurationSelect:
        case kMCGetCurrentTimeSelect:
        case kMCNewAttachedControllerSelect:
        case kMCDrawSelect:
        case kMCActivateSelect:
        case kMCIdleSelect:
        case kMCKeySelect:
        case kMCClickSelect:
        case kMCEnableEditingSelect:
        case kMCIsEditingEnabledSelect:
        case kMCGetControllerInfoSelect:
        case kMCSetActionFilterWithRefConSelect:
        case kMCPtInControllerSelect:
        case kMCInvalidateSelect:
        case kMCCopySelect:
        case kMCCutSelect:
        case kMCPasteSelect:
        case kMCClearSelect:
        case kMCUndoSelect:
        case kMCPositionControllerSelect:
        case kMCSetClipSelect:
        case kMCGetClipSelect:
        case kMCDrawBadgeSelect:
        case kMCSetUpEditMenuSelect:
        case kMCGetMenuStringSelect:
        case kMCAdjustCursorSelect:
        case kMCAddMovieSegmentSelect:
        case kMCTrimMovieSegmentSelect:
        case kMCSetIdleManagerSelect:
        case kMCSetControllerCapabilitiesSelect:
            return 1;
        }
        return 0;
    }
    if (!s) return badComponentInstance;
    uint32_t a0 = words > 0 ? args[0] : 0, a1 = words > 1 ? args[1] : 0, a2 = words > 2 ? args[2] : 0;
    switch (selector) {
    case kMCSetIdleManagerSelect:
    case kMCSetControllerCapabilitiesSelect:
    case kMCAdjustCursorSelect:
        return noErr;
    case kMCCopySelect:
    case kMCCutSelect:
    case kMCPasteSelect:
    case kMCClearSelect:
    case kMCUndoSelect:
    case kMCAddMovieSegmentSelect:
    case kMCTrimMovieSegmentSelect:
        return edit_movie(s, selector, a0, (uint8_t)a1 != 0);
    case kMCPositionControllerSelect: {
        int16_t area[4];
        if (!a0) return paramErr;
        for (int k = 0; k < 4; ++k) area[k] = (int16_t)gr16(a0 + 2 * (uint32_t)k);
        arrange(s, area, (int32_t)a2);
        for (int k = 0; k < 4 && a1 && !s->attached; ++k) s->bar[k] = (int16_t)gr16(a1 + 2 * (uint32_t)k);
        return noErr;
    }
    case kMCSetClipSelect:
        set_clip(&s->clip, a0);
        set_clip(&s->movie_clip, a1);
        if (s->movie) call_movie("_SetMovieDisplayClipRgn", s->movie, a1);
        return noErr;
    case kMCGetClipSelect:
        if (a0) gw32(a0, copy_region(s->clip));
        if (a1) gw32(a1, copy_region(s->movie_clip));
        return noErr;
    case kMCDrawBadgeSelect: {
        refresh(s);
        const int16_t badge[4] = {(int16_t)(s->box[2] - 21), (int16_t)(s->box[1] + 14), (int16_t)(s->box[2] - 3), (int16_t)(s->box[1] + 29)};
        if (a1) gw32(a1, rect_region(badge));
        return noErr;
    }
    case kMCSetUpEditMenuSelect:
        return set_up_menu(s, (int32_t)a0, a1);
    case kMCGetMenuStringSelect:
        return write_menu_text(s, (int32_t)a0, (int16_t)a1, a2);
    case kMCSetMovieSelect:
        set_movie(s, a0, a1, a2);
        return noErr;
    case kMCNewAttachedControllerSelect:
        s->attached = 1;
        set_movie(s, a0, a1, a2);
        return noErr;
    case kMCRemoveAMovieSelect:
        if (a0 == s->movie) s->movie = 0;
        return noErr;
    case kMCRemoveAllMoviesSelect:
        s->movie = 0;
        return noErr;
    case kMCGetIndMovieSelect:
        return (int32_t)s->movie;
    case kMCGetDoActionsProcSelect:
        if (a0) gw32(a0, bridge_lookup("_s32_do_controller_action"));
        if (a1) gw32(a1, s->self);
        return noErr;
    case kMCGetInterfaceElementSelect:
        if (!a1) return paramErr;
        gw32(a1, (a0 >= 1 && a0 <= 7) || a0 == 128 || a0 == 129 ? element((int)a0) : 0);
        return noErr;
    case kMCIsPlayerEventSelect: {
        uint16_t what = a0 ? gr16(a0) : 0;
        if (!what) idle(s);
        if (what == mouseDown) return mouse_down(s, a0);
        if (what == updateEvt && s->port && gr32(a0 + 2) == qt_toolbox("_GetWindowFromPort", &s->port, 1)) {
            if (!filtered(s, mcActionDraw, gr32(a0 + 2))) update(s);
            return 0;
        }
        return what == keyDown || what == autoKey ? key(s, (int8_t)gr32(a0 + 2), gr16(a0 + 14)) : 0;
    }
    case kMCSetActionFilterSelect:
        s->filter = a0;
        s->filter_with_refcon = 0;
        return noErr;
    case kMCSetActionFilterWithRefConSelect:
        s->filter = a0;
        s->refcon = a1;
        s->filter_with_refcon = 1;
        return noErr;
    case kMCDoActionSelect:
        return do_action(s, (int16_t)a0, a1);
    case kMCSetControllerAttachedSelect:
        if (s->attached) bounds(s, s->bar), s->bar[0] = (int16_t)(s->bar[2] - BAR_HEIGHT);
        s->attached = (uint8_t)a0 != 0;
        return noErr;
    case kMCIsControllerAttachedSelect:
        return s->attached;
    case kMCSetControllerPortSelect:
        s->port = a0;
        s->drawn = 0;
        if (s->movie) qt_toolbox("_SetMovieGWorld", (const uint32_t[]){s->movie, a0, 0}, 3);
        return noErr;
    case kMCGetControllerPortSelect:
        return (int32_t)s->port;
    case kMCSetVisibleSelect:
        s->visible = (uint8_t)a0 != 0;
        return noErr;
    case kMCGetVisibleSelect:
        return s->visible;
    case kMCGetControllerBoundsRectSelect: {
        if (!a0) return paramErr;
        refresh(s);
        int16_t r[4];
        bounds(s, r);
        for (int k = 0; k < 4; ++k) gw16(a0 + 2 * (uint32_t)k, (uint16_t)r[k]);
        return noErr;
    }
    case kMCSetControllerBoundsRectSelect:
        if (!a0) return paramErr;
        for (int k = 0; k < 4; ++k) (s->attached ? s->box : s->bar)[k] = (int16_t)gr16(a0 + 2 * (uint32_t)k);
        if (!s->attached) return noErr;
        s->box[2] = (int16_t)(s->box[2] - bar(s));
        if (s->box[2] < s->box[0]) s->box[2] = s->box[0];
        if (s->movie && s->attached) set_movie_box(s->movie, s->box);
        return noErr;
    case kMCGetControllerBoundsRgnSelect:
    case kMCGetWindowRgnSelect: {
        refresh(s);
        int16_t r[4];
        if (selector == kMCGetWindowRgnSelect) on_screen(s, r);
        else bounds(s, r);
        return (int32_t)rect_region(r);
    }
    case kMCMovieChangedSelect:
        if (!a0 || a0 == s->movie) refresh(s);
        return noErr;
    case kMCSetDurationSelect:
        s->duration = (int32_t)a0;
        return noErr;
    case kMCGetCurrentTimeSelect: {
        struct qt_movie *m = model(s);
        if (a0) gw32(a0, m ? (uint32_t)m->scale : 600);
        return m ? (int32_t)qt_timebase_value(m->timebase, m->scale) : 0;
    }
    case kMCDrawSelect:
        if (!filtered(s, mcActionDraw, a0)) update(s);
        return noErr;
    case kMCActivateSelect:
        filtered(s, (uint8_t)a1 ? mcActionActivate : mcActionDeactivate, 0);
        return noErr;
    case kMCIdleSelect:
        idle(s);
        return noErr;
    case kMCKeySelect:
        return key(s, (int8_t)a0, (int32_t)a1);
    case kMCClickSelect:
        press(s, (int16_t)a1, (int16_t)(a1 >> 16));
        return noErr;
    case kMCEnableEditingSelect:
        s->editing = (uint8_t)a0 != 0;
        return noErr;
    case kMCIsEditingEnabledSelect:
        return s->editing;
    case kMCGetControllerInfoSelect: {
        struct qt_movie *m = model(s);
        if (m && !m->selection_duration) m->selection_time = (int32_t)qt_timebase_value(m->timebase, m->scale);
        if (a0) gw32(a0, (uint32_t)controller_info(s));
        return noErr;
    }
    case kMCPtInControllerSelect: {
        int16_t r[4];
        bounds(s, r);
        int16_t v = (int16_t)(a0 & 0xffff), h = (int16_t)(a0 >> 16);
        int in = s->visible && v >= r[2] - BAR_HEIGHT && v < r[2] && h >= r[1] && h < r[3];
        if (a1) gw8(a1, (uint8_t)in);
        return noErr;
    }
    case kMCInvalidateSelect:
        return noErr;
    case kQTGetComponentPropertyInfoSelect:
    case kQTGetComponentPropertySelect:
    case kQTSetComponentPropertySelect:
        return kQTPropertyNotSupportedErr;
    }
    return badComponentSelector;
}

uint32_t qt_movie_controller_new(uint32_t movie, const int16_t *rect, int32_t flags)
{
    uint32_t instance = qt_open_default(MovieControllerComponentType, 0);
    struct qt_instance *i = qt_instance_of(instance);
    struct controller *s = i ? i->state : NULL;
    if (!s) return 0;
    s->visible = !(flags & mcNotVisible);
    s->badge = (flags & mcWithBadge) != 0;
    s->movie = qt_movie_of(movie) ? movie : 0;
    if (!s->movie) return instance;
    struct qt_movie *m = qt_movie_of(movie);
    s->port = m->gworld;
    if (rect) arrange(s, rect, flags);
    else place(s, 0, 0);
    return instance;
}

int qt_movie_controller_do(uint32_t movie, int16_t action, uint32_t params)
{
    struct controller *s = controllers;
    while (s && s->movie != movie) s = s->next;
    if (!s) return 0;
    if (action) do_action(s, action, params);
    return 1;
}

void qt_movie_controller_dispose(uint32_t controller)
{
    if (qt_instance_of(controller)) qt_close_component(controller);
}

BRIDGE(b_NewMovieController)
{
    int16_t rect[4];
    if (A(c, 1))
        for (int k = 0; k < 4; ++k) rect[k] = (int16_t)gr16(A(c, 1) + 2 * (uint32_t)k);
    R32(c, qt_movie_controller_new(A(c, 0), A(c, 1) ? rect : NULL, (int32_t)A(c, 2)));
}

BRIDGE(b_DisposeMovieController) { qt_movie_controller_dispose(A(c, 0)); }

BRIDGE(b_do_controller_action)
{
    struct qt_instance *i = qt_instance_of(A(c, 0));
    struct controller *s = controllers;
    while (s && s->self != A(c, 0)) s = s->next;
    int32_t result = i && s ? do_action(s, (int16_t)A(c, 1), A(c, 2)) : badComponentInstance;
    if (A(c, 3)) gw8(A(c, 3), result == 1);
    R32(c, result == 1 ? noErr : (uint32_t)result);
}

static const struct bridge_def defs[] = {
    BFN("_s32_do_controller_action", b_do_controller_action),
    BFN("_NewMovieController", b_NewMovieController),
    BFN("_DisposeMovieController", b_DisposeMovieController),
};

void qt_controller_init(void)
{
    qt_register_builtin(MovieControllerComponentType, 0, QT_FOURCC('a', 'p', 'p', 'l'), 0, "Movie Controller",
                        "The standard movie controller", controller_component);
}

void qt_controller_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
