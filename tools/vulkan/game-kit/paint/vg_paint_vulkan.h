#ifndef VIOLET_PAINT_VULKAN_H
#define VIOLET_PAINT_VULKAN_H
#include "vg_paint.h"
#include "../vg_vulkan.h"
/* image: premultiplied RGBA sampled by vgp_sprite(0, ...); mask: one channel. */
void vgp_setup(const VgPaintLayout *layout, const VkImageView *images, unsigned image_count, VkImageView mask, VkFormat color, VkFormat depth, uint32_t width, uint32_t height);
/* Draws the paint, or with `under` the part before vgp_over. */
void vgp_commands(VkCommandBuffer cmd, int under);
#endif
