/* The engine's three slowest loops by hand, four or sixteen pixels at a time.
 * Same sums in the same order as the Rust source, so the same bits: quick-check.c
 * compares them with the generated code. prepare.py puts the calls into that code. */
#pragma once
#include <stdint.h>
/* actors.rs capture(), on the engine's sheet at `at`: clears it, but only where the last
 * picture was; then, when a new one is drawn, makes its premultiplied ink straight greys.
 * If the game asked with quick_into(), the same step writes the picture out premultiplied instead.
 * Returns how many of its pixels are eyes; quick_eye() says which. */
void quick_wipe(uint8_t *m, uint32_t at, uint32_t bytes);
uint32_t quick_clean(uint8_t *m, uint32_t at, uint32_t n, int eyes);
uint32_t quick_eye(uint8_t *m, uint32_t i);
void quick_forget(uint8_t *m); /* the engine makes new sheets, where something else was */
/* old: left, top, right and bottom of all that is on `out` now, or NULL if that is not known.
 * Most of a sheet is blank, and to clear blank paper again took the phone longer than the ink. */
void quick_into(uint8_t *m, uint32_t *out, int w, int h, const int old[4]);
/* Was it written? Then box holds the left, top, right and bottom of its ink, or more. */
int quick_done(uint8_t *m, int box[4]);
/* ink.rs stroke_span(): one soft stroke on the canvas at `at`. 0 = not done. */
int quick_stroke(uint8_t *m, uint32_t at, float x0, float y0, float x1, float y1, float width, uint32_t color);
/* moonlight.rs lightmap(): the light on the ground, before the glints. 0 = not done. */
typedef struct {
  float x0, y0, spacing, inverse, from_x, from_y, hot_x, hot_y, dim, flash, gain, lift, drop, top, dark, ambient;
  uint32_t nx, ny, lamps, lamp_count, colour;
} Light;
int quick_light(uint8_t *m, const Light *l);
/* graphite.rs paint(): one row of one limb of a figure, into its cells from x to end. */
typedef struct { float closest, ax, inverse, lean, dx, dy, dz_y, r, dr, lamp, az, dz, cross; } Limb;
void quick_limb(uint8_t *cells, uint32_t x, uint32_t end, const Limb *t, uint32_t material);
/* The same, one step on: past the cells from `at` that hold no ink, and the grit around a figure's edge. */
uint32_t quick_blank(const uint8_t *cells, uint32_t at, uint32_t end);
/* All of a figure that is not fading: its limbs and their ink, row by row, so that its cells never fill the engine's
 * memory. `tubes` of 36 bytes each; x and y are of the cells' corner, column and line of the grain's. */
typedef struct { uint32_t tubes, count, canvas, salt, mode, frame, grit; int32_t x, y, w, h, column, line; int flash; float lamp, grain; } Figure;
static inline int quick_fits(uint32_t w, uint32_t tubes) { return w <= 1024 && tubes < 65536; }
void quick_figure(uint8_t *m, const Figure *f);
void quick_grit(uint8_t *m, uint32_t canvas, uint32_t x, uint32_t y, float grain, float cover, uint32_t near, uint32_t frame, uint32_t count);
/* land.rs: the 384 rows of a tile of ground, from its grid of 49 heights a side and its
 * ramp of 256 greys. A new ride makes twelve of them for one frame. */
void quick_heights(float *heights, uint32_t left, uint32_t top, uint32_t salt);
void quick_dirt(uint32_t *out, const float *heights, const uint32_t *ramp, uint32_t top, uint32_t salt);
/* The finished tile to greys, by night (not nightmare) with a little warmth. */
void quick_greys(uint8_t *m, uint32_t at, uint32_t n, int nightmare); /* straight to the paper of quick_into(), if there is one */
/* ink.rs draw(): fills rows top to bottom of a shape without an outline; ends: room for 64 floats. */
typedef struct { uint32_t canvas, points, count, colour, ends; int32_t top, bottom; } Poly;
void quick_poly(uint8_t *m, const Poly *f);
