#include "sheets.h"
#include "regions.h"
#include <string.h>
#ifdef __aarch64__
#include <arm_neon.h>
#endif
enum { MOST = 1024 };
#define X(w, b) {w, b},
static const struct { int width, bytes; } kind[] = {WEST_IMAGES(X)};
#undef X
static Cell *cells[MOST]; /* in pool order */
static int count;
static uint32_t frame = 1, pool;
SheetStats sheet_stats;
static uint32_t pitch_of(int image) { return vg_region_pitch(R_PICTURES + (unsigned)image); }
void sheets_open(void) {
  count = 0;
  pool = 0;
  for (int i = 0; i < IMAGES; i++) if (vg_regions[R_PICTURES + i].bytes > pool) pool = vg_regions[R_PICTURES + i].bytes;
}
void sheets_frame(void) { frame++; }
void sheets_dump(FILE *f) {
  for (int i = 0; i < count; i++) {
    Cell *c = cells[i];
    fprintf(f, "%7u: %d x %d in %d x %d, last used %u frames ago, sent %u times\n", c->at, c->ink.width, c->ink.height, kind[c->image].width, kind[c->image].bytes, frame - c->used, c->sent);
  }
}
void sheets_drop(Cell *c) {
  if (!c->bytes) return;
  int i = 0;
  while (i < count && cells[i] != c) i++;
  memmove(cells + i, cells + i + 1, (size_t)(count - i - 1) * sizeof *cells);
  count--;
  c->bytes = 0;
  sheet_stats.cells--;
}
/* First gap that holds the picture; big ones look from the far end, where the
 * narrow images do not reach. */
static int room(Cell *c, int image, uint32_t bytes) {
  uint32_t pitch = pitch_of(image), reach = pitch * vg_regions[R_PICTURES + image].height; /* the last row of the image */
  if (count == MOST) return 0;
  int far = kind[image].width > 256;
  for (int k = 0; k <= count; k++) {
    int i = far ? count - k : k;
    uint32_t low = i ? cells[i - 1]->at + cells[i - 1]->bytes : 0, high = i < count ? cells[i]->at : pool;
    if (high > reach) high = reach;
    uint32_t at = far ? (high < bytes ? 0 : (high - bytes) / pitch * pitch) : (low + pitch - 1) / pitch * pitch;
    if (high < bytes || at < low || at > high - bytes) continue;
    memmove(cells + i + 1, cells + i, (size_t)(count - i) * sizeof *cells);
    cells[i] = c;
    count++;
    c->image = image; c->at = at; c->bytes = bytes; c->y = (int)(at / pitch) + 1; /* under its border */
    sheet_stats.cells++;
    return 1;
  }
  return 0;
}
static int evict(void) {
  Cell *old = NULL;
  for (int i = 0; i < count; i++) if (!old || cells[i]->used < old->used) old = cells[i];
  if (!old || old->used == frame) return 0;
  sheets_drop(old);
  sheet_stats.evicted++;
  return 1;
}
static int blank(const uint32_t *p, int n) { uint32_t any = 0; for (int i = 0; i < n; i++) any |= p[i]; return !any; }
/* Bytes a pixel needs: 1 opaque grey, 2 grey, 4 colour. Grey means to within one
 * level, the rounding of the scanned plates; opaque ground is grey plus a
 * constant of blue. */
static int depth_of(const uint32_t *p, int w, int h, int stride, uint32_t *blue) {
  uint32_t cool = (p[0] >> 24) == 255 ? (p[0] & 255) - (p[0] >> 8 & 255) : 0, solid = 255;
  if (cool < 2 || cool > 16) cool = 0;
  for (int y = 0; y < h; y++, p += stride) {
    uint32_t far = 0;
    int i = 0;
#ifdef __aarch64__
    /* Sixteen at a time. With a constant of blue one of the two differences saturates at an end of the range, never both. */
    uint8x16_t off = vdupq_n_u8(0), all = vdupq_n_u8(255);
    const uint8x16_t extra = vdupq_n_u8((uint8_t)cool);
    for (; i + 16 <= w; i += 16) {
      const uint8x16x4_t v = vld4q_u8((const uint8_t *)(p + i));
      off = vmaxq_u8(off, vmaxq_u8(vabdq_u8(v.val[2], v.val[1]), vmaxq_u8(vabdq_u8(v.val[0], vqaddq_u8(v.val[1], extra)), vabdq_u8(vqsubq_u8(v.val[0], extra), v.val[1]))));
      all = vandq_u8(all, v.val[3]);
    }
    far = vmaxvq_u8(off) > 1;
    const uint8x8_t both = vand_u8(vget_low_u8(all), vget_high_u8(all));
    const uint64_t left = vget_lane_u64(vreinterpret_u64_u8(both), 0), fold = left & left >> 32;
    solid &= (uint32_t)(fold & fold >> 16 & (fold & fold >> 16) >> 8) & 255;
#endif
    for (; i < w; i++) {
      uint32_t r = p[i] >> 16 & 255, g = p[i] >> 8 & 255, b = (p[i] & 255) - cool;
      far |= (r - g + 1 > 2) | (b - g + 1 > 2);
      solid &= p[i] >> 24;
    }
    if (far || (cool && solid != 255)) return 4;
  }
  *blue = cool;
  return solid == 255 ? 1 : 2;
}
/* A large picture is often mostly clear, and the GPU pays for clear pixels too.
 * Finds the runs of 16 x 32 blocks with ink in or right beside them. */
static void find_runs(Ink *c, const uint32_t *px, int stride) {
  enum { ACROSS = 16, DOWN = 32, COLUMNS = 1152 / ACROSS + 2 };
  int columns = (c->width + ACROSS - 1) / ACROSS, strips = (c->height + DOWN - 1) / DOWN, skipped = 0;
  uint32_t carry[COLUMNS] = {0}; /* the last row of the strip above */
  c->runs = 0;
  for (int s = 0; s < strips; s++) {
    uint32_t any[COLUMNS] = {0}, first[COLUMNS] = {0}, last[COLUMNS] = {0};
    memcpy(any + 1, carry, (size_t)columns * 4);
    int y0 = s * DOWN, y1 = y0 + DOWN < c->height ? y0 + DOWN : c->height;
    for (int y = y0; y < y1 + (y1 < c->height); y++) {
      const uint32_t *p = px + (size_t)y * stride;
      for (int b = 0; b < columns; b++, p += ACROSS) {
        int n = c->width - b * ACROSS < ACROSS ? c->width - b * ACROSS : ACROSS;
        uint32_t or = 0;
#ifdef __aarch64__
        if (n == ACROSS) {
          const uint32x4x4_t v = vld1q_u32_x4(p);
          or = vmaxvq_u32(vorrq_u32(vorrq_u32(v.val[0], v.val[1]), vorrq_u32(v.val[2], v.val[3])));
        } else
#endif
        for (int i = 0; i < n; i++) or |= p[i];
        any[b + 1] |= or;
        first[b + 1] |= p[0];
        last[b + 1] |= p[n - 1];
        if (y == y1 - 1) carry[b] = or;
      }
    }
    for (int b = 0; b < columns;) {
#define INK(b) (any[(b) + 1] | first[(b) + 2] | last[b])
      while (b < columns && !INK(b)) b++, skipped++;
      if (b == columns) break;
      int from = b, to = b + 1;
      for (b = to; b < columns && b < to + 3; b++) if (INK(b)) to = b + 1; /* a short gap is not worth a cut */
      b = to;
      int x0 = from * ACROSS, x1 = to * ACROSS < c->width ? to * ACROSS : c->width, r = c->runs - 1;
      while (r >= 0 && !(c->run[r].y1 == y0 && c->run[r].x0 == x0 && c->run[r].x1 == x1)) r--;
      if (r >= 0) { c->run[r].y1 = (uint16_t)y1; continue; }
      if (c->runs == INK_RUNS) { c->runs = 0; return; }
      c->run[c->runs].x0 = (uint16_t)x0; c->run[c->runs].x1 = (uint16_t)x1;
      c->run[c->runs].y0 = (uint16_t)y0; c->run[c->runs++].y1 = (uint16_t)y1;
    }
#undef INK
  }
  if (skipped * 16 < columns * strips) c->runs = 0;
}
static void pack(uint8_t *restrict out, const uint32_t *restrict p, int n, int bytes) {
  if (bytes == 1) for (int i = 0; i < n; i++) out[i] = (uint8_t)(p[i] >> 8);
  else if (bytes == 2) for (int i = 0; i < n; i++) { out[2 * i] = (uint8_t)(p[i] >> 8); out[2 * i + 1] = (uint8_t)(p[i] >> 24); }
  else memcpy(out, p, (size_t)n * 4);
}
void ink_measure_as(Ink *k, const uint32_t *px, int w, int h, const int *box, int bytes) {
  int x0 = box ? box[0] : 0, top = box ? box[1] : 0, x1 = box ? box[2] : w, bottom = box ? box[3] : h, left = x1, right = x0;
  *k = (Ink){0};
  while (top < bottom && blank(px + (size_t)top * w + x0, x1 - x0)) top++;
  if (top >= bottom) return;
  while (blank(px + (size_t)(bottom - 1) * w + x0, x1 - x0)) bottom--;
  for (int y = top; y < bottom; y++) {
    const uint32_t *p = px + (size_t)y * w;
    int x = x0;
    while (x + 32 <= left && blank(p + x, 32)) x += 32;
    while (x < left && !p[x]) x++;
    left = x < left ? x : left;
    x = x1;
    while (x - 32 >= right && blank(p + x - 32, 32)) x -= 32;
    while (x > right && !p[x - 1]) x--;
    right = x > right ? x : right;
  }
  if (left) left--;
  if (top) top--;
  if (right < w) right++;
  if (bottom < h) bottom++;
  k->left = left; k->top = top; k->width = right - left; k->height = bottom - top;
  k->bytes = bytes ? bytes : depth_of(px + (size_t)top * w + left, k->width, k->height, w, &k->blue);
  if (k->bytes > 1 && k->width * k->height >= 40000) find_runs(k, px + (size_t)top * w + left, w);
}
void ink_measure(Ink *k, const uint32_t *px, int w, int h, const int *box) { ink_measure_as(k, px, w, h, box, 0); }
int sheets_place(Cell *c, const uint32_t *px, int w, const Ink *ink, uint32_t version) {
  if (c->version == version && c->bytes) { c->used = frame; return 0; }
  if (c->version == version && !c->ink.width) return 1;
  c->version = version;
  c->ink = *ink;
  if (!ink->bytes) { sheets_drop(c); return 1; }
  int image = 0;
  while (image < IMAGES && (kind[image].bytes != ink->bytes || kind[image].width < ink->width)) image++;
  if (image == IMAGES) { sheets_drop(c); return -1; }
  /* Room to grow a little, so a moving figure keeps its place. */
  uint32_t pitch = pitch_of(image), need = (uint32_t)(ink->height + 2) * pitch, size = (uint32_t)((ink->height + 17) & ~15) * pitch;
  if (!c->bytes || c->image != image || c->bytes < need || c->bytes > 2 * size) {
    sheets_drop(c);
    while (!room(c, image, size)) if (!evict()) return -1;
  }
  uint8_t *out = (uint8_t *)vg_region(R_PICTURES + (unsigned)image) + c->at;
  int more = ink->width < kind[image].width; /* the left side is the sheet's own edge */
  for (int y = -1; y <= ink->height; y++, out += pitch) {
    int row = y < 0 ? 0 : y == ink->height ? y - 1 : y;
    pack(out, px + (size_t)(ink->top + row) * w + ink->left, ink->width, ink->bytes);
    if (more) memcpy(out + ink->width * ink->bytes, out + (ink->width - 1) * ink->bytes, (size_t)ink->bytes);
  }
  vg_region_dirty(R_PICTURES + (unsigned)image, c->at, need - pitch + (uint32_t)((ink->width + more) * ink->bytes));
  c->used = frame;
  c->sent++;
  sheet_stats.uploads++;
  sheet_stats.bytes += need;
  return 0;
}
