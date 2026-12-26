#include "../game-kit/paint/vg_paint_vulkan.h"
#include "regions.h"
#include "small_vert.h"
#include "small_frag.h"
#include "finish_vert.h"
#include "finish_frag.h"
static VkImage scene, small;
static VkImageView scene_view, small_view;
static VkPipeline reduce, finish[2]; /* with colour, without */
static VkPipelineLayout layout, small_layout;
static VkDescriptorSet set, small_set;
_Static_assert(IMAGES <= VGP_IMAGES, "too many widths for the painter");
void vg_setup(void) {
  scene = vg_private_image(VG_W, VG_H, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &scene_view);
  small = vg_private_image(SMALL_W, SMALL_H, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &small_view);
  VkImageView images[IMAGES];
  for (unsigned i = 0; i < IMAGES; i++) images[i] = vg_regions[R_PICTURES + i].format == VK_FORMAT_B8G8R8A8_UNORM ? vg_region_view(R_PICTURES + i) : vg_grey_view(R_PICTURES + i);
  vgp_setup(&west_paint, images, IMAGES, VK_NULL_HANDLE, VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_UNDEFINED, VG_W, VG_H);
  VkSampler s = vg_sampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  const VgRegion *f = &vg_regions[R_FINISH];
  VgBinding b[] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 0, 0, scene_view, s, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                   {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_SHADER_STAGE_VERTEX_BIT, VG_ARENA_RANGE, f->offset, f->bytes, 0, 0, 0},
                   {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_SHADER_STAGE_FRAGMENT_BIT, VG_ARENA_RANGE, f->offset, 48, 0, 0, 0},
                   {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 0, 0, small_view, s, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
  VkDescriptorSetLayout sl, small_sl;
  small_set = vg_set(b, 2, &small_sl);
  small_layout = vg_layout(&small_sl, 1, 0, 0);
  reduce = vg_pipeline(&(VgPipeline){.vertex = VG_SHADER(small_vert), .fragment = VG_SHADER(small_frag), .color = VK_FORMAT_B8G8R8A8_UNORM, .blend = VG_REPLACE, .width = SMALL_W, .height = SMALL_H, .layout = small_layout});
  b[0].sampler = vg_sampler(VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  set = vg_set(b, 4, &sl);
  layout = vg_layout(&sl, 1, 0, 0);
  for (uint32_t grey = 0; grey < 2; grey++) {
    VkSpecializationMapEntry e = {0, 0, 4};
    VkSpecializationInfo k = {1, &e, 4, &grey};
    finish[grey] = vg_pipeline(&(VgPipeline){.vertex = VG_SHADER(finish_vert), .fragment = VG_SHADER(finish_frag), .color = VK_FORMAT_B8G8R8A8_UNORM, .blend = VG_REPLACE, .constants = &k, .layout = layout});
  }
}
/* A picture this frame draws and then reads. */
static void begin(VkCommandBuffer c, VkImage image, VkImageView view, uint32_t w, uint32_t h) {
  vg_image_barrier(c, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
                   VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
  /* Not cleared: then the GPU skips this pass, writing nothing, in the frames that
   * leave it empty. In the others the first shapes cover it all. */
  vg_begin(c, view, VK_NULL_HANDLE, w, h, NULL, NULL);
}
static void end(VkCommandBuffer c, VkImage image) {
  vg_end(c);
  vg_image_barrier(c, image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
}
static void copy(VkCommandBuffer c, VkPipeline p, VkPipelineLayout l, VkDescriptorSet s) {
  vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
  vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, l, 0, 1, &s, 0, NULL);
  vkCmdBindIndexBuffer(c, vg.buffers[VG_INDEX], 0, VK_INDEX_TYPE_UINT16);
  vg_draw(c, D_COPY);
}
void vg_commands(VkCommandBuffer c) {
  static const float black[4] = {0, 0, 0, 1};
  begin(c, scene, scene_view, VG_W, VG_H);
  vgp_commands(c, 1);
  end(c, scene);
  begin(c, small, small_view, SMALL_W, SMALL_H);
  copy(c, reduce, small_layout, small_set);
  end(c, small);
  vg_begin(c, vg.target, VK_NULL_HANDLE, VG_W, VG_H, black, NULL);
  for (int grey = 0; grey < 2; grey++) copy(c, finish[grey], layout, set);
  vgp_commands(c, 0);
  vg_end(c);
}
