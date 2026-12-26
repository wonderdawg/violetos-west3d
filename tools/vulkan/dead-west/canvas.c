#include "canvas.h"
#include "quick.h"
#include "ahead.h"
#include "pixels.h"
#include "sheets.h"
#include <math.h>
#include <plutovg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "west_run.h"
#ifdef __aarch64__
#include <arm_neon.h>
#endif

enum { COLOR, LINEAR, RADIAL, PATTERN };
typedef struct { int kind, stops; uint32_t color; float v[6], at[6]; uint32_t stop[6]; struct Context *pattern; } Paint;
typedef struct { VgpMatrix m; float alpha, width; Paint fill, stroke; int cap, join, op; } State;
/* Where a paper's bytes may hold ink: left, top, right, bottom. Not known: anywhere. */
typedef struct { int known, box[4]; } Old;
/* One engine picture, or half of one, being drawn by a thread. */
typedef struct { Job job; Picture what; uint32_t *px; Old old; int row, boxed, box[4]; uint32_t *eyes, eye_count; } Part;
/* A picture laid over one that is still being drawn. */
typedef struct { State st; struct Context *from; float v[8]; } Layer;
enum { LAYERS = 6, COVERED = 32 };
typedef struct Context {
  int w, h, screen, lens, depth;
  State st[16];
  uint32_t *px, version;
  /* The title's plate is laid on the same paper again and again, and between that only small
   * pictures: so only what they covered has to be laid again. n < 0: something else was drawn. */
  struct { uint32_t from, version; int n, box[COVERED][4]; } cover;
  int clipped;             /* the script has clipped this paper for good */
  uint32_t name;           /* of this paper alone */
  uint32_t shaded;         /* version + 1 that is known to hold only greys, not all of them solid */
  uint32_t solid;          /* version + 1 whose pixels are known to be all solid */
  int raw;                 /* px is as malloc() gave it, and stands for clear paper: settle() clears it unless a picture covers it all first */
  plutovg_canvas_t *c;     /* made when the script first draws on this paper */
  Cell cell;
  Ink ink;                 /* of version `measured` */
  uint32_t measured;
  /* Work the threads do on this paper: parts, then layers and ink in one job. */
  Part *part[2];
  int parts, layers, finishing;
  Layer layer[LAYERS];
  Job finish;
  int lent;                /* the frame's list or another paper's layer will read px */
  int listed;              /* until the next flush(), in the list `busy` */
  struct Context *next;
  /* The visible canvas clips only to one outline at a time: a headstone's face. */
  int clip_n, clip_depth;
  float clip[64][2];
} Context;
static JSClassID context_class, paint_class;
static JSAtom atom_ctx, atom_data, atom_width, atom_height;
static char problem[160];
const char *canvas_problem(void) { return problem; }
#define FAIL(...) do { if (!*problem) { snprintf(problem, sizeof problem, __VA_ARGS__); fprintf(stderr, "west: %s\n", problem); } } while (0)

/* ---- Values ---- */
static inline double num(JSContext *js, JSValueConst v) { double d = 0; if (JS_VALUE_GET_TAG(v) == JS_TAG_INT) return JS_VALUE_GET_INT(v); JS_ToFloat64(js, &d, v); return d; }
#define F(i) ((float)num(js, argv[i]))
static int hex(char c) { return c <= '9' ? c - '0' : (c | 32) - 'a' + 10; }
static uint32_t parse_color(const char *s) {
  uint32_t v[4] = {0, 0, 0, 255};
  if (*s == '#') {
    size_t n = strlen(++s);
    int wide = n >= 6;
    for (unsigned i = 0; i < n / (wide ? 2 : 1) && i < 4; i++) v[i] = wide ? (uint32_t)(hex(s[2 * i]) * 16 + hex(s[2 * i + 1])) : (uint32_t)hex(s[i]) * 17;
  } else if (!strncmp(s, "rgba(", 5)) {
    float f[4] = {0, 0, 0, 1};
    s += 5;
    for (int i = 0; i < 4; i++) { char *end; f[i] = strtof(s, &end); s = end + (*end == ','); }
    for (int i = 0; i < 3; i++) v[i] = (uint32_t)f[i];
    v[3] = (uint32_t)lrintf(fminf(fmaxf(f[3], 0), 1) * 255);
  } else FAIL("colour %s", s);
  return v[3] << 24 | v[0] << 16 | v[1] << 8 | v[2];
}
/* Colour text is nearly always one of a few constants: remember them by atom. */
static uint32_t color_of(JSContext *js, JSValueConst value) {
  static struct { JSAtom atom; uint32_t color; } known[512];
  JSAtom a = JS_ValueToAtom(js, value);
  unsigned i = a * 2654435761u >> 23;
  if (known[i].atom == a && a != JS_ATOM_NULL) { JS_FreeAtom(js, a); return known[i].color; }
  const char *s = JS_AtomToCString(js, a);
  uint32_t c = s ? parse_color(s) : 0;
  JS_FreeCString(js, s);
  if (known[i].atom) JS_FreeAtom(js, known[i].atom);
  known[i].atom = a; /* keeps the reference */
  known[i].color = c;
  return c;
}
static inline uint32_t over255(uint32_t v) { v += 128; return (v + (v >> 8)) >> 8; }
static inline uint32_t premultiply(uint32_t rgba) { /* straight RGBA bytes to premultiplied BGRA bytes */
  uint32_t a = rgba >> 24, r = rgba & 255, g = rgba >> 8 & 255, b = rgba >> 16 & 255;
  if (a == 255) return 0xff000000 | r << 16 | g << 8 | b;
  if (!a) return 0;
  return a << 24 | over255(r * a) << 16 | over255(g * a) << 8 | over255(b * a);
}
static inline uint32_t straighten(uint32_t p) {
  uint32_t a = p >> 24, r = p >> 16 & 255, g = p >> 8 & 255, b = p & 255;
  if (!a) return 0;
  if (a < 255) { r = (r * 255 + a / 2) / a; g = (g * 255 + a / 2) / a; b = (b * 255 + a / 2) / a; }
  return a << 24 | b << 16 | g << 8 | r;
}

/* The same rounding as premultiply(), sixteen pixels at a time. */
static void premultiply_row(uint32_t *out, const uint8_t *in, int n) {
  int i = 0;
#ifdef __aarch64__
  for (; i + 16 <= n; i += 16) {
    uint8x16x4_t p = vld4q_u8(in + (size_t)i * 4), q;
    uint8x16_t a = p.val[3];
    q.val[3] = a;
    if (!vmaxvq_u8(a)) { memset(out + i, 0, 64); continue; }
    for (int k = 0; k < 3; k++) {
      uint16x8_t l = vmull_u8(vget_low_u8(p.val[k]), vget_low_u8(a)), h = vmull_high_u8(p.val[k], a);
      q.val[2 - k] = vraddhn_high_u16(vraddhn_u16(l, vrshrq_n_u16(l, 8)), h, vrshrq_n_u16(h, 8));
    }
    vst4q_u8((uint8_t *)(out + i), q);
  }
#endif
  for (; i < n; i++) { uint32_t v; memcpy(&v, in + (size_t)i * 4, 4); out[i] = premultiply(v); }
}

/* ---- The frame ----
 * What the script draws on the visible canvas is written down first and drawn
 * when the script is done: by then the threads have finished the pictures. */
enum { T_MATRIX, T_OVER, T_RECT, T_RADIAL, T_POLYGON, T_LINE, T_ELLIPSE, T_BUTT, T_PATH, T_FILL, T_STROKE, T_GRAIN, T_SPRITE, T_DISCARD, TAPE = 1 << 19 };
typedef struct { Context *from; float v[8]; } Sprite;
static uint32_t tape[TAPE]; /* each entry: its kind and size, then its words */
static int tape_n, drawing, painted;
static VgpMatrix sent_m;
static float sent_alpha;
static Finish finish;
static struct { Cell cell; Ink ink; uint32_t *px; int w, h; } grain;
static Context *busy;
static void flush(void);
static void settle(Context *c);
static void discard(Context *c);
static void list(Context *c) { if (!c->listed) { c->listed = 1; c->next = busy; busy = c; } }
static uint32_t *tape_add(int kind, int words) {
  if (tape_n + words + 1 > TAPE) flush();
  uint32_t *t = tape + tape_n;
  *t = (uint32_t)kind << 24 | (uint32_t)words;
  tape_n += 1 + words;
  return t + 1;
}
static void tape_floats(int kind, uint32_t color, const float *v, int n) {
  uint32_t *t = tape_add(kind, 1 + n);
  *t = color;
  memcpy(t + 1, v, (size_t)n * 4);
}
void canvas_frame(void) { drawing = painted = 0; }
static void open_frame(void) {
  if (drawing) return;
  drawing = painted = 1;
  sheets_frame();
  vgp_begin();
  memset(&finish, 0, sizeof finish);
  sent_alpha = -1;
}

/* ---- Work for the threads ---- */
/* Lays `from`, or a part of it, on the paper that c draws. */
static void paste(plutovg_canvas_t *c, const State *st, Context *from, const float *v, int itself) {
  /* Keep filtering inside the source rectangle, as the browser does. */
  int l = (int)floorf(fmaxf(v[0], 0)), t = (int)floorf(fmaxf(v[1], 0)), r = (int)ceilf(fminf(v[0] + v[2], (float)from->w)), b = (int)ceilf(fminf(v[1] + v[3], (float)from->h));
  if (l >= r || t >= b) return;
  uint32_t *copy = NULL, *src = from->px + (size_t)t * from->w + l;
  if (itself) { /* drawing a canvas on itself reads what was there before */
    copy = malloc((size_t)(r - l) * (b - t) * 4);
    for (int y = t; y < b; y++) memcpy(copy + (size_t)(y - t) * (r - l), from->px + (size_t)y * from->w + l, (size_t)(r - l) * 4);
    src = copy;
  }
  plutovg_matrix_t at = {st->m.a, st->m.b, st->m.c, st->m.d, st->m.e, st->m.f};
  plutovg_canvas_set_matrix(c, &at);
  plutovg_canvas_set_opacity(c, st->alpha);
  plutovg_canvas_set_operator(c, (plutovg_operator_t)st->op);
  plutovg_surface_t *part = plutovg_surface_create_for_data((unsigned char *)src, r - l, b - t, (copy ? r - l : from->w) * 4);
  float kx = v[6] / v[2], ky = v[7] / v[3];
  plutovg_matrix_t m = {kx, 0, 0, ky, v[4] + (l - v[0]) * kx, v[5] + (t - v[1]) * ky};
  plutovg_canvas_set_texture(c, part, PLUTOVG_TEXTURE_TYPE_PLAIN, 1, &m);
  plutovg_canvas_fill_rect(c, v[4], v[5], v[6], v[7]);
  plutovg_canvas_set_rgb(c, 0, 0, 0);
  plutovg_surface_destroy(part);
  free(copy);
}
static void lay(Context *c) {
  plutovg_surface_t *s = plutovg_surface_create_for_data((unsigned char *)c->px, c->w, c->h, c->w * 4);
  plutovg_canvas_t *p = plutovg_canvas_create(s);
  for (Layer *l = c->layer; l < c->layer + c->layers; l++) {
    /* field.js rubs the hunter out around the rider, five times over. */
    const Context *from = l->from;
    const Ink *k = &from->ink;
    const VgpMatrix *t = &l->st.m;
    if (l->st.op == PLUTOVG_OPERATOR_DST_OUT && from->measured == from->version && t->a == 1 && !t->b && !t->c && t->d == 1 && !t->e && !t->f
        && !l->v[0] && !l->v[1] && l->v[2] == from->w && l->v[3] == from->h
        && rub_out(c->px, c->w, c->h, from->px, from->w, from->h, (int[]){k->left, k->top, k->left + k->width, k->top + k->height}, l->v + 4, l->st.alpha)) continue;
    paste(p, &l->st, l->from, l->v, 0);
  }
  plutovg_canvas_destroy(p);
  plutovg_surface_destroy(s);
}
static void draw_part(Job *job, uint8_t *m) {
  Part *p = (Part *)job;
  uint32_t *px = p->px + (size_t)p->row * p->what.w;
  quick_into(m, px, p->what.w, p->what.h, p->old.known ? p->old.box : NULL);
  const uint8_t *rgba = m + west_run(m, p->what.call, p->what.arg);
  if (!(p->boxed = quick_done(m, p->box))) premultiply_row(px, rgba, p->what.w * p->what.h);
  if (p->what.call != CALL_FRAME || p->what.arg[0] != -2u) return;
  uint32_t n = west_eye_count(m), *copy = n <= (786432 - WEST_EYES) / 4 ? realloc(p->eyes, n * 4 + 4) : NULL;
  if (copy) { p->eyes = copy; memcpy(copy, m + west_eye_pixels(m), n * 4); }
  p->eye_count = copy ? n : 0;
}
/* A tile of ground: all solid, grey but for a constant of blue (quick_greys()). */
static Ink ground_ink(const uint32_t *px, int w, int h) { return (Ink){.width = w, .height = h, .bytes = 1, .blue = (px[0] & 255) - (px[0] >> 8 & 255)}; }
static void finish_part(Job *job, uint8_t *m) {
  Context *c = (Context *)((char *)job - offsetof(Context, finish));
  (void)m;
  if (c->layers) lay(c);
  else if (c->parts == 1 && c->part[0]->what.call == CALL_DIRT_TILE && c->part[0]->boxed) { c->ink = ground_ink(c->px, c->w, c->h); return; }
  const int *box = c->parts == 1 && c->part[0]->boxed ? c->part[0]->box : NULL; /* what is only rubbed out stays inside it */
  for (Layer *l = c->layer; l < c->layer + c->layers; l++) if (l->st.op != PLUTOVG_OPERATOR_DST_OUT) box = NULL;
  ink_measure_as(&c->ink, c->px, c->w, c->h, box, c->shaded == c->version + 1 ? 2 : 0);
  if (c->parts && c->part[0]->what.call == CALL_LIGHTMAP && c->ink.bytes == 2) c->ink.bytes = 4; /* grey or not, on one sheet: see west_paint */
}
static int start_part(Part **slot, const Picture *what, uint32_t *px, Old old, int row) {
  if (!*slot && !(*slot = calloc(1, sizeof **slot))) return -1;
  Part *p = *slot;
  p->job.run = draw_part;
  p->what = *what; p->px = px; p->old = old; p->row = row;
  job_start(&p->job);
  return 0;
}

/* ---- The ground, ahead of the rider ----
 * A row or column of the ground comes into view all at once: up to six tiles of 384 x 384,
 * more than a frame had time for. So the drawing thread makes those just outside the view
 * when it has nothing to do. What a tile shows depends on four numbers of the engine
 * and on nothing that moves. */
enum { NEAR = 56, GROUNDS = 12, FREE = 0, BUSY, MADE };
typedef struct { uint32_t of[4]; int i, j; } Place;
static struct { atomic_int state; Place at; uint32_t *px; } ground[GROUNDS];
enum { UP = 38 }; /* how far the scene goes on above the page, under the status icons (bundle.cjs) */
static _Atomic uint64_t view[2]; /* the left and top edge, and the width, as whole units; 0 = not in the field */
static Place place_of(const uint8_t *m, int i, int j) {
  Place p = {.i = i, .j = j};
  uint32_t wave;
  memcpy(&p.of[0], m + WEST_SEED, 4); memcpy(&p.of[1], m + WEST_GROUND, 4); memcpy(&wave, m + WEST_WAVE, 4);
  p.of[2] = m[WEST_NIGHTMARE] || wave >= 20;
  return p;
}
/* The twelve tiles that every ride begins with, on ground 1 in wave 1: only the seed changes. It is the clock's
 * time at the last step, so it is known before the finger leaves the button. `coming`: 1 << 32 | the seed, or 0. */
static _Atomic uint64_t coming;
void canvas_coming(int soon, uint32_t seed) {
  const uint64_t to = soon ? 1ull << 32 | seed : 0;
  if (atomic_load_explicit(&coming, memory_order_relaxed) == to) return;
  atomic_store_explicit(&coming, to, memory_order_relaxed);
  if (to) worker_nudge();
}
static void make_ground(uint8_t *m, int k, Place at) {
  int box[4];
  ground[k].at = at;
  quick_into(m, ground[k].px, 384, 384, NULL);
  west_run(m, CALL_DIRT_TILE, (const uint32_t[]){(uint32_t)at.i, (uint32_t)at.j});
  atomic_store_explicit(&ground[k].state, quick_done(m, box) ? MADE : FREE, memory_order_release);
}
static int coming_ground(uint8_t *m, uint32_t seed) {
  for (int n = 0; n < GROUNDS; n++) {
    const Place p = {.of = {seed, 1, m[WEST_NIGHTMARE] != 0}, .i = n / 6 - 1, .j = n % 6 - 3};
    int k = -1, have = 0;
    for (int q = 0; q < GROUNDS && !have; q++) {
      const int state = atomic_load_explicit(&ground[q].state, memory_order_acquire);
      if (state == MADE && !memcmp(&ground[q].at, &p, sizeof p)) have = 1;
      else if (state == FREE || (state == MADE && memcmp(ground[q].at.of, p.of, sizeof p.of))) k = q;
    }
    if (have) continue;
    if (k < 0) return 0;
    int was = atomic_load(&ground[k].state);
    if (was == BUSY || !atomic_compare_exchange_strong(&ground[k].state, &was, BUSY)) return 1; /* just taken */
    if (!ground[k].px && !(ground[k].px = malloc(384 * 384 * 4))) { atomic_store(&ground[k].state, FREE); return 0; }
    uint32_t seed_was, ground_was, wave_was;
    memcpy(&seed_was, m + WEST_SEED, 4); memcpy(&ground_was, m + WEST_GROUND, 4); memcpy(&wave_was, m + WEST_WAVE, 4);
    memcpy(m + WEST_SEED, &p.of[0], 4); memcpy(m + WEST_GROUND, &p.of[1], 4); memcpy(m + WEST_WAVE, &(uint32_t){1}, 4);
    make_ground(m, k, p);
    memcpy(m + WEST_SEED, &seed_was, 4); memcpy(m + WEST_GROUND, &ground_was, 4); memcpy(m + WEST_WAVE, &wave_was, 4);
    return 1;
  }
  return 0;
}
static int tile_of(int v) { return v >= 0 ? v / 192 : -((191 - v) / 192); }
static void look(float x, float y, float width) {
  const int left = (int)floorf(x - width / 2), top = (int)floorf(y - 400 - UP);
  atomic_store_explicit(&view[1], (uint64_t)ceilf(width) + 1, memory_order_relaxed);
  atomic_store_explicit(&view[0], (uint64_t)(uint32_t)left << 32 | (uint32_t)top, memory_order_release);
}
int canvas_ahead(uint8_t *m) {
  const uint64_t at = atomic_load_explicit(&view[0], memory_order_acquire), wide = atomic_load_explicit(&view[1], memory_order_relaxed);
  if (!wide) { const uint64_t soon = atomic_load_explicit(&coming, memory_order_relaxed); return soon ? coming_ground(m, (uint32_t)soon) : 0; }
  const int left = (int)(uint32_t)(at >> 32), top = (int)(uint32_t)at, right = left + (int)wide, bottom = top + UP + 801;
  const int i0 = tile_of(left), i1 = tile_of(right), j0 = tile_of(top), j1 = tile_of(bottom);
#define AWAY(i, j) ({ const int dx = (i) < i0 ? left - 192 * ((i) + 1) : (i) > i1 ? 192 * (i) - right : 0, dy = (j) < j0 ? top - 192 * ((j) + 1) : (j) > j1 ? 192 * (j) - bottom : 0; dx > dy ? dx : dy; })
  int best = NEAR, bi = 0, bj = 0;
  for (int j = tile_of(top - NEAR); j <= tile_of(bottom + NEAR); j++) for (int i = tile_of(left - NEAR); i <= tile_of(right + NEAR); i++) {
    if (i >= i0 && i <= i1 && j >= j0 && j <= j1) continue; /* the script has it */
    const int far = AWAY(i, j);
    if (far >= best) continue;
    const Place p = place_of(m, i, j);
    int have = 0;
    for (int k = 0; k < GROUNDS && !have; k++) have = atomic_load_explicit(&ground[k].state, memory_order_acquire) == MADE && !memcmp(&ground[k].at, &p, sizeof p);
    if (!have) { best = far; bi = i; bj = j; }
  }
  if (best == NEAR) return 0;
  /* An empty place, or one of another ride, or the furthest away, if that is further than the new one. */
  int k = -1, most = best, was = MADE;
  for (int n = 0; n < GROUNDS; n++) {
    const int state = atomic_load(&ground[n].state);
    if (state == FREE) { k = n; was = FREE; break; }
    if (state == BUSY) continue; /* the script looks at it just now */
    const Place p = place_of(m, ground[n].at.i, ground[n].at.j);
    const int far = memcmp(&p, &ground[n].at, sizeof p) ? 1 << 30 : AWAY(p.i, p.j);
    if (far > most) { most = far; k = n; }
  }
#undef AWAY
  if (k < 0) return 0;
  if (!atomic_compare_exchange_strong(&ground[k].state, &was, BUSY)) return 1; /* just taken */
  if (!ground[k].px && !(ground[k].px = malloc(384 * 384 * 4))) { atomic_store(&ground[k].state, FREE); return 0; }
  make_ground(m, k, place_of(m, bi, bj));
  return 1;
}
/* Only this thread takes tiles, and only the drawing thread makes them. */
static int take_ground(Context *c, const Picture *what) {
  if (what->call != CALL_DIRT_TILE || c->c || !engine_own()) return 0;
  atomic_store_explicit(&coming, 0, memory_order_relaxed); /* from here on the script asks for the rest itself */
  const Place p = place_of(engine_own(), (int)what->arg[0], (int)what->arg[1]);
  for (int k = 0; k < GROUNDS; k++) {
    int made = MADE;
    if (atomic_load_explicit(&ground[k].state, memory_order_acquire) != MADE || !atomic_compare_exchange_strong(&ground[k].state, &made, BUSY)) continue;
    const int fits = !memcmp(&ground[k].at, &p, sizeof p);
    if (fits) { uint32_t *px = c->px; c->px = ground[k].px; ground[k].px = px; }
    atomic_store_explicit(&ground[k].state, fits ? FREE : MADE, memory_order_release);
    if (!fits) continue;
    c->ink = ground_ink(c->px, c->w, c->h);
    c->measured = c->version;
    return 1;
  }
  return 0;
}
/* What the script read last (packet() in menu.rs), and the pictures it will want for it. */
static struct { int field, hunter, whole; float dead, x, y, width; } now;
/* The two slowest pictures are started before the script asks, on a spare sheet. */
typedef struct { Context *paper; Picture what; Part *part[2]; uint32_t *px; Old old; int parts; } Guess; /* old: on px */
static Guess guess[2]; /* the hunter; the light */
static enum { NOT_YET, STARTED } guesses;
static Guess *guess_of(const Picture *p) { return p->call == CALL_LIGHTMAP ? &guess[1] : p->call == CALL_FRAME && p->arg[0] == -2u ? &guess[0] : NULL; }
/* The light is worked out row by row, from whole numbers and without the
 * afterglow of shots that a lamp failure shows: two halves are the same. */
static int in_rows(const Picture *p) {
  if (p->call != CALL_LIGHTMAP || !now.whole || p->h < 2) return 0;
  for (int i = 0; i < 5; i += i == 1 ? 3 : 1) { float f = real_of(p->arg[i]); if (f != floorf(f) || fabsf(f) > 1e6f) return 0; }
  return 1;
}
/* Returns how many parts the picture has. */
static int start_picture(Part **part, const Picture *what, uint32_t *px, Old old) {
  Picture a = *what, b = *what;
  if (!in_rows(what)) return !start_part(part, what, px, old, 0);
  a.h /= 2; b.h -= a.h;
  a.arg[3] = (uint32_t)a.h; b.arg[3] = (uint32_t)b.h;
  b.arg[1] = bits_of(real_of(b.arg[1]) + (float)a.h * real_of(b.arg[4]));
  old.known = 0;
  return start_part(part, &a, px, old, 0) || start_part(part + 1, &b, px, old, a.h) ? 0 : 2;
}
static void start_guess(Guess *g) {
  if (!g->paper || (!g->px && !(g->px = malloc((size_t)g->paper->w * g->paper->h * 4)))) return;
  g->parts = start_picture(g->part, &g->what, g->px, g->old);
  g->old.known = 0;
}
uint32_t canvas_packet(uint8_t *m, uint32_t at) {
  const float *p = (const float *)(m + at);
  now.field = p[0] == 1;
  now.hunter = now.field && p[29] != 0;
  now.dead = now.hunter ? p[34] : 0;
  now.x = p[5]; now.y = p[6];
  now.whole = west_outage(m, p[1]) == 0;
  if (!now.field) atomic_store_explicit(&view[1], 0, memory_order_relaxed);
  guesses = NOT_YET;
  guess[0].parts = guess[1].parts = 0;
  return at;
}
void canvas_width(float width) { now.width = width; }
void canvas_field(void) {
  if (guesses == STARTED || !now.field) return;
  guesses = STARTED;
  Picture *hunter = &guess[0].what, *light = &guess[1].what;
  if (now.hunter) { hunter->arg[1] = bits_of(now.dead); start_guess(&guess[0]); }
  /* As field.js finds the corner of its grid; the size and step stay as they were. */
  double step = real_of(light->arg[4]);
  light->arg[0] = bits_of((float)(floor(((double)now.x - (double)now.width / 2 - 28) / step) * step));
  light->arg[1] = bits_of((float)(floor(((double)now.y - 400 - 28) / step) * step));
  start_guess(&guess[1]);
}
uint32_t canvas_eyes(uint8_t *m) {
  Part *p = guess[0].paper ? guess[0].paper->part[0] : NULL;
  if (!p) return 0;
  job_wait(&p->job);
  if (p->eye_count) memcpy(m + WEST_EYES, p->eyes, p->eye_count * 4);
  return p->eye_count;
}
/* ---- The first view of a ride ----
 * Its corn and masts are the same for every ride, whatever its seed: they stand where they
 * always do, and besides the script's numbers they depend only on the game's time and on
 * where the rider and the camera are, at_start[] below. So they are made while the menus
 * are up. If a ride does not begin with two steps of the game, they are not used. */
static const struct { int call; uint32_t arg[6]; } first[] = {
    {CALL_CORN, {0x4287f9ab, 0xc3cbe160, 0x018f3126, 0xbf800000, 0x00000000, 0x3f62d0e6}},
    {CALL_CORN, {0x4291a18d, 0xc3bdc42d, 0x018f4129, 0xbf800000, 0x00000000, 0x3f733333}},
    {CALL_MAST, {0xc329197d, 0xc3b6f4db, 0x43b41823, 0xc127970d}},
    {CALL_CORN, {0x42d3f8e1, 0xc3390000, 0x018efd3b, 0xbf800000, 0x00000000, 0x3f828f5c}},
    {CALL_MAST, {0xc2f20000, 0xc25c0000, 0x43ca0000, 0xc11899e1}},
    {CALL_CORN, {0x42a24e3a, 0xc22eee8d, 0x018f5d4d, 0xbf800000, 0x00000000, 0x3f7633ea}},
    {CALL_CORN, {0x429a0720, 0xc1dcbbef, 0x018f6d50, 0xbf800000, 0x00000000, 0x3f820cd9}},
    {CALL_CORN, {0x432e0b82, 0x42741963, 0x018f095c, 0xbf800000, 0x00000000, 0x3f9851ec}},
    {CALL_CORN, {0x4312e7f8, 0x42a5fc53, 0x018f195f, 0xbf800000, 0x00000000, 0x3f9851ec}},
    {CALL_CORN, {0x4311d788, 0x42ef1092, 0x018f2962, 0xbf800000, 0x00000000, 0x3f9851ec}},
    {CALL_CORN, {0x433029b7, 0x430cad19, 0x018f3965, 0xbf800000, 0x00000000, 0x3f9851ec}},
    {CALL_CORN, {0x435a2fcf, 0x4331a66d, 0x018f4968, 0xbf800000, 0x00000000, 0x3f9851ec}},
    {CALL_MAST, {0xc291cd07, 0x437fe9b5, 0x43bfeb88, 0xc0faffb7}},
    {CALL_CORN, {0x41d1417e, 0x43b2fff5, 0x018f157d, 0xbf800000, 0x00000000, 0x3f75c28f}},
    {CALL_CORN, {0x42019427, 0x43b98488, 0x018f2580, 0xbf800000, 0x00000000, 0x3f6c5f92}},
    {CALL_CORN, {0x42228790, 0x43c6a5cb, 0x018f3583, 0xbf800000, 0x00000000, 0x3f62fc96}},
    {CALL_CORN, {0x424b7af8, 0x43cdf2fc, 0x018f4586, 0xbf800000, 0x00000000, 0x3f599999}},
    {CALL_MAST, {0xc2b0a14e, 0x43ed05a8, 0x43bd9295, 0xc11172ed}},
};
enum { FIRSTS = sizeof first / sizeof *first, WORDS_AT = 1097380 }; /* prepare.py checks that these two calls read nothing else */
static const uint32_t at_start[5] = {0x3c888889, 0, 0xc28e0a3e, 0, 0xc28e0a3e};
static struct { atomic_int state; uint32_t *px, warm; Ink ink; } firsts[FIRSTS];
enum { CORN_BYTES = 392 * 208 * 4, MAST_BYTES = 208 * 448 * 4 };
int canvas_first(uint8_t *m) {
  if (atomic_load_explicit(&view[1], memory_order_relaxed)) return 0; /* in the field */
  for (int i = 0; i < FIRSTS; i++) {
    if (atomic_load_explicit(&firsts[i].state, memory_order_acquire) != FREE) continue;
    const int corn = first[i].call == CALL_CORN, w = corn ? 392 : 208, h = corn ? 208 : 448;
    const uint32_t bytes = corn ? CORN_BYTES : MAST_BYTES;
    if (!firsts[i].px && !(firsts[i].px = malloc(bytes))) return 0;
    if (firsts[i].warm < bytes) { /* new memory, a little at a time */
      const uint32_t n = bytes - firsts[i].warm < 16384 ? bytes - firsts[i].warm : 16384;
      memset((char *)firsts[i].px + firsts[i].warm, 0, n);
      firsts[i].warm += n;
      return 1;
    }
    uint32_t was[5];
    int box[4];
    memcpy(was, m + WORDS_AT, sizeof was);
    memcpy(m + WORDS_AT, at_start, sizeof at_start);
    quick_into(m, firsts[i].px, w, h, NULL);
    west_run(m, first[i].call, first[i].arg);
    memcpy(m + WORDS_AT, was, sizeof was);
    if (!quick_done(m, box)) return 0;
    ink_measure(&firsts[i].ink, firsts[i].px, w, h, box);
    atomic_store_explicit(&firsts[i].state, MADE, memory_order_release);
    return 1;
  }
  return 0;
}
static int take_first(Context *c, const Picture *what) {
  if ((what->call != CALL_CORN && what->call != CALL_MAST) || c->c || !engine_own() || memcmp(engine_own() + WORDS_AT, at_start, sizeof at_start)) return 0;
  for (int i = 0; i < FIRSTS; i++) {
    if (first[i].call != what->call || memcmp(first[i].arg, what->arg, what->call == CALL_CORN ? 24 : 16) || atomic_load_explicit(&firsts[i].state, memory_order_acquire) != MADE) continue;
    uint32_t *px = c->px;
    c->px = firsts[i].px; firsts[i].px = px;
    c->ink = firsts[i].ink;
    c->measured = c->version;
    atomic_store_explicit(&firsts[i].state, FREE, memory_order_release);
    return 1;
  }
  return 0;
}
/* Just after change(c). */
static int draw_picture(Context *c, const Picture *what) {
  if (take_ground(c, what) || take_first(c, what)) return 0;
  Old old = {c->measured == c->version - 1, {c->ink.left, c->ink.top, c->ink.left + c->ink.width, c->ink.top + c->ink.height}};
  Guess *g = guess_of(what);
  if (g && g->parts && g->paper == c && !c->c && !memcmp(&g->what, what, sizeof *what)) {
    for (int i = 0; i < 2; i++) { Part *p = g->part[i]; g->part[i] = c->part[i]; c->part[i] = p; }
    uint32_t *px = g->px;
    g->px = c->px; c->px = px;
    g->old = old;
    c->parts = g->parts;
    g->parts = 0;
    return 0;
  }
  if (g) {
    if (g->paper && (g->paper->w != c->w || g->paper->h != c->h)) { jobs_wait(); free(g->px); g->px = NULL; g->old.known = 0; }
    g->paper = c; g->what = *what;
  }
  c->parts = start_picture(c->part, what, c->px, old);
  return c->parts ? 0 : -1;
}
/* The paper is as it will be drawn: add its layers and find its ink. */
static void finish_paper(Context *c) {
  if (c->raw) settle(c);
  if (c->finishing || (!c->parts && c->measured == c->version)) return;
  Job *j = &c->finish;
  j->run = finish_part;
  j->waits = 0;
  for (int i = 0; i < c->parts; i++) j->after[j->waits++] = &c->part[i]->job;
  for (int i = 0; i < c->layers; i++) {
    Context *from = c->layer[i].from;
    if (!from->finishing || (j->waits && j->after[j->waits - 1] == &from->finish)) continue;
    if (j->waits == JOB_AFTER) { settle(from); continue; }
    j->after[j->waits++] = &from->finish;
  }
  c->measured = c->version;
  c->finishing = 1;
  job_start(j);
}
/* Waits until the threads have finished with this paper. */
static void settle(Context *c) {
  if (c->finishing) job_wait(&c->finish);
  else {
    for (int i = 0; i < c->parts; i++) job_wait(&c->part[i]->job);
    for (int i = 0; i < c->layers; i++) settle(c->layer[i].from);
    if (c->layers) lay(c);
  }
  c->parts = c->layers = c->finishing = 0;
  if (c->raw) { c->raw = 0; memset(c->px, 0, (size_t)c->w * c->h * 4); }
}
/* Before the script changes the paper. */
static void change(Context *c) {
  if (c->lent) flush();
  settle(c);
  c->version++;
  c->cover.n = -1;
}
static void release(Context *c) {
  if (c->c) plutovg_canvas_destroy(c->c);
  free(c->px);
  c->c = NULL; c->px = NULL; c->raw = 0;
  for (Guess *g = guess; g < guess + 2; g++) if (g->paper == c) {
    if (g->parts) jobs_wait();
    free(g->px);
    g->px = NULL; g->old.known = 0; g->paper = NULL; g->parts = 0;
  }
}
static void discard(Context *c) {
  c->raw = 0;
  settle(c);
  sheets_drop(&c->cell);
  release(c);
  for (int i = 0; i < 2; i++) if (c->part[i]) { free(c->part[i]->eyes); free(c->part[i]); }
  free(c);
}
/* The canvas that draws on this paper, with as many saved states as the script has. */
static plutovg_canvas_t *pen(Context *c) {
  if (!c->c) {
    plutovg_surface_t *s = plutovg_surface_create_for_data((unsigned char *)c->px, c->w, c->h, c->w * 4);
    c->c = plutovg_canvas_create(s);
    plutovg_surface_destroy(s); /* the canvas holds it */
    for (int i = 0; i < c->depth; i++) plutovg_canvas_save(c->c);
  }
  return c->c;
}

/* ---- Contexts ---- */
static Context *of(JSValueConst v) { return JS_GetOpaque(v, context_class); }
static void reset(Context *c) {
  memset(c->st, 0, sizeof c->st);
  c->depth = c->clip_n = 0;
  c->st[0].m = (VgpMatrix){1, 0, 0, 1, 0, 0};
  c->st[0].alpha = c->st[0].width = 1;
  c->st[0].fill.color = c->st[0].stroke.color = 0xff000000;
  c->st[0].op = PLUTOVG_OPERATOR_SRC_OVER;
}
static int size_to(Context *c, int w, int h) {
  c->raw = 0;
  change(c);
  release(c);
  c->w = w; c->h = h;
  reset(c);
  c->raw = !c->screen;
  return !c->screen && !(c->px = malloc((size_t)w * h * 4)) ? (c->raw = 0) - 1 : 0;
}
static void context_free(JSRuntime *rt, JSValue v) {
  Context *c = JS_GetOpaque(v, context_class);
  (void)rt;
  if (!c) return;
  /* The frame's list may still hold it, and drops pictures in its own order. */
  if (tape_n || c->listed) { void *p = c; memcpy(tape_add(T_DISCARD, sizeof p / 4), &p, sizeof p); }
  else discard(c);
}
static JSValue context_new(JSContext *js, int w, int h, int screen) {
  if (w < 1 || h < 1 || w > 4096 || h > 4096) return JS_ThrowRangeError(js, "canvas %d x %d", w, h);
  static uint32_t names;
  Context *c = calloc(1, sizeof *c);
  if (c) c->name = ++names;
  if (!c) return JS_ThrowOutOfMemory(js);
  c->screen = screen;
  if (size_to(c, w, h)) { free(c); return JS_ThrowOutOfMemory(js); }
  JSValue v = JS_NewObjectClass(js, (int)context_class);
  JS_SetOpaque(v, c);
  return v;
}
JSValue canvas_picture(JSContext *js, int w, int h, const uint8_t *rgba) {
  JSValue v = context_new(js, w, h, 0);
  Context *c = of(v);
  if (c) { c->raw = 0; premultiply_row(c->px, rgba, w * h); }
  return v;
}
#define S (&c->st[c->depth])
#define FN(name) static JSValue name(JSContext *js, JSValueConst self, int argc, JSValueConst *argv)
#define ENTER Context *c = of(self); if (!c) return JS_ThrowTypeError(js, "not a canvas")

FN(context_create) { return context_new(js, (int)F(0), (int)F(1), JS_ToBool(js, argv[2])); }
FN(context_resize) { ENTER; return size_to(c, (int)F(0), (int)F(1)) ? JS_ThrowOutOfMemory(js) : JS_UNDEFINED; }
FN(save) {
  ENTER;
  if (c->depth == 15) return JS_ThrowRangeError(js, "canvas states");
  c->st[c->depth + 1] = c->st[c->depth];
  c->depth++;
  if (c->c) plutovg_canvas_save(c->c);
  return JS_UNDEFINED;
}
FN(restore) {
  ENTER;
  if (!c->depth) return JS_UNDEFINED;
  if (c->clip_n && c->clip_depth == c->depth) c->clip_n = 0;
  c->depth--;
  if (c->c) plutovg_canvas_restore(c->c);
  return JS_UNDEFINED;
}
static void multiply(Context *c, VgpMatrix q) {
  VgpMatrix p = S->m;
  S->m = (VgpMatrix){p.a * q.a + p.c * q.b, p.b * q.a + p.d * q.b, p.a * q.c + p.c * q.d, p.b * q.c + p.d * q.d,
                     p.a * q.e + p.c * q.f + p.e, p.b * q.e + p.d * q.f + p.f};
}
FN(translate) { ENTER; multiply(c, (VgpMatrix){1, 0, 0, 1, F(0), F(1)}); return JS_UNDEFINED; }
FN(scale) { ENTER; multiply(c, (VgpMatrix){F(0), 0, 0, F(1), 0, 0}); return JS_UNDEFINED; }
FN(rotate) { ENTER; float a = F(0), k = cosf(a), s = sinf(a); multiply(c, (VgpMatrix){k, s, -s, k, 0, 0}); return JS_UNDEFINED; }
FN(transform) { ENTER; multiply(c, (VgpMatrix){F(0), F(1), F(2), F(3), F(4), F(5)}); return JS_UNDEFINED; }
FN(set_transform) { ENTER; S->m = (VgpMatrix){F(0), F(1), F(2), F(3), F(4), F(5)}; return JS_UNDEFINED; }
FN(reset_transform) { ENTER; S->m = (VgpMatrix){1, 0, 0, 1, 0, 0}; return JS_UNDEFINED; }

/* ---- Paints ---- */
static void paint_free(JSRuntime *rt, JSValue v) { (void)rt; free(JS_GetOpaque(v, paint_class)); }
static JSValue gradient(JSContext *js, int kind, int n, JSValueConst *argv) {
  Paint *p = calloc(1, sizeof *p);
  if (!p) return JS_ThrowOutOfMemory(js);
  p->kind = kind;
  for (int i = 0; i < n; i++) p->v[i] = F(i);
  JSValue v = JS_NewObjectClass(js, (int)paint_class);
  JS_SetOpaque(v, p);
  return v;
}
FN(linear_gradient) { return gradient(js, LINEAR, 4, argv); }
FN(radial_gradient) { return gradient(js, RADIAL, 6, argv); }
FN(add_stop) {
  Paint *p = JS_GetOpaque(self, paint_class);
  if (!p || p->stops == 6) return JS_ThrowRangeError(js, "gradient stops");
  p->at[p->stops] = F(0);
  p->stop[p->stops++] = color_of(js, argv[1]);
  return JS_UNDEFINED;
}
static Context *picture(JSContext *js, JSValueConst image) {
  JSValue v = JS_GetProperty(js, image, atom_ctx);
  Context *c = of(v);
  JS_FreeValue(js, v); /* the canvas object still holds it */
  if (!c) FAIL("drawing something that is not a canvas");
  return c;
}
FN(pattern) {
  Paint *p = calloc(1, sizeof *p);
  if (!p) return JS_ThrowOutOfMemory(js);
  p->kind = PATTERN;
  p->pattern = picture(js, argv[0]); /* the grain sheet lives as long as the game */
  JSValue v = JS_NewObjectClass(js, (int)paint_class);
  JS_SetOpaque(v, p);
  return v;
}
static void set_paint(JSContext *js, Paint *p, JSValueConst v) {
  Paint *g = JS_IsObject(v) ? JS_GetOpaque(v, paint_class) : NULL;
  if (g) *p = *g;
  else { p->kind = COLOR; p->color = color_of(js, v); }
}
enum { P_FILL, P_STROKE, P_WIDTH, P_CAP, P_JOIN, P_ALPHA, P_OP };
static JSValue get_state(JSContext *js, JSValueConst self, int magic) {
  ENTER;
  return magic == P_ALPHA ? JS_NewFloat64(js, S->alpha) : magic == P_WIDTH ? JS_NewFloat64(js, S->width) : JS_UNDEFINED;
}
static JSValue set_state(JSContext *js, JSValueConst self, JSValueConst v, int magic) {
  ENTER;
  if (magic == P_FILL) set_paint(js, &S->fill, v);
  else if (magic == P_STROKE) set_paint(js, &S->stroke, v);
  else if (magic == P_WIDTH || magic == P_ALPHA) {
    double d = num(js, v);
    /* As in the browser, values outside the range are ignored. */
    if (magic == P_WIDTH) { if (d > 0 && isfinite(d)) S->width = (float)d; }
    else if (d >= 0 && d <= 1) S->alpha = (float)d;
  } else {
    const char *s = JS_ToCString(js, v);
    if (!s) return JS_EXCEPTION;
    int round = !strcmp(s, "round");
    if (magic == P_CAP) S->cap = round ? PLUTOVG_LINE_CAP_ROUND : PLUTOVG_LINE_CAP_BUTT;
    if (magic == P_JOIN) S->join = round ? PLUTOVG_LINE_JOIN_ROUND : !strcmp(s, "bevel") ? PLUTOVG_LINE_JOIN_BEVEL : PLUTOVG_LINE_JOIN_MITER;
    if (magic == P_OP) S->op = !strcmp(s, "source-over") ? PLUTOVG_OPERATOR_SRC_OVER : !strcmp(s, "source-in") ? PLUTOVG_OPERATOR_SRC_IN
        : !strcmp(s, "source-atop") ? PLUTOVG_OPERATOR_SRC_ATOP : !strcmp(s, "destination-out") ? PLUTOVG_OPERATOR_DST_OUT : -1;
    if (magic == P_OP && S->op < 0) { FAIL("blend %s", s); S->op = PLUTOVG_OPERATOR_SRC_OVER; }
    if (c->screen && S->op != PLUTOVG_OPERATOR_SRC_OVER) FAIL("blend mode on the visible canvas");
    JS_FreeCString(js, s);
  }
  return JS_UNDEFINED;
}

/* ---- Paths: one at a time, in the units current when it was built ---- */
enum { MOVE, LINE, QUAD, CUBIC, ARC, ELLIPSE, RECT, CLOSE };
static const uint8_t path_args[] = {2, 2, 4, 6, 5, 5, 4, 0};
typedef struct { uint8_t op; float v[6]; } Step;
static Step path[8192];
static int path_n;
static Context *path_owner;
static void add(Context *c, int op, JSContext *js, int n, JSValueConst *argv) {
  if (path_owner != c || path_n == 8192) { FAIL("path of another canvas, or too long"); return; }
  path[path_n].op = (uint8_t)op;
  for (int i = 0; i < n; i++) path[path_n].v[i] = F(i);
  path_n++;
}
FN(begin_path) { ENTER; path_owner = c; path_n = 0; return JS_UNDEFINED; }
FN(close_path) { ENTER; add(c, CLOSE, js, 0, argv); return JS_UNDEFINED; }
FN(move_to) { ENTER; add(c, MOVE, js, 2, argv); return JS_UNDEFINED; }
FN(line_to) { ENTER; add(c, path_n ? LINE : MOVE, js, 2, argv); return JS_UNDEFINED; }
FN(quad_to) { ENTER; add(c, QUAD, js, 4, argv); return JS_UNDEFINED; }
FN(cubic_to) { ENTER; add(c, CUBIC, js, 6, argv); return JS_UNDEFINED; }
FN(arc) { ENTER; add(c, ARC, js, 5, argv); return JS_UNDEFINED; }
FN(ellipse) { ENTER; add(c, ELLIPSE, js, 5, argv); return JS_UNDEFINED; }
FN(rect) { ENTER; add(c, RECT, js, 4, argv); return JS_UNDEFINED; }

/* ---- Drawing what was written down ---- */
static void play_path(const uint32_t *t, const uint32_t *end) {
  vgp_path();
  while (t < end) {
    int op = (int)*t++;
    const float *v = (const float *)t;
    t += path_args[op];
    switch (op) {
      case MOVE: vgp_move(v[0], v[1]); break;
      case LINE: vgp_to(v[0], v[1]); break;
      case QUAD: vgp_quad(v[0], v[1], v[2], v[3]); break;
      case CUBIC: vgp_cubic(v[0], v[1], v[2], v[3], v[4], v[5]); break;
      case ARC: vgp_arc(v[0], v[1], v[2], v[2], 0, v[3], v[4]); break;
      case RECT: vgp_move(v[0], v[1]); vgp_to(v[0] + v[2], v[1]); vgp_to(v[0] + v[2], v[1] + v[3]); vgp_to(v[0], v[1] + v[3]); vgp_close(); break;
      case CLOSE: vgp_close(); break;
      case ELLIPSE: vgp_move(v[0] + v[2] * cosf(v[4]), v[1] + v[2] * sinf(v[4])); vgp_arc(v[0], v[1], v[2], v[3], v[4], 0, 6.2831853f); vgp_close(); break;
    }
  }
}
static void play_sprite(const Sprite *s) {
  Context *from = s->from;
  const float *v = s->v;
  int state = sheets_place(&from->cell, from->px, from->w, &from->ink, from->version);
  if (state < 0) FAIL("no room for a %d x %d picture", from->w, from->h);
  if (state) return;
  /* Outside the ink the picture is clear, so draw only the part that holds it. */
  const Ink *k = &from->cell.ink;
  float l = fmaxf(v[0], (float)k->left), t = fmaxf(v[1], (float)k->top), r = fminf(v[0] + v[2], (float)(k->left + k->width)), b = fminf(v[1] + v[3], (float)(k->top + k->height));
  if (l >= r || t >= b) return;
  float kx = v[6] / v[2], ky = v[7] / v[3];
  vgp_blue(k->blue);
  VgpMatrix m = vgp_matrix();
  int whole = l == k->left && t == k->top && r == k->left + k->width && b == k->top + k->height;
  int parts = m.b == 0 && m.c == 0 ? k->runs : 0; /* turned, the cuts could leave cracks */
  for (int i = 0; i < (parts ? parts : 1); i++) {
    float l1 = l, t1 = t, r1 = r, b1 = b;
    if (parts) {
      l1 = fmaxf(l, (float)(k->left + k->run[i].x0)); r1 = fminf(r, (float)(k->left + k->run[i].x1));
      t1 = fmaxf(t, (float)(k->top + k->run[i].y0)); b1 = fminf(b, (float)(k->top + k->run[i].y1));
      if (l1 >= r1 || t1 >= b1) continue;
    }
    vgp_bordered(whole);
    vgp_sprite((unsigned)from->cell.image, 0xffffffff, v[4] + (l1 - v[0]) * kx, v[5] + (t1 - v[1]) * ky, (r1 - l1) * kx, (b1 - t1) * ky,
               l1 - k->left, t1 - k->top + from->cell.y, r1 - k->left, b1 - k->top + from->cell.y);
  }
}
/* Draws the list so far. Afterwards no paper is lent or waiting for a layer. */
static void flush(void) {
  jobs_wait();
  for (; busy; busy = busy->next) { settle(busy); busy->lent = busy->listed = 0; }
  for (int i = 0, words; i < tape_n; i += 1 + words) {
    const uint32_t *t = tape + i + 1;
    const float *v = (const float *)t;
    Sprite s;
    words = (int)(tape[i] & 0xffffff);
    switch (tape[i] >> 24) {
      case T_MATRIX: { VgpMatrix m; memcpy(&m, t, sizeof m); vgp_set_matrix(m); vgp_alpha(v[6]); break; }
      case T_OVER: vgp_over(); break;
      case T_RECT: vgp_rect(t[0], v[1], v[2], v[3], v[4]); break;
      case T_RADIAL: vgp_radial(v[0], v[1], v[2], t[5], v[3], t[6], v[4], t[7], t[8]); break;
      case T_POLYGON: vgp_polygon(t[0], v + 1, (unsigned)(words - 1) / 2); break;
      case T_LINE: vgp_polyline(t[0], v[1], v + 2, (unsigned)(words - 2) / 2, 0); break;
      case T_ELLIPSE: vgp_ellipse(t[0], v[1], v[2], v[3], v[4], v[5]); break;
      case T_BUTT: vgp_butt(t[0], v[1], v[2], v[3], v[4], v[5], v[6]); break;
      case T_PATH: play_path(t, t + words); break;
      case T_FILL: vgp_fill(t[0]); break;
      case T_STROKE: vgp_stroke(t[0], v[1]); break;
      case T_GRAIN:
        if (sheets_place(&grain.cell, grain.px, grain.w, &grain.ink, 1)) FAIL("no room for the grain");
        else vgp_tiled((unsigned)grain.cell.image, 0xffffffff, v[1], v[2], v[3], v[4], 1, (float)grain.cell.y + 1, (float)grain.w - 2, (float)grain.h - 2);
        break;
      case T_SPRITE: memcpy(&s, t, sizeof s); play_sprite(&s); break;
      case T_DISCARD: { Context *c; memcpy(&c, t, sizeof c); discard(c); break; }
    }
  }
  tape_n = 0;
}
int canvas_finish(int grey) {
  flush();
  if (now.field) { look(now.x, now.y, now.width); worker_nudge(); } /* not sooner: the pictures of this frame come first */
  if (!painted) return 0;
  painted = drawing = 0;
  /* Paint straight to the screen unless the last pass has something to change. */
  int copy = grey || finish.haze > 0;
  if (copy && !finish.haze) vgp_over();
  finish.under[3] = finish.over[3] = 1;
  if (copy) { vgp_veil(0, finish.under); vgp_veil(1, finish.over); }
  if (finish.width > SMALL_W || finish.height > SMALL_H) FAIL("bent copy of %g x %g", finish.width, finish.height);
  if (!grey) for (int i = 0; i < 4; i++) { /* one colour does for both */
    finish.under[i] = finish.under[i] * finish.over[3] + (i < 3 ? finish.over[i] : 0);
    finish.over[i] = i == 3;
  }
  unsigned lost = vgp_end();
  if (lost) FAIL("%u shapes did not fit", lost);
  finish.grey = (float)grey;
  vg_set_draw(D_COPY, 0, copy ? 6 * (finish.haze > 0 ? STRIPS + 1 : 1) : 0, 0, 1);
  Finish *out = vg_region(R_FINISH);
  if (memcmp(out, &finish, sizeof finish)) { *out = finish; vg_region_dirty(R_FINISH, 0, sizeof finish); }
  return *problem ? -1 : 1;
}


/* ---- The CPU side ---- */
static plutovg_color_t to_color(uint32_t c) { return (plutovg_color_t){(c >> 16 & 255) / 255.f, (c >> 8 & 255) / 255.f, (c & 255) / 255.f, (c >> 24) / 255.f}; }
static void ready(Context *c, const Paint *p) {
  plutovg_matrix_t m = {S->m.a, S->m.b, S->m.c, S->m.d, S->m.e, S->m.f};
  change(c);
  plutovg_canvas_set_matrix(pen(c), &m);
  plutovg_canvas_set_opacity(c->c, S->alpha);
  plutovg_canvas_set_operator(c->c, (plutovg_operator_t)S->op);
  plutovg_canvas_set_line_width(c->c, S->width);
  plutovg_canvas_set_line_cap(c->c, (plutovg_line_cap_t)S->cap);
  plutovg_canvas_set_line_join(c->c, (plutovg_line_join_t)S->join);
  if (!p) return;
  if (p->kind == COLOR) { plutovg_color_t k = to_color(p->color); plutovg_canvas_set_color(c->c, &k); return; }
  if (p->kind == PATTERN) { FAIL("pattern on paper"); return; }
  plutovg_gradient_stop_t stops[6];
  for (int i = 0; i < p->stops; i++) stops[i] = (plutovg_gradient_stop_t){p->at[i], to_color(p->stop[i])};
  if (p->kind == LINEAR) plutovg_canvas_set_linear_gradient(c->c, p->v[0], p->v[1], p->v[2], p->v[3], PLUTOVG_SPREAD_METHOD_PAD, stops, p->stops, NULL);
  else plutovg_canvas_set_radial_gradient(c->c, p->v[3], p->v[4], p->v[5], p->v[0], p->v[1], p->v[2], PLUTOVG_SPREAD_METHOD_PAD, stops, p->stops, NULL);
}
static void trace_steps(plutovg_canvas_t *c, const Step *s, int n) {
  plutovg_canvas_new_path(c);
  for (const Step *end = s + n; s < end; s++) {
    const float *v = s->v;
    switch (s->op) {
      case MOVE: plutovg_canvas_move_to(c, v[0], v[1]); break;
      case LINE: plutovg_canvas_line_to(c, v[0], v[1]); break;
      case QUAD: plutovg_canvas_quad_to(c, v[0], v[1], v[2], v[3]); break;
      case CUBIC: plutovg_canvas_cubic_to(c, v[0], v[1], v[2], v[3], v[4], v[5]); break;
      case ARC: plutovg_canvas_arc(c, v[0], v[1], v[2], v[3], v[4], 0); break;
      case RECT: plutovg_canvas_rect(c, v[0], v[1], v[2], v[3]); break;
      case CLOSE: plutovg_canvas_close_path(c); break;
      case ELLIPSE: {
        plutovg_path_t *p = plutovg_path_create();
        plutovg_matrix_t m;
        plutovg_matrix_init_rotate(&m, v[4]);
        m.e = v[0]; m.f = v[1];
        plutovg_path_add_ellipse(p, 0, 0, v[2], v[3]);
        plutovg_path_transform(p, &m);
        plutovg_canvas_add_path(c, p);
        plutovg_path_destroy(p);
      }
    }
  }
}

static void trace(plutovg_canvas_t *c) { trace_steps(c, path, path_n); }

/* ---- Pictures made ahead (ahead.c) ---- */
void canvas_premultiply(uint32_t *px, int n) { premultiply_row(px, (const uint8_t *)px, n); }
void canvas_plate(uint32_t *base, uint32_t *ink, uint8_t *scan, int far) {
  enum { W = 1140, H = 2400, N = PLATE_W * PLATE_H };
  Context from = {.w = W, .h = H, .px = (uint32_t *)scan};
  canvas_premultiply(from.px, W * H);
  memset(base, 0, N * 4);
  memset(ink, 0, N * 4);
  plutovg_surface_t *s = plutovg_surface_create_for_data((unsigned char *)base, PLATE_W, PLATE_H, PLATE_W * 4);
  plutovg_canvas_t *c = plutovg_canvas_create(s);
  paste(c, &(State){.m = {1, 0, 0, 1, 0, 0}, .alpha = 1, .op = PLUTOVG_OPERATOR_SRC_OVER}, &from, (float[]){0, 0, W, H, 0, 0, PLATE_W, PLATE_H}, 0);
  plutovg_canvas_destroy(c);
  plutovg_surface_destroy(s);
  for (int i = 0; i < N; i++) base[i] = straighten(base[i]);
  cut_plate((uint8_t *)base, (uint8_t *)ink, far);
  canvas_premultiply(base, N);
  canvas_premultiply(ink, N);
}
/* The words on the buttons, which bundle.cjs takes from here: buttons.js
 * inscription() stamps each letter nine times. A page of new words held a frame
 * for 33 ms. Any other word is still made there. width: action()'s. */
static const struct { const char *text; int height, width, inverse; } words[] = {
    {"RIDE OUT", 32, 284, 0}, {"RIDE OUT", 32, 284, 1}, {"RIDE AGAIN", 25, 268, 0}, {"RIDE ON", 25, 268, 0}, {"TITLE", 21, 172, 0},
    {"CHANGE GUN", 25, 268, 0}, {"RESUME", 28, 268, 0}, {"END RIDE", 21, 201, 0}, {"BACK", 23, 220, 0}, {"RESUME", 23, 220, 0},
#define GUN(name) {name, 16, 161, 0}
    GUN("MAGNUM"), GUN("TOMMY GUN"), GUN("R5"), GUN("BLUNDERBUSS"), GUN("BAR"), GUN("TWIN REVOLVERS"), GUN("MINIGUN"), GUN("FLAMETHROWER"), GUN("ROCKET LAUNCHER"),
#define PERK(name) {name, 21, 198, 0}
    PERK("FAST RELOAD"), PERK("MORE DAMAGE"), PERK("RAPID FIRE"), PERK("PIERCE"), PERK("HEAL"), PERK("HORSE"), PERK("LONG REACH"), PERK("QUICK FEET"), PERK("DOUBLE SHOT"),
    PERK("EXTRA LIFE"), PERK("HEAVY HITS"), PERK("EXTRA AMMO")};
#undef PERK
#undef GUN
enum { WORDS_MADE = sizeof words / sizeof *words };
_Static_assert(WORDS_MADE <= WORDS, "ahead.h has too few places for the words");
static double units(char k) {
  static const struct { char k; double w; } wide[] = {{'D', .61}, {'E', .53}, {'A', .53}, {'W', .85}, {'S', .5}, {'T', .58}, {'I', .13}, {'J', .45}, {'M', .74}, {'O', .55}, {'N', .57}, {' ', .32}, {'1', .34}};
  for (unsigned i = 0; i < sizeof wide / sizeof *wide; i++) if (wide[i].k == k) return wide[i].w;
  return .51;
}
static double word_size(int index, double *length, double *gap, int *w, int *h) {
  _Pragma("STDC FP_CONTRACT OFF")
  const char *text = words[index].text;
  *gap = strcmp(text, "RIDE OUT") ? .11 : .138;
  *length = -*gap;
  for (const char *k = text; *k; k++) *length = *length + units(*k) + *gap;
  const double span = fmin(*length * words[index].height, words[index].width * .59);
  *w = (int)ceil(span * 3 + 12); *h = (int)ceil(words[index].height * 3.84 + 8);
  return span;
}
uint32_t *canvas_word(int index, const uint32_t *sheet) {
  _Pragma("STDC FP_CONTRACT OFF")
  if (index >= WORDS_MADE) return NULL;
  double length, gap;
  Context *c = calloc(1, sizeof *c), from = {.w = SHEET_W, .h = SHEET_H, .px = (uint32_t *)(uintptr_t)sheet};
  if (!c) return NULL;
  const double span = word_size(index, &length, &gap, &c->w, &c->h);
  uint32_t *px = c->px = calloc((size_t)c->w * c->h, 4);
  if (!px) { free(c); return NULL; }
  const char *text = words[index].text;
  const int height = words[index].height;
  reset(c);
  multiply(c, (VgpMatrix){1, 0, 0, 1, 6, (float)(c->h * .5)});
  multiply(c, (VgpMatrix){(float)(span * 3 / length), 0, 0, (float)(height * 3), 0, 0});
  const double weight = fmax(.3, 1.37 - height * .029);
  for (int i = 0; text[i]; i++) {
    const char k = text[i];
    const double w = units(k);
    const int at = k >= 'A' && k <= 'Z' ? k - 'A' : k >= '0' && k <= '9' ? 26 + k - '0' : -1;
    if (at >= 0) {
      const double size = 1 + .038 * sin(i * 2.24 + k);
      const State kept = *S;
      multiply(c, (VgpMatrix){1, 0, 0, 1, (float)(w * .5), (float)(.022 * cos(i * 8))});
      const float a = (float)((i % 3 - 1) * .026 - .035), C = cosf(a), Z = sinf(a);
      multiply(c, (VgpMatrix){C, Z, -Z, C, 0, 0});
      for (volatile int z = 0; z < 9; z++) { /* volatile: the phone's own cos(), not the compiler's */
        const double b = z * 3.141592653589793 / 4, r = z == 8 ? 0 : weight / (3 * height);
        S->alpha = (float)(strchr("DEAWST", k) ? z == 8 ? .88 : .32 : .96);
        worker_breath();
        ready(c, NULL);
        paste(c->c, S, &from, (float[]){(float)(2 + 96 * (at % 10)), (float)(282 + 160 * (at / 10)), 92, 156, (float)(-w / 2 + r * cos(b)), (float)(-size / 2 + r * sin(b)), (float)w, (float)size}, 0);
      }
      *S = kept;
    }
    multiply(c, (VgpMatrix){1, 0, 0, 1, (float)(w + gap), 0});
  }
  S->m = (VgpMatrix){1, 0, 0, 1, 0, 0};
  S->op = PLUTOVG_OPERATOR_SRC_IN;
  ready(c, &(Paint){.kind = COLOR, .color = words[index].inverse ? 0xfffafafa : 0xff101010});
  plutovg_canvas_fill_rect(c->c, 0, 0, (float)c->w, (float)c->h);
  if (c->c) plutovg_canvas_destroy(c->c);
  free(c);
  return px;
}
/* The same numbers and strokes as the script, in the same order. */
static double roll(uint32_t *n) { *n = *n * 1664525u + 1013904223u; return *n / 4294967296.; }
static void stamp_fill(Context *c, uint32_t color, const Step *s, int n) {
  Paint p = {.kind = COLOR, .color = color};
  ready(c, &p);
  trace_steps(c->c, s, n);
  plutovg_canvas_fill(c->c);
}
static void blot(Context *c, uint32_t color, double x, double y, double w, double h, double turn) {
  stamp_fill(c, color, &(Step){ELLIPSE, {(float)x, (float)y, fabsf((float)w), fabsf((float)h), (float)turn}}, 1);
}
void canvas_stamp(uint32_t *px, int index) {
  Context *c = calloc(1, sizeof *c);
  if (!c) return;
  c->w = STAMP_W; c->h = STAMP_H; c->px = px;
  reset(c);
  S->cap = PLUTOVG_LINE_CAP_ROUND; S->join = PLUTOVG_LINE_JOIN_ROUND;
  multiply(c, (VgpMatrix){1.25f, 0, 0, 1.25f, 0, 0});
  multiply(c, (VgpMatrix){1, 0, 0, 1, 62, 52});
  uint32_t n = 51984u + (uint32_t)index * 451u;
#define R() roll(&n)
  const double PI = 3.141592653589793;
  double contour[128][2];
  for (int j = 0; j < 128; j++) {
    const double a = j * PI / 64, u = 14 + 3.1 * sin(5 * a + index) + 2 * sin(a * 9) + 1.6 * cos(a * 13) + R() * 3;
    contour[j][0] = (u + 6) * cos(a) + 5 * sin(a * 3); contour[j][1] = u * .68 * sin(a);
  }
  for (int i = 0; i < 25; i++) {
    worker_breath();
    const double a = (R() - .48) * (i < 16 ? 1.52 : 6.28), l = 16 + 55 * pow(R(), 2);
    const double x = l * cos(a), y = l * .6 * sin(a), size = .23 + R() * 1.39, tip = .04 + R() * .45, bend = R() * 5 - 2.5;
    const double tx = x * .48, ty = y * .48 + bend;
    Paint red = {.kind = COLOR, .color = parse_color("#65132654")};
    S->width = (float)(tip + .43);
    ready(c, &red);
    trace_steps(c->c, (Step[]){{MOVE, {0, 0}}, {QUAD, {(float)tx, (float)ty, (float)x, (float)y}}}, 2);
    plutovg_canvas_stroke(c->c);
    for (int j = 0; j <= 17; j++) {
      const double f = j / 17., b = 1 - f, s = size * (b * b + tip * .4);
      blot(c, parse_color("#61122788"), x * f + .39 * sin(i + j), y * f + 2 * b * f * bend, s * 2.06 + .34, s * .81 + .12, a);
    }
    for (int k = 0; k < 5; k++) {
      const double s = 1 + R() * .36, bx = x * s + R() * 3, by = y * s + R() * 4 - 2, w = .32 + R() * size, h = .2 + R() * .68;
      blot(c, parse_color("#67112aba"), bx, by, w, h, a);
    }
  }
  static const char *const washes[] = {"#59132a20", "#81152a49", "#75152786", "#57122490", "#3c0a1e86"};
  for (int i = 0; i < 5; i++) {
    const double spread = 1.17 - i * .12;
    Step s[129];
    for (int j = 0; j < 128; j++) {
      s[j].op = j ? LINE : MOVE;
      s[j].v[0] = (float)(contour[j][0] * spread + R() * 1.9);
      s[j].v[1] = (float)(contour[j][1] * spread + R() * 1.7);
    }
    s[128].op = CLOSE;
    stamp_fill(c, parse_color(washes[i]), s, 129);
  }
  for (int i = 0; i < 290; i++) {
    if (i % 32 == 0) worker_breath();
    const double *k = contour[i % 128], u = .43 + R() * .84, w = R() * .93, h = R() * .49;
    blot(c, parse_color(i % 3 == 0 ? "#d6aeab23" : "#32091951"), k[0] * u, k[1] * u, w, h, 0);
  }
#undef R
  if (c->c) plutovg_canvas_destroy(c->c);
  free(c);
}

/* ---- The GPU side ---- */
static void sync(Context *c) {
  open_frame();
  if (memcmp(&S->m, &sent_m, sizeof sent_m) || sent_alpha != S->alpha) {
    uint32_t *t = tape_add(T_MATRIX, 7);
    sent_m = S->m; sent_alpha = S->alpha;
    memcpy(t, &sent_m, 24); memcpy(t + 6, &sent_alpha, 4);
  }
}
static void outline(void) {
  int n = 0;
  for (int i = 0; i < path_n; i++) n += 1 + path_args[path[i].op];
  uint32_t *t = tape_add(T_PATH, n);
  for (int i = 0; i < path_n; i++) {
    *t++ = path[i].op;
    memcpy(t, path[i].v, path_args[path[i].op] * 4u);
    t += path_args[path[i].op];
  }
}
/* A convex shape cut to the current clip outline. Where the outline is concave
 * the result has edges that run both ways and cancel in the area sum. */
static void clipped(Context *c, uint32_t color, const float *shape, int n) {
  static float a[256][2], b[256][2];
  float turn = 0;
  int m = c->clip_n;
  memcpy(a, c->clip, sizeof c->clip);
  for (int i = 0; i < n; i++) { const float *p = shape + 2 * i, *q = shape + 2 * ((i + 1) % n); turn += p[0] * q[1] - p[1] * q[0]; }
  for (int i = 0; i < n && m; i++) {
    const float *p = shape + 2 * i, *q = shape + 2 * ((i + 1) % n);
    int k = 0;
    for (int j = 0; j < m; j++) {
      const float *s = a[j], *t = a[(j + 1) % m];
      float ds = (q[0] - p[0]) * (s[1] - p[1]) - (q[1] - p[1]) * (s[0] - p[0]), dt = (q[0] - p[0]) * (t[1] - p[1]) - (q[1] - p[1]) * (t[0] - p[0]);
      if (turn < 0) { ds = -ds; dt = -dt; }
      if (ds >= 0) { b[k][0] = s[0]; b[k++][1] = s[1]; }
      if ((ds >= 0) != (dt >= 0)) { float u = ds / (ds - dt); b[k][0] = s[0] + (t[0] - s[0]) * u; b[k++][1] = s[1] + (t[1] - s[1]) * u; }
      if (k > 250) { FAIL("clip outline"); return; }
    }
    m = k;
    memcpy(a, b, (size_t)m * sizeof *a);
  }
  if (m > 2) tape_floats(T_POLYGON, color, a[0], 2 * m);
}
static void polygon(Context *c, uint32_t color, const float *xy, int n) {
  sync(c);
  if (c->clip_n) clipped(c, color, xy, n);
  else tape_floats(T_POLYGON, color, xy, 2 * n);
}
static void glow(const Paint *p, float x, float y, float w, float h) {
  /* Three or four stops around one centre; the inner circle of a rim is its first stop. */
  float inner = p->v[2] / p->v[5];
  uint32_t k[4];
  float at[4];
  int n = 0;
  if (p->v[0] != p->v[3] || p->v[1] != p->v[4] || p->stops > 4 || (inner > 0 && p->stops > 2)) { FAIL("gradient shape"); return; }
  if (inner > 0) { k[n] = p->stop[0]; at[n++] = 0; }
  for (int i = 0; i < p->stops; i++) { k[n] = p->stop[i]; at[n++] = inner + (1 - inner) * p->at[i]; }
  /* The last colour goes on past the outer circle: draw a wider one where the rectangle reaches past it. */
  float reach = fmaxf(fmaxf(p->v[3] - x, x + w - p->v[3]), fmaxf(p->v[4] - y, y + h - p->v[4])) / p->v[5];
  if (reach <= 1 || !(k[n - 1] >> 24)) reach = 1;
  else if (n == 4) { FAIL("gradient wider than its circle"); return; }
  for (int i = 0; i < n; i++) at[i] /= reach;
  while (n < 4) { k[n] = k[n - 1]; at[n] = 1; n++; }
  uint32_t *t = tape_add(T_RADIAL, 9);
  memcpy(t, (float[]){p->v[3], p->v[4], p->v[5] * reach}, 12); memcpy(t + 3, at + 1, 8); memcpy(t + 5, k, 16);
}
static void block(Context *c, float x, float y, float w, float h) {
  Paint *p = &S->fill;
  sync(c);
  if (p->kind == COLOR) tape_floats(T_RECT, p->color, (float[]){x, y, w, h}, 4);
  else if (p->kind == RADIAL) glow(p, x, y, w, h);
  else if (p->kind == PATTERN) {
    Context *g = p->pattern;
    /* One repeat with its opposite edges copied around it. */
    int W = g->w + 2, H = g->h + 2;
    if (!grain.px) {
      settle(g);
      grain.px = malloc((size_t)W * H * 4);
      if (!grain.px) { FAIL("no memory for the grain"); return; }
      for (int j = 0; j < H; j++) for (int i = 0; i < W; i++) grain.px[j * W + i] = g->px[(j + g->h - 1) % g->h * g->w + (i + g->w - 1) % g->w];
      grain.px[0] |= 1u << 24; grain.px[W * H - 1] |= 1u << 24; /* never cropped */
      grain.w = W; grain.h = H;
      ink_measure(&grain.ink, grain.px, W, H, NULL);
    }
    tape_floats(T_GRAIN, 0, (float[]){x, y, w, h}, 4);
  } else FAIL("linear gradient on the visible canvas");
}
static void place(Context *c, Context *from, float sx, float sy, float sw, float sh, float x, float y, float w, float h) {
  sync(c);
  if (from->lens) {
    /* A strip of the bent copy: remember its offset for the last pass. */
    int strip = (int)lrintf(y / 8);
    if (strip < 0 || strip >= STRIPS) { FAIL("bent strip"); return; }
    if (S->alpha <= 0) return; /* the first frame: nothing is bent yet */
    if (!finish.haze) {
      finish.haze = S->alpha; finish.width = (float)from->w; finish.height = (float)from->h;
      tape_add(T_OVER, 0);
    }
    finish.shift[strip] = x;
    return;
  }
  if (S->alpha <= 0) return;
  Sprite *k = (Sprite *)tape_add(T_SPRITE, sizeof(Sprite) / 4);
  memcpy(k, &(Sprite){from, {sx, sy, sw, sh, x, y, w, h}}, sizeof *k);
  from->lent = 1;
  list(from);
  finish_paper(from);
}

/* ---- Drawing calls ---- */
FN(fill) {
  ENTER;
  if (!c->screen) { ready(c, &S->fill); trace(c->c); plutovg_canvas_fill(c->c); return JS_UNDEFINED; }
  if (S->fill.kind != COLOR) { FAIL("filled path with a gradient"); return JS_UNDEFINED; }
  sync(c); outline(); tape_add(T_FILL, 1)[0] = S->fill.color;
  return JS_UNDEFINED;
}
FN(stroke) {
  ENTER;
  if (!c->screen) { ready(c, &S->stroke); trace(c->c); plutovg_canvas_stroke(c->c); return JS_UNDEFINED; }
  sync(c); outline(); tape_floats(T_STROKE, S->stroke.color, &S->width, 1);
  return JS_UNDEFINED;
}
FN(clip) {
  ENTER;
  if (!c->screen) { const int n = c->cover.n; ready(c, NULL); c->cover.n = n; if (!c->depth) c->clipped = 1; trace(c->c); plutovg_canvas_clip(c->c); return JS_UNDEFINED; }
  int n = 0;
  for (int i = 0; i < path_n; i++) {
    if (path[i].op == CLOSE) continue;
    if (path[i].op > LINE || n == 64) { FAIL("clip outline"); return JS_UNDEFINED; }
    memcpy(c->clip[n++], path[i].v, 8);
  }
  c->clip_n = n;
  c->clip_depth = c->depth;
  return JS_UNDEFINED;
}
FN(fill_rect) {
  ENTER;
  float x = F(0), y = F(1), w = F(2), h = F(3);
  if (c->screen) block(c, x, y, w, h);
  else { ready(c, &S->fill); plutovg_canvas_fill_rect(c->c, x, y, w, h); }
  return JS_UNDEFINED;
}
FN(clear_rect) {
  ENTER;
  if (c->screen) { FAIL("clearing the visible canvas"); return JS_UNDEFINED; }
  ready(c, NULL);
  plutovg_canvas_set_operator(c->c, PLUTOVG_OPERATOR_CLEAR);
  plutovg_canvas_set_opacity(c->c, 1);
  plutovg_canvas_fill_rect(c->c, F(0), F(1), F(2), F(3));
  return JS_UNDEFINED;
}
static int all_solid(Context *c) {
  if (c->solid == c->version + 1) return 1;
  uint32_t a = ~0u;
  for (int i = 0, n = c->w * c->h; i < n; i++) a &= c->px[i];
  if (a >> 24 != 255) return 0;
  c->solid = c->version + 1;
  return 1;
}
/* A whole solid picture, pixel for pixel, over all of the paper. */
static int lay_again(Context *c, Context *from, const float *v) {
  const float kx = v[6] / v[2], ky = v[7] / v[3];
  if (from == c || c->depth || c->w != from->w || c->h != from->h || c->w * c->h < 250000 || S->alpha != 1 || S->op != PLUTOVG_OPERATOR_SRC_OVER) return 0;
  if (v[0] || v[1] || v[2] != from->w || v[3] != from->h || v[4] || v[5] || S->m.a * kx != 1 || S->m.d * ky != 1 || S->m.b || S->m.c || S->m.e || S->m.f) return 0;
  if (c->clipped || !all_solid(from)) return 0;
  c->raw = 0; /* all of it is written now, or was before */
  const int again = c->cover.from == from->name && c->cover.version == from->version ? c->cover.n : -1;
  change(c);
  if (again < 0) memcpy(c->px, from->px, (size_t)c->w * c->h * 4);
  else for (int k = 0; k < again; k++) {
    const int *b = c->cover.box[k];
    for (int y = b[1]; y < b[3]; y++) memcpy(c->px + (size_t)y * c->w + b[0], from->px + (size_t)y * c->w + b[0], (size_t)(b[2] - b[0]) * 4);
  }
  c->cover.from = from->name; c->cover.version = from->version; c->cover.n = 0;
  return 1;
}
/* Notes where a picture falls on the paper. */
static void covered(Context *c, const float *v) {
  if (c->cover.n < 0) return;
  if (c->cover.n == COVERED) { c->cover.n = -1; return; }
  float l = 1e6f, t = 1e6f, r = -1e6f, b = -1e6f;
  for (int k = 0; k < 4; k++) {
    const float x = v[4] + (k & 1 ? v[6] : 0), y = v[5] + (k & 2 ? v[7] : 0), X = S->m.a * x + S->m.c * y + S->m.e, Y = S->m.b * x + S->m.d * y + S->m.f;
    l = fminf(l, X); r = fmaxf(r, X); t = fminf(t, Y); b = fmaxf(b, Y);
  }
  int *out = c->cover.box[c->cover.n];
  out[0] = (int)fmaxf(floorf(l) - 2, 0); out[1] = (int)fmaxf(floorf(t) - 2, 0);
  out[2] = (int)fminf(ceilf(r) + 2, (float)c->w); out[3] = (int)fminf(ceilf(b) + 2, (float)c->h);
  if (out[0] < out[2] && out[1] < out[3]) c->cover.n++;
}
FN(draw_image) {
  ENTER;
  Context *from = picture(js, argv[0]);
  if (!from) return JS_UNDEFINED;
  float v[8] = {0, 0, (float)from->w, (float)from->h, 0, 0, (float)from->w, (float)from->h};
  if (argc >= 9) for (int i = 0; i < 8; i++) v[i] = F(i + 1);
  else for (int i = 0; i + 1 < argc && i < 4; i++) v[4 + i] = F(i + 1);
  if (v[2] <= 0 || v[3] <= 0 || v[6] <= 0 || v[7] <= 0) return JS_UNDEFINED;
  if (from->screen) { c->lens = 1; return JS_UNDEFINED; }
  if (c->screen) { place(c, from, v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]); return JS_UNDEFINED; }
  if (c->parts && !c->finishing && !c->lent && !c->c && from != c && c->layers < LAYERS) {
    /* The threads are still drawing this paper: they add the layer too. */
    Layer *l = &c->layer[c->layers++];
    l->st = *S; l->from = from;
    memcpy(l->v, v, sizeof v);
    from->lent = 1;
    list(from); list(c);
    if (from->parts) finish_paper(from);
    c->version++;
    return JS_UNDEFINED;
  }
  settle(from);
  if (lay_again(c, from, v)) return JS_UNDEFINED;
  const int n = c->cover.n;
  ready(c, NULL);
  c->cover.n = n;
  covered(c, v);
  paste(c->c, S, from, v, from == c);
  return JS_UNDEFINED;
}
static uint8_t *pixels(JSContext *js, JSValueConst image, int *w, int *h) {
  JSValue d = JS_GetProperty(js, image, atom_data), a = JS_GetProperty(js, image, atom_width), b = JS_GetProperty(js, image, atom_height);
  size_t offset = 0, bytes = 0, unit = 0, whole = 0;
  JSValue buffer = JS_GetTypedArrayBuffer(js, d, &offset, &bytes, &unit);
  uint8_t *p = JS_IsException(buffer) ? NULL : JS_GetArrayBuffer(js, &whole, buffer);
  *w = (int)num(js, a); *h = (int)num(js, b);
  JS_FreeValue(js, buffer); JS_FreeValue(js, d); JS_FreeValue(js, a); JS_FreeValue(js, b);
  if (!p || *w < 1 || *h < 1 || bytes < (size_t)*w * (size_t)*h * 4) { JS_ThrowRangeError(js, "image data"); return NULL; }
  return p + offset;
}
FN(put_image) {
  ENTER;
  int w, h, x = (int)F(1), y = (int)F(2);
  uint8_t *p = pixels(js, argv[0], &w, &h);
  if (!p || c->screen) return JS_EXCEPTION;
  const Picture *what = engine_wanted(p);
  if (what) {
    if (x || y || w != c->w || h != c->h || w != what->w || h != what->h) return JS_ThrowRangeError(js, "engine picture");
    c->raw = 0;
    change(c);
    return draw_picture(c, what) ? JS_ThrowOutOfMemory(js) : JS_UNDEFINED;
  }
  change(c);
  for (int j = 0; j < h; j++) {
    if (j + y < 0 || j + y >= c->h) continue;
    int l = x < 0 ? -x : 0, r = x + w > c->w ? c->w - x : w;
    if (l < r) premultiply_row(c->px + (size_t)(j + y) * c->w + x + l, p + ((size_t)j * w + l) * 4, r - l);
  }
  return JS_UNDEFINED;
}
static void reveal(uint32_t *px, const uint32_t *ink, const float *when, int i, int end, double t, double edge) {
  for (; i < end; i++) {
    uint32_t a = ink[i] >> 24;
    if (!a) continue;
    double k = (t - when[i]) / edge;
    if (k < 1) a = k > 0 ? (uint32_t)lrint(a * k) : 0; /* a byte array rounds halves to even */
    px[i] = premultiply((ink[i] & 0xffffff) | a << 24);
  }
}
JSValue canvas_reveal(JSContext *js, JSValueConst context, int w, int h, const uint32_t *ink, const float *when, double t, double edge) {
  enum { PIECE = 32 };
  static struct { float from, to; } *piece; /* when the first and the last ink of each 32 pixels begin */
  static uint32_t last, version;
  static float done;
  static int grey = 1;
  Context *c = of(context);
  const int n = w * h, pieces = (n + PIECE - 1) / PIECE;
  if (!c || c->w != w || c->h != h) return JS_ThrowTypeError(js, "reveal");
  if (!piece) {
    if (!(piece = malloc((size_t)pieces * sizeof *piece))) return JS_ThrowOutOfMemory(js);
    for (int k = 0; k < pieces; k++) {
      piece[k].from = INFINITY; piece[k].to = -INFINITY;
      for (int i = k * PIECE; i < (k + 1) * PIECE && i < n; i++) if (ink[i] >> 24) { grey &= (ink[i] & 255) == (ink[i] >> 8 & 255) && (ink[i] & 255) == (ink[i] >> 16 & 255); piece[k].from = fminf(piece[k].from, when[i]); piece[k].to = fmaxf(piece[k].to, when[i]); }
    }
  }
  /* What was all there the last time is there still, if nothing else has touched the paper. */
  const int greys = grey && (c->raw || c->shaded == c->version + 1);
  if (c->name != last || c->version != version || (float)t < done) done = -INFINITY;
  change(c);
  const float margin = .0001f, there = (float)(t - edge) - margin, begun = (float)t + margin;
  for (int k = 0; k < pieces; k++) {
    if (piece[k].to < done || piece[k].from > piece[k].to) continue;
    const int i = k * PIECE, end = i + PIECE < n ? i + PIECE : n;
    const int all = piece[k].to < there;
    if (!all && piece[k].from <= begun) { reveal(c->px, ink, when, i, end, t, edge); continue; }
    if (!all && done > -INFINITY) continue; /* still clear */
    for (int j = i; j < end; j++) if (ink[j] >> 24) c->px[j] = all ? premultiply(ink[j]) : 0;
  }
  if (greys) c->shaded = c->version + 1; /* it was clear paper */
  last = c->name; version = c->version; done = there;
  return JS_UNDEFINED;
}
/* getPixels(image, x, y): fill an ImageData from the paper. */
FN(get_pixels) {
  ENTER;
  int w, h, x = (int)F(1), y = (int)F(2);
  uint8_t *p = pixels(js, argv[0], &w, &h);
  if (!p || c->screen) return JS_EXCEPTION;
  settle(c);
  for (int j = 0; j < h; j++) for (int i = 0; i < w; i++) {
    int u = i + x, v = j + y;
    uint32_t k = u >= 0 && v >= 0 && u < c->w && v < c->h ? straighten(c->px[(size_t)v * c->w + u]) : 0;
    memcpy(p + ((size_t)j * w + i) * 4, &k, 4);
  }
  return JS_UNDEFINED;
}

/* ---- The script's loops over whole pictures (pixels.h) ---- */
#undef ENTER
#define PICTURE(k) int w, h; uint8_t *p = pixels(js, argv[k], &w, &h); (void)self; if (!p) return JS_EXCEPTION
static JSValue box_of(JSContext *js, const int *box) {
  JSValue v = JS_NewArray(js);
  for (int i = 0; i < 4; i++) JS_SetPropertyUint32(js, v, (uint32_t)i, JS_NewInt32(js, box[i]));
  return v;
}
FN(js_gun_icon) { PICTURE(0); int box[4]; gun_icon(p, w, h, JS_ToBool(js, argv[1]), box); return box_of(js, box); }
FN(js_body_box) { PICTURE(0); int box[4]; return body_box(p, w, h, box) ? box_of(js, box) : JS_NULL; }
FN(js_negative) { PICTURE(0); for (int i = 0; i < w * h; i++) p[4 * i] = p[4 * i + 1] = p[4 * i + 2] = 255 - p[4 * i]; return JS_UNDEFINED; }
static uint32_t *whole_paper(JSValueConst v, int w, int h) {
  Context *c = of(v);
  if (!c || c->screen || c->w != w || c->h != h) return NULL;
  change(c);
  return c->px;
}
/* plateParts(base, ink, far) */
FN(js_plate_parts) {
  (void)self;
  uint32_t *base = whole_paper(argv[0], PLATE_W, PLATE_H), *ink = whole_paper(argv[1], PLATE_W, PLATE_H), *made;
  if (!base || !ink) return JS_ThrowTypeError(js, "plate");
  if (!(made = ahead_take(A_PLATE + JS_ToBool(js, argv[2])))) return JS_ThrowOutOfMemory(js);
  memcpy(base, made, PLATE_W * PLATE_H * 4);
  memcpy(ink, made + PLATE_W * PLATE_H, PLATE_W * PLATE_H * 4);
  free(made);
  return JS_UNDEFINED;
}
/* wordArt(paper, text, height, max, inverse): whether the word is on the paper now. */
FN(js_word_art) {
  (void)self;
  const char *text = JS_ToCString(js, argv[1]);
  const double height = num(js, argv[2]), most = num(js, argv[3]);
  const int inverse = JS_ToBool(js, argv[4]);
  int i = 0, w, h, done = 0;
  double length, gap;
  while (i < WORDS_MADE && !(text && !strcmp(words[i].text, text) && words[i].height == height && words[i].width * .59 == most && words[i].inverse == inverse)) i++;
  JS_FreeCString(js, text);
  if (i == WORDS_MADE) return JS_FALSE;
  word_size(i, &length, &gap, &w, &h);
  const uint32_t *made = ahead_made(A_WORDS + i); /* or the script makes it: the same */
  uint32_t *px = made ? whole_paper(argv[0], w, h) : NULL;
  if (px) { memcpy(px, made, (size_t)w * h * 4); done = 1; }
  return JS_NewBool(js, done);
}
FN(js_stamp_art) {
  (void)self;
  int i = (int)F(1);
  uint32_t *px = whole_paper(argv[0], STAMP_W, STAMP_H), *made;
  if (!px || i < 0 || i >= STAMPS) return JS_ThrowTypeError(js, "stamp");
  if (!(made = ahead_take(A_STAMPS + i))) return JS_ThrowOutOfMemory(js);
  memcpy(px, made, STAMP_W * STAMP_H * 4);
  free(made);
  return JS_UNDEFINED;
}
/* iconArt(paper, set, index): set 0 is the rack */
FN(js_icon_art) {
  (void)self;
  int set = (int)F(1), i = (int)F(2), w = set ? PICK_W : RACK_W, h = set ? PICK_H : RACK_H;
  uint32_t *px = whole_paper(argv[0], w, h);
  if (!px || set < 0 || set > 4 || i < 0 || i >= (set ? 3 : 9)) return JS_ThrowTypeError(js, "icon");
  const uint32_t *made = ahead_see(A_ICONS + set);
  if (!made) return JS_ThrowOutOfMemory(js);
  memcpy(px, made + (size_t)i * w * h, (size_t)w * h * 4);
  return JS_UNDEFINED;
}
FN(js_grain_sheet) { PICTURE(0); return JS_NewFloat64(js, grain_sheet(p, w * h, (uint32_t)num(js, argv[1]))); }

/* ---- The game's own five pen strokes (ink.js), without a script call for each step.
 * They leave the same state behind as the originals. ---- */
static int similar(VgpMatrix m) { float k = fabsf(m.a) + fabsf(m.b) + 1e-6f; return fabsf(fabsf(m.a) - fabsf(m.d)) + fabsf(fabsf(m.b) - fabsf(m.c)) < .02f * k; }
static int points(JSContext *js, int argc, JSValueConst *argv, float *xy) {
  int n = argc < 256 ? argc : 256;
  for (int i = 0; i < n; i++) xy[i] = F(i);
  return n / 2;
}
static void load_path(Context *c, const float *xy, int n, int closed) {
  path_owner = c; path_n = 0;
  for (int i = 0; i < n; i++) { path[path_n].op = i ? LINE : MOVE; memcpy(path[path_n++].v, xy + 2 * i, 8); }
  if (closed) path[path_n++].op = CLOSE;
}
static void ink_polygon(Context *c, uint32_t color, const float *xy, int n) {
  S->fill.kind = COLOR; S->fill.color = color;
  load_path(c, xy, n, 1);
  if (c->screen) { polygon(c, color, xy, n); return; }
  ready(c, &S->fill); trace(c->c); plutovg_canvas_fill(c->c);
}
#define ENTER Context *c = of(argv[0]); (void)self; if (!c) return JS_ThrowTypeError(js, "not a canvas")
FN(ink_line) {
  ENTER;
  float xy[256];
  int n = points(js, argc - 3, argv + 3, xy);
  float width = (float)num(js, argv[2]);
  S->stroke.kind = COLOR; S->stroke.color = color_of(js, argv[1]);
  if (width > 0) S->width = width;
  load_path(c, xy, n, 0);
  if (c->screen) { sync(c); if (c->clip_n) FAIL("line inside a clip"); { uint32_t *t = tape_add(T_LINE, 2 + 2 * n); t[0] = S->stroke.color; memcpy(t + 1, &S->width, 4); memcpy(t + 2, xy, (size_t)n * 8); } return JS_UNDEFINED; }
  ready(c, &S->stroke); trace(c->c); plutovg_canvas_stroke(c->c);
  return JS_UNDEFINED;
}
FN(ink_fill) { ENTER; float xy[256]; int n = points(js, argc - 2, argv + 2, xy); ink_polygon(c, color_of(js, argv[1]), xy, n); return JS_UNDEFINED; }
static void put_oval(JSContext *js, Context *c, uint32_t color, float x, float y, float w, float h, float r) {
  w = fabsf(w); h = fabsf(h);
  S->fill.kind = COLOR; S->fill.color = color;
  path_owner = c; path_n = 1; path[0].op = ELLIPSE;
  memcpy(path[0].v, (float[]){x, y, w, h, r}, 20);
  if (c->screen) { sync(c); if (w > 0 && h > 0) tape_floats(T_ELLIPSE, S->fill.color, (float[]){x, y, w, h, r}, 5); return; }
  ready(c, &S->fill); trace(c->c); plutovg_canvas_fill(c->c);
}
FN(ink_oval) {
  ENTER;
  float w = F(4);
  put_oval(js, c, color_of(js, argv[1]), F(2), F(3), w, argc > 5 && !JS_IsUndefined(argv[5]) ? F(5) : w, argc > 6 ? F(6) : 0);
  return JS_UNDEFINED;
}
static void put_stroke(Context *c, uint32_t color, float x, float y, float X, float Y, float a, float b) {
  float dx = X - x, dy = Y - y, h = hypotf(dx, dy), p, q;
  if (!(h > 0)) h = 1;
  p = dy / h; q = -dx / h;
  const float quad[8] = {x + p * a, y + q * a, X + p * b, Y + q * b, X - p * b, Y - q * b, x - p * a, y - q * a};
  if (c->screen && !c->clip_n && a >= 0 && b >= 0 && similar(S->m)) {
    S->fill.kind = COLOR; S->fill.color = color;
    load_path(c, quad, 4, 1);
    sync(c);
    tape_floats(T_BUTT, color, (float[]){2 * a, 2 * b, x, y, X, Y}, 6);
  } else ink_polygon(c, color, quad, 4);
}
FN(ink_stroke) { ENTER; put_stroke(c, color_of(js, argv[1]), F(2), F(3), F(4), F(5), F(6), F(7)); return JS_UNDEFINED; }

/* ---- The script's busiest loops ----
 * The same sums in the same order, in the script's double precision: bundle.cjs
 * puts a call where each loop was. */
#define EXACT _Pragma("STDC FP_CONTRACT OFF")
/* seed(n) of ink.js. The state is the object's opaque pointer. */
static JSClassID seed_class;
static double draw_number(uint32_t *n) { *n = *n * 1664525u + 1013904223u; return *n / 4294967296.; }
static JSValue seed_next(JSContext *js, JSValueConst self, JSValueConst that, int argc, JSValueConst *argv, int flags) {
  uint32_t n = (uint32_t)(uintptr_t)JS_GetOpaque(self, seed_class);
  double v = draw_number(&n);
  (void)that; (void)argc; (void)argv; (void)flags;
  JS_SetOpaque(self, (void *)(uintptr_t)n);
  return JS_NewFloat64(js, v);
}
FN(seed_new) {
  uint32_t n;
  (void)self;
  if (JS_ToUint32(js, &n, argv[0])) return JS_EXCEPTION;
  JSValue v = JS_NewObjectClass(js, (int)seed_class);
  if (!JS_IsException(v)) JS_SetOpaque(v, (void *)(uintptr_t)n);
  return v;
}
/* fire.js, wisp(): the outline of a flame. */
FN(wisp_path) {
  EXACT
  ENTER;
  const double x = num(js, argv[1]), y = num(js, argv[2]), h = num(js, argv[3]), key = num(js, argv[4]), t = num(js, argv[5]);
  if (path_owner != c || path_n) return JS_ThrowTypeError(js, "a flame needs a new path");
  for (int j = 0; j <= 16; j++) {
    const double u = (j <= 8 ? j : 16 - j) / 8.;
    const double bend = u * (h * .18 * sin(u * 7 - t * 9 + key) + h * .26 * u);
    const double half = (1 - u) * (.61 + h * .071) * (1 + .36 * sin(12 * u + key - t * 17));
    path[path_n].op = j ? LINE : MOVE;
    path[path_n].v[0] = (float)(x + bend + (j < 8 ? -1 : 1) * half);
    path[path_n++].v[1] = (float)(y - u * h);
  }
  return JS_UNDEFINED;
}
/* fire.js, burnActor(): from 43 beside `middle` inwards and on, the first place with ink in this row; -44: none. */
FN(ink_at) {
  ENTER;
  const int middle = (int)num(js, argv[1]), y = (int)num(js, argv[2]), side = (int)num(js, argv[3]);
  int i = 43;
  if (c->screen) return JS_EXCEPTION;
  settle(c);
  for (; i >= -43; i--) {
    const int x = middle + side * i;
    if (x >= 0 && x < c->w && y >= 0 && y < c->h && c->px[(size_t)y * c->w + x] >> 24 >= 142) break;
  }
  return JS_NewInt32(js, i);
}
/* fire.js, rnd(). */
static double hash(uint32_t x) {
  x += 12345;
  x = (x ^ x >> 16) * 73244475u;
  x = (x ^ x >> 16) * 73244475u;
  return ((x ^ x >> 16) & 65535) / 65536.;
}
FN(burnt) {
  uint32_t n;
  (void)self;
  return JS_ToUint32(js, &n, argv[0]) ? JS_EXCEPTION : JS_NewFloat64(js, hash(n));
}
/* fire.js, scorched(): the ash of one stalk. */
FN(ash_marks) {
  EXACT
  ENTER;
  uint32_t k;
  if (JS_ToUint32(js, &k, argv[1])) return JS_EXCEPTION;
  const double x = num(js, argv[2]), y = num(js, argv[3]);
  for (uint32_t a = 0; a < 5; a++) {
    const double d = hash(k + a * 21) * 8;
    put_stroke(c, a % 3 ? 0xdc1e1e1e : 0x94474747, (float)(x - d - 3), (float)(y + a - 1), (float)(x + d + 6), (float)(y + a - 4), (float)(.53 + hash(k + a * 3)), .07f);
  }
  return JS_UNDEFINED;
}
/* night.js, shadow(): its hatching. */
FN(shadow_marks) {
  EXACT
  ENTER;
  const double k = num(js, argv[1]), cel = num(js, argv[2]), life = num(js, argv[3]);
  for (volatile int i = 0; i < 11; i++) { /* volatile: see below */
    const int j = i;
    const double t = j * .61 - 3.1, reach = 1 - .053 * t * t, drag = life * sin(j * 13.57 + cel * 2.77);
    const double left = -k * reach * (.58 + .19 * sin(j * 86)) + drag * 1.52, right = k * reach * (1.06 + .24 * sin(j * 37)) + life * 2.45 * sin(cel * 1.86 + j * 7.2);
    put_stroke(c, j % 2 ? 0xa115131c : 0x99111019, (float)left, (float)(t + .47 * cos(j * 5) + .52 * drag), (float)right, (float)(t - .5 + sin(j * 6) - .71 * drag),
               (float)(.52 + .23 * sin(j) + .085 * drag), .08f);
  }
  return JS_UNDEFINED;
}
/* field.js: the tufts of grass in one cell of the field. c, r, seedNum, i, j, t, left, top, w, h */
FN(grass_tufts) {
  EXACT
  ENTER;
  uint32_t n = (uint32_t)(uintptr_t)JS_GetOpaque(argv[1], seed_class);
  const int64_t cell = (int64_t)num(js, argv[2]);
  const double i = num(js, argv[3]), j = num(js, argv[4]), t = num(js, argv[5]), left = num(js, argv[6]), top = num(js, argv[7]), w = num(js, argv[8]), h = num(js, argv[9]);
  for (int k = 0; k < 14; k++) {
    const double x = i * 536 + draw_number(&n) * 536, y = j * 284 + draw_number(&n) * 284;
    if (!(x > left - 21 && x < left + w + 21 && y > top - UP - 21 && y < top + h + 21)) continue;
    uint32_t bend = (uint32_t)(k + cell + 535);
    const double d = sin(t * 2.1 + x * .029 + y * .013) * 3.2;
    const volatile double at = k;
    const double lean = sin(at) * 4;
    for (int q = 0; q < 3 + k % 4; q++) put_stroke(c, 0xac343239, (float)(x + q * 2), (float)y, (float)(x + q * 3 + lean + d), (float)(y - draw_number(&bend) * 12), .7f, .04f);
  }
  JS_SetOpaque(argv[1], (void *)(uintptr_t)n);
  return JS_UNDEFINED;
}
/* field.js: the next of a cell's ten rows of corn, from k on, that is in view; 10: none. rows, k, left, top, w, h */
FN(row_seen) {
  EXACT
  (void)self;
  const uint8_t *m = engine_own();
  const uint32_t at = (uint32_t)num(js, argv[0]);
  int k = (int)num(js, argv[1]);
  const double left = num(js, argv[2]), top = num(js, argv[3]), w = num(js, argv[4]), h = num(js, argv[5]);
  for (; k < 10; k++) {
    float v[3];
    memcpy(v, m + at + 12 * (uint32_t)k, sizeof v);
    const double x = v[0], y = v[1], wide = v[2];
    if (!wide || x > left + w + 54 || x + 178 * wide < left - 20 || y < top - UP - 20 || y > top + h + 104) continue;
    break;
  }
  return JS_NewInt32(js, k);
}
/* fire.js, plume(): the outline of one of its seven tongues, k 6 first. c, spine, k, side, start, end, tooth, t, tail */
FN(plume_edge) {
  EXACT
  ENTER;
  static const char *const names[5] = {"x", "y", "nx", "ny", "h"};
  static double spine[37][5];
  double v[7];
  for (int i = 0; i < 7; i++) v[i] = num(js, argv[2 + i]);
  const double k = v[0], side = v[1], tooth = v[4], t = v[5], tail = v[6];
  const int start = (int)v[2], end = (int)v[3];
  if (k == 6) for (int i = 0; i < 37; i++) {
    JSValue at = JS_GetPropertyUint32(js, argv[1], (uint32_t)i);
    for (int n = 0; n < 5; n++) { JSValue one = JS_GetPropertyStr(js, at, names[n]); spine[i][n] = num(js, one); JS_FreeValue(js, one); }
    JS_FreeValue(js, at);
  }
  if (path_owner != c || path_n || start < 0 || end > 36) return JS_ThrowTypeError(js, "a flame needs a new path");
  for (int edge = -1; edge <= 1; edge += 2) for (int j = start; j <= end; j++) {
    const int i = edge == -1 ? j : end + start - j;
    const double u = (double)(i - start) / (end - start), x = spine[i][0], y = spine[i][1], nx = spine[i][2], ny = spine[i][3], h = spine[i][4];
    const double roll = sin(u * 13 - t * 17 + k) * .24 + sin(u * 21 - t * 24 + k * 3) * .14;
    const double spread = side * h * (.11 + .17 * k + roll) * pow(u, .67), tip = pow(sin(3.141592653589793 * u), .73);
    const double w = h * tip * (k ? .31 : .68) * (1 + roll) + (k ? 0 : 2.2 * (1 - u) * (1 - tail));
    const double slip = (.74 * sin(i * 23.7 + tooth) + .48 * sin(i * 4.38 - tooth)) * edge * tip, d = spread + w * edge + slip;
    path[path_n].op = path_n ? LINE : MOVE;
    path[path_n].v[0] = (float)(x + nx * d);
    path[path_n++].v[1] = (float)(y + ny * d - (k ? 1.58 * k : 0) * u * u);
  }
  return JS_UNDEFINED;
}
/* ink.js, mist(). */
FN(mist) {
  EXACT
  ENTER;
  const double x = num(js, argv[1]), y = num(js, argv[2]), r = num(js, argv[3]);
  Paint p = {.kind = RADIAL, .v = {(float)x, (float)y, 0, (float)x, (float)y, (float)r}};
  JSValue length = JS_GetPropertyStr(js, argv[4], "length");
  const int n = (int)num(js, length);
  JS_FreeValue(js, length);
  if (n > 6) return JS_ThrowRangeError(js, "gradient stops");
  for (int i = 0; i < n; i++) {
    JSValue stop = JS_GetPropertyUint32(js, argv[4], (uint32_t)i), at = JS_GetPropertyUint32(js, stop, 0), color = JS_GetPropertyUint32(js, stop, 1);
    p.at[i] = (float)num(js, at); p.stop[i] = color_of(js, color);
    p.stops++;
    JS_FreeValue(js, stop); JS_FreeValue(js, at); JS_FreeValue(js, color);
  }
  S->fill = p;
  if (c->screen) block(c, (float)(x - r), (float)(y - r), (float)(r * 2), (float)(r * 2));
  else { ready(c, &S->fill); plutovg_canvas_fill_rect(c->c, (float)(x - r), (float)(y - r), (float)(r * 2), (float)(r * 2)); }
  return JS_UNDEFINED;
}
/* night.js, stone(): the scratches in a slab. */
FN(slab_scratches) {
  EXACT
  ENTER;
  uint32_t n = (uint32_t)(uintptr_t)JS_GetOpaque(argv[1], seed_class);
  double v[7]; /* x, y, r, angle, dx, dy, depth */
  for (int i = 0; i < 7; i++) v[i] = num(js, argv[2 + i]);
  const double x = v[0], y = v[1], r = v[2], C = cos(v[3]), Z = sin(v[3]), dx = v[4], dy = v[5], d = v[6];
  for (int j = 0; j < 70; j++) {
    const double u = (draw_number(&n) - .5) * r * 2.2, z = draw_number(&n) * 66;
    const double U = u - 1 - draw_number(&n) * 4, V = z - 2 - draw_number(&n) * 9, wide = .37 + draw_number(&n) * .52;
    put_stroke(c, j % 4 ? 0x66101115 : 0x88d6d5cf, (float)(x + C * u - Z * d + dx * z), (float)(y - dy * z + .48 * (Z * u + C * d)),
               (float)(x + C * U - Z * d + dx * V), (float)(y - dy * V + .48 * (Z * U + C * d)), (float)wide, .06f);
  }
  JS_SetOpaque(argv[1], (void *)(uintptr_t)n);
  return JS_UNDEFINED;
}
/* traces.js, evidence(): the marks on the ground. */
FN(ground_marks) {
  EXACT
  ENTER;
  uint32_t n = (uint32_t)num(js, argv[1]);
#define R draw_number(&n)
  for (int j = 0; j < 3; j++) {
    const double offset = 6 * j - 7, far = 48 + R * 19;
    put_stroke(c, 0x80251a20, -64, (float)(offset + 17), -3, (float)offset, 1.45f, .28f);
    put_stroke(c, 0x8f28151c, -7, (float)offset, (float)far, (float)(offset + 2), .45f, .06f);
    for (int k = 0; k < 15; k++) {
      const double t = R, a = -67 + t * 58, b = offset + 17 * (1 - t) + R * 2, w = .6 + 2 * R, h = R;
      put_oval(js, c, 0x70271c22, (float)a, (float)b, (float)w, (float)h, -.44f);
    }
  }
  for (int j = 0; j < 41; j++) {
    const double u = R - .5, b = (R - .5) * 14, w = 1 + R * 12, h = 1 + R * 4;
    put_oval(js, c, 0x224f1724, (float)(u * 45 - 7), (float)b, (float)w, (float)h, (float)(u * .63));
    if (j >= 14) continue;
    const double B = (R - .5) * 26, W = 1 + R * 1.45, H = .4 + R;
    put_oval(js, c, 0x76581724, (float)(u * 58 - 14), (float)B, (float)W, (float)H, (float)u);
  }
  for (volatile int i = 0; i < 3; i++) { /* volatile: the phone's own sin(), not the compiler's */
    const double x = 39 + i * 38, y = sin(i * 3) * 16;
    for (int d = -1; d <= 1; d += 2) {
      const double u = x + 8 * d, v = y + d * (29 - i * 4) + R * 10;
      for (int k = 0; k < 3; k++) {
        const double tip = v + d * (k * 2.6 + R * 1.1), span = 7 + R * 11, wide = .65 + R * .5;
        put_stroke(c, 0x7c17151d, (float)(u - span), (float)(tip + d * k), (float)(u + 1), (float)tip, (float)wide, .05f);
        const double w = 1.2 + R * 1.1, h = .6 + R;
        put_oval(js, c, 0x72161518, (float)(u - span), (float)(tip + d * k), (float)w, (float)h, (float)(-.34 * d));
      }
      for (int k = 0; k < 7; k++) {
        const double a = u - 18 + R * 12, b = v + d * R * 9, w = R, h = R * .87;
        put_oval(js, c, 0x6f391722, (float)a, (float)b, (float)w, (float)h, 0);
      }
    }
  }
#undef R
  return JS_UNDEFINED;
}

/* ---- Registration ---- */
#define METHOD(name, n, f) JS_CFUNC_DEF(name, n, f)
#define STATE(name, k) JS_CGETSET_MAGIC_DEF(name, get_state, set_state, k)
static const JSCFunctionListEntry context_methods[] = {
    METHOD("resize", 2, context_resize), METHOD("save", 0, save), METHOD("restore", 0, restore), METHOD("translate", 2, translate), METHOD("scale", 2, scale),
    METHOD("rotate", 1, rotate), METHOD("transform", 6, transform), METHOD("setTransform", 6, set_transform), METHOD("resetTransform", 0, reset_transform),
    METHOD("createLinearGradient", 4, linear_gradient), METHOD("createRadialGradient", 6, radial_gradient), METHOD("createPattern", 2, pattern),
    METHOD("beginPath", 0, begin_path), METHOD("closePath", 0, close_path), METHOD("moveTo", 2, move_to), METHOD("lineTo", 2, line_to), METHOD("quadraticCurveTo", 4, quad_to),
    METHOD("bezierCurveTo", 6, cubic_to), METHOD("arc", 5, arc), METHOD("ellipse", 5, ellipse), METHOD("rect", 4, rect), METHOD("fill", 0, fill), METHOD("stroke", 0, stroke),
    METHOD("clip", 0, clip), METHOD("fillRect", 4, fill_rect), METHOD("clearRect", 4, clear_rect), METHOD("drawImage", 3, draw_image), METHOD("putImageData", 3, put_image),
    METHOD("getPixels", 3, get_pixels), STATE("fillStyle", P_FILL), STATE("strokeStyle", P_STROKE), STATE("lineWidth", P_WIDTH), STATE("lineCap", P_CAP), STATE("lineJoin", P_JOIN),
    STATE("globalAlpha", P_ALPHA), STATE("globalCompositeOperation", P_OP)};
static const JSCFunctionListEntry paint_methods[] = {METHOD("addColorStop", 2, add_stop)};
static const JSCFunctionListEntry globals[] = {METHOD("newContext", 3, context_create), METHOD("inkLine", 5, ink_line), METHOD("inkFill", 2, ink_fill), METHOD("inkOval", 7, ink_oval), METHOD("inkStroke", 8, ink_stroke),
    METHOD("seeded", 1, seed_new), METHOD("wispPath", 6, wisp_path), METHOD("inkAt", 4, ink_at), METHOD("slabScratches", 9, slab_scratches), METHOD("groundMarks", 2, ground_marks),
    METHOD("burnt", 1, burnt), METHOD("ashMarks", 4, ash_marks), METHOD("shadowMarks", 4, shadow_marks), METHOD("grassTufts", 10, grass_tufts), METHOD("rowSeen", 6, row_seen), METHOD("softMist", 5, mist), METHOD("plumeEdge", 9, plume_edge),
    METHOD("plateParts", 3, js_plate_parts), METHOD("stampArt", 2, js_stamp_art), METHOD("wordArt", 5, js_word_art), METHOD("iconArt", 3, js_icon_art), METHOD("gunIcon", 2, js_gun_icon), METHOD("bodyBox", 1, js_body_box), METHOD("negative", 1, js_negative), METHOD("grainSheet", 2, js_grain_sheet)};
#define COUNT(a) ((int)(sizeof a / sizeof *a))
void canvas_init(JSContext *js, JSValueConst global) {
  JSRuntime *rt = JS_GetRuntime(js);
  sheets_open();
  vgp_open(&west_paint);
  atom_ctx = JS_NewAtom(js, "ctx"); atom_data = JS_NewAtom(js, "data"); atom_width = JS_NewAtom(js, "width"); atom_height = JS_NewAtom(js, "height");
  JS_NewClassID(&context_class);
  JS_NewClassID(&paint_class);
  JS_NewClassID(&seed_class);
  JS_NewClass(rt, seed_class, &(JSClassDef){"Seed", .call = seed_next});
  JS_NewClass(rt, context_class, &(JSClassDef){"Context", .finalizer = context_free});
  JS_NewClass(rt, paint_class, &(JSClassDef){"Paint", .finalizer = paint_free});
  JSValue p = JS_NewObject(js), q = JS_NewObject(js);
  JS_SetPropertyFunctionList(js, p, context_methods, COUNT(context_methods));
  JS_SetPropertyFunctionList(js, q, paint_methods, COUNT(paint_methods));
  JS_SetClassProto(js, context_class, p);
  JS_SetClassProto(js, paint_class, q);
  JS_SetPropertyFunctionList(js, global, globals, COUNT(globals));
}
