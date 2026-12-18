#include "amf_backend.h"

#ifdef GEOCLOUD_HAS_AMF

#include "amf_runtime.h"
#include "h264_utils.h"
#include "nv12_convert.h"

#include <windows.h>

#include <components/ColorSpace.h>
#include <components/VideoEncoderHEVC.h>
#include <components/VideoEncoderVCE.h>
#include <core/Buffer.h>
#include <core/Context.h>
#include <core/Surface.h>
#include <core/VulkanAMF.h>
#include <vsg/utils/ShaderCompiler.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

#define AMF_VKC(x) do { VkResult _r = (x); if (_r != VK_SUCCESS) throw std::runtime_error(std::string(#x) + ": VkResult=" + std::to_string(_r)); } while (0)

void amfCheck(AMF_RESULT res, const char* op) {
  if (res != AMF_OK) {
    throw std::runtime_error(std::string(op) + ": " + geocloud::amfResultToString(res));
  }
}

void amfRequire(bool v, const char* msg) {
  if (!v) throw std::runtime_error(msg);
}

int h264LevelForMode(int w, int fps) {
  if (w == 1280) return fps == 30 ? AMF_H264_LEVEL__3_1 : AMF_H264_LEVEL__3_2;
  return fps == 30 ? AMF_H264_LEVEL__4 : AMF_H264_LEVEL__4_2;
}

// 与 src/render/pattern.cu 完全等价的 BT.709 limited-range RGBA8 -> NV12 计算着色器。
// 每次调用处理 4x2 像素块，向紧密排列的 uint 缓冲写入两行 Y（各 1 uint）与一行 UV（1 uint）。
constexpr const char* kRgbaToNv12CompGlsl = R"glsl(
#version 450
layout(local_size_x = 16, local_size_y = 8) in;

layout(set = 0, binding = 0, rgba8) uniform readonly image2D srcRgba;
layout(set = 0, binding = 1) writeonly buffer Nv12Out {
  uint data[];
} dstNv12;

layout(push_constant) uniform Params {
  int width;
  int height;
} pc;

int luma709(ivec3 c) {
  return clamp(16 + ((47 * c.r + 157 * c.g + 16 * c.b + 128) >> 8), 0, 255);
}

ivec3 loadRgb(int x, int y) {
  vec4 f = imageLoad(srcRgba, ivec2(x, y));
  return ivec3(clamp(round(f.rgb * 255.0), 0.0, 255.0));
}

void main() {
  int x = int(gl_GlobalInvocationID.x) * 4;
  int y = int(gl_GlobalInvocationID.y) * 2;
  if (x >= pc.width || y >= pc.height) return;

  ivec3 c00 = loadRgb(x + 0, y + 0);
  ivec3 c10 = loadRgb(x + 1, y + 0);
  ivec3 c20 = loadRgb(x + 2, y + 0);
  ivec3 c30 = loadRgb(x + 3, y + 0);

  ivec3 c01 = loadRgb(x + 0, y + 1);
  ivec3 c11 = loadRgb(x + 1, y + 1);
  ivec3 c21 = loadRgb(x + 2, y + 1);
  ivec3 c31 = loadRgb(x + 3, y + 1);

  uint yRow0 = uint(luma709(c00))
             | (uint(luma709(c10)) << 8)
             | (uint(luma709(c20)) << 16)
             | (uint(luma709(c30)) << 24);
  uint yRow1 = uint(luma709(c01))
             | (uint(luma709(c11)) << 8)
             | (uint(luma709(c21)) << 16)
             | (uint(luma709(c31)) << 24);

  int strideU32 = pc.width >> 2;
  int xU32 = x >> 2;
  dstNv12.data[y * strideU32 + xU32] = yRow0;
  dstNv12.data[(y + 1) * strideU32 + xU32] = yRow1;

  ivec3 sumL = c00 + c10 + c01 + c11;
  ivec3 sumR = c20 + c30 + c21 + c31;

  int u0 = clamp((131072 - 26 * sumL.r - 87 * sumL.g + 113 * sumL.b + 512) >> 10, 0, 255);
  int v0 = clamp((131072 + 113 * sumL.r - 103 * sumL.g - 10 * sumL.b + 512) >> 10, 0, 255);
  int u1 = clamp((131072 - 26 * sumR.r - 87 * sumR.g + 113 * sumR.b + 512) >> 10, 0, 255);
  int v1 = clamp((131072 + 113 * sumR.r - 103 * sumR.g - 10 * sumR.b + 512) >> 10, 0, 255);

  uint uvWord = uint(u0) | (uint(v0) << 8) | (uint(u1) << 16) | (uint(v1) << 24);
  int uvBaseU32 = pc.height * strideU32;
  dstNv12.data[uvBaseU32 + (y >> 1) * strideU32 + xU32] = uvWord;
}
)glsl";

class AmfVideoBackend final : public IVideoBackend {
public:
  ~AmfVideoBackend() override {
    cleanup();
  }

  void init(const VideoBackendConfig& cfg) override {
    frameWidth_ = cfg.quality.w;
    frameHeight_ = cfg.quality.h;
    frameRate_ = cfg.quality.fps;
    targetKbps_ = cfg.quality.kbps;
    levelCeiling_ = cfg.levelCeiling;
    compatibilityMode_ = cfg.compatibilityMode;
    amfRequire((frameWidth_ % 4) == 0 && (frameHeight_ % 2) == 0,
               "AMF backend requires width divisible by 4 and height divisible by 2");

    if (const char* mode = std::getenv("GEOCLOUD_INTEROP_MODE"); mode && *mode) {
      std::string m(mode);
      amfRequire(m == "direct" || m == "copy", "GEOCLOUD_INTEROP_MODE must be direct or copy");
      direct_ = (m == "direct");
    }
    const char* execution = std::getenv("GEOCLOUD_EXECUTION");
    pipeline_ = execution && std::string(execution) == "pipeline";
    amfRequire(!pipeline_ || direct_, "Pipeline requires Direct mode");

    std::string codec = compatibilityMode_
                            ? "h264"
                            : (std::getenv("GEOCLOUD_WORKER_CODEC") ? std::getenv("GEOCLOUD_WORKER_CODEC") : "h265");
    amfRequire(codec == "h264" || codec == "h265", "Invalid video codec");
    hevc_ = (codec == "h265");

    profileName_ = compatibilityMode_
                       ? "baseline"
                       : (std::getenv("GEOCLOUD_H264_PROFILE") ? std::getenv("GEOCLOUD_H264_PROFILE") : "baseline");
    amfRequire(profileName_ == "baseline" || profileName_ == "main" || profileName_ == "high",
               "Invalid H264 profile");

    // 1. 建立或复用 Vulkan 设备与共享 AMFContext1。
    if (cfg.sharedDevice) {
      adoptedDevice_ = true;
      sharedQueueMutex_ = cfg.queueMutex;
      amfRequire(cfg.sharedDevice->instance && cfg.sharedDevice->physical && cfg.sharedDevice->device,
                 "AmfVideoBackend requires live shared VkDevice");
      scene_.instance = cfg.sharedDevice->instance;
      scene_.physical = cfg.sharedDevice->physical;
      scene_.device = cfg.sharedDevice->device;
      vkInstance_ = scene_.instance->vk();
      vkPhysical_ = scene_.physical->vk();
      vkDevice_ = scene_.device->vk();
      family_ = findGraphicsQueueFamily(vkPhysical_);
      if (cfg.sharedAmfContext && cfg.sharedAmfContext->context) {
        amfCtx_ = cfg.sharedAmfContext;
      } else {
        ownedAmfCtx_ = std::make_shared<geocloud::AmfVulkanContext>();
        ownedAmfCtx_->init(vkInstance_, vkPhysical_, vkDevice_);
        amfCtx_ = ownedAmfCtx_;
      }
    } else {
      scene_.createInstance();
      vkInstance_ = scene_.instance->vk();
      auto devices = scene_.instance->getPhysicalDevices();
      amfRequire(!devices.empty(), "No Vulkan physical devices available for AMF");
      vsg::ref_ptr<vsg::PhysicalDevice> pick;
      for (const auto& d : devices) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(d->vk(), &props);
        if (props.vendorID == 0x1002 && props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) {
          pick = d;
          break;
        }
      }
      if (!pick) {
        for (const auto& d : devices) {
          VkPhysicalDeviceProperties props{};
          vkGetPhysicalDeviceProperties(d->vk(), &props);
          if (props.vendorID == 0x1002) {
            pick = d;
            break;
          }
        }
      }
      if (!pick) pick = devices.front();
      vkPhysical_ = pick->vk();
      family_ = findGraphicsQueueFamily(vkPhysical_);
      auto extraExts = geocloud::AmfRuntime::instance().querySupportedVulkanDeviceExtensions(vkPhysical_);
      scene_.createDevice(vkPhysical_, family_, extraExts, true);
      vkDevice_ = scene_.device->vk();
      ownedAmfCtx_ = std::make_shared<geocloud::AmfVulkanContext>();
      ownedAmfCtx_->init(vkInstance_, vkPhysical_, vkDevice_);
      amfCtx_ = ownedAmfCtx_;
    }

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(vkPhysical_, &props);
    std::cout << "[OK] GPU: " << props.deviceName << " | AMD AMF Vulkan backend\n";

    // 2. 编译 RGBA8 -> NV12 计算管线、创建离屏槽位、AMF NV12 表面与 VSG 场景渲染器。
    setupComputePipeline();
    setupVulkanSlots(cfg.modelPath, cfg.prepared);

    // 3. 初始化 AMF 硬件编码器（接收 NV12 Vulkan 表面）。
    initAmfPipeline();
  }

  const char* backendName() const override { return "AMF"; }
  SceneRenderer& scene() override { return scene_; }
  const SceneRenderer& scene() const override { return scene_; }
  VkDevice vkDevice() const override { return vkDevice_; }
  uint32_t queueFamily() const override { return family_; }
  std::mutex* sharedQueueMutex() const override { return sharedQueueMutex_; }
  bool isHevc() const override { return hevc_; }
  bool isPipeline() const override { return pipeline_; }
  size_t copyCount() const override { return copyCount_; }
  int frameWidth() const override { return frameWidth_; }
  int frameHeight() const override { return frameHeight_; }
  int frameRate() const override { return frameRate_; }
  const HevcSps942& hevcSps() const override { return hevcSps_; }

  std::string profile() override {
    std::lock_guard<std::mutex> lock(amfCtx_->submitMutex);
    std::vector<unsigned char> extra = queryExtradataLocked();
    if (extra.empty()) {
      extra = probeSequenceHeadersLocked();
    }
    extradata_ = extra;
    amfRequire(!extra.empty(), "AMF encoder produced empty sequence header");
    if (hevc_) {
      hevcSps_ = readHevcSps942(extra.data(), extra.size());
      validateHevcSps942(hevcSps_, frameWidth_, frameHeight_, frameRate_);
      return describeHevc942(hevcSps_);
    }
    return spsProfile(extra.data(), extra.size());
  }

  bool reconfigureRate(const Quality95& target, const std::string& negotiated) override {
    amfRequire(hevc_ && target.w == frameWidth_ && target.h == frameHeight_,
               "Invalid in-place rate change");
    std::lock_guard<std::mutex> lock(amfCtx_->submitMutex);
    const int prevKbps = targetKbps_;
    const int prevFps = frameRate_;
    const AMF_RESULT r1 = applyDynamicRateLocked(target.kbps, target.fps);
    if (r1 != AMF_OK) {
      std::cerr << "[QUALITY RECONFIGURE REJECTED] AMF=" << geocloud::amfResultToString(r1) << std::endl;
      applyDynamicRateLocked(prevKbps, prevFps);
      return false;
    }
    targetKbps_ = target.kbps;
    frameRate_ = target.fps;
    pendingForceIdr_ = true;

    std::vector<unsigned char> extra = queryExtradataLocked();
    if (!extra.empty()) {
      const auto sps = readHevcSps942(extra.data(), extra.size());
      validateHevcSps942(sps, frameWidth_, frameHeight_, frameRate_);
      if (describeHevc942(sps) != negotiated) {
        applyDynamicRateLocked(prevKbps, prevFps);
        targetKbps_ = prevKbps;
        frameRate_ = prevFps;
        throw std::runtime_error("Reconfigured AMF SPS differs from negotiated envelope");
      }
      hevcSps_ = sps;
      extradata_ = std::move(extra);
    }
    return true;
  }

  void activateDeviceOnCurrentThread() override {}

  std::unique_ptr<EncoderThreadGuard> bindEncoderThread() override {
    return nullptr;
  }

  bool renderAndQueue(uint64_t frameIndex, int patternFrame, bool skipQueueLock,
                      geocloud::DesktopPreview* preview) override {
    auto& slot = slots_[frameIndex % slots_.size()];
    const bool capturePreview = preview && preview->shouldCapture();
    if (capturePreview) {
      ensurePreviewBuffer(slot);
    }
    renderSlot(slot, patternFrame, skipQueueLock, capturePreview);
    return capturePreview;
  }

  void waitFrameReady(uint64_t frameIndex, bool doRender, bool previewQueued,
                      geocloud::DesktopPreview* preview) override {
    if (!doRender) return;
    auto& slot = slots_[frameIndex % slots_.size()];
    if (slot.used) {
      AMF_VKC(vkWaitForFences(vkDevice_, 1, &slot.fence, VK_TRUE, 10000000000ull));
    }
    if (previewQueued && preview && slot.previewMapped) {
      preview->publishRgba(slot.previewMapped, size_t(frameWidth_) * 4);
    }
  }

  rtc::binary encodeFrame(uint64_t frameIndex, uint64_t timestamp,
                          bool doRender, bool forceIdr) override {
    auto& slot = slots_[frameIndex % slots_.size()];
    const bool effectiveIdr = forceIdr || pendingForceIdr_;
    pendingForceIdr_ = false;

    std::lock_guard<std::mutex> lock(amfCtx_->submitMutex);

    if (doRender && slot.nv12VkSurface) {
      // renderSlot 已将 nv12Image 转换至 GENERAL 并等待 fence 完成。
      slot.nv12VkSurface->eCurrentLayout = static_cast<amf_uint32>(VK_IMAGE_LAYOUT_GENERAL);
      slot.nv12VkSurface->Sync.bSubmitted = false;
    }

    auto& surf = slot.nv12Surface;
    surf->SetFrameType(amf::AMF_FRAME_PROGRESSIVE);
    surf->SetPts(static_cast<amf_pts>(timestamp));
    if (hevc_) {
      surf->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE,
                        static_cast<amf_int64>(effectiveIdr ? AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR
                                                            : AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_NONE));
      surf->SetProperty(AMF_VIDEO_ENCODER_HEVC_INSERT_HEADER, effectiveIdr);
    } else {
      surf->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE,
                        static_cast<amf_int64>(effectiveIdr ? AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR
                                                            : AMF_VIDEO_ENCODER_PICTURE_TYPE_NONE));
      surf->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, effectiveIdr);
      surf->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, effectiveIdr);
    }

    submitWithRetry(encoder_.GetPtr(), surf.GetPtr(), "AMFVideoEncoder::SubmitInput");
    amf::AMFDataPtr encOut = queryOutputWithWait(encoder_.GetPtr(), "AMFVideoEncoder::QueryOutput");
    amf::AMFBufferPtr buffer(encOut);
    amfRequire(buffer != nullptr && buffer->GetSize() > 0 && buffer->GetNative() != nullptr,
               "AMF empty encoded packet");

    const size_t n = buffer->GetSize();
    rtc::binary packet(n);
    std::memcpy(packet.data(), buffer->GetNative(), n);

    // 保险兜底：若驱动在强制 IDR 帧未自动附带 VPS/SPS/PPS，则前置缓存的 sequence header。
    if (hevc_ && effectiveIdr && !extradata_.empty() && !hevcIdrHeaders942(packet)) {
      rtc::binary combined(extradata_.size() + packet.size());
      std::memcpy(combined.data(), extradata_.data(), extradata_.size());
      std::memcpy(combined.data() + extradata_.size(), packet.data(), packet.size());
      packet = std::move(combined);
    }
    return packet;
  }

  double queryPipelineGpuMs(uint64_t frameIndex) override {
    if (!pipelineQueries_) return 0.0;
    const size_t idx = frameIndex % slots_.size();
    uint64_t q[2]{};
    auto status = vkGetQueryPoolResults(vkDevice_, pipelineQueries_, uint32_t(idx * 2), 2,
                                        sizeof(q), q, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT);
    if (status == VK_NOT_READY) return -1.0;
    AMF_VKC(status);
    const uint64_t mask = timestampBits_ == 64 ? ~uint64_t(0) : ((uint64_t(1) << timestampBits_) - 1);
    return double((q[1] - q[0]) & mask) * timestampPeriod_ / 1e6;
  }

  void renderStartupPreview(geocloud::DesktopPreview& preview) override {
    auto& slot = slots_.front();
    ensurePreviewBuffer(slot);
    renderSlot(slot, 0, false, true);
    AMF_VKC(vkWaitForFences(vkDevice_, 1, &slot.fence, VK_TRUE, 10000000000ull));
    if (slot.previewMapped) {
      preview.publishRgba(slot.previewMapped, size_t(frameWidth_) * 4);
    }
  }

  void drain() override {
    for (auto& slot : slots_) {
      if (slot.fence && slot.used) {
        vkWaitForFences(vkDevice_, 1, &slot.fence, VK_TRUE, 10000000000ull);
      }
    }
  }

  void finishEos(bool hasFrames) override {
    if (!hasFrames || !encoder_ || !amfCtx_) return;
    std::lock_guard<std::mutex> lock(amfCtx_->submitMutex);
    encoder_->Drain();
    for (int i = 0; i < 32; ++i) {
      amf::AMFDataPtr data;
      const AMF_RESULT res = encoder_->QueryOutput(&data);
      if (res == AMF_EOF || (res == AMF_OK && !data)) break;
      if (res == AMF_REPEAT) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
        continue;
      }
      if (res != AMF_OK) break;
    }
    encoder_->Flush();
  }

private:
  struct Slot {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory imem = VK_NULL_HANDLE;
    VkDeviceSize imemSize = 0;
    VkImageView view = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
    VkCommandBuffer pre = VK_NULL_HANDLE;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool used = false;

    VkBuffer nv12Buffer = VK_NULL_HANDLE;
    VkDeviceMemory nv12BufferMem = VK_NULL_HANDLE;
    VkDescriptorSet computeDescSet = VK_NULL_HANDLE;

    amf::AMFSurfacePtr nv12Surface;
    amf::AMFVulkanSurface* nv12VkSurface = nullptr;
    VkImage nv12Image = VK_NULL_HANDLE;

    VkBuffer previewBuffer = VK_NULL_HANDLE;
    VkDeviceMemory previewMem = VK_NULL_HANDLE;
    void* previewMapped = nullptr;
  };

  static uint32_t findGraphicsQueueFamily(VkPhysicalDevice phys) {
    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> qs(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(phys, &qn, qs.data());
    for (uint32_t i = 0; i < qn; ++i) {
      if (qs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) return i;
    }
    throw std::runtime_error("AMF backend: no graphics queue family");
  }

  uint32_t findMemoryType(uint32_t typeBits, VkMemoryPropertyFlags desired) const {
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(vkPhysical_, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i) {
      if ((typeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & desired) == desired) {
        return i;
      }
    }
    throw std::runtime_error("AMF backend: no suitable Vulkan memory type");
  }

  void setupComputePipeline() {
    auto stage = vsg::ShaderStage::create(VK_SHADER_STAGE_COMPUTE_BIT, "main", kRgbaToNv12CompGlsl);
    vsg::ShaderCompiler compiler;
    amfRequire(compiler.compile(stage) && stage->module && !stage->module->code.empty(),
               "AMF backend: failed to compile RGBA->NV12 Vulkan compute shader");

    VkShaderModuleCreateInfo smci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    smci.codeSize = stage->module->code.size() * sizeof(uint32_t);
    smci.pCode = stage->module->code.data();
    AMF_VKC(vkCreateShaderModule(vkDevice_, &smci, nullptr, &computeShader_));

    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding = 0;
    bindings[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    bindings[1].binding = 1;
    bindings[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;

    VkDescriptorSetLayoutCreateInfo dslci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    dslci.bindingCount = 2;
    dslci.pBindings = bindings;
    AMF_VKC(vkCreateDescriptorSetLayout(vkDevice_, &dslci, nullptr, &computeDescLayout_));

    VkPushConstantRange pcr{};
    pcr.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    pcr.offset = 0;
    pcr.size = sizeof(int) * 2;

    VkPipelineLayoutCreateInfo plci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    plci.setLayoutCount = 1;
    plci.pSetLayouts = &computeDescLayout_;
    plci.pushConstantRangeCount = 1;
    plci.pPushConstantRanges = &pcr;
    AMF_VKC(vkCreatePipelineLayout(vkDevice_, &plci, nullptr, &computePipeLayout_));

    VkComputePipelineCreateInfo cpci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = computeShader_;
    cpci.stage.pName = "main";
    cpci.layout = computePipeLayout_;
    AMF_VKC(vkCreateComputePipelines(vkDevice_, VK_NULL_HANDLE, 1, &cpci, nullptr, &computePipeline_));

    VkDescriptorPoolSize poolSizes[2]{};
    poolSizes[0] = {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, uint32_t(SLOTS)};
    poolSizes[1] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, uint32_t(SLOTS)};
    VkDescriptorPoolCreateInfo dpci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    dpci.maxSets = uint32_t(SLOTS);
    dpci.poolSizeCount = 2;
    dpci.pPoolSizes = poolSizes;
    AMF_VKC(vkCreateDescriptorPool(vkDevice_, &dpci, nullptr, &computeDescPool_));
  }

  void ensurePreviewBuffer(Slot& s) {
    if (s.previewBuffer) return;
    const VkDeviceSize size = VkDeviceSize(frameWidth_) * frameHeight_ * 4;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    AMF_VKC(vkCreateBuffer(vkDevice_, &bi, nullptr, &s.previewBuffer));
    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(vkDevice_, s.previewBuffer, &mr);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = mr.size;
    ai.memoryTypeIndex = findMemoryType(mr.memoryTypeBits,
                                        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    AMF_VKC(vkAllocateMemory(vkDevice_, &ai, nullptr, &s.previewMem));
    AMF_VKC(vkBindBufferMemory(vkDevice_, s.previewBuffer, s.previewMem, 0));
    AMF_VKC(vkMapMemory(vkDevice_, s.previewMem, 0, size, 0, &s.previewMapped));
  }

  void setupVulkanSlots(const std::string& modelPath, vsg::ref_ptr<vsg::Node> prepared) {
    vkGetDeviceQueue(vkDevice_, family_, 0, &queue_);

    VkCommandPoolCreateInfo pc{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pc.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pc.queueFamilyIndex = family_;
    AMF_VKC(vkCreateCommandPool(vkDevice_, &pc, nullptr, &pool_));

    VkAttachmentDescription att{};
    att.format = VK_FORMAT_R8G8B8A8_UNORM;
    att.samples = VK_SAMPLE_COUNT_1_BIT;
    att.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    att.initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    att.finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkAttachmentReference ar{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &ar;
    VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rp.attachmentCount = 1;
    rp.pAttachments = &att;
    rp.subpassCount = 1;
    rp.pSubpasses = &sub;
    AMF_VKC(vkCreateRenderPass(vkDevice_, &rp, nullptr, &pass_));

    const VkDeviceSize nv12Bytes = VkDeviceSize(frameWidth_) * frameHeight_ * 3 / 2;

    slots_.resize(SLOTS);
    std::vector<VkImage> sharedImages;
    for (auto& s : slots_) {
      VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
      ci.imageType = VK_IMAGE_TYPE_2D;
      ci.format = VK_FORMAT_R8G8B8A8_UNORM;
      ci.extent = {uint32_t(frameWidth_), uint32_t(frameHeight_), 1};
      ci.mipLevels = 1;
      ci.arrayLayers = 1;
      ci.samples = VK_SAMPLE_COUNT_1_BIT;
      ci.tiling = VK_IMAGE_TILING_OPTIMAL;
      ci.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                 VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
                 VK_IMAGE_USAGE_STORAGE_BIT;
      ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      AMF_VKC(vkCreateImage(vkDevice_, &ci, nullptr, &s.image));

      VkMemoryRequirements mr{};
      vkGetImageMemoryRequirements(vkDevice_, s.image, &mr);
      VkMemoryDedicatedAllocateInfo ded{VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO};
      ded.image = s.image;
      VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
      ai.pNext = &ded;
      ai.allocationSize = mr.size;
      ai.memoryTypeIndex = findMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      AMF_VKC(vkAllocateMemory(vkDevice_, &ai, nullptr, &s.imem));
      AMF_VKC(vkBindImageMemory(vkDevice_, s.image, s.imem, 0));
      s.imemSize = mr.size;

      VkImageViewCreateInfo iv{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      iv.image = s.image;
      iv.viewType = VK_IMAGE_VIEW_TYPE_2D;
      iv.format = ci.format;
      iv.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      AMF_VKC(vkCreateImageView(vkDevice_, &iv, nullptr, &s.view));

      VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
      fb.renderPass = pass_;
      fb.attachmentCount = 1;
      fb.pAttachments = &s.view;
      fb.width = frameWidth_;
      fb.height = frameHeight_;
      fb.layers = 1;
      AMF_VKC(vkCreateFramebuffer(vkDevice_, &fb, nullptr, &s.fb));

      // Device-local 线性 NV12 中转缓冲（Compute 写入 -> vkCmdCopyBufferToImage 到 AMF NV12 VkImage）。
      VkBufferCreateInfo bci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
      bci.size = nv12Bytes;
      bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
      AMF_VKC(vkCreateBuffer(vkDevice_, &bci, nullptr, &s.nv12Buffer));
      VkMemoryRequirements bmr{};
      vkGetBufferMemoryRequirements(vkDevice_, s.nv12Buffer, &bmr);
      VkMemoryAllocateInfo bai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
      bai.allocationSize = bmr.size;
      bai.memoryTypeIndex = findMemoryType(bmr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
      AMF_VKC(vkAllocateMemory(vkDevice_, &bai, nullptr, &s.nv12BufferMem));
      AMF_VKC(vkBindBufferMemory(vkDevice_, s.nv12Buffer, s.nv12BufferMem, 0));

      // 绑定 Compute 描述符集（binding 0 = RGBA8 storage image, binding 1 = NV12 storage buffer）。
      VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
      dsai.descriptorPool = computeDescPool_;
      dsai.descriptorSetCount = 1;
      dsai.pSetLayouts = &computeDescLayout_;
      AMF_VKC(vkAllocateDescriptorSets(vkDevice_, &dsai, &s.computeDescSet));

      VkDescriptorImageInfo imgInfo{};
      imgInfo.imageView = s.view;
      imgInfo.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
      VkDescriptorBufferInfo bufInfo{};
      bufInfo.buffer = s.nv12Buffer;
      bufInfo.offset = 0;
      bufInfo.range = nv12Bytes;
      VkWriteDescriptorSet writes[2]{};
      writes[0].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[0].dstSet = s.computeDescSet;
      writes[0].dstBinding = 0;
      writes[0].descriptorCount = 1;
      writes[0].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
      writes[0].pImageInfo = &imgInfo;
      writes[1].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
      writes[1].dstSet = s.computeDescSet;
      writes[1].dstBinding = 1;
      writes[1].descriptorCount = 1;
      writes[1].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      writes[1].pBufferInfo = &bufInfo;
      vkUpdateDescriptorSets(vkDevice_, 2, writes, 0, nullptr);

      // 由 AMF 在共享 VkDevice 上分配原生 Vulkan NV12 表面，确保格式/内存完全匹配 VCN 编码器。
      {
        std::lock_guard<std::mutex> lock(amfCtx_->submitMutex);
        amfCheck(amfCtx_->context->AllocSurface(amf::AMF_MEMORY_VULKAN, amf::AMF_SURFACE_NV12,
                                                frameWidth_, frameHeight_, &s.nv12Surface),
                 "AMF AllocSurface(NV12 slot)");
      }
      auto* plane0 = s.nv12Surface->GetPlaneAt(0);
      auto* view0 = plane0 ? static_cast<amf::AMFVulkanView*>(plane0->GetNative()) : nullptr;
      amfRequire(view0 && view0->pSurface && view0->pSurface->hImage != VK_NULL_HANDLE,
                 "AMF NV12 slot surface missing native VkImage");
      s.nv12VkSurface = view0->pSurface;
      s.nv12Image = view0->pSurface->hImage;

      VkCommandBufferAllocateInfo ca{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
      ca.commandPool = pool_;
      ca.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
      ca.commandBufferCount = 1;
      AMF_VKC(vkAllocateCommandBuffers(vkDevice_, &ca, &s.cmd));
      if (direct_) AMF_VKC(vkAllocateCommandBuffers(vkDevice_, &ca, &s.pre));

      VkFenceCreateInfo fc{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
      AMF_VKC(vkCreateFence(vkDevice_, &fc, nullptr, &s.fence));
      if (direct_) sharedImages.push_back(s.image);
    }

    uint32_t qn = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(vkPhysical_, &qn, nullptr);
    std::vector<VkQueueFamilyProperties> qs(qn);
    vkGetPhysicalDeviceQueueFamilyProperties(vkPhysical_, &qn, qs.data());
    timestampBits_ = qs[family_].timestampValidBits;
    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(vkPhysical_, &props);
    timestampPeriod_ = props.limits.timestampPeriod;
    if (pipeline_ && timestampBits_) {
      VkQueryPoolCreateInfo qp{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
      qp.queryType = VK_QUERY_TYPE_TIMESTAMP;
      qp.queryCount = uint32_t(2 * slots_.size());
      AMF_VKC(vkCreateQueryPool(vkDevice_, &qp, nullptr, &pipelineQueries_));
    }

    scene_.init(family_, frameWidth_, frameHeight_, sharedImages, !pipeline_, pipeline_, &modelPath, prepared);
    std::cout << "[OK] AMF Vulkan slots=" << slots_.size()
              << " mode=" << (direct_ ? "direct" : "copy")
              << " timestampValidBits=" << timestampBits_
              << (adoptedDevice_ ? " sharedVkDevice=1" : "") << "\n";
  }

  void initAmfPipeline() {
    auto* fac = geocloud::AmfRuntime::instance().factory();
    std::lock_guard<std::mutex> lock(amfCtx_->submitMutex);

    const wchar_t* compId = hevc_ ? AMFVideoEncoder_HEVC : AMFVideoEncoderVCE_AVC;
    amfCheck(fac->CreateComponent(amfCtx_->context.GetPtr(), compId, &encoder_),
             hevc_ ? "AMF CreateComponent(HEVC)" : "AMF CreateComponent(AVC)");

    std::cout << "[HD CODEC REQUEST] " << (hevc_ ? "h265" : "h264")
              << " profile=" << (hevc_ ? "main" : profileName_) << std::endl;

    if (hevc_) {
      configureHevcEncoderLocked();
    } else {
      configureAvcEncoderLocked();
    }

    amfCheck(encoder_->Init(amf::AMF_SURFACE_NV12, frameWidth_, frameHeight_),
             hevc_ ? "AMFVideoEncoder_HEVC::Init" : "AMFVideoEncoderVCE_AVC::Init");
    std::cout << "[OK] AMD AMF " << (hevc_ ? "H.265" : "H.264") << " initialized: "
              << frameWidth_ << "x" << frameHeight_ << " " << frameRate_
              << "fps, ultra-low-latency, no B frames (Vulkan Compute NV12)\n";
  }

  void configureHevcEncoderLocked() {
    const amf_int64 bitrate = static_cast<amf_int64>(targetKbps_) * 1000;
    const amf_int64 vbv = std::max<amf_int64>(bitrate / std::max(1, frameRate_), 65536);

    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_USAGE,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_USAGE_ULTRA_LOW_LATENCY));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PROFILE,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_PROFILE_MAIN));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TIER,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_TIER_MAIN));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PROFILE_LEVEL,
                          static_cast<amf_int64>(levelCeiling_ > 0 ? levelCeiling_ : requiredHevc942(frameWidth_, frameHeight_, frameRate_)));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_QUALITY_PRESET_BALANCED));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMESIZE, AMFConstructSize(frameWidth_, frameHeight_));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, AMFConstructRate(frameRate_, 1));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_ASPECT_RATIO, AMFConstructRatio(1, 1));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_LOWLATENCY_MODE, true);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_MAX_NUM_REFRAMES, static_cast<amf_int64>(1));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_MAX_NUM_TEMPORAL_LAYERS, static_cast<amf_int64>(1));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_NUM_TEMPORAL_LAYERS, static_cast<amf_int64>(1));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_GOP_SIZE, static_cast<amf_int64>(0));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_NUM_GOPS_PER_IDR, static_cast<amf_int64>(0));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_HEADER_INSERTION_MODE_IDR_ALIGNED));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_METHOD_CBR));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, bitrate);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, bitrate);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_VBV_BUFFER_SIZE, vbv);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_INITIAL_VBV_BUFFER_FULLNESS, static_cast<amf_int64>(64));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_ENFORCE_HRD, true);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FILLER_DATA_ENABLE, false);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_RATE_CONTROL_SKIP_FRAME_ENABLE, false);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_COLOR_BIT_DEPTH,
                          static_cast<amf_int64>(AMF_COLOR_BIT_DEPTH_8));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_INPUT_FULL_RANGE_COLOR, false);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_FULL_RANGE_COLOR,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_NOMINAL_RANGE_STUDIO));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_INPUT_COLOR_PROFILE,
                          static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PROFILE,
                          static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_COLOR_PRIMARIES,
                          static_cast<amf_int64>(AMF_COLOR_PRIMARIES_BT709));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_TRANSFER_CHARACTERISTIC,
                          static_cast<amf_int64>(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_OUTPUT_MATRIX_COEFF,
                          static_cast<amf_int64>(AMF_COLOR_MATRIX_COEFF_BT_709));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_QUERY_TIMEOUT, static_cast<amf_int64>(20));
  }

  void configureAvcEncoderLocked() {
    const amf_int64 bitrate = static_cast<amf_int64>(targetKbps_) * 1000;
    const amf_int64 vbv = std::max<amf_int64>(bitrate / std::max(1, frameRate_), 65536);
    const amf_int64 avcProfile =
        profileName_ == "high" ? AMF_VIDEO_ENCODER_PROFILE_HIGH
        : profileName_ == "main" ? AMF_VIDEO_ENCODER_PROFILE_MAIN
                                 : AMF_VIDEO_ENCODER_PROFILE_CONSTRAINED_BASELINE;

    encoder_->SetProperty(AMF_VIDEO_ENCODER_USAGE,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_USAGE_ULTRA_LOW_LATENCY));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_PROFILE, avcProfile);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_PROFILE_LEVEL,
                          static_cast<amf_int64>(h264LevelForMode(frameWidth_, frameRate_)));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_SCANTYPE,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_SCANTYPE_PROGRESSIVE));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_QUALITY_PRESET,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_QUALITY_PRESET_BALANCED));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_FRAMESIZE, AMFConstructSize(frameWidth_, frameHeight_));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, AMFConstructRate(frameRate_, 1));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_ASPECT_RATIO, AMFConstructRatio(1, 1));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_LOWLATENCY_MODE, true);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_MAX_CONSECUTIVE_BPICTURES, static_cast<amf_int64>(0));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_B_PIC_PATTERN, static_cast<amf_int64>(0));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_MAX_NUM_REFRAMES, static_cast<amf_int64>(1));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_IDR_PERIOD, static_cast<amf_int64>(0));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_HEADER_INSERTION_SPACING, static_cast<amf_int64>(0));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_CABAC_ENABLE,
                          static_cast<amf_int64>(profileName_ == "baseline" ? AMF_VIDEO_ENCODER_CALV
                                                                            : AMF_VIDEO_ENCODER_CABAC));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD,
                          static_cast<amf_int64>(AMF_VIDEO_ENCODER_RATE_CONTROL_METHOD_CBR));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, bitrate);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, bitrate);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, vbv);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_INITIAL_VBV_BUFFER_FULLNESS, static_cast<amf_int64>(64));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_ENFORCE_HRD, true);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_FILLER_DATA_ENABLE, false);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_RATE_CONTROL_SKIP_FRAME_ENABLE, false);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_INPUT_FULL_RANGE_COLOR, false);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_FULL_RANGE_COLOR, false);
    encoder_->SetProperty(AMF_VIDEO_ENCODER_INPUT_COLOR_PROFILE,
                          static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PROFILE,
                          static_cast<amf_int64>(AMF_VIDEO_CONVERTER_COLOR_PROFILE_709));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_COLOR_PRIMARIES,
                          static_cast<amf_int64>(AMF_COLOR_PRIMARIES_BT709));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_TRANSFER_CHARACTERISTIC,
                          static_cast<amf_int64>(AMF_COLOR_TRANSFER_CHARACTERISTIC_BT709));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_OUTPUT_MATRIX_COEFF,
                          static_cast<amf_int64>(AMF_COLOR_MATRIX_COEFF_BT_709));
    encoder_->SetProperty(AMF_VIDEO_ENCODER_QUERY_TIMEOUT, static_cast<amf_int64>(20));
  }

  AMF_RESULT applyDynamicRateLocked(int kbps, int fps) {
    const amf_int64 bitrate = static_cast<amf_int64>(kbps) * 1000;
    const amf_int64 vbv = std::max<amf_int64>(bitrate / std::max(1, fps), 65536);
    if (hevc_) {
      AMF_RESULT r = encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_TARGET_BITRATE, bitrate);
      if (r != AMF_OK) return r;
      r = encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_PEAK_BITRATE, bitrate);
      if (r != AMF_OK) return r;
      r = encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_VBV_BUFFER_SIZE, vbv);
      if (r != AMF_OK) return r;
      return encoder_->SetProperty(AMF_VIDEO_ENCODER_HEVC_FRAMERATE, AMFConstructRate(fps, 1));
    }
    AMF_RESULT r = encoder_->SetProperty(AMF_VIDEO_ENCODER_TARGET_BITRATE, bitrate);
    if (r != AMF_OK) return r;
    r = encoder_->SetProperty(AMF_VIDEO_ENCODER_PEAK_BITRATE, bitrate);
    if (r != AMF_OK) return r;
    r = encoder_->SetProperty(AMF_VIDEO_ENCODER_VBV_BUFFER_SIZE, vbv);
    if (r != AMF_OK) return r;
    return encoder_->SetProperty(AMF_VIDEO_ENCODER_FRAMERATE, AMFConstructRate(fps, 1));
  }

  std::vector<unsigned char> queryExtradataLocked() {
    amf::AMFVariant var;
    const wchar_t* prop = hevc_ ? AMF_VIDEO_ENCODER_HEVC_EXTRADATA : AMF_VIDEO_ENCODER_EXTRADATA;
    if (encoder_->GetProperty(prop, &var) == AMF_OK &&
        var.type == amf::AMF_VARIANT_INTERFACE && var.pInterface != nullptr) {
      amf::AMFBufferPtr buf(var.pInterface);
      if (buf && buf->GetSize() > 0 && buf->GetNative() != nullptr) {
        const auto* ptr = static_cast<const unsigned char*>(buf->GetNative());
        return std::vector<unsigned char>(ptr, ptr + buf->GetSize());
      }
    }
    return {};
  }

  std::vector<unsigned char> probeSequenceHeadersLocked() {
    auto& probe = slots_.front().nv12Surface;
    probe->SetFrameType(amf::AMF_FRAME_PROGRESSIVE);
    if (hevc_) {
      probe->SetProperty(AMF_VIDEO_ENCODER_HEVC_FORCE_PICTURE_TYPE,
                         static_cast<amf_int64>(AMF_VIDEO_ENCODER_HEVC_PICTURE_TYPE_IDR));
      probe->SetProperty(AMF_VIDEO_ENCODER_HEVC_INSERT_HEADER, true);
    } else {
      probe->SetProperty(AMF_VIDEO_ENCODER_FORCE_PICTURE_TYPE,
                         static_cast<amf_int64>(AMF_VIDEO_ENCODER_PICTURE_TYPE_IDR));
      probe->SetProperty(AMF_VIDEO_ENCODER_INSERT_SPS, true);
      probe->SetProperty(AMF_VIDEO_ENCODER_INSERT_PPS, true);
    }
    submitWithRetry(encoder_.GetPtr(), probe.GetPtr(), "AMF probe SubmitInput");
    amf::AMFDataPtr out = queryOutputWithWait(encoder_.GetPtr(), "AMF probe QueryOutput");
    amf::AMFBufferPtr buf(out);
    std::vector<unsigned char> headers = queryExtradataLocked();
    if (headers.empty() && buf && buf->GetSize() > 0 && buf->GetNative() != nullptr) {
      const auto* ptr = static_cast<const unsigned char*>(buf->GetNative());
      headers.assign(ptr, ptr + buf->GetSize());
    }
    encoder_->Flush();
    return headers;
  }

  static void submitWithRetry(amf::AMFComponent* comp, amf::AMFData* data, const char* op) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
      const AMF_RESULT res = comp->SubmitInput(data);
      if (res == AMF_OK) return;
      if (res == AMF_INPUT_FULL || res == AMF_NEED_MORE_INPUT) {
        if (std::chrono::steady_clock::now() >= deadline) {
          throw std::runtime_error(std::string(op) + ": timeout (" + geocloud::amfResultToString(res) + ")");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
      amfCheck(res, op);
    }
  }

  static amf::AMFDataPtr queryOutputWithWait(amf::AMFComponent* comp, const char* op) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (;;) {
      amf::AMFDataPtr data;
      const AMF_RESULT res = comp->QueryOutput(&data);
      if (res == AMF_OK && data) return data;
      if (res == AMF_REPEAT || (res == AMF_OK && !data)) {
        if (std::chrono::steady_clock::now() >= deadline) {
          throw std::runtime_error(std::string(op) + ": timeout waiting for AMF output");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        continue;
      }
      amfCheck(res, op);
    }
  }

  void renderSlot(Slot& s, int frame, bool skipQueueLock, bool copyPreview) {
    if (s.used) {
      AMF_VKC(vkWaitForFences(vkDevice_, 1, &s.fence, VK_TRUE, 10000000000ull));
      AMF_VKC(vkResetFences(vkDevice_, 1, &s.fence));
    }
    std::unique_lock<std::mutex> qlock;
    if (sharedQueueMutex_ && !skipQueueLock) {
      qlock = std::unique_lock<std::mutex>(*sharedQueueMutex_);
    }

    const size_t idx = size_t(&s - slots_.data());
    if (direct_ && pipelineQueries_) {
      AMF_VKC(vkResetCommandBuffer(s.pre, 0));
      VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
      AMF_VKC(vkBeginCommandBuffer(s.pre, &begin));
      vkCmdResetQueryPool(s.pre, pipelineQueries_, uint32_t(idx * 2), 2);
      vkCmdWriteTimestamp(s.pre, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pipelineQueries_, uint32_t(idx * 2));
      AMF_VKC(vkEndCommandBuffer(s.pre));
      VkSubmitInfo pre{VK_STRUCTURE_TYPE_SUBMIT_INFO};
      pre.commandBufferCount = 1;
      pre.pCommandBuffers = &s.pre;
      AMF_VKC(vkQueueSubmit(queue_, 1, &pre, VK_NULL_HANDLE));
    }

    if (direct_) amfRequire(scene_.directHandles.at(idx) == s.image, "Direct attachment handle mismatch");
    scene_.render(frame, idx, pipeline_);

    AMF_VKC(vkResetCommandBuffer(s.cmd, 0));
    VkCommandBufferBeginInfo cb{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    AMF_VKC(vkBeginCommandBuffer(s.cmd, &cb));
    if (pipelineQueries_) {
      vkCmdWriteTimestamp(s.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, pipelineQueries_, uint32_t(idx * 2 + 1));
    }

    if (!direct_) {
      VkImageMemoryBarrier toDst{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      toDst.image = s.image;
      toDst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      toDst.srcQueueFamilyIndex = toDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      toDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
      toDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      toDst.srcAccessMask = 0;
      toDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      vkCmdPipelineBarrier(s.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, 0, nullptr, 0, nullptr, 1, &toDst);
      VkImageCopy region{};
      region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      region.dstSubresource = region.srcSubresource;
      region.extent = {uint32_t(frameWidth_), uint32_t(frameHeight_), 1};
      vkCmdCopyImage(s.cmd, scene_.image(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     s.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
      ++copyCount_;
      VkImageMemoryBarrier toColor{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      toColor.image = s.image;
      toColor.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      toColor.srcQueueFamilyIndex = toColor.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      toColor.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
      toColor.newLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      toColor.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
      toColor.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
      vkCmdPipelineBarrier(s.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
                           0, 0, nullptr, 0, nullptr, 1, &toColor);
    }

    if (std::getenv("GEOCLOUD_FRAME_MARKER")) {
      VkClearValue black{};
      VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
      rp.renderPass = pass_;
      rp.framebuffer = s.fb;
      rp.renderArea.extent = {uint32_t(frameWidth_), uint32_t(frameHeight_)};
      rp.clearValueCount = 1;
      rp.pClearValues = &black;
      vkCmdBeginRenderPass(s.cmd, &rp, VK_SUBPASS_CONTENTS_INLINE);
      for (int x = 0; x < 16; ++x) {
        const int x0 = x * frameWidth_ / 16;
        const int x1 = (x + 1) * frameWidth_ / 16;
        const int y1 = frameHeight_ / 8;
        auto c = color((x0 + x1) / 2, y1 / 2, frame, frameWidth_, frameHeight_);
        VkClearAttachment a{};
        a.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        a.colorAttachment = 0;
        a.clearValue.color.float32[0] = c.r / 255.f;
        a.clearValue.color.float32[1] = c.g / 255.f;
        a.clearValue.color.float32[2] = c.b / 255.f;
        a.clearValue.color.float32[3] = 1.f;
        VkClearRect r{};
        r.rect.offset = {x0, 0};
        r.rect.extent = {uint32_t(x1 - x0), uint32_t(y1)};
        r.layerCount = 1;
        vkCmdClearAttachments(s.cmd, 1, &a, 1, &r);
      }
      vkCmdEndRenderPass(s.cmd);
    }

    // 可选：拷回一份原始 RGBA8 给 -DesktopPreview 窗口。
    VkImageLayout srcCurLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkPipelineStageFlags srcCurStage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    VkAccessFlags srcCurAccess = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    if (copyPreview && s.previewBuffer) {
      VkImageMemoryBarrier toSrc{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
      toSrc.image = s.image;
      toSrc.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      toSrc.srcQueueFamilyIndex = toSrc.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
      toSrc.oldLayout = srcCurLayout;
      toSrc.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      toSrc.srcAccessMask = srcCurAccess;
      toSrc.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
      vkCmdPipelineBarrier(s.cmd, srcCurStage, VK_PIPELINE_STAGE_TRANSFER_BIT,
                           0, 0, nullptr, 0, nullptr, 1, &toSrc);

      VkBufferImageCopy copyRegion{};
      copyRegion.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
      copyRegion.imageExtent = {uint32_t(frameWidth_), uint32_t(frameHeight_), 1};
      vkCmdCopyImageToBuffer(s.cmd, s.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                             s.previewBuffer, 1, &copyRegion);
      srcCurLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      srcCurStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
      srcCurAccess = VK_ACCESS_TRANSFER_READ_BIT;
    }

    // 1. 将 RGBA8 输出转入 GENERAL 供 Compute 读取。
    VkImageMemoryBarrier toCompute{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    toCompute.image = s.image;
    toCompute.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    toCompute.srcQueueFamilyIndex = toCompute.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    toCompute.oldLayout = srcCurLayout;
    toCompute.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    toCompute.srcAccessMask = srcCurAccess;
    toCompute.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(s.cmd, srcCurStage, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &toCompute);

    // 2. Vulkan Compute Shader：RGBA8 -> 线性 NV12 显存缓冲。
    vkCmdBindPipeline(s.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computePipeline_);
    vkCmdBindDescriptorSets(s.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, computePipeLayout_,
                            0, 1, &s.computeDescSet, 0, nullptr);
    const int pushDims[2] = {frameWidth_, frameHeight_};
    vkCmdPushConstants(s.cmd, computePipeLayout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pushDims), pushDims);
    vkCmdDispatch(s.cmd, uint32_t((frameWidth_ + 63) / 64), uint32_t((frameHeight_ + 15) / 16), 1);

    // 3. 同步 Compute 写入并把 NV12 缓冲拷入 AMF 原生双平面 NV12 VkImage（纯显存拷贝）。
    VkBufferMemoryBarrier bufBarrier{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
    bufBarrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    bufBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    bufBarrier.srcQueueFamilyIndex = bufBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    bufBarrier.buffer = s.nv12Buffer;
    bufBarrier.offset = 0;
    bufBarrier.size = VK_WHOLE_SIZE;

    VkImageMemoryBarrier nv12ToDst{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    nv12ToDst.image = s.nv12Image;
    nv12ToDst.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    nv12ToDst.srcQueueFamilyIndex = nv12ToDst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    nv12ToDst.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    nv12ToDst.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    nv12ToDst.srcAccessMask = 0;
    nv12ToDst.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(s.cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         0, 0, nullptr, 1, &bufBarrier, 1, &nv12ToDst);

    VkBufferImageCopy planeCopies[2]{};
    // Plane 0: Y (R8_UNORM, W x H)
    planeCopies[0].bufferOffset = 0;
    planeCopies[0].bufferRowLength = 0;
    planeCopies[0].bufferImageHeight = 0;
    planeCopies[0].imageSubresource = {VK_IMAGE_ASPECT_PLANE_0_BIT, 0, 0, 1};
    planeCopies[0].imageExtent = {uint32_t(frameWidth_), uint32_t(frameHeight_), 1};
    // Plane 1: UV (R8G8_UNORM, W/2 x H/2)
    planeCopies[1].bufferOffset = VkDeviceSize(frameWidth_) * frameHeight_;
    planeCopies[1].bufferRowLength = 0;
    planeCopies[1].bufferImageHeight = 0;
    planeCopies[1].imageSubresource = {VK_IMAGE_ASPECT_PLANE_1_BIT, 0, 0, 1};
    planeCopies[1].imageExtent = {uint32_t(frameWidth_ / 2), uint32_t(frameHeight_ / 2), 1};
    vkCmdCopyBufferToImage(s.cmd, s.nv12Buffer, s.nv12Image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                           2, planeCopies);

    VkImageMemoryBarrier nv12Ready{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    nv12Ready.image = s.nv12Image;
    nv12Ready.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    nv12Ready.srcQueueFamilyIndex = nv12Ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    nv12Ready.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    nv12Ready.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    nv12Ready.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    nv12Ready.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT;
    vkCmdPipelineBarrier(s.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, nullptr, 0, nullptr, 1, &nv12Ready);

    AMF_VKC(vkEndCommandBuffer(s.cmd));
    VkSubmitInfo sub{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    sub.commandBufferCount = 1;
    sub.pCommandBuffers = &s.cmd;
    AMF_VKC(vkQueueSubmit(queue_, 1, &sub, s.fence));
    s.used = true;
  }

  void cleanup() {
    if (vkDevice_ && !adoptedDevice_) {
      vkDeviceWaitIdle(vkDevice_);
    }
    for (auto& s : slots_) {
      if (s.fence && s.used) {
        vkWaitForFences(vkDevice_, 1, &s.fence, VK_TRUE, 10000000000ull);
      }
    }
    if (encoder_) {
      encoder_->Terminate();
      encoder_ = nullptr;
    }
    for (auto& s : slots_) {
      s.nv12Surface = nullptr;
      s.nv12VkSurface = nullptr;
      s.nv12Image = VK_NULL_HANDLE;
    }
    amfCtx_.reset();
    if (ownedAmfCtx_) {
      ownedAmfCtx_->terminate();
      ownedAmfCtx_.reset();
    }
    scene_.shutdown();
    for (auto& s : slots_) {
      if (s.previewMapped && s.previewMem) vkUnmapMemory(vkDevice_, s.previewMem);
      if (s.previewBuffer) vkDestroyBuffer(vkDevice_, s.previewBuffer, nullptr);
      if (s.previewMem) vkFreeMemory(vkDevice_, s.previewMem, nullptr);
      if (s.nv12Buffer) vkDestroyBuffer(vkDevice_, s.nv12Buffer, nullptr);
      if (s.nv12BufferMem) vkFreeMemory(vkDevice_, s.nv12BufferMem, nullptr);
      if (s.fb) vkDestroyFramebuffer(vkDevice_, s.fb, nullptr);
      if (s.view) vkDestroyImageView(vkDevice_, s.view, nullptr);
      if (s.image) vkDestroyImage(vkDevice_, s.image, nullptr);
      if (s.imem) vkFreeMemory(vkDevice_, s.imem, nullptr);
      if (s.fence) vkDestroyFence(vkDevice_, s.fence, nullptr);
    }
    slots_.clear();
    if (computeDescPool_) {
      vkDestroyDescriptorPool(vkDevice_, computeDescPool_, nullptr);
      computeDescPool_ = VK_NULL_HANDLE;
    }
    if (computePipeline_) {
      vkDestroyPipeline(vkDevice_, computePipeline_, nullptr);
      computePipeline_ = VK_NULL_HANDLE;
    }
    if (computePipeLayout_) {
      vkDestroyPipelineLayout(vkDevice_, computePipeLayout_, nullptr);
      computePipeLayout_ = VK_NULL_HANDLE;
    }
    if (computeDescLayout_) {
      vkDestroyDescriptorSetLayout(vkDevice_, computeDescLayout_, nullptr);
      computeDescLayout_ = VK_NULL_HANDLE;
    }
    if (computeShader_) {
      vkDestroyShaderModule(vkDevice_, computeShader_, nullptr);
      computeShader_ = VK_NULL_HANDLE;
    }
    if (pipelineQueries_) {
      vkDestroyQueryPool(vkDevice_, pipelineQueries_, nullptr);
      pipelineQueries_ = VK_NULL_HANDLE;
    }
    if (pool_) {
      vkDestroyCommandPool(vkDevice_, pool_, nullptr);
      pool_ = VK_NULL_HANDLE;
    }
    if (pass_) {
      vkDestroyRenderPass(vkDevice_, pass_, nullptr);
      pass_ = VK_NULL_HANDLE;
    }
  }

  SceneRenderer scene_;
  bool adoptedDevice_ = false;
  std::mutex* sharedQueueMutex_ = nullptr;
  VkInstance vkInstance_ = VK_NULL_HANDLE;
  VkPhysicalDevice vkPhysical_ = VK_NULL_HANDLE;
  VkDevice vkDevice_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  uint32_t family_ = 0;
  VkCommandPool pool_ = VK_NULL_HANDLE;
  VkRenderPass pass_ = VK_NULL_HANDLE;
  VkQueryPool pipelineQueries_ = VK_NULL_HANDLE;
  uint32_t timestampBits_ = 0;
  double timestampPeriod_ = 0.0;
  bool direct_ = true;
  bool pipeline_ = false;
  size_t copyCount_ = 0;

  VkShaderModule computeShader_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout computeDescLayout_ = VK_NULL_HANDLE;
  VkPipelineLayout computePipeLayout_ = VK_NULL_HANDLE;
  VkPipeline computePipeline_ = VK_NULL_HANDLE;
  VkDescriptorPool computeDescPool_ = VK_NULL_HANDLE;
  std::vector<Slot> slots_;

  bool hevc_ = false;
  bool compatibilityMode_ = false;
  std::string profileName_ = "baseline";
  HevcSps942 hevcSps_{};
  int frameWidth_ = 0;
  int frameHeight_ = 0;
  int frameRate_ = 0;
  int targetKbps_ = 5000;
  int levelCeiling_ = 0;
  bool pendingForceIdr_ = false;

  std::shared_ptr<geocloud::AmfVulkanContext> ownedAmfCtx_;
  std::shared_ptr<geocloud::AmfVulkanContext> amfCtx_;
  amf::AMFComponentPtr encoder_;
  std::vector<unsigned char> extradata_;
};

} // namespace

std::unique_ptr<IVideoBackend> createAmfBackend() {
  return std::make_unique<AmfVideoBackend>();
}

#endif
