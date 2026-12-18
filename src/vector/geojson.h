#pragma once
#include "../geo/geo_transform.h"
#include <nlohmann/json.hpp>
#include <cmath>
#include <fstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace vector {

enum class GeomKind : std::uint8_t { Point, LineString, Polygon };

struct VectorFeature {
  GeomKind kind = GeomKind::Point;
  std::string id;
  std::string featureId;
  int partIndex = 0;
  std::string name; // 有 properties.name 时用于标注
  nlohmann::json properties = nlohmann::json::object();
  // Point：1 顶点。LineString：折线。Polygon：先外环后孔洞。
  std::vector<std::vector<geo::LonLatHeight>> rings;
};

struct GeoJsonDiagnostic {
  std::string code;
  std::string message;
  std::string featureId;
  int index = -1;
};

struct GeoJsonLoadResult {
  std::vector<VectorFeature> features;
  std::vector<GeoJsonDiagnostic> diagnostics;
  size_t skipped = 0;
};

namespace detail {

inline void noteSkip(GeoJsonLoadResult& out, std::string code, std::string message,
                     const std::string& featureId, int index) {
  ++out.skipped;
  out.diagnostics.push_back(GeoJsonDiagnostic{std::move(code), std::move(message), featureId, index});
}

inline bool parsePosition(const nlohmann::json& c, geo::LonLatHeight& out){
  if (!c.is_array() || c.size() < 2 || !c[0].is_number() || !c[1].is_number()) return false;
  out.lonDeg = c[0].get<double>();
  out.latDeg = c[1].get<double>();
  out.h = 0;
  if (c.size() >= 3 && !c[2].is_null()) {
    if (!c[2].is_number()) return false;
    out.h = c[2].get<double>();
  }
  return std::isfinite(out.lonDeg) && std::isfinite(out.latDeg) && std::isfinite(out.h)
    && out.lonDeg >= -180.0 && out.lonDeg <= 180.0 && out.latDeg >= -90.0 && out.latDeg <= 90.0;
}

inline bool parseLineCoords(const nlohmann::json& coords, std::vector<geo::LonLatHeight>& out){
  if (!coords.is_array() || coords.size() < 2) return false;
  out.clear();
  out.reserve(coords.size());
  for (const auto& c : coords) {
    geo::LonLatHeight p;
    if (!parsePosition(c, p)) return false;
    out.push_back(p);
  }
  return out.size() >= 2;
}

inline void closeRing(std::vector<geo::LonLatHeight>& ring) {
  if (ring.size() >= 2) {
    const auto& a = ring.front();
    const auto& b = ring.back();
    if (std::fabs(a.lonDeg - b.lonDeg) < 1e-12 && std::fabs(a.latDeg - b.latDeg) < 1e-12)
      ring.pop_back();
  }
}

inline bool parsePolygonCoords(const nlohmann::json& coords,
                               std::vector<std::vector<geo::LonLatHeight>>& rings){
  if (!coords.is_array() || coords.empty()) return false;
  rings.clear();
  for (const auto& ringJ : coords) {
    std::vector<geo::LonLatHeight> ring;
    if (!parseLineCoords(ringJ, ring)) return false;
    closeRing(ring);
    if (ring.size() < 3) return false;
    rings.push_back(std::move(ring));
  }
  return !rings.empty();
}

inline void readIdentity(const nlohmann::json& f, VectorFeature& feat) {
  if (f.contains("id")) {
    if (f["id"].is_string()) feat.id = f["id"].get<std::string>();
    else if (f["id"].is_number_integer()) feat.id = std::to_string(f["id"].get<long long>());
  }
  if (f.contains("properties") && f["properties"].is_object()) {
    feat.properties = f["properties"];
    if (feat.properties.contains("name") && feat.properties["name"].is_string())
      feat.name = feat.properties["name"].get<std::string>();
  }
  feat.featureId = feat.id;
  if (feat.id.empty() && !feat.name.empty()) feat.id = feat.name;
}

inline void appendGeometry(const nlohmann::json& geom, VectorFeature proto, int featureIndex,
                           GeoJsonLoadResult& out, int& part) {
  if (geom.is_null()) {
    noteSkip(out, "null-geometry", "Feature geometry is null", proto.featureId, featureIndex);
    return;
  }
  if (!geom.is_object()) {
    noteSkip(out, "invalid-geometry", "Feature geometry must be an object or null", proto.featureId, featureIndex);
    return;
  }
  const std::string gtype = geom.value("type", "");
  const auto coords = geom.contains("coordinates") ? geom["coordinates"] : nlohmann::json();

  auto push = [&](VectorFeature feat) {
    feat.partIndex = part++;
    if (feat.partIndex > 0 && !feat.featureId.empty()) feat.id = feat.featureId + "#" + std::to_string(feat.partIndex);
    out.features.push_back(std::move(feat));
  };

  if (gtype == "Point") {
    geo::LonLatHeight p;
    if (!parsePosition(coords, p)) {
      noteSkip(out, "invalid-coordinates", "Point coordinates are not finite longitude/latitude", proto.featureId, featureIndex);
      return;
    }
    VectorFeature feat = proto;
    feat.kind = GeomKind::Point;
    feat.rings.push_back({p});
    push(std::move(feat));
    return;
  }
  if (gtype == "LineString") {
    std::vector<geo::LonLatHeight> line;
    if (!parseLineCoords(coords, line)) {
      noteSkip(out, "invalid-coordinates", "LineString coordinates are invalid", proto.featureId, featureIndex);
      return;
    }
    VectorFeature feat = proto;
    feat.kind = GeomKind::LineString;
    feat.rings.push_back(std::move(line));
    push(std::move(feat));
    return;
  }
  if (gtype == "Polygon") {
    std::vector<std::vector<geo::LonLatHeight>> rings;
    if (!parsePolygonCoords(coords, rings)) {
      noteSkip(out, "invalid-coordinates", "Polygon rings are invalid", proto.featureId, featureIndex);
      return;
    }
    VectorFeature feat = proto;
    feat.kind = GeomKind::Polygon;
    feat.rings = std::move(rings);
    push(std::move(feat));
    return;
  }
  if (gtype == "MultiPoint" || gtype == "MultiLineString" || gtype == "MultiPolygon") {
    if (!coords.is_array()) {
      noteSkip(out, "invalid-coordinates", gtype + " coordinates must be an array", proto.featureId, featureIndex);
      return;
    }
    const std::string partType = gtype == "MultiPoint" ? "Point" : gtype == "MultiLineString" ? "LineString" : "Polygon";
    if (coords.empty()) {
      noteSkip(out, "invalid-coordinates", gtype + " has no parts", proto.featureId, featureIndex);
      return;
    }
    for (const auto& partCoords : coords) {
      nlohmann::json partGeom = {{"type", partType}, {"coordinates", partCoords}};
      appendGeometry(partGeom, proto, featureIndex, out, part);
    }
    return;
  }
  if (gtype == "GeometryCollection") {
    if (!geom.contains("geometries") || !geom["geometries"].is_array()) {
      noteSkip(out, "invalid-geometry", "GeometryCollection requires a geometries array", proto.featureId, featureIndex);
      return;
    }
    if (geom["geometries"].empty()) {
      noteSkip(out, "null-geometry", "GeometryCollection has no geometries", proto.featureId, featureIndex);
      return;
    }
    for (const auto& child : geom["geometries"]) appendGeometry(child, proto, featureIndex, out, part);
    return;
  }
  noteSkip(out, "unsupported-geometry", gtype.empty() ? "Geometry type is missing" : ("Unsupported geometry " + gtype),
           proto.featureId, featureIndex);
}

inline void consumeFeature(const nlohmann::json& f, int featureIndex, GeoJsonLoadResult& out) {
  if (!f.is_object() || f.value("type", "") != "Feature") {
    noteSkip(out, "invalid-feature", "Expected a GeoJSON Feature object", "", featureIndex);
    return;
  }
  VectorFeature proto;
  readIdentity(f, proto);
  if (!f.contains("geometry")) {
    noteSkip(out, "invalid-geometry", "Feature is missing geometry", proto.featureId, featureIndex);
    return;
  }
  int part = 0;
  const size_t before = out.features.size();
  appendGeometry(f["geometry"], proto, featureIndex, out, part);
  if (out.features.size() == before && part == 0 && (out.diagnostics.empty() || out.diagnostics.back().index != featureIndex)) {
    noteSkip(out, "invalid-geometry", "Feature did not produce geometry", proto.featureId, featureIndex);
  }
}

} // namespace detail

inline GeoJsonLoadResult loadGeoJsonString(const std::string& text){
  using json = nlohmann::json;
  GeoJsonLoadResult out;
  json root = json::parse(text);
  if (!root.is_object()) throw std::runtime_error("vector: GeoJSON root must be an object");
  const std::string type = root.value("type", "");
  if (type == "FeatureCollection") {
    if (!root.contains("features") || !root["features"].is_array())
      throw std::runtime_error("vector: missing features array");
    int index = 0;
    for (const auto& f : root["features"]) detail::consumeFeature(f, index++, out);
    return out;
  }
  if (type == "Feature") {
    detail::consumeFeature(root, 0, out);
    return out;
  }
  if (type == "Point" || type == "LineString" || type == "Polygon" ||
      type == "MultiPoint" || type == "MultiLineString" || type == "MultiPolygon" ||
      type == "GeometryCollection") {
    json feature = {{"type", "Feature"}, {"geometry", root}, {"properties", json::object()}};
    detail::consumeFeature(feature, 0, out);
    return out;
  }
  throw std::runtime_error("vector: unsupported GeoJSON root type");
}

inline GeoJsonLoadResult loadGeoJsonFile(const std::string& path){
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("vector: cannot open " + path);
  std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  return loadGeoJsonString(text);
}

} // namespace vector
