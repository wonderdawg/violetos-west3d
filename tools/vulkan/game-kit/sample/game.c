/* Smallest complete game: exercises every feature the kit offers.
 * A depth-tested instanced cube, an offscreen pass, an aliased image and a
 * HUD draw pulled from an arena storage buffer. The kit tests build it. */
#include "../vg.h"
#include "regions.h"
#include <math.h>
#include <string.h>
const VgRegion vg_regions[] = {
    [R_FRAME] = {"frame", VG_UNIFORMS, 0, 256, 0, 0, 0},
    [R_TEXTURE] = {"texture", VG_IMAGE, 4096, 64 * 256, 64, 64, VK_FORMAT_R8G8B8A8_UNORM},
};
const unsigned vg_region_count = R_COUNT;

void sample_scene(void) {
  VgVertex *v = vg_range(VG_VERTEX);
  uint16_t *ix = vg_range(VG_INDEX);
  static const int8_t axis[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
  for (int f = 0; f < 6; f++) {
    int a = f / 2, b = (a + 1) % 3, c = (a + 2) % 3;
    for (int k = 0; k < 4; k++) {
      float p[3];
      p[a] = axis[f][a]; p[b] = k & 1 ? 1 : -1; p[c] = k & 2 ? 1 : -1;
      uint32_t n = 0;
      for (int i = 0; i < 3; i++) n |= (uint32_t)((int)(axis[f][i] * 511) & 1023) << (10 * i);
      v[f * 4 + k] = (VgVertex){p[0], p[1], p[2], n, k & 1, k >> 1, {255, 255, 255, 255}, 0};
    }
    static const uint8_t quad[6] = {0, 1, 2, 2, 1, 3};
    for (int k = 0; k < 6; k++) ix[f * 6 + k] = (uint16_t)(f * 4 + quad[k]);
  }
  vg_dirty(VG_VERTEX, 0, 24 * 32);
  vg_dirty(VG_INDEX, 0, 72);
  uint8_t *t = vg_region(R_TEXTURE);
  uint32_t pitch = vg_region_pitch(R_TEXTURE);
  for (unsigned y = 0; y < 64; y++) {
    for (unsigned x = 0; x < 64; x++) {
      uint8_t on = ((x ^ y) & 8) ? 255 : 90;
      uint8_t px[4] = {on, (uint8_t)(x * 4), (uint8_t)(y * 4), 255};
      memcpy(t + y * pitch + x * 4, px, 4);
    }
    vg_region_dirty(R_TEXTURE, y * pitch, 256);
  }
}
void sample_frame(float time) {
  float *f = vg_region(R_FRAME);
  f[0] = cosf(time); f[1] = sinf(time); f[2] = time; f[3] = (float)VG_W / VG_H;
  vg_region_dirty(R_FRAME, 0, 16);
  float *i = vg_range(VG_INSTANCE);
  for (int n = 0; n < 40; n++) {
    float *q = i + n * 32;
    q[0] = (float)(n % 5) * 3 - 6; q[1] = (float)(n / 5) * 3 - 10; q[2] = 14 + sinf(time + (float)n);
    q[24] = q[25] = q[26] = q[27] = 1;
  }
  vg_dirty(VG_INSTANCE, 0, 40 * 128);
  vg_set_draw(0, 0, 36, 0, 40);
}
