#pragma once

#ifdef GEOCLOUD_HAS_CUDA
#include <cuda_runtime.h>
#endif
#include <cstddef>
#include <memory>

namespace geocloud {

class DesktopPreview {
public:
  DesktopPreview(int width, int height, int port);
  ~DesktopPreview();

  bool isOpen() const;
  // 按 ~30fps 节流判断是否需要捕获当前帧（通用 Vulkan/AMF 读回路径使用）。
  bool shouldCapture();
  // 直接发布一份 CPU 可读 RGBA8 缓冲（Vulkan staging buffer 读回路径）。
  void publishRgba(const void* rgbaData, size_t rowBytes);

#ifdef GEOCLOUD_HAS_CUDA
  // Queue a copy on the stream that owns the source image. One capture may be in flight.
  bool queue(cudaMipmappedArray_t image, cudaStream_t stream);
  // Publish after the stream has finished the queued copy.
  void publish();
#endif

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace geocloud
