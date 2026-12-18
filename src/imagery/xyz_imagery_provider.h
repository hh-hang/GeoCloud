#pragma once
#include "imagery_provider.h"
#include "tile_image.h"
#include "tile_store.h"
#include "web_mercator.h"
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace imagery {

// 经 TileStore（文件或 HTTP）的 XYZ/TMS 滑图影像。支持父级缩放回退。
class XyzImageryProvider final : public ImageryProvider {
public:
  struct Options {
    TileScheme scheme = TileScheme::Xyz;
    int minZoom = 0;
    int maxZoom = 18;
    int tileSize = 256;
    ColorSourceKind sourceKind = ColorSourceKind::TileXyz;
    // 可选地理裁剪；空 => 整个 Web Mercator 世界。
    LonLatBounds clipBounds{};
    bool hasClip = false;
  };

  XyzImageryProvider(std::shared_ptr<TileStore> store,
                     std::string datasetId,
                     Options opt = {})
    : store_(std::move(store)), id_(std::move(datasetId)), opt_(std::move(opt)) {
    if (!store_) throw std::runtime_error("XyzImageryProvider: null store");
    if (opt_.minZoom < 0) opt_.minZoom = 0;
    if (opt_.maxZoom < opt_.minZoom) opt_.maxZoom = opt_.minZoom;
    if (opt_.tileSize < 2) opt_.tileSize = 256;
    if (opt_.scheme == TileScheme::Tms) opt_.sourceKind = ColorSourceKind::TileTms;
  }

  std::string datasetId() const override { return id_; }
  LonLatBounds bounds() const override {
    if (opt_.hasClip) return opt_.clipBounds;
    return LonLatBounds{-180.0, -85.05112878, 180.0, 85.05112878};
  }

  ColorQueryResult sampleColor(double lonDeg, double latDeg) const override {
    ColorQueryResult r;
    r.datasetId = id_;
    r.source = opt_.sourceKind;
    r.crs = geo::HorizontalCrs::Wgs84Geographic;
    if (opt_.hasClip && !opt_.clipBounds.contains(lonDeg, latDeg)) {
      r.status = ColorStatus::OutOfBounds;
      return r;
    }
    const double lat = clampMercatorLat(latDeg);
    for (int z = opt_.maxZoom; z >= opt_.minZoom; --z) {
      int tileX = 0, tileYXyz = 0;
      double px = 0, py = 0;
      lonLatToTilePixelXyz(lonDeg, lat, z, opt_.tileSize, tileX, tileYXyz, px, py);
      const int yNative = xyzToSchemeY(opt_.scheme, z, tileYXyz);
      auto decoded = loadTileCached(z, tileX, yNative);
      if (!decoded) continue;
      r.rgba = sampleDecodedBilinear(*decoded, px, py);
      r.resolutionM = approxTileMeters(z, lat, opt_.tileSize);
      r.status = ColorStatus::Ok;
      return r;
    }
    r.status = ColorStatus::OutOfBounds;
    return r;
  }

  ImageryResolutionInfo queryResolution(double lonDeg, double latDeg) const override {
    ImageryResolutionInfo info;
    info.datasetId = id_;
    if (opt_.hasClip && !opt_.clipBounds.contains(lonDeg, latDeg)) return info;
    info.ok = true;
    info.approxMeters = approxTileMeters(opt_.maxZoom, latDeg, opt_.tileSize);
    const double mPerDegLat = 111132.92;
    const double mPerDegLon = 111412.84 * std::cos(clampMercatorLat(latDeg) * 0.017453292519943295769);
    info.cellSizeLatDeg = info.approxMeters / mPerDegLat;
    info.cellSizeLonDeg = (mPerDegLon > 1e-6) ? info.approxMeters / mPerDegLon : 0;
    return info;
  }

  const Options& options() const { return opt_; }

private:
  using CacheKey = std::uint64_t;
  static CacheKey keyOf(int z, int x, int y){
    return (static_cast<std::uint64_t>(z & 0xFF) << 48)
         | (static_cast<std::uint64_t>(x & 0xFFFFFF) << 24)
         | (static_cast<std::uint64_t>(y & 0xFFFFFF));
  }

  std::shared_ptr<const DecodedTile> loadTileCached(int z, int x, int y) const {
    const CacheKey k = keyOf(z, x, y);
    {
      std::lock_guard<std::mutex> lock(mu_);
      auto it = cache_.find(k);
      if (it != cache_.end()) return it->second;
      if (negative_.count(k)) return nullptr;
    }
    auto bytes = store_->fetch(z, x, y);
    if (!bytes) {
      std::lock_guard<std::mutex> lock(mu_);
      negative_.insert(k);
      return nullptr;
    }
    auto tile = std::make_shared<DecodedTile>();
    if (!decodeTileImage(bytes->data.data(), bytes->data.size(), *tile)) {
      std::lock_guard<std::mutex> lock(mu_);
      negative_.insert(k);
      return nullptr;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (cache_.size() > 64) cache_.clear();
    cache_[k] = tile;
    return tile;
  }

  std::shared_ptr<TileStore> store_;
  std::string id_;
  Options opt_;
  mutable std::mutex mu_;
  mutable std::unordered_map<CacheKey, std::shared_ptr<const DecodedTile>> cache_;
  mutable std::unordered_set<CacheKey> negative_;
};

} // namespace imagery
