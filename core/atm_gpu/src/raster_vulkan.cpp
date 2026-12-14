#if defined(ATM_GPU_VULKAN)
// raster.hpp on Vulkan: one graphics pipeline for triangles and one for lines, dynamic rendering (Vulkan 1.3, no render
// passes), three targets (colour RGBA8, the object ID as R32_UINT, depth D32) made once per size, and one mapped buffer
// they are copied into. A render is recorded, sent, waited for and read back in one call.
#include "atm/gpu/raster.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>

#include "atm/base/profiler.hpp"
#include "vulkan_shared.hpp"

namespace atm::gpu {
namespace {

const uint32_t kVertexSpirv[] = { // a mesh's vertices into the camera's picture
#include "raster_vs.spv.inc"
};
const uint32_t kFragmentSpirv[] = { // its colour, lit, and its ID
#include "raster_fs.spv.inc"
};

// The shaders' push constants: 160 bytes (more than the 128 every device has; desktop GPUs have 256, checked at create).
struct PushBlock {
  float view_projection[16];
  float model[16];
  float color[4];
  uint32_t info[4]; // the object ID, 1 when lit
};
static_assert(sizeof(PushBlock) == 160);

constexpr VkFormat kColorFormat = VK_FORMAT_R8G8B8A8_UNORM, kIdFormat = VK_FORMAT_R32_UINT, kDepthFormat = VK_FORMAT_D32_SFLOAT;
constexpr int kMaxSide = 8192;

struct MeshGpu {
  Buffer positions, normals, indices;
  uint32_t count = 0; // indices when indexed, else vertices
  bool indexed = false, lines = false;
};

struct Target {
  VkImage image = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
};

// The mesh as it is sent: every triangle gets a normal when the mesh has none (its vertices are split per triangle), and
// lines get zero normals (they are drawn without light, but the pipeline reads a normal for every vertex).
Result<void> prepare(const MeshData &in, std::vector<float> &pos, std::vector<float> &nrm, std::vector<uint32_t> &idx) {
  if (in.positions.size() % 3 != 0)
    return fail(ErrorCode::InvalidArgument, "G_MESH", "A mesh's positions must come three numbers (x, y, z) to a vertex.");
  const size_t vertices = in.positions.size() / 3;
  if (!in.normals.empty() && in.normals.size() != in.positions.size())
    return fail(ErrorCode::InvalidArgument, "G_MESH", "A mesh needs one normal for each vertex, or none.");
  for (const uint32_t i : in.indices)
    if (i >= vertices)
      return fail(ErrorCode::InvalidArgument, "G_MESH", "A mesh's index " + std::to_string(i) + " is past its " + std::to_string(vertices) + " vertices.");
  if (in.lines || !in.normals.empty()) {
    pos = in.positions;
    nrm = in.normals.empty() ? std::vector<float>(in.positions.size(), 0.0f) : in.normals;
    idx = in.indices;
    return {};
  }
  const size_t corners = in.indices.empty() ? vertices : in.indices.size();
  pos.clear();
  nrm.clear();
  idx.clear();
  pos.reserve(corners * 3);
  nrm.reserve(corners * 3);
  for (size_t t = 0; t + 3 <= corners; t += 3) {
    float p[3][3];
    for (int k = 0; k < 3; ++k) {
      const size_t v = in.indices.empty() ? t + size_t(k) : in.indices[t + size_t(k)];
      for (int c = 0; c < 3; ++c)
        p[k][c] = in.positions[v * 3 + size_t(c)];
    }
    const float ax = p[1][0] - p[0][0], ay = p[1][1] - p[0][1], az = p[1][2] - p[0][2];
    const float bx = p[2][0] - p[0][0], by = p[2][1] - p[0][1], bz = p[2][2] - p[0][2];
    float nx = ay * bz - az * by, ny = az * bx - ax * bz, nz = ax * by - ay * bx;
    const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
    if (len > 0.0f)
      nx /= len, ny /= len, nz /= len;
    for (int k = 0; k < 3; ++k) {
      for (int c = 0; c < 3; ++c)
        pos.push_back(p[k][c]);
      nrm.insert(nrm.end(), {nx, ny, nz});
    }
  }
  return {};
}

} // namespace

struct Raster::Impl {
  Vulkan *vk = nullptr;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkShaderModule vertex = VK_NULL_HANDLE, fragment = VK_NULL_HANDLE;
  VkPipeline triangles = VK_NULL_HANDLE, lines = VK_NULL_HANDLE;
  std::map<uint64_t, MeshGpu> meshes;
  Target color, ids, depth;
  int width = 0, height = 0;
  Buffer readback;

  ~Impl() {
    if (!vk || !vk->device)
      return;
    vkDeviceWaitIdle(vk->device);
    for (auto &[key, m] : meshes)
      free_mesh(m);
    free_targets();
    vk->release(readback);
    if (triangles)
      vkDestroyPipeline(vk->device, triangles, nullptr);
    if (lines)
      vkDestroyPipeline(vk->device, lines, nullptr);
    if (vertex)
      vkDestroyShaderModule(vk->device, vertex, nullptr);
    if (fragment)
      vkDestroyShaderModule(vk->device, fragment, nullptr);
    if (layout)
      vkDestroyPipelineLayout(vk->device, layout, nullptr);
    if (pool)
      vkDestroyCommandPool(vk->device, pool, nullptr);
  }

  void free_mesh(MeshGpu &m) {
    vk->release(m.positions);
    vk->release(m.normals);
    vk->release(m.indices);
  }

  void free_target(Target &t) {
    if (t.view)
      vkDestroyImageView(vk->device, t.view, nullptr);
    if (t.image)
      vkDestroyImage(vk->device, t.image, nullptr);
    if (t.memory)
      vkFreeMemory(vk->device, t.memory, nullptr);
    t = {};
  }
  void free_targets() {
    free_target(color);
    free_target(ids);
    free_target(depth);
    width = height = 0;
  }

  Result<void> init(Vulkan &v) {
    vk = &v;
    if (!v.graphics)
      return fail(ErrorCode::EncoderUnavailable, "G_NO_QUEUE", "The GPU's queue does not draw (it computes only), so 3D cannot be drawn on it.");
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(v.physical, &props);
    if (props.limits.maxPushConstantsSize < sizeof(PushBlock))
      return fail(ErrorCode::EncoderUnavailable, "G_GPU_LIMIT",
                  "The GPU allows " + std::to_string(props.limits.maxPushConstantsSize) + " bytes of push constants; drawing 3D needs " + std::to_string(sizeof(PushBlock)) + ".");

    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = v.family;
    VK_TRY("vkCreateCommandPool", vkCreateCommandPool(v.device, &pi, nullptr, &pool));
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VK_TRY("vkAllocateCommandBuffers", vkAllocateCommandBuffers(v.device, &cai, &cmd));

    VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(PushBlock)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &range;
    VK_TRY("vkCreatePipelineLayout", vkCreatePipelineLayout(v.device, &pli, nullptr, &layout));
    VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smi.codeSize = sizeof kVertexSpirv;
    smi.pCode = kVertexSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(v.device, &smi, nullptr, &vertex));
    smi.codeSize = sizeof kFragmentSpirv;
    smi.pCode = kFragmentSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(v.device, &smi, nullptr, &fragment));
    ATM_CHECK(make_pipeline(false, triangles));
    ATM_CHECK(make_pipeline(true, lines));
    return {};
  }

  Result<void> make_pipeline(bool line_list, VkPipeline &out) {
    VkPipelineShaderStageCreateInfo stages[2]{{VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}};
    stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vertex;
    stages[0].pName = "main";
    stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = fragment;
    stages[1].pName = "main";
    const VkVertexInputBindingDescription bindings[2] = {{0, 12, VK_VERTEX_INPUT_RATE_VERTEX}, {1, 12, VK_VERTEX_INPUT_RATE_VERTEX}};
    const VkVertexInputAttributeDescription attributes[2] = {{0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0}, {1, 1, VK_FORMAT_R32G32B32_SFLOAT, 0}};
    VkPipelineVertexInputStateCreateInfo input{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    input.vertexBindingDescriptionCount = 2;
    input.pVertexBindingDescriptions = bindings;
    input.vertexAttributeDescriptionCount = 2;
    input.pVertexAttributeDescriptions = attributes;
    VkPipelineInputAssemblyStateCreateInfo assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = line_list ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = 1;
    viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = VK_POLYGON_MODE_FILL;
    raster.cullMode = VK_CULL_MODE_NONE; // a mesh's winding is not trusted
    raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo depth_state{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth_state.depthTestEnable = VK_TRUE;
    depth_state.depthWriteEnable = VK_TRUE;
    depth_state.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL; // lines on a face drawn after it still show
    VkPipelineColorBlendAttachmentState blend[2]{};
    // Both alike (unlike masks need the independentBlend feature): the ID target has only R, and writing the others does nothing.
    // Neither is blended (an integer target cannot be).
    for (VkPipelineColorBlendAttachmentState &b : blend)
      b.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blending{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blending.attachmentCount = 2;
    blending.pAttachments = blend;
    const VkDynamicState dynamic_states[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates = dynamic_states;
    const VkFormat formats[2] = {kColorFormat, kIdFormat};
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 2;
    rendering.pColorAttachmentFormats = formats;
    rendering.depthAttachmentFormat = kDepthFormat;
    VkGraphicsPipelineCreateInfo gpi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    gpi.pNext = &rendering;
    gpi.stageCount = 2;
    gpi.pStages = stages;
    gpi.pVertexInputState = &input;
    gpi.pInputAssemblyState = &assembly;
    gpi.pViewportState = &viewport;
    gpi.pRasterizationState = &raster;
    gpi.pMultisampleState = &multisample;
    gpi.pDepthStencilState = &depth_state;
    gpi.pColorBlendState = &blending;
    gpi.pDynamicState = &dynamic;
    gpi.layout = layout;
    VK_TRY("vkCreateGraphicsPipelines", vkCreateGraphicsPipelines(vk->device, VK_NULL_HANDLE, 1, &gpi, nullptr, &out));
    return {};
  }

  Result<void> make_target(Target &t, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, int w, int h) {
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType = VK_IMAGE_TYPE_2D;
    ii.format = format;
    ii.extent = {uint32_t(w), uint32_t(h), 1};
    ii.mipLevels = 1;
    ii.arrayLayers = 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling = VK_IMAGE_TILING_OPTIMAL;
    ii.usage = usage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    ii.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VK_TRY("vkCreateImage", vkCreateImage(vk->device, &ii, nullptr, &t.image));
    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(vk->device, t.image, &req);
    const int type = vk->memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type < 0)
      return fail(ErrorCode::EncoderUnavailable, "G_MEMORY", "Vulkan: no device memory for a drawing target.");
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = uint32_t(type);
    VK_TRY("vkAllocateMemory", vkAllocateMemory(vk->device, &ai, nullptr, &t.memory));
    VK_TRY("vkBindImageMemory", vkBindImageMemory(vk->device, t.image, t.memory, 0));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = t.image;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = format;
    vi.subresourceRange = {aspect, 0, 1, 0, 1};
    VK_TRY("vkCreateImageView", vkCreateImageView(vk->device, &vi, nullptr, &t.view));
    return {};
  }

  Result<void> ensure_targets(int w, int h) {
    if (w == width && h == height && color.image)
      return {};
    vkDeviceWaitIdle(vk->device);
    free_targets();
    ATM_CHECK(make_target(color, kColorFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, w, h));
    ATM_CHECK(make_target(ids, kIdFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, w, h));
    ATM_CHECK(make_target(depth, kDepthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, w, h));
    width = w;
    height = h;
    return {};
  }
};

namespace {

VkImageMemoryBarrier2 image_barrier(VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 src_stage,
                                    VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
  VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
  b.srcStageMask = src_stage;
  b.srcAccessMask = src_access;
  b.dstStageMask = dst_stage;
  b.dstAccessMask = dst_access;
  b.oldLayout = from;
  b.newLayout = to;
  b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
  b.image = image;
  b.subresourceRange = {aspect, 0, 1, 0, 1};
  return b;
}

} // namespace

Result<std::unique_ptr<Raster>> Raster::create(int device) {
  ATM_PROFILE_SCOPE("gpu.raster.create");
  ATM_TRY(std::unique_ptr<Context> context, Context::create(device));
  auto self = std::unique_ptr<Raster>(new Raster());
  self->context_ = std::move(context);
  self->impl_ = std::make_unique<Impl>();
  ATM_CHECK(self->impl_->init(vulkan_of(*self->context_->impl_)));
  return self;
}

Raster::~Raster() { impl_.reset(); } // before the device goes, with context_
const Info &Raster::info() const { return context_->info(); }

Result<void> Raster::set_mesh(uint64_t key, const MeshData &mesh) {
  ATM_PROFILE_SCOPE("gpu.raster.set_mesh");
  std::vector<float> pos, nrm;
  std::vector<uint32_t> idx;
  ATM_CHECK(prepare(mesh, pos, nrm, idx));
  Vulkan &vk = *impl_->vk;
  forget(key);
  MeshGpu m;
  m.lines = mesh.lines;
  m.indexed = !idx.empty();
  m.count = uint32_t(m.indexed ? idx.size() : pos.size() / 3);
  // Host memory the GPU reads directly (device-local too where the GPU offers it): a layout scene is small.
  const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
  if (!pos.empty()) {
    ATM_CHECK(vk.ensure(m.positions, pos.size() * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, host, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
    std::memcpy(m.positions.mapped, pos.data(), pos.size() * sizeof(float));
    ATM_CHECK(vk.ensure(m.normals, nrm.size() * sizeof(float), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, host, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
    std::memcpy(m.normals.mapped, nrm.data(), nrm.size() * sizeof(float));
  }
  if (m.indexed) {
    ATM_CHECK(vk.ensure(m.indices, idx.size() * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, host, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
    std::memcpy(m.indices.mapped, idx.data(), idx.size() * sizeof(uint32_t));
  }
  if (pos.empty())
    m.count = 0;
  impl_->meshes[key] = m;
  return {};
}

void Raster::forget(uint64_t key) {
  const auto it = impl_->meshes.find(key);
  if (it == impl_->meshes.end())
    return;
  impl_->free_mesh(it->second); // no render is in flight: render() waits for its work before it returns
  impl_->meshes.erase(it);
}

bool Raster::has_mesh(uint64_t key) const { return impl_->meshes.count(key) > 0; }

Result<void> Raster::render(const RasterView &view, const std::vector<DrawItem> &items, RasterOut &out, Timing *timing) {
  ATM_PROFILE_SCOPE("gpu.raster.render");
  const auto start = std::chrono::steady_clock::now();
  const int W = view.width, H = view.height;
  if (W <= 0 || H <= 0 || W > kMaxSide || H > kMaxSide)
    return fail(ErrorCode::InvalidArgument, "G_SIZE", "A 3D picture must be 1 to " + std::to_string(kMaxSide) + " pixels each way, not " + std::to_string(W) + " x " + std::to_string(H) + ".");
  Impl &m = *impl_;
  Vulkan &vk = *m.vk;
  ATM_CHECK(m.ensure_targets(W, H));
  const VkDeviceSize plane = VkDeviceSize(W) * VkDeviceSize(H) * 4;
  ATM_CHECK(vk.ensure(m.readback, plane * 3, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                      VK_MEMORY_PROPERTY_HOST_CACHED_BIT));

  VK_TRY("vkResetCommandBuffer", vkResetCommandBuffer(m.cmd, 0));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VK_TRY("vkBeginCommandBuffer", vkBeginCommandBuffer(m.cmd, &bi));

  // The targets are drawn from scratch every time: their old contents do not matter.
  {
    const VkImageMemoryBarrier2 to_draw[3] = {
        image_barrier(m.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT),
        image_barrier(m.ids.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT),
        image_barrier(m.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, 0,
                      VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT,
                      VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT)};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 3;
    dep.pImageMemoryBarriers = to_draw;
    vkCmdPipelineBarrier2(m.cmd, &dep);
  }

  VkRenderingAttachmentInfo colors[2]{{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, {VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}};
  colors[0].imageView = m.color.view;
  colors[1].imageView = m.ids.view;
  for (VkRenderingAttachmentInfo &a : colors) {
    a.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    a.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    a.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  }
  for (int i = 0; i < 4; ++i)
    colors[0].clearValue.color.float32[i] = view.clear[size_t(i)];
  colors[1].clearValue.color.uint32[0] = 0; // the background's ID
  VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
  depth.imageView = m.depth.view;
  depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
  depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
  depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
  depth.clearValue.depthStencil = {1.0f, 0};
  VkRenderingInfo ri{VK_STRUCTURE_TYPE_RENDERING_INFO};
  ri.renderArea = {{0, 0}, {uint32_t(W), uint32_t(H)}};
  ri.layerCount = 1;
  ri.colorAttachmentCount = 2;
  ri.pColorAttachments = colors;
  ri.pDepthAttachment = &depth;
  vkCmdBeginRendering(m.cmd, &ri);
  const VkViewport viewport{0.0f, 0.0f, float(W), float(H), 0.0f, 1.0f};
  const VkRect2D scissor{{0, 0}, {uint32_t(W), uint32_t(H)}};
  vkCmdSetViewport(m.cmd, 0, 1, &viewport);
  vkCmdSetScissor(m.cmd, 0, 1, &scissor);

  const Mat4 view_projection = view.projection * view.view;
  VkPipeline bound = VK_NULL_HANDLE;
  for (const DrawItem &item : items) {
    const auto it = m.meshes.find(item.mesh);
    if (it == m.meshes.end() || it->second.count == 0)
      continue;
    const MeshGpu &mesh = it->second;
    const VkPipeline want = mesh.lines ? m.lines : m.triangles;
    if (want != bound) {
      vkCmdBindPipeline(m.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, want);
      bound = want;
    }
    PushBlock push{};
    std::memcpy(push.view_projection, view_projection.m.data(), sizeof push.view_projection);
    std::memcpy(push.model, item.model.m.data(), sizeof push.model);
    for (int i = 0; i < 4; ++i)
      push.color[i] = item.color[size_t(i)];
    push.info[0] = item.id;
    push.info[1] = item.lit && !mesh.lines ? 1u : 0u;
    vkCmdPushConstants(m.cmd, m.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof push, &push);
    const VkBuffer buffers[2] = {mesh.positions.buffer, mesh.normals.buffer};
    const VkDeviceSize offsets[2] = {0, 0};
    vkCmdBindVertexBuffers(m.cmd, 0, 2, buffers, offsets);
    // A part: corners first..first+count. A mesh drawn flat was split per triangle in order, so its corners are its vertices.
    const uint32_t first = std::min(item.first, mesh.count);
    const uint32_t count = item.count == 0 ? mesh.count - first : std::min(item.count, mesh.count - first);
    if (count == 0)
      continue;
    if (mesh.indexed) {
      vkCmdBindIndexBuffer(m.cmd, mesh.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
      vkCmdDrawIndexed(m.cmd, count, 1, first, 0, 0);
    } else {
      vkCmdDraw(m.cmd, count, 1, first, 0);
    }
  }
  vkCmdEndRendering(m.cmd);

  // Into the mapped buffer: the colour, then the IDs, then the depth (each 4 bytes a pixel).
  {
    const VkImageMemoryBarrier2 to_copy[3] = {
        image_barrier(m.color.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT),
        image_barrier(m.ids.image, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT),
        image_barrier(m.depth.image, VK_IMAGE_ASPECT_DEPTH_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                      VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT)};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 3;
    dep.pImageMemoryBarriers = to_copy;
    vkCmdPipelineBarrier2(m.cmd, &dep);
  }
  const auto copy = [&](const Target &t, VkImageAspectFlags aspect, VkDeviceSize offset) {
    VkBufferImageCopy region{};
    region.bufferOffset = offset;
    region.imageSubresource = {aspect, 0, 0, 1};
    region.imageExtent = {uint32_t(W), uint32_t(H), 1};
    vkCmdCopyImageToBuffer(m.cmd, t.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, m.readback.buffer, 1, &region);
  };
  copy(m.color, VK_IMAGE_ASPECT_COLOR_BIT, 0);
  if (out.want_ids)
    copy(m.ids, VK_IMAGE_ASPECT_COLOR_BIT, plane);
  if (out.want_depth)
    copy(m.depth, VK_IMAGE_ASPECT_DEPTH_BIT, plane * 2);
  {
    VkMemoryBarrier2 to_host{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    to_host.srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT;
    to_host.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    to_host.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    to_host.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &to_host;
    vkCmdPipelineBarrier2(m.cmd, &dep);
  }
  VK_TRY("vkEndCommandBuffer", vkEndCommandBuffer(m.cmd));
  ATM_CHECK(vk.submit(vk.queue, m.cmd));
  ATM_CHECK(vk.wait(vk.submitted));

  const auto read = std::chrono::steady_clock::now();
  const auto *bytes = static_cast<const uint8_t *>(m.readback.mapped);
  const size_t pixels = size_t(W) * size_t(H);
  out.width = W;
  out.height = H;
  out.rgba.resize(pixels * 4);
  std::memcpy(out.rgba.data(), bytes, pixels * 4);
  if (out.want_ids) {
    out.ids.resize(pixels);
    std::memcpy(out.ids.data(), bytes + plane, pixels * 4);
  } else {
    out.ids.clear();
  }
  if (out.want_depth) {
    out.depth.resize(pixels);
    std::memcpy(out.depth.data(), bytes + plane * 2, pixels * 4);
  } else {
    out.depth.clear();
  }
  if (timing) {
    const auto end = std::chrono::steady_clock::now();
    *timing = {};
    timing->download_us = std::chrono::duration<double, std::micro>(end - read).count();
    timing->total_us = std::chrono::duration<double, std::micro>(end - start).count();
  }
  return {};
}

} // namespace atm::gpu

#endif
