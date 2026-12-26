/* quick-check.c: quick.c against the generated engine.
 *   python3 prepare.py OUT; cc -DQUICK_CHECK -O2 -w -ffp-contract=off -fno-strict-aliasing -IOUT quick-check.c OUT/west_*.c -lm; ./a.out
 * Every colour and strength for clean, random strokes (QUICK_CHECK keeps the engine's own), and the light's divisions.
 * The light itself, figures, shapes and ground
 * were compared through the whole engine, on every call of six recorded sessions. */
#include "quick.c"
#include "west_internal.h"
#include <stdio.h>
#include <stdlib.h>
static uint32_t slow_clean(uint32_t p) {
  uint32_t a = p >> 24, v[3];
  if (!p || !a) return 0;
  for (int k = 0; k < 3; k++) { v[k] = (((p >> (8 * k) & 255) * 255 + a / 2) & 65535) / a; if (v[k] > 255) v[k] = 255; }
  return (p & 0xff000000) | (v[1] + 38 < v[2] ? v[0] << 16 | v[1] << 8 | v[2] : ((v[2] + 2 * v[1] + v[0]) >> 2) * 0x10101);
}
static uint32_t seed = 1;
static uint32_t dice(void) { seed ^= seed << 13; seed ^= seed >> 17; return seed ^= seed << 5; }
static float real(float a, float b) { return a + (b - a) * (dice() >> 8) / 16777216.f; }
int main(void) {
  enum { SHEET = 1 << 18 };
  static uint8_t engine[65536 + SHEET + 65536 * 4];
  static uint32_t b[1 << 16], eyes[1 << 16], out[1 << 16], want[1 << 16];
  uint8_t *m = engine + 65536;
  uint32_t *a = (uint32_t *)(m + SHEET);
  for (int alpha = 0; alpha < 256; alpha++) /* every value of each colour, beside random others */
    for (int turn = 0; turn < 24; turn++) {
      const int w = turn < 8 ? 256 : 37 + turn * 9, h = 65536 / w, n = w * h;
      quick_wipe(m, SHEET, n * 4);
      for (int i = 0; i < n; i++) if (a[i]) { puts("not wiped"); return 1; }
      int eye = 0, l = w, t = h, r = 0, d = 0;
      for (int i = 0; i < n; i++) {
        int x = i % w, y = i / w;
        a[i] = (uint32_t)alpha << 24 | (dice() & 0xffffff);
        if (turn < 3) a[i] = (a[i] & ~(255u << 8 * turn)) | (i & 255u) << 8 * turn;
        if (turn == 3) a[i] = (uint32_t)alpha << 24 | (i & 255) | (i >> 8) << 8 | (i >> 8) << 16;
        if (turn == 4 && dice() % 3) a[i] = 0;
        if (turn == 5) a[i] = dice();
        if (turn >= 6 && i % 7 == 0) a[i] = 4294965989u;
        if (turn > 8 && (x < turn * 3 || x > w - turn || y < alpha % 40 || y > h - 9)) a[i] = 0;
        if (a[i] == 4294965989u) eyes[eye++] = i;
        b[i] = slow_clean(a[i]);
        uint32_t s = b[i] >> 24, p[3];
        for (int k = 0; k < 3; k++) { p[k] = (b[i] >> 8 * k & 255) * s + 128; p[k] = (p[k] + (p[k] >> 8)) >> 8; }
        want[i] = s << 24 | p[0] << 16 | p[1] << 8 | p[2];
        if (b[i]) { l = x < l ? x : l; r = x >= r ? x + 1 : r; t = y < t ? y : t; d = y + 1; }
      }
      int box[4], into = turn % 5 != 4, old[4] = {dice() % w, dice() % h, 0, 0};
      old[2] = old[0] + dice() % (w - old[0] + 1); old[3] = old[1] + dice() % (h - old[1] + 1);
      const int known = into && turn % 3; /* the paper holds ink there, and nowhere else */
      if (known) for (int i = 0; i < n; i++) out[i] = i % w >= old[0] && i % w < old[2] && i / w >= old[1] && i / w < old[3] ? dice() : 0;
      if (into) quick_into(m, out, w, h, known ? old : NULL);
      uint32_t found = quick_clean(m, SHEET, n, turn % 2);
      if (!into && memcmp(a, b, n * 4)) { puts("clean differs"); return 1; }
      if (quick_done(m, box) != into) { puts("not written out"); return 1; }
      if (into && (memcmp(out, want, n * 4) || (r && (box[0] > l || box[1] > t || box[2] < r || box[3] < d)))) { puts("written out wrong"); return 1; }
      if (found != (turn % 2 ? eye : 0)) { puts("eyes missing"); return 1; }
      for (uint32_t i = 0; i < found; i++) if (quick_eye(m, i) != eyes[i]) { puts("eyes differ"); return 1; }
    }
  puts("clean: same");
  const float by[] = {1.47000003f, 0.660000026f, 0.148000002f, 0.189999998f, 0.0350000262f, 0.0329999998f, 0.75999999f, 190.919998f, 93.f};
  for (int k = 0; k < 9; k++) for (uint32_t i = 0; i < 1u << 23; i++) {
    union { uint32_t b; float f; } x = {.b = 0x3f800000 | i};
    if (vgetq_lane_f32(over(vdupq_n_f32(x.f), by[k]), 0) != x.f / by[k]) { puts("a quotient differs"); return 1; }
  }
  for (int k = 0; k < 65536; k++) if (vgetq_lane_f32(over(vdupq_n_f32((float)k), 255), 0) != (float)k / 255.f) { puts("k / 255 differs"); return 1; }
  for (uint32_t n = 0; n < 65536; n++) for (uint32_t by = 1; by < 256; by++) if ((uint32_t)((float)n * (NEARLY_ONE / (float)by)) != n / by) { puts("n / a differs"); return 1; }
  puts("quotients: same");
  enum { X = 200, Y = 150, AT = 64, PX = 256 };
  size_t bytes = PX + X * Y * 4;
  uint8_t *one = calloc(1, bytes), *two = calloc(1, bytes);
  uint32_t paper[11] = {0, 0, 0, PX, X * Y, X, Y, 0, 0, X, Y};
  for (int i = 0; i < 400000; i++) {
    if (i % 1000 == 0) for (int k = 0; k < X * Y; k++) ((uint32_t *)(one + PX))[k] = dice() % 3 ? dice() : 0;
    if (i % 50 == 0) { paper[7] = dice() % 60; paper[8] = dice() % 50; paper[9] = X - dice() % 60; paper[10] = Y - dice() % 50; if (dice() % 3 == 0) paper[7] = paper[8] = 0, paper[9] = X, paper[10] = Y; }
    memcpy(one + AT, paper, sizeof paper);
    if (i % 1000 == 0) memcpy(two, one, bytes); else memcpy(two + AT, paper, sizeof paper);
    float x = real(-20, X + 20), y = real(-20, Y + 20), far = dice() % 4 ? 12 : 150, x1 = x + real(-far, far), y1 = y + real(-far, far), w = real(0, dice() % 5 ? 4 : 30);
    if (dice() % 10 == 0) y1 = y; if (dice() % 10 == 0) x1 = x; if (dice() % 5 == 0) { x = floorf(x); y = floorf(y); x1 = floorf(x1); y1 = floorf(y1); w = floorf(w); }
    uint32_t color = dice() | (dice() % 3 ? 0xff000000 : 0);
    if (!quick_stroke(two, AT, x, y, x1, y1, w, color)) { puts("stroke left alone"); return 1; }
    f72(one, AT, x, y, x1, y1, w, color);
    if (memcmp(one, two, bytes)) { printf("stroke %d differs\n", i); return 1; }
  }
  puts("strokes: same");
  return 0;
}
