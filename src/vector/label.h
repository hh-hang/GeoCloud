#pragma once
#include "clamp.h"
#include "geojson.h"
#include <algorithm>
#include <string>
#include <vector>

namespace vector {

struct LabelAnchor {
  std::string text;          // UTF-8（ASCII+CJK）；无 C0 控制符
  geo::LonLatHeight llh;   // lon/lat set; h filled after clamp
  GeomKind sourceKind = GeomKind::Point;
  std::string featureId;
};

namespace detail {

// E1：保留供仅需 ASCII 的测试。
inline bool isAsciiPrintable(const std::string& s){
  if (s.empty()) return false;
  for (unsigned char c : s) {
    if (c < 0x20 || c > 0x7E) return false;
  }
  return true;
}

// E2：允许含 CJK 的 UTF-8；拒绝空串/C0 控制符。
inline bool isUsableLabelText(const std::string& s){
  if (s.empty()) return false;
  for (unsigned char c : s) {
    if (c < 0x20) return false;
  }
  return true;
}

inline std::string pickLabelText(const VectorFeature& f){
  if (isUsableLabelText(f.name)) return f.name;
  if (isUsableLabelText(f.id)) return f.id;
  return {};
}

inline geo::LonLatHeight anchorLonLat(const VectorFeature& f){
  geo::LonLatHeight out{};
  if (f.rings.empty() || f.rings[0].empty()) return out;
  if (f.kind == GeomKind::Point) {
    return f.rings[0][0];
  }
  if (f.kind == GeomKind::LineString) {
    const auto& line = f.rings[0];
    const size_t i0 = (line.size() - 1) / 2;
    const size_t i1 = std::min(i0 + 1, line.size() - 1);
    out.lonDeg = 0.5 * (line[i0].lonDeg + line[i1].lonDeg);
    out.latDeg = 0.5 * (line[i0].latDeg + line[i1].latDeg);
    return out;
  }
  const auto& ring = f.rings[0];
  double lon = 0, lat = 0;
  for (const auto& p : ring) { lon += p.lonDeg; lat += p.latDeg; }
  out.lonDeg = lon / static_cast<double>(ring.size());
  out.latDeg = lat / static_cast<double>(ring.size());
  return out;
}

} // namespace detail

// 从未贴地原始要素收集 UTF-8 标注锚点。
inline std::vector<LabelAnchor> collectLabels(const std::vector<VectorFeature>& features){
  std::vector<LabelAnchor> out;
  for (const auto& f : features) {
    const std::string text = detail::pickLabelText(f);
    if (text.empty()) continue;
    if (f.rings.empty() || f.rings[0].empty()) continue;
    LabelAnchor a;
    a.text = text;
    a.llh = detail::anchorLonLat(f);
    a.sourceKind = f.kind;
    a.featureId = f.id;
    out.push_back(std::move(a));
  }
  return out;
}

inline void clampLabels(std::vector<LabelAnchor>& labels,
                        const terrain::TerrainEngine& terrain,
                        double liftM = 1.0){
  for (auto& a : labels) {
    const auto h = terrain.sampleHeight(a.llh.lonDeg, a.llh.latDeg);
    a.llh.h = h.heightM + liftM;
  }
}

} // namespace vector
