/* Host proof of the kit's contract: draws, is repeatable, and refuses bad frames. */
#include "../vg.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void sample_scene(void); void sample_frame(float);
#define EXPECT(c) do { if (!(c)) { fprintf(stderr, "FAIL line %d: %s (%s)\n", __LINE__, #c, vg_problem()); return 1; } } while (0)
int main(int argc, char **argv) {
  size_t n = VG_W * VG_H * 4;
  uint8_t *a = malloc(n), *b = malloc(n);
  vg_open(); sample_scene(); sample_frame(.6f);
  EXPECT(!vg_seal() && !vg_submit(a));
  sample_frame(1.4f); EXPECT(!vg_seal() && !vg_submit(b)); EXPECT(memcmp(a, b, n));
  sample_frame(.6f); EXPECT(!vg_seal() && !vg_submit(b)); EXPECT(!memcmp(a, b, n));
  /* An unreported write, an oversized frame and a bad index must all fail. */
  float *f = vg_region(0); f[0] += 1; EXPECT(vg_seal()); EXPECT(strstr(vg_problem(), "without vg_dirty"));
  sample_frame(.6f);
  vg_set_draw(1, 0, 98304, 0, 1024); EXPECT(vg_seal()); EXPECT(strstr(vg_problem(), "vertex invocations"));
  vg_set_draw(1, 0, 4, 0, 1); EXPECT(vg_seal()); vg_set_draw(1, 0, 0, 0, 0);
  ((uint16_t *)vg_range(VG_INDEX))[5] = 40000; vg_dirty(VG_INDEX, 0, 72); EXPECT(vg_seal());
  ((uint16_t *)vg_range(VG_INDEX))[5] = 3; vg_dirty(VG_INDEX, 0, 72); EXPECT(!vg_seal());
  /* Dirty lists stay bounded and never lose bytes. */
  VgDirty d = {0};
  for (uint32_t i = 0; i < 500; i++) vg_dirty_add(&d, VG_ARENA_RANGE, i * 64, i * 64 + 4);
  EXPECT(d.count[VG_ARENA_RANGE] <= VG_MAX_DIRTY);
  for (uint32_t i = 0; i < 500; i++) {
    int hit = 0;
    for (unsigned k = 0; k < d.count[VG_ARENA_RANGE]; k++) hit |= d.span[VG_ARENA_RANGE][k].offset <= i * 64 && d.span[VG_ARENA_RANGE][k].end >= i * 64 + 4;
    EXPECT(hit);
  }
  if (argc > 1) { FILE *o = fopen(argv[1], "wb"); fprintf(o, "P6\n%d %d\n255\n", VG_W, VG_H); for (size_t i = 0; i < n; i += 4) { uint8_t q[3] = {a[i+2], a[i+1], a[i]}; fwrite(q, 1, 3, o); } fclose(o); }
  puts("kit contract: pass");
  return 0;
}
