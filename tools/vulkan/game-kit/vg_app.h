/* A phone game: the kit owns the GPU, pacing and lifecycle; the game owns the rest. */
#ifndef VIOLET_GAME_KIT_APP_H
#define VIOLET_GAME_KIT_APP_H
#include "vg.h"
#include "frame_timing.h"
/* Raw events from /dev/violet/events. Touch y counts from below the status icons,
 * in both layouts: a full-screen picture has that point at its row y + VG_SAFE_TOP. */
typedef struct { uint64_t when; uint16_t type, code; int x, y, value; } VgEvent;
enum { VG_TOUCH_DOWN = 1, VG_TOUCH_MOVE = 2, VG_TOUCH_UP = 3, VG_LIFECYCLE = 7 };
enum { VG_FOCUS = 1, VG_BLUR = 2, VG_EXIT = 3, VG_LOW_MEMORY = 4 };

/* All callbacks run on one thread, in order. */
int vg_app_open(void);                   /* load assets, build the first data; nonzero stops */
void vg_app_event(const VgEvent *e);     /* touches */
void vg_app_focus(int focused);          /* pause or resume sound and the clock */
int vg_app_frame(uint64_t now_us);       /* advance and write this frame's data; 1 = leave the app */
void vg_app_close(void);                 /* save */

uint64_t vg_now(void);                   /* monotonic microseconds */
#endif
