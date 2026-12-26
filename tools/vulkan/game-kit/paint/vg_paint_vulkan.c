#include "vg_paint_vulkan.h"
#include "paint_vert.h"
#include "paint_frag.h"
#include "plain_vert.h"
#include "plain_frag.h"
#include "classes.h"
static VkPipeline pipes[VGP_CLASSES], stacks[VGP_STACKS];
static VkPipelineLayout layout;
static VkDescriptorSet set;
static VgPaintLayout L;
void vgp_setup(const VgPaintLayout *paint, const VkImageView *images, unsigned image_count, VkImageView mask, VkFormat color, VkFormat depth, uint32_t width, uint32_t height) {
  L = *paint;
  const VkShaderStageFlags V = VK_SHADER_STAGE_VERTEX_BIT, F = VK_SHADER_STAGE_FRAGMENT_BIT;
  const VkDescriptorType B = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, I = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
  const VgRegion *p = &vg_regions[L.prims], *g = &vg_regions[L.groups], *o = &vg_regions[L.order];
  VkSampler s = vg_sampler(VK_FILTER_LINEAR, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE);
  VkImageView all[VGP_IMAGES];
  const int picture = p->kind == VG_IMAGE;
  for (unsigned i = 0; i < VGP_IMAGES; i++) all[i] = images[i < image_count ? i : 0];
  VgBinding b[] = {{3, B, V | F, VG_ARENA_RANGE, p->offset, p->bytes}, {1, B, V, VG_ARENA_RANGE, g->offset, g->bytes}, {2, B, V, VG_ARENA_RANGE, o->offset, o->bytes},
                   {0, I, V | F, .sampler = s, .layout = VK_IMAGE_LAYOUT_GENERAL, .views = all, .count = VGP_IMAGES},
                   {4, I, F, .view = mask ? mask : images[0], .sampler = s, .layout = VK_IMAGE_LAYOUT_GENERAL},
                   {5, I, V | F, .view = picture ? vg_region_view(L.prims) : images[0], .sampler = vg_sampler(VK_FILTER_NEAREST, VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE), .layout = VK_IMAGE_LAYOUT_GENERAL},
                   {6, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, F, VG_ARENA_RANGE, g->offset, 96}};
  VkDescriptorSetLayout sl;
  set = vg_set(b, 7, &sl);
  layout = vg_layout(&sl, 1, V, 4);
  VkSpecializationMapEntry e[11];
  for (unsigned i = 0; i < 11; i++) e[i] = (VkSpecializationMapEntry){i, i * 4, 4};
  struct { float w, h; uint32_t kinds, clips, edges, picture, layers, ground, light, grain, passes; } size = {(float)width, (float)height, .picture = picture, .ground = L.ground, .light = L.light, .grain = L.grain, .passes = L.under > 0};
  VkSpecializationInfo k = {11, e, sizeof size, &size};
  VgPipeline make = {.color = color, .depth = depth, .blend = VG_PREMULTIPLIED, .width = width, .height = height, .constants = &k, .layout = layout};
  for (unsigned i = 0; i < VGP_CLASSES; i++) {
    int used = i == 0;
    for (const char *p = L.pattern; p && *p; p++) used |= *p == vgp_classes[i].letter;
    if (!used) continue;
    int plain = vgp_classes[i].letter == 'P';
    size.kinds = vgp_classes[i].kinds; size.clips = i == 0; size.edges = vgp_classes[i].edges;
    make.vertex = plain ? VG_SHADER(plain_vert) : VG_SHADER(paint_vert);
    make.fragment = plain ? VG_SHADER(plain_frag) : VG_SHADER(paint_frag);
    pipes[i] = vg_pipeline(&make);
  }
  make.vertex = VG_SHADER(plain_vert); make.fragment = VG_SHADER(plain_frag);
  for (unsigned i = 0; L.stacked && i < VGP_STACKS; i++) {
    size.layers = vgp_stacks[i];
    make.blend = vgp_stacks[i] & 1 ? VG_REPLACE : VG_PREMULTIPLIED;
    stacks[i] = vg_pipeline(&make);
  }
}
/* The stacked pictures with ground go under everything, the rest over it. */
static void stack(VkCommandBuffer c, int ground) {
  for (unsigned i = 0; L.stacked && i < VGP_STACKS; i++) {
    if ((vgp_stacks[i] & 1) != ground) continue;
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, stacks[i]);
    vg_draw(c, L.first_draw + L.draws + i);
  }
}
void vgp_commands(VkCommandBuffer c, int under) {
  VkPipeline bound = VK_NULL_HANDLE;
  uint32_t earlier = under ? VGP_EARLIER : 0;
  vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &set, 0, NULL);
  vkCmdPushConstants(c, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 4, &earlier);
  vkCmdBindIndexBuffer(c, vg.buffers[VG_INDEX], 0, VK_INDEX_TYPE_UINT16);
  stack(c, 1);
  for (unsigned i = 0; i < (under ? L.under : L.draws); i++) {
    VkPipeline p = pipes[vgp_class_of(L.pattern, i, L.draws, L.under)];
    if (p != bound) vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_GRAPHICS, bound = p);
    vg_draw(c, L.first_draw + i);
  }
  if (!under) stack(c, 0);
}
