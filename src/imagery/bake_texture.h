#pragma once
#include "imagery_engine.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace imagery {

struct BakedTexture {
  LonLatBounds bounds{};
  int width = 0;
  int height = 0;
  std::vector<std::uint8_t> rgba; // row-major, top-left origin, size = width*height*4
};

// 自底向上 source-over 合成各层透明度。
// 不同于 sampleColor（首命中），混合界内全部层。
inline Rgba8 compositeLayers(const ImageryEngine& eng, double lonDeg, double latDeg){
  Rgba8 out{0, 0, 0, 0};
  const auto& layers = eng.layers();
  for (auto it = layers.rbegin(); it != layers.rend(); ++it) {
    auto r = it->provider->sampleColor(lonDeg, latDeg);
    if (r.status != ColorStatus::Ok && r.status != ColorStatus::NoData) continue;
    const float srcA = (r.rgba.a / 255.f) * std::min(std::max(it->opacity, 0.f), 1.f);
    if (srcA <= 0.f) continue;
    const float dstA = out.a / 255.f;
    const float outA = srcA + dstA * (1.f - srcA);
    if (outA <= 1e-6f) { out = {0, 0, 0, 0}; continue; }
    auto blend = [&](std::uint8_t s, std::uint8_t d) -> std::uint8_t {
      const float v = (s / 255.f) * srcA + (d / 255.f) * dstA * (1.f - srcA);
      return static_cast<std::uint8_t>(std::min(std::max(std::lround((v / outA) * 255.f), 0L), 255L));
    };
    out.r = blend(r.rgba.r, out.r);
    out.g = blend(r.rgba.g, out.g);
    out.b = blend(r.rgba.b, out.b);
    out.a = static_cast<std::uint8_t>(std::min(std::max(std::lround(outA * 255.f), 0L), 255L));
  }
  if (out.a == 0) {
    // 无命中时匹配引擎纯色回退。
    auto fb = eng.sampleColor(lonDeg, latDeg);
    if (fb.status == ColorStatus::Ok) return fb.rgba;
  }
  return out;
}

inline BakedTexture bakeImageryTexture(const ImageryEngine& eng,
                                       const LonLatBounds& bounds,
                                       int width,
                                       int height){
  BakedTexture out;
  out.bounds = bounds;
  out.width = std::max(width, 2);
  out.height = std::max(height, 2);
  out.rgba.assign(static_cast<size_t>(out.width) * static_cast<size_t>(out.height) * 4u, 0);
  if (!bounds.valid()) return out;
  const double lonSpan = bounds.eastDeg - bounds.westDeg;
  const double latSpan = bounds.northDeg - bounds.southDeg;
  for (int y = 0; y < out.height; ++y) {
    // 左上原点：y=0 -> 北
    const double v = (out.height == 1) ? 0.5 : static_cast<double>(y) / static_cast<double>(out.height - 1);
    const double lat = bounds.northDeg - v * latSpan;
    for (int x = 0; x < out.width; ++x) {
      const double u = (out.width == 1) ? 0.5 : static_cast<double>(x) / static_cast<double>(out.width - 1);
      const double lon = bounds.westDeg + u * lonSpan;
      const Rgba8 c = compositeLayers(eng, lon, lat);
      const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(out.width) + static_cast<size_t>(x)) * 4u;
      out.rgba[i + 0] = c.r;
      out.rgba[i + 1] = c.g;
      out.rgba[i + 2] = c.b;
      out.rgba[i + 3] = c.a;
    }
  }
  return out;
}

inline void lonLatToUv(const LonLatBounds& bounds, double lonDeg, double latDeg, float& u, float& v){
  if (!bounds.valid()) { u = 0.f; v = 0.f; return; }
  u = static_cast<float>((lonDeg - bounds.westDeg) / (bounds.eastDeg - bounds.westDeg));
  v = static_cast<float>((bounds.northDeg - latDeg) / (bounds.northDeg - bounds.southDeg)); // top-left
  u = std::min(std::max(u, 0.f), 1.f);
  v = std::min(std::max(v, 0.f), 1.f);
}

} // namespace imagery
