#include "regions.h"
#define UP(n) (((n) + 4095u) & ~4095u)
#define PITCH(w, b) (((w) * (b) + 255u) & ~255u)
enum {
  A_GROUPS = UP(VGP_PRIM_BYTES(PRIMS)), A_ORDER = A_GROUPS + UP(VGP_GROUP_BYTES(GROUPS)),
  A_FINISH = A_ORDER + UP(VGP_ORDER_BYTES(SHAPES)), A_POOL = A_FINISH + 4096, POOL = VG_ARENA - A_POOL
};
/* As many rows as the pool or the GPU allows. */
#define ROWS(w, b) (POOL / PITCH(w, b) < 16384 ? POOL / PITCH(w, b) : 16384)
#define X(w, b) {"pictures", VG_IMAGE, A_POOL, PITCH(w, b) * ROWS(w, b), w, ROWS(w, b), b == 1 ? VK_FORMAT_R8_UNORM : b == 2 ? VK_FORMAT_R8G8_UNORM : VK_FORMAT_B8G8R8A8_UNORM},
const VgRegion vg_regions[] = {
    [R_PRIMS] = {"prims", VG_IMAGE, 0, VGP_PRIM_BYTES(PRIMS), VGP_PRIM_WIDTH, PRIMS * 3 / VGP_PRIM_WIDTH, VK_FORMAT_R32G32B32A32_UINT},
    [R_GROUPS] = {"groups", VG_STORAGE, A_GROUPS, VGP_GROUP_BYTES(GROUPS), 0, 0, 0},
    [R_ORDER] = {"order", VG_STORAGE, A_ORDER, VGP_ORDER_BYTES(SHAPES), 0, 0, 0},
    [R_FINISH] = {"finish", VG_STORAGE, A_FINISH, 4096, 0, 0, 0},
    WEST_IMAGES(X)};
#undef X
const unsigned vg_region_count = R_COUNT;
/* The dirt lies in the first image, the light in the eighth (canvas.c), the grain in the fifth. */
const VgPaintLayout west_paint = {R_PRIMS, R_GROUPS, R_ORDER, 0, 0, DRAWS, 0, "PWLV", UNDER_DRAWS, .stacked = 1, .ground = 0, .light = 7, .grain = 4};
