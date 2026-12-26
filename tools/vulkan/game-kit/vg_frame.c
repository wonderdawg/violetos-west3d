/* Frame data shared by the Mac renderer and the phone client. */
#include "vg.h"
#include "vg_internal.h"
#include "vg_rules.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint8_t *vg_maps[VG_RANGES];
uint32_t vg_pitch[VG_MAX_REGIONS];
VgDirty vg_frame_dirty;
static char problem[160];
const char *vg_problem(void) { return problem; }
uint32_t vg_region_pitch(unsigned i) { return vg_pitch[i]; }
#define DIE(...) do { fprintf(stderr, "vg: " __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)

void *vg_range(unsigned r) { return vg_maps[r]; }
void *vg_region(unsigned i) { return vg_maps[VG_ARENA_RANGE] + vg_regions[i].offset; }
void vg_dirty_add(VgDirty *d, unsigned r, uint32_t first, uint32_t end) {
  first &= ~3u; end = (end + 3) & ~3u;
  /* The service checks whole vertices and whole instances. */
  if (r == VG_VERTEX) { first &= ~31u; end = (end + 31) & ~31u; }
  if (r == VG_INSTANCE) { first &= ~127u; end = (end + 127) & ~127u; }
  if (first >= end) return;
  VgSpan *s = d->span[r];
  unsigned n = d->count[r];
  /* Merge everything this span touches, then append. */
  for (unsigned i = 0; i < n;) {
    if (first <= s[i].end && end >= s[i].offset) {
      if (s[i].offset < first) first = s[i].offset;
      if (s[i].end > end) end = s[i].end;
      s[i] = s[--n];
      i = 0;
    } else i++;
  }
  if (n == VG_MAX_DIRTY) {
    /* Bounded list: fold into one covering span. More bytes, never fewer. */
    for (unsigned i = 0; i < n; i++) {
      if (s[i].offset < first) first = s[i].offset;
      if (s[i].end > end) end = s[i].end;
    }
    n = 0;
  }
  s[n++] = (VgSpan){first, end};
  d->count[r] = n;
}
void vg_dirty(unsigned r, uint32_t offset, uint32_t bytes) {
  if (r >= VG_RANGES || offset > vg_range_bytes(r) || bytes > vg_range_bytes(r) - offset) DIE("dirty span outside range %u: %u+%u", r, offset, bytes);
  if (bytes) vg_dirty_add(&vg_frame_dirty, r, offset, offset + bytes);
}
void vg_region_dirty(unsigned i, uint32_t offset, uint32_t bytes) {
  const VgRegion *g = &vg_regions[i];
  if (offset > g->bytes || bytes > g->bytes - offset) DIE("dirty span outside region %s", g->name);
  vg_dirty(VG_ARENA_RANGE, g->offset + offset, bytes);
}
void vg_set_draw(unsigned slot, uint32_t first_index, uint32_t count, uint32_t first_instance, uint32_t instances) {
  if (slot >= VG_DRAWS) DIE("draw slot %u", slot);
  ((VgDraw *)vg_maps[VG_DRAW])[slot] = (VgDraw){count, count ? instances : 0, first_index, 0, first_instance};
}

int vg_seal(void) {
  /* No draw is ever left empty. An Arrakis tiled client stopped the GPU with
   * empty indirect draws in its binned passes; one zero-area triangle in their
   * place has held so far. The cause is unproven, so treat this as a precaution.
   * The triangle repeats one vertex: the last three indices, which stay 0. */
  VgDraw *draws = (VgDraw *)vg_maps[VG_DRAW];
  for (unsigned i = 0; i < VG_DRAWS; i++)
    if (!draws[i].count || !draws[i].instances) draws[i] = (VgDraw){3, 1, VG_INDICES - 3, 0, 0};
  const uint16_t *last = (const uint16_t *)vg_maps[VG_INDEX] + VG_INDICES - 3;
  if (last[0] | last[1] | last[2]) { snprintf(problem, sizeof problem, "the last three indices are reserved"); return -1; }
  /* Draw records and uniforms are small and the service takes them whole. */
  vg_dirty(VG_DRAW, 0, vg_range_bytes(VG_DRAW));
  vg_dirty(VG_UNIFORM, 0, vg_range_bytes(VG_UNIFORM));
  if (vg_check_draws((const VgDraw *)vg_maps[VG_DRAW], problem, sizeof problem)) return -1;
#ifdef VIOLET_MESH_PHONE
  return vg_phone_seal();
#else
  static uint8_t *shadow[VG_RANGES];
  for (unsigned r = 0; r < VG_RANGES; r++) {
    uint32_t bytes = vg_range_bytes(r);
    if (vg_check_range(r, vg_maps[r], bytes, problem, sizeof problem)) return -1;
    if (!shadow[r] && !(shadow[r] = calloc(1, bytes))) DIE("out of memory");
    for (unsigned i = 0; i < vg_frame_dirty.count[r]; i++) {
      VgSpan s = vg_frame_dirty.span[r][i];
      memcpy(shadow[r] + s.offset, vg_maps[r] + s.offset, s.end - s.offset);
    }
    if (memcmp(shadow[r], vg_maps[r], bytes)) {
      uint32_t at = 0;
      while (shadow[r][at] == vg_maps[r][at]) at++;
      snprintf(problem, sizeof problem, "range %u byte %u changed without vg_dirty", r, at);
      return -1;
    }
  }
  memset(&vg_frame_dirty, 0, sizeof vg_frame_dirty);
  return 0;
#endif
}
