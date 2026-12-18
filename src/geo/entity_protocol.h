#pragma once
#include "geo_camera.h"
#include "geo_pick.h"
#include "entity_shapes.h"
#include "vector/geojson.h"
#include "geocloud/entity.hpp"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace geo {

// 实时实体协议。
// phase=ready 且 accepted=true：命令已写入会话集合，且对应节点已编译进场景图。
// presented 始终为 false：这次回复不表示视频帧已经呈现。
// 带 requestId 的 geo-camera 另回 geo-camera-result：飞行结束为 complete，中途被打断为 cancelled。

using Json = nlohmann::json;
using TerrainSampler = std::function<std::optional<double>(double lonDeg, double latDeg)>;

// 模型局部轴在 ECEF 中的方向，已乘缩放。零姿态：+X 东、+Y 北、+Z 上。
// heading 为正时 +Y 从北转向东；pitch 为正时 +Y 抬头；roll 为正时 +X 下沉。
struct ModelFrame { Ecef x, y, z; };

inline ModelFrame modelFrame(double lonDeg, double latDeg, double heading, double pitch, double roll,
                             double sx, double sy, double sz) {
  struct V { double x, y, z; };
  const double ch = std::cos(heading), sh = std::sin(heading);
  const double cp = std::cos(pitch), sp = std::sin(pitch);
  const double cr = std::cos(roll), sr = std::sin(roll);
  auto ry = [&](V v) { return V{cr * v.x + sr * v.z, v.y, -sr * v.x + cr * v.z}; };
  auto rx = [&](V v) { return V{v.x, cp * v.y - sp * v.z, sp * v.y + cp * v.z}; };
  auto rz = [&](V v) { return V{ch * v.x + sh * v.y, -sh * v.x + ch * v.y, v.z}; };
  auto chain = [&](V v) { return rz(rx(ry(v))); };
  auto toEcef = [&](V v) { return enuToEcefDelta(Enu{v.x, v.y, v.z}, lonDeg, latDeg); };
  return {toEcef(chain(V{sx, 0, 0})), toEcef(chain(V{0, sy, 0})), toEcef(chain(V{0, 0, sz}))};
}

struct EntityIssue {
  std::string code;
  std::string message;
  std::string featureId;
  int index = -1;
};

inline bool collectionIdOk(const std::string& id) {
  if (id.empty() || id.size() > 80) return false;
  const auto ok = [](unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
  };
  if (!((id[0] >= 'A' && id[0] <= 'Z') || (id[0] >= 'a' && id[0] <= 'z') || (id[0] >= '0' && id[0] <= '9'))) return false;
  return std::all_of(id.begin(), id.end(), ok);
}

inline bool forbiddenPropertyKey(const std::string& key) {
  return key.find("password") != std::string::npos || key.find("secret") != std::string::npos ||
         key.find("token") != std::string::npos || key.find("credential") != std::string::npos;
}

inline bool parseHexByte(const std::string& hex, int index, int& out) {
  if (index + 2 > static_cast<int>(hex.size())) return false;
  try {
    out = std::stoi(hex.substr(static_cast<size_t>(index), 2), nullptr, 16);
  } catch (...) {
    return false;
  }
  return true;
}

inline bool parseColor(const Json& value, std::string& css, double& opacity, std::string& err) {
  if (value.is_object()) {
    if (!value.contains("color")) { err = "invalid-color"; return false; }
    double alpha = value.value("alpha", 1.0);
    if (!parseColor(value["color"], css, opacity, err)) return false;
    if (!std::isfinite(alpha) || alpha < 0 || alpha > 1) { err = "invalid-color"; return false; }
    opacity *= alpha;
    return true;
  }
  if (!value.is_string()) { err = "invalid-color"; return false; }
  std::string text = value.get<std::string>();
  for (char& c : text) {
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
  }
  if (!text.empty() && text[0] == '#') {
    std::string hex = text.substr(1);
    if (hex.size() == 3 || hex.size() == 4) {
      std::string expanded;
      for (char c : hex) expanded.push_back(c), expanded.push_back(c);
      hex = expanded;
    }
    if (hex.size() != 6 && hex.size() != 8) { err = "invalid-color"; return false; }
    int r = 0, g = 0, b = 0, a = 255;
    if (!parseHexByte(hex, 0, r) || !parseHexByte(hex, 2, g) || !parseHexByte(hex, 4, b)) { err = "invalid-color"; return false; }
    if (hex.size() == 8 && !parseHexByte(hex, 6, a)) { err = "invalid-color"; return false; }
    char buf[8];
    std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", r, g, b);
    css = buf;
    opacity = a / 255.0;
    return true;
  }
  err = "invalid-color";
  return false;
}

inline Json propertiesObject(const geocloud::Entity& e) {
  if (!e.propertiesJson.empty()) {
    try {
      auto parsed = Json::parse(e.propertiesJson);
      if (parsed.is_object()) return parsed;
    } catch (...) {}
  }
  Json props = Json::object();
  for (const auto& kv : e.properties) {
    try { props[kv.first] = Json::parse(kv.second); }
    catch (...) { props[kv.first] = kv.second; }
  }
  return props;
}

inline Json entityToClientJson(const geocloud::Entity& e) {
  Json positions = Json::array();
  for (size_t i = 0; i + 2 < e.positions.size(); i += 3) {
    positions.push_back({{"lon", e.positions[i]}, {"lat", e.positions[i + 1]}, {"height", e.positions[i + 2]}});
  }
  return {
    {"id", e.id},
    {"name", e.name},
    {"show", e.visible},
    {"collectionId", e.collectionId},
    {"featureId", e.featureId},
    {"partId", e.partIndex},
    {"kind", geocloud::toString(e.kind)},
    {"heightMode", e.heightMode == geocloud::HeightMode::ClampToTerrain ? "clampToGround"
                    : e.heightMode == geocloud::HeightMode::RelativeToTerrain ? "relativeToGround" : "absolute"},
    {"position", {{"lon", e.lon}, {"lat", e.lat}, {"height", e.heightM}}},
    {"properties", propertiesObject(e)},
    {"revision", e.revision},
    {"pixelSize", e.pixelSize},
    {"width", e.style.width},
    {"widthUnit", e.widthIsPixels ? "pixels" : "metres"},
    {"color", e.style.color},
    {"opacity", e.style.opacity},
    {"outline", e.outline},
    {"outlineColor", e.outlineColor},
    {"labelText", e.labelText},
    {"positions", positions},
    {"ringCounts", e.ringCounts},
    {"west", e.west}, {"south", e.south}, {"east", e.east}, {"north", e.north},
    {"rotation", e.rotation},
    {"hasExtrusion", e.hasExtrusion},
    {"extrudedHeight", e.extrudedHeight},
    {"dimensions", {{"x", e.dimensions.x}, {"y", e.dimensions.y}, {"z", e.dimensions.z}}},
    {"fill", e.fill},
    {"modelDatasetId", e.modelDatasetId},
    {"orientation", {{"heading", e.orientation.x}, {"pitch", e.orientation.y}, {"roll", e.orientation.z}}},
    {"scale", {{"x", e.scale.x}, {"y", e.scale.y}, {"z", e.scale.z}}}
  };
}

inline bool readLonLatHeight(const Json& j, double& lon, double& lat, double& h, std::string& err) {
  if (!j.is_object() || !j.contains("lon") || !j.contains("lat") || !j["lon"].is_number() || !j["lat"].is_number()) {
    err = "invalid-coordinates";
    return false;
  }
  lon = j["lon"].get<double>();
  lat = j["lat"].get<double>();
  h = j.value("height", 0.0);
  if (!j.contains("height") && j.contains("heightM")) h = j.value("heightM", 0.0);
  if (!std::isfinite(lon) || !std::isfinite(lat) || !std::isfinite(h) || lon < -180 || lon > 180 || lat < -90 || lat > 90) {
    err = "invalid-coordinates";
    return false;
  }
  return true;
}

inline bool crossesAntimeridian(double lon0, double lon1) {
  return std::fabs(lon1 - lon0) > 180.0;
}

inline std::string validateRings(const geocloud::Entity& e) {
  if (e.kind != geocloud::EntityKind::Polyline && e.kind != geocloud::EntityKind::Polygon &&
      e.kind != geocloud::EntityKind::Rectangle && e.kind != geocloud::EntityKind::Ellipse) return {};
  if (e.positions.size() % 3 != 0) return "invalid-coordinates";
  const size_t count = e.positions.size() / 3;
  std::vector<std::uint32_t> rings = e.ringCounts;
  if (rings.empty()) rings.push_back(static_cast<std::uint32_t>(count));
  size_t cursor = 0;
  for (std::uint32_t n : rings) {
    const size_t need = e.kind == geocloud::EntityKind::Polygon ? 3 : 2;
    if (n < need || cursor + n > count) return "invalid-ring";
    for (size_t i = 0; i < n; ++i) {
      const double lon = e.positions[(cursor + i) * 3];
      const double lat = e.positions[(cursor + i) * 3 + 1];
      const double h = e.positions[(cursor + i) * 3 + 2];
      if (!std::isfinite(lon) || !std::isfinite(lat) || !std::isfinite(h) || lon < -180 || lon > 180 || lat < -90 || lat > 90)
        return "invalid-coordinates";
      if (std::fabs(lat) > 85.0) return "high-latitude-unsupported";
      if (i > 0 && crossesAntimeridian(e.positions[(cursor + i - 1) * 3], lon)) return "antimeridian-unsupported";
    }
    cursor += n;
  }
  if (cursor != count) return "invalid-ring";
  return {};
}

inline std::string resolveEntityHeights(geocloud::Entity& e, const TerrainSampler& sample) {
  if (e.heightMode == geocloud::HeightMode::Absolute) return {};
  auto apply = [&](double lon, double lat, double offset, double& dest) -> std::string {
    if (!sample) return "height-unavailable";
    const auto h = sample(lon, lat);
    if (!h || !std::isfinite(*h)) return "height-unavailable";
    dest = e.heightMode == geocloud::HeightMode::RelativeToTerrain ? (*h + offset) : *h;
    return {};
  };
  const bool ringKind = e.kind == geocloud::EntityKind::Polyline || e.kind == geocloud::EntityKind::Polygon ||
                        e.kind == geocloud::EntityKind::Rectangle || e.kind == geocloud::EntityKind::Ellipse;
  if (ringKind) {
    if (e.hasExtrusion) e.topHeights.clear();
    double heightSum = 0;
    size_t heightCount = 0;
    for (size_t i = 0; i + 2 < e.positions.size(); i += 3) {
      const double offset = e.positions[i + 2];
      if (!sample) return "height-unavailable";
      const auto terrain = sample(e.positions[i], e.positions[i + 1]);
      if (!terrain || !std::isfinite(*terrain)) return "height-unavailable";
      if (e.hasExtrusion && e.heightMode == geocloud::HeightMode::ClampToTerrain) {
        e.positions[i + 2] = *terrain;
        e.topHeights.push_back(*terrain + e.extrudedHeight);
      } else if (e.hasExtrusion && e.heightMode == geocloud::HeightMode::RelativeToTerrain) {
        e.positions[i + 2] = *terrain + offset;
        const double top = *terrain + e.extrudedHeight;
        if (!(top > e.positions[i + 2])) return "invalid-extrusion";
        e.topHeights.push_back(top);
      } else {
        double resolved = offset;
        const std::string err = apply(e.positions[i], e.positions[i + 1], offset, resolved);
        if (!err.empty()) return err;
        e.positions[i + 2] = resolved;
      }
      heightSum += e.positions[i + 2];
      ++heightCount;
    }
    if (e.kind == geocloud::EntityKind::Polyline || e.kind == geocloud::EntityKind::Polygon) {
      if (e.positions.size() >= 3) {
        e.lon = e.positions[0];
        e.lat = e.positions[1];
        e.heightM = e.positions[2];
      }
    } else if (heightCount > 0) {
      e.heightM = heightSum / static_cast<double>(heightCount);
    }
    return {};
  }
  const double offset = e.heightM;
  return apply(e.lon, e.lat, offset, e.heightM);
}

inline Json expandEntitySummary(Json j) {
  const bool hasGraphic = j.contains("point") || j.contains("billboard") || j.contains("polyline") || j.contains("polygon") ||
                          j.contains("model") || j.contains("rectangle") || j.contains("ellipse") || j.contains("circle") ||
                          j.contains("box") || j.contains("cylinder") || j.contains("ellipsoid") ||
                          (j.contains("label") && j["label"].is_object());
  if (hasGraphic || !j.contains("kind")) return j;
  const std::string kind = j.value("kind", "");
  const Json material = {{"color", j.value("color", "#ffffff")}, {"alpha", j.value("opacity", 1.0)}};
  if (kind == "Polygon") {
    Json positions = j.value("positions", Json::array());
    Json rings = Json::array();
    std::vector<int> counts;
    if (j.contains("ringCounts") && j["ringCounts"].is_array()) {
      for (const auto& n : j["ringCounts"]) counts.push_back(n.get<int>());
    }
    if (counts.empty()) counts.push_back(static_cast<int>(positions.size()));
    size_t cursor = 0;
    for (int count : counts) {
      Json ring = Json::array();
      for (int i = 0; i < count && cursor < positions.size(); ++i, ++cursor) ring.push_back(positions[cursor]);
      rings.push_back(std::move(ring));
    }
    Json hierarchy = {{"positions", rings.empty() ? Json::array() : rings[0]}, {"holes", Json::array()}};
    for (size_t i = 1; i < rings.size(); ++i) hierarchy["holes"].push_back(rings[i]);
    j["polygon"] = {
      {"hierarchy", hierarchy},
      {"material", material},
      {"outline", j.value("outline", true)},
      {"outlineColor", j.value("outlineColor", "#ffffff")},
      {"outlineWidth", j.value("width", 1.5)},
      {"outlineWidthUnit", j.value("widthUnit", "pixels")},
      {"fill", j.value("fill", true)}
    };
    if (j.value("hasExtrusion", false)) j["polygon"]["extrudedHeight"] = j.value("extrudedHeight", 0.0);
  } else if (kind == "Rectangle") {
    j["rectangle"] = {
      {"coordinates", {{"west", j.value("west", 0.0)}, {"south", j.value("south", 0.0)}, {"east", j.value("east", 0.0)}, {"north", j.value("north", 0.0)}}},
      {"height", j.value("position", Json::object()).value("height", 0.0)},
      {"rotation", j.value("rotation", 0.0)},
      {"material", material},
      {"outline", j.value("outline", true)},
      {"outlineColor", j.value("outlineColor", "#ffffff")},
      {"outlineWidth", j.value("width", 1.5)},
      {"outlineWidthUnit", j.value("widthUnit", "pixels")},
      {"fill", j.value("fill", true)}
    };
    if (j.value("hasExtrusion", false)) j["rectangle"]["extrudedHeight"] = j.value("extrudedHeight", 0.0);
  } else if (kind == "Ellipse") {
    j["ellipse"] = {
      {"semiMajorAxis", j.value("dimensions", Json::object()).value("x", 0.0)},
      {"semiMinorAxis", j.value("dimensions", Json::object()).value("y", 0.0)},
      {"height", j.value("position", Json::object()).value("height", 0.0)},
      {"rotation", j.value("rotation", 0.0)},
      {"material", material},
      {"outline", j.value("outline", true)},
      {"outlineColor", j.value("outlineColor", "#ffffff")},
      {"outlineWidth", j.value("width", 1.5)},
      {"outlineWidthUnit", j.value("widthUnit", "pixels")},
      {"fill", j.value("fill", true)}
    };
    if (j.value("hasExtrusion", false)) j["ellipse"]["extrudedHeight"] = j.value("extrudedHeight", 0.0);
  } else if (kind == "Box") {
    j["box"] = {{"dimensions", j.value("dimensions", Json::object())}, {"material", material}, {"outline", j.value("outline", true)},
                {"outlineColor", j.value("outlineColor", "#ffffff")}, {"outlineWidth", j.value("width", 1.0)},
                {"outlineWidthUnit", j.value("widthUnit", "pixels")}, {"fill", j.value("fill", true)}};
  } else if (kind == "Cylinder") {
    const Json dimensions = j.value("dimensions", Json::object());
    j["cylinder"] = {{"length", dimensions.value("x", 0.0)}, {"bottomRadius", dimensions.value("y", 0.0)}, {"topRadius", dimensions.value("z", 0.0)},
                     {"material", material}, {"outline", j.value("outline", true)}, {"outlineColor", j.value("outlineColor", "#ffffff")},
                     {"outlineWidth", j.value("width", 1.0)}, {"outlineWidthUnit", j.value("widthUnit", "pixels")},
                     {"fill", j.value("fill", true)}};
  } else if (kind == "Ellipsoid") {
    j["ellipsoid"] = {{"radii", j.value("dimensions", Json::object())}, {"material", material}, {"outline", j.value("outline", true)},
                      {"outlineColor", j.value("outlineColor", "#ffffff")}, {"outlineWidth", j.value("width", 1.0)},
                      {"outlineWidthUnit", j.value("widthUnit", "pixels")}, {"fill", j.value("fill", true)}};
  } else if (kind == "Polyline") {
    j["polyline"] = {{"positions", j.value("positions", Json::array())}, {"width", j.value("width", 2.0)},
                     {"widthUnit", j.value("widthUnit", "pixels")}, {"material", material}};
  } else if (kind == "Model") {
    j["model"] = {{"resourceId", j.value("modelDatasetId", "")}};
  } else if (kind == "Point" || kind == "Billboard" || kind == "Label") {
    if (kind == "Billboard") j["billboard"] = {{"pixelSize", j.value("pixelSize", 12.0)}, {"color", material}};
    else if (kind != "Label") j["point"] = {{"pixelSize", j.value("pixelSize", 12.0)}, {"color", material}};
    if (j.contains("labelText") && j["labelText"].is_string() && !j["labelText"].get<std::string>().empty())
      j["label"] = {{"text", j["labelText"]}};
  }
  return j;
}

inline bool entityFromClientJson(const Json& source, const std::string& fallbackCollection, geocloud::Entity& e, std::string& err) {
  const Json j = expandEntitySummary(source);
  e = {};
  e.collectionId = j.value("collectionId", fallbackCollection);
  if (!collectionIdOk(e.collectionId)) { err = "invalid-collection"; return false; }
  e.id = j.value("id", "");
  e.name = j.value("name", "");
  e.visible = j.value("show", true);
  e.featureId = j.value("featureId", "");
  e.partIndex = j.value("partId", 0);
  e.scope = geocloud::EntityScope::Session;
  e.sessionId = "session";
  const std::string mode = j.value("heightMode", "absolute");
  if (mode == "clampToGround") e.heightMode = geocloud::HeightMode::ClampToTerrain;
  else if (mode == "relativeToGround") e.heightMode = geocloud::HeightMode::RelativeToTerrain;
  else if (mode == "absolute") e.heightMode = geocloud::HeightMode::Absolute;
  else { err = "invalid-height-mode"; return false; }

  const bool hasPoint = j.contains("point");
  const bool hasBillboard = j.contains("billboard");
  const bool hasLabel = j.contains("label");
  const bool hasPolyline = j.contains("polyline");
  const bool hasPolygon = j.contains("polygon");
  const bool hasModel = j.contains("model");
  const bool hasRectangle = j.contains("rectangle");
  const bool hasEllipse = j.contains("ellipse");
  const bool hasCircle = j.contains("circle");
  const bool hasBox = j.contains("box");
  const bool hasCylinder = j.contains("cylinder");
  const bool hasEllipsoid = j.contains("ellipsoid");
  const int shapeCount = (hasPoint ? 1 : 0) + (hasBillboard ? 1 : 0) + (hasPolyline ? 1 : 0) + (hasPolygon ? 1 : 0) +
                         (hasModel ? 1 : 0) + (hasRectangle ? 1 : 0) + (hasEllipse ? 1 : 0) + (hasCircle ? 1 : 0) +
                         (hasBox ? 1 : 0) + (hasCylinder ? 1 : 0) + (hasEllipsoid ? 1 : 0);
  if (shapeCount > 1) {
    err = "invalid-combination";
    return false;
  }
  if (hasBillboard && j["billboard"].is_object() && j["billboard"].contains("image")) {
    err = "unsupported-billboard-image";
    return false;
  }
  if (shapeCount == 0 && !hasLabel) {
    err = "missing-graphics";
    return false;
  }

  if (j.contains("properties")) {
    if (!j["properties"].is_object()) { err = "invalid-properties"; return false; }
    for (auto it = j["properties"].begin(); it != j["properties"].end(); ++it) {
      if (forbiddenPropertyKey(it.key())) { err = "forbidden-property"; return false; }
      e.properties[it.key()] = it.value().is_string() ? it.value().get<std::string>() : it.value().dump();
    }
    e.propertiesJson = j["properties"].dump();
  }

  auto takeColor = [&](const Json& source, const char* key, std::string& css, double& opacity) {
    if (!source.contains(key)) return true;
    std::string colorErr;
    if (!parseColor(source[key], css, opacity, colorErr)) { err = colorErr; return false; }
    return true;
  };

  if (hasPolygon) {
    e.kind = geocloud::EntityKind::Polygon;
    const auto& poly = j["polygon"];
    if (!poly.is_object() || !poly.contains("hierarchy") || !poly["hierarchy"].is_object()) { err = "invalid-ring"; return false; }
    const auto& hierarchy = poly["hierarchy"];
    auto appendRing = [&](const Json& positions) -> bool {
      if (!positions.is_array()) { err = "invalid-ring"; return false; }
      std::uint32_t count = 0;
      double firstLon = 0, prevLon = 0;
      bool any = false;
      for (const auto& p : positions) {
        double lon = 0, lat = 0, h = 0;
        if (!readLonLatHeight(p, lon, lat, h, err)) return false;
        if (any && crossesAntimeridian(prevLon, lon)) { err = "antimeridian-unsupported"; return false; }
        if (std::fabs(lat) > 85.0) { err = "high-latitude-unsupported"; return false; }
        if (!any) firstLon = lon;
        prevLon = lon;
        any = true;
        e.positions.push_back(lon);
        e.positions.push_back(lat);
        e.positions.push_back(h);
        ++count;
      }
      if (count >= 2 && std::fabs(e.positions[e.positions.size() - 3] - firstLon) < 1e-12 &&
          std::fabs(e.positions[e.positions.size() - 2] - e.positions[e.positions.size() - 3 * count + 1]) < 1e-12) {
        e.positions.resize(e.positions.size() - 3);
        --count;
      }
      if (count < 3) { err = "invalid-ring"; return false; }
      e.ringCounts.push_back(count);
      return true;
    };
    if (!appendRing(hierarchy.value("positions", Json::array()))) return false;
    if (hierarchy.contains("holes")) {
      if (!hierarchy["holes"].is_array()) { err = "invalid-ring"; return false; }
      for (const auto& hole : hierarchy["holes"]) {
        if (!appendRing(hole)) return false;
      }
    }
    if (poly.contains("granularity") || poly.contains("perPositionHeight") || poly.contains("classificationType") ||
        poly.contains("arcType") || poly.contains("closeTop") || poly.contains("closeBottom") || poly.contains("shadows")) {
      err = "unsupported-geometry-option";
      return false;
    }
    e.fill = poly.value("fill", true);
    e.outline = poly.value("outline", true);
    if (!e.fill && !e.outline) { err = "invalid-style"; return false; }
    if (poly.contains("extrudedHeight")) {
      e.hasExtrusion = true;
      e.extrudedHeight = poly.value("extrudedHeight", 0.0);
    }
    e.style.width = poly.value("outlineWidth", 1.5);
    e.widthIsPixels = poly.value("outlineWidthUnit", "pixels") == "pixels";
    e.outlineColor = "#ffffff";
    double outlineOpacity = 1;
    if (poly.contains("outlineColor") && !takeColor(poly, "outlineColor", e.outlineColor, outlineOpacity)) return false;
    e.style.color = "#3388ff";
    e.style.opacity = 0.35;
    if (poly.contains("material") && !takeColor(poly, "material", e.style.color, e.style.opacity)) return false;
    const std::string extrusionErr = sealExtrusion(e);
    if (!extrusionErr.empty()) { err = extrusionErr; return false; }
  } else if (hasPolyline) {
    e.kind = geocloud::EntityKind::Polyline;
    const auto& line = j["polyline"];
    if (!line.is_object() || !line.contains("positions") || !line["positions"].is_array()) { err = "invalid-coordinates"; return false; }
    double prevLon = 0;
    bool any = false;
    for (const auto& p : line["positions"]) {
      double lon = 0, lat = 0, h = 0;
      if (!readLonLatHeight(p, lon, lat, h, err)) return false;
      if (any && crossesAntimeridian(prevLon, lon)) { err = "antimeridian-unsupported"; return false; }
      if (std::fabs(lat) > 85.0) { err = "high-latitude-unsupported"; return false; }
      prevLon = lon;
      any = true;
      e.positions.push_back(lon);
      e.positions.push_back(lat);
      e.positions.push_back(h);
    }
    if (e.positions.size() < 6) { err = "invalid-coordinates"; return false; }
    e.style.width = line.value("width", 2.0);
    e.widthIsPixels = line.value("widthUnit", "pixels") == "pixels";
    e.style.color = "#00cc66";
    e.style.opacity = 1;
    if (line.contains("material") && !takeColor(line, "material", e.style.color, e.style.opacity)) return false;
  } else if (hasRectangle || hasEllipse || hasCircle || hasBox || hasCylinder || hasEllipsoid) {
    auto applySurface = [&](const Json& graphic, const char* fallbackColor, double fallbackOpacity, double fallbackWidth) -> bool {
      e.fill = graphic.value("fill", true);
      e.outline = graphic.value("outline", true);
      if (!e.fill && !e.outline) { err = "invalid-style"; return false; }
      e.style.width = graphic.value("outlineWidth", fallbackWidth);
      e.widthIsPixels = graphic.value("outlineWidthUnit", "pixels") == "pixels";
      e.outlineColor = "#ffffff";
      double outlineOpacity = 1;
      if (graphic.contains("outlineColor") && !takeColor(graphic, "outlineColor", e.outlineColor, outlineOpacity)) return false;
      e.style.color = fallbackColor;
      e.style.opacity = fallbackOpacity;
      if (graphic.contains("material") && !takeColor(graphic, "material", e.style.color, e.style.opacity)) return false;
      if (graphic.contains("extrudedHeight")) {
        e.hasExtrusion = true;
        e.extrudedHeight = graphic.value("extrudedHeight", 0.0);
      }
      return true;
    };
    auto readAnchor = [&]() -> bool {
      if (!j.contains("position") || !readLonLatHeight(j["position"], e.lon, e.lat, e.heightM, err)) {
        if (err.empty()) err = "invalid-coordinates";
        return false;
      }
      return true;
    };
    if (hasRectangle) {
      const auto& graphic = j["rectangle"];
      if (!allowGeometryKeys(graphic, {"coordinates", "height", "extrudedHeight", "rotation", "material", "outline", "outlineColor", "outlineWidth", "outlineWidthUnit", "fill"}, err)) return false;
      if (!graphic.contains("coordinates") || !graphic["coordinates"].is_object()) { err = "invalid-rectangle"; return false; }
      const auto& coordinates = graphic["coordinates"];
      e.kind = geocloud::EntityKind::Rectangle;
      e.west = coordinates.value("west", 0.0);
      e.south = coordinates.value("south", 0.0);
      e.east = coordinates.value("east", 0.0);
      e.north = coordinates.value("north", 0.0);
      e.heightM = graphic.value("height", 0.0);
      e.rotation = graphic.value("rotation", 0.0);
      if (!applySurface(graphic, "#3388ff", 0.35, 1.5)) return false;
      const std::string ringErr = buildRectangleRing(e);
      if (!ringErr.empty()) { err = ringErr; return false; }
    } else if (hasEllipse || hasCircle) {
      const auto& graphic = hasCircle ? j["circle"] : j["ellipse"];
      if (hasCircle) {
        if (!allowGeometryKeys(graphic, {"radius", "height", "extrudedHeight", "material", "outline", "outlineColor", "outlineWidth", "outlineWidthUnit", "fill"}, err)) return false;
      } else if (!allowGeometryKeys(graphic, {"semiMajorAxis", "semiMinorAxis", "height", "extrudedHeight", "rotation", "material", "outline", "outlineColor", "outlineWidth", "outlineWidthUnit", "fill"}, err)) {
        return false;
      }
      if (!readAnchor()) return false;
      e.kind = geocloud::EntityKind::Ellipse;
      if (hasCircle) {
        e.dimensions.x = e.dimensions.y = graphic.value("radius", 0.0);
        e.rotation = 0;
      } else {
        e.dimensions.x = graphic.value("semiMajorAxis", 0.0);
        e.dimensions.y = graphic.value("semiMinorAxis", 0.0);
        e.rotation = graphic.value("rotation", 0.0);
      }
      if (graphic.contains("height")) e.heightM = graphic.value("height", e.heightM);
      if (!applySurface(graphic, "#3388ff", 0.35, 1.5)) return false;
      const std::string ringErr = buildEllipseRing(e);
      if (!ringErr.empty()) { err = ringErr; return false; }
    } else if (hasBox || hasEllipsoid) {
      const auto& graphic = hasBox ? j["box"] : j["ellipsoid"];
      const char* code = hasBox ? "invalid-box" : "invalid-ellipsoid";
      if (hasBox) {
        if (!allowGeometryKeys(graphic, {"dimensions", "material", "outline", "outlineColor", "outlineWidth", "outlineWidthUnit", "fill"}, err)) return false;
      } else if (!allowGeometryKeys(graphic, {"radii", "material", "outline", "outlineColor", "outlineWidth", "outlineWidthUnit", "fill"}, err)) {
        return false;
      }
      if (!readAnchor()) return false;
      e.kind = hasBox ? geocloud::EntityKind::Box : geocloud::EntityKind::Ellipsoid;
      const char* sizeKey = hasBox ? "dimensions" : "radii";
      if (!graphic.contains(sizeKey) || !readDimensions(graphic[sizeKey], e.dimensions, err, code)) {
        if (err.empty()) err = code;
        return false;
      }
      if (!applySurface(graphic, "#ffcc66", 0.85, 1.0)) return false;
    } else {
      const auto& graphic = j["cylinder"];
      if (!allowGeometryKeys(graphic, {"length", "topRadius", "bottomRadius", "material", "outline", "outlineColor", "outlineWidth", "outlineWidthUnit", "fill"}, err)) return false;
      if (!readAnchor()) return false;
      e.kind = geocloud::EntityKind::Cylinder;
      e.dimensions.x = graphic.value("length", 0.0);
      e.dimensions.y = graphic.value("bottomRadius", 0.0);
      e.dimensions.z = graphic.value("topRadius", 0.0);
      if (!finiteRange(e.dimensions.x, 0.0, 1.0e7) || e.dimensions.y < 0 || e.dimensions.z < 0 ||
          e.dimensions.y > 1.0e7 || e.dimensions.z > 1.0e7 || (e.dimensions.y <= 0 && e.dimensions.z <= 0) ||
          !std::isfinite(e.dimensions.y) || !std::isfinite(e.dimensions.z)) {
        err = "invalid-cylinder";
        return false;
      }
      if (!applySurface(graphic, "#ffcc66", 0.85, 1.0)) return false;
    }
    const std::string extrusionErr = sealExtrusion(e);
    if (!extrusionErr.empty()) { err = extrusionErr; return false; }
  } else if (hasModel) {
    const auto& model = j["model"];
    if (!model.is_object()) { err = "invalid-model"; return false; }
    if (model.contains("url") || model.contains("uri") || model.contains("path")) {
      err = "untrusted-model-source";
      return false;
    }
    if (model.contains("runAnimations") || model.contains("animations") || model.contains("articulations")) {
      err = "unsupported-model-animation";
      return false;
    }
    if (!model.contains("resourceId") || !model["resourceId"].is_string() || model["resourceId"].get<std::string>().empty()) {
      err = "model-resource-required";
      return false;
    }
    e.kind = geocloud::EntityKind::Model;
    e.modelDatasetId = model["resourceId"].get<std::string>();
    e.modelPath = j.value("modelPath", "");
    if (!j.contains("position") || !readLonLatHeight(j["position"], e.lon, e.lat, e.heightM, err)) {
      if (err.empty()) err = "invalid-coordinates";
      return false;
    }
    if (j.contains("orientation")) {
      const auto& orientation = j["orientation"];
      if (!orientation.is_object()) { err = "invalid-orientation"; return false; }
      e.orientation.x = orientation.value("heading", 0.0);
      e.orientation.y = orientation.value("pitch", 0.0);
      e.orientation.z = orientation.value("roll", 0.0);
      if (!std::isfinite(e.orientation.x) || !std::isfinite(e.orientation.y) || !std::isfinite(e.orientation.z) ||
          std::fabs(e.orientation.x) > 1e6 || std::fabs(e.orientation.y) > 1e6 || std::fabs(e.orientation.z) > 1e6) {
        err = "invalid-orientation";
        return false;
      }
    }
    if (j.contains("scale")) {
      const auto& scale = j["scale"];
      if (scale.is_number()) {
        e.scale.x = e.scale.y = e.scale.z = scale.get<double>();
      } else if (scale.is_object()) {
        e.scale.x = scale.value("x", 1.0);
        e.scale.y = scale.value("y", 1.0);
        e.scale.z = scale.value("z", 1.0);
      } else {
        err = "invalid-scale";
        return false;
      }
      if (!std::isfinite(e.scale.x) || !std::isfinite(e.scale.y) || !std::isfinite(e.scale.z) ||
          e.scale.x <= 0 || e.scale.y <= 0 || e.scale.z <= 0 ||
          e.scale.x > 1e6 || e.scale.y > 1e6 || e.scale.z > 1e6) {
        err = "invalid-scale";
        return false;
      }
    }
    if (hasLabel) {
      const auto& label = j["label"];
      if (!label.is_object() || !label.contains("text") || !label["text"].is_string()) { err = "invalid-label"; return false; }
      e.labelText = label["text"].get<std::string>();
      if (e.labelText.empty()) { err = "invalid-label"; return false; }
      for (unsigned char c : e.labelText) if (c < 0x20) { err = "invalid-label"; return false; }
      e.labelFont = label.value("font", "16px sans-serif");
    }
  } else {
    if (!j.contains("position") || !readLonLatHeight(j["position"], e.lon, e.lat, e.heightM, err)) {
      if (err.empty()) err = "invalid-coordinates";
      return false;
    }
    const Json graphic = hasPoint ? j["point"] : hasBillboard ? j["billboard"] : Json::object();
    e.kind = hasBillboard ? geocloud::EntityKind::Billboard : hasLabel && !hasPoint ? geocloud::EntityKind::Label : geocloud::EntityKind::Point;
    e.pixelSize = graphic.is_object() ? graphic.value("pixelSize", 12.0) : 12.0;
    if (!std::isfinite(e.pixelSize) || e.pixelSize <= 0 || e.pixelSize > 256) { err = "invalid-pixel-size"; return false; }
    e.style.color = "#ffcc00";
    e.style.opacity = 1;
    if (graphic.is_object() && graphic.contains("color") && !takeColor(graphic, "color", e.style.color, e.style.opacity)) return false;
    if (hasLabel) {
      const auto& label = j["label"];
      if (!label.is_object() || !label.contains("text") || !label["text"].is_string()) { err = "invalid-label"; return false; }
      e.labelText = label["text"].get<std::string>();
      if (e.labelText.empty()) { err = "invalid-label"; return false; }
      for (unsigned char c : e.labelText) if (c < 0x20) { err = "invalid-label"; return false; }
      e.labelFont = label.value("font", "16px sans-serif");
      if (label.contains("fillColor")) {
        std::string fill = e.style.color;
        double opacity = e.style.opacity;
        if (!takeColor(label, "fillColor", fill, opacity)) return false;
        if (!hasPoint && !hasBillboard) { e.style.color = fill; e.style.opacity = opacity; }
      }
      if (label.contains("outlineColor")) {
        double outlineOpacity = 1;
        if (!takeColor(label, "outlineColor", e.outlineColor, outlineOpacity)) return false;
      }
    }
  }
  if (!std::isfinite(e.style.width) || e.style.width < 0 || e.style.width > 100000) { err = "invalid-width"; return false; }
  if (hasLabel && e.labelText.empty()) {
    const auto& label = j["label"];
    if (!label.is_object() || !label.contains("text") || !label["text"].is_string() || label["text"].get<std::string>().empty()) {
      err = "invalid-label";
      return false;
    }
    e.labelText = label["text"].get<std::string>();
    for (unsigned char c : e.labelText) if (c < 0x20) { err = "invalid-label"; return false; }
    e.labelFont = label.value("font", "16px sans-serif");
  }
  if (e.labelText.empty() && j.contains("labelText") && j["labelText"].is_string()) {
    e.labelText = j["labelText"].get<std::string>();
  }
  if (e.positions.size() >= 3 && (e.kind == geocloud::EntityKind::Polyline || e.kind == geocloud::EntityKind::Polygon)) {
    e.lon = e.positions[0];
    e.lat = e.positions[1];
    e.heightM = e.positions[2];
  }
  const std::string ringErr = validateRings(e);
  if (!ringErr.empty()) { err = ringErr; return false; }
  return true;
}

inline geocloud::Entity entityFromFeature(const vector::VectorFeature& feature, const std::string& collectionId, geocloud::HeightMode mode) {
  geocloud::Entity e;
  e.id = feature.id;
  e.featureId = feature.featureId.empty() ? feature.id : feature.featureId;
  e.partIndex = feature.partIndex;
  e.name = feature.name;
  e.collectionId = collectionId;
  e.layerId = collectionId;
  e.scope = geocloud::EntityScope::Session;
  e.sessionId = "session";
  e.heightMode = mode;
  e.visible = true;
  e.propertiesJson = feature.properties.is_object() ? feature.properties.dump() : "{}";
  if (feature.properties.is_object()) {
    for (auto it = feature.properties.begin(); it != feature.properties.end(); ++it) {
      e.properties[it.key()] = it.value().is_string() ? it.value().get<std::string>() : it.value().dump();
    }
  }
  if (feature.kind == vector::GeomKind::Point) {
    e.kind = geocloud::EntityKind::Point;
    if (!feature.rings.empty() && !feature.rings[0].empty()) {
      e.lon = feature.rings[0][0].lonDeg;
      e.lat = feature.rings[0][0].latDeg;
      e.heightM = feature.rings[0][0].h;
    }
    e.style.color = "#ffcc00";
  } else if (feature.kind == vector::GeomKind::LineString) {
    e.kind = geocloud::EntityKind::Polyline;
    e.style.color = "#00cc66";
    e.style.width = 2;
    e.widthIsPixels = true;
  } else {
    e.kind = geocloud::EntityKind::Polygon;
    e.style.color = "#3388ff";
    e.style.opacity = 0.35;
    e.style.width = 1.5;
    e.widthIsPixels = true;
    e.outlineColor = "#ffffff";
  }
  if (feature.kind != vector::GeomKind::Point) {
    for (const auto& ring : feature.rings) {
      e.ringCounts.push_back(static_cast<std::uint32_t>(ring.size()));
      for (const auto& p : ring) {
        e.positions.push_back(p.lonDeg);
        e.positions.push_back(p.latDeg);
        e.positions.push_back(p.h);
      }
    }
    if (!e.positions.empty()) {
      e.lon = e.positions[0];
      e.lat = e.positions[1];
      e.heightM = e.positions[2];
    }
  }
  if (!feature.name.empty()) e.labelText = feature.name;
  return e;
}

inline std::vector<EntityIssue> importGeoJson(const vector::GeoJsonLoadResult& loaded, const std::string& collectionId,
                                             geocloud::HeightMode mode, const TerrainSampler& sample,
                                             std::vector<geocloud::Entity>& out) {
  std::vector<EntityIssue> issues;
  for (const auto& diag : loaded.diagnostics) issues.push_back({diag.code, diag.message, diag.featureId, diag.index});
  std::unordered_set<std::string> seen;
  for (const auto& feature : loaded.features) {
    geocloud::Entity e = entityFromFeature(feature, collectionId, mode);
    bool forbidden = false;
    for (const auto& kv : e.properties) {
      if (forbiddenPropertyKey(kv.first)) {
        issues.push_back({"forbidden-property", "Feature properties contain a forbidden key", e.featureId, -1});
        forbidden = true;
        break;
      }
    }
    if (forbidden) continue;
    const std::string ringErr = validateRings(e);
    if (!ringErr.empty()) {
      issues.push_back({ringErr, "Feature geometry is outside the supported range", e.featureId, -1});
      continue;
    }
    if (e.lon < -180 || e.lon > 180 || e.lat < -90 || e.lat > 90) {
      issues.push_back({"invalid-coordinates", "Feature position is outside longitude/latitude bounds", e.featureId, -1});
      continue;
    }
    const std::string heightErr = resolveEntityHeights(e, sample);
    if (!heightErr.empty()) {
      issues.push_back({heightErr, "Terrain height for this feature is unavailable", e.featureId, -1});
      continue;
    }
    if (!e.id.empty() && !seen.insert(e.id).second) {
      issues.push_back({"duplicate-id", "Duplicate feature id was suffixed", e.featureId, -1});
      e.id += "#dup" + std::to_string(seen.size());
    }
    out.push_back(std::move(e));
  }
  return issues;
}

inline Json issuesToJson(const std::vector<EntityIssue>& issues) {
  Json out = Json::array();
  for (const auto& issue : issues) {
    out.push_back({{"code", issue.code}, {"message", issue.message}, {"featureId", issue.featureId}, {"index", issue.index}});
  }
  return out;
}

inline bool ringContains(const std::vector<std::pair<double, double>>& ring, double lon, double lat) {
  bool inside = false;
  const size_t n = ring.size();
  if (n < 3) return false;
  for (size_t i = 0, j = n - 1; i < n; j = i++) {
    const double yi = ring[i].second, yj = ring[j].second;
    const double xi = ring[i].first, xj = ring[j].first;
    const bool intersect = ((yi > lat) != (yj > lat)) &&
      (lon < (xj - xi) * (lat - yi) / ((yj - yi) + 0.0) + xi);
    if (intersect) inside = !inside;
  }
  return inside;
}

inline bool polygonContains(const geocloud::Entity& e, double lon, double lat) {
  std::vector<std::uint32_t> rings = e.ringCounts;
  const size_t count = e.positions.size() / 3;
  if (rings.empty() && count >= 3) rings.push_back(static_cast<std::uint32_t>(count));
  bool outer = false;
  size_t cursor = 0;
  for (size_t r = 0; r < rings.size(); ++r) {
    std::vector<std::pair<double, double>> ring;
    for (std::uint32_t i = 0; i < rings[r] && cursor < count; ++i, ++cursor) {
      ring.push_back({e.positions[cursor * 3], e.positions[cursor * 3 + 1]});
    }
    const bool hit = ringContains(ring, lon, lat);
    if (r == 0) outer = hit;
    else if (hit) return false;
  }
  return outer;
}

inline bool projectToPixel(const GeoCameraSnapshot& cam, const Ecef& point, double& px, double& py) {
  if (cam.widthPx <= 0 || cam.heightPx <= 0) return false;
  Ecef forward{cam.centerEcef.x - cam.eyeEcef.x, cam.centerEcef.y - cam.eyeEcef.y, cam.centerEcef.z - cam.eyeEcef.z};
  forward = normalizeEcef(forward);
  Ecef right = normalizeEcef(crossEcef(forward, cam.upEcef));
  Ecef up = crossEcef(right, forward);
  Ecef delta{point.x - cam.eyeEcef.x, point.y - cam.eyeEcef.y, point.z - cam.eyeEcef.z};
  const double z = dotEcef(delta, forward);
  if (z <= 1.0) return false;
  const double x = dotEcef(delta, right);
  const double y = dotEcef(delta, up);
  const double tanHalf = std::tan(degToRad(cam.vfovDeg) * 0.5);
  const double aspect = static_cast<double>(cam.widthPx) / static_cast<double>(cam.heightPx);
  const double ndcX = x / (z * aspect * tanHalf);
  const double ndcY = y / (z * tanHalf);
  px = (ndcX + 1.0) * 0.5 * cam.widthPx;
  py = (1.0 - ndcY) * 0.5 * cam.heightPx;
  return true;
}

inline double pointRayT(const GeoCameraSnapshot& cam, const Ecef& point) {
  Ecef forward{cam.centerEcef.x - cam.eyeEcef.x, cam.centerEcef.y - cam.eyeEcef.y, cam.centerEcef.z - cam.eyeEcef.z};
  forward = normalizeEcef(forward);
  return dotEcef(Ecef{point.x - cam.eyeEcef.x, point.y - cam.eyeEcef.y, point.z - cam.eyeEcef.z}, forward);
}

struct ObjectPick {
  bool hit = false;
  std::string id;
  bool useEntityPosition = false;
};

inline ObjectPick pickEntityObject(const std::vector<geocloud::Entity>& entities, const GeoCameraSnapshot& cam,
                                  double nx, double ny, bool groundOk, double groundT, const std::string& groundKind,
                                  double groundLon, double groundLat) {
  ObjectPick pointBest;
  ObjectPick areaBest;
  double bestPx = 1e12;
  double bestArea = 1e300;
  const double clickX = nx * cam.widthPx;
  const double clickY = ny * cam.heightPx;
  for (const auto& e : entities) {
    if (!e.visible) continue;
    const bool area = e.kind == geocloud::EntityKind::Polygon || e.kind == geocloud::EntityKind::Rectangle ||
                      e.kind == geocloud::EntityKind::Ellipse;
    if (area) {
      if (!groundOk || groundKind == "tileset") continue;
      if (!polygonContains(e, groundLon, groundLat)) continue;
      const double span = e.ringCounts.empty() ? static_cast<double>(e.positions.size() / 3) : e.ringCounts[0];
      if (!areaBest.hit || span < bestArea) {
        areaBest.hit = true;
        areaBest.id = e.id;
        areaBest.useEntityPosition = false;
        bestArea = span;
      }
      continue;
    }
    const bool linear = e.kind == geocloud::EntityKind::Polyline;
    const size_t verts = linear ? e.positions.size() / 3 : 1;
    for (size_t i = 0; i < verts; ++i) {
      const double lon = linear ? e.positions[i * 3] : e.lon;
      const double lat = linear ? e.positions[i * 3 + 1] : e.lat;
      const double h = linear ? e.positions[i * 3 + 2] : e.heightM;
      const Ecef at = lonLatHeightToEcef({lon, lat, h});
      const double t = pointRayT(cam, at);
      if (groundOk && t > groundT + std::max(2.0, e.pixelSize)) continue;
      double px = 0, py = 0;
      if (!projectToPixel(cam, at, px, py)) continue;
      const double dist = std::hypot(px - clickX, py - clickY);
      const bool model = e.kind == geocloud::EntityKind::Model;
      const bool volume = e.kind == geocloud::EntityKind::Box || e.kind == geocloud::EntityKind::Cylinder ||
                          e.kind == geocloud::EntityKind::Ellipsoid;
      const double metresPerPixel = 2.0 * std::max(t, 1.0) * std::tan(degToRad(cam.vfovDeg) * 0.5) / static_cast<double>(cam.heightPx);
      const double volumePx = volume && metresPerPixel > 0 ? volumeRadiusM(e) / metresPerPixel : 0.0;
      const double radius = volume ? std::max(8.0, volumePx) : model ? 18.0
                                  : linear ? std::max(6.0, e.widthIsPixels ? e.style.width : 6.0)
                                           : std::max(6.0, e.pixelSize * 0.5);
      if (dist <= radius && dist < bestPx) {
        bestPx = dist;
        pointBest.hit = true;
        pointBest.id = e.id;
        pointBest.useEntityPosition = !linear;
      }
    }
  }
  return pointBest.hit ? pointBest : areaBest;
}

inline Json objectJson(const geocloud::Entity& e, std::uint64_t presentedFrameId) {
  return {
    {"id", e.id},
    {"collectionId", e.collectionId},
    {"featureId", e.featureId},
    {"partId", e.partIndex},
    {"name", e.name},
    {"properties", propertiesObject(e)},
    {"presentedFrameId", presentedFrameId}
  };
}

} // namespace geo
