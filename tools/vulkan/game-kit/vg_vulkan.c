#define _DARWIN_C_SOURCE 1
#include "vg_vulkan.h"
#include "vg_internal.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define INFO(t) .sType = VK_STRUCTURE_TYPE_##t
#define DIE(...) do { fprintf(stderr, "vg: " __VA_ARGS__); fputc('\n', stderr); exit(1); } while (0)
#define CHECK(call) do { VkResult r_ = (call); if (r_ != VK_SUCCESS) DIE("%s failed (%d)", #call, r_); } while (0)
#define DEFINE(n) PFN_##n n;
VG_FUNCTIONS(DEFINE)
#undef DEFINE

VgContext vg;
static VkPhysicalDevice gpu;
static VkInstance instance;
static VkQueue queue;
static VkCommandBuffer cmd;
static VkDeviceMemory target_memory;
static VkBuffer readback;
static uint32_t target_pitch;
static VkImage region_image[VG_MAX_REGIONS];
static VkImageView region_view[VG_MAX_REGIONS];
static int recorded;
#ifndef VIOLET_OFFLINE_RECORD
static VkFence fence;
#endif
static uint8_t *target_map;

static VkDeviceMemory allocate(VkMemoryRequirements r, VkMemoryPropertyFlags want) {
  static PFN_vkGetPhysicalDeviceMemoryProperties query;
  extern PFN_vkVoidFunction vg_instance_proc(const char *);
  if (!query) query = (PFN_vkGetPhysicalDeviceMemoryProperties)vg_instance_proc("vkGetPhysicalDeviceMemoryProperties");
  VkPhysicalDeviceMemoryProperties p;
  query(gpu, &p);
  for (uint32_t i = 0; i < p.memoryTypeCount; i++)
    if ((r.memoryTypeBits & (1u << i)) && (p.memoryTypes[i].propertyFlags & want) == want) {
      VkDeviceMemory m;
      VkMemoryAllocateInfo a = {INFO(MEMORY_ALLOCATE_INFO), .allocationSize = r.size, .memoryTypeIndex = i};
      CHECK(vkAllocateMemory(vg.device, &a, NULL, &m));
      return m;
    }
  DIE("no suitable memory type");
}
#define HOST (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)

VkShaderModule vg_shader(const uint32_t *code, size_t bytes) {
  VkShaderModule m;
  VkShaderModuleCreateInfo ci = {INFO(SHADER_MODULE_CREATE_INFO), .codeSize = bytes, .pCode = code};
  CHECK(vkCreateShaderModule(vg.device, &ci, NULL, &m));
  return m;
}
VkSampler vg_sampler(VkFilter filter, VkSamplerAddressMode mode) {
  VkSampler s;
  VkSamplerCreateInfo ci = {INFO(SAMPLER_CREATE_INFO), .magFilter = filter, .minFilter = filter,
      .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST, .addressModeU = mode, .addressModeV = mode, .addressModeW = mode};
  CHECK(vkCreateSampler(vg.device, &ci, NULL, &s));
  return s;
}
static VkImageView view_of(VkImage im, VkFormat f, VkImageAspectFlags aspect) {
  VkImageView v;
  VkImageViewCreateInfo ci = {INFO(IMAGE_VIEW_CREATE_INFO), .image = im, .viewType = VK_IMAGE_VIEW_TYPE_2D,
      .format = f, .subresourceRange = {aspect, 0, 1, 0, 1}};
  CHECK(vkCreateImageView(vg.device, &ci, NULL, &v));
  return v;
}
VkImage vg_private_image(uint32_t w, uint32_t h, VkFormat f, VkImageUsageFlags usage, VkImageView *view) {
  VkImage im;
  VkImageCreateInfo ci = {INFO(IMAGE_CREATE_INFO), .imageType = VK_IMAGE_TYPE_2D, .format = f, .extent = {w, h, 1},
      .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_OPTIMAL, .usage = usage};
  CHECK(vkCreateImage(vg.device, &ci, NULL, &im));
  VkMemoryRequirements r;
  vkGetImageMemoryRequirements(vg.device, im, &r);
  CHECK(vkBindImageMemory(vg.device, im, allocate(r, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT), 0));
  VkImageAspectFlags aspect = f == VK_FORMAT_D16_UNORM || f == VK_FORMAT_D32_SFLOAT || f == VK_FORMAT_X8_D24_UNORM_PACK32
      ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
  if (view) *view = view_of(im, f, aspect);
  return im;
}
VkImageView vg_region_view(unsigned i) { return region_view[i]; }
VkImageView vg_grey_view(unsigned region) {
  const VgRegion *g = &vg_regions[region];
  VkImageViewCreateInfo ci = {INFO(IMAGE_VIEW_CREATE_INFO), .image = region_image[region], .viewType = VK_IMAGE_VIEW_TYPE_2D, .format = g->format,
      .components = {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, g->format == VK_FORMAT_R8_UNORM ? VK_COMPONENT_SWIZZLE_ONE : VK_COMPONENT_SWIZZLE_G},
      .subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
  VkImageView v;
  CHECK(vkCreateImageView(vg.device, &ci, NULL, &v));
  return v;
}

VkPipelineLayout vg_layout(const VkDescriptorSetLayout *sets, unsigned n, VkShaderStageFlags stages, uint32_t bytes) {
  VkPipelineLayout l;
  VkPushConstantRange push = {stages, 0, bytes};
  VkPipelineLayoutCreateInfo ci = {INFO(PIPELINE_LAYOUT_CREATE_INFO), .setLayoutCount = n, .pSetLayouts = sets,
      .pushConstantRangeCount = bytes ? 1 : 0, .pPushConstantRanges = &push};
  CHECK(vkCreatePipelineLayout(vg.device, &ci, NULL, &l));
  return l;
}
VkDescriptorSet vg_set(const VgBinding *b, unsigned n, VkDescriptorSetLayout *layout) {
  VkDescriptorSetLayoutBinding lb[16];
  VkDescriptorPoolSize ps[16];
  VkWriteDescriptorSet w[16];
  VkDescriptorBufferInfo bi[16];
  VkDescriptorImageInfo ii[64];
  unsigned images = 0;
  if (n > 16) DIE("too many bindings");
  for (unsigned i = 0; i < n; i++) {
    lb[i] = (VkDescriptorSetLayoutBinding){.binding = b[i].binding, .descriptorType = b[i].type, .descriptorCount = b[i].views ? b[i].count : 1, .stageFlags = b[i].stages};
    ps[i] = (VkDescriptorPoolSize){b[i].type, b[i].views ? b[i].count : 1};
  }
  VkDescriptorSetLayoutCreateInfo lc = {INFO(DESCRIPTOR_SET_LAYOUT_CREATE_INFO), .bindingCount = n, .pBindings = lb};
  CHECK(vkCreateDescriptorSetLayout(vg.device, &lc, NULL, layout));
  VkDescriptorPool pool;
  VkDescriptorPoolCreateInfo pc = {INFO(DESCRIPTOR_POOL_CREATE_INFO), .maxSets = 1, .poolSizeCount = n, .pPoolSizes = ps};
  CHECK(vkCreateDescriptorPool(vg.device, &pc, NULL, &pool));
  VkDescriptorSet s;
  VkDescriptorSetAllocateInfo ac = {INFO(DESCRIPTOR_SET_ALLOCATE_INFO), .descriptorPool = pool, .descriptorSetCount = 1, .pSetLayouts = layout};
  CHECK(vkAllocateDescriptorSets(vg.device, &ac, &s));
  for (unsigned i = 0; i < n; i++) {
    w[i] = (VkWriteDescriptorSet){INFO(WRITE_DESCRIPTOR_SET), .dstSet = s, .dstBinding = b[i].binding, .descriptorCount = 1, .descriptorType = b[i].type};
    if (b[i].views || b[i].view || b[i].sampler) {
      unsigned count = b[i].views ? b[i].count : 1;
      if (images + count > 64) DIE("too many images");
      w[i].descriptorCount = count;
      w[i].pImageInfo = &ii[images];
      for (unsigned k = 0; k < count; k++) ii[images++] = (VkDescriptorImageInfo){b[i].sampler, b[i].views ? b[i].views[k] : b[i].view, b[i].layout};
    } else {
      bi[i] = (VkDescriptorBufferInfo){vg.buffers[b[i].range], b[i].offset, b[i].bytes};
      w[i].pBufferInfo = &bi[i];
    }
  }
  vkUpdateDescriptorSets(vg.device, n, w, 0, NULL);
  return s;
}

static VkPipelineColorBlendAttachmentState blend_state(const VgPipeline *p) {
  enum { Z = VK_BLEND_FACTOR_ZERO, O = VK_BLEND_FACTOR_ONE, SA = VK_BLEND_FACTOR_SRC_ALPHA, IA = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA };
  VkPipelineColorBlendAttachmentState s = {.blendEnable = 1, .colorWriteMask = 15};
  int from = O, to = Z;
  switch (p->blend) {
  case VG_REPLACE: s.blendEnable = 0; return s;
  case VG_CUSTOM: return p->custom;
  case VG_ALPHA: from = SA; to = IA; break;
  case VG_PREMULTIPLIED: from = O; to = IA; break;
  case VG_ADD: from = O; to = O; break;
  case VG_ADD_ALPHA: from = SA; to = O; break;
  case VG_MULTIPLY: from = VK_BLEND_FACTOR_DST_COLOR; to = Z; break;
  case VG_SCREEN: from = O; to = VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR; break;
  }
  s.srcColorBlendFactor = from; s.dstColorBlendFactor = to;
  s.srcAlphaBlendFactor = O; s.dstAlphaBlendFactor = IA;
  return s;
}
VkPipeline vg_pipeline(const VgPipeline *p) {
  VkPipelineShaderStageCreateInfo stages[2] = {
      {INFO(PIPELINE_SHADER_STAGE_CREATE_INFO), .stage = VK_SHADER_STAGE_VERTEX_BIT, .module = p->vertex, .pName = "main", .pSpecializationInfo = p->constants},
      {INFO(PIPELINE_SHADER_STAGE_CREATE_INFO), .stage = VK_SHADER_STAGE_FRAGMENT_BIT, .module = p->fragment, .pName = "main", .pSpecializationInfo = p->constants}};
  VkVertexInputBindingDescription vb = {0, 32, VK_VERTEX_INPUT_RATE_VERTEX};
  VkVertexInputAttributeDescription at[] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 0, VK_FORMAT_A2B10G10R10_SNORM_PACK32, 12},
      {2, 0, VK_FORMAT_R32G32_SFLOAT, 16}, {3, 0, VK_FORMAT_R8G8B8A8_UNORM, 24}, {4, 0, VK_FORMAT_R32_UINT, 28}};
  VkPipelineVertexInputStateCreateInfo vi = {INFO(PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO)};
  if (p->fetch) { vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &vb; vi.vertexAttributeDescriptionCount = 5; vi.pVertexAttributeDescriptions = at; }
  VkPipelineInputAssemblyStateCreateInfo ia = {INFO(PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO),
      .topology = p->topology ? p->topology : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST};
  uint32_t w = p->width ? p->width : VG_W, h = p->height ? p->height : VG_H;
  VkViewport vp = {0, 0, w, h, 0, 1};
  VkRect2D sc = {{0, 0}, {w, h}};
  VkPipelineViewportStateCreateInfo vs = {INFO(PIPELINE_VIEWPORT_STATE_CREATE_INFO), .viewportCount = 1, .pViewports = &vp, .scissorCount = 1, .pScissors = &sc};
  VkPipelineRasterizationStateCreateInfo rs = {INFO(PIPELINE_RASTERIZATION_STATE_CREATE_INFO), .cullMode = p->cull, .lineWidth = 1,
      .depthBiasEnable = p->depth_bias != 0 || p->depth_slope != 0, .depthBiasConstantFactor = p->depth_bias, .depthBiasSlopeFactor = p->depth_slope};
  VkPipelineMultisampleStateCreateInfo ms = {INFO(PIPELINE_MULTISAMPLE_STATE_CREATE_INFO), .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT};
  VkPipelineDepthStencilStateCreateInfo ds = {INFO(PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO), .depthTestEnable = p->depth_test || p->depth_write,
      .depthWriteEnable = p->depth_write, .depthCompareOp = !p->depth_test ? VK_COMPARE_OP_ALWAYS : p->compare ? p->compare : VK_COMPARE_OP_LESS_OR_EQUAL};
  VkPipelineColorBlendAttachmentState ba = blend_state(p);
  VkPipelineColorBlendStateCreateInfo bs = {INFO(PIPELINE_COLOR_BLEND_STATE_CREATE_INFO), .attachmentCount = p->color ? 1 : 0, .pAttachments = &ba};
  VkPipelineRenderingCreateInfo dyn = {INFO(PIPELINE_RENDERING_CREATE_INFO), .colorAttachmentCount = p->color ? 1 : 0,
      .pColorAttachmentFormats = &p->color, .depthAttachmentFormat = p->depth};
  VkGraphicsPipelineCreateInfo ci = {INFO(GRAPHICS_PIPELINE_CREATE_INFO), .pNext = &dyn, .stageCount = p->fragment ? 2 : 1, .pStages = stages,
      .pVertexInputState = &vi, .pInputAssemblyState = &ia, .pViewportState = &vs, .pRasterizationState = &rs, .pMultisampleState = &ms,
      .pDepthStencilState = &ds, .pColorBlendState = &bs, .layout = p->layout};
  VkPipeline out;
  CHECK(vkCreateGraphicsPipelines(vg.device, VK_NULL_HANDLE, 1, &ci, NULL, &out));
  return out;
}
VkPipeline vg_compute(VkShaderModule m, VkPipelineLayout layout) {
  VkPipeline out;
  VkComputePipelineCreateInfo ci = {INFO(COMPUTE_PIPELINE_CREATE_INFO),
      .stage = {INFO(PIPELINE_SHADER_STAGE_CREATE_INFO), .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = m, .pName = "main"}, .layout = layout};
  CHECK(vkCreateComputePipelines(vg.device, VK_NULL_HANDLE, 1, &ci, NULL, &out));
  return out;
}

void vg_image_barrier(VkCommandBuffer c, VkImage im, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to,
                      VkPipelineStageFlags a, VkAccessFlags src, VkPipelineStageFlags b, VkAccessFlags dst) {
  VkImageMemoryBarrier mb = {INFO(IMAGE_MEMORY_BARRIER), .srcAccessMask = src, .dstAccessMask = dst, .oldLayout = from, .newLayout = to,
      .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .image = im, .subresourceRange = {aspect, 0, 1, 0, 1}};
  vkCmdPipelineBarrier(c, a, b, 0, 0, NULL, 0, NULL, 1, &mb);
}
void vg_begin(VkCommandBuffer c, VkImageView color, VkImageView depth, uint32_t w, uint32_t h, const float clear[4], const float *clear_depth) {
  VkRenderingAttachmentInfo ca = {INFO(RENDERING_ATTACHMENT_INFO), .imageView = color, .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      .loadOp = clear ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE, .storeOp = VK_ATTACHMENT_STORE_OP_STORE};
  if (clear) memcpy(ca.clearValue.color.float32, clear, 16);
  VkRenderingAttachmentInfo da = {INFO(RENDERING_ATTACHMENT_INFO), .imageView = depth, .imageLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
      .loadOp = clear_depth ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_DONT_CARE,
      .storeOp = color ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE};
  if (clear_depth) da.clearValue.depthStencil.depth = *clear_depth;
  VkRenderingInfo ri = {INFO(RENDERING_INFO), .renderArea = {{0, 0}, {w, h}}, .layerCount = 1, .colorAttachmentCount = color ? 1 : 0,
      .pColorAttachments = &ca, .pDepthAttachment = depth ? &da : NULL};
  vkCmdBeginRendering(c, &ri);
}
void vg_end(VkCommandBuffer c) { vkCmdEndRendering(c); }
void vg_draw(VkCommandBuffer c, unsigned slot) {
  if (slot >= VG_DRAWS) DIE("draw slot %u", slot);
  vkCmdDrawIndexedIndirect(c, vg.buffers[VG_DRAW], slot * sizeof(VgDraw), 1, sizeof(VgDraw));
}

static PFN_vkGetInstanceProcAddr loader;
PFN_vkVoidFunction vg_instance_proc(const char *name) { return loader(instance, name); }

static void make_range(unsigned r) {
  static const VkBufferUsageFlags usage[VG_RANGES] = {
      VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,
      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
      VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT};
  VkBufferCreateInfo ci = {INFO(BUFFER_CREATE_INFO), .size = vg_range_bytes(r), .usage = usage[r]};
  CHECK(vkCreateBuffer(vg.device, &ci, NULL, &vg.buffers[r]));
  VkMemoryRequirements q;
  vkGetBufferMemoryRequirements(vg.device, vg.buffers[r], &q);
  if (r != VG_ARENA_RANGE) {
    VkDeviceMemory m = allocate(q, HOST);
    CHECK(vkBindBufferMemory(vg.device, vg.buffers[r], m, 0));
    CHECK(vkMapMemory(vg.device, m, 0, VK_WHOLE_SIZE, 0, (void **)&vg_maps[r]));
    memset(vg_maps[r], 0, vg_range_bytes(r));
    return;
  }
  /* Images alias their arena region, so a changed row reaches the shader with
   * no copy command and no second allocation. */
  uint32_t previous_end = 0, pool = UINT32_MAX; /* pool: where the current run of images starts */
  for (unsigned i = 0; i < vg_region_count; i++) {
    const VgRegion *g = &vg_regions[i];
    if (g->kind != VG_IMAGE) pool = UINT32_MAX;
    else if (pool == UINT32_MAX) pool = previous_end;
    if (g->offset % 4096 || g->offset < (g->kind == VG_IMAGE ? pool : previous_end) || g->offset > VG_ARENA || g->bytes > VG_ARENA - g->offset || !g->bytes)
      DIE("region %s is unaligned, overlapping or outside the arena", g->name);
    if (g->offset + g->bytes > previous_end) previous_end = g->offset + g->bytes;
    if (g->kind != VG_IMAGE) continue;
    VkImageCreateInfo ic = {INFO(IMAGE_CREATE_INFO), .flags = VK_IMAGE_CREATE_ALIAS_BIT, .imageType = VK_IMAGE_TYPE_2D, .format = g->format,
        .extent = {g->width, g->height, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_LINEAR,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT, .initialLayout = VK_IMAGE_LAYOUT_PREINITIALIZED};
    CHECK(vkCreateImage(vg.device, &ic, NULL, &region_image[i]));
    VkImageSubresource sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    VkSubresourceLayout sl;
    vkGetImageSubresourceLayout(vg.device, region_image[i], &sub, &sl);
    VkMemoryRequirements ir;
    vkGetImageMemoryRequirements(vg.device, region_image[i], &ir);
    if (sl.offset || g->offset % ir.alignment || sl.rowPitch * g->height > g->bytes)
      DIE("image %s needs %llu bytes at pitch %llu, region has %u", g->name, (unsigned long long)(sl.rowPitch * g->height), (unsigned long long)sl.rowPitch, g->bytes);
    vg_pitch[i] = (uint32_t)sl.rowPitch;
    q.memoryTypeBits &= ir.memoryTypeBits;
    if (g->offset + ir.size > q.size) q.size = g->offset + ir.size;
  }
  vg.arena = allocate(q, HOST);
  CHECK(vkBindBufferMemory(vg.device, vg.buffers[r], vg.arena, 0));
  CHECK(vkMapMemory(vg.device, vg.arena, 0, VK_WHOLE_SIZE, 0, (void **)&vg_maps[r]));
  memset(vg_maps[r], 0, VG_ARENA);
  for (unsigned i = 0; i < vg_region_count; i++) {
    if (!region_image[i]) continue;
    CHECK(vkBindImageMemory(vg.device, region_image[i], vg.arena, vg_regions[i].offset));
    region_view[i] = view_of(region_image[i], vg_regions[i].format, VK_IMAGE_ASPECT_COLOR_BIT);
  }
}

static void make_target(void) {
  VkImageCreateInfo ci = {INFO(IMAGE_CREATE_INFO), .flags = VK_IMAGE_CREATE_ALIAS_BIT, .imageType = VK_IMAGE_TYPE_2D, .format = VK_FORMAT_B8G8R8A8_UNORM,
      .extent = {VG_W, VG_H, 1}, .mipLevels = 1, .arrayLayers = 1, .samples = VK_SAMPLE_COUNT_1_BIT, .tiling = VK_IMAGE_TILING_LINEAR,
      .usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT};
  CHECK(vkCreateImage(vg.device, &ci, NULL, &vg.target_image));
  VkImageSubresource sub = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
  VkSubresourceLayout sl;
  vkGetImageSubresourceLayout(vg.device, vg.target_image, &sub, &sl);
  if (sl.offset) DIE("target offset");
  target_pitch = (uint32_t)sl.rowPitch;
  VkBufferCreateInfo bc = {INFO(BUFFER_CREATE_INFO), .size = (VkDeviceSize)target_pitch * VG_H, .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT};
  CHECK(vkCreateBuffer(vg.device, &bc, NULL, &readback));
  VkMemoryRequirements ir, br;
  vkGetImageMemoryRequirements(vg.device, vg.target_image, &ir);
  vkGetBufferMemoryRequirements(vg.device, readback, &br);
  ir.memoryTypeBits &= br.memoryTypeBits;
  if (ir.size < br.size) ir.size = br.size;
  target_memory = allocate(ir, HOST);
  CHECK(vkBindImageMemory(vg.device, vg.target_image, target_memory, 0));
  CHECK(vkBindBufferMemory(vg.device, readback, target_memory, 0));
  CHECK(vkMapMemory(vg.device, target_memory, 0, VK_WHOLE_SIZE, 0, (void **)&target_map));
  vg.target = view_of(vg.target_image, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_ASPECT_COLOR_BIT);
}

int vg_open(void) {
  if (vg.device) return 0;
  const char *path = getenv("VIOLET_VULKAN_LIBRARY");
  void *lib = path ? dlopen(path, RTLD_NOW | RTLD_LOCAL) : NULL;
  if (!lib) DIE("set VIOLET_VULKAN_LIBRARY to a Vulkan driver");
#ifdef VIOLET_OFFLINE_RECORD
  loader = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vk_icdGetInstanceProcAddr");
#else
  loader = (PFN_vkGetInstanceProcAddr)dlsym(lib, "vkGetInstanceProcAddr");
#endif
  if (!loader) DIE("no Vulkan entry point");
  PFN_vkCreateInstance create = (PFN_vkCreateInstance)loader(NULL, "vkCreateInstance");
  VkApplicationInfo app = {INFO(APPLICATION_INFO), .pApplicationName = "Violet game kit", .apiVersion = VK_API_VERSION_1_3};
  VkInstanceCreateInfo ii = {INFO(INSTANCE_CREATE_INFO), .pApplicationInfo = &app};
  CHECK(create(&ii, NULL, &instance));
#define GET(n) ((PFN_##n)loader(instance, #n))
  uint32_t n = 0;
  VkPhysicalDevice list[8];
  CHECK(GET(vkEnumeratePhysicalDevices)(instance, &n, NULL));
  if (n > 8) n = 8;
  CHECK(GET(vkEnumeratePhysicalDevices)(instance, &n, list));
  for (uint32_t i = 0; i < n && !gpu; i++) {
    VkPhysicalDeviceProperties p;
    GET(vkGetPhysicalDeviceProperties)(list[i], &p);
    if (p.apiVersion >= VK_API_VERSION_1_3 && p.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU) gpu = list[i];
  }
  if (!gpu) DIE("no Vulkan 1.3 GPU");
  VkQueueFamilyProperties family[8];
  n = 8;
  GET(vkGetPhysicalDeviceQueueFamilyProperties)(gpu, &n, family);
  uint32_t f = 0;
  while (f < n && (family[f].queueFlags & 3) != 3) f++;
  if (f == n) DIE("no graphics and compute queue");
  float priority = 1;
  VkDeviceQueueCreateInfo qi = {INFO(DEVICE_QUEUE_CREATE_INFO), .queueFamilyIndex = f, .queueCount = 1, .pQueuePriorities = &priority};
  VkPhysicalDeviceDynamicRenderingFeatures dyn = {INFO(PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES), .dynamicRendering = VK_TRUE};
  VkPhysicalDeviceVulkan12Features v12 = {INFO(PHYSICAL_DEVICE_VULKAN_1_2_FEATURES), .pNext = &dyn, .shaderSampledImageArrayNonUniformIndexing = VK_TRUE};
  VkPhysicalDeviceFeatures features = {.drawIndirectFirstInstance = VK_TRUE};
  VkDeviceCreateInfo di = {INFO(DEVICE_CREATE_INFO), .pNext = &v12, .queueCreateInfoCount = 1, .pQueueCreateInfos = &qi, .pEnabledFeatures = &features};
  uint32_t en = 0;
  CHECK(GET(vkEnumerateDeviceExtensionProperties)(gpu, NULL, &en, NULL));
  VkExtensionProperties *ex = calloc(en, sizeof *ex);
  CHECK(GET(vkEnumerateDeviceExtensionProperties)(gpu, NULL, &en, ex));
  const char *portability = "VK_KHR_portability_subset";
  for (uint32_t i = 0; i < en; i++)
    if (!strcmp(ex[i].extensionName, portability)) { di.enabledExtensionCount = 1; di.ppEnabledExtensionNames = &portability; }
  free(ex);
  CHECK(GET(vkCreateDevice)(gpu, &di, NULL, &vg.device));
  GET(vkGetDeviceQueue)(vg.device, f, 0, &queue);
#define LOAD(name) if (!(name = GET(name))) DIE("missing " #name);
  VG_FUNCTIONS(LOAD)
#undef LOAD
  if (vg_region_count > VG_MAX_REGIONS) DIE("too many regions");
  make_target();
  for (unsigned r = 0; r < VG_RANGES; r++) make_range(r);
  vg_setup();
  VkCommandPool pool;
  VkCommandPoolCreateInfo cp = {INFO(COMMAND_POOL_CREATE_INFO), .queueFamilyIndex = f};
  CHECK(vkCreateCommandPool(vg.device, &cp, NULL, &pool));
  VkCommandBufferAllocateInfo ca = {INFO(COMMAND_BUFFER_ALLOCATE_INFO), .commandPool = pool, .commandBufferCount = 1};
  CHECK(vkAllocateCommandBuffers(vg.device, &ca, &cmd));
#ifndef VIOLET_OFFLINE_RECORD
  VkFenceCreateInfo fi = {INFO(FENCE_CREATE_INFO)};
  CHECK(vkCreateFence(vg.device, &fi, NULL, &fence));
#endif
#ifndef VIOLET_OFFLINE_RECORD
  /* The recording already treats the aliased images as GENERAL. A real driver
   * needs that transition made once. */
  VkCommandBuffer first;
  CHECK(vkAllocateCommandBuffers(vg.device, &ca, &first));
  VkCommandBufferBeginInfo bi = {INFO(COMMAND_BUFFER_BEGIN_INFO)};
  CHECK(vkBeginCommandBuffer(first, &bi));
  for (unsigned i = 0; i < vg_region_count; i++)
    if (region_image[i]) vg_image_barrier(first, region_image[i], VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_PREINITIALIZED, VK_IMAGE_LAYOUT_GENERAL,
        VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_SHADER_READ_BIT);
  CHECK(vkEndCommandBuffer(first));
  VkSubmitInfo si = {INFO(SUBMIT_INFO), .commandBufferCount = 1, .pCommandBuffers = &first};
  CHECK(vkQueueSubmit(queue, 1, &si, fence));
  CHECK(vkWaitForFences(vg.device, 1, &fence, VK_TRUE, 5000000000ull));
  CHECK(vkResetFences(vg.device, 1, &fence));
#endif
  return 0;
}

static void record(void) {
  VkCommandBufferBeginInfo bi = {INFO(COMMAND_BUFFER_BEGIN_INFO)};
  CHECK(vkBeginCommandBuffer(cmd, &bi));
  VkMemoryBarrier host = {INFO(MEMORY_BARRIER), .srcAccessMask = VK_ACCESS_HOST_WRITE_BIT,
      .dstAccessMask = VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_UNIFORM_READ_BIT |
                       VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_INDIRECT_COMMAND_READ_BIT};
  vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_HOST_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_VERTEX_INPUT_BIT |
      VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_DRAW_INDIRECT_BIT,
      0, 1, &host, 0, NULL, 0, NULL);
  vg_image_barrier(cmd, vg.target_image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
      VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, 0, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT);
  vg_commands(cmd);
  vg_image_barrier(cmd, vg.target_image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL,
      VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_HOST_BIT, VK_ACCESS_HOST_READ_BIT);
  CHECK(vkEndCommandBuffer(cmd));
}

static void ready(void) { if (!recorded) { record(); recorded = 1; } }

int vg_submit(void *bgra) {
#ifdef VIOLET_OFFLINE_RECORD
  (void)bgra;
  return -1;
#else
  VkSubmitInfo si = {INFO(SUBMIT_INFO), .commandBufferCount = 1, .pCommandBuffers = &cmd};
  ready();
  if (vkQueueSubmit(queue, 1, &si, fence) != VK_SUCCESS) return -1;
  CHECK(vkWaitForFences(vg.device, 1, &fence, VK_TRUE, 5000000000ull));
  CHECK(vkResetFences(vg.device, 1, &fence));
  if (bgra) for (unsigned y = 0; y < VG_H; y++) memcpy((uint8_t *)bgra + y * VG_W * 4, target_map + y * target_pitch, VG_W * 4);
  return 0;
#endif
}

int vg_capture(void) {
#ifndef VIOLET_OFFLINE_RECORD
  return -1;
#else
  static const char *names[VG_RANGES] = {"w4_vertices", "w4_indices", "w4_instances", "w4_uniforms", "w4_atlas", "w4_indexed_draws"};
  void *driver = dlopen(getenv("VIOLET_VULKAN_LIBRARY"), RTLD_NOW | RTLD_LOCAL);
  int (*save)(VkCommandBuffer, VkQueue) = dlsym(driver, "record_commands");
  int (*output)(VkBuffer) = dlsym(driver, "record_readback");
  int (*range)(const char *, VkBuffer, uint64_t, uint64_t) = dlsym(driver, "record_buffer");
  if (!save || !output || !range) return 77;
  ready();
  if (output(readback)) return 78;
  for (unsigned r = 0; r < VG_RANGES; r++) if (range(names[r], vg.buffers[r], 0, vg_range_bytes(r))) return 79;
  for (unsigned i = 0; i < vg_region_count; i++) printf("PITCH %u %u\n", i, vg_pitch[i]);
  return save(cmd, queue);
#endif
}
