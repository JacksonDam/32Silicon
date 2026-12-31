#ifndef S32_CTL_QD_H
#define S32_CTL_QD_H

#include <CoreGraphics/CoreGraphics.h>
#include <stdint.h>

struct qrgn;
struct ctl_port_state;

struct ctl_cg {
    CGContextRef cg;
    uint32_t port;
    void *priv;
};

struct ctl_port_state *ctl_port_save(uint32_t port);
void ctl_port_restore(struct ctl_port_state *s, uint32_t port);
void ctl_port_state_free(struct ctl_port_state *s);
void ctl_port_clip_to(uint32_t port, const struct qrgn *local);
void ctl_port_get_clip(uint32_t port, struct qrgn *out);
void ctl_port_set_clip(uint32_t port, const struct qrgn *local);
void ctl_port_visible(uint32_t port, struct qrgn *out);
void ctl_port_bounds(uint32_t port, int16_t out[4]);
void ctl_port_reach(uint32_t port, int left, int top);
int ctl_port_valid(uint32_t port);
void ctl_erase_region(uint32_t port, const struct qrgn *local);
CGContextRef ctl_cg_begin(struct ctl_cg *s, uint32_t port, const struct qrgn *clip, int port_clip);
void ctl_cg_end(struct ctl_cg *s);
void ctl_port_fg(uint32_t port, uint16_t out[3]);
void ctl_port_bk(uint32_t port, uint16_t out[3]);
void ctl_port_set_fg(uint32_t port, const uint16_t rgb[3]);
void ctl_port_set_bk(uint32_t port, const uint16_t rgb[3]);
void ctl_port_text(uint32_t port, int16_t *font, int16_t *face, int16_t *size, int16_t *mode);
void ctl_port_text_rgb(uint32_t port, double rgb[3]);
void ctl_port_set_text(uint32_t port, int16_t font, int16_t face, int16_t size, int16_t mode);
void ctl_port_normalize(uint32_t port);
uint32_t ctl_current_port(void);
void ctl_set_current_port(uint32_t port);
void ctl_port_drawn(uint32_t port, const int16_t r[4]);
uint32_t ctl_tile_pixpat(int width, int height, uint32_t *pixels);
void ctl_port_set_bk_pixpat(uint32_t port, uint32_t pp, const uint16_t rgb[3]);
void ctl_port_pattern_origin(uint32_t port, int16_t out[2]);
void ctl_port_set_pen_black(uint32_t port);

#endif
