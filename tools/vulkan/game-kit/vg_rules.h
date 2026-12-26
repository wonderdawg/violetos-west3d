/* The phone service's data rules (gpu_world_layout.rs), applied before submit
 * so a bad frame fails on the Mac with a reason instead of on the phone. */
#include "vg.h"
#include <stdio.h>
#include <string.h>
static int vg_finite(const uint8_t *p) {
  uint32_t w; float limit = 10000.f; uint32_t l;
  memcpy(&w, p, 4); memcpy(&l, &limit, 4);
  return (w & 0x7fffffffu) <= l;
}
static uint32_t vg_word(const uint8_t *p) { uint32_t w; memcpy(&w, p, 4); return w; }
static float vg_float(const uint8_t *p) { float f; memcpy(&f, p, 4); return f; }
#define VG_BAD(...) do { snprintf(why, size, __VA_ARGS__); return -1; } while (0)
static int vg_check_draws(const VgDraw *d, char *why, size_t size) {
  uint64_t work = 0;
  for (unsigned i = 0; i < VG_DRAWS; i++, d++) {
    if (d->count > VG_INDICES || d->count % 3 || d->first_index > VG_INDICES || d->count > VG_INDICES - d->first_index || d->zero ||
        d->first_instance > VG_INSTANCES || d->instances > VG_INSTANCES - d->first_instance)
      VG_BAD("draw %u: count %u first %u instances %u from %u", i, d->count, d->first_index, d->instances, d->first_instance);
    work += (uint64_t)d->count * d->instances;
  }
  if (work > VG_WORK) VG_BAD("%llu vertex invocations exceed %u", (unsigned long long)work, VG_WORK);
  return 0;
}
#ifndef VIOLET_MESH_PHONE
static int vg_check_range(unsigned r, const uint8_t *p, uint32_t bytes, char *why, size_t size) {
  if (r == VG_VERTEX)
    for (uint32_t i = 0; i < bytes; i += 32) {
      static const int at[] = {0, 4, 8, 16, 20};
      for (int k = 0; k < 5; k++) if (!vg_finite(p + i + at[k])) VG_BAD("vertex %u has an unbounded value", i / 32);
      if (vg_word(p + i + 12) & 0xc0000000u || vg_word(p + i + 28) >= 16) VG_BAD("vertex %u normal or material bits", i / 32);
    }
  if (r == VG_INDEX) {
    const uint16_t *ix = (const uint16_t *)p;
    for (uint32_t i = 0; i < bytes / 2; i++) if (ix[i] >= VG_VERTICES) VG_BAD("index %u = %u", i, ix[i]);
  }
  if (r == VG_INSTANCE)
    for (uint32_t i = 0; i < bytes; i += 128) {
      for (int k = 0; k < 112; k += 4) if (!vg_finite(p + i + k)) VG_BAD("instance %u has an unbounded value", i / 128);
      for (int k = 0; k < 4; k++) { float x = vg_float(p + i + 96 + 4 * k); if (!(x >= 0) || x > (k == 3 ? 1.f : 8.f)) VG_BAD("instance %u tint", i / 128); }
      uint32_t material = vg_word(p + i + 112);
      if ((material >= 16 && material != 255) || vg_word(p + i + 116) & ~3u || vg_word(p + i + 120) || vg_word(p + i + 124)) VG_BAD("instance %u flags", i / 128);
    }
  if (r == VG_UNIFORM) {
    /* Keep per-frame constants in an arena region; this block has fixed material rules. */
    for (uint32_t i = 0; i < bytes; i += 4) if (!vg_finite(p + i)) VG_BAD("uniform word %u", i / 4);
    for (int i = 80; i < 96; i += 4) if (vg_float(p + i) != 0) VG_BAD("uniform word %d must be zero", i / 4);
    for (uint32_t i = 160; i < bytes; i += 4) if (vg_word(p + i)) VG_BAD("uniform material words are reserved in this kit");
  }
  return 0;
}
#endif
#undef VG_BAD
