#pragma once
#include "geo_transform.h"
#include "geocloud/entity.hpp"
#include <nlohmann/json.hpp>
#include <cmath>
#include <initializer_list>
#include <string>

namespace geo {

inline bool allowGeometryKeys(const nlohmann::json& object, std::initializer_list<const char*> keys, std::string& err) {
  if (!object.is_object()) { err = "invalid-geometry"; return false; }
  for (auto it = object.begin(); it != object.end(); ++it) {
    bool known = false;
    for (const char* key : keys) {
      if (it.key() == key) { known = true; break; }
    }
    if (!known) { err = "unsupported-geometry-option"; return false; }
  }
  return true;
}

inline bool finiteRange(double value, double minExclusive, double maxInclusive) {
  return std::isfinite(value) && value > minExclusive && value <= maxInclusive;
}

inline std::string pushFootprint(geocloud::Entity& e, double lon, double lat, double height, double& prevLon, bool& any) {
  if (!std::isfinite(lon) || !std::isfinite(lat) || lon < -180.0 || lon > 180.0 || lat < -90.0 || lat > 90.0)
    return "invalid-coordinates";
  if (std::fabs(lat) > 85.0) return "high-latitude-unsupported";
  if (any && std::fabs(lon - prevLon) > 180.0) return "antimeridian-unsupported";
  prevLon = lon;
  any = true;
  e.positions.push_back(lon);
  e.positions.push_back(lat);
  e.positions.push_back(height);
  return {};
}

inline std::string buildRectangleRing(geocloud::Entity& e) {
  if (!(e.north > e.south) || !(std::fabs(e.east - e.west) > 0.0)) return "invalid-rectangle";
  if (!(e.east > e.west) || e.east - e.west > 180.0) return "antimeridian-unsupported";
  if (std::fabs(e.south) > 85.0 || std::fabs(e.north) > 85.0) return "high-latitude-unsupported";
  if (!std::isfinite(e.rotation) || std::fabs(e.rotation) > 1e6) return "invalid-orientation";
  const double height = e.heightM;
  const double lon0 = 0.5 * (e.west + e.east);
  const double lat0 = 0.5 * (e.south + e.north);
  e.lon = lon0;
  e.lat = lat0;
  const double cornerLon[4] = {e.west, e.east, e.east, e.west};
  const double cornerLat[4] = {e.south, e.south, e.north, e.north};
  double prevLon = 0;
  bool any = false;
  if (std::fabs(e.rotation) < 1e-12) {
    for (int i = 0; i < 4; ++i) {
      const std::string err = pushFootprint(e, cornerLon[i], cornerLat[i], height, prevLon, any);
      if (!err.empty()) return err;
    }
  } else {
    const double c = std::cos(e.rotation);
    const double s = std::sin(e.rotation);
    const Ecef center = lonLatHeightToEcef({lon0, lat0, height});
    for (int i = 0; i < 4; ++i) {
      const Ecef at = lonLatHeightToEcef({cornerLon[i], cornerLat[i], height});
      const Enu enu = ecefDeltaToEnu(Ecef{at.x - center.x, at.y - center.y, at.z - center.z}, lon0, lat0);
      const Ecef turned = enuToEcefDelta(Enu{c * enu.e - s * enu.n, s * enu.e + c * enu.n, 0.0}, lon0, lat0);
      const LonLatHeight llh = ecefToLonLatHeight(Ecef{center.x + turned.x, center.y + turned.y, center.z + turned.z});
      const std::string err = pushFootprint(e, llh.lonDeg, llh.latDeg, height, prevLon, any);
      if (!err.empty()) return err;
    }
  }
  if (std::fabs(e.positions[0] - e.positions[e.positions.size() - 3]) > 180.0) return "antimeridian-unsupported";
  e.ringCounts = {4};
  return {};
}

inline std::string buildEllipseRing(geocloud::Entity& e) {
  if (!finiteRange(e.dimensions.x, 0.0, 2.0e6) || !finiteRange(e.dimensions.y, 0.0, 2.0e6)) return "invalid-ellipse";
  if (!std::isfinite(e.rotation) || std::fabs(e.rotation) > 1e6) return "invalid-orientation";
  if (std::fabs(e.lat) > 85.0) return "high-latitude-unsupported";
  constexpr int segments = 48;
  const double c = std::cos(e.rotation);
  const double s = std::sin(e.rotation);
  const Ecef center = lonLatHeightToEcef({e.lon, e.lat, e.heightM});
  double prevLon = 0;
  bool any = false;
  for (int i = 0; i < segments; ++i) {
    const double theta = (6.283185307179586 * i) / segments;
    const double x = std::cos(theta) * e.dimensions.x;
    const double y = std::sin(theta) * e.dimensions.y;
    const Ecef turned = enuToEcefDelta(Enu{c * x - s * y, s * x + c * y, 0.0}, e.lon, e.lat);
    const LonLatHeight llh = ecefToLonLatHeight(Ecef{center.x + turned.x, center.y + turned.y, center.z + turned.z});
    const std::string err = pushFootprint(e, llh.lonDeg, llh.latDeg, e.heightM, prevLon, any);
    if (!err.empty()) return err;
  }
  if (std::fabs(e.positions[0] - e.positions[e.positions.size() - 3]) > 180.0) return "antimeridian-unsupported";
  e.ringCounts = {static_cast<std::uint32_t>(segments)};
  return {};
}

inline std::string sealExtrusion(geocloud::Entity& e) {
  if (!e.hasExtrusion) return {};
  if (!std::isfinite(e.extrudedHeight) || std::fabs(e.extrudedHeight) > 1.0e7) return "invalid-extrusion";
  const size_t count = e.positions.size() / 3;
  if (count < 3) return "invalid-extrusion";
  if (e.heightMode == geocloud::HeightMode::ClampToTerrain) {
    if (!(e.extrudedHeight > 0.0)) return "invalid-extrusion";
    return {};
  }
  e.topHeights.clear();
  for (size_t i = 0; i < count; ++i) {
    const double base = e.heightMode == geocloud::HeightMode::Absolute ? e.positions[i * 3 + 2] : e.positions[i * 3 + 2];
    if (!(e.extrudedHeight > base)) return "invalid-extrusion";
    if (e.heightMode == geocloud::HeightMode::Absolute) e.topHeights.push_back(e.extrudedHeight);
  }
  return {};
}

inline bool readDimensions(const nlohmann::json& value, geocloud::Vec3d& out, std::string& err, const char* code) {
  if (value.is_object()) {
    out.x = value.value("x", 0.0);
    out.y = value.value("y", 0.0);
    out.z = value.value("z", 0.0);
  } else {
    err = code;
    return false;
  }
  if (!finiteRange(out.x, 0.0, 1.0e7) || !finiteRange(out.y, 0.0, 1.0e7) || !finiteRange(out.z, 0.0, 1.0e7)) {
    err = code;
    return false;
  }
  return true;
}

inline double volumeRadiusM(const geocloud::Entity& e) {
  const double sx = std::fabs(e.scale.x) > 0 ? e.scale.x : 1.0;
  const double sy = std::fabs(e.scale.y) > 0 ? e.scale.y : 1.0;
  const double sz = std::fabs(e.scale.z) > 0 ? e.scale.z : 1.0;
  if (e.kind == geocloud::EntityKind::Box) {
    const double x = e.dimensions.x * sx;
    const double y = e.dimensions.y * sy;
    const double z = e.dimensions.z * sz;
    return 0.5 * std::sqrt(x * x + y * y + z * z);
  }
  if (e.kind == geocloud::EntityKind::Cylinder) {
    const double length = e.dimensions.x * sz;
    const double radius = std::max(e.dimensions.y, e.dimensions.z) * std::max(sx, sy);
    return 0.5 * std::sqrt(length * length + 4.0 * radius * radius);
  }
  if (e.kind == geocloud::EntityKind::Ellipsoid) {
    return std::max(e.dimensions.x * sx, std::max(e.dimensions.y * sy, e.dimensions.z * sz));
  }
  return 0.0;
}

} // namespace geo
