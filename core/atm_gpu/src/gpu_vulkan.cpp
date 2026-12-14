#if defined(ATM_GPU_VULKAN)
// The Vulkan compute path (ADR-009). One device, one queue, one command buffer reused for every call, and buffers that
// grow to the largest picture seen and are then kept: a call allocates nothing.
//
// A picture goes CPU -> mapped upload buffer -> device buffer A, the passes ping-pong between A and B on the device,
// and A -> mapped download buffer (host-cached, so the CPU reads it fast) -> CPU.

#include "atm/gpu/gpu.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <vector>

#include "atm/base/profiler.hpp"
#include "atm/gpu/video.hpp"
#include "vulkan_shared.hpp"

namespace atm::gpu {
namespace {

const uint32_t kBoxSpirv[] = { // one pass along columns (or rows) with a running sum
#include "box.spv.inc"
};
const uint32_t kRowsSpirv[] = { // the three horizontal passes of a row at once, in shared memory
#include "box_rows.spv.inc"
};
const uint32_t kPixelsSpirv[] = { // the per-pixel effects (grade tables, vignette, grain, sharpen's mix)
#include "pixels.spv.inc"
};
const uint32_t kDrawSpirv[] = { // a decoded picture drawn into a frame
#include "draw.spv.inc"
};
const uint32_t kMixSpirv[] = { // a frame's mixes: a clip's coverage, a clip or an adjustment layer put over the frame
#include "mix.spv.inc"
};
const uint32_t kPlaceSpirv[] = { // a picture or a text mask placed anywhere on a frame
#include "place.spv.inc"
};
const uint32_t kTransitionSpirv[] = { // two clips mixed by a transition
#include "transition.spv.inc"
};
const uint32_t kHalfSpirv[] = { // a picture halved before it is drawn much smaller
#include "half.spv.inc"
};
const uint32_t kChromaSpirv[] = { // the chroma key's four steps
#include "chroma.spv.inc"
};
constexpr uint32_t kMaxRowBytes = 8192; // box_rows.comp holds a row of up to this many bytes in shared memory

using Clock = std::chrono::steady_clock;
double us_since(Clock::time_point t0) { return std::chrono::duration<double, std::micro>(Clock::now() - t0).count(); }

// The push constants of box_rows.comp, in its order.
struct RowsPass {
  uint32_t offset, stride, bytes, ch;
  int32_t r;
  uint32_t shift, magic;
};

// ceil(2^32 / w): with it, (x * magic) >> 32 is x / w exactly for every x a box sum can be (x <= 256 w) while w < 4096.
uint32_t magic_for(int r) {
  const uint64_t w = uint64_t(2 * r + 1);
  return w < 4096 ? uint32_t(((uint64_t(1) << 32) + w - 1) / w) : 0u;
}

// The push constants of pixels.comp, in its order.
struct PixelsPass {
  uint32_t kind, width, height, stride;
  float f0;
  uint32_t u0, u1, chroma_x, table_at;
};

// The push constants of draw.comp, in its order.
struct DrawPass {
  uint32_t frame_at, stride, x0, x1, y0, y1, src_at, src_pitch, channels, x_taps, y_taps, alpha;
};

// The push constants of place.comp, in its order.
struct PlacePass {
  uint32_t frame_at, stride, x0, x1, y0, y1, chroma, at;
};

// The push constants of half.comp, in its order.
struct HalfPass {
  uint32_t src_at, src_pitch, dst_at, dst_pitch, width, rows, chroma;
};

// The push constants of chroma.comp, in its order.
struct ChromaPass {
  uint32_t kind, width, height, stride, mrow, alpha_at, start, flags, table_at;
};

// The push constants of transition.comp, in its order.
struct TransitionPass {
  uint32_t kind, width, height, stride, chroma, at, amount, flags;
};

// The push constants of mix.comp, in its order.
struct MixPass {
  uint32_t kind, width, height, stride, amount;
};

// The push constants of box.comp, in its order.
struct Pass {
  uint32_t offset, rows, stride, n, channels;
  int32_t r;
  uint32_t seg, vertical;
};

VkInstance make_instance() {
  VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
  app.pApplicationName = "Attome";
  app.pEngineName = "Attome";
  app.apiVersion = VK_API_VERSION_1_3;
  VkInstanceCreateInfo ici{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
  ici.pApplicationInfo = &app;
  VkInstance instance = VK_NULL_HANDLE;
  return vkCreateInstance(&ici, nullptr, &instance) == VK_SUCCESS ? instance : VK_NULL_HANDLE;
}

std::vector<VkPhysicalDevice> physical_devices(VkInstance instance) {
  uint32_t count = 0;
  vkEnumeratePhysicalDevices(instance, &count, nullptr);
  std::vector<VkPhysicalDevice> devices(count);
  vkEnumeratePhysicalDevices(instance, &count, devices.data());
  return devices;
}

// What a physical device is and whether it can do the work: Vulkan 1.3 with synchronization2, a compute queue, subgroup
// sums in compute shaders (subgroups of 16 or more) and 36 KB of shared memory for a workgroup.
Device describe(VkPhysicalDevice physical, int index) {
  Device d;
  d.index = index;
  VkPhysicalDeviceSubgroupProperties subgroup{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_PROPERTIES};
  VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
  driver.pNext = &subgroup;
  VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
  p2.pNext = &driver;
  vkGetPhysicalDeviceProperties2(physical, &p2);
  const VkPhysicalDeviceProperties &props = p2.properties;
  d.name = props.deviceName;
  d.driver = std::string(driver.driverName) + " " + driver.driverInfo;
  d.vendor_id = props.vendorID;
  d.device_id = props.deviceID;
  d.api = props.apiVersion;
  d.discrete = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
  d.integrated = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
  VkPhysicalDeviceMemoryProperties mem;
  vkGetPhysicalDeviceMemoryProperties(physical, &mem);
  for (uint32_t h = 0; h < mem.memoryHeapCount; ++h)
    if (mem.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
      d.memory_mb += mem.memoryHeaps[h].size >> 20;
  VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
  VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  f2.pNext = &f13;
  vkGetPhysicalDeviceFeatures2(physical, &f2);
  uint32_t families = 0;
  vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, nullptr);
  std::vector<VkQueueFamilyProperties> fam(families);
  vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, fam.data());
  const bool compute = std::any_of(fam.begin(), fam.end(), [](const VkQueueFamilyProperties &f) { return (f.queueFlags & VK_QUEUE_COMPUTE_BIT) != 0; });
  if (props.apiVersion < VK_API_VERSION_1_3)
    d.why_not = "its driver offers Vulkan " + std::to_string(VK_API_VERSION_MAJOR(props.apiVersion)) + "." + std::to_string(VK_API_VERSION_MINOR(props.apiVersion)) + ", and 1.3 is needed";
  else if (!f13.synchronization2)
    d.why_not = "its driver lacks synchronization2";
  else if (!compute)
    d.why_not = "it has no compute queue";
  else if (!(subgroup.supportedStages & VK_SHADER_STAGE_COMPUTE_BIT) || !(subgroup.supportedOperations & VK_SUBGROUP_FEATURE_ARITHMETIC_BIT) || subgroup.subgroupSize < 16)
    d.why_not = "its compute shaders lack subgroup sums (or its subgroups are smaller than 16)";
  else if (props.limits.maxComputeSharedMemorySize < 16 * 1024)
    d.why_not = "it has too little shared memory for a compute workgroup";
  else if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU)
    d.why_not = "it is a software device that runs on the CPU";
  d.usable = d.why_not.empty();
  return d;
}

// The queue family that decodes H.264, when the video extensions are there too (Vulkan Video); -1 when not.
int h264_decode_family(VkPhysicalDevice physical) {
  uint32_t count = 0;
  vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> extensions(count);
  vkEnumerateDeviceExtensionProperties(physical, nullptr, &count, extensions.data());
  for (const char *needed : {VK_KHR_VIDEO_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME})
    if (std::none_of(extensions.begin(), extensions.end(), [&](const VkExtensionProperties &e) { return std::strcmp(e.extensionName, needed) == 0; }))
      return -1;
  vkGetPhysicalDeviceQueueFamilyProperties2(physical, &count, nullptr);
  std::vector<VkQueueFamilyVideoPropertiesKHR> video(count, {VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR});
  std::vector<VkQueueFamilyProperties2> families(count, {VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2});
  for (uint32_t i = 0; i < count; ++i)
    families[i].pNext = &video[i];
  vkGetPhysicalDeviceQueueFamilyProperties2(physical, &count, families.data());
  for (uint32_t i = 0; i < count; ++i)
    if ((families[i].queueFamilyProperties.queueFlags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) && (video[i].videoCodecOperations & VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR))
      return int(i);
  return -1;
}

} // namespace

tl::unexpected<Error> vk_fail(const char *what, VkResult r) {
  return fail(ErrorCode::EncoderUnavailable, "G_VULKAN", std::string("Vulkan: ") + what + " failed (" + std::to_string(int(r)) + ").", {},
              "The GPU path is not used; the CPU renderer does the work. Updating the graphics driver may help.");
}

int Vulkan::memory_type(uint32_t bits, VkMemoryPropertyFlags want, VkMemoryPropertyFlags nice) const {
  for (const VkMemoryPropertyFlags flags : {want | nice, want})
    for (uint32_t i = 0; i < memory_props.memoryTypeCount; ++i)
      if ((bits & (1u << i)) && (memory_props.memoryTypes[i].propertyFlags & flags) == flags)
        return int(i);
  return -1;
}

Result<void> Vulkan::ensure(Buffer &buf, VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags want, VkMemoryPropertyFlags nice, const void *next) {
  if (buf.buffer && buf.size >= size)
    return {};
  release(buf);
  VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
  bi.pNext = next;
  bi.size = size;
  bi.usage = usage;
  bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
  VK_TRY("vkCreateBuffer", vkCreateBuffer(device, &bi, nullptr, &buf.buffer));
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(device, buf.buffer, &req);
  const int type = memory_type(req.memoryTypeBits, want, nice);
  if (type < 0)
    return fail(ErrorCode::EncoderUnavailable, "G_MEMORY", "Vulkan: no memory of the kind a buffer needs.");
  VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
  ai.allocationSize = req.size;
  ai.memoryTypeIndex = uint32_t(type);
  VK_TRY("vkAllocateMemory", vkAllocateMemory(device, &ai, nullptr, &buf.memory));
  VK_TRY("vkBindBufferMemory", vkBindBufferMemory(device, buf.buffer, buf.memory, 0));
  buf.size = size;
  if (want & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
    VK_TRY("vkMapMemory", vkMapMemory(device, buf.memory, 0, VK_WHOLE_SIZE, 0, &buf.mapped));
  return {};
}

Result<void> Vulkan::submit(VkQueue on, VkCommandBuffer cmd, uint64_t after_compute, uint64_t after_video) {
  const bool video = on == video_queue;
  VkSemaphoreSubmitInfo waits[2]{}, done{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
  uint32_t wait_count = 0;
  for (const auto &[semaphore, value] : {std::pair{timeline, after_compute}, std::pair{video_timeline, after_video}})
    if (value) {
      VkSemaphoreSubmitInfo &w = waits[wait_count++];
      w.sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO;
      w.semaphore = semaphore;
      w.value = value;
      w.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    }
  uint64_t &count = video ? video_submitted : submitted;
  done.semaphore = video ? video_timeline : timeline;
  done.value = count + 1;
  done.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
  VkCommandBufferSubmitInfo cbi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
  cbi.commandBuffer = cmd;
  VkSubmitInfo2 si{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
  si.waitSemaphoreInfoCount = wait_count;
  si.pWaitSemaphoreInfos = waits;
  si.commandBufferInfoCount = 1;
  si.pCommandBufferInfos = &cbi;
  si.signalSemaphoreInfoCount = 1;
  si.pSignalSemaphoreInfos = &done;
  VK_TRY("vkQueueSubmit2", vkQueueSubmit2(on, 1, &si, VK_NULL_HANDLE));
  ++count;
  return {};
}

namespace {
Result<void> wait_for(VkDevice device, VkSemaphore semaphore, uint64_t value) {
  ATM_PROFILE_SCOPE("gpu.wait");
  VkSemaphoreWaitInfo wi{VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO};
  wi.semaphoreCount = 1;
  wi.pSemaphores = &semaphore;
  wi.pValues = &value;
  VK_TRY("vkWaitSemaphores", vkWaitSemaphores(device, &wi, 5'000'000'000ull));
  return {};
}
} // namespace

Result<void> Vulkan::wait(uint64_t value) { return wait_for(device, timeline, value); }
Result<void> Vulkan::wait_video(uint64_t value) { return wait_for(device, video_timeline, value); }

void Vulkan::release(Buffer &buf) {
  if (buf.mapped)
    vkUnmapMemory(device, buf.memory);
  vkDestroyBuffer(device, buf.buffer, nullptr);
  vkFreeMemory(device, buf.memory, nullptr);
  buf = Buffer{};
}

std::vector<Device> list_devices() {
  ATM_PROFILE_SCOPE("gpu.list");
  std::vector<Device> out;
  VkInstance instance = make_instance();
  if (!instance)
    return out;
  int i = 0;
  for (VkPhysicalDevice p : physical_devices(instance))
    out.push_back(describe(p, i++));
  vkDestroyInstance(instance, nullptr);
  return out;
}

int box_radius(float sigma) { return int(std::lround((std::sqrt(1.0 + 4.0 * double(sigma) * double(sigma)) - 1.0) / 2.0)); }

struct Context::Impl : Vulkan {
  Info info;
  float timestamp_ns = 1.0f; // nanoseconds per timestamp tick
  bool timestamps = false;
  VkCommandPool pool = VK_NULL_HANDLE;
  VkCommandBuffer cmd = VK_NULL_HANDLE;
  VkQueryPool queries = VK_NULL_HANDLE;
  VkDescriptorSetLayout set_layout = VK_NULL_HANDLE;
  VkPipelineLayout layout = VK_NULL_HANDLE;
  VkShaderModule shader = VK_NULL_HANDLE, rows_shader = VK_NULL_HANDLE, pixels_shader = VK_NULL_HANDLE, draw_shader = VK_NULL_HANDLE,
                 mix_shader = VK_NULL_HANDLE, place_shader = VK_NULL_HANDLE, transition_shader = VK_NULL_HANDLE, half_shader = VK_NULL_HANDLE,
                 chroma_shader = VK_NULL_HANDLE;
  VkPipeline box = VK_NULL_HANDLE, pixels = VK_NULL_HANDLE, draw = VK_NULL_HANDLE, mix = VK_NULL_HANDLE, place = VK_NULL_HANDLE,
             transition = VK_NULL_HANDLE, half = VK_NULL_HANDLE, chroma = VK_NULL_HANDLE;
  std::map<uint64_t, VkPipeline> rows; // box_rows.comp by the row capacity and chunk it was made for
  uint32_t shared_limit = 0; // bytes of shared memory a workgroup can have
  VkDescriptorPool descriptors = VK_NULL_HANDLE;
  // The sets of the four bindings (source, destination, tables, aux): A and B are the picture and its spare, C a third
  // picture (sharpen's blurred copy), T the effects' numbers. Every set has T and C in bindings 2 and 3.
  VkDescriptorSet a_to_b = VK_NULL_HANDLE, b_to_a = VK_NULL_HANDLE, c_to_b = VK_NULL_HANDLE, b_to_c = VK_NULL_HANDLE;
  VkDescriptorSet d_to_b = VK_NULL_HANDLE, b_to_d = VK_NULL_HANDLE; // D: a clip's coverage (binding 5 of every set)
  Buffer a, b, c, d, upload, download, tables;
  Buffer lut, lut_stage; // a LUT kept in the GPU's memory (binding 4), and the host memory it is sent from
  uint64_t lut_loaded = 0; // the id of the LUT in `lut` (0: none)
  // A frame drawn on the GPU (begin_frame .. end_frame): its size, and what is done to it in order, recorded at the end.
  // The frame is in F; a clip with effects is drawn on its own in A (and over white in B, for its coverage in D) and its
  // chain runs there as in run_effects; an adjustment layer's chain runs on a copy of the frame in A.
  struct Drawing {
    PictureImage picture;  // a decoded picture (halved `halvings` times before it is drawn), or
    int halvings = 0;
    uint64_t source = 0;   // a source's key (frame_sources)
    bool upright = true;
    PictureDraw draw;      // upright: draw.comp's taps
    Placed placed;         // else place.comp's placement
  };
  struct FrameOp {
    enum class Kind { draw, clip, adjust, split, mix } kind = Kind::draw;
    int target = 0;          // drawings and clips: 0 the frame (F), 1 the incoming clip of a transition (G)
    std::vector<Drawing> drawings;
    Transition transition;   // mix: the outgoing (F) and the incoming (G) clips into F; split: F copied to G
    std::vector<Effect> chain;
    bool everywhere = false; // a clip: it covers the whole frame (no coverage to work out)
    int amount = 256;        // a clip's opacity (0..255), an adjustment layer's amount (0..256)
  };
  int frame_w = 0, frame_h = 0;
  std::vector<FrameOp> frame_ops;
  bool in_clip = false;
  int target = 0; // where drawings go now (FrameOp::target)
  std::map<uint64_t, Source> frame_sources; // the sources of this frame, by key
  // Sources kept in the GPU's memory between frames, in `kept` one after another; when a frame's do not fit, it is
  // emptied and they are sent again.
  struct Kept {
    VkDeviceSize at = 0, bytes = 0;
  };
  std::map<uint64_t, Kept> kept_at;
  VkDeviceSize kept_end = 0;
  Buffer kept, kept_stage;
  Buffer frame, incoming, pictures, taps; // the frame (F) and a transition's incoming clip (G); the pictures of the
                                          // drawings, one after another; their taps, placements and transition tables
  VkDescriptorSet draw_sets[4] = {}; // pictures -> F, A, B and G, with the taps
  VkDescriptorSet mix_sets[2] = {};  // A, F (or G), B and D for mix.comp
  VkDescriptorSet transition_set = VK_NULL_HANDLE; // F, G -> A for transition.comp
  VkDescriptorSet half_set = VK_NULL_HANDLE; // pictures -> pictures for half.comp

  ~Impl() {
    if (device) {
      vkDeviceWaitIdle(device);
      for (Buffer *buf : {&a, &b, &c, &d, &upload, &download, &tables, &lut, &lut_stage, &frame, &incoming, &pictures, &taps, &kept, &kept_stage})
        release(*buf);
      vkDestroyDescriptorPool(device, descriptors, nullptr);
      vkDestroyPipeline(device, box, nullptr);
      vkDestroyPipeline(device, pixels, nullptr);
      vkDestroyPipeline(device, draw, nullptr);
      vkDestroyPipeline(device, mix, nullptr);
      vkDestroyPipeline(device, place, nullptr);
      vkDestroyShaderModule(device, place_shader, nullptr);
      vkDestroyPipeline(device, transition, nullptr);
      vkDestroyShaderModule(device, transition_shader, nullptr);
      vkDestroyPipeline(device, half, nullptr);
      vkDestroyShaderModule(device, half_shader, nullptr);
      vkDestroyPipeline(device, chroma, nullptr);
      vkDestroyShaderModule(device, chroma_shader, nullptr);
      vkDestroyShaderModule(device, pixels_shader, nullptr);
      vkDestroyShaderModule(device, draw_shader, nullptr);
      vkDestroyShaderModule(device, mix_shader, nullptr);
      for (const auto &[cap, pipeline] : rows)
        vkDestroyPipeline(device, pipeline, nullptr);
      vkDestroyShaderModule(device, shader, nullptr);
      vkDestroyShaderModule(device, rows_shader, nullptr);
      vkDestroyPipelineLayout(device, layout, nullptr);
      vkDestroyDescriptorSetLayout(device, set_layout, nullptr);
      vkDestroyQueryPool(device, queries, nullptr);
      vkDestroySemaphore(device, timeline, nullptr);
      vkDestroySemaphore(device, video_timeline, nullptr);
      vkDestroyCommandPool(device, pool, nullptr);
      vkDestroyDevice(device, nullptr);
    }
    if (instance)
      vkDestroyInstance(instance, nullptr);
  }

  Result<void> ensure_buffers(VkDeviceSize size, VkDeviceSize table_bytes, VkDeviceSize lut_bytes) {
    const bool grew = !a.buffer || a.size < size || !tables.buffer || tables.size < table_bytes || !lut.buffer || lut.size < lut_bytes;
    if (lut.buffer && lut.size < lut_bytes)
      lut_loaded = 0; // a new buffer holds nothing yet
    constexpr VkBufferUsageFlags kWork = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    ATM_CHECK(ensure(a, size, kWork, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
    ATM_CHECK(ensure(b, size, kWork, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
    ATM_CHECK(ensure(c, size, kWork, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
    ATM_CHECK(ensure(d, size, kWork, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
    // The staging memory holds a picture and a coverage plane (at most another two thirds of a picture).
    // Cached, so a picture can be drawn straight into it (drawing reads what it wrote; uncached memory is slow to read).
    ATM_CHECK(ensure(upload, size * 2, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                     VK_MEMORY_PROPERTY_HOST_CACHED_BIT));
    // Read back by the CPU: cached memory is many times faster to read than write-combined.
    ATM_CHECK(ensure(download, size * 2, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                     VK_MEMORY_PROPERTY_HOST_CACHED_BIT));
    // The effects' numbers: small, written by the CPU before each submit, read by the shaders.
    ATM_CHECK(ensure(tables, std::max<VkDeviceSize>(table_bytes, 64 * 1024), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
    ATM_CHECK(ensure(lut, std::max<VkDeviceSize>(lut_bytes, 256), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                     VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
    ATM_CHECK(ensure(lut_stage, std::max<VkDeviceSize>(lut_bytes, 256), VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
    if (grew) { // the descriptor sets point at the new buffers
      const auto point = [&](VkDescriptorSet set, const Buffer &from, const Buffer &to) {
        VkDescriptorBufferInfo infos[6] = {{from.buffer, 0, VK_WHOLE_SIZE}, {to.buffer, 0, VK_WHOLE_SIZE}, {tables.buffer, 0, VK_WHOLE_SIZE},
                                           {c.buffer, 0, VK_WHOLE_SIZE}, {lut.buffer, 0, VK_WHOLE_SIZE}, {d.buffer, 0, VK_WHOLE_SIZE}};
        VkWriteDescriptorSet writes[6]{};
        for (uint32_t i = 0; i < 6; ++i) {
          writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
          writes[i].dstSet = set;
          writes[i].dstBinding = i;
          writes[i].descriptorCount = 1;
          writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
          writes[i].pBufferInfo = &infos[i];
        }
        vkUpdateDescriptorSets(device, 6, writes, 0, nullptr);
      };
      point(a_to_b, a, b);
      point(b_to_a, b, a);
      point(c_to_b, c, b);
      point(b_to_c, b, c);
      point(d_to_b, d, b);
      point(b_to_d, b, d);
    }
    return {};
  }

  Result<void> init(int wanted) {
    instance = make_instance();
    if (!instance)
      return fail(ErrorCode::EncoderUnavailable, "G_NO_VULKAN", "Vulkan could not be started on this computer.", {},
                  "The CPU renderer does the work. Installing or updating the graphics driver adds Vulkan.");
    const std::vector<VkPhysicalDevice> devices = physical_devices(instance);
    // The device asked for; else the discrete GPU first, then an integrated one (ATTOME_GPU_DEVICE names one for a test run).
    if (wanted < 0)
      if (const char *pick = std::getenv("ATTOME_GPU_DEVICE"); pick && *pick)
        wanted = std::atoi(pick);
    int best = -1, best_score = -1;
    for (size_t i = 0; i < devices.size(); ++i) {
      const Device found = describe(devices[i], int(i));
      if (wanted >= 0 && int(i) == wanted && !found.usable)
        return fail(ErrorCode::EncoderUnavailable, "G_DEVICE_UNUSABLE", found.name + " cannot render: " + found.why_not + ".");
      if (!found.usable)
        continue;
      const int score = wanted >= 0 ? (int(i) == wanted ? 10 : 0) : found.discrete ? 3 : found.integrated ? 2 : 1;
      if (score > best_score) {
        best = int(i);
        best_score = score;
      }
    }
    if (best < 0 || (wanted >= 0 && best != wanted))
      return fail(ErrorCode::EncoderUnavailable, "G_NO_DEVICE", wanted >= 0 ? "There is no GPU number " + std::to_string(wanted) + "." : "No GPU with Vulkan 1.3 was found.", {},
                  "The CPU renderer does the work. A recent graphics driver adds Vulkan 1.3 on most GPUs from 2016 on.");
    physical = devices[size_t(best)];
    info.index = best;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physical, &props);
    info.device = props.deviceName;
    info.api = props.apiVersion;
    info.discrete = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    VkPhysicalDeviceDriverProperties driver{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES};
    VkPhysicalDeviceProperties2 p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &driver;
    vkGetPhysicalDeviceProperties2(physical, &p2);
    info.driver = std::string(driver.driverName) + " " + driver.driverInfo;
    timestamp_ns = props.limits.timestampPeriod;
    shared_limit = props.limits.maxComputeSharedMemorySize;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory_props);

    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, nullptr);
    std::vector<VkQueueFamilyProperties> fam(families);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, fam.data());
    // A family that computes and draws (the first one on the GPUs seen so far), so 3D drawing (raster.hpp) works on the
    // same kind of device; else the first that computes.
    bool found = false;
    for (const VkQueueFlags flags : {VkQueueFlags(VK_QUEUE_COMPUTE_BIT | VK_QUEUE_GRAPHICS_BIT), VkQueueFlags(VK_QUEUE_COMPUTE_BIT)})
      for (uint32_t i = 0; i < families && !found; ++i)
        if ((fam[i].queueFlags & flags) == flags) {
          family = i;
          found = true;
          graphics = (fam[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0;
          timestamps = fam[i].timestampValidBits > 0;
        }
    if (!found)
      return fail(ErrorCode::EncoderUnavailable, "G_NO_QUEUE", "The GPU has no compute queue.");

    // A video decode queue too, when there is one (a family of its own on the GPUs seen so far).
    video_family = h264_decode_family(physical);
    if (video_family == int(family))
      video_family = -1; // one queue of the family is made, and decoding would need a second
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo qi[2]{{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}, {VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}};
    qi[0].queueFamilyIndex = family;
    qi[1].queueFamilyIndex = uint32_t(video_family);
    for (VkDeviceQueueCreateInfo &q : qi) {
      q.queueCount = 1;
      q.pQueuePriorities = &priority;
    }
    const char *video_extensions[] = {VK_KHR_VIDEO_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME, VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME};
    VkPhysicalDeviceVulkan12Features on12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    on12.timelineSemaphore = VK_TRUE; // the two queues' work is ordered with them (every 1.3 device has it)
    VkPhysicalDeviceVulkan13Features on13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    on13.pNext = &on12;
    on13.synchronization2 = VK_TRUE; // the barriers and timestamps below are the synchronization2 kind
    on13.dynamicRendering = VK_TRUE; // 3D drawing without render passes (raster.hpp); every 1.3 device has it
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    di.pNext = &on13;
    di.queueCreateInfoCount = video_family >= 0 ? 2 : 1;
    di.pQueueCreateInfos = qi;
    di.enabledExtensionCount = video_family >= 0 ? 3 : 0;
    di.ppEnabledExtensionNames = video_extensions;
    VK_TRY("vkCreateDevice", vkCreateDevice(physical, &di, nullptr, &device));
    vkGetDeviceQueue(device, family, 0, &queue);
    if (video_family >= 0)
      vkGetDeviceQueue(device, uint32_t(video_family), 0, &video_queue);

    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = family;
    VK_TRY("vkCreateCommandPool", vkCreateCommandPool(device, &pi, nullptr, &pool));
    VkCommandBufferAllocateInfo cai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VK_TRY("vkAllocateCommandBuffers", vkAllocateCommandBuffers(device, &cai, &cmd));
    VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo sci{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    sci.pNext = &type;
    VK_TRY("vkCreateSemaphore", vkCreateSemaphore(device, &sci, nullptr, &timeline));
    VK_TRY("vkCreateSemaphore", vkCreateSemaphore(device, &sci, nullptr, &video_timeline));
    if (timestamps) {
      VkQueryPoolCreateInfo qpi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
      qpi.queryType = VK_QUERY_TYPE_TIMESTAMP;
      qpi.queryCount = 5;
      VK_TRY("vkCreateQueryPool", vkCreateQueryPool(device, &qpi, nullptr, &queries));
    }

    VkDescriptorSetLayoutBinding bindings[6]{};
    for (uint32_t i = 0; i < 6; ++i) {
      bindings[i].binding = i;
      bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      bindings[i].descriptorCount = 1;
      bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 6;
    li.pBindings = bindings;
    VK_TRY("vkCreateDescriptorSetLayout", vkCreateDescriptorSetLayout(device, &li, nullptr, &set_layout));
    VkPushConstantRange range{VK_SHADER_STAGE_COMPUTE_BIT, 0, 64}; // the largest block (pixels.comp) and room
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &set_layout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &range;
    VK_TRY("vkCreatePipelineLayout", vkCreatePipelineLayout(device, &pli, nullptr, &layout));
    VkShaderModuleCreateInfo smi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smi.codeSize = sizeof kBoxSpirv;
    smi.pCode = kBoxSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(device, &smi, nullptr, &shader));
    VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = shader;
    cpi.stage.pName = "main";
    cpi.layout = layout;
    VK_TRY("vkCreateComputePipelines", vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &box));
    smi.codeSize = sizeof kRowsSpirv;
    smi.pCode = kRowsSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(device, &smi, nullptr, &rows_shader));
    smi.codeSize = sizeof kPixelsSpirv;
    smi.pCode = kPixelsSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(device, &smi, nullptr, &pixels_shader));
    cpi.stage.module = pixels_shader;
    VK_TRY("vkCreateComputePipelines", vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &pixels));
    smi.codeSize = sizeof kDrawSpirv;
    smi.pCode = kDrawSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(device, &smi, nullptr, &draw_shader));
    cpi.stage.module = draw_shader;
    VK_TRY("vkCreateComputePipelines", vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &draw));
    smi.codeSize = sizeof kMixSpirv;
    smi.pCode = kMixSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(device, &smi, nullptr, &mix_shader));
    cpi.stage.module = mix_shader;
    VK_TRY("vkCreateComputePipelines", vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &mix));
    smi.codeSize = sizeof kPlaceSpirv;
    smi.pCode = kPlaceSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(device, &smi, nullptr, &place_shader));
    cpi.stage.module = place_shader;
    VK_TRY("vkCreateComputePipelines", vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &place));
    smi.codeSize = sizeof kTransitionSpirv;
    smi.pCode = kTransitionSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(device, &smi, nullptr, &transition_shader));
    cpi.stage.module = transition_shader;
    VK_TRY("vkCreateComputePipelines", vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &transition));
    smi.codeSize = sizeof kHalfSpirv;
    smi.pCode = kHalfSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(device, &smi, nullptr, &half_shader));
    cpi.stage.module = half_shader;
    VK_TRY("vkCreateComputePipelines", vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &half));
    smi.codeSize = sizeof kChromaSpirv;
    smi.pCode = kChromaSpirv;
    VK_TRY("vkCreateShaderModule", vkCreateShaderModule(device, &smi, nullptr, &chroma_shader));
    cpi.stage.module = chroma_shader;
    VK_TRY("vkCreateComputePipelines", vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &chroma));


    constexpr uint32_t kSets = 14;
    VkDescriptorPoolSize sizes{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 6 * kSets};
    VkDescriptorPoolCreateInfo dpi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpi.maxSets = kSets;
    dpi.poolSizeCount = 1;
    dpi.pPoolSizes = &sizes;
    VK_TRY("vkCreateDescriptorPool", vkCreateDescriptorPool(device, &dpi, nullptr, &descriptors));
    VkDescriptorSetLayout layouts[kSets];
    std::fill(std::begin(layouts), std::end(layouts), set_layout);
    VkDescriptorSet sets[kSets];
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dai.descriptorPool = descriptors;
    dai.descriptorSetCount = kSets;
    dai.pSetLayouts = layouts;
    VK_TRY("vkAllocateDescriptorSets", vkAllocateDescriptorSets(device, &dai, sets));
    a_to_b = sets[0];
    b_to_a = sets[1];
    c_to_b = sets[2];
    b_to_c = sets[3];
    d_to_b = sets[4];
    b_to_d = sets[5];
    std::copy(sets + 6, sets + 10, draw_sets);
    std::copy(sets + 10, sets + 12, mix_sets);
    transition_set = sets[12];
    half_set = sets[13];
    return {};
  }

  // box_rows.comp for rows of up to `cap` bytes (a multiple of 512) and `chunk` bytes per invocation, made the first time a
  // picture that wide comes.
  Result<VkPipeline> rows_pipeline(uint32_t cap, uint32_t chunk, uint32_t ch) {
    const uint64_t key = (uint64_t(cap) << 32) | (uint64_t(chunk) << 8) | ch;
    if (const auto it = rows.find(key); it != rows.end())
      return it->second;
    if ((cap + cap / 4u + 4u) * 4u + 1024u > shared_limit || cap > kMaxRowBytes)
      return fail(ErrorCode::EncoderUnavailable, "G_TOO_WIDE", "Rows of " + std::to_string(cap) + " bytes do not fit the GPU's shared memory (" + std::to_string(shared_limit) + " bytes).");
    const VkSpecializationMapEntry entries[3] = {{0, 0, 4}, {1, 4, 4}, {2, 8, 4}};
    const uint32_t values[3] = {cap, chunk, ch};
    VkSpecializationInfo spec{3, entries, sizeof values, values};
    VkComputePipelineCreateInfo cpi{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpi.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpi.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpi.stage.module = rows_shader;
    cpi.stage.pName = "main";
    cpi.stage.pSpecializationInfo = &spec;
    cpi.layout = layout;
    VkPipeline pipeline = VK_NULL_HANDLE;
    VK_TRY("vkCreateComputePipelines", vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &cpi, nullptr, &pipeline));
    rows[key] = pipeline;
    return pipeline;
  }

  void barrier(VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage, VkAccessFlags2 dst_access) {
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = src_stage;
    mb.srcAccessMask = src_access;
    mb.dstStageMask = dst_stage;
    mb.dstAccessMask = dst_access;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cmd, &dep);
  }

  void dispatch(const Pass &p) {
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    const uint32_t across = p.vertical ? p.n : p.rows, along = p.vertical ? p.rows : p.n; // invocations: x across the lines, y along them
    vkCmdDispatch(cmd, (across + 63) / 64, (along + p.seg - 1) / p.seg, 1);
  }

  // Between steps that touch the same buffers: shaders, copies and fills.
  void compute_to_compute() {
    barrier(VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT,
            VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT,
            VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT);
  }

  // A chain of effects on the picture in A (and its coverage in D when `cover`), the numbers of effect i at table_at[i]
  // in the tables. `marked` (run_effects' timing) gets the "rows" timestamp after the first blur's row passes.
  void record_chain(const std::vector<Effect> &chain, const uint32_t *table_at, uint32_t uw, uint32_t uh, uint32_t P, bool cover, VkPipeline rows_luma,
                    VkPipeline rows_chroma, uint32_t shift, bool *marked) {
    for (size_t i = 0; i < chain.size(); ++i) {
      const Effect &e = chain[i];
      switch (e.kind) {
      case Effect::Kind::blur:
        record_blur(a_to_b, b_to_a, uw, uh, P, box_radius(e.sigma), box_radius(e.sigma * 0.5f), rows_luma, rows_chroma, shift, marked && !*marked);
        if (marked)
          *marked = true;
        if (cover) // the coverage blurs as the luma does, so the clip's edge fades into what is below it
          record_blur(d_to_b, b_to_d, uw, uh, P, box_radius(e.sigma), 0, rows_luma, rows_chroma, shift);
        break;
      case Effect::Kind::sharpen: { // the luma of A, blurred in C, then A moves away from it
        const int r = box_radius(e.sigma);
        const VkBufferCopy luma_plane{0, 0, VkDeviceSize(P) * uh};
        vkCmdCopyBuffer(cmd, a.buffer, c.buffer, 1, &luma_plane);
        compute_to_compute();
        if (r >= 1) // with no blur the mix still clamps the luma to 16..235, as the CPU's does
          record_blur(c_to_b, b_to_c, uw, uh, P, r, 0, rows_luma, rows_chroma, shift);
        record_pixels({3, uw, uh, P, e.amount, 0, 0, 0, 0}, P, uh);
        break;
      }
      case Effect::Kind::table:
        record_pixels({0, uw, uh, P, 0.0f, 0, 0, 0, table_at[i]}, P, uh);
        break;
      case Effect::Kind::table3:
        record_pixels({8, uw, uh, P, 0.0f, 0, 0, 0, table_at[i]}, P, uh);
        break;
      case Effect::Kind::vignette:
        record_pixels({1, uw, uh, P, 0.0f, 0, 0, 1025u + uw + uh, table_at[i]}, P, uh);
        break;
      case Effect::Kind::grain:
        record_pixels({2, uw, uh, P, e.amount, std::max<uint32_t>(1, e.cell), e.seed, 0, 0}, P, uh);
        break;
      case Effect::Kind::lut:
        if (e.amount > 0.0f) // strength 0 leaves the picture alone, as on the CPU
          record_pixels({4, uw, uh, P, e.amount, 0, 0, 0, 0}, P, uh);
        break;
      case Effect::Kind::luma_key: // the chroma from the luma as it is, then the luma and the coverage
        record_pixels({6, uw, uh, P, 0.0f, 0, 0, 0, table_at[i]}, P, uh);
        record_pixels({7, uw, uh, P, 0.0f, 0, 0, 0, table_at[i]}, P, uh);
        break;
      case Effect::Kind::chroma_key: { // chroma.comp: the samples' mattes (into C), the screen's luma near them (B), the pixels' alphas (C), then all applied
        const uint32_t cw = uw / 2, ch = uh / 2, mrow = (cw + 3) / 4;
        ChromaPass p{0, uw, uh, P, mrow, mrow * ch, e.key_start, (e.key_detail ? 1u : 0u) | (cover ? 2u : 0u), table_at[i]};
        record_chroma(p, mrow * ch); // four samples an invocation
        if (e.key_detail) {
          p.kind = 1;
          record_chroma(p, cw * ch);
        }
        p.kind = 2;
        record_chroma(p, (P / 4) * uh);
        p.kind = 3;
        record_chroma(p, (P / 4) * (uh + uh / 2));
        break;
      }
      }
      // A colour effect: what it changed where the clip is not, taken back (a key changes the coverage itself).
      if (cover && e.kind != Effect::Kind::blur && e.kind != Effect::Kind::luma_key && e.kind != Effect::Kind::chroma_key)
        record_pixels({5, uw, uh, P, 0.0f, 0, 0, 0, 0}, P, uh);
    }
  }

  // The row passes' pipelines for pictures `P` bytes wide, and how many bytes an invocation of them takes (a shift).
  Result<std::pair<VkPipeline, VkPipeline>> rows_for(uint32_t uw, uint32_t P, uint32_t &shift) {
    shift = 2; // a power of two, at least a word
    while ((256u << shift) < uw)
      ++shift;
    ATM_TRY(VkPipeline luma_rows, rows_pipeline((P + 511u) & ~511u, 1u << shift, 1));
    ATM_TRY(VkPipeline chroma_rows, rows_pipeline((P + 511u) & ~511u, 1u << shift, 2));
    return std::pair{luma_rows, chroma_rows};
  }

  // A mix of mix.comp into the frame (target 0) or a transition's incoming clip (target 1).
  void record_mix(const MixPass &p, uint32_t P, uint32_t H, int into = 0) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, mix);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &mix_sets[into], 0, nullptr);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    const uint32_t words = (P / 4) * (p.kind == 0 ? H : H + H / 2);
    vkCmdDispatch(cmd, (words + 255) / 256, 1, 1);
    compute_to_compute();
  }

  // The blur of the picture in buffer X, back into X: the three row passes X -> B in one dispatch, then the three column
  // passes B -> X -> B -> X. `xb` and `bx` are the sets X -> B and B -> X; a plane with radius 0 is left alone.
  void record_blur(VkDescriptorSet xb, VkDescriptorSet bx, uint32_t W, uint32_t H, uint32_t P, int ry, int rc, VkPipeline rows_luma, VkPipeline rows_chroma,
                   uint32_t shift, bool mark = false) {
    const uint32_t chroma_at = P * H;
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &xb, 0, nullptr);
    const auto rows_pass = [&](VkPipeline pipeline, const RowsPass &p, uint32_t count) {
      vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
      vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
      vkCmdDispatch(cmd, count, 1, 1);
    };
    if (ry >= 1)
      rows_pass(rows_luma, {0, P, W, 1, ry, shift, magic_for(ry)}, H);
    if (rc >= 1)
      rows_pass(rows_chroma, {chroma_at, P, W, 2, rc, shift, magic_for(rc)}, H / 2);
    compute_to_compute();
    if (mark && timestamps)
      vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, queries, 4);
    // A stretch is the window's width (at least 16 rows): enough invocations to fill the GPU, and the window's first sum
    // costs no more than the stretch.
    const auto seg = [](int r) { return uint32_t(std::max(16, 2 * r + 1)); };
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, box);
    for (int pass = 0; pass < 3; ++pass) {
      vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, pass == 1 ? &xb : &bx, 0, nullptr);
      if (ry >= 1)
        dispatch({0, H, P, P / 4, 1, ry, seg(ry), 1});
      if (rc >= 1)
        dispatch({chroma_at, H / 2, P, P / 4, 1, rc, seg(rc), 1});
      compute_to_compute();
    }
  }

  void record_chroma(const ChromaPass &p, uint32_t invocations) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, chroma);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &a_to_b, 0, nullptr);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    vkCmdDispatch(cmd, (invocations + 255) / 256, 1, 1);
    compute_to_compute();
  }

  void record_pixels(const PixelsPass &p, uint32_t P, uint32_t H) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pixels);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &a_to_b, 0, nullptr);
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
    const uint32_t words = (P / 4) * (p.kind == 4 ? H / 2 : H + H / 2); // a LUT: one invocation per chroma word
    vkCmdDispatch(cmd, (words + 255) / 256, 1, 1);
    compute_to_compute();
  }

  // The copies between the caller's packed picture (rows `W` bytes apart) and the device's (rows `P` apart, P >= W, a
  // multiple of 4): one copy when they are the same, one per row when the rows are padded.
  std::vector<VkBufferCopy> regions;
  // `count` rows (a picture: H + H / 2; a coverage plane: H); `staged` is where they start in the staging memory.
  const std::vector<VkBufferCopy> &copies(int W, int count, uint32_t P, bool to_device, VkDeviceSize staged = 0) {
    regions.clear();
    if (P == uint32_t(W)) {
      const VkDeviceSize all = VkDeviceSize(W) * VkDeviceSize(count);
      regions.push_back({to_device ? staged : 0, to_device ? 0 : staged, all});
      return regions;
    }
    for (int y = 0; y < count; ++y) {
      const VkDeviceSize packed = staged + VkDeviceSize(y) * VkDeviceSize(W), padded = VkDeviceSize(y) * P;
      regions.push_back({to_device ? packed : padded, to_device ? padded : packed, VkDeviceSize(W)});
    }
    return regions;
  }
};

Result<std::unique_ptr<Context>> Context::create(int device) {
  ATM_PROFILE_SCOPE("gpu.create");
  if (const char *off = std::getenv("ATTOME_GPU"); off && std::string(off) == "off")
    return fail(ErrorCode::EncoderUnavailable, "G_OFF", "The GPU path is switched off (ATTOME_GPU=off).");
  auto self = std::unique_ptr<Context>(new Context());
  self->impl_ = std::make_unique<Impl>();
  ATM_CHECK(self->impl_->init(device));
  return self;
}

Context::~Context() = default;
const Info &Context::info() const { return impl_->info; }
Vulkan &vulkan_of(Context::Impl &impl) { return impl; }

Result<void> Context::blur_nv12(uint8_t *nv12, int W, int H, float sigma, Timing *timing) {
  Effect blur;
  blur.kind = Effect::Kind::blur;
  blur.sigma = sigma;
  return run_effects(nv12, W, H, {blur}, timing);
}

void Context::begin_frame(int width, int height) {
  impl_->frame_w = width;
  impl_->frame_h = height;
  impl_->frame_ops.clear();
  impl_->frame_sources.clear();
  impl_->in_clip = false;
  impl_->target = 0;
}

namespace {
// The op a drawing goes into: the open clip, else a run of drawings over the frame.
Context::Impl::FrameOp &drawing_op(Context::Impl &m) {
  using Kind = Context::Impl::FrameOp::Kind;
  if (!m.in_clip && (m.frame_ops.empty() || m.frame_ops.back().kind != Kind::draw || m.frame_ops.back().target != m.target)) {
    m.frame_ops.emplace_back();
    m.frame_ops.back().target = m.target;
  }
  return m.frame_ops.back();
}
} // namespace

void Context::draw_picture(const VideoDecoder &decoder, const Picture &picture, PictureDraw draw, int halvings) {
  Impl::Drawing d;
  d.picture = picture_image(*decoder.impl_, picture.slot);
  d.halvings = halvings;
  d.draw = std::move(draw);
  drawing_op(*impl_).drawings.push_back(std::move(d));
}

void Context::draw_picture(const VideoDecoder &decoder, const Picture &picture, const Placed &placed, int halvings) {
  Impl::Drawing d;
  d.picture = picture_image(*decoder.impl_, picture.slot);
  d.halvings = halvings;
  d.upright = false;
  d.placed = placed;
  drawing_op(*impl_).drawings.push_back(std::move(d));
}

void Context::draw_source(const Source &source, PictureDraw draw) {
  impl_->frame_sources[source.key] = source;
  Impl::Drawing d;
  d.source = source.key;
  d.draw = std::move(draw);
  drawing_op(*impl_).drawings.push_back(std::move(d));
}

void Context::draw_source(const Source &source, const Placed &placed) {
  impl_->frame_sources[source.key] = source;
  Impl::Drawing d;
  d.source = source.key;
  d.upright = false;
  d.placed = placed;
  drawing_op(*impl_).drawings.push_back(std::move(d));
}

void Context::begin_clip(std::vector<Effect> chain, bool everywhere, int opacity) {
  Impl::FrameOp op;
  op.kind = Impl::FrameOp::Kind::clip;
  op.chain = std::move(chain);
  op.everywhere = everywhere;
  op.amount = opacity;
  op.target = impl_->target;
  impl_->frame_ops.push_back(std::move(op));
  impl_->in_clip = true;
}

void Context::end_clip() { impl_->in_clip = false; }

void Context::adjust(std::vector<Effect> chain, int amount) {
  Impl::FrameOp op;
  op.kind = Impl::FrameOp::Kind::adjust;
  op.chain = std::move(chain);
  op.amount = amount;
  impl_->frame_ops.push_back(std::move(op));
}

void Context::begin_transition() {
  Impl::FrameOp op;
  op.kind = Impl::FrameOp::Kind::split;
  impl_->frame_ops.push_back(std::move(op));
}

void Context::begin_incoming() { impl_->target = 1; }

void Context::end_transition(Transition transition) {
  Impl::FrameOp op;
  op.kind = Impl::FrameOp::Kind::mix;
  op.transition = std::move(transition);
  impl_->frame_ops.push_back(std::move(op));
  impl_->target = 0;
}

Result<void> Context::end_frame(uint8_t *nv12) {
  ATM_PROFILE_SCOPE("gpu.frame");
  Impl &m = *impl_;
  using Kind = Impl::FrameOp::Kind;
  const int W = m.frame_w, H = m.frame_h;
  const uint32_t P = (uint32_t(W) + 3u) & ~3u, uw = uint32_t(W), uh = uint32_t(H);
  const VkDeviceSize luma = VkDeviceSize(P) * uh, size = luma + luma / 2;
  const auto pitch_of = [](int w) { return (uint32_t(w) + 3u) & ~3u; };
  // A source's bytes, as it is kept and drawn from: the luma (or the mask), the chroma, the alpha plane, rows `pitch_of` apart.
  const auto source_bytes = [&](const Source &s) {
    const VkDeviceSize plane = VkDeviceSize(pitch_of(s.width)) * VkDeviceSize(s.height);
    return plane + (s.mask ? 0 : plane / 2) + (s.alpha ? plane : 0);
  };
  const auto size_of = [&](const Impl::Drawing &d) { // a drawing's picture as it is drawn (halved), width and height
    if (!d.source)
      return std::pair{d.picture.width >> d.halvings, d.picture.height >> d.halvings};
    const Source &s = m.frame_sources.at(d.source);
    return std::pair{s.width, s.height};
  };
  // Every drawing gets its own place in `pictures`, its taps or placement in `taps`; every effect its numbers in
  // `tables`; the frame's LUT (one at most) goes to the GPU's memory once.
  struct Where {
    VkDeviceSize picture = 0; // where the picture is drawn from: the copy, or its last half
    std::vector<VkDeviceSize> copies; // a decoded picture: the copy, then each half
    uint32_t taps = 0;
  };
  const auto nv12_bytes = [&](int w, int h) { return VkDeviceSize(pitch_of(w)) * VkDeviceSize(h + h / 2); };
  std::vector<std::vector<Where>> where(m.frame_ops.size());
  std::vector<uint32_t> transition_at(m.frame_ops.size(), 0);
  bool transitions = false;
  std::vector<uint32_t> table_at;
  std::vector<size_t> chain_at(m.frame_ops.size(), 0); // where an op's effects start in table_at
  VkDeviceSize picture_bytes = 4;
  size_t tap_words = 1, table_words = 0;
  const Effect *lut_effect = nullptr;
  bool chains = false;
  constexpr size_t kPlacedWords = 24; // place.comp's numbers of a placement
  for (size_t i = 0; i < m.frame_ops.size(); ++i) {
    const Impl::FrameOp &op = m.frame_ops[i];
    for (const Impl::Drawing &d : op.drawings) {
      Where w;
      if (d.source) {
        w.picture = picture_bytes;
        picture_bytes += source_bytes(m.frame_sources.at(d.source));
      } else {
        for (int k = 0; k <= d.halvings; ++k) {
          w.copies.push_back(picture_bytes);
          picture_bytes += nv12_bytes(d.picture.width >> k, d.picture.height >> k);
        }
        w.picture = w.copies.back();
      }
      w.taps = uint32_t(tap_words);
      tap_words += d.upright ? d.draw.luma_x.size() + d.draw.luma_y.size() + d.draw.chroma_x.size() + d.draw.chroma_y.size() : kPlacedWords;
      where[i].push_back(w);
    }
    if (op.kind == Impl::FrameOp::Kind::mix) {
      transitions = true;
      transition_at[i] = uint32_t(tap_words);
      tap_words += op.transition.table.size();
    }
    chain_at[i] = table_at.size();
    for (const Effect &e : op.chain) {
      chains = true;
      table_at.push_back(uint32_t(table_words));
      table_words += e.table.size();
      if (e.kind == Effect::Kind::lut) {
        if (lut_effect && lut_effect->lut_id != e.lut_id)
          return fail(ErrorCode::EncoderUnavailable, "G_TWO_LUTS", "A frame drawn on the GPU holds one LUT at most.");
        lut_effect = &e;
      }
    }
  }
  if (chains && uw > kMaxRowBytes)
    return fail(ErrorCode::EncoderUnavailable, "G_TOO_WIDE", "The GPU effects take pictures up to " + std::to_string(kMaxRowBytes) + " pixels wide.");
  constexpr VkBufferUsageFlags kWork = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
  ATM_CHECK(m.ensure_buffers(size, table_words * 4, lut_effect ? lut_effect->lut_floats * 4 : 0));
  ATM_CHECK(m.ensure(m.frame, size, kWork, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
  if (transitions)
    ATM_CHECK(m.ensure(m.incoming, size, kWork, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
  ATM_CHECK(m.ensure(m.pictures, picture_bytes, kWork, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
  ATM_CHECK(m.ensure(m.taps, VkDeviceSize(tap_words) * 4, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
  // The sources not kept yet are sent. When they do not fit after the ones kept, the store is emptied (made bigger when
  // the frame's alone do not fit) and all of the frame's are sent again.
  VkDeviceSize fresh = 0;
  for (const auto &[key, s] : m.frame_sources)
    if (!m.kept_at.count(key))
      fresh += source_bytes(s);
  if (m.kept_end + fresh > m.kept.size) {
    m.kept_at.clear();
    m.kept_end = 0;
    fresh = 0;
    for (const auto &[key, s] : m.frame_sources)
      fresh += source_bytes(s);
    ATM_CHECK(m.ensure(m.kept, std::max<VkDeviceSize>(fresh * 2, 1 << 20), kWork, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT));
  }
  ATM_CHECK(m.ensure(m.kept_stage, std::max<VkDeviceSize>(fresh, 4), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT));
  std::vector<VkBufferCopy> sends;
  {
    auto *stage = static_cast<uint8_t *>(m.kept_stage.mapped);
    VkDeviceSize staged = 0;
    for (const auto &[key, s] : m.frame_sources) {
      if (m.kept_at.count(key))
        continue;
      const uint32_t pitch = pitch_of(s.width);
      const VkDeviceSize bytes = source_bytes(s);
      uint8_t *to = stage + staged;
      const auto rows = [&](const uint8_t *from, int from_pitch, int count) {
        for (int r = 0; r < count; ++r, to += pitch)
          std::memcpy(to, from + size_t(r) * size_t(from_pitch), size_t(s.width));
      };
      rows(s.y, s.y_pitch, s.height);
      if (!s.mask)
        rows(s.uv, s.uv_pitch, s.height / 2);
      if (s.alpha)
        rows(s.alpha, s.alpha_pitch, s.height);
      sends.push_back({staged, m.kept_end, bytes});
      m.kept_at[key] = {m.kept_end, bytes};
      m.kept_end += bytes;
      staged += bytes;
    }
  }
  { // the sets of the frame's own shaders point at the buffers as they are now
    const auto point = [&](VkDescriptorSet set, std::initializer_list<std::pair<uint32_t, VkBuffer>> bindings) {
      std::vector<VkDescriptorBufferInfo> infos;
      for (const auto &[binding, buffer] : bindings)
        infos.push_back({buffer, 0, VK_WHOLE_SIZE});
      std::vector<VkWriteDescriptorSet> writes;
      size_t i = 0;
      for (const auto &[binding, buffer] : bindings) {
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        w.dstSet = set;
        w.dstBinding = binding;
        w.descriptorCount = 1;
        w.descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        w.pBufferInfo = &infos[i++];
        writes.push_back(w);
      }
      vkUpdateDescriptorSets(m.device, uint32_t(writes.size()), writes.data(), 0, nullptr);
    };
    // Before a first transition the incoming clip's buffer is not made yet: its sets point at the frame, unused.
    const VkBuffer incoming = m.incoming.buffer ? m.incoming.buffer : m.frame.buffer;
    const VkBuffer targets[4] = {m.frame.buffer, m.a.buffer, m.b.buffer, incoming};
    for (int t = 0; t < 4; ++t)
      point(m.draw_sets[t], {{0, m.pictures.buffer}, {1, targets[t]}, {2, m.taps.buffer}});
    point(m.mix_sets[0], {{0, m.a.buffer}, {1, m.frame.buffer}, {3, m.b.buffer}, {5, m.d.buffer}});
    point(m.mix_sets[1], {{0, m.a.buffer}, {1, incoming}, {3, m.b.buffer}, {5, m.d.buffer}});
    point(m.transition_set, {{0, m.frame.buffer}, {1, m.a.buffer}, {2, m.taps.buffer}, {3, incoming}});
    point(m.half_set, {{0, m.pictures.buffer}, {1, m.pictures.buffer}});
  }
  // The taps of upright drawings, the numbers of placed ones (place.comp's order), the effects' tables.
  auto *tap_out = static_cast<uint32_t *>(m.taps.mapped);
  for (size_t i = 0; i < m.frame_ops.size(); ++i) {
    for (size_t j = 0; j < m.frame_ops[i].drawings.size(); ++j) {
      const Impl::Drawing &d = m.frame_ops[i].drawings[j];
      uint32_t *t = tap_out + where[i][j].taps;
      if (d.upright) {
        for (const std::vector<uint32_t> *part : {&d.draw.luma_x, &d.draw.luma_y, &d.draw.chroma_x, &d.draw.chroma_y}) {
          std::memcpy(t, part->data(), part->size() * 4);
          t += part->size();
        }
        continue;
      }
      const Placed &p = d.placed;
      const Source *s = d.source ? &m.frame_sources.at(d.source) : nullptr;
      const auto [w, h] = size_of(d);
      const uint32_t pitch = pitch_of(w), plane = pitch * uint32_t(h), at = uint32_t(where[i][j].picture);
      const bool mask = s && s->mask;
      const uint32_t numbers[10] = {mask ? 1u : 0u, uint32_t(p.alpha), uint32_t(w), uint32_t(h), pitch, at, at + plane,
                                    s && s->alpha ? at + plane + plane / 2 : 0xFFFFFFFFu, p.cropped ? 1u : 0u,
                                    uint32_t(p.y) | uint32_t(p.u) << 8 | uint32_t(p.v) << 16};
      std::memcpy(t, numbers, sizeof numbers);
      const float floats[14] = {p.px, p.py, p.cos_r, p.sin_r, p.inv_sx, p.inv_sy, p.ax, p.ay, p.u0, p.v0, p.u1, p.v1, p.sx, p.sy};
      std::memcpy(t + 10, floats, sizeof floats);
    }
    const std::vector<uint32_t> &mix_table = m.frame_ops[i].transition.table;
    if (!mix_table.empty())
      std::memcpy(tap_out + transition_at[i], mix_table.data(), mix_table.size() * 4);
    for (size_t e = 0; e < m.frame_ops[i].chain.size(); ++e) {
      const std::vector<uint32_t> &table = m.frame_ops[i].chain[e].table;
      if (!table.empty())
        std::memcpy(static_cast<uint32_t *>(m.tables.mapped) + table_at[chain_at[i] + e], table.data(), table.size() * 4);
    }
  }
  const bool send_lut = lut_effect && lut_effect->lut_id != m.lut_loaded;
  if (send_lut)
    std::memcpy(m.lut_stage.mapped, lut_effect->lut, lut_effect->lut_floats * 4);
  uint32_t shift = 0;
  std::pair<VkPipeline, VkPipeline> rows{};
  if (chains) {
    ATM_TRY(rows, m.rows_for(uw, P, shift));
  }

  VK_TRY("vkResetCommandBuffer", vkResetCommandBuffer(m.cmd, 0));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VK_TRY("vkBeginCommandBuffer", vkBeginCommandBuffer(m.cmd, &bi));
  const auto fill = [&](VkBuffer buffer, uint32_t luma_byte) { // a plain picture: the luma byte, neutral chroma
    vkCmdFillBuffer(m.cmd, buffer, 0, luma, luma_byte * 0x01010101u);
    vkCmdFillBuffer(m.cmd, buffer, luma, luma / 2, 0x80808080u);
  };
  fill(m.frame.buffer, 16); // black
  if (!sends.empty())
    vkCmdCopyBuffer(m.cmd, m.kept_stage.buffer, m.kept.buffer, uint32_t(sends.size()), sends.data());
  if (send_lut) {
    const VkBufferCopy whole{0, 0, VkDeviceSize(lut_effect->lut_floats) * 4};
    vkCmdCopyBuffer(m.cmd, m.lut_stage.buffer, m.lut.buffer, 1, &whole);
  }
  m.compute_to_compute(); // the kept sources are in place before they are copied on
  for (size_t i = 0; i < m.frame_ops.size(); ++i)
    for (size_t j = 0; j < m.frame_ops[i].drawings.size(); ++j) {
      const Impl::Drawing &d = m.frame_ops[i].drawings[j];
      if (!d.source) {
        record_picture_copy(m.cmd, d.picture, m.pictures.buffer, where[i][j].copies[0], pitch_of(d.picture.width));
      } else {
        const Impl::Kept &k = m.kept_at.at(d.source);
        const VkBufferCopy one{k.at, where[i][j].picture, k.bytes};
        vkCmdCopyBuffer(m.cmd, m.kept.buffer, m.pictures.buffer, 1, &one);
      }
    }
  m.compute_to_compute();
  // Pictures drawn much smaller are halved first, each half from the one before.
  for (int k = 1;; ++k) {
    bool any = false;
    for (size_t i = 0; i < m.frame_ops.size(); ++i)
      for (size_t j = 0; j < m.frame_ops[i].drawings.size(); ++j) {
        const Impl::Drawing &d = m.frame_ops[i].drawings[j];
        if (d.source || d.halvings < k)
          continue;
        if (!any) {
          vkCmdBindPipeline(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m.half);
          vkCmdBindDescriptorSets(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m.layout, 0, 1, &m.half_set, 0, nullptr);
        }
        any = true;
        const int w = d.picture.width >> k, h = d.picture.height >> k;
        const uint32_t from_pitch = pitch_of(w * 2), to_pitch = pitch_of(w);
        const VkDeviceSize from = where[i][j].copies[size_t(k - 1)], to = where[i][j].copies[size_t(k)];
        for (uint32_t chroma = 0; chroma < 2; ++chroma) {
          const HalfPass p{uint32_t(from + (chroma ? VkDeviceSize(from_pitch) * VkDeviceSize(2 * h) : 0)), from_pitch,
                           uint32_t(to + (chroma ? VkDeviceSize(to_pitch) * VkDeviceSize(h) : 0)), to_pitch, uint32_t(w), uint32_t(chroma ? h / 2 : h), chroma};
          vkCmdPushConstants(m.cmd, m.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
          vkCmdDispatch(m.cmd, ((to_pitch / 4u) * p.rows + 255u) / 256u, 1, 1);
        }
      }
    if (!any)
      break;
    m.compute_to_compute();
  }
  // The drawings of op i into F, A, B or G (target 0, 1, 2, 3), in order: each goes over what is drawn before it.
  const auto draw_all = [&](size_t i, int target) {
    for (size_t j = 0; j < m.frame_ops[i].drawings.size(); ++j) {
      const Impl::Drawing &dr = m.frame_ops[i].drawings[j];
      const Where &at = where[i][j];
      vkCmdBindDescriptorSets(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m.layout, 0, 1, &m.draw_sets[target], 0, nullptr);
      if (dr.upright) {
        const PictureDraw &d = dr.draw;
        const auto [pw, ph] = size_of(dr);
        const uint32_t pitch = pitch_of(pw);
        const uint32_t ly = at.taps + uint32_t(d.luma_x.size()), cx = ly + uint32_t(d.luma_y.size()), cy = cx + uint32_t(d.chroma_x.size());
        vkCmdBindPipeline(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m.draw);
        const auto plane = [&](const DrawPass &p) {
          if (p.x1 <= p.x0 || p.y1 <= p.y0)
            return;
          vkCmdPushConstants(m.cmd, m.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
          vkCmdDispatch(m.cmd, ((p.x1 + 3u) / 4u - p.x0 / 4u + 63u) / 64u, p.y1 - p.y0, 1);
        };
        plane({0, P, uint32_t(d.x0), uint32_t(d.x1), uint32_t(d.y0), uint32_t(d.y1), uint32_t(at.picture), pitch, 1, at.taps, ly, uint32_t(d.alpha)});
        plane({uint32_t(luma), P, uint32_t(2 * d.cx0), uint32_t(2 * d.cx1), uint32_t(d.cy0), uint32_t(d.cy1),
               uint32_t(at.picture + VkDeviceSize(pitch) * VkDeviceSize(ph)), pitch, 2, cx, cy, uint32_t(d.alpha)});
      } else {
        const Placed &p = dr.placed;
        vkCmdBindPipeline(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m.place);
        const auto plane = [&](const PlacePass &pp) {
          if (pp.x1 <= pp.x0 || pp.y1 <= pp.y0)
            return;
          vkCmdPushConstants(m.cmd, m.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pp, &pp);
          vkCmdDispatch(m.cmd, ((pp.x1 + 3u) / 4u - pp.x0 / 4u + 63u) / 64u, pp.y1 - pp.y0, 1);
        };
        plane({0, P, uint32_t(p.x0), uint32_t(p.x1), uint32_t(p.y0), uint32_t(p.y1), 0, at.taps});
        // Chroma: one U/V pair per 2 x 2 pixels of the box.
        plane({uint32_t(luma), P, uint32_t(2 * (p.x0 / 2)), uint32_t(2 * ((p.x1 + 1) / 2)), uint32_t(p.y0 / 2), uint32_t((p.y1 + 1) / 2), 1, at.taps});
      }
      m.compute_to_compute();
    }
  };
  const VkBufferCopy whole_picture{0, 0, size};
  for (size_t i = 0; i < m.frame_ops.size(); ++i) { // in order: each goes over what is made before it
    const Impl::FrameOp &op = m.frame_ops[i];
    const uint32_t *op_tables = table_at.data() + chain_at[i];
    const VkBuffer target = op.target ? m.incoming.buffer : m.frame.buffer;
    switch (op.kind) {
    case Kind::draw:
      draw_all(i, op.target ? 3 : 0);
      break;
    case Kind::split: // the frame so far is the background of both clips of a transition
      vkCmdCopyBuffer(m.cmd, m.frame.buffer, m.incoming.buffer, 1, &whole_picture);
      m.compute_to_compute();
      break;
    case Kind::mix: { // the two clips mixed into A, which becomes the frame
      const Transition &t = op.transition;
      vkCmdBindPipeline(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m.transition);
      vkCmdBindDescriptorSets(m.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, m.layout, 0, 1, &m.transition_set, 0, nullptr);
      for (uint32_t chroma = 0; chroma < 2; ++chroma) {
        const TransitionPass p{uint32_t(t.kind), uw, uh, P, chroma, transition_at[i], uint32_t(t.amount), (t.horizontal ? 1u : 0u) | (t.from_start ? 2u : 0u)};
        vkCmdPushConstants(m.cmd, m.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof p, &p);
        vkCmdDispatch(m.cmd, ((P / 4) * (chroma ? uh / 2 : uh) + 255) / 256, 1, 1);
      }
      m.compute_to_compute();
      vkCmdCopyBuffer(m.cmd, m.a.buffer, m.frame.buffer, 1, &whole_picture);
      m.compute_to_compute();
      break;
    }
    case Kind::clip: // the renderer's draw_isolated: drawn on its own over black in A, over white in B for the coverage
      fill(m.a.buffer, 16);
      if (!op.everywhere)
        fill(m.b.buffer, 235);
      m.compute_to_compute();
      draw_all(i, 1);
      if (!op.everywhere) {
        draw_all(i, 2);
        m.record_mix({0, uw, uh, P, 0}, P, uh);
      }
      m.record_chain(op.chain, op_tables, uw, uh, P, !op.everywhere, rows.first, rows.second, shift, nullptr);
      if (op.everywhere && op.amount >= 255) { // the clip is all that shows
        vkCmdCopyBuffer(m.cmd, m.a.buffer, target, 1, &whole_picture);
        m.compute_to_compute();
      } else {
        m.record_mix({op.everywhere ? 2u : 3u, uw, uh, P, uint32_t(op.amount)}, P, uh, op.target);
      }
      break;
    case Kind::adjust: // the chain on a copy of the frame, mixed back by the amount
      vkCmdCopyBuffer(m.cmd, m.frame.buffer, m.a.buffer, 1, &whole_picture);
      m.compute_to_compute();
      m.record_chain(op.chain, op_tables, uw, uh, P, false, rows.first, rows.second, shift, nullptr);
      if (op.amount >= 256) {
        vkCmdCopyBuffer(m.cmd, m.a.buffer, m.frame.buffer, 1, &whole_picture);
        m.compute_to_compute();
      } else {
        m.record_mix({1, uw, uh, P, uint32_t(op.amount)}, P, uh);
      }
      break;
    }
  }
  const auto &out = m.copies(W, H + H / 2, P, false);
  vkCmdCopyBuffer(m.cmd, m.frame.buffer, m.download.buffer, uint32_t(out.size()), out.data());
  m.barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
  VK_TRY("vkEndCommandBuffer", vkEndCommandBuffer(m.cmd));
  // The frame waits for the decoding of the pictures it draws (of all the decoding sent, when a picture shares its image
  // with the decoder's references), not for the decoding of the next ones, which goes on meanwhile.
  uint64_t decoded = 0;
  bool reads_pictures = false;
  for (const Impl::FrameOp &op : m.frame_ops)
    for (const Impl::Drawing &d : op.drawings)
      if (!d.source) {
        reads_pictures = true;
        decoded = std::max(decoded, d.picture.shared ? m.video_submitted : d.picture.decoded);
      }
  ATM_CHECK(m.submit(m.queue, m.cmd, 0, decoded));
  if (reads_pictures)
    m.pictures_read = m.submitted;
  ATM_CHECK(m.wait(m.submitted));
  if (send_lut)
    m.lut_loaded = lut_effect->lut_id;
  {
    ATM_PROFILE_SCOPE("gpu.from_staging");
    std::memcpy(nv12, m.download.mapped, size_t(W) * size_t(H) * 3 / 2);
  }
  m.frame_ops.clear();
  m.frame_sources.clear();
  return {};
}

uint8_t *Context::staging(int W, int H) {
  Impl &m = *impl_;
  const uint32_t P = (uint32_t(W) + 3u) & ~3u, uh = uint32_t(H);
  if (!m.ensure_buffers(VkDeviceSize(P) * (uh + uh / 2), 0, 0))
    return nullptr;
  return static_cast<uint8_t *>(m.upload.mapped);
}

Result<void> Context::run_effects(uint8_t *nv12, int W, int H, const std::vector<Effect> &chain, Timing *timing, uint8_t *cover, uint8_t *result) {
  ATM_PROFILE_SCOPE("gpu.effects");
  Impl &m = *impl_;
  const auto t0 = Clock::now();
  const size_t luma = size_t(W) * size_t(H), size = luma + luma / 2;
  if (chain.empty())
    return {};
  if (uint32_t(W) > kMaxRowBytes)
    return fail(ErrorCode::EncoderUnavailable, "G_TOO_WIDE", "The GPU effects take pictures up to " + std::to_string(kMaxRowBytes) + " pixels wide.");
  const uint32_t P = (uint32_t(W) + 3u) & ~3u; // rows on the device: whole 4-byte words
  const uint32_t uw = uint32_t(W), uh = uint32_t(H);
  // The effects' numbers, one after another in the tables buffer.
  std::vector<uint32_t> table_at(chain.size(), 0);
  size_t table_words = 0;
  for (size_t i = 0; i < chain.size(); ++i) {
    table_at[i] = uint32_t(table_words);
    table_words += chain[i].table.size();
  }
  // The LUT of the chain (one at most), sent to the GPU's memory when it is not the one there already.
  const Effect *lut_effect = nullptr;
  for (const Effect &e : chain)
    if (e.kind == Effect::Kind::lut) {
      if (lut_effect && lut_effect->lut_id != e.lut_id)
        return fail(ErrorCode::EncoderUnavailable, "G_TWO_LUTS", "A chain of GPU effects holds one LUT at most.");
      lut_effect = &e;
    }
  ATM_CHECK(m.ensure_buffers(VkDeviceSize(P) * (uh + uh / 2), table_words * 4, lut_effect ? lut_effect->lut_floats * 4 : 0));
  const bool send_lut = lut_effect && lut_effect->lut_id != m.lut_loaded;
  if (send_lut)
    std::memcpy(m.lut_stage.mapped, lut_effect->lut, lut_effect->lut_floats * 4);
  for (size_t i = 0; i < chain.size(); ++i)
    if (!chain[i].table.empty())
      std::memcpy(static_cast<uint32_t *>(m.tables.mapped) + table_at[i], chain[i].table.data(), chain[i].table.size() * 4);
  auto t = Clock::now();
  if (nv12 != m.upload.mapped) { // drawn elsewhere: copied in
    ATM_PROFILE_SCOPE("gpu.to_staging");
    std::memcpy(m.upload.mapped, nv12, size);
  }
  if (cover)
    std::memcpy(static_cast<uint8_t *>(m.upload.mapped) + size, cover, luma);
  const double upload_us = us_since(t);

  uint32_t shift = 0;
  ATM_TRY(const auto rows, m.rows_for(uw, P, shift)); // before recording: a failure leaves nothing half-recorded
  VK_TRY("vkResetCommandBuffer", vkResetCommandBuffer(m.cmd, 0));
  VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  VK_TRY("vkBeginCommandBuffer", vkBeginCommandBuffer(m.cmd, &bi));
  if (m.timestamps) {
    vkCmdResetQueryPool(m.cmd, m.queries, 0, 5);
    vkCmdWriteTimestamp2(m.cmd, VK_PIPELINE_STAGE_2_NONE, m.queries, 0);
  }
  const auto &in = m.copies(W, H + H / 2, P, true);
  vkCmdCopyBuffer(m.cmd, m.upload.buffer, m.a.buffer, uint32_t(in.size()), in.data());
  if (cover) {
    const auto &in_cover = m.copies(W, H, P, true, size);
    vkCmdCopyBuffer(m.cmd, m.upload.buffer, m.d.buffer, uint32_t(in_cover.size()), in_cover.data());
  }
  if (send_lut) {
    const VkBufferCopy whole{0, 0, VkDeviceSize(lut_effect->lut_floats) * 4};
    vkCmdCopyBuffer(m.cmd, m.lut_stage.buffer, m.lut.buffer, 1, &whole);
  }
  m.compute_to_compute();
  if (m.timestamps)
    vkCmdWriteTimestamp2(m.cmd, VK_PIPELINE_STAGE_2_COPY_BIT, m.queries, 1);
  bool marked = false; // the "rows" timestamp: after the first blur's row passes
  m.record_chain(chain, table_at.data(), uw, uh, P, cover != nullptr, rows.first, rows.second, shift, &marked);
  if (m.timestamps) {
    if (!marked)
      vkCmdWriteTimestamp2(m.cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, m.queries, 4);
    vkCmdWriteTimestamp2(m.cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, m.queries, 2);
  }
  const auto &out = m.copies(W, H + H / 2, P, false);
  vkCmdCopyBuffer(m.cmd, m.a.buffer, m.download.buffer, uint32_t(out.size()), out.data());
  if (cover) {
    const auto &out_cover = m.copies(W, H, P, false, size);
    vkCmdCopyBuffer(m.cmd, m.d.buffer, m.download.buffer, uint32_t(out_cover.size()), out_cover.data());
  }
  m.barrier(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
  if (m.timestamps)
    vkCmdWriteTimestamp2(m.cmd, VK_PIPELINE_STAGE_2_COPY_BIT, m.queries, 3);
  VK_TRY("vkEndCommandBuffer", vkEndCommandBuffer(m.cmd));

  ATM_CHECK(m.submit(m.queue, m.cmd));
  ATM_CHECK(m.wait(m.submitted));
  if (send_lut)
    m.lut_loaded = lut_effect->lut_id;

  t = Clock::now();
  {
    ATM_PROFILE_SCOPE("gpu.from_staging");
    std::memcpy(result ? result : nv12, m.download.mapped, size);
  }
  if (cover)
    std::memcpy(cover, static_cast<const uint8_t *>(m.download.mapped) + size, luma);
  const double download_us = us_since(t);
  if (timing) {
    timing->upload_us = upload_us;
    timing->download_us = download_us;
    if (m.timestamps) {
      uint64_t ticks[5] = {};
      vkGetQueryPoolResults(m.device, m.queries, 0, 5, sizeof ticks, ticks, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
      const auto us = [&](uint64_t from, uint64_t to) { return double(to - from) * double(m.timestamp_ns) / 1000.0; };
      timing->compute_us = us(ticks[1], ticks[2]);
      timing->rows_us = us(ticks[1], ticks[4]);
      timing->columns_us = us(ticks[4], ticks[2]);
      timing->gpu_copy_us = us(ticks[0], ticks[1]) + us(ticks[2], ticks[3]);
    }
    timing->total_us = us_since(t0);
  }
  return {};
}

} // namespace atm::gpu

#endif
