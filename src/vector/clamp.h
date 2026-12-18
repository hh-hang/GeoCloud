#pragma once
#include "geojson.h"
#include "../terrain/terrain_engine.h"
#include <cmath>
#include <iostream>
#include <vector>

namespace vector {

struct ClampOptions {
  double densifyM = 25.0;
  double liftM = 1.0;
};

struct ClampedFeature {
  GeomKind kind = GeomKind::Point;
  std::string id;
  std::vector<std::vector<geo::LonLatHeight>> rings; // 高程 = DEM + lift
  size_t fallbackCount = 0;
};

struct ClampResult {
  std::vector<ClampedFeature> features;
  size_t fallbackVertices = 0;
};

namespace detail {

inline double approxSegLenM(const geo::LonLatHeight& a, const geo::LonLatHeight& b){
  const double latMid = 0.5 * (a.latDeg + b.latDeg) * 0.017453292519943295769;
  const double mLat = 111320.0;
  const double mLon = 111320.0 * std::cos(latMid);
  const double dLon = (b.lonDeg - a.lonDeg) * mLon;
  const double dLat = (b.latDeg - a.latDeg) * mLat;
  return std::sqrt(dLon * dLon + dLat * dLat);
}

inline std::vector<geo::LonLatHeight> densifyRing(const std::vector<geo::LonLatHeight>& in,
                                                    double densifyM,
                                                    bool closed){
  if (in.empty()) return {};
  if (densifyM <= 0 || in.size() == 1) return in;

  std::vector<geo::LonLatHeight> out;
  out.reserve(in.size() * 2);
  const size_t nSeg = closed ? in.size() : (in.size() - 1);
  for (size_t i = 0; i < nSeg; ++i) {
    const auto& a = in[i];
    const auto& b = in[(i + 1) % in.size()];
    out.push_back(a);
    const double len = approxSegLenM(a, b);
    if (len > densifyM) {
      const int n = static_cast<int>(std::floor(len / densifyM));
      for (int k = 1; k <= n; ++k) {
        const double t = static_cast<double>(k) / static_cast<double>(n + 1);
        geo::LonLatHeight p;
        p.lonDeg = a.lonDeg + t * (b.lonDeg - a.lonDeg);
        p.latDeg = a.latDeg + t * (b.latDeg - a.latDeg);
        p.h = 0;
        out.push_back(p);
      }
    }
  }
  if (!closed) out.push_back(in.back());
  return out;
}

inline void sampleHeights(std::vector<geo::LonLatHeight>& pts,
                          const terrain::TerrainEngine& terrain,
                          double liftM,
                          size_t& fallbacks){
  for (auto& p : pts) {
    const auto h = terrain.sampleHeight(p.lonDeg, p.latDeg);
    if (h.source == terrain::HeightSourceKind::EllipsoidFallback) ++fallbacks;
    p.h = h.heightM + liftM;
  }
}

} // namespace detail

inline ClampResult clampToTerrain(const std::vector<VectorFeature>& features,
                                  const terrain::TerrainEngine& terrain,
                                  const ClampOptions& opt = {}){
  ClampResult out;
  out.features.reserve(features.size());
  for (const auto& f : features) {
    ClampedFeature c;
    c.kind = f.kind;
    c.id = f.id;
    const bool closed = (f.kind == GeomKind::Polygon);
    for (const auto& ring : f.rings) {
      auto densified = detail::densifyRing(ring, opt.densifyM, closed);
      detail::sampleHeights(densified, terrain, opt.liftM, c.fallbackCount);
      c.rings.push_back(std::move(densified));
    }
    out.fallbackVertices += c.fallbackCount;
    out.features.push_back(std::move(c));
  }
  if (out.fallbackVertices > 0) {
    std::cout << "[VECTOR] clamp fallback vertices=" << out.fallbackVertices << "\n";
  }
  return out;
}

} // namespace vector
