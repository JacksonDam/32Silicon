#ifndef S32_CFM_H
#define S32_CFM_H

#include <stdint.h>

void *s32_dispatch_queue_host(uint32_t guest);
uint32_t s32_dispatch_queue_guest(void *host);
uint32_t s32_block_copy(uint32_t block);
void s32_block_release(uint32_t block);
void s32_block_invoke(uint32_t block);
/* A host block that runs the program's; invoke gets it first and asks which one it stands for. Block_release it. */
void *s32_host_block(uint32_t guest, void *invoke);
uint32_t s32_host_block_guest(const void *block);

enum { S32_MP_QUEUE = 4, S32_MP_SEMAPHORE = 5, S32_MP_REGION = 8, S32_MP_EVENT = 9 };
int s32_mp_kind(uint32_t id);
int32_t s32_mp_notify_queue(uint32_t id, uint32_t p1, uint32_t p2, uint32_t p3);
int32_t s32_mp_signal(uint32_t id);
int32_t s32_mp_set_event(uint32_t id, uint32_t flags);

void cf_more_register(void);
void cf_net_register(void);
void cg_extra_register(void);
void gl_more_register(void);
void ct_more_register(void);
void unicode_converter_register(void);
void thread_manager_register(void);
void mp_services_register(void);
void cs_misc_register(void);
void fs_extra_register(void);
void directories_register(void);
void keyboard_layouts_register(void);
void ls_open_register(void);

struct s32_pbuffer;
struct cgl_ctx;
struct s32_pbuffer *s32_pbuffer_from_handle(uint32_t handle);
int s32_pbuffer_create(int width, int height, unsigned target, unsigned internal, int max_level, uint32_t *out);
void s32_pbuffer_retain(struct s32_pbuffer *pb);
void s32_pbuffer_release(struct s32_pbuffer *pb);
void s32_pbuffer_describe(struct s32_pbuffer *pb, int *width, int *height, unsigned *target, unsigned *internal,
                          int *max_level);
int s32_pbuffer_bound(struct cgl_ctx *ctx);
void s32_pbuffer_leave(struct cgl_ctx *ctx);
int s32_pbuffer_attach(struct cgl_ctx *ctx, struct s32_pbuffer *pb, unsigned face, int level, int screen);
int s32_pbuffer_get(struct cgl_ctx *ctx, uint32_t *pbuffer, unsigned *face, int *level, int *screen);
int s32_pbuffer_tex_image(struct cgl_ctx *ctx, struct s32_pbuffer *pb, unsigned source);

#endif
