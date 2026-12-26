#include "quick.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#pragma STDC FP_CONTRACT OFF
#ifndef __aarch64__
#error "only for arm64, as the phone and the Mac are"
#endif
#include <arm_neon.h>

/* ---- Clean ---- */
#define NEARLY_ONE 1.0000002f
/* n / a for whole numbers of 16 bits, by the inverse of a. It comes out a little large, never a whole step: quick-check.c tries them all. */
static inline uint32x4_t share(uint32x4_t n, float32x4_t inverse) { return vcvtq_u32_f32(vmulq_f32(vcvtq_f32_u32(n), inverse)); }
static inline uint8x8_t straight(uint16x8_t c, uint16x8_t a, float32x4_t al, float32x4_t ah) {
  /* (c * 255 + a / 2) / a, at most 255; al and ah: the inverse of a. */
  uint16x8_t n = vmlaq_n_u16(vshrq_n_u16(a, 1), c, 255);
  uint32x4_t l = share(vmovl_u16(vget_low_u16(n)), al), h = share(vmovl_high_u16(n), ah);
  return vqmovn_u16(vcombine_u16(vqmovn_u32(l), vqmovn_u32(h)));
}
static inline uint8x16_t grey_of(uint8x16_t r, uint8x16_t g, uint8x16_t b) {
  uint16x8_t l = vaddq_u16(vaddl_u8(vget_low_u8(r), vget_low_u8(b)), vshll_n_u8(vget_low_u8(g), 1));
  uint16x8_t h = vaddq_u16(vaddl_high_u8(r, b), vshll_high_n_u8(g, 1));
  return vshrn_high_n_u16(vshrn_n_u16(l, 2), h, 2);
}
typedef struct { uint8x16x4_t straight, out; } Clean;
static inline uint8x16_t times(uint8x16_t c, uint8x16_t a) {
  uint16x8_t l = vmull_u8(vget_low_u8(c), vget_low_u8(a)), h = vmull_high_u8(c, a);
  return vraddhn_high_u16(vraddhn_u16(l, vrshrq_n_u16(l, 8)), h, vrshrq_n_u16(h, 8));
}
static inline Clean clean16(uint8x16x4_t p) { /* blue, green, red, alpha */
  uint8x16_t a = p.val[3];
  int full = vminvq_u8(a) == 255;
  if (!full) {
    uint16x8_t l = vmovl_u8(vget_low_u8(a)), h = vmovl_high_u8(a);
    const float32x4_t ONE = vdupq_n_f32(NEARLY_ONE);
    float32x4_t a0 = vdivq_f32(ONE, vcvtq_f32_u32(vmovl_u16(vget_low_u16(l)))), a1 = vdivq_f32(ONE, vcvtq_f32_u32(vmovl_high_u16(l))), a2 = vdivq_f32(ONE, vcvtq_f32_u32(vmovl_u16(vget_low_u16(h)))), a3 = vdivq_f32(ONE, vcvtq_f32_u32(vmovl_high_u16(h)));
    uint8x16_t some = vtstq_u8(a, a); /* clear pixels become 0 */
    for (int k = 0; k < 3; k++)
      p.val[k] = vandq_u8(some, vcombine_u8(straight(vmovl_u8(vget_low_u8(p.val[k])), l, a0, a1), straight(vmovl_high_u8(p.val[k]), h, a2, a3)));
  }
  uint8x16_t b = p.val[0], g = p.val[1], r = p.val[2], grey = grey_of(r, g, b), red = vcgtq_u8(vqsubq_u8(r, g), vdupq_n_u8(38));
  Clean c;
  c.straight.val[0] = vbslq_u8(red, r, grey); c.straight.val[1] = vbslq_u8(red, g, grey); c.straight.val[2] = vbslq_u8(red, b, grey);
  c.straight.val[3] = c.out.val[3] = a;
  for (int k = 0; k < 3; k++) c.out.val[2 - k] = full ? c.straight.val[k] : times(c.straight.val[k], a);
  return c;
}
/* Kept in the room below the engine's memory, so each copy of the engine has its own. */
enum { SHEETS = 8, EYES = 664 * 928 };
typedef struct {
  struct { uint32_t at, bytes, from, end; int known; } sheet[SHEETS]; /* where a sheet has ink, in bytes */
  uint32_t *out, *eye, room; /* room for so many tubes */
  void *tubes;
  int w, h, done, box[4], old[4];
} Room;
static Room *room(uint8_t *m) { return (Room *)(void *)(m - 4096); }
void quick_forget(uint8_t *m) { memset(room(m)->sheet, 0, sizeof room(m)->sheet); }
void quick_into(uint8_t *m, uint32_t *out, int w, int h, const int old[4]) {
  Room *r = room(m);
  r->out = out; r->w = w; r->h = h; r->done = 0;
  memcpy(r->old, old ? old : (const int[4]){0, 0, w, h}, sizeof r->old);
}
int quick_done(uint8_t *m, int box[4]) {
  Room *r = room(m);
  int done = r->done;
  r->out = NULL; r->done = 0;
  if (done) memcpy(box, r->box, sizeof r->box);
  return done;
}
uint32_t quick_eye(uint8_t *m, uint32_t i) { return room(m)->eye[i]; }
static int sheet_of(Room *r, uint32_t at) { for (int i = 0; i < SHEETS; i++) if (r->sheet[i].at == at) return i; return -1; }
void quick_wipe(uint8_t *m, uint32_t at, uint32_t bytes) {
  Room *r = room(m);
  int i = sheet_of(r, at);
  if (i >= 0 && r->sheet[i].known && r->sheet[i].bytes == bytes) memset(m + at + r->sheet[i].from, 0, r->sheet[i].end - r->sheet[i].from);
  else memset(m + at, 0, bytes);
  if (i >= 0) r->sheet[i].known = 0; /* until quick_clean() has seen the new picture */
}
/* How many pixels from s on are clear, up to `most`: all of them, or a whole number of sixteens. */
static int clear_run(const uint32_t *s, int most) {
  int n = 0;
  for (; n + 64 <= most; n += 64) {
    uint32x4_t any = vdupq_n_u32(0);
    for (int k = 0; k < 64; k += 16) {
      const uint32x4x4_t v = vld1q_u32_x4(s + n + k);
      any = vorrq_u32(any, vorrq_u32(vorrq_u32(v.val[0], v.val[1]), vorrq_u32(v.val[2], v.val[3])));
    }
    if (vmaxvq_u32(any)) break;
  }
  for (; n + 16 <= most; n += 16) {
    const uint32x4x4_t v = vld1q_u32_x4(s + n);
    if (vmaxvq_u32(vorrq_u32(vorrq_u32(v.val[0], v.val[1]), vorrq_u32(v.val[2], v.val[3])))) return n;
  }
  for (int k = n; k < most; k++) if (s[k]) return n;
  return most;
}
/* Clears [from, to) of a row, of which only [left, right) may have ink. */
static void clear(uint32_t *q, int from, int to, int left, int right) {
  from = from > left ? from : left; to = to < right ? to : right;
  if (from < to) memset(q + from, 0, (size_t)(to - from) * 4);
}
uint32_t quick_clean(uint8_t *m, uint32_t at, uint32_t n, int want) {
  Room *r = room(m);
  uint32_t *px = (uint32_t *)(m + at), *out = r->out && !r->done && (uint32_t)r->w * (uint32_t)r->h == n ? r->out : NULL, eyes = 0;
  const int w = out ? r->w : (int)n, h = out ? r->h : 1;
  int left = w, top = h, right = 0, bottom = 0;
  uint32_t from = n, end = 0;
  if (want && !r->eye && !(r->eye = malloc(EYES * 4))) abort();
  for (int y = 0; y < h; y++) {
    uint32_t *p = px + (size_t)y * (size_t)w, *q = out ? out + (size_t)y * (size_t)w : NULL;
    const int had = q && y >= r->old[1] && y < r->old[3], l0 = had ? r->old[0] : 0, r0 = had ? r->old[2] : 0; /* old ink */
    int a = w, b = 0;
    for (int x = 0; x < w;) {
      const int blank = clear_run(p + x, w - x);
      if (blank) { if (q) clear(q, x, x + blank, l0, r0); x += blank; continue; }
      uint32_t rest[16], small[16];
      const int k = w - x < 16 ? w - x : 16;
      uint32_t *s = p + x;
      if (k < 16) { memset(rest, 0, sizeof rest); memcpy(rest, s, (size_t)k * 4); s = rest; }
      if (want) for (int i = 0; i < k; i++) if (s[i] == 4294965989u && eyes < EYES) r->eye[eyes++] = (uint32_t)(p - px) + (uint32_t)(x + i);
      const Clean c = clean16(vld4q_u8((uint8_t *)s));
      if (!q) { vst4q_u8((uint8_t *)s, c.straight); if (k < 16) memcpy(p + x, rest, (size_t)k * 4); }
      else if (k == 16) vst4q_u8((uint8_t *)(q + x), c.out);
      else { vst4q_u8((uint8_t *)small, c.out); memcpy(q + x, small, (size_t)k * 4); }
      a = x < a ? x : a; b = x + k;
      x += k;
    }
    if (a >= b) continue;
    left = a < left ? a : left; right = b > right ? b : right;
    top = y < top ? y : top; bottom = y + 1;
    uint32_t first = (uint32_t)(p - px) + (uint32_t)a, last = (uint32_t)(p - px) + (uint32_t)b;
    from = first < from ? first : from; end = last;
  }
  int i = sheet_of(r, at);
  if (i < 0) i = sheet_of(r, 0);
  if (i >= 0) { r->sheet[i].at = at; r->sheet[i].bytes = n * 4; r->sheet[i].from = (from < end ? from : 0) * 4; r->sheet[i].end = end * 4; r->sheet[i].known = 1; }
  if (out) { r->done = 1; r->box[0] = left; r->box[1] = top; r->box[2] = right; r->box[3] = bottom; }
  return eyes;
}

/* ---- Stroke ---- */
static uint32_t word(const uint8_t *m, uint32_t at) { uint32_t v; memcpy(&v, m + at, 4); return v; }
static int32_t whole(float v) { return vcvts_s32_f32(v); } /* as WebAssembly: NaN is 0, and the ends hold */
static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }
int quick_stroke(uint8_t *m, uint32_t at, float x0, float y0, float x1, float y1, float width, uint32_t color) {
  uint32_t length = word(m, at + 16), across = word(m, at + 20);
  int left = (int)word(m, at + 28), top = (int)word(m, at + 32), right = (int)word(m, at + 36), bottom = (int)word(m, at + 40);
  if (!(isfinite(x0) && isfinite(y0) && isfinite(x1) && isfinite(y1) && isfinite(width))) return 0;
  if (left < 0 || top < 0 || across > 8192 || right > (int)across || bottom > 8192 || (bottom > 0 && (uint32_t)bottom * across > length)) return 0;
  float r = (width + 1.f) * .5f;
  int r0 = least(whole(ceilf((x0 > x1 ? x0 : x1) + r)), right), l0 = most(whole(floorf((x0 < x1 ? x0 : x1) - r)), left);
  if (r0 <= l0) return 1;
  int b0 = least(whole(ceilf((y0 > y1 ? y0 : y1) + r)), bottom), t0 = most(whole(floorf((y0 < y1 ? y0 : y1) - r)), top);
  if (b0 <= t0) return 1;
  float dx = x1 - x0, dy = y1 - y0, d = dx * dx + dy * dy, steep = fabsf(dy);
  float span = steep > 0.1f ? r * sqrtf(d) / steep : 1e9f, slope = steep > 0.1f ? dx / dy : 0.f, inverse = d > 0 ? 1.f / d : 0.f;
  const float32x4_t DX = vdupq_n_f32(dx), DY = vdupq_n_f32(dy), INV = vdupq_n_f32(inverse), R = vdupq_n_f32(r), RR = vdupq_n_f32(r * r), X0 = vdupq_n_f32(x0), half = vdupq_n_f32(.5f), zero = vdupq_n_f32(0), one = vdupq_n_f32(1);
  const uint8x16_t ink = vreinterpretq_u8_u32(vdupq_n_u32(color | 0xff000000));
  const uint32x4_t full = vdupq_n_u32(256);
  static const int32_t steps[4] = {0, 1, 2, 3};
  const int32x4_t step = vld1q_s32(steps);
  uint32_t *pixels = (uint32_t *)(m + word(m, at + 12));
  for (int y = t0; y < b0; y++) {
    float v = (float)y + .5f - y0, middle = x0 + slope * v;
    int from = most(whole(floorf(middle - span)), l0), to = least(whole(ceilf(span + middle)), r0);
    if (from >= to) continue;
    const float32x4_t V = vdupq_n_f32(v), along = vdupq_n_f32(dy * v);
    const int32x4_t end = vdupq_n_s32(to);
    uint32_t *row = pixels + (size_t)y * across, *stop = pixels + length;
    for (int x = from; x < to; x += 4) {
      int32x4_t i = vaddq_s32(vdupq_n_s32(x), step);
      float32x4_t u = vsubq_f32(vaddq_f32(vcvtq_f32_s32(i), half), X0);
      float32x4_t t = vminq_f32(vmaxq_f32(vmulq_f32(INV, vaddq_f32(along, vmulq_f32(DX, u))), zero), one);
      float32x4_t p = vsubq_f32(u, vmulq_f32(DX, t)), q = vsubq_f32(V, vmulq_f32(DY, t));
      float32x4_t far = vaddq_f32(vmulq_f32(p, p), vmulq_f32(q, q));
      uint32x4_t in = vandq_u32(vcltq_f32(far, RR), vcltq_s32(i, end));
      if (!vmaxvq_u32(in)) continue;
      /* How much ink, in 256ths; all of it covers. */
      uint32x4_t a = vandq_u32(in, vminq_u32(vcvtq_u32_f32(vmulq_n_f32(vsubq_f32(R, vsqrtq_f32(far)), 256.f)), full));
      uint32_t edge[4], *out = row + x;
      int whole_ = out + 4 <= stop;
      if (!whole_) { memset(edge, 0, sizeof edge); memcpy(edge, out, (size_t)(stop - out) * 4); }
      uint8x16_t old = vreinterpretq_u8_u32(vld1q_u32(whole_ ? out : edge));
      uint16x4_t n = vmovn_u32(a);
      uint16x8_t a0 = vcombine_u16(vdup_lane_u16(n, 0), vdup_lane_u16(n, 1)), a1 = vcombine_u16(vdup_lane_u16(n, 2), vdup_lane_u16(n, 3));
      uint16x8_t F = vdupq_n_u16(256);
      uint16x8_t l = vmlaq_u16(vmulq_u16(vmovl_u8(vget_low_u8(ink)), a0), vmovl_u8(vget_low_u8(old)), vsubq_u16(F, a0));
      uint16x8_t h = vmlaq_u16(vmulq_u16(vmovl_high_u8(ink), a1), vmovl_high_u8(old), vsubq_u16(F, a1));
      uint32x4_t made = vreinterpretq_u32_u8(vrshrn_high_n_u16(vrshrn_n_u16(l, 8), h, 8));
      if (whole_) vst1q_u32(out, made); else { vst1q_u32(edge, made); memcpy(out, edge, (size_t)(stop - out) * 4); }
    }
  }
  return 1;
}

/* ---- Light ---- */
enum { ACROSS = 512, LAMPS = 64 };
/* land.rs value(), for a row of points: its cells lie side by side, so neighbours share their corners. */
typedef struct {
  float wide, high;
  uint32_t seed;
  uint16_t cell[ACROSS];
  float right[ACROSS], upper[ACROSS], lower[ACROSS], corner[ACROSS + 8];
  int first, cells, row, some;
  float down;
} Noise;
static inline float smooth(float u) { return u * u * (3.f - (u + u)); }
static inline float32x4_t smooth4(float32x4_t u) { return vmulq_f32(vmulq_f32(u, u), vsubq_f32(vdupq_n_f32(3), vaddq_f32(u, u))); }
static inline float32x4_t fade(float32x4_t v) { return vsubq_f32(vdupq_n_f32(1), smooth4(vminq_f32(vmaxq_f32(v, vdupq_n_f32(0)), vdupq_n_f32(1)))); } /* 1 - ease() */
static inline float32x4_t speck(uint32x4_t column, uint32_t row) {
  uint32x4_t v = vaddq_u32(veorq_u32(column, vdupq_n_u32(row)), vdupq_n_u32(12345));
  for (int i = 0; i < 2; i++) v = vmulq_n_u32(veorq_u32(vshrq_n_u32(v, 16), v), 73244475u);
  v = veorq_u32(vandq_u32(v, vdupq_n_u32(65535)), vshrq_n_u32(v, 16));
  return vaddq_f32(vdivq_f32(vcvtq_f32_u32(v), vdupq_n_f32(65535)), vdupq_n_f32(-.5f));
}
static void corners(const Noise *k, float *out, int row) {
  const uint32_t y = (uint32_t)row * 19349663u ^ k->seed;
  static const uint32_t place[4] = {0, 1, 2, 3};
  for (int i = 0; i < k->cells + 2; i += 4) vst1q_f32(out + i, speck(vmulq_n_u32(vaddq_u32(vdupq_n_u32((uint32_t)(k->first + i)), vld1q_u32(place)), 73856093u), y));
}
static void between(const Noise *k, const float *corner, float *out, int n) {
  for (int i = 0; i < n; i++) out[i] = (1.f - k->right[i]) * corner[k->cell[i]] + k->right[i] * corner[k->cell[i] + 1];
}
static void noise_row(Noise *k, float y, int n) {
  float v = y / k->high;
  int row = whole(floorf(v));
  k->down = smooth(v - (float)row);
  if (k->some && row == k->row) return;
  if (k->some && row == k->row + 1) memcpy(k->upper, k->lower, (size_t)n * 4);
  else { corners(k, k->corner, row); between(k, k->corner, k->upper, n); }
  corners(k, k->corner, (int)((uint32_t)row + 1u));
  between(k, k->corner, k->lower, n);
  k->row = row; k->some = 1;
}
static inline float32x4_t noise4(const Noise *k, int i) {
  return vaddq_f32(vmulq_n_f32(vld1q_f32(k->upper + i), 1.f - k->down), vmulq_n_f32(vld1q_f32(k->lower + i), k->down));
}
#define K(x) vdupq_n_f32(x)
#define ADD vaddq_f32
#define SUB vsubq_f32
#define MUL vmulq_f32
#define DIV vdivq_f32
/* x / c for the constants below, without a division: the remainder of the first guess corrects it. The same
 * float for every x (quick-check.c tries them all). */
static inline float32x4_t over(float32x4_t x, float c) {
  const float one = 1.f / c;
  const float32x4_t q = vmulq_n_f32(x, one);
  return vfmaq_n_f32(q, vfmsq_n_f32(x, q, c), one);
}
int quick_light(uint8_t *m, const Light *l) {
  const int nx = (int)l->nx, ny = (int)l->ny;
  if (l->nx > ACROSS || l->ny > 65536 || word(m, 1098820) < l->nx * l->ny) return 0;
  Noise noise[3] = {{.wide = 135, .high = 68, .seed = 37}, {.wide = 57, .high = 24, .seed = 112}, {.wide = 17, .high = 6, .seed = 24}};
  float at[ACROSS];
  for (int i = 0; i < nx || i % 4; i++) {
    at[i] = l->x0 + l->spacing * (float)i;
    for (int k = 0; k < 3; k++) {
      float v = at[i] / noise[k].wide;
      int c = whole(floorf(v));
      noise[k].right[i] = smooth(v - (float)c);
      if (!i) noise[k].first = c;
      c = (int)((uint32_t)c - (uint32_t)noise[k].first);
      if (c < 0 || c >= ACROSS) return 0; /* a coarser grid than the game's */
      noise[k].cell[i] = (uint16_t)c;
      noise[k].cells = c;
    }
  }
  uint8_t *out = m + word(m, 1098816);
  float blast = 0, blast_x = 0, blast_y = 0;
  if (word(m, 1098840) == 1) {
    float now, born;
    memcpy(&now, m + 1099368, 4); memcpy(&born, m + 1098852, 4); memcpy(&blast_x, m + 1098844, 4); memcpy(&blast_y, m + 1098848, 4);
    float u = (now - born) / 0.340000004f;
    u = u < 0 ? 0 : u; u = u > 1 ? 1 : u;
    blast = 1.f - smooth(u);
  }
  for (int j = 0; j < ny; j++) {
    const float y = l->y0 + l->spacing * (float)j, dy0 = l->inverse * (y - l->from_y), lean = dy0 * 0.0890000015f, hot = (y - l->hot_y) * (y - l->hot_y);
    for (int k = 0; k < 3; k++) noise_row(&noise[k], y, nx);
    float lamps[LAMPS][4]; /* those that reach this row: x, the square of the height above, radius, strength */
    int lit = 0;
    for (uint32_t n = 0; n < l->lamp_count; n++) {
      float lamp[4];
      memcpy(lamp, m + l->lamps + 16 * n, 16);
      const float reach = lamp[2] + 15.f, up = y - lamp[1], tall = up * 0.949999988f;
      if (!(fabsf(up) < reach) || lamp[0] + reach < at[0] - 1 || lamp[0] - reach > at[nx - 1] + 1) continue;
      if (lit == LAMPS) return 0;
      lamp[1] = tall * tall;
      memcpy(lamps[lit++], lamp, 16);
    }
    for (int i = 0; i < nx; i += 4) {
      const float32x4_t x = vld1q_f32(at + i), bank = noise4(&noise[0], i), tufts = noise4(&noise[1], i);
      const float32x4_t rag = ADD(MUL(noise4(&noise[2], i), K(0.0170000009f)), ADD(MUL(bank, K(0.0649999976f)), MUL(tufts, K(0.0270000007f))));
      const float32x4_t dy = ADD(K(dy0), MUL(tufts, K(0.0399999991f)));
      const float32x4_t dx = ADD(ADD(K(lean), MUL(K(l->inverse), SUB(x, K(l->from_x)))), MUL(bank, K(0.0320000015f)));
      const float32x4_t bent = vminq_f32(vmaxq_f32(dy, K(-1)), K(1));
      const float32x4_t r = ADD(rag, vsqrtq_f32(ADD(MUL(MUL(dy, dy), K(0.699000001f)), MUL(MUL(dx, dx), ADD(MUL(bent, K(-0.109999999f)), K(0.560000002f))))));
      const float32x4_t edge = ADD(MUL(bank, K(0.057f)), r);
      float32x4_t sum = ADD(MUL(fade(over(ADD(r, K(-0.170000002f)), 1.47000003f)), K(0.187999994f)), K(0.0179999992f));
      sum = ADD(sum, MUL(fade(over(ADD(edge, K(-0.550000012f)), 0.660000026f)), K(0.209999993f)));
      sum = ADD(MUL(fade(over(ADD(r, K(-0.824999988f)), 0.148000002f)), K(0.310000002f)), sum);
      sum = ADD(MUL(fade(over(ADD(edge, K(-0.939999998f)), 0.189999998f)), K(0.155000001f)), sum);
      sum = ADD(MUL(fade(over(ADD(ADD(MUL(rag, K(0.600000024f)), r), K(-0.944999993f)), 0.0350000262f)), K(0.115000002f)), sum);
      float32x4_t light = ADD(ADD(MUL(bank, K(0.0379999988f)), MUL(tufts, K(0.0140000004f))), sum);
      const uint32x4_t rim = vandq_u32(vcgeq_f32(r, K(0.720000029f)), vcltq_f32(r, K(1.16999996f)));
      const float32x4_t line = fade(over(vabsq_f32(ADD(ADD(rag, edge), K(-0.963f))), 0.0329999998f));
      light = vbslq_f32(rim, ADD(light, MUL(line, K(-0.0719999969f))), light);
      const float32x4_t in = smooth4(vminq_f32(vmaxq_f32(over(ADD(r, K(-0.340000004f)), 0.75999999f), K(0)), K(1)));
      light = MUL(SUB(K(1), MUL(K(l->dim), ADD(MUL(in, K(0.209999993f)), K(0.649999976f)))), light);
      const float32x4_t wide = MUL(rag, K(104));
      for (int n = 0; n < lit; n++) {
        const float *lamp = lamps[n];
        const float32x4_t q = SUB(x, K(lamp[0]));
        const uint32x4_t near = vcltq_f32(vabsq_f32(q), K(lamp[2] + 15.f));
        if (!vmaxvq_u32(near)) continue;
        const float32x4_t pool = MUL(K(lamp[3]), fade(DIV(ADD(ADD(wide, vsqrtq_f32(ADD(MUL(q, q), K(lamp[1])))), K(-9)), K(lamp[2] + -9.f))));
        light = vbslq_f32(near, ADD(light, MUL(vmaxq_f32(SUB(K(1.02999997f), light), K(0)), pool)), light);
      }
      if (blast > 0) {
        const float32x4_t q = SUB(x, K(blast_x));
        const float up = y - blast_y;
        light = ADD(light, MUL(SUB(K(1.25999999f), light), MUL(K(blast), fade(over(ADD(vsqrtq_f32(ADD(MUL(q, q), K(up * up))), K(-12)), 190.919998f)))));
      }
      if (l->flash > 0) {
        const float32x4_t q = SUB(x, K(l->hot_x));
        light = ADD(light, MUL(MUL(K(l->flash), fade(over(ADD(vsqrtq_f32(ADD(K(hot), MUL(q, q))), K(-5)), 93.f))), ADD(MUL(light, K(-0.910000026f)), K(1.14999998f))));
      }
      float32x4_t paper = ADD(K(l->lift), SUB(ADD(MUL(K(l->gain), light), K(-0.0469999984f)), K(l->drop)));
      const float32x4_t s = SUB(K(1), vminq_f32(vmaxq_f32(paper, K(0)), K(1)));
      const uint32x4_t a = vcvtq_u32_f32(MUL(K(l->top), MUL(K(l->dark), SUB(s, MUL(K(l->ambient), MUL(s, MUL(s, s)))))));
      uint32_t four[4];
      vst1q_u32(four, vorrq_u32(vdupq_n_u32(l->colour), vshlq_n_u32(a, 24)));
      memcpy(out + ((size_t)j * l->nx + (size_t)i) * 4, four, (size_t)(nx - i < 4 ? nx - i : 4) * 4);
    }
  }
  return 1;
}

/* ---- Figures ---- */
void quick_limb(uint8_t *cells, uint32_t from, uint32_t end, const Limb *t, uint32_t material) {
  static const int32_t steps[4] = {0, 1, 2, 3};
  const uint32x4_t step = vreinterpretq_u32_s32(vld1q_s32(steps)), stop = vdupq_n_u32(end);
  const float32x4_t DX = K(t->dx), DY = K(t->dz_y), LEAN = K(t->lean), INV = K(t->inverse), V = K(t->dy);
  for (uint32_t x = from; x < end; x += 4, cells += 64) {
    float32x4x4_t cell = vld4q_f32((float *)cells); /* depth, strength, light, strand and material */
    const uint32x4_t i = vaddq_u32(vdupq_n_u32(x), step);
    uint32x4_t in = vbicq_u32(vcltq_u32(i, stop), vandq_u32(vcgeq_f32(cell.val[1], K(1)), vcgtq_f32(cell.val[0], K(t->closest))));
    const float32x4_t dx = SUB(vcvtq_f32_u32(i), K(t->ax));
    const float32x4_t u = vminq_f32(vmaxq_f32(MUL(INV, ADD(LEAN, MUL(DX, dx))), K(0)), K(1));
    const float32x4_t ax = SUB(dx, MUL(DX, u)), ay = SUB(V, MUL(DY, u)), dist = ADD(MUL(ax, ax), MUL(ay, ay));
    const float32x4_t r = ADD(K(t->r), MUL(K(t->dr), u)), outer = ADD(r, K(0.579999983f)), inner = ADD(r, K(-0.419999987f));
    in = vbicq_u32(in, vcgtq_f32(dist, MUL(outer, outer)));
    if (!vmaxvq_u32(in)) continue;
    const uint32x4_t inside = vandq_u32(vcgtq_f32(r, K(0.419999987f)), vcltq_f32(dist, MUL(inner, inner)));
    const float32x4_t alpha = vbslq_f32(inside, K(1), vminq_f32(SUB(outer, vsqrtq_f32(dist)), K(1)));
    in = vbicq_u32(in, vcleq_f32(alpha, K(0)));
    const float32x4_t cap = vsqrtq_f32(vmaxq_f32(SUB(MUL(r, r), dist), K(0)));
    const float32x4_t depth = ADD(K(t->lamp), ADD(ADD(K(t->az), MUL(K(t->dz), u)), cap));
    const float32x4_t was = cell.val[0], had = cell.val[1], more = vmaxq_f32(alpha, had);
    const uint32x4_t under = vandq_u32(in, vandq_u32(vcgtq_f32(had, K(0.550000012f)), vcltq_f32(depth, was)));
    const uint32x4_t weak = vandq_u32(vcgtq_f32(had, alpha), vcltq_f32(depth, ADD(was, K(0.360000014f))));
    const uint32x4_t over = vbicq_u32(vbicq_u32(in, under), weak);
    cell.val[1] = vbslq_f32(vorrq_u32(under, over), more, had);
    cell.val[0] = vbslq_f32(over, depth, was);
    const float32x4_t lit = MUL(DIV(K(1), vmaxq_f32(r, K(0.639999986f))), ADD(ADD(MUL(ax, K(-0.519999981f)), MUL(ay, K(-0.819999993f))), MUL(cap, K(0.189999998f))));
    cell.val[2] = vbslq_f32(over, vminq_f32(vmaxq_f32(lit, K(0)), K(1)), cell.val[2]);
    const float32x4_t strand = ADD(MUL(u, K(0.779999971f)), MUL(MUL(K(t->cross), SUB(MUL(DY, ax), MUL(DX, ay))), K(1.75999999f)));
    const uint32x4_t tag = vorrq_u32(vmovl_u16(vreinterpret_u16_s16(vqmovn_s32(vcvtmq_s32_f32(strand)))), vdupq_n_u32(material << 16));
    const uint32x4_t old = vreinterpretq_u32_f32(cell.val[3]);
    cell.val[3] = vreinterpretq_f32_u32(vbslq_u32(vandq_u32(over, vdupq_n_u32(0xffffff)), tag, old));
    vst4q_f32((float *)cells, cell);
  }
}
uint32_t quick_blank(const uint8_t *cells, uint32_t at, uint32_t end) {
  const float *c = (const float *)cells;
  for (; at + 4 <= end; at += 4) if (vminvq_u32(vcltq_f32(vld4q_f32(c + (size_t)at * 4).val[1], K(0.00999999978f))) == 0) break;
  while (at < end && c[(size_t)at * 4 + 1] < 0.00999999978f) at++;
  return at;
}
static inline uint32x4_t salt4(uint32x4_t v) {
  v = vaddq_u32(v, vdupq_n_u32(12345));
  for (int i = 0; i < 2; i++) v = vmulq_n_u32(veorq_u32(vshrq_n_u32(v, 16), v), 73244475u);
  return veorq_u32(vshrq_n_u32(v, 16), v);
}
static inline uint32_t salt1(uint32_t v) {
  v += 12345;
  for (int i = 0; i < 2; i++) v = (v >> 16 ^ v) * 73244475u;
  return v >> 16 ^ v;
}
/* One pixel's four channels side by side, so that one product blends them all. */
static inline uint64_t apart(uint32_t p) { return (p & 0xff00ff) | (uint64_t)(p & 0xff00ff00) << 24; }
static inline uint32_t blend(uint32_t was, uint64_t colour, uint32_t a) { /* a of 256 */
  const uint64_t p = apart(was), v = ((p << 8) + a * (colour - p) + 0x80008000800080u) >> 8 & 0xff00ff00ff00ffu;
  return (uint32_t)(v | v >> 24);
}
typedef struct { uint32_t *pixels, length, across; int left, top, right, bottom; } Paper;
static inline Paper paper_of(uint8_t *m, uint32_t canvas) {
  return (Paper){(uint32_t *)(m + word(m, canvas + 12)), word(m, canvas + 16), word(m, canvas + 20), (int)word(m, canvas + 28), (int)word(m, canvas + 32), (int)word(m, canvas + 36), (int)word(m, canvas + 40)};
}
static inline void grit(const Paper *p, int x, int y, float grain, float cover, uint32_t near, uint32_t frame, uint32_t count) {
  static const float broad[24] = {2.68000007f, 1.57000005f, .839999974f, .839999974f, 1.57000005f, .839999974f, 2.68000007f, 1.57000005f, .839999974f, .839999974f, 1.57000005f, .839999974f,
                                  .839999974f, 1.57000005f, .839999974f, .839999974f, 1.57000005f, .839999974f, .839999974f, 1.57000005f, .839999974f, .839999974f, 1.57000005f, .839999974f};
  static const uint32_t turn[24] = {0, 941, 1882, 2823, 3764, 4705, 5646, 6587, 7528, 8469, 9410, 10351, 11292, 12233, 13174, 14115, 15056, 15997, 16938, 17879, 18820, 19761, 20702, 21643};
  const uint32_t far = salt1(near ^ frame);
  const float32x4_t size = K(grain), strong = K(cover);
  int32_t px[24], py[24];
  uint32_t strength[24], at[24];
  if (count > 24) count = 24; /* 19 at most */
  /* The furthest falls 2.68 grains away. On nearly every figure all of them stay on the paper. */
  const int far_out = (int)(grain * 2.68000007f) + 2;
  const int free = grain < 64 && x - far_out >= p->left && x + far_out < p->right && y - far_out >= p->top && y + far_out < p->bottom && p->left >= 0 && p->top >= 0
                   && (uint32_t)(y + far_out) * p->across + (uint32_t)(x + far_out) < p->length;
  for (uint32_t j = 0; j < count; j += 4) {
    uint32x4_t from = vdupq_n_u32(j < 4 ? near : far);
    if (j == 4) from = vsetq_lane_u32(near, from, 0);
    const uint32x4_t s = salt4(vaddq_u32(from, vld1q_u32(turn + j)));
    const float32x4_t scale = MUL(MUL(size, vld1q_f32(broad + j)), K(0.0078125f));
    const float32x4_t dx = vcvtq_f32_s32(vsubq_s32(vreinterpretq_s32_u32(vandq_u32(s, vdupq_n_u32(255))), vdupq_n_s32(128)));
    const float32x4_t dy = vcvtq_f32_s32(vsubq_s32(vreinterpretq_s32_u32(vandq_u32(vshrq_n_u32(s, 8), vdupq_n_u32(255))), vdupq_n_s32(128)));
    const int32x4_t to_x = vaddq_s32(vcvtaq_s32_f32(MUL(scale, dx)), vdupq_n_s32(x)), to_y = vaddq_s32(vcvtaq_s32_f32(MUL(scale, dy)), vdupq_n_s32(y));
    vst1q_u32(at + j, vmlaq_n_u32(vreinterpretq_u32_s32(to_x), vreinterpretq_u32_s32(to_y), p->across));
    if (!free) { vst1q_s32(px + j, to_x); vst1q_s32(py + j, to_y); }
    float32x4_t a = ADD(MUL(vcvtq_f32_u32(vshrq_n_u32(s, 24)), K(0.00170000002f)), K(0.209999993f));
    if (!j) a = vsetq_lane_f32(0.170000002f, a, 0);
    vst1q_u32(strength + j, vminq_u32(vcvtq_u32_f32(MUL(MUL(strong, a), K(256))), vdupq_n_u32(256)));
  }
  for (uint32_t j = 0; j < count; j++) {
    if (!free && (px[j] < p->left || px[j] >= p->right || py[j] < p->top || py[j] >= p->bottom || at[j] >= p->length)) continue;
    p->pixels[at[j]] = blend(p->pixels[at[j]], 0x00ff000a000b000cu, strength[j]); /* 0xff0b0a0c */
  }
}
void quick_grit(uint8_t *m, uint32_t canvas, uint32_t x, uint32_t y, float grain, float cover, uint32_t near, uint32_t frame, uint32_t count) {
  const Paper paper = paper_of(m, canvas);
  grit(&paper, (int)x, (int)y, grain, cover, near, frame, count);
}

/* f73(): one pixel laid over what is there. */
static inline void lay(const Paper *p, int x, int y, uint32_t colour, float cover) {
  const uint32_t at = p->across * (uint32_t)y + (uint32_t)x;
  if (!(cover > 0) || x < p->left || x >= p->right || y < p->top || y >= p->bottom || at >= p->length) return;
  p->pixels[at] = cover >= 1 ? colour | 0xff000000 : blend(p->pixels[at], apart(colour | 0xff000000), (uint32_t)(cover * 256.f));
}
/* ink.rs draw(): the rows of a shape that has no outline, its left and right ends blended. */
void quick_poly(uint8_t *m, const Poly *f) {
  const Paper p = paper_of(m, f->canvas);
  const float *at = (const float *)(m + f->points);
  float *xs = (float *)(m + f->ends);
  for (int32_t y = f->top; y < f->bottom; y++) {
    const float v = (float)y + 0.5f;
    float ax = at[2 * f->count - 2], ay = at[2 * f->count - 1];
    uint32_t n = 0;
    for (uint32_t i = 0; i < f->count; i++) {
      const float bx = at[2 * i], by = at[2 * i + 1];
      if ((ay > v) != (by > v) && n < 64) xs[n++] = ax + (bx - ax) * ((v - ay) / (by - ay));
      ax = bx; ay = by;
    }
    if (n == 2) { if (xs[0] > xs[1]) { const float t = xs[0]; xs[0] = xs[1]; xs[1] = t; } }
    else for (uint32_t i = 1; i < n; i++) { /* as total_cmp: the bits of the negative ones count backwards */
      int32_t *b = (int32_t *)(void *)xs, one = b[i];
#define ORDER(b) ((b) ^ (int32_t)((uint32_t)((b) >> 31) >> 1))
      uint32_t k = i;
      while (k && ORDER(b[k - 1]) > ORDER(one)) { b[k] = b[k - 1]; k--; }
#undef ORDER
      b[k] = one;
    }
    for (uint32_t i = 0; i + 1 < n; i += 2) {
      const float x0 = xs[i], x1 = xs[i + 1];
      const int left = whole(floorf(x0)), right = whole(floorf(x1));
      if (left == right) { lay(&p, left, y, f->colour, x1 - x0); continue; }
      lay(&p, left, y, f->colour, (truncf(x0) - x0) + 1.f);
      lay(&p, right, y, f->colour, x1 - truncf(x1));
      int a = left + 1 > p.left ? left + 1 : p.left, b = right < p.right ? right : p.right;
      if (right <= left + 1 || y < p.top || y >= p.bottom || (uint32_t)y * p.across + (uint32_t)b > p.length) continue;
      for (uint32_t *q = p.pixels + (uint32_t)y * p.across; a < b; a++) q[a] = f->colour;
    }
  }
}
/* One row of a figure's cells: how far forward, how solid, how light, and which strand of what. */
enum { WIDE = 1024 };
typedef struct { int from, end; float depth[WIDE + 8], solid[WIDE + 8], light[WIDE + 8]; uint32_t strand[WIDE + 8]; } Line;
typedef struct { Limb t; float middle, slope, reach; uint32_t from, end, top, bottom, tag; int slanted; } Tube;
/* quick_limb() on a Line. Where nothing is solid yet the other three are not read, so only `solid` is ever cleared. */
static void limb_line(Line *l, uint32_t from, uint32_t end, const Limb *t, uint32_t tag) {
  static const float steps[4] = {0, 1, 2, 3};
  static const uint32_t places[4] = {0, 1, 2, 3};
  const float32x4_t DX = K(t->dx), DY = K(t->dz_y), LEAN = K(t->lean), INV = K(t->inverse), V = K(t->dy), CLOSEST = K(t->closest), AX = K(t->ax),
                    R = K(t->r), DR = K(t->dr), AZ = K(t->az), DZ = K(t->dz), LAMP = K(t->lamp), CROSS = K(t->cross), ONE = K(1), NONE = K(0);
  const uint32x4_t TAG = vdupq_n_u32(tag), stop = vdupq_n_u32(end);
  const int even = t->dr == 0;
  const float32x4_t share = even ? DIV(ONE, vmaxq_f32(ADD(R, MUL(DR, NONE)), K(0.639999986f))) : NONE;
  for (uint32_t x = from; x < end; x += 4) {
    const float32x4_t was = vld1q_f32(l->depth + 4 + x), had = vld1q_f32(l->solid + 4 + x);
    const uint32x4_t whole = vcgeq_f32(had, ONE);
    uint32x4_t in = vbicq_u32(vdupq_n_u32(~0u), vandq_u32(whole, vcgtq_f32(was, CLOSEST)));
    if (x + 4 > end) in = vandq_u32(in, vcltq_u32(vaddq_u32(vdupq_n_u32(x), vld1q_u32(places)), stop));
    if (!vmaxvq_u32(in)) continue;
    const float32x4_t dx = SUB(ADD(vdupq_n_f32((float)x), vld1q_f32(steps)), AX);
    const float32x4_t u = vminq_f32(vmaxq_f32(MUL(INV, ADD(LEAN, MUL(DX, dx))), NONE), ONE);
    const float32x4_t ax = SUB(dx, MUL(DX, u)), ay = SUB(V, MUL(DY, u)), dist = ADD(MUL(ax, ax), MUL(ay, ay));
    const float32x4_t r = ADD(R, MUL(DR, u)), outer = ADD(r, K(0.579999983f)), inner = ADD(r, K(-0.419999987f));
    in = vbicq_u32(in, vcgtq_f32(dist, MUL(outer, outer)));
    const float32x4_t axis = ADD(AZ, MUL(DZ, u));
    in = vbicq_u32(in, vandq_u32(whole, vcltq_f32(ADD(LAMP, ADD(axis, r)), was))); /* cannot reach what is in front */
    if (!vmaxvq_u32(in)) continue;
    const uint32x4_t inside = vandq_u32(vcgtq_f32(r, K(0.419999987f)), vcltq_f32(dist, MUL(inner, inner)));
    float32x4_t alpha = ONE;
    if (vmaxvq_u32(vbicq_u32(in, inside))) {
      alpha = vbslq_f32(inside, ONE, vminq_f32(SUB(outer, vsqrtq_f32(dist)), ONE));
      in = vbicq_u32(in, vcleq_f32(alpha, NONE));
    }
    const float32x4_t cap = vsqrtq_f32(vmaxq_f32(SUB(MUL(r, r), dist), NONE)), depth = ADD(LAMP, ADD(axis, cap));
    const uint32x4_t under = vandq_u32(in, vandq_u32(vcgtq_f32(had, K(0.550000012f)), vcltq_f32(depth, was)));
    const uint32x4_t weak = vandq_u32(vcgtq_f32(had, alpha), vcltq_f32(depth, ADD(was, K(0.360000014f))));
    const uint32x4_t over = vbicq_u32(vbicq_u32(in, under), weak);
    vst1q_f32(l->solid + 4 + x, vbslq_f32(vorrq_u32(under, over), vmaxq_f32(alpha, had), had));
    if (!vmaxvq_u32(over)) continue;
    vst1q_f32(l->depth + 4 + x, vbslq_f32(over, depth, was));
    const float32x4_t part = even ? share : DIV(ONE, vmaxq_f32(r, K(0.639999986f)));
    const float32x4_t lit = MUL(part, ADD(ADD(MUL(ax, K(-0.519999981f)), MUL(ay, K(-0.819999993f))), MUL(cap, K(0.189999998f))));
    vst1q_f32(l->light + 4 + x, vbslq_f32(over, vminq_f32(vmaxq_f32(lit, NONE), ONE), vld1q_f32(l->light + 4 + x)));
    const float32x4_t strand = ADD(MUL(u, K(0.779999971f)), MUL(MUL(CROSS, SUB(MUL(DY, ax), MUL(DX, ay))), K(1.75999999f)));
    const uint32x4_t is = vorrq_u32(vmovl_u16(vreinterpret_u16_s16(vqmovn_s32(vcvtmq_s32_f32(strand)))), TAG);
    vst1q_u32(l->strand + 4 + x, vbslq_u32(over, is, vld1q_u32(l->strand + 4 + x)));
  }
}
static void ink_line(const Paper *paper, const Figure *f, const Line *l, const Line *up, const Line *down, int y, uint32_t row_salt) {
  enum { GRAPHITE = 6, HATCH = 7 }; /* two ways to ink */
  /* By material: what is added, the strand's weight and the band's. The fifth and those after the sixth are inked otherwise. */
  static const float inks[8][4] = {{5, 11, 15}, {6, 19, 13}, {10, 25, 34}, {19, 43, 61}, {168, 0, 0}, {0, 0, 0}, {2, 0, 0}, {2, 0, 0}};
  static const uint32_t place[4] = {0, 1, 2, 3};
  const int tall = y >= paper->top && y < paper->bottom, hatch = f->mode == HATCH;
  const uint32_t count = hatch ? 3 : f->grit;
  for (int i = l->from; i < l->end; i += 4) {
    const float *here = l->solid + 4 + i;
    const float32x4_t solid = vld1q_f32(here);
    const uint32x4_t seen = vcgeq_f32(solid, K(0.00999999978f)); /* none past the end: the line is clear there */
    if (!vmaxvq_u32(seen)) continue;
    const uint32x4_t near = salt4(vaddq_u32(vdupq_n_u32(row_salt + (uint32_t)i), vld1q_u32(place)));
    /* k / 255: a product, put right by what it is off. quick-check.c tries every k. */
    const float32x4_t noise = over(vcvtq_f32_u32(vandq_u32(near, vdupq_n_u32(255))), 255);
    const uint32x4_t tag = vld1q_u32(l->strand + 4 + i), material = vshrq_n_u32(tag, 16);
    /* The rim: a cell next to one that is not solid. */
    uint32x4_t rim = vdupq_n_u32(~0u);
    if (up && down) rim = vcltq_f32(vminq_f32(vminq_f32(vld1q_f32(here - 1), vld1q_f32(here + 1)), vminq_f32(vld1q_f32(down->solid + 4 + i), vld1q_f32(up->solid + 4 + i))), K(0.860000014f));
    const int32x4_t strand = vmovl_s16(vreinterpret_s16_u16(vmovn_u32(tag)));
    const uint32x4_t fifth = vcleq_u32(vmlaq_n_u32(vdupq_n_u32(0x19999999), vreinterpretq_u32_s32(strand), 0xcccccccd), vdupq_n_u32(0x33333332));
    const float32x4_t one = vreinterpretq_f32_u32(vandq_u32(vbicq_u32(fifth, vceqq_u32(vandq_u32(near, vdupq_n_u32(3)), vdupq_n_u32(1))), vreinterpretq_u32_f32(K(1))));
    const float32x4_t light = ADD(MUL(ADD(noise, K(-0.5f)), K(0.460000008f)), vld1q_f32(l->light + 4 + i));
    const float32x4_t band = vbslq_f32(vcgtq_f32(light, K(0.74000001f)), K(1), vbslq_f32(vcgtq_f32(light, K(0.479999989f)), K(0.379999995f), K(0)));
    uint32_t of[4];
    vst1q_u32(of, vandq_u32(seen, vminq_u32(material, vdupq_n_u32(7))));
    const float32x4x2_t p = vtrnq_f32(vld1q_f32(inks[of[0]]), vld1q_f32(inks[of[1]])), q = vtrnq_f32(vld1q_f32(inks[of[2]]), vld1q_f32(inks[of[3]]));
    const float32x4_t base = vcombine_f32(vget_low_f32(p.val[0]), vget_low_f32(q.val[0])), thread = vcombine_f32(vget_low_f32(p.val[1]), vget_low_f32(q.val[1])),
                      wide = vcombine_f32(vget_high_f32(p.val[0]), vget_high_f32(q.val[0]));
    const uint32x4_t cloth = vcltq_u32(material, vdupq_n_u32(4)), pale = vceqq_u32(material, vdupq_n_u32(4)), eye = vceqq_u32(material, vdupq_n_u32(5));
    float32x4_t ink = ADD(MUL(band, wide), MUL(MUL(light, one), thread));
    ink = vbslq_f32(cloth, ink, vbslq_f32(pale, ADD(MUL(light, K(67)), MUL(one, K(-30))), MUL(noise, K(1.5f))));
    /* The usual ink, of any material; then what the two ways make of cloth. */
    float32x4_t grey = ADD(vbslq_f32(vceqq_u32(material, vdupq_n_u32(6)), K(0), MUL(MUL(noise, noise), K(9))), ADD(ink, base));
    grey = vminq_f32(vmaxq_f32(grey, K(0)), K(253));
    uint32x4_t colour = vaddq_u32(vmulq_n_u32(vcvtq_u32_f32(grey), 65793), vbslq_u32(pale, vdupq_n_u32(4278321152u), vdupq_n_u32(4278190082u)));
    if (hatch) {
      const float32x4_t inner = ADD(MUL(MUL(light, light), K(24)), ADD(MUL(noise, K(6)), ADD(base, MUL(ink, K(1.22000003f)))));
      colour = vbslq_u32(cloth, vaddq_u32(vmulq_n_u32(vcvtq_u32_f32(vbslq_f32(rim, K(8), inner)), 65793), vdupq_n_u32(4278190080u)), colour);
    } else if (f->mode == GRAPHITE) {
      const float32x4_t inner = ADD(MUL(band, K(45)), ADD(MUL(noise, K(13)), ADD(ADD(MUL(vmaxq_f32(light, K(0)), K(59)), K(22)), MUL(one, K(36)))));
      const float32x4_t all = vminq_f32(vbslq_f32(rim, ADD(MUL(noise, K(80)), K(171)), inner), K(255));
      colour = vbslq_u32(cloth, vaddq_u32(vmulq_n_u32(vcvtq_u32_f32(all), 65793), vdupq_n_u32(4278190080u)), colour);
    }
    if (f->flash) colour = vdupq_n_u32(4294704639u);
    colour = vbslq_u32(eye, vdupq_n_u32(f->flash ? 4278913548u : 4294965989u), colour);
    const uint32x4_t rough = vandq_u32(vandq_u32(rim, cloth), seen);
    const float32x4_t cover = vbslq_f32(rough, MUL(ADD(MUL(noise, K(0.340000004f)), K(0.660000026f)), solid), solid);
    const int x = f->x + i;
    if (tall && x >= paper->left && x + 4 <= paper->right && !vmaxvq_u32(rough) && vminvq_u32(vcgtq_f32(cover, K(0.995000005f)))) {
      const uint32_t to = paper->across * (uint32_t)y + (uint32_t)x;
      if (to + 4 <= paper->length) { vst1q_u32(paper->pixels + to, colour); continue; }
    }
    uint32_t shows[4], coarse[4], salt[4], tint[4];
    float covers[4];
    vst1q_u32(shows, seen); vst1q_u32(coarse, rough); vst1q_u32(salt, near); vst1q_u32(tint, colour); vst1q_f32(covers, cover);
    for (int k = 0; k < 4; k++) {
      if (!shows[k]) continue;
      if (coarse[k] && count) grit(paper, x + k, y, f->grain * (hatch ? 0.469999999f : of[k] == 1 ? 1.73000002f : 1.21000004f), covers[k], salt[k], f->frame, count);
      lay(paper, x + k, y, tint[k], covers[k] > 0.995000005f ? 1.f : covers[k]);
    }
  }
}
static inline float more(float a, float b) { return a > b ? a : b; }
static inline float less(float a, float b) { return a < b ? a : b; }
static inline uint32_t count_of(float v) { return vcvts_u32_f32(v); } /* as WebAssembly's saturating one */
/* One tube of the figure, as every row will need it. No if it is outside. */
static int tube_of(Tube *b, const uint8_t *tube, const Figure *f) {
  float v[8];
  memcpy(v, tube, sizeof v);
  const float x = (float)f->x + 0.5f, y = (float)f->y + 0.5f, r0 = v[6], r1 = v[7], ay = v[1] - y, by = v[4] - y, ax = v[0] - x, bx = v[3] - x;
  const uint32_t w = (uint32_t)f->w, h = (uint32_t)f->h, material = tube[32];
  b->end = count_of(more(r0 + ax, r1 + bx) + 2.f); b->bottom = count_of(more(ay + r0, by + r1) + 2.f);
  if (b->end > w) b->end = w;
  if (b->bottom > h) b->bottom = h;
  b->from = count_of(more(less(ax - r0, bx - r1) + -1.f, 0)); b->top = count_of(more(less(ay - r0, by - r1) + -1.f, 0));
  if (b->from >= b->end || b->top >= b->bottom) return 0;
  const float thick = more(r0, r1), dy = by - ay, dx = bx - ax, wide = thick + 1.f, steep = fabsf(dy);
  b->t = (Limb){.r = r0, .dr = r1 - r0, .az = v[2], .dz = v[5] - v[2], .ax = ax, .dx = dx, .dz_y = dy, .lamp = material == 5 ? f->lamp : 0};
  b->t.closest = (more(v[2], v[5]) + thick) + b->t.lamp;
  b->t.inverse = 1.f / more(dx * dx + dy * dy, 0x1.a36e2ep-14f);
  b->t.cross = sqrtf(b->t.inverse);
  b->slope = copysignf(1.f, dy) * (dx / more(steep, 0x1.0624dep-10f));
  b->reach = wide * (fabsf(b->slope) + 1.f);
  b->slanted = steep > wide * 0x1.ccccccp+0f;
  b->middle = ay; b->tag = material << 16;
  return 1;
}
void quick_figure(uint8_t *m, const Figure *f) {
  Room *r = room(m);
  if (f->w <= 0 || f->h <= 0) return;
  if (f->w > WIDE) abort(); /* prepare.py asks quick_fits() first */
  if (r->room < f->count) {
    free(r->tubes);
    r->room = f->count + 256;
    if (!(r->tubes = malloc(r->room * (sizeof(Tube) + sizeof(uint16_t) * 2)))) abort();
  }
  Tube *tubes = r->tubes;
  uint16_t *order = (uint16_t *)(void *)(tubes + r->room), *live = order + r->room;
  uint32_t n = 0, next = 0, lives = 0;
  for (uint32_t i = 0; i < f->count; i++) n += tube_of(&tubes[n], m + f->tubes + i * 36, f);
  /* The tubes by their first row; those of one row stay in the figure's order. */
  for (uint32_t i = 0; i < n; i++) { uint32_t k = i; while (k && tubes[order[k - 1]].top > tubes[i].top) { order[k] = order[k - 1]; k--; } order[k] = (uint16_t)i; }
  const Paper paper = paper_of(m, f->canvas);
  Line lines[3];
  for (int i = 0; i < 3; i++) lines[i].solid[2] = lines[i].solid[3] = 0;
  /* Each row's cells are made just before the row above it is inked: three rows are all that is kept. */
  for (int y = 0; y <= f->h; y++) {
    if (y < f->h) {
      Line *l = &lines[y % 3];
      memset(l->solid + 3, 0, ((size_t)f->w + 5) * sizeof(float));
      l->from = f->w; l->end = 0;
      for (; next < n && tubes[order[next]].top == (uint32_t)y; next++) { uint32_t k = lives++; while (k && live[k - 1] > order[next]) { live[k] = live[k - 1]; k--; } live[k] = order[next]; }
      uint32_t kept = 0;
      for (uint32_t i = 0; i < lives; i++) {
        Tube *b = &tubes[live[i]];
        if (b->bottom <= (uint32_t)y) continue;
        live[kept++] = live[i];
        const float down = (float)y - b->middle;
        uint32_t from = b->from, end = b->end;
        if (b->slanted) {
          const float at = b->t.ax + b->slope * down;
          const uint32_t a = count_of(at - b->reach), z = count_of((b->reach + at) + 1.f);
          from = a > from ? a : from; end = z < end ? z : end;
          if (from >= end) continue;
        }
        b->t.dy = down; b->t.lean = b->t.dz_y * down;
        if ((int)from < l->from) l->from = (int)from;
        if ((int)end > l->end) l->end = (int)end;
        limb_line(l, from, end, &b->t, b->tag);
      }
      lives = kept;
    }
    if (!y) continue;
    const int at = y - 1;
    const uint32_t salt = salt1((uint32_t)(at + f->y - f->line) * 2137u ^ f->salt);
    ink_line(&paper, f, &lines[at % 3], at ? &lines[(at + 2) % 3] : NULL, y < f->h ? &lines[y % 3] : NULL, at + f->y, salt + (uint32_t)(f->x - f->column));
  }
}

/* One of the ground's three sizes of bump along one side: which corner, and how near. */
typedef struct { uint32_t corner[52]; float from[52], to[52]; } Side;
static void side_of(Side *s, uint32_t start, float size, uint32_t prime) {
  for (uint32_t i = 0; i < 52; i++) {
    const float at = (float)(int32_t)(start + (i << 3)) / size, whole = floorf(at), f = at - (float)(int32_t)whole;
    s->corner[i] = (uint32_t)(int32_t)whole * prime;
    s->to[i] = (f * f) * (3.f - (f + f));
    s->from[i] = 1.f - s->to[i];
  }
}
static inline float32x4_t bump(uint32x4_t corner, uint32_t line) {
  uint32x4_t n = vaddq_u32(veorq_u32(corner, vdupq_n_u32(line)), vdupq_n_u32(12345));
  n = vmulq_n_u32(veorq_u32(vshrq_n_u32(n, 16), n), 73244475u);
  n = vmulq_n_u32(veorq_u32(vshrq_n_u32(n, 16), n), 73244475u);
  n = veorq_u32(vandq_u32(n, vdupq_n_u32(65535)), vshrq_n_u32(n, 16));
  return vaddq_f32(vdivq_f32(vcvtq_f32_u32(n), vdupq_n_f32(65535.f)), vdupq_n_f32(-0.5f));
}
void quick_heights(float *heights, uint32_t left, uint32_t top, uint32_t salt) {
  enum { ACROSS = 73856093, DOWN = 19349663 };
  static const struct { float wide, tall; uint32_t salt; } sizes[3] = {{445, 399, 31337}, {314, 85, 30845}, {55, 38, 31292}};
  Side x[3], y[3];
  for (int k = 0; k < 3; k++) { side_of(&x[k], left, sizes[k].wide, ACROSS); side_of(&y[k], top, sizes[k].tall, DOWN); }
  for (int j = 0; j < 49; j++) {
    float row[52];
    for (int i = 0; i < 52; i += 4) {
      float32x4_t v[3];
      for (int k = 0; k < 3; k++) {
        const uint32_t s = salt ^ sizes[k].salt, l0 = y[k].corner[j] ^ s, l1 = (y[k].corner[j] + DOWN) ^ s;
        const uint32x4_t c0 = vld1q_u32(x[k].corner + i), c1 = vaddq_u32(c0, vdupq_n_u32(ACROSS));
        const float32x4_t from = vld1q_f32(x[k].from + i), to = vld1q_f32(x[k].to + i);
        v[k] = vaddq_f32(vmulq_n_f32(vaddq_f32(vmulq_f32(from, bump(c0, l0)), vmulq_f32(to, bump(c1, l0))), y[k].from[j]),
                         vmulq_n_f32(vaddq_f32(vmulq_f32(from, bump(c0, l1)), vmulq_f32(to, bump(c1, l1))), y[k].to[j]));
      }
      vst1q_f32(row + i, vaddq_f32(vmulq_n_f32(v[2], 0.119999997f), vaddq_f32(vmulq_n_f32(v[0], 1.16999996f), vmulq_n_f32(v[1], 0.409999996f))));
    }
    memcpy(heights + j * 49, row, 49 * sizeof *row);
  }
}
void quick_dirt(uint32_t *out, const float *heights, const uint32_t *ramp, uint32_t top, uint32_t salt) {
  /* The random number of each of eight pixels, straight from the one before them all. */
  static const uint32_t times[8] = {1664525u, 389569705u, 2940799637u, 158984081u, 2862450781u, 3211393721u, 1851289957u, 3934847009u},
                        plus[8] = {1013904223u, 1196435762u, 3519870697u, 2868466484u, 1649599747u, 2670642822u, 1476291629u, 2748932008u};
  static const float steps[8] = {0, 1, 2, 3, 4, 5, 6, 7};
  const uint32x4_t t0 = vld1q_u32(times), t1 = vld1q_u32(times + 4), p0 = vld1q_u32(plus), p1 = vld1q_u32(plus + 4);
  const float32x4_t s0 = vld1q_f32(steps), s1 = vld1q_f32(steps + 4);
  const int32x4_t none = vdupq_n_s32(0), most = vdupq_n_s32(255), middle = vdupq_n_s32(128);
  for (uint32_t y = 0; y < 384; y++) {
    uint32_t n = ((y + top) * 19349663u ^ salt) + 12345u;
    n = ((n >> 16) ^ n) * 73244475u;
    n = ((n >> 16) ^ n) * 73244475u;
    n = (n & 16777215u) ^ (n >> 16);
    const float down = (float)(y & 7) * 0.125f, up = 1.f - down, *row = heights + (y >> 3) * 49;
    float right = up * row[0] + down * row[49];
    for (int i = 0; i < 48; i++, out += 8) {
      const float left = right;
      right = up * row[i + 1] + down * row[i + 50];
      const float32x4_t from = vdupq_n_f32(left), by = vdupq_n_f32(right - left);
#define GREY(t, p, s) ({ \
      const uint32x4_t r = vaddq_u32(vmulq_u32(vdupq_n_u32(n), t), p); \
      const int32x4_t d = vsubq_s32(vreinterpretq_s32_u32(vaddq_u32(vandq_u32(vshrq_n_u32(r, 9), vdupq_n_u32(255)), vshrq_n_u32(r, 24))), most); \
      const int32x4_t grain = vshrq_n_s32(vaddq_s32(d, vreinterpretq_s32_u32(vshrq_n_u32(vreinterpretq_u32_s32(vshrq_n_s32(d, 31)), 29))), 3); /* d / 8 */ \
      const int32x4_t v = vcvtq_s32_f32(vmulq_n_f32(vaddq_f32(from, vmulq_n_f32(vmulq_f32(by, s), 0.125f)), 29.f)); \
      vminq_s32(vmaxq_s32(vaddq_s32(v, vaddq_s32(grain, middle)), none), most); })
      const uint16x8_t g = vcombine_u16(vmovn_u32(vreinterpretq_u32_s32(GREY(t0, p0, s0))), vmovn_u32(vreinterpretq_u32_s32(GREY(t1, p1, s1))));
#undef GREY
      const uint64x2_t at = vreinterpretq_u64_u16(g);
      const uint64_t a = vgetq_lane_u64(at, 0), b = vgetq_lane_u64(at, 1);
      out[0] = ramp[a & 255]; out[1] = ramp[a >> 16 & 255]; out[2] = ramp[a >> 32 & 255]; out[3] = ramp[a >> 48];
      out[4] = ramp[b & 255]; out[5] = ramp[b >> 16 & 255]; out[6] = ramp[b >> 32 & 255]; out[7] = ramp[b >> 48];
      n = n * times[7] + plus[7];
    }
  }
}

void quick_greys(uint8_t *m, uint32_t at, uint32_t n, int nightmare) {
  Room *r = room(m);
  uint32_t *px = (uint32_t *)(m + at), *out = r->out && !r->done && (uint32_t)r->w * (uint32_t)r->h == n ? r->out : px;
  const int swap = out != px; /* red and blue change places on a paper */
  uint8_t made[256];
  for (int v = 0; v < 256; v++) {
    const int bright = (v * 89 - 14952) / 100 + 193;
    made[v] = (uint8_t)(v < 90 ? v : nightmare ? (v < 190 ? v : 190) + 0x41 : bright < 247 ? bright : 247);
  }
  const uint8_t warm = nightmare ? 0 : 4;
  const uint8x16x4_t t0 = vld1q_u8_x4(made), t1 = vld1q_u8_x4(made + 64), t2 = vld1q_u8_x4(made + 128), t3 = vld1q_u8_x4(made + 192);
  const uint8x16_t step = vdupq_n_u8(64);
#define MEAN(half) vshrn_n_u16(vaddq_u16(vaddl_u8(half(p.val[0]), half(p.val[2])), vshll_n_u8(half(p.val[1]), 1)), 2)
  uint32_t i = 0;
  for (; i + 16 <= n; i += 16) {
    uint8x16x4_t p = vld4q_u8((const uint8_t *)(px + i));
    uint8x16_t v = vcombine_u8(MEAN(vget_low_u8), MEAN(vget_high_u8));
    uint8x16_t to = vqtbl4q_u8(t0, v);
    to = vqtbx4q_u8(to, t1, v = vsubq_u8(v, step));
    to = vqtbx4q_u8(to, t2, v = vsubq_u8(v, step));
    to = vqtbx4q_u8(to, t3, vsubq_u8(v, step));
    p.val[1] = to;
    p.val[swap ? 2 : 0] = to;
    p.val[swap ? 0 : 2] = vaddq_u8(to, vdupq_n_u8(warm));
    p.val[3] = vdupq_n_u8(255);
    vst4q_u8((uint8_t *)(out + i), p);
  }
#undef MEAN
  for (; i < n; i++) {
    const uint32_t c = px[i], v = made[((c & 255) + (c >> 7 & 510) + (c >> 16 & 255)) >> 2];
    out[i] = (v * 65793u + ((uint32_t)warm << (swap ? 0 : 16))) | 0xff000000u;
  }
  if (swap) { r->done = 1; r->box[0] = r->box[1] = 0; r->box[2] = r->w; r->box[3] = r->h; }
}
