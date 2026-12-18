#pragma once
#include "geojson.h"
#include <gdal_priv.h>
#include <ogrsf_frmts.h>
#include <cmath>
#include <mutex>
#include <stdexcept>
#include <string>

namespace vector {

namespace detail {

inline void ensureOgrOnce(){
  static std::once_flag once;
  std::call_once(once, []{ GDALAllRegister(); });
}

inline std::string fieldName(const OGRFeature& f){
  const int ni = f.GetFieldIndex("name");
  if (ni >= 0 && f.IsFieldSetAndNotNull(ni)) return f.GetFieldAsString(ni);
  const int nI = f.GetFieldIndex("NAME");
  if (nI >= 0 && f.IsFieldSetAndNotNull(nI)) return f.GetFieldAsString(nI);
  const int nAme = f.GetFieldIndex("Name");
  if (nAme >= 0 && f.IsFieldSetAndNotNull(nAme)) return f.GetFieldAsString(nAme);
  return {};
}

inline bool ringFromOgr(const OGRLineString* ls, std::vector<geo::LonLatHeight>& out){
  if (!ls || ls->getNumPoints() < 2) return false;
  out.clear();
  out.reserve(static_cast<size_t>(ls->getNumPoints()));
  for (int i = 0; i < ls->getNumPoints(); ++i) {
    out.push_back({ls->getX(i), ls->getY(i), 0.0});
  }
  return out.size() >= 2;
}

inline bool appendFromGeometry(const OGRGeometry* g, VectorFeature& feat, size_t& skipped){
  if (!g) { ++skipped; return false; }
  const OGRwkbGeometryType t = wkbFlatten(g->getGeometryType());
  if (t == wkbPoint) {
    const auto* p = g->toPoint();
    feat.kind = GeomKind::Point;
    feat.rings = {{{p->getX(), p->getY(), 0.0}}};
    return true;
  }
  if (t == wkbLineString) {
    std::vector<geo::LonLatHeight> line;
    if (!ringFromOgr(g->toLineString(), line)) { ++skipped; return false; }
    feat.kind = GeomKind::LineString;
    feat.rings = {std::move(line)};
    return true;
  }
  if (t == wkbPolygon) {
    const auto* poly = g->toPolygon();
    if (!poly) { ++skipped; return false; }
    std::vector<std::vector<geo::LonLatHeight>> rings;
    const OGRLinearRing* ext = poly->getExteriorRing();
    std::vector<geo::LonLatHeight> outer;
    if (!ringFromOgr(ext, outer) || outer.size() < 3) { ++skipped; return false; }
    // 若存在则去掉闭合重复点。
    if (outer.size() >= 2) {
      const auto& a = outer.front();
      const auto& b = outer.back();
      if (std::fabs(a.lonDeg - b.lonDeg) < 1e-12 && std::fabs(a.latDeg - b.latDeg) < 1e-12)
        outer.pop_back();
    }
    if (outer.size() < 3) { ++skipped; return false; }
    rings.push_back(std::move(outer));
    for (int i = 0; i < poly->getNumInteriorRings(); ++i) {
      std::vector<geo::LonLatHeight> hole;
      if (ringFromOgr(poly->getInteriorRing(i), hole) && hole.size() >= 3) {
        if (hole.size() >= 2) {
          const auto& a = hole.front();
          const auto& b = hole.back();
          if (std::fabs(a.lonDeg - b.lonDeg) < 1e-12 && std::fabs(a.latDeg - b.latDeg) < 1e-12)
            hole.pop_back();
        }
        if (hole.size() >= 3) rings.push_back(std::move(hole));
      }
    }
    feat.kind = GeomKind::Polygon;
    feat.rings = std::move(rings);
    return true;
  }
  ++skipped; // Multi* / other
  return false;
}

} // namespace detail

// 从 Shapefile/GPKG/任意 OGR 矢量数据集加载全部图层到 VectorFeatures。
inline GeoJsonLoadResult loadOgrVector(const std::string& path){
  detail::ensureOgrOnce();
  GDALDatasetUniquePtr ds(GDALDataset::Open(path.c_str(), GDAL_OF_VECTOR | GDAL_OF_READONLY));
  if (!ds) throw std::runtime_error("vector: OGR open failed: " + path);

  GeoJsonLoadResult out;
  for (int li = 0; li < ds->GetLayerCount(); ++li) {
    OGRLayer* layer = ds->GetLayer(li);
    if (!layer) continue;
    layer->ResetReading();
    OGRFeature* raw = nullptr;
    while ((raw = layer->GetNextFeature()) != nullptr) {
      OGRFeatureUniquePtr f(raw);
      VectorFeature feat;
      feat.name = detail::fieldName(*f);
      const GIntBig fid = f->GetFID();
      if (fid >= 0) feat.id = std::to_string(static_cast<long long>(fid));
      if (feat.id.empty() && !feat.name.empty()) feat.id = feat.name;

      if (!detail::appendFromGeometry(f->GetGeometryRef(), feat, out.skipped))
        continue;
      out.features.push_back(std::move(feat));
    }
  }
  return out;
}

} // namespace vector
