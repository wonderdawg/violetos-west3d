/* Dead West on the phone. */
#include <pthread.h>
#include "../game-kit/vg_app.h"
#include "host.h"
#include "../game-kit/audio/wa_out.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifndef SAVE /* must be /data/<installed app name> or /data/<name>.*: the system hides every other path */
#define SAVE "/data/west3d.web"
#endif
static uint64_t origin, paused_at;
static char prefs[8192];
static const char *read_prefs(void) {
  FILE *f = fopen(SAVE, "rb");
  if (!f) return NULL;
  size_t n = fread(prefs, 1, sizeof prefs - 1, f);
  fclose(f);
  prefs[n] = 0;
  return n ? prefs : NULL;
}
static void save_prefs(const char *text) {
  if (strlen(text) >= sizeof prefs) return;
  FILE *f = fopen(SAVE ".new", "wb"); /* the old file stays whole until the new one is */
  if (!f) return;
  int bad = fputs(text, f) < 0;
  bad |= fclose(f) != 0;
  if (bad || rename(SAVE ".new", SAVE)) unlink(SAVE ".new");
}
static WaOut *speaker;
/* The system gives an app's threads its second and third core in turn, as they
 * start: the drawing thread, the kit's frame thread, this one, the sound's. A
 * drawing thread never rests while the game runs, so the sound must not get its
 * core: this thread takes that place and does nothing. */
static void *placeholder(void *a) { (void)a; for (;;) pause(); }
static void sound_opened(Wa *w) {
  static int once;
  pthread_t t;
  if (!once++) pthread_create(&t, NULL, placeholder, NULL);
  speaker = wa_out_start(w, 0);
}
static void sound_closed(Wa *w) { (void)w; wa_out_stop(speaker); speaker = NULL; }
#ifdef WEST_BENCH
static int bench(void);
#endif
#ifdef WEST_DEMO
/* The reference's start time and no saves, so every run draws the same frames. */
#define HOST .epoch = 1798000000000.,
#else
#define HOST .epoch = (double)t.tv_sec * 1e3 + (double)(t.tv_nsec / 1000000), .read_prefs = read_prefs, .save_prefs = save_prefs,
#endif
int vg_app_open(void) {
  struct timespec t;
  clock_gettime(CLOCK_REALTIME, &t);
  uint64_t begin = vg_now();
  int bad = west_open(&(WestHost){HOST .sound_opened = sound_opened, .sound_closed = sound_closed});
  origin = vg_now();
  fprintf(stderr, "west: opened in %u ms\n", (unsigned)((origin - begin) / 1000));
#ifdef WEST_BENCH
  if (!bad) bad = bench();
#endif
  return bad;
}
#ifdef WEST_DEMO
/* Plays a recorded session at one simulation step per frame, for measuring the
 * phone on exactly the scenes the reference was captured in. */
extern const char west_demo[], west_demo_end[];
static const char *at;
static int frame, frames, next = -1;
static uint64_t spent, worst;
void vg_app_event(const VgEvent *e) { (void)e; }
void vg_app_focus(int focused) { (void)focused; }
/* The kit's cpu_us starts before its wait for the latest touches. This does not. */
static int by_size(const void *a, const void *b) { uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b; return (x > y) - (x < y); }
static void report(uint32_t took) {
  static uint32_t work[60];
  static char all[8][160]; /* again at the end, for a log that keeps only its last lines */
  static int blocks, used;
  work[(frame - 1) % 60] = took;
  if (frame % 60) return;
  qsort(work, 60, sizeof *work, by_size);
  fprintf(stderr, "vg frames=0 west frame %d: work without waiting p50=%u p95=%u max=%u us\n", frame, work[30], work[57], work[59]);
  if (blocks < 80) used = snprintf(all[blocks / 10] + (blocks % 10 ? used : 0), 24, " %u/%u", work[57] / 100, work[59] / 100) + (blocks % 10 ? used : 0);
  blocks++;
  if (frame + 60 > frames) for (int i = 0; i < 8 && *all[i]; i++) fprintf(stderr, "vg frames=0 west frames from %d: p95/max in 0.1 ms, by 60:%s\n", i * 600, all[i]);
}
int vg_app_frame(uint64_t now) {
  if (!at) { char *p; at = west_demo; frames = (int)strtol(at, &p, 10); next = (int)strtol(p, &p, 10); at = p; }
  while (next == frame) {
    char kind[8];
    float x, y;
    int used;
    if (sscanf(at, "%7s %f %f%n", kind, &x, &y, &used) != 3) break;
    char *p;
    west_touch(kind, x, y);
    next = (int)strtol(at + used, &p, 10);
    if (p == at + used) next = -1;
    at = p;
  }
  int drew = west_step(++frame * (1000. / 60));
  uint64_t took = vg_now() - now;
  report((uint32_t)took);
  spent += took;
  worst = took > worst ? took : worst;
  if (frame % 300 == 0) { fprintf(stderr, "vg frames=0 west demo frame %d: work %u us a frame, worst %u\n", frame, (unsigned)(spent / 300), (unsigned)worst); if (speaker) { WaOutStats s = wa_out_stats(speaker); fprintf(stderr, "vg frames=0 west sound: device %d, %u underruns, %u errors, %.2f%% of a core\n", s.device, s.underruns, s.errors, s.load * 100); } spent = worst = 0; }
  return drew < 0 || frame >= frames;
}
#ifdef WEST_BENCH
/* Processor work alone, without the GPU: runs on any image. */
static int bench(void) {
  while (frame < 1500 && !vg_app_frame(vg_now())) {}
  return 1;
}
#endif
#else
void vg_app_event(const VgEvent *e) {
  static const char *const kinds[] = {[VG_TOUCH_DOWN] = "down", [VG_TOUCH_MOVE] = "move", [VG_TOUCH_UP] = "up"};
  if (e->type >= VG_TOUCH_DOWN && e->type <= VG_TOUCH_UP) west_touch(kinds[e->type], (float)e->x * .5f, (float)e->y * .5f);
}
void vg_app_focus(int focused) {
  if (speaker) wa_out_pause(speaker, !focused);
  if (!focused) { paused_at = vg_now(); west_blur(); west_hide(1); return; }
  origin += vg_now() - paused_at; /* time away does not count */
  west_hide(0);
}
int vg_app_frame(uint64_t now) { return west_step((double)(now - origin) * 1e-3) < 0; }
#endif
void vg_app_close(void) { if (speaker) wa_out_stop(speaker); }
