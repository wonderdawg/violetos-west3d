/* The Vulkan side: compiled for the Mac renderer and the trusted recorder.
 * Phone apps never link it; they send data for the signed recording. */
#ifndef VIOLET_GAME_KIT_VULKAN_H
#define VIOLET_GAME_KIT_VULKAN_H
#include "vg.h"

/* The game's passes. vg_setup() builds pipelines, descriptor sets and private
 * images. vg_commands() records the whole frame. Each runs exactly once. */
void vg_setup(void);
void vg_commands(VkCommandBuffer cmd);

#define VG_FUNCTIONS(X) \
  X(vkCreateBuffer) X(vkCreateImage) X(vkCreateImageView) X(vkCreateSampler) \
  X(vkCreateShaderModule) X(vkDestroyShaderModule) \
  X(vkCreateDescriptorSetLayout) X(vkCreateDescriptorPool) X(vkAllocateDescriptorSets) \
  X(vkUpdateDescriptorSets) X(vkCreatePipelineLayout) X(vkCreateGraphicsPipelines) \
  X(vkCreateComputePipelines) X(vkAllocateMemory) X(vkBindBufferMemory) X(vkBindImageMemory) \
  X(vkMapMemory) X(vkGetBufferMemoryRequirements) X(vkGetImageMemoryRequirements) \
  X(vkGetImageSubresourceLayout) X(vkCreateCommandPool) X(vkAllocateCommandBuffers) \
  X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCreateFence) X(vkResetFences) \
  X(vkWaitForFences) X(vkQueueSubmit) X(vkDeviceWaitIdle) \
  X(vkCmdBindPipeline) X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) \
  X(vkCmdBindIndexBuffer) X(vkCmdPushConstants) X(vkCmdDraw) X(vkCmdDrawIndexedIndirect) \
  X(vkCmdDispatch) X(vkCmdPipelineBarrier) X(vkCmdBeginRendering) X(vkCmdEndRendering) \
  X(vkCmdCopyBufferToImage) X(vkCmdSetScissor)
#define VG_EXTERN(n) extern PFN_##n n;
VG_FUNCTIONS(VG_EXTERN)
#undef VG_EXTERN

typedef struct {
  VkDevice device;
  VkBuffer buffers[VG_RANGES];
  VkImageView target;            /* 720x1528 BGRA8, scanned out directly */
  VkImage target_image;
  VkDeviceMemory arena;
} VgContext;
extern VgContext vg;

VkShaderModule vg_shader(const uint32_t *code, size_t bytes);
#define VG_SHADER(array) vg_shader(array, sizeof array)
VkSampler vg_sampler(VkFilter filter, VkSamplerAddressMode mode);
/* Private GPU-only image. Never visible to the CPU or to another app. */
VkImage vg_private_image(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage, VkImageView *view);
VkImageView vg_region_view(unsigned region);
/* The same picture read as grey: one byte is opaque light, two are light and coverage. */
VkImageView vg_grey_view(unsigned region);

typedef struct {
  VkShaderModule vertex, fragment;
  int fetch;                     /* bind VgVertex; otherwise pull from storage */
  VkFormat color, depth;         /* 0 = none */
  int depth_test, depth_write;
  VkCompareOp compare;           /* 0 selects LESS_OR_EQUAL */
  enum { VG_REPLACE, VG_ALPHA, VG_PREMULTIPLIED, VG_ADD, VG_ADD_ALPHA, VG_MULTIPLY, VG_SCREEN, VG_CUSTOM } blend;
  VkPipelineColorBlendAttachmentState custom;
  VkCullModeFlags cull;
  VkPrimitiveTopology topology;  /* 0 selects TRIANGLE_LIST */
  uint32_t width, height;        /* 0 selects the target size */
  float depth_bias, depth_slope;
  const VkSpecializationInfo *constants;
  VkPipelineLayout layout;
} VgPipeline;
VkPipeline vg_pipeline(const VgPipeline *p);
VkPipeline vg_compute(VkShaderModule m, VkPipelineLayout layout);

typedef struct {
  uint32_t binding;
  VkDescriptorType type;
  VkShaderStageFlags stages;
  int range;                     /* buffer: a typed range */
  uint32_t offset, bytes;
  VkImageView view; VkSampler sampler; VkImageLayout layout;
  const VkImageView *views; unsigned count; /* instead of view: an array, which a shader may index per pixel */
} VgBinding;
/* One descriptor set and its layout. */
VkDescriptorSet vg_set(const VgBinding *b, unsigned n, VkDescriptorSetLayout *layout);
VkPipelineLayout vg_layout(const VkDescriptorSetLayout *sets, unsigned n, VkShaderStageFlags push_stages, uint32_t push_bytes);

void vg_image_barrier(VkCommandBuffer, VkImage, VkImageAspectFlags, VkImageLayout from, VkImageLayout to,
                      VkPipelineStageFlags, VkAccessFlags, VkPipelineStageFlags, VkAccessFlags);
/* clear == NULL leaves the contents undefined: use when a full-screen draw follows. */
void vg_begin(VkCommandBuffer, VkImageView color, VkImageView depth, uint32_t w, uint32_t h, const float clear[4], const float *clear_depth);
void vg_end(VkCommandBuffer);
/* Draw record `slot`, whose counts the game changes each frame. */
void vg_draw(VkCommandBuffer, unsigned slot);

int vg_capture(void);
#endif
