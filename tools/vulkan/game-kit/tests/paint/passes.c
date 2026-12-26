#include "../../paint/vg_paint_vulkan.h"
#include "scene.h"
void vg_setup(void) { VkImageView image = vg_region_view(R_IMAGE); vgp_setup(&paint_layout, &image, 1, VK_NULL_HANDLE, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_UNDEFINED, VG_W, VG_H); }
void vg_commands(VkCommandBuffer c) {
  static const float black[4] = {0, 0, 0, 1};
  vg_begin(c, vg.target, VK_NULL_HANDLE, VG_W, VG_H, black, NULL);
  vgp_commands(c, 0);
  vg_end(c);
}
