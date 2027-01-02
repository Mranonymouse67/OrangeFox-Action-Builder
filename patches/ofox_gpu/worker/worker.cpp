// Replays recovery's command list with Turnip. usage: ofox-gpu-worker <driver.so>
#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "protocol.hpp"
#include "cull.hpp"
#include "quad_vert.h"
#include "quad_frag.h"

using namespace ofgpu;

#define CHECK(x) do { VkResult r_ = (x); if (r_ != VK_SUCCESS) { \
  fprintf(stderr, "ofox-gpu: %s = %d (line %d)\n", #x, r_, __LINE__); exit(1); } } while (0)

#define DEVICE_FUNCS(X) X(vkGetDeviceQueue) X(vkCreateImage) X(vkDestroyImage) \
  X(vkGetImageMemoryRequirements) X(vkAllocateMemory) X(vkFreeMemory) X(vkBindImageMemory) \
  X(vkCreateImageView) X(vkDestroyImageView) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
  X(vkBindBufferMemory) X(vkMapMemory) X(vkCreateRenderPass) X(vkCreateFramebuffer) \
  X(vkCreateSampler) X(vkCreateDescriptorSetLayout) X(vkCreateDescriptorPool) \
  X(vkAllocateDescriptorSets) X(vkFreeDescriptorSets) X(vkUpdateDescriptorSets) \
  X(vkCreatePipelineLayout) X(vkCreateShaderModule) X(vkCreateGraphicsPipelines) \
  X(vkCreateCommandPool) X(vkAllocateCommandBuffers) X(vkBeginCommandBuffer) \
  X(vkEndCommandBuffer) X(vkCreateFence) X(vkQueueSubmit) X(vkWaitForFences) X(vkResetFences) \
  X(vkCmdPipelineBarrier) X(vkCmdBeginRenderPass) X(vkCmdEndRenderPass) X(vkCmdBindPipeline) \
  X(vkCmdBindDescriptorSets) X(vkCmdPushConstants) X(vkCmdBindVertexBuffers) X(vkCmdSetViewport) X(vkCmdSetScissor) \
  X(vkCmdDraw) X(vkCmdCopyBufferToImage) X(vkCmdCopyImage) X(vkCmdCopyImageToBuffer) \
  X(vkGetMemoryFdPropertiesKHR) \
  X(vkCreateQueryPool) X(vkCmdResetQueryPool) X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults)

#define DECL(n) static PFN_##n n;
DEVICE_FUNCS(DECL)
#undef DECL

struct Image { VkImage image; VkDeviceMemory mem; VkImageView view; VkDescriptorSet set;
               uint32_t width, height, format; VkImageLayout layout; };
struct Buffer { VkBuffer buffer; VkDeviceMemory mem; uint8_t* map; };
struct Box { int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool empty() const { return x0 >= x1 || y0 >= y1; }
  void add(const Box& o) {
    if (o.empty()) return;
    if (empty()) { *this = o; return; }
    x0 = std::min(x0, o.x0); y0 = std::min(y0, o.y0);
    x1 = std::max(x1, o.x1); y1 = std::max(y1, o.y1);
  } };
struct Push { float screen[2]; };

static VkDevice dev;
static VkQueryPool queries;
static float tick_ns;     // nanoseconds per GPU timestamp tick

static double now_ms() {
  timespec t;
  clock_gettime(CLOCK_MONOTONIC, &t);
  return t.tv_sec * 1e3 + t.tv_nsec * 1e-6;
}
static VkQueue queue;
static VkPhysicalDeviceMemoryProperties memory;
static VkCommandBuffer cb;
static VkFence fence;
static VkRenderPass pass;
static VkFramebuffer framebuffer;
static VkDescriptorSetLayout set_layout;
static VkDescriptorPool set_pool;
static VkPipelineLayout layout;
static VkPipeline pipelines[2];  // [blend]
static VkSampler sampler;
static Image canvas, scanout[2];
static Buffer staging, readback, instances;
static Image kept;        // the old page during a transition
static bool stale[2];     // this scanout buffer holds a composed transition frame
static bool zero_copy;  // staging is the shared arena itself
static std::unordered_map<uint32_t, Image> textures;
static std::vector<Image> doomed;  // destroyed after the GPU is done
static uint32_t width, height;
static Box damage, previous;
static bool scanout_used[2];
static VkFormat canvas_format;

static uint32_t memory_type(uint32_t bits, VkMemoryPropertyFlags want) {
  for (uint32_t i = 0; i < memory.memoryTypeCount; ++i)
    if ((bits & (1u << i)) && (memory.memoryTypes[i].propertyFlags & want) == want) return i;
  fprintf(stderr, "ofox-gpu: no memory type\n");
  exit(1);
}

static void barrier(VkImage image, VkImageLayout from, VkImageLayout to,
                    uint32_t from_family = VK_QUEUE_FAMILY_IGNORED,
                    uint32_t to_family = VK_QUEUE_FAMILY_IGNORED) {
  VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
  b.image = image;
  b.oldLayout = from; b.newLayout = to;
  b.srcQueueFamilyIndex = from_family; b.dstQueueFamilyIndex = to_family;
  b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
  b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                       VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
}

static void make_view(Image& i, VkFormat format) {
  VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
  v.image = i.image; v.viewType = VK_IMAGE_VIEW_TYPE_2D; v.format = format;
  v.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
  CHECK(vkCreateImageView(dev, &v, nullptr, &i.view));
}

static Image make_image(uint32_t w, uint32_t h, VkFormat format, VkImageUsageFlags usage) {
  Image i{};
  i.width = w; i.height = h; i.layout = VK_IMAGE_LAYOUT_UNDEFINED;
  VkImageCreateInfo c{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  c.imageType = VK_IMAGE_TYPE_2D; c.format = format; c.extent = {w, h, 1};
  c.mipLevels = c.arrayLayers = 1; c.samples = VK_SAMPLE_COUNT_1_BIT;
  c.tiling = VK_IMAGE_TILING_OPTIMAL; c.usage = usage;
  CHECK(vkCreateImage(dev, &c, nullptr, &i.image));
  VkMemoryRequirements r;
  vkGetImageMemoryRequirements(dev, i.image, &r);
  VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  a.allocationSize = r.size;
  a.memoryTypeIndex = memory_type(r.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
  CHECK(vkAllocateMemory(dev, &a, nullptr, &i.mem));
  CHECK(vkBindImageMemory(dev, i.image, i.mem, 0));
  make_view(i, format);
  return i;
}

static Image import_scanout(int fd, uint32_t pitch) {
  Image i{};
  VkSubresourceLayout plane{};
  plane.rowPitch = pitch;
  VkImageDrmFormatModifierExplicitCreateInfoEXT mod{
      VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT};
  mod.drmFormatModifierPlaneCount = 1; mod.pPlaneLayouts = &plane;  // modifier 0 = linear
  VkExternalMemoryImageCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO};
  ext.pNext = &mod; ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
  VkImageCreateInfo c{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  c.pNext = &ext; c.imageType = VK_IMAGE_TYPE_2D; c.format = canvas_format;
  c.extent = {width, height, 1}; c.mipLevels = c.arrayLayers = 1;
  c.samples = VK_SAMPLE_COUNT_1_BIT; c.tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT;
  c.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  CHECK(vkCreateImage(dev, &c, nullptr, &i.image));
  VkMemoryRequirements r;
  vkGetImageMemoryRequirements(dev, i.image, &r);
  VkMemoryFdPropertiesKHR p{VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  CHECK(vkGetMemoryFdPropertiesKHR(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &p));
  const off_t size = lseek(fd, 0, SEEK_END);
  if (size < static_cast<off_t>(r.size) || !(r.memoryTypeBits & p.memoryTypeBits)) {
    fprintf(stderr, "ofox-gpu: scanout buffer unusable\n");
    exit(1);
  }
  VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
  ded.image = i.image;
  VkImportMemoryFdInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
  imp.pNext = &ded; imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT; imp.fd = fd;
  VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  a.pNext = &imp; a.allocationSize = size;
  a.memoryTypeIndex = __builtin_ctz(r.memoryTypeBits & p.memoryTypeBits);
  CHECK(vkAllocateMemory(dev, &a, nullptr, &i.mem));
  CHECK(vkBindImageMemory(dev, i.image, i.mem, 0));
  return i;
}

static Buffer make_buffer(VkDeviceSize size, VkBufferUsageFlags usage) {
  Buffer b{};
  VkBufferCreateInfo c{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  c.size = size; c.usage = usage;
  CHECK(vkCreateBuffer(dev, &c, nullptr, &b.buffer));
  VkMemoryRequirements r;
  vkGetBufferMemoryRequirements(dev, b.buffer, &r);
  VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  a.allocationSize = r.size;
  a.memoryTypeIndex = memory_type(r.memoryTypeBits,
      VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
  CHECK(vkAllocateMemory(dev, &a, nullptr, &b.mem));
  CHECK(vkBindBufferMemory(dev, b.buffer, b.mem, 0));
  CHECK(vkMapMemory(dev, b.mem, 0, size, 0, reinterpret_cast<void**>(&b.map)));
  return b;
}

// Wraps the recovery's dma-buf arena in a Vulkan buffer. Any failure just means
// uploads keep going through a private staging buffer.
static bool import_arena(Buffer& out) {
  Buffer b{};
  VkExternalMemoryBufferCreateInfo ext{VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO};
  ext.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT;
  VkBufferCreateInfo c{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  c.pNext = &ext; c.size = kArenaBytes; c.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
  if (vkCreateBuffer(dev, &c, nullptr, &b.buffer) != VK_SUCCESS) return false;
  VkMemoryRequirements r;
  vkGetBufferMemoryRequirements(dev, b.buffer, &r);
  VkMemoryFdPropertiesKHR p{VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR};
  const off_t size = lseek(kArenaFd, 0, SEEK_END);
  const int fd = dup(kArenaFd);  // Vulkan owns it after a successful import
  if (fd >= 0 && size >= static_cast<off_t>(r.size) &&
      vkGetMemoryFdPropertiesKHR(dev, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, fd, &p) == VK_SUCCESS &&
      (r.memoryTypeBits & p.memoryTypeBits)) {
    VkImportMemoryFdInfoKHR imp{VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR};
    imp.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT; imp.fd = fd;
    VkMemoryAllocateInfo a{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    a.pNext = &imp; a.allocationSize = size;
    a.memoryTypeIndex = __builtin_ctz(r.memoryTypeBits & p.memoryTypeBits);
    if (vkAllocateMemory(dev, &a, nullptr, &b.mem) == VK_SUCCESS) {
      if (vkBindBufferMemory(dev, b.buffer, b.mem, 0) == VK_SUCCESS) { out = b; return true; }
      vkFreeMemory(dev, b.mem, nullptr);
      vkDestroyBuffer(dev, b.buffer, nullptr);
      return false;
    }
  }
  if (fd >= 0) close(fd);
  vkDestroyBuffer(dev, b.buffer, nullptr);
  return false;
}

static void make_set(Image& i) {
  VkDescriptorSetAllocateInfo a{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
  a.descriptorPool = set_pool; a.descriptorSetCount = 1; a.pSetLayouts = &set_layout;
  CHECK(vkAllocateDescriptorSets(dev, &a, &i.set));
  VkDescriptorImageInfo info{sampler, i.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
  VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
  w.dstSet = i.set; w.descriptorCount = 1;
  w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; w.pImageInfo = &info;
  vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
}

static void device(const char* driver) {
  void* so = dlopen(driver, RTLD_NOW);
  if (!so) { fprintf(stderr, "ofox-gpu: %s\n", dlerror()); exit(1); }
  auto negotiate = reinterpret_cast<VkResult (*)(uint32_t*)>(
      dlsym(so, "vk_icdNegotiateLoaderICDInterfaceVersion"));
  uint32_t icd = 5;
  if (negotiate) CHECK(negotiate(&icd));
  auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(so, "vk_icdGetInstanceProcAddr"));
  if (!gipa) exit(1);
  VkInstance instance = nullptr;
  auto create = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.apiVersion = VK_API_VERSION_1_2;
  VkInstanceCreateInfo ic{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ic.pApplicationInfo = &app;
  CHECK(create(&ic, nullptr, &instance));
#define INST(n) auto n = reinterpret_cast<PFN_##n>(gipa(instance, #n));
  INST(vkEnumeratePhysicalDevices) INST(vkCreateDevice) INST(vkGetDeviceProcAddr)
  INST(vkGetPhysicalDeviceMemoryProperties) INST(vkGetPhysicalDeviceProperties)
#undef INST
  uint32_t n = 1;
  VkPhysicalDevice gpu;
  VkResult e = vkEnumeratePhysicalDevices(instance, &n, &gpu);
  if ((e != VK_SUCCESS && e != VK_INCOMPLETE) || !n) { fprintf(stderr, "ofox-gpu: no GPU\n"); exit(1); }
  vkGetPhysicalDeviceMemoryProperties(gpu, &memory);
  VkPhysicalDeviceProperties props;
  vkGetPhysicalDeviceProperties(gpu, &props);
  tick_ns = props.limits.timestampPeriod;
  fprintf(stderr, "ofox-gpu: device %s, driver 0x%x, timestamp %.2f ns\n",
          props.deviceName, props.driverVersion, tick_ns);
  const char* ext[] = {"VK_KHR_external_memory_fd", "VK_EXT_external_memory_dma_buf",
                       "VK_EXT_image_drm_format_modifier"};
  float priority = 1;
  VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
  q.queueCount = 1; q.pQueuePriorities = &priority;
  VkDeviceCreateInfo d{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
  d.queueCreateInfoCount = 1; d.pQueueCreateInfos = &q;
  d.enabledExtensionCount = 3; d.ppEnabledExtensionNames = ext;
  CHECK(vkCreateDevice(gpu, &d, nullptr, &dev));
#define LOAD(n) n = reinterpret_cast<PFN_##n>(vkGetDeviceProcAddr(dev, #n)); \
  if (!n) { fprintf(stderr, "ofox-gpu: missing %s\n", #n); exit(1); }
  DEVICE_FUNCS(LOAD)
#undef LOAD
  vkGetDeviceQueue(dev, 0, 0, &queue);
}

static VkShaderModule shader(const uint32_t* code, size_t bytes) {
  VkShaderModuleCreateInfo c{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  c.codeSize = bytes; c.pCode = code;
  VkShaderModule m;
  CHECK(vkCreateShaderModule(dev, &c, nullptr, &m));
  return m;
}

static void setup(const Request& r) {
  width = r.width; height = r.height;
  canvas_format = r.bgra ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
  canvas = make_image(width, height, canvas_format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
      VK_IMAGE_USAGE_TRANSFER_SRC_BIT);

  VkAttachmentDescription att{};
  att.format = canvas_format; att.samples = VK_SAMPLE_COUNT_1_BIT;
  att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;  // the UI only redraws what changed
  att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
  att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
  att.initialLayout = att.finalLayout = VK_IMAGE_LAYOUT_GENERAL;
  VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_GENERAL};
  VkSubpassDescription sub{};
  sub.colorAttachmentCount = 1; sub.pColorAttachments = &ref;
  VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
  rp.attachmentCount = 1; rp.pAttachments = &att; rp.subpassCount = 1; rp.pSubpasses = &sub;
  CHECK(vkCreateRenderPass(dev, &rp, nullptr, &pass));
  VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
  fb.renderPass = pass; fb.attachmentCount = 1; fb.pAttachments = &canvas.view;
  fb.width = width; fb.height = height; fb.layers = 1;
  CHECK(vkCreateFramebuffer(dev, &fb, nullptr, &framebuffer));

  VkSamplerCreateInfo sc{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
  sc.magFilter = sc.minFilter = VK_FILTER_LINEAR;  // only kSmooth draws filter
  sc.addressModeU = sc.addressModeV = sc.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
  CHECK(vkCreateSampler(dev, &sc, nullptr, &sampler));
  VkDescriptorSetLayoutBinding bind{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1,
                                    VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
  VkDescriptorSetLayoutCreateInfo sl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
  sl.bindingCount = 1; sl.pBindings = &bind;
  CHECK(vkCreateDescriptorSetLayout(dev, &sl, nullptr, &set_layout));
  VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 4096};
  VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
  dp.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
  dp.maxSets = 4096; dp.poolSizeCount = 1; dp.pPoolSizes = &size;
  CHECK(vkCreateDescriptorPool(dev, &dp, nullptr, &set_pool));
  VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT, 0,
                            sizeof(Push)};
  VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
  pl.setLayoutCount = 1; pl.pSetLayouts = &set_layout;
  pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &range;
  CHECK(vkCreatePipelineLayout(dev, &pl, nullptr, &layout));

  VkPipelineShaderStageCreateInfo stages[2]{};
  for (auto& s : stages) { s.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO; s.pName = "main"; }
  stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
  stages[0].module = shader(quad_vert, sizeof(quad_vert));
  stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
  stages[1].module = shader(quad_frag, sizeof(quad_frag));
  VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
  // one Command per instance
  VkVertexInputBindingDescription binding{0, sizeof(Command), VK_VERTEX_INPUT_RATE_INSTANCE};
#define AT(field) uint32_t(offsetof(Command, draw) + offsetof(decltype(Command::draw), field))
  const VkVertexInputAttributeDescription attrs[] = {
      {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, AT(p)},
      {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, AT(p) + 16},
      {2, 0, VK_FORMAT_R32G32B32A32_SFLOAT, AT(color)},
      {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, AT(origin)},  // origin, then scale
      {4, 0, VK_FORMAT_R32G32B32A32_SINT, AT(clip)},
      {5, 0, VK_FORMAT_R32_UINT, AT(flags)}};
#undef AT
  vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &binding;
  vi.vertexAttributeDescriptionCount = 6; vi.pVertexAttributeDescriptions = attrs;
  VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
  ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
  VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
  vp.viewportCount = vp.scissorCount = 1;
  VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
  rs.polygonMode = VK_POLYGON_MODE_FILL; rs.cullMode = VK_CULL_MODE_NONE; rs.lineWidth = 1;
  VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
  ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
  VkDynamicState dynamic[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
  VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
  dy.dynamicStateCount = 2; dy.pDynamicStates = dynamic;
  for (int blend = 0; blend < 2; ++blend) {
    VkPipelineColorBlendAttachmentState a{};
    a.blendEnable = blend;
    a.srcColorBlendFactor = a.srcAlphaBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    a.dstColorBlendFactor = a.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    a.colorWriteMask = 0xf;
    VkPipelineColorBlendStateCreateInfo bs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    bs.attachmentCount = 1; bs.pAttachments = &a;
    VkGraphicsPipelineCreateInfo g{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    g.stageCount = 2; g.pStages = stages; g.pVertexInputState = &vi; g.pInputAssemblyState = &ia;
    g.pViewportState = &vp; g.pRasterizationState = &rs; g.pMultisampleState = &ms;
    g.pColorBlendState = &bs; g.pDynamicState = &dy; g.layout = layout; g.renderPass = pass;
    CHECK(vkCreateGraphicsPipelines(dev, VK_NULL_HANDLE, 1, &g, nullptr, &pipelines[blend]));
  }

  for (int i = 0; i < 2; ++i) scanout[i] = import_scanout(kBufferFd + i, r.pitch);
  zero_copy = r.dmabuf && import_arena(staging);
  if (!zero_copy) staging = make_buffer(kArenaBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  fprintf(stderr, "ofox-gpu: uploads are %s\n", zero_copy ? "zero-copy" : "copied");
  readback = make_buffer(static_cast<VkDeviceSize>(width) * height * 4,
                         VK_BUFFER_USAGE_TRANSFER_DST_BIT);
  instances = make_buffer(kCmdBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
  VkCommandPoolCreateInfo cp{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
  cp.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
  VkCommandPool pool;
  CHECK(vkCreateCommandPool(dev, &cp, nullptr, &pool));
  VkCommandBufferAllocateInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
  cbi.commandPool = pool; cbi.commandBufferCount = 1;
  CHECK(vkAllocateCommandBuffers(dev, &cbi, &cb));
  VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  CHECK(vkCreateFence(dev, &fc, nullptr, &fence));
  VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
  qp.queryType = VK_QUERY_TYPE_TIMESTAMP; qp.queryCount = 3;
  CHECK(vkCreateQueryPool(dev, &qp, nullptr, &queries));
  // 1x1 texture bound for solid draws.
  Image& blank = textures[0] = make_image(1, 1, VK_FORMAT_R8_UNORM,
      VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
  make_set(blank);
}

static VkBufferImageCopy region(uint32_t w, uint32_t h, VkDeviceSize offset) {
  VkBufferImageCopy c{};
  c.bufferOffset = offset;
  c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
  c.imageExtent = {w, h, 1};
  return c;
}

static void frame(const Request& r, uint8_t* arena) {
  static bool started = false;
  VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  const double t_start = now_ms();
  unsigned passes = 0, calls = 0, early = 0, late = 0;
  int copy_w = 0, copy_h = 0;
  CHECK(vkBeginCommandBuffer(cb, &begin));
  auto stamp = [&](uint32_t i) {
    if (r.log) vkCmdWriteTimestamp(cb, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, queries, i);
  };
  if (r.log) vkCmdResetQueryPool(cb, queries, 0, 3);
  stamp(0);
  Image& blank = textures[0];
  if (!started) {
    barrier(canvas.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    barrier(blank.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    started = true;
  }
  bool inside = false;
  int pipeline = -1;
  VkDescriptorSet bound = VK_NULL_HANDLE;
  uint32_t filled = 0, first = 0;  // instances written, start of the open run
  auto flush = [&] {
    if (filled > first) { vkCmdDraw(cb, 4, filled - first, 0, first); ++calls; }
    first = filled;
  };
  auto end_pass = [&] { if (inside) { flush(); vkCmdEndRenderPass(cb); } inside = false; };
  auto upload = [&](const Command& c) {
    const auto& u = c.upload;
    const size_t bytes = static_cast<size_t>(u.width) * u.height * (u.format == kA8 ? 1 : 4);
    if (!c.texture || u.offset < kCmdBytes || u.offset + bytes > kArenaBytes) exit(1);
    if (!zero_copy) memcpy(staging.map + u.offset, arena + u.offset, bytes);
    const uint32_t w = u.full_w ? u.full_w : u.width, h = u.full_h ? u.full_h : u.height;
    const VkFormat f = u.format == kA8 ? VK_FORMAT_R8_UNORM
        : u.format == kBGRA ? VK_FORMAT_B8G8R8A8_UNORM : VK_FORMAT_R8G8B8A8_UNORM;
    auto it = textures.find(c.texture);
    if (it != textures.end() && (it->second.width != w || it->second.height != h ||
                                 it->second.format != u.format)) {
      doomed.push_back(it->second); textures.erase(it); it = textures.end();
    }
    if (it == textures.end()) {
      Image n = make_image(w, h, f, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
      n.format = u.format;
      make_set(n);
      it = textures.emplace(c.texture, n).first;
    }
    Image& t = it->second;
    barrier(t.image, t.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy copy = region(u.width, u.height, u.offset);
    copy.imageOffset = {int32_t(u.x), int32_t(u.y), 0};
    vkCmdCopyBufferToImage(cb, staging.buffer, t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    t.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier(t.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, t.layout);
  };

  const Command* list = reinterpret_cast<const Command*>(arena);
  const size_t count = std::min<size_t>(r.commands, kCmdBytes / sizeof(Command));
  // First: every upload that no earlier draw depends on, so it cannot split the
  // render pass. Atlas regions are never rewritten within a batch.
  std::unordered_set<uint32_t> drawn;
  std::vector<bool> done(count);
  Box bounds;
  for (size_t i = 0; i < count; ++i) {
    const Command& c = list[i];
    if (c.cmd == Cmd::kDraw) {
      drawn.insert(c.texture);
      bounds.add({c.draw.clip[0], c.draw.clip[1], c.draw.clip[2], c.draw.clip[3]});
    } else if (c.cmd == Cmd::kUpload && (c.texture == 2 || !drawn.count(c.texture))) {
      upload(c);
      ++early;
      done[i] = true;
    }
  }
  damage.add(bounds);
  const std::vector<bool> hidden = hidden_draws(list, count,
      [](uint32_t id) { return textures.count(id) != 0; });
  Command* out_list = reinterpret_cast<Command*>(instances.map);
  for (size_t i = 0; i < count; ++i) {
    const Command& c = list[i];
    if (c.cmd == Cmd::kFree) {
      auto it = textures.find(c.texture);
      if (it != textures.end() && c.texture) { doomed.push_back(it->second); textures.erase(it); }
    } else if (c.cmd == Cmd::kUpload && !done[i]) {
      end_pass();
      upload(c);
      ++late;
    } else if (c.cmd == Cmd::kDraw) {
      if (hidden[i]) continue;
      auto it = textures.find(c.texture);
      if (it == textures.end() || bounds.empty()) continue;
      if (!inside) {
        VkRenderPassBeginInfo rb{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        rb.renderPass = pass; rb.framebuffer = framebuffer;
        // only what this batch touches is loaded and stored
        rb.renderArea = {{bounds.x0, bounds.y0},
                         {uint32_t(bounds.x1 - bounds.x0), uint32_t(bounds.y1 - bounds.y0)}};
        vkCmdBeginRenderPass(cb, &rb, VK_SUBPASS_CONTENTS_INLINE);
        ++passes;
        VkViewport v{0, 0, float(width), float(height), 0, 1};
        vkCmdSetViewport(cb, 0, 1, &v);
        vkCmdSetScissor(cb, 0, 1, &rb.renderArea);
        const VkDeviceSize zero = 0;
        vkCmdBindVertexBuffers(cb, 0, 1, &instances.buffer, &zero);
        const Push p{{float(width), float(height)}};
        vkCmdPushConstants(cb, layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(p), &p);
        inside = true;
      }
      const int blend = opaque(c) ? 0 : 1;  // blending reads the canvas back
      if (blend != pipeline || it->second.set != bound) flush();
      if (blend != pipeline)
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines[pipeline = blend]);
      if (it->second.set != bound) {
        bound = it->second.set;
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &bound, 0, nullptr);
      }
      out_list[filled++] = c;
    }
  }
  end_pass();
  stamp(1);

  if (r.present == 0 || r.present == 1) {
    const int n = r.present;
    Image& out = scanout[n];
    // The two buffers alternate, so each needs this frame's and the last frame's changes.
    Box box = damage;
    box.add(previous);
    if (!scanout_used[n] || stale[n]) box = {0, 0, int(width), int(height)};
    barrier(out.image, scanout_used[n] ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED,
            VK_IMAGE_LAYOUT_GENERAL, scanout_used[n] ? VK_QUEUE_FAMILY_EXTERNAL : VK_QUEUE_FAMILY_IGNORED,
            scanout_used[n] ? 0 : VK_QUEUE_FAMILY_IGNORED);
    if (r.slide) {
      if (!kept.image) {
        kept = make_image(width, height, canvas_format,
                          VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT);
        barrier(kept.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
      }
      auto copy = [&](VkImage from, VkImage to, int sx, int dx, int w) {
        if (w <= 0) return;
        VkImageCopy c{};
        c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        c.srcOffset = {sx, 0, 0}; c.dstOffset = {dx, 0, 0};
        c.extent = {uint32_t(w), height, 1};
        vkCmdCopyImage(cb, from, VK_IMAGE_LAYOUT_GENERAL, to, VK_IMAGE_LAYOUT_GENERAL, 1, &c);
      };
      if (r.grab) {  // the other buffer is on screen and still shows the old page
        Image& front = scanout[1 - n];
        barrier(front.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_QUEUE_FAMILY_EXTERNAL, 0);
        copy(front.image, kept.image, 0, 0, int(width));
        barrier(front.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 0, VK_QUEUE_FAMILY_EXTERNAL);
        barrier(kept.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
      }
      barrier(canvas.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
      const int W = int(width), in = std::min(std::abs(r.slide), W);
      // the page on top moves the whole way, the one below it 30% of that
      if (r.slide > 0) {  // the new page comes in over the old one
        copy(kept.image, out.image, in * 3 / 10, 0, W - in);
        copy(canvas.image, out.image, 0, W - in, in);
      } else {            // back: the old page leaves and uncovers the new one
        copy(kept.image, out.image, 0, in, W - in);
        copy(canvas.image, out.image, (W - in) * 3 / 10, 0, in);
      }
    } else if (!box.empty()) {
      VkImageCopy c{};
      c.srcSubresource = c.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      c.srcOffset = c.dstOffset = {box.x0, box.y0, 0};
      c.extent = {uint32_t(box.x1 - box.x0), uint32_t(box.y1 - box.y0), 1};
      copy_w = box.x1 - box.x0; copy_h = box.y1 - box.y0;
      vkCmdCopyImage(cb, canvas.image, VK_IMAGE_LAYOUT_GENERAL, out.image,
                     VK_IMAGE_LAYOUT_GENERAL, 1, &c);
    }
    barrier(out.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, 0, VK_QUEUE_FAMILY_EXTERNAL);
    scanout_used[n] = true;
    stale[n] = r.slide != 0;
    previous = damage;
    damage = Box{};
  }
  if (r.readback) {
    barrier(canvas.image, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL);
    const VkBufferImageCopy copy = region(width, height, 0);
    vkCmdCopyImageToBuffer(cb, canvas.image, VK_IMAGE_LAYOUT_GENERAL, readback.buffer, 1, &copy);
  }
  stamp(2);
  CHECK(vkEndCommandBuffer(cb));
  const double t_recorded = now_ms();
  VkSubmitInfo s{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  s.commandBufferCount = 1; s.pCommandBuffers = &cb;
  CHECK(vkQueueSubmit(queue, 1, &s, fence));
  CHECK(vkWaitForFences(dev, 1, &fence, VK_TRUE, 1500000000ull));
  CHECK(vkResetFences(dev, 1, &fence));
  if (r.log) {
    const double t_done = now_ms();
    uint64_t t[3] = {};
    double draw = -1, copy = -1;  // -1: no timestamps
    if (vkGetQueryPoolResults(dev, queries, 0, 3, sizeof(t), t, sizeof(t[0]),
                              VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT) == VK_SUCCESS) {
      draw = (t[1] - t[0]) * tick_ns * 1e-6;
      copy = (t[2] - t[1]) * tick_ns * 1e-6;
    }
    fprintf(stderr, "ofgpu-worker: #%u record %.2f ms, submit+wait %.2f ms, gpu draw %.2f ms, "
            "gpu copy %.2f ms, passes %u, draw calls %u, uploads %u early %u mid-pass, "
            "copy %dx%d, textures %zu\n", r.log, t_recorded - t_start, t_done - t_recorded,
            draw, copy, passes, calls, early, late, copy_w, copy_h, textures.size());
  }
  for (Image& t : doomed) {
    vkFreeDescriptorSets(dev, set_pool, 1, &t.set);
    vkDestroyImageView(dev, t.view, nullptr);
    vkDestroyImage(dev, t.image, nullptr);
    vkFreeMemory(dev, t.mem, nullptr);
  }
  doomed.clear();
  if (r.readback)
    memcpy(arena + kCmdBytes, readback.map, static_cast<size_t>(width) * height * 4);
}

int main(int argc, char** argv) {
  if (argc != 2) return 2;
  void* m = mmap(nullptr, kArenaBytes, PROT_READ | PROT_WRITE, MAP_SHARED, kArenaFd, 0);
  if (m == MAP_FAILED) return 1;
  uint8_t* arena = static_cast<uint8_t*>(m);
  bool ready = false;
  Request r;
  for (;;) {
    ssize_t n = recv(kSockFd, &r, sizeof(r), 0);
    if (n < 0 && errno == EINTR) continue;
    if (n != sizeof(r) || r.magic != kMagic || r.op == uint32_t(Op::kQuit)) return 0;
    if (r.op == uint32_t(Op::kInit) && !ready) {
      if (!r.width || !r.height || size_t(r.width) * r.height * 4 > kArenaBytes - kCmdBytes) return 1;
      device(argv[1]);
      setup(r);
      ready = true;
    } else if (r.op == uint32_t(Op::kSubmit) && ready) {
      frame(r, arena);
    } else {
      return 1;
    }
    Reply reply{kMagic, 1};
    if (send(kSockFd, &reply, sizeof(reply), MSG_NOSIGNAL) != sizeof(reply)) return 0;
  }
}
