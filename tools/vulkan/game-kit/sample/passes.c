/* The sample game's recorded frame. */
#include "../vg_vulkan.h"
#include "regions.h"
#include "scene_vert.h"
#include "scene_frag.h"
#include "full_vert.h"
#include "sky_frag.h"
#include "copy_frag.h"
static VkImage small, depth;
static VkImageView small_view, depth_view;
static VkPipelineLayout layout;
static VkDescriptorSet set;
static VkPipeline sky, scene, copy;
void vg_setup(void) {
  small = vg_private_image(VG_W / 2, VG_H / 2, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &small_view);
  depth = vg_private_image(VG_W, VG_H, VK_FORMAT_D16_UNORM, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, &depth_view);
  VkSampler s = vg_sampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  VkShaderStageFlags both = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
  VgBinding b[] = {
      {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, both, VG_ARENA_RANGE, vg_regions[R_FRAME].offset, 256, 0, 0, 0},
      {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_SHADER_STAGE_VERTEX_BIT, VG_INSTANCE, 0, VG_INSTANCES * 128, 0, 0, 0},
      {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 0, 0, vg_region_view(R_TEXTURE), s, VK_IMAGE_LAYOUT_GENERAL},
      {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT, 0, 0, 0, small_view, s, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
  VkDescriptorSetLayout sl;
  set = vg_set(b, 4, &sl);
  layout = vg_layout(&sl, 1, 0, 0);
  VkShaderModule full = VG_SHADER(full_vert);
  sky = vg_pipeline(&(VgPipeline){.vertex = full, .fragment = VG_SHADER(sky_frag), .color = VK_FORMAT_R8G8B8A8_UNORM, .width = VG_W / 2, .height = VG_H / 2, .layout = layout});
  copy = vg_pipeline(&(VgPipeline){.vertex = full, .fragment = VG_SHADER(copy_frag), .color = VK_FORMAT_B8G8R8A8_UNORM, .depth = VK_FORMAT_D16_UNORM, .layout = layout});
  scene = vg_pipeline(&(VgPipeline){.vertex = VG_SHADER(scene_vert), .fragment = VG_SHADER(scene_frag), .fetch = 1, .color = VK_FORMAT_B8G8R8A8_UNORM,
      .depth = VK_FORMAT_D16_UNORM, .depth_test = 1, .depth_write = 1, .layout = layout});
}
void vg_commands(VkCommandBuffer c) {
  const VkPipelineBindPoint G = VK_PIPELINE_BIND_POINT_GRAPHICS;
  const VkPipelineStageFlags out = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, frag = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
  VkDeviceSize zero = 0;
  float one = 1;
  vkCmdBindDescriptorSets(c, G, layout, 0, 1, &set, 0, NULL);
  vg_image_barrier(c, small, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      frag, 0, out, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
  vg_image_barrier(c, depth, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT, 0, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
  vg_begin(c, small_view, VK_NULL_HANDLE, VG_W / 2, VG_H / 2, NULL, NULL);
  vkCmdBindPipeline(c, G, sky);
  vkCmdDraw(c, 3, 1, 0, 0);
  vg_end(c);
  vg_image_barrier(c, small, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
      out, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, frag, VK_ACCESS_SHADER_READ_BIT);
  vg_begin(c, vg.target, depth_view, VG_W, VG_H, NULL, &one);
  vkCmdBindPipeline(c, G, copy);
  vkCmdDraw(c, 3, 1, 0, 0);
  vkCmdBindPipeline(c, G, scene);
  vkCmdBindVertexBuffers(c, 0, 1, &vg.buffers[VG_VERTEX], &zero);
  vkCmdBindIndexBuffer(c, vg.buffers[VG_INDEX], 0, VK_INDEX_TYPE_UINT16);
  vg_draw(c, 0);
  vg_end(c);
}
