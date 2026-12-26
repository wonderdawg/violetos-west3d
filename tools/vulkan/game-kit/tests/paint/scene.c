#include "scene.h"
enum { PRIMS = 60000, GROUPS = 4096, DRAWS = 32, SHAPES = 65536 };
#define UP(x) (((x) + 4095u) & ~4095u)
const VgRegion vg_regions[] = {
    {"prims", VG_STORAGE, 0, VGP_PRIM_BYTES(PRIMS), 0, 0, 0},
    {"groups", VG_STORAGE, UP(VGP_PRIM_BYTES(PRIMS)), VGP_GROUP_BYTES(GROUPS), 0, 0, 0},
    {"order", VG_STORAGE, UP(VGP_PRIM_BYTES(PRIMS)) + UP(VGP_GROUP_BYTES(GROUPS)), VGP_ORDER_BYTES(SHAPES), 0, 0, 0},
    {"image", VG_IMAGE, UP(VGP_PRIM_BYTES(PRIMS)) + UP(VGP_GROUP_BYTES(GROUPS)) + UP(VGP_ORDER_BYTES(SHAPES)), 64 * 256, 64, 64, VK_FORMAT_R8G8B8A8_UNORM}};
const unsigned vg_region_count = R_COUNT;
const VgPaintLayout paint_layout = {R_PRIMS, R_GROUPS, R_ORDER, 20000, 0, DRAWS, 0, "PWVPSUOKA", 0};
