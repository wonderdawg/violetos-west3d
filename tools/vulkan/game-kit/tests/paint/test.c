/* Every shape against brute-force supersampling written without the kit's formulas. */
#include "scene.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static uint8_t *shot;
static float A[32], poly[64][2];
static int poly_n, failures, quiet;
typedef int (*Inside)(float x, float y);
static float along(float x, float y, float *side) {
  float dx = A[2] - A[0], dy = A[3] - A[1], l = hypotf(dx, dy);
  *side = ((x - A[0]) * -dy + (y - A[1]) * dx) / l;
  return ((x - A[0]) * dx + (y - A[1]) * dy) / l;
}
static int capsule(float x, float y) {
  float s, t = along(x, y, &s), l = hypotf(A[2] - A[0], A[3] - A[1]);
  t = t < 0 ? 0 : t > l ? l : t;
  return hypotf(x - A[0] - (A[2] - A[0]) * t / l, y - A[1] - (A[3] - A[1]) * t / l) < A[4];
}
static int butt(float x, float y) { float s, t = along(x, y, &s), l = hypotf(A[2] - A[0], A[3] - A[1]); return t > 0 && t < l && fabsf(s) < A[4] + (A[5] - A[4]) * t / l; }
static int ellipse(float x, float y) { float k = cosf(A[4]), s = sinf(A[4]), u = x - A[0], v = y - A[1]; return powf((u * k + v * s) / A[2], 2) + powf((v * k - u * s) / A[3], 2) < 1; }
static int ring(float x, float y) { float r = hypotf(x - A[0], y - A[1]); return fabsf(r - A[2]) < A[3]; }
static int box(float x, float y) { return x > A[0] && x < A[0] + A[2] && y > A[1] && y < A[1] + A[3]; }
static int crossing(float x, float y) {
  int in = 0;
  for (int i = 0, j = poly_n - 1; i < poly_n; j = i++)
    if ((poly[i][1] > y) != (poly[j][1] > y) && x < (poly[j][0] - poly[i][0]) * (y - poly[i][1]) / (poly[j][1] - poly[i][1]) + poly[i][0]) in ^= 1;
  return in;
}
static void show(void) { if (vgp_end() || vg_seal() || vg_submit(shot)) { fprintf(stderr, "frame failed: %s\n", vg_problem()); exit(1); } }
/* worst: largest single-pixel error; area: relative error of the whole shape. */
static void compare(const char *name, Inside f, float opacity, float worst, float area) {
  float most = 0, got = 0, want = 0;
  show();
  for (int y = 0; y < 220; y++)
    for (int x = 0; x < 220; x++) {
      int n = 0;
      for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) n += f(x + (i + .5f) / 16, y + (j + .5f) / 16);
      float g = shot[(y * VG_W + x) * 4 + 1] / 255.f, w = n / 256.f * opacity;
      most = fmaxf(most, fabsf(g - w)); got += g; want += w;
    }
  float off = fabsf(got - want) / fmaxf(want, 1);
  int bad = most > worst || off > area || want <= 0;
  if (bad) failures++;
  if (bad || !quiet) printf("%s %-22s worst pixel %.3f, area off by %.2f%%\n", bad ? "FAIL" : "ok  ", name, most, off * 100);
}
static void args(int n, const float *v) { memcpy(A, v, (size_t)n * 4); }
#define ARGS(...) do { const float v_[] = {__VA_ARGS__}; args(sizeof v_ / 4, v_); } while (0)
int main(int argc, char **argv) {
  shot = malloc(VG_W * VG_H * 4);
  vg_open();
  vgp_open(&paint_layout);
  uint8_t *t = vg_region(R_IMAGE);
  uint32_t pitch = vg_region_pitch(R_IMAGE);
  for (unsigned y = 0; y < 64; y++) { for (unsigned x = 0; x < 64; x++) { uint8_t p[4] = {(uint8_t)(x * 4), (uint8_t)(y * 4), 0, 255}; memcpy(t + y * pitch + x * 4, p, 4); } vg_region_dirty(R_IMAGE, y * pitch, 256); }
  const uint32_t W = 0xffffffff;
  vgp_begin(); ARGS(30.3f, 40.7f, 170.2f, 121.4f, 6.3f); vgp_line(W, 12.6f, A[0], A[1], A[2], A[3]); compare("round line", capsule, 1, .13f, .01f);
  vgp_begin(); ARGS(30.3f, 40.7f, 170.2f, 121.4f, .3f); vgp_line(W, .6f, A[0], A[1], A[2], A[3]); compare("hairline", capsule, 1, .22f, .03f);
  vgp_begin(); ARGS(30.3f, 140.7f, 170.2f, 21.4f, 5.2f, .4f); vgp_butt(W, 10.4f, .8f, A[0], A[1], A[2], A[3]); compare("tapered stroke", butt, 1, .27f, .02f);
  vgp_begin(); ARGS(100.4f, 90.1f, 61.3f, 17.8f, .7f); vgp_ellipse(W, A[0], A[1], A[2], A[3], A[4]); compare("turned ellipse", ellipse, 1, .16f, .01f);
  vgp_begin(); ARGS(100.4f, 90.1f, 41.3f, 2.2f); vgp_ring(W, 4.4f, A[0], A[1], A[2], A[2], 0); compare("ring", ring, 1, .13f, .01f);
  vgp_begin(); ARGS(20.25f, 30.6f, 100.3f, 40.35f); vgp_rect(W, A[0], A[1], A[2], A[3]); compare("rectangle", box, 1, .06f, .01f);
  vgp_begin(); ARGS(20.f, 30.f, 60.f, 40.f); vgp_clip(20, 30, 80, 70); vgp_rect(W, 0, 0, 200, 200); compare("clip", box, 1, .01f, .001f);
  /* The same line through scale, rotation and translation. */
  vgp_begin();
  { float k = cosf(.5f), s = sinf(.5f); ARGS(60 + 2 * (5 * k - 3 * s), 30 + 2 * (5 * s + 3 * k), 60 + 2 * (50 * k - 20 * s), 30 + 2 * (50 * s + 20 * k), 4); }
  vgp_save(); vgp_translate(60, 30); vgp_rotate(.5f); vgp_scale(2, 2); vgp_line(W, 4, 5, 3, 50, 20); vgp_restore(); compare("transformed line", capsule, 1, .13f, .01f);
  /* Star: concave, both windings, translucent: triangles must meet without seams. */
  for (int turn = 0; turn < 2; turn++) {
    poly_n = 10;
    for (int i = 0; i < 10; i++) { float a = (turn ? -1 : 1) * i * 6.2831853f / 10 + .2f, r = i & 1 ? 34 : 88; poly[i][0] = 105.3f + r * cosf(a); poly[i][1] = 104.6f + r * sinf(a); }
    vgp_begin(); vgp_polygon(0x80ffffff, poly[0], 10); compare(turn ? "star, reversed" : "star, translucent", crossing, 128 / 255.f, .02f, .004f);
  }
  srand(4);
  { int before = failures, trial;
    for (trial = 0; trial < 40; trial++) {
      poly_n = 5 + trial % 25;
      for (int i = 0; i < poly_n; i++) { float a = i * 6.2831853f / poly_n, r = trial & 1 ? 25 + rand() % 70 : 90; poly[i][0] = 105 + r * cosf(a); poly[i][1] = 105 + r * sinf(a); }
      quiet = trial > 1;
      vgp_begin(); vgp_polygon(trial & 2 ? W : 0x80ffffff, poly[0], (unsigned)poly_n); compare(trial & 1 ? "jagged polygon" : "round polygon", crossing, trial & 2 ? 1 : 128 / 255.f, .04f, .004f); /* one row of the 16 x 16 key is .031 */
    }
    quiet = 0;
    printf("%s %d random polygons\n", failures == before ? "ok  " : "FAIL", trial); }
  /* A figure with a hole, turned and scaled. */
  vgp_begin(); ARGS(100, 100, 60, 15); vgp_translate(100, 100); vgp_scale(3, 3); vgp_rotate(.4f); vgp_path(); vgp_arc(0, 0, 25, 25, 0, 0, 6.2831853f); vgp_close(); vgp_move(15, 0); vgp_arc(0, 0, 15, 15, 0, 6.2831853f, 0); vgp_close(); vgp_fill(0x80ffffff); compare("hole", ring, 128 / 255.f, .05f, .01f); /* curves are within a tenth of a pixel */
  /* A translucent bent line has one opacity across its joint. */
  vgp_begin(); { float bent[] = {20, 20, 100, 60, 30, 120, 160, 150}; vgp_polyline(0x80ffffff, 14, bent, 4, 0); } show();
  { int over = 0; for (int y = 0; y < 200; y++) for (int x = 0; x < 200; x++) over += shot[(y * VG_W + x) * 4 + 1] > 134; if (over > 3) { failures++; printf("FAIL translucent joint: %d doubled pixels\n", over); } else puts("ok   translucent joint"); }
  /* Order, opacity and additive light. */
  vgp_begin(); vgp_rect(0xffff0000, 0, 0, 50, 50); vgp_alpha(.5f); vgp_rect(0xff00ff00, 0, 0, 50, 50); vgp_alpha(1); vgp_additive(1); vgp_rect(0xff000040, 0, 0, 50, 50); show();
  { uint8_t *p = shot + (20 * VG_W + 20) * 4; if (abs(p[2] - 128) > 1 || abs(p[1] - 128) > 1 || abs(p[0] - 64) > 1) { failures++; printf("FAIL blend %d %d %d\n", p[2], p[1], p[0]); } else puts("ok   order, opacity, light"); }
  vgp_begin(); vgp_radial(100, 100, 50, 0xffffffff, .2f, 0x99ffffff, .5f, 0x4cffffff, 0x00ffffff); show();
  { int bad = 0; for (int i = 0; i < 48; i++) { float r = (i + .5f) / 50 * 1.f, y = .5f / 50, q = hypotf(r, y), w = q < .2f ? 1 + (.6f - 1) * q / .2f : q < .5f ? .6f + (.298f - .6f) * (q - .2f) / .3f : .298f * (1 - (q - .5f) / .5f); bad += fabsf(shot[(100 * VG_W + 100 + i) * 4] / 255.f - w) > .012f; } if (bad) { failures++; printf("FAIL radial gradient, %d samples\n", bad); } else puts("ok   radial gradient"); }
  vgp_begin(); vgp_sprite(0, W, 10, 10, 64, 64, 0, 0, 64, 64); show();
  { uint8_t *p = shot + ((10 + 40) * VG_W + 10 + 20) * 4; if (abs(p[2] - 80) > 1 || abs(p[1] - 160) > 1) { failures++; printf("FAIL sprite %d %d\n", p[2], p[1]); } else puts("ok   sprite, pixel for pixel"); }
  /* A cell enlarged four times never shows its neighbours: red is x * 4 inside texels 16 to 31. */
  vgp_begin(); vgp_sprite(0, W, 10, 10, 64, 64, 16, 32, 32, 48); show();
  { int bad = 0; for (int i = 0; i < 64; i++) { float u = fminf(fmaxf(16 + (i + .5f) / 4, 16.5f), 31.5f) - .5f, v = fminf(fmaxf(32 + (i + .5f) / 4, 32.5f), 47.5f) - .5f;
      uint8_t *p = shot + ((10 + i) * VG_W + 10 + i) * 4; bad += fabsf(p[2] - u * 4) > 1.6f || fabsf(p[1] - v * 4) > 1.6f; }
    if (bad) { failures++; printf("FAIL cell edges, %d samples\n", bad); } else puts("ok   cell edges"); }
  /* A repeating cell, 10 x 12 texels at (20, 20), scaled by 3: compare with wrapped bilinear sampling. */
  { uint8_t cell[14][12][4]; srand(9);
    for (int y = 1; y < 13; y++) for (int x = 1; x < 11; x++) for (int k = 0; k < 4; k++) cell[y][x][k] = k == 3 ? 255 : rand() & 255;
    for (int y = 1; y < 13; y++) { memcpy(cell[y][0], cell[y][10], 4); memcpy(cell[y][11], cell[y][1], 4); }
    memcpy(cell[0], cell[12], 48); memcpy(cell[13], cell[1], 48);
    for (int y = 0; y < 14; y++) memcpy(t + (19 + y) * pitch + 19 * 4, cell[y], 48);
    vg_region_dirty(R_IMAGE, 19 * pitch, 14 * pitch);
    vgp_begin(); vgp_scale(3, 3); vgp_translate(-7, -5); vgp_tiled(0, W, 7, 5, 60, 60, 20, 20, 10, 12); show();
    int bad = 0;
    for (int y = 0; y < 180; y++) for (int x = 0; x < 180; x++) {
      float u = 7 + (x + .5f) / 3 - .5f, v = 5 + (y + .5f) / 3 - .5f; int i = (int)floorf(u), j = (int)floorf(v); float fx = u - i, fy = v - j;
      float want = 0; for (int q = 0; q < 4; q++) want += (q & 1 ? fx : 1 - fx) * (q & 2 ? fy : 1 - fy) * cell[(j + (q >> 1)) % 12 + 1][(i + (q & 1)) % 10 + 1][0];
      bad += fabsf(shot[(y * VG_W + x) * 4 + 2] - want) > 2.5f; }
    if (bad) { failures++; printf("FAIL repeating cell, %d pixels\n", bad); } else puts("ok   repeating cell"); }
  /* A kept list drawn with a matrix equals drawing directly. */
  uint8_t *direct = malloc(VG_W * VG_H * 4);
  for (int pass = 0; pass < 2; pass++) {
    VgpList list = {0, 0};
    if (pass) { if (vgp_list_begin(500)) return 1; for (int i = 0; i < 200; i++) vgp_line(0xff000000u | (unsigned)i * 70000u, 2, i % 20, i / 10, i % 13 + 20, i % 17); list = vgp_list_end(); }
    vgp_begin(); vgp_translate(200, 300); vgp_scale(5, 5); vgp_rotate(.3f); vgp_alpha(.7f);
    if (pass) vgp_list(list); else for (int i = 0; i < 200; i++) vgp_line(0xff000000u | (unsigned)i * 70000u, 2, i % 20, i / 10, i % 13 + 20, i % 17);
    show();
    if (!pass) memcpy(direct, shot, VG_W * VG_H * 4);
    else { if (memcmp(direct, shot, VG_W * VG_H * 4)) { failures++; puts("FAIL kept list"); } else puts("ok   kept list"); vgp_list_free(list); }
  }
  /* A colour over a whole picture is drawn with it: by the fast shader, or by the general one after a clipped line. */
  for (int general = 0; general < 2; general++) for (int pass = 0; pass < 2; pass++) {
    vgp_begin(); vgp_rect(0xff406080, 0, 0, VG_W, VG_H);
    if (general) { vgp_save(); vgp_clip(0, 0, VG_W, VG_H); vgp_line(W, 40, 0, 0, VG_W, VG_H); vgp_restore(); }
    vgp_alpha(.7f); vgp_blue(9); vgp_sprite(0, W, -60, -80, VG_W + 120, VG_H + 160, 0, 0, 16, 16); vgp_blue(0);
    unsigned before = vgp_stats().shapes;
    vgp_alpha(pass ? .001f : .5f); if (pass) vgp_line(0x01000000, 1, -9, -9, -9, -8);
    vgp_alpha(.5f); vgp_rect(0xa0d08030, 0, 0, VG_W, VG_H);
    if (!pass && vgp_stats().shapes != before) { failures++; puts("FAIL the colour was drawn apart"); }
    show();
    if (!pass) memcpy(direct, shot, VG_W * VG_H * 4);
    else { int bad = 0; for (int i = 0; i < VG_W * VG_H * 4; i++) bad += abs(direct[i] - shot[i]) > 1; if (bad) { failures++; printf("FAIL colour over a picture, %d samples differ\n", bad); } else puts("ok   colour over a picture"); }
  }
  /* Large pictures and fills take the fast shader; a clip sends the same ones through the general one. */
  for (int pass = 0; pass < 2; pass++) {
    vgp_begin(); vgp_translate(40.3f, 60.6f); if (pass) vgp_clip(0, 0, VG_W, VG_H);
    vgp_rect(0xff804020, -100, -100, 1000, 2000); vgp_line(W, 9, 0, 0, 300, 400); vgp_alpha(.6f); vgp_rotate(.1f);
    vgp_blue(9); vgp_sprite(0, 0xffc0ffe0, 20, 30, 300, 200, 0, 0, 16, 16); vgp_blue(0); vgp_ellipse(W, 200, 200, 60, 60, 0);
    vgp_tiled(0, W, 50, 250, 300, 200, 20, 20, 10, 12); vgp_additive(1); vgp_sprite(0, W, 100, 100, 200, 300, 40, 40, 60, 60); vgp_rect(0x40ff8000, 90.5f, 40.5f, 200, 100);
    vgp_set_matrix((VgpMatrix){2, 0, 0, 2, 1, 3}); vgp_rect(0x9020ff80, 100, 100, 90, 90); vgp_tiled(0, W, 3, 300, 340, 200, 20, 20, 10, 12);
    show();
    if (!pass) memcpy(direct, shot, VG_W * VG_H * 4);
    else { int bad = 0; for (int i = 0; i < VG_W * VG_H * 4; i++) bad += abs(direct[i] - shot[i]) > 1; if (bad) { failures++; printf("FAIL fast pictures, %d samples differ\n", bad); } else puts("ok   fast pictures"); }
  }
  /* Long translucent strokes are cut into bands; in a kept list they stay whole. */
  { int bad = 0; srand(5);
    for (int trial = 0; trial < 12; trial++) {
      float bent[40][2]; int n = 3 + trial * 3, tall = trial % 3;
      for (int i = 0; i < n; i++) { bent[i][0] = tall == 0 ? 50 + rand() % 600 : 200 + i * 3 + rand() % 9; bent[i][1] = tall == 1 ? 40 + i * 1200.f / n : 60 + rand() % 1300; }
      for (int pass = 0; pass < 2; pass++) {
        VgpList list = {0, 0};
        if (pass) { if (vgp_list_begin(20)) return 1; vgp_polyline(0x60ffffff, .7f + trial, bent[0], (unsigned)n, trial & 1); list = vgp_list_end(); }
        vgp_begin(); vgp_translate(3, 4); vgp_rotate(trial * .02f);
        if (pass) vgp_list(list); else vgp_polyline(0x60ffffff, .7f + trial, bent[0], (unsigned)n, trial & 1);
        show();
        if (!pass) memcpy(direct, shot, VG_W * VG_H * 4);
        else { for (int i = 0; i < VG_W * VG_H * 4; i++) bad += abs(direct[i] - shot[i]) > 1; vgp_list_free(list); }
      } }
    if (bad) { failures++; printf("FAIL banded strokes, %d samples differ\n", bad); } else puts("ok   banded strokes"); }
  /* The list allocator returns everything, in any order. */
  VgpList many[300];
  for (int round = 0; round < 3; round++) {
    for (int i = 0; i < 300; i++) { if (vgp_list_begin(66)) { puts("FAIL allocator"); return 1; } for (int k = 0; k <= i % 60; k++) vgp_line(W, 1, 0, 0, 1, 1); many[i] = vgp_list_end(); }
    for (int i = 0; i < 300; i++) vgp_list_free(many[(i * 7 + round) % 300]);
  }
  if (vgp_list_begin(20000)) { failures++; puts("FAIL allocator is fragmented"); } else { vgp_list_free(vgp_list_end()); puts("ok   list allocator"); }
  /* Full capacity draws; one shape too many is reported, never dropped quietly. */
  vgp_begin(); for (int i = 0; i < 40000; i++) vgp_line(W, 1, i % 700, i / 50, i % 700 + 3, i / 50); show();
  vgp_begin(); for (int i = 0; i < 40001; i++) vgp_line(W, 1, 0, 0, 1, 1);
  if (vgp_end() != 1) { failures++; puts("FAIL overflow report"); } else puts("ok   overflow is reported");
  if (argc > 1) { FILE *o = fopen(argv[1], "wb"); fwrite(shot, 1, VG_W * VG_H * 4, o); fclose(o); }
  printf("%s\n", failures ? "paint: FAIL" : "paint: pass");
  return failures != 0;
}
