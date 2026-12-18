#pragma once
#ifdef GEOCLOUD_HAS_CUDA
#include <cuda_runtime.h>
#endif
#include <cstddef>

inline int W = 1280, H = 720, N = 120, FPS = 30, SLOTS = 1;

struct RGB { int r, g, b; };

// 可选调试帧标记像素着色（仅启用 GEOCLOUD_FRAME_MARKER 时使用）。
inline RGB color(int x, int y, int frame, int w, int h) {
  int cell = x * 16 / w;
  if (y < h / 8) {
    int v = ((frame >> cell) & 1) ? 255 : 0;
    return {v, v, v};
  }
  int k = (x * 8 / w + frame / 15) % 8;
  if (y >= h / 2 && ((x * 8 / w + y * 8 / h + frame / 3) & 1)) k = (k + 3) % 8;
  return {(k & 1) ? 255 : 0, (k & 2) ? 255 : 0, (k & 4) ? 255 : 0};
}

#ifdef GEOCLOUD_HAS_CUDA
cudaError_t convertNV12(cudaSurfaceObject_t s, unsigned char* p, size_t pitch,
                        int w, int h, cudaStream_t stream = 0);
#endif
