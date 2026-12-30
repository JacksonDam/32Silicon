#ifndef S32_QD_INTERNAL_H
#define S32_QD_INTERNAL_H

#include "qt_internal.h"

enum {
    P_DEVICE = 0,
    P_PIXMAP = 2,
    P_VERSION = 6,
    P_GRAFVARS = 8,
    P_CHEXTRA = 12,
    P_HFRAC = 14,
    P_RECT = 16,
    P_VIS = 24,
    P_CLIP = 28,
    P_BKPAT = 32,
    P_FG = 36,
    P_BK = 42,
    P_PNLOC = 48,
    P_PNSIZE = 52,
    P_PNMODE = 56,
    P_PNPAT = 58,
    P_FILLPAT = 62,
    P_PNVIS = 66,
    P_TXFONT = 68,
    P_TXFACE = 70,
    P_TXMODE = 72,
    P_TXSIZE = 74,
    P_SPEXTRA = 76,
    P_FGCOLOR = 80,
    P_BKCOLOR = 84,
    P_COLRBIT = 88,
    P_PATSTRETCH = 90,
    P_PICSAVE = 92,
    P_RGNSAVE = 96,
    P_POLYSAVE = 100,
    P_PROCS = 104,
    PORT_RECORD_SIZE = 108,
    GRAFVARS_SIZE = 26,
    PIXPAT_SIZE = 28,
    PIXMAP_RECORD_SIZE = 50,
    GDEVICE_RECORD_SIZE = 62,
};

enum {
    QD_SRC_COPY = 0,
    QD_SRC_OR = 1,
    QD_SRC_XOR = 2,
    QD_SRC_BIC = 3,
    QD_NOT_SRC_COPY = 4,
    QD_NOT_SRC_OR = 5,
    QD_NOT_SRC_XOR = 6,
    QD_NOT_SRC_BIC = 7,
    QD_PAT_COPY = 8,
    QD_PAT_OR = 9,
    QD_PAT_XOR = 10,
    QD_PAT_BIC = 11,
    QD_NOT_PAT_COPY = 12,
    QD_NOT_PAT_OR = 13,
    QD_NOT_PAT_XOR = 14,
    QD_NOT_PAT_BIC = 15,
    QD_BLEND = 32,
    QD_ADD_PIN = 33,
    QD_ADD_OVER = 34,
    QD_SUB_PIN = 35,
    QD_TRANSPARENT = 36,
    QD_ADD_MAX = 37,
    QD_SUB_OVER = 38,
    QD_AD_MIN = 39,
    QD_HILITE = 50,
    QD_DITHER = 64,
};

enum { VERB_FRAME, VERB_PAINT, VERB_ERASE, VERB_INVERT, VERB_FILL };

enum {
    QD_K1_MONO = 0x01,
    QD_K2_INDEXED = 0x02,
    QD_K4_INDEXED = 0x04,
    QD_K1_GRAY = 0x21,
    QD_K2_GRAY = 0x22,
    QD_K4_GRAY = 0x24,
    QD_K16_LE555 = QT_FOURCC('L', '5', '5', '5'),
};

#ifndef __MACERRORS__
enum {
    regionTooBigError = -147,
    pixmapTooDeepErr = -148,
    rgnTooBigErr = -500,
    cNoMemErr = -143,
    noMemForPictPlaybackErr = -145,
    cMatchErr = -150,
    cRangeErr = -153,
    cProtectErr = -154,
    cDevErr = -155,
    cResErr = -156,
    pictInfoIDErr = -11001,
};
#endif

struct qrgn {
    int16_t box[4];
    int len;
    int cap;
    int16_t *data;
};

enum { RGN_UNION, RGN_SECT, RGN_DIFF, RGN_XOR };

void qrgn_init(struct qrgn *r);
void qrgn_free(struct qrgn *r);
void qrgn_clear(struct qrgn *r);
void qrgn_rect(struct qrgn *r, int top, int left, int bottom, int right);
void qrgn_rect16(struct qrgn *r, const int16_t rect[4]);
void qrgn_copy(struct qrgn *dst, const struct qrgn *src);
void qrgn_swap(struct qrgn *a, struct qrgn *b);
int qrgn_empty(const struct qrgn *r);
int qrgn_is_rect(const struct qrgn *r);
int qrgn_equal(const struct qrgn *a, const struct qrgn *b);
void qrgn_op(const struct qrgn *a, const struct qrgn *b, int op, struct qrgn *out);
void qrgn_sect_rect(struct qrgn *r, const int16_t rect[4]);
void qrgn_offset(struct qrgn *r, int dh, int dv);
void qrgn_inset(struct qrgn *r, int dh, int dv);
void qrgn_map(struct qrgn *r, const int16_t from[4], const int16_t to[4]);
int qrgn_contains(const struct qrgn *r, int v, int h);
int qrgn_count_rects(const struct qrgn *r);
int16_t (*qrgn_rects(const struct qrgn *r, int *count))[4];

struct qrgn_builder {
    struct qrgn *r;
    int last;
    int16_t *spans;
    int nspans, capspans;
    int row;
};
void qrgn_begin(struct qrgn_builder *b, struct qrgn *out);
void qrgn_span(struct qrgn_builder *b, int left, int right);
void qrgn_row(struct qrgn_builder *b, int top, int bottom);
void qrgn_end(struct qrgn_builder *b);

struct qcross {
    int n, cap;
    int32_t (*c)[2];
};
int qd_line_column(int h0, int h1, int dv, int k);
void qcross_line(struct qcross *x, int h0, int v0, int h1, int v1);
void qcross_region(struct qcross *x, struct qrgn *out);
void qcross_free(struct qcross *x);

int qd_rgn_read(uint32_t rgn, struct qrgn *out);
int qd_rgn_valid(uint32_t rgn);
int qd_rgn_from_be(const uint8_t *p, uint32_t avail, struct qrgn *out);
uint8_t *qd_rgn_to_be(const struct qrgn *r, uint32_t *size);
int qd_collecting(uint32_t rec);
void qd_collect_region(uint32_t rec, const struct qrgn *shape);
void qd_collect_line(uint32_t rec, int h0, int v0, int h1, int v1);
int32_t qd_rgn_write(uint32_t rgn, const struct qrgn *r);
void qd_rgn_register(void);

void qd_set_error(int32_t err);
int32_t qd_error(void);

void qd_read_rect(uint32_t a, int16_t r[4]);
void qd_write_rect(uint32_t a, const int16_t r[4]);
int qd_rect_empty(const int16_t r[4]);
int16_t qd_clamp16(int32_t v);

uint32_t qd_rec(uint32_t port);
uint32_t qd_current_rec(void);
uint32_t qd_port_of(uint32_t rec);
uint32_t qd_port_pixmap(uint32_t port);
uint32_t *qd_port_open_context(uint32_t port);
int qd_end_page_context(uint32_t port);
int qd_pic_drawn(uint32_t rec, int area[4]);
void qd_pic_origin(uint32_t rec, int dh, int dv);
void qd_pic_state_pen(uint32_t rec);
void qd_port_clip(uint32_t port, struct qrgn *out);
void qd_port_fg_rgb(uint32_t rec, uint16_t out[3]);
void qd_port_bk_rgb(uint32_t rec, uint16_t out[3]);
void qd_port_set_rgb(uint32_t rec, int background, const uint16_t in[3]);
void qd_port_op_rgb(uint32_t rec, int hilite, uint16_t out[3]);
void qd_port_set_op_rgb(uint32_t rec, int hilite, const uint16_t in[3]);
void qd_port_pattern_origin(uint32_t rec, int16_t out[2]);
void qd_port_set_pattern_origin(uint32_t rec, const int16_t in[2]);
uint32_t qd_port_own_pixpat(uint32_t rec, int which);
void qd_global_offset(uint32_t port, int *dh, int *dv);
int qd_window_port(uint32_t port);
uint32_t qd_new_record(uint32_t pixmap, const int16_t rect[4]);
void qd_dispose_record(uint32_t rec);
void qd_refresh_fg_bk(uint32_t rec);

struct qt_pixels;
uint32_t qd_px_get(const struct qt_pixels *p, int x, int y);
void qd_px_put(const struct qt_pixels *p, int x, int y, uint32_t raw);
void qd_px_rgb(const struct qt_pixels *p, uint32_t raw, uint16_t rgb[3]);
uint32_t qd_px_from_rgb(const struct qt_pixels *p, const uint16_t rgb[3]);
int qd_px_bits(const struct qt_pixels *p);
int qd_px_direct(const struct qt_pixels *p);
int qd_format_bits(uint32_t format);
uint32_t qd_ctab_index(uint32_t ctab, const uint16_t rgb[3]);
uint32_t qd_table_match(uint32_t ctab, const uint16_t rgb[3], int res);
void qd_ctab_rgb(uint32_t ctab, uint32_t index, uint16_t rgb[3]);
int qd_ctab_size(uint32_t ctab);

struct qd_blit {
    const struct qt_pixels *src, *dst, *mask;
    const int16_t *sr, *dr, *mr;
    int mode;
    const struct qrgn *clip;
    int deep;
    int colorize;
    uint32_t port;
    uint32_t xfer_port;
};
void qd_run_blit(const struct qd_blit *b);
extern _Thread_local int qd_opaque_blits;
void qd_paint_region(uint32_t port, const struct qrgn *shape, uint32_t pixpat, int mode, int invert);

uint8_t qd_hilite_mode(void);
void qd_hilite_done(void);
void qd_hilite_rgb(uint16_t out[3]);

uint32_t qd_standard_table(int id);
uint32_t qd_new_pixmap(void);
void qd_copy_pixmap(uint32_t src, uint32_t dst);
void qd_dispose_pixmap(uint32_t pm);
void qd_copy_pixpat(uint32_t src, uint32_t dst);
void qd_dispose_pixpat(uint32_t pp);
void qd_port_copy_pixpat(uint32_t rec, int which, uint32_t pp);
uint32_t qd_copy_handle(uint32_t from);
uint32_t qd_new_seed(void);
void qd_color_register(void);
void qd_draw_register(void);
void qd_picture_register(void);
void qd_context_register(void);
void qd_cursor_register(void);
int qd_map_coordinate(int v, int from0, int from1, int to0, int to1);
void qd_classic_rgb(int32_t value, uint16_t out[3]);
void qd_set_pattern_bits(uint32_t rec, int which, const uint8_t bits[8]);
void qd_std_rect(int verb, const int16_t r[4]);
void qd_std_oval(int verb, const int16_t r[4]);
void qd_std_rrect(int verb, const int16_t r[4], int ow, int oh);
void qd_std_arc(int verb, const int16_t r[4], int start, int arc);
void qd_std_poly(int verb, uint32_t poly);
void qd_std_rgn(int verb, uint32_t rgn);
void qd_std_line(int h, int v);
void qd_do_rect(int verb, const int16_t r[4]);
void qd_do_oval(int verb, const int16_t r[4]);
void qd_do_rrect(int verb, const int16_t r[4], int ow, int oh);
void qd_do_arc(int verb, const int16_t r[4], int start, int arc);
void qd_do_poly(int verb, uint32_t poly);
void qd_do_rgn(int verb, uint32_t rgn);
void qd_do_line(int h, int v);
void qd_do_comment(int kind, int size, uint32_t handle);
void qd_do_bits(const struct qt_pixels *src, uint32_t src_bits, const int16_t sr[4], const int16_t dr[4], int mode,
                const struct qrgn *mask, uint32_t mask_rgn);
uint32_t qd_port_proc(uint32_t rec, uint32_t offset, const char *standard);
void qd_std_bits(const struct qt_pixels *src, const int16_t sr[4], const int16_t dr[4], int mode, const struct qrgn *mask);
int qd_pic_recording(uint32_t rec);
void qd_pic_shape(uint32_t rec, int kind, int verb, const int16_t r[4], int a, int b);
void qd_pic_poly(uint32_t rec, int verb, uint32_t poly);
void qd_pic_rgn(uint32_t rec, int verb, uint32_t rgn);
void qd_pic_line(uint32_t rec, int h0, int v0, int h1, int v1);
void qd_pic_bits(uint32_t rec, const struct qt_pixels *src, const int16_t sr[4], const int16_t dr[4], int mode,
                 const struct qrgn *mask);
void qd_std_comment(uint32_t rec, int kind, int size, uint32_t handle);
void qd_std_put_pic(uint32_t rec, const void *bytes, uint32_t n);
void qd_put_pic_bytes(uint32_t rec, const void *bytes, uint32_t n);
void qd_misc_register(void);

#endif
