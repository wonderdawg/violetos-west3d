#include "ahead.h"
#include "canvas.h"
#include "pixels.h"
#include "workers.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include "west_run.h"
static struct { atomic_int state; void *data; } items[AHEAD]; /* 0 not begun, 1 being made, 2 made */

/* ---- The menus' engravings ----
 * press.js cuts them from a page the engine draws (menu.rs). What it cuts never
 * changes, but the page is drawn only in its own menu. So a copy of the engine is
 * put there: by the script's commands for the rack, and for the perks, which come
 * after a wave, by writing the two numbers the page looks at. */
enum { PAGE_W = 720, PAGE_H = 1600, PAGES = 1024, PICK = 4, STATE_AT = 1099540, WAVE_AT = 1099464 };
static int engraving(uint32_t *out, int set, const uint8_t *page) {
  int guns = set == 0, w = guns ? RACK_W : PICK_W, h = guns ? RACK_H : PICK_H;
  for (int i = 0; i < (guns ? 9 : 3); i++, out += w * h) {
    int x = (guns ? i == 8 ? 360 : 192 + 336 * (i % 2) : 150) - (w + 1) / 2, y = (guns ? 449 + 228 * (i >> 1) : 548 + 280 * i) - h / 2;
    for (int j = 0; j < h; j++) memcpy(out + j * w, page + ((size_t)(y + j) * PAGE_W + x) * 4, (size_t)w * 4);
    pale_ink((uint8_t *)out, w * h);
    if (guns) for (int j = 0; j < 21; j++) memset(out + j * w, 0, 22 * 4);
    canvas_premultiply(out, w * h);
  }
  return 0;
}
static int page_is(uint8_t *m, int state, int wave) {
  float p[12];
  memcpy(p, m + west_packet(m), sizeof p);
  return p[0] == (float)state && p[2] == (float)wave && p[11] == 0; /* the first gun */
}
static void *icons(int set) {
  static const int waves[] = {1, 3, 6, 9};
  enum { BYTES = (PAGES << 16) + 65536 };
  /* One engine serves all five pages: new memory costs the phone a system call for every 4 KB. */
  static _Atomic(uint8_t *) spare;
  static atomic_int made;
  uint32_t *out = malloc(set ? PICK_W * PICK_H * 3 * 4 : RACK_W * RACK_H * 9 * 4);
  uint8_t *p = atomic_exchange(&spare, NULL), *m;
  if (!p) {
    p = mmap(NULL, BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (p == MAP_FAILED) { free(out); return NULL; }
    west_start(p + 65536, PAGES);
  }
  m = p + 65536;
  int bad = !out;
  if (!bad) {
    west_begin(m, 17);
    west_command(m, 1, 1);
    if (set) { m[STATE_AT] = PICK; memcpy(m + WAVE_AT, &waves[set - 1], 4); }
    else west_command(m, 4, 1);
    bad = !page_is(m, set ? PICK : 3, set ? waves[set - 1] : 1);
    if (bad) fprintf(stderr, "west: the engine's menus have moved\n");
    else engraving(out, set, m + west_panel(m, 0, 0, 0, 1));
  }
  if (atomic_fetch_add(&made, 1) == 4) { munmap(p, BYTES); p = NULL; } /* the last page */
  if ((p = atomic_exchange(&spare, p))) munmap(p, BYTES); /* two were being made at once */
  if (bad) { free(out); out = NULL; }
  return out;
}

static void *plate(int far) {
  uint8_t *art = art_bytes(far ? "ridgePlate" : "plate");
  uint32_t *out = art ? malloc((size_t)PLATE_W * PLATE_H * 4 * 2) : NULL;
  if (out) canvas_plate(out, out + PLATE_W * PLATE_H, art, far);
  free(art);
  return out;
}
static void *make(int i) {
  if (i < A_SAMPLES) return plate(i - A_PLATE);
  if (i == A_SAMPLES) return sounds_samples();
  if (i < A_STAMPS) return icons(i - A_ICONS);
  if (i == A_LETTERS) { uint32_t *px = (uint32_t *)art_bytes("buttons"); if (px) canvas_premultiply(px, SHEET_W * SHEET_H); return px; }
  if (i >= A_WORDS && i < A_SOUNDS) { const uint32_t *sheet = ahead_see(A_LETTERS); return sheet ? canvas_word(i - A_WORDS, sheet) : NULL; }
  if (i < A_SOUNDS) { uint32_t *px = calloc(STAMP_W * STAMP_H, 4); if (px) canvas_stamp(px, i - A_STAMPS); return px; }
  float *pcm = malloc(sounds_frames(i - A_SOUNDS) * sizeof(float));
  if (pcm) sounds_make(i - A_SOUNDS, pcm);
  return pcm;
}
static int need(int i) {
  int none = 0;
  if (!atomic_compare_exchange_strong(&items[i].state, &none, 1)) return 0;
  items[i].data = make(i);
  atomic_store_explicit(&items[i].state, 2, memory_order_release);
  return 1;
}
/* What the opening wants first. The thread stays: the phone gives a core by a
 * thread's place among all that live (app.c), and if it ended, the next one would
 * take its place and move the sound to the drawing thread's core. */
static void *begin(void *unused) {
  (void)unused;
  need(A_PLATE);
  need(A_SAMPLES);
  for (;;) pause();
}
void ahead_open(void) {
  pthread_t thread;
  pthread_attr_t a;
  pthread_attr_init(&a);
  pthread_attr_setstacksize(&a, 1 << 20); /* the engine's, as in workers.c */
  if (!pthread_create(&thread, &a, begin, NULL)) pthread_detach(thread);
  pthread_attr_destroy(&a);
}
/* The rest, on the drawing thread (workers.c). That has a core of its own; a
 * thread of ours would share one with the frames and the sound, and would have
 * to sleep for them. On the phone each sleep waits behind the GPU, for up to a
 * whole draw: a voice half made could keep the game waiting for a fifth of a second. */
int ahead_some(void) {
  enum { FIRST_GUN = A_SOUNDS + THROATS * TAKES };
  /* First the first gun's sounds and the pages, which cannot be made in slices. */
  static const struct { int from, to; } order[] = {{FIRST_GUN, FIRST_GUN + 2 * TAKES}, {A_PLATE + 1, A_PLATE + 2}, {A_ICONS, AHEAD}};
  for (unsigned k = 0; k < sizeof order / sizeof *order; k++)
    for (int i = order[k].from; i < order[k].to; i++) if (need(i)) return 1;
  return 0;
}
const void *ahead_made(int i) { return atomic_load_explicit(&items[i].state, memory_order_acquire) == 2 ? items[i].data : NULL; }
const void *ahead_see(int i) {
  need(i);
  while (atomic_load_explicit(&items[i].state, memory_order_acquire) != 2) worker_pause();
  return items[i].data;
}
void *ahead_take(int i) {
  void *made = (void *)ahead_see(i);
  items[i].data = NULL;
  return made ? made : make(i); /* given away before */
}
