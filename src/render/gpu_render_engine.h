#pragma once
#include "amf_runtime.h"
#include "shared_scene_resources.h"
#include "vsg_scene.h"
#include <array>
#include <cstdint>
#include <memory>
#include <string>

enum class GpuVendor {
  Unknown = 0,
  Nvidia = 1,
  Amd = 2,
  Other = 3,
};

enum class VideoBackendKind {
  Auto = 0,
  Nvenc = 1,
  Amf = 2,
};

inline const char* videoBackendName(VideoBackendKind kind) {
  switch (kind) {
    case VideoBackendKind::Nvenc: return "nvenc";
    case VideoBackendKind::Amf: return "amf";
    default: return "auto";
  }
}

struct GpuEngineInfo {
  uint32_t pid = 0;
  uint64_t deviceGeneration = 1;
  std::string modelPath;
  std::string gpuName;
  uint32_t vendorId = 0;
  GpuVendor vendor = GpuVendor::Unknown;
  VideoBackendKind videoBackend = VideoBackendKind::Auto;
  int gpuOrdinal = 0;
  std::array<uint8_t, 16> deviceUuid{};
};

// 每 GPU 常驻引擎：一个 VSG Instance/Device 与共享场景内容（支持 NVIDIA NVENC 与 AMD AMF）。
struct GpuRenderEngine {
  GpuEngineInfo info;
  SceneRenderer deviceHolder; // 持有 Instance/Device，须先于依赖它的成员构造、晚于它们析构
  std::shared_ptr<geocloud::AmfVulkanContext> amfContext;
  std::unique_ptr<SharedSceneResources> scenes;
  SharedSceneHandle sharedGlb;

  ~GpuRenderEngine();

  void start(const std::string& modelPath, int gpuOrdinal = 0);
  // 启动后切换共享 GLB（会话仍借用同一 VkDevice / SharedSceneResources）。
  void loadModel(const std::string& modelPath);
  SharedSceneHandle attachSharedGlb(const std::string& sessionId);
  void detachSession(const std::string& sessionId);
};
