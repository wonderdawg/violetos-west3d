#include "pixels.h"
#include <math.h>
#include <plutovg.h>
#include <stdlib.h>
#pragma STDC FP_CONTRACT OFF

/* ---- JavaScript's arithmetic ---- */
static inline double least(double a, double b) { return isnan(a) || isnan(b) ? NAN : a < b ? a : b; }
static inline double most(double a, double b) { return isnan(a) || isnan(b) ? NAN : a > b ? a : b; }
static inline double unit(double v) { return least(1, most(0, v)); } /* clamp() in ink.js */
static inline int nearest(double v) { double f = floor(v); return (int)(v - f >= .5 ? f + 1 : f); }
static inline uint8_t byte_of(double v) { return isnan(v) || v < 0 ? 0 : v > 255 ? 255 : (uint8_t)lrint(v); }

enum { PLATE_W = 760, PLATE_H = 1600 };
void cut_plate(uint8_t *d, uint8_t *fg, int far) {
  enum { N = PLATE_W * PLATE_H };
  uint8_t *raw = malloc(N);
  if (!raw) return;
  for (int i = 0; i < N; i++) {
    double v = .22 * d[4 * i] + .69 * d[4 * i + 1] + .09 * d[4 * i + 2];
    raw[i] = byte_of(far ? (v - 18) * 1.13 : (v - 33) * 1.14);
  }
#define SAMPLE(x, y) raw[nearest((y) * 2) * PLATE_W + nearest((x) * 2)]
  for (int j = 0; j < PLATE_H; j++) for (int i = 0; i < PLATE_W; i++) {
    const double x = i / 2., y = j / 2.;
    const int at = j * PLATE_W + i, k = 4 * at;
    double v = raw[at], ref = v, alpha = 0;
    if (far && x > 111 && x < 292 && y > 302 && y < 543 && (y > 367 || x > 126)) {
      if (y < 511 || fabs(x - (117 + (536 - y) * .105)) < 4 || fabs(x - 154) < 4 || fabs(x - 207) < 4 || fabs(x - 231) < 4 || fabs(x - (283 + (y - 541) * .12)) < 4) {
        ref = SAMPLE(300 + fmod(x, 60), y < 515 ? y : 510 + fmod(y, 5));
        alpha = unit((175 - v) / 76);
      }
    } else if (!far && x > 151 && x < 235 && y > 248 && y < 329) {
      const double sky = SAMPLE(151 + fmod(x, 37), y + 39) - 19.;
      const double a = unit((y - 270 - fabs(x - 202) * .35) / 7) * unit((x - 151) / 22) * unit((least(235, 227 + (y - 281) * .46) - x) / 7);
      ref = v + (sky - v) * a;
      alpha = unit((sky - v - 21) / (sky - 55)) * unit((y - 248) / 11) * unit((226 - x) / 3) * unit((x - 151) / 22);
      v = v + (ref - v) * (1 - unit(alpha * 4)) * unit((y - 278) / 5) * unit((329 - y) / 8);
      if (hypot(x - 193, y - 296) < 5 || hypot(x - 211.5, y - 297) < 5) { alpha = 1; v = raw[at]; }
    }
    if (alpha && !isnan(alpha)) {
      const double s = alpha == 1 ? v : least(255, most(15, (v - ref * (1 - alpha)) / alpha));
      fg[k] = fg[k + 1] = fg[k + 2] = byte_of(s);
      fg[k + 3] = byte_of(255 * alpha);
      v = v + (ref - v) * unit(alpha * (far ? 11 : 4));
    }
    d[k] = d[k + 1] = d[k + 2] = byte_of(v);
  }
  free(raw);
}
void pale_ink(uint8_t *p, int n) {
  uint8_t strength[256];
  for (int a = 0; a < 256; a++) strength[a] = byte_of(unit((a - 24) / 219.) * 255);
  for (int i = 0; i < n; i++, p += 4) { p[3] = strength[p[0]]; p[0] = 246; p[1] = 240; p[2] = 225; }
}
void gun_icon(uint8_t *p, int w, int h, int light, int box[4]) {
  uint8_t tone[256];
  for (int a = 0; a < 256; a++) { double s = least(a * .62, 142); tone[a] = byte_of(light ? 249 - s : 9 + s); }
  box[0] = w; box[1] = h; box[2] = box[3] = 0;
  for (int y = 0; y < h; y++) for (int x = 0; x < w; x++, p += 4) {
    if (p[3] < 8) continue;
    if (x < box[0]) box[0] = x;
    if (x > box[2]) box[2] = x;
    if (y < box[1]) box[1] = y;
    box[3] = y;
    p[0] = p[1] = p[2] = tone[p[0]];
  }
}
int body_box(const uint8_t *p, int w, int h, int box[4]) {
  int l = w, r = 0, t = h, b = 0;
  for (int y = 0; y < h; y++, p += 4 * w) {
    int x = 0;
    while (x < w && p[4 * x + 3] < 16) x++;
    if (x == w) continue;
    if (x < l) l = x;
    if (y < t) t = y;
    b = y;
    x = w - 1;
    while (x > r && p[4 * x + 3] < 16) x--;
    if (x > r) r = x;
  }
  box[0] = l; box[1] = t; box[2] = r; box[3] = b;
  return l < r;
}
uint32_t grain_sheet(uint8_t *p, int n, uint32_t seed) {
  for (int i = 0; i < n; i++, p += 4) {
    seed = seed * 1664525u + 1013904223u;
    p[0] = p[1] = p[2] = seed / 4294967296. < .49 ? 0 : 255;
    seed = seed * 1664525u + 1013904223u;
    p[3] = byte_of(pow(seed / 4294967296., 1.6) * 44);
  }
  return seed;
}

/* ---- plutovg's own sums (plutovg-blend.c), for alpha alone ---- */
static inline uint32_t over255(uint32_t t) { return (t + (t >> 8) + 128) >> 8; }
int rub_out(uint32_t *out, int W, int H, const uint32_t *px, int w, int h, const int ink[4], const float v[4], float alpha) {
  enum { MOST = 1024 };
  /* Whole pixels at the left and top, and clear paper where the right and bottom edges are blurred. */
  if (v[0] != floorf(v[0]) || v[1] != floorf(v[1]) || v[2] <= w || v[3] <= h || fabsf(v[0]) > 4096 || fabsf(v[1]) > 4096 || v[2] > MOST || W > MOST
      || ink[2] > w - 2 || ink[3] > h - 2) return 0;
  plutovg_matrix_t m = {v[2] / (float)w, 0, 0, v[3] / (float)h, v[0], v[1]}, one = {1, 0, 0, 1, 0, 0};
  plutovg_matrix_multiply(&m, &m, &one);
  if (!plutovg_matrix_invert(&m, &m)) return 0;
  const uint32_t strength = 255u * (uint32_t)lroundf(alpha * 256) >> 8, rest = 255 - strength;
  int left = v[0] > 0 ? (int)v[0] : 0, right = (int)(v[0] + v[2]), top = v[1] > 0 ? (int)v[1] : 0, bottom = (int)(v[1] + v[3]);
  if (right > W) right = W;
  if (bottom > H) bottom = H;
  if (left >= right || top >= bottom) return 1;
  struct { int16_t from[MOST], to[MOST]; uint8_t part[MOST]; } col;
  uint8_t across[2][MOST];
  int row[2] = {-1, -1}, first = right, last = left;
  const float cx = (float)left + .5f;
  int x = (int)((m.a * cx + m.e) * 65536), step = (int)(m.a * 65536);
  for (int i = left; i < right; i++, x += step) {
    int f = x - 32768, a = f >> 16, b = a + 1 < w ? a + 1 : a;
    if (a < 0) a = 0;
    if (x < 0 || x >> 16 >= w || b < ink[0] || a >= ink[2]) continue;
    if (i < first) first = i;
    last = i + 1;
    col.from[i] = (int16_t)a; col.to[i] = (int16_t)b; col.part[i] = (uint8_t)(f >> 8);
  }
  for (int j = top; j < bottom; j++) {
    const float cy = (float)j + .5f;
    int y = (int)((m.d * cy + m.f) * 65536), f = y - 32768, a = f >> 16, b = a + 1 < h ? a + 1 : a;
    uint32_t part = (uint32_t)(f >> 8) & 255;
    if (a < 0) a = 0;
    if (y < 0 || y >> 16 >= h || b < ink[1] || a >= ink[3]) continue;
    const uint8_t *line[2];
    for (int k = 0; k < 2; k++) {
      int want = k ? b : a, slot = want & 1;
      line[k] = across[slot];
      if (row[slot] == want) continue;
      const uint32_t *p = px + (size_t)want * w;
      for (int i = first; i < last; i++) across[slot][i] = (uint8_t)over255((p[col.from[i]] >> 24) * (255u - col.part[i]) + (p[col.to[i]] >> 24) * col.part[i]);
      row[slot] = want;
    }
    uint8_t *restrict p = (uint8_t *)(out + (size_t)j * W);
    uint8_t keep[MOST];
    for (int i = first; i < last; i++) {
      uint32_t s = over255(line[0][i] * (255u - part) + line[1][i] * part);
      keep[i] = (uint8_t)(over255((255u - s) * strength) + rest);
    }
    for (int i = first; i < last; i++) for (int c = 0; c < 4; c++) p[4 * i + c] = (uint8_t)over255(p[4 * i + c] * (uint32_t)keep[i]);
  }
  return 1;
}
