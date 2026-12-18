#pragma once
#include "imagery_provider.h"
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace imagery {

struct ImageryLayer {
  std::shared_ptr<ImageryProvider> provider;
  float opacity = 1.f; // 0..1, applied to winning sample alpha (and rgb premult-ish scale of a)
};

class ImageryEngine {
public:
  void addProvider(std::shared_ptr<ImageryProvider> p, float opacity = 1.f){
    if (!p) return;
    ImageryLayer layer;
    layer.provider = std::move(p);
    layer.opacity = std::min(std::max(opacity, 0.f), 1.f);
    layers_.push_back(std::move(layer));
  }
  void setSolidFallback(Rgba8 c){ fallback_ = c; hasFallback_ = true; }

  ColorQueryResult sampleColor(double lonDeg, double latDeg) const {
    for (const auto& layer : layers_) {
      auto r = layer.provider->sampleColor(lonDeg, latDeg);
      if (r.status == ColorStatus::Ok) {
        applyOpacity(r, layer.opacity);
        return r;
      }
      if (r.status == ColorStatus::NoData) {
        applyOpacity(r, layer.opacity);
        return r;
      }
    }
    ColorQueryResult fb;
    if (hasFallback_) {
      fb.status = ColorStatus::Ok;
      fb.source = ColorSourceKind::SolidFallback;
      fb.rgba = fallback_;
      fb.datasetId = "solid-fallback";
      fb.crs = geo::HorizontalCrs::Unknown;
      return fb;
    }
    fb.status = ColorStatus::Unavailable;
    fb.source = ColorSourceKind::Unknown;
    return fb;
  }

  std::vector<ColorQueryResult> sampleColorBatch(const std::vector<std::pair<double,double>>& lonLat) const {
    std::vector<ColorQueryResult> out;
    out.reserve(lonLat.size());
    for (const auto& p : lonLat) out.push_back(sampleColor(p.first, p.second));
    return out;
  }

  ImageryResolutionInfo queryImageryResolution(double lonDeg, double latDeg) const {
    for (const auto& layer : layers_) {
      auto info = layer.provider->queryResolution(lonDeg, latDeg);
      if (info.ok) return info;
    }
    return {};
  }

  size_t providerCount() const { return layers_.size(); }
  const std::vector<ImageryLayer>& layers() const { return layers_; }

  bool setOpacity(size_t index, float opacity){
    if (index >= layers_.size()) return false;
    layers_[index].opacity = std::min(std::max(opacity, 0.f), 1.f);
    return true;
  }

  // 移动图层 from -> to（钳位）。from 越界返回 false。
  bool moveLayer(size_t from, size_t to){
    if (from >= layers_.size()) return false;
    if (layers_.size() < 2) return true;
    to = std::min(to, layers_.size() - 1);
    if (from == to) return true;
    ImageryLayer layer = std::move(layers_[from]);
    layers_.erase(layers_.begin() + static_cast<std::ptrdiff_t>(from));
    layers_.insert(layers_.begin() + static_cast<std::ptrdiff_t>(to), std::move(layer));
    return true;
  }

private:
  static void applyOpacity(ColorQueryResult& r, float opacity){
    if (opacity >= 0.999f) return;
    const float a = (r.rgba.a / 255.f) * opacity;
    r.rgba.a = static_cast<std::uint8_t>(std::min(std::max(std::lround(a * 255.f), 0L), 255L));
  }

  std::vector<ImageryLayer> layers_;
  Rgba8 fallback_{32, 32, 32, 255};
  bool hasFallback_ = true;
};

} // namespace imagery
