#ifndef S32_FRAME_PACE_H
#define S32_FRAME_PACE_H

#include <stdint.h>

/* The frame limit and V-Sync of the 32Silicon app's settings */
double s32_frame_limit(void); /* frames a second, 0 without a limit */
int s32_vsync(void);          /* 0 never, 1 always, -1 as the program asks */

/* One picture that is shown again and again: a context, or a DrawSprocket display */
struct s32_pace {
    uint64_t due;  /* when the last frame was to be shown */
    uint64_t back; /* when the program went on after it */
    uint64_t work; /* how long it takes to come with the next one */
    int queue;     /* a kqueue + 1 */
};

void s32_pace_turn(struct s32_pace *p, uint64_t period); /* before a frame is shown: until its time has come */
void s32_pace_rest(struct s32_pace *p, uint64_t period); /* after it: until it is time to start with the next one */
void s32_pace_end(struct s32_pace *p);

#endif
