#pragma once
#include "clamp.h"
#include "../geo/geo_transform.h"
#include <mapbox/earcut.hpp>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace vector {

struct PolygonFillMesh {
  std::vector<geo::LonLatHeight> verts; // 拼接环（外环后孔洞）
  std::vector<std::uint32_t> indices;     // 指向 verts 的三角形
  double areaM2 = 0;                      // ENU 三角形面积和
};

namespace detail {

inline double triangleAreaEnu(const std::array<double, 2>& a,
                              const std::array<double, 2>& b,
                              const std::array<double, 2>& c){
  return 0.5 * std::fabs((b[0] - a[0]) * (c[1] - a[1]) - (c[0] - a[0]) * (b[1] - a[1]));
}

} // namespace detail

// 本地 ENU 上用 mapbox earcut 三角化多边形环（外环+孔洞）。
// rings[0]=外环，rings[1..]=孔洞。闭合重复点应已去除。
inline PolygonFillMesh triangulatePolygonFill(const std::vector<std::vector<geo::LonLatHeight>>& rings){
  PolygonFillMesh out;
  if (rings.empty() || rings[0].size() < 3) return out;

  double lon0 = 0, lat0 = 0;
  for (const auto& p : rings[0]) { lon0 += p.lonDeg; lat0 += p.latDeg; }
  lon0 /= static_cast<double>(rings[0].size());
  lat0 /= static_cast<double>(rings[0].size());
  const double cosLat = std::cos(lat0 * 0.017453292519943295769);
  const double mLon = 111320.0 * cosLat;
  const double mLat = 111320.0;

  using Point = std::array<double, 2>;
  std::vector<std::vector<Point>> polygon;
  polygon.reserve(rings.size());

  for (const auto& ring : rings) {
    if (ring.size() < 3) continue;
    std::vector<Point> pts;
    pts.reserve(ring.size());
    for (const auto& p : ring) {
      out.verts.push_back(p);
      pts.push_back({
        (p.lonDeg - lon0) * mLon,
        (p.latDeg - lat0) * mLat
      });
    }
    polygon.push_back(std::move(pts));
  }
  if (polygon.empty() || out.verts.size() < 3) return out;

  out.indices = mapbox::earcut<std::uint32_t>(polygon);

  // 展平 ENU 点求面积（与 verts 同序）。
  std::vector<Point> flat;
  flat.reserve(out.verts.size());
  for (const auto& ring : polygon)
    for (const auto& p : ring) flat.push_back(p);

  for (size_t i = 0; i + 2 < out.indices.size(); i += 3) {
    const auto ia = out.indices[i], ib = out.indices[i + 1], ic = out.indices[i + 2];
    if (ia >= flat.size() || ib >= flat.size() || ic >= flat.size()) continue;
    out.areaM2 += detail::triangleAreaEnu(flat[ia], flat[ib], flat[ic]);
  }
  return out;
}

inline PolygonFillMesh triangulatePolygonFill(const ClampedFeature& f){
  if (f.kind != GeomKind::Polygon) return {};
  return triangulatePolygonFill(f.rings);
}

} // namespace vector
