#pragma once
#include "csv_height_grid.h"
#include "terrain_provider.h"
#include <memory>
#include <utility>
#include <vector>

namespace terrain {

// 堆叠地形高度查询。首个在界内提供者胜出；否则椭球回退。
class TerrainEngine {
public:
  void addProvider(std::shared_ptr<TerrainProvider> p){
    if (p) providers_.push_back(std::move(p));
  }

  void setEllipsoidFallbackHeight(double h){ ellipsoidFallbackM_ = h; }

  HeightQueryResult sampleHeight(double lonDeg, double latDeg) const {
    for (const auto& p : providers_) {
      auto r = p->sampleHeight(lonDeg, latDeg);
      if (r.status == HeightStatus::Ok) return r;
      if (r.status == HeightStatus::NoData) return r; // explicit nodata inside coverage
      // OutOfBounds -> 尝试下一提供者
    }
    HeightQueryResult fb;
    fb.status = HeightStatus::Ok;
    fb.source = HeightSourceKind::EllipsoidFallback;
    fb.heightM = ellipsoidFallbackM_;
    fb.vertical = geo::VerticalDatum::Ellipsoidal;
    fb.datasetId = "ellipsoid-fallback";
    fb.resolutionM = 0;
    return fb;
  }

  std::vector<HeightQueryResult> sampleHeightBatch(const std::vector<std::pair<double,double>>& lonLat) const {
    std::vector<HeightQueryResult> out;
    out.reserve(lonLat.size());
    for (const auto& p : lonLat) out.push_back(sampleHeight(p.first, p.second));
    return out;
  }

  TerrainResolutionInfo queryTerrainResolution(double lonDeg, double latDeg) const {
    for (const auto& p : providers_) {
      auto info = p->queryResolution(lonDeg, latDeg);
      if (info.ok) return info;
    }
    return {};
  }

  size_t providerCount() const { return providers_.size(); }

private:
  std::vector<std::shared_ptr<TerrainProvider>> providers_;
  double ellipsoidFallbackM_ = 0;
};

} // namespace terrain
