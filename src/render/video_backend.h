#pragma once

#include "adaptive_bitrate.h"
#include "amf_runtime.h"
#include "desktop_preview.h"
#include "gpu_render_engine.h"
#include "hevc_sdp.h"
#include "vsg_scene.h"

#include <rtc/rtc.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>

struct VideoBackendConfig {
  int ordinal = 0;
  Quality95 quality{};
  int levelCeiling = 0;
  std::string modelPath;
  SceneRenderer* sharedDevice = nullptr;
  vsg::ref_ptr<vsg::Node> prepared{};
  std::mutex* queueMutex = nullptr;
  bool compatibilityMode = false;
  VideoBackendKind requestedBackend = VideoBackendKind::Auto;
  std::shared_ptr<geocloud::AmfVulkanContext> sharedAmfContext;
};

// 编码器后端线程上下文 RAII 守卫（NVENC 需绑定 CUDA Context；AMF 为空操作）。
struct EncoderThreadGuard {
  virtual ~EncoderThreadGuard() = default;
};

// 离屏帧管线 + 硬件视频编码器统一抽象（支持 NVIDIA NVENC 与 AMD AMF）。
class IVideoBackend {
public:
  virtual ~IVideoBackend() = default;

  virtual void init(const VideoBackendConfig& cfg) = 0;
  virtual const char* backendName() const = 0;

  virtual SceneRenderer& scene() = 0;
  virtual const SceneRenderer& scene() const = 0;
  virtual VkDevice vkDevice() const = 0;
  virtual uint32_t queueFamily() const = 0;
  virtual std::mutex* sharedQueueMutex() const = 0;
  virtual bool isHevc() const = 0;
  virtual bool isPipeline() const = 0;
  virtual size_t copyCount() const = 0;
  virtual int frameWidth() const = 0;
  virtual int frameHeight() const = 0;
  virtual int frameRate() const = 0;
  virtual const HevcSps942& hevcSps() const = 0;

  virtual std::string profile() = 0;
  virtual bool reconfigureRate(const Quality95& target, const std::string& negotiated) = 0;

  // 在当前线程确保设备上下文可用（NVENC 调用 cudaSetDevice；AMF 空操作）。
  virtual void activateDeviceOnCurrentThread() = 0;
  // 编码 worker 线程绑定上下文（NVENC 压入 CUcontext；AMF 返回空指针）。
  virtual std::unique_ptr<EncoderThreadGuard> bindEncoderThread() = 0;

  // 渲染一帧到槽位并投递色彩转换/预览拷回；返回是否排队了桌面预览帧。
  virtual bool renderAndQueue(uint64_t frameIndex, int patternFrame, bool skipQueueLock,
                              geocloud::DesktopPreview* preview) = 0;
  // 等待当前帧渲染与色彩转换就绪，并在需要时发布桌面预览。
  virtual void waitFrameReady(uint64_t frameIndex, bool doRender, bool previewQueued,
                              geocloud::DesktopPreview* preview) = 0;
  // 编码当前帧（doRender=false 时复用上一帧 NV12），返回 Annex-B 视频包。
  virtual rtc::binary encodeFrame(uint64_t frameIndex, uint64_t timestamp,
                                  bool doRender, bool forceIdr) = 0;

  // 查询当前槽位的 Vulkan GPU 耗时（毫秒；未就绪返回负值）。
  virtual double queryPipelineGpuMs(uint64_t frameIndex) = 0;

  // 启动阶段（浏览器连接前）单帧桌面预览渲染并立即发布。
  virtual void renderStartupPreview(geocloud::DesktopPreview& preview) = 0;

  // 排空在途流与队列（替换场景或退出前调用）。
  virtual void drain() = 0;
  // 通知编码器 EOS。
  virtual void finishEos(bool hasFrames) = 0;
};

std::unique_ptr<IVideoBackend> createVideoBackend(VideoBackendKind kind);
