#include "../vg_app.h"
void sample_scene(void);
void sample_frame(float);
static uint64_t origin;
int vg_app_open(void) { sample_scene(); origin = vg_now(); return 0; }
void vg_app_event(const VgEvent *e) { (void)e; }
void vg_app_focus(int focused) { (void)focused; }
int vg_app_frame(uint64_t now) { sample_frame((float)(now - origin) * 1e-6f); return 0; }
void vg_app_close(void) {}
