#pragma once
#include "geo_pick.h"
#include <cmath>
#include <nlohmann/json.hpp>
#include <string>

namespace geo {

using Json = nlohmann::json;

// 客户端 -> 服务端 geo-camera（结构化；与旧版 dx/dy 轨道通道分离）。
// {"type":"geo-camera","operation":"flyTo","lon":112.94,"lat":28.23,"heightM":0,"rangeM":1200}
// {"type":"geo-camera","operation":"orbit","dYaw":0.01,"dPitch":0}
// {"type":"geo-camera","operation":"zoom","factor":0.9}
// {"type":"geo-camera","operation":"pan","eastM":10,"northM":-5}
// {"type":"geo-camera","operation":"lookAt","lon":...,"lat":...,"heightM":0}

inline bool applyGeoCameraJson(const Json& j, GeoCameraController& cam, std::string& err){
  if (j.value("type", "") != "geo-camera") { err = "not-geo-camera"; return false; }
  const auto op = j.value("operation", "");
  try {
    if (op == "flyTo" || op == "setView" || op == "lookAt") {
      LonLatHeight t;
      t.lonDeg = j.at("lon").get<double>();
      t.latDeg = j.at("lat").get<double>();
      t.h = j.value("heightM", 0.0);
      if (j.contains("heading") && j["heading"].is_number()) {
        cam.yawRad = 1.5707963267948966 - j["heading"].get<double>();
      }
      if (j.contains("pitch") && j["pitch"].is_number()) {
        cam.pitchRad = std::clamp(-j["pitch"].get<double>(), cam.minPitch, cam.maxPitch);
      }
      if (op == "flyTo" || op == "setView" || j.contains("rangeM")) {
        cam.flyTo(t, j.value("rangeM", cam.rangeM));
      } else {
        cam.lookAt(t);
      }
      return true;
    }
    if (op == "orbit") {
      cam.orbit(j.value("dYaw", 0.0), j.value("dPitch", 0.0));
      return true;
    }
    if (op == "zoom") {
      cam.zoom(j.value("factor", 1.0));
      return true;
    }
    if (op == "pan") {
      cam.panEnu(j.value("eastM", 0.0), j.value("northM", 0.0));
      return true;
    }
    err = "unknown-operation";
    return false;
  } catch (const std::exception& e) {
    err = e.what();
    return false;
  }
}

// {"type":"geo-pick","presentedFrameId":123,"normalizedScreenX":0.5,"normalizedScreenY":0.5}
inline bool parseGeoPickJson(const Json& j,
                             std::uint64_t& presentedFrameId,
                             double& nx, double& ny,
                             std::string& err){
  if (j.value("type", "") != "geo-pick") { err = "not-geo-pick"; return false; }
  try {
    presentedFrameId = j.at("presentedFrameId").get<std::uint64_t>();
    nx = j.at("normalizedScreenX").get<double>();
    ny = j.at("normalizedScreenY").get<double>();
    if (!std::isfinite(nx) || !std::isfinite(ny)) { err = "non-finite-screen"; return false; }
    return true;
  } catch (const std::exception& e) {
    err = e.what();
    return false;
  }
}

inline Json geoPickResultToJson(const GeoPickResult& r){
  Json out;
  out["type"] = "geo-pick-result";
  out["presentedFrameId"] = r.presentedFrameId;
  out["ok"] = r.ok;
  if (!r.ok) {
    out["error"] = r.error;
    return out;
  }
  out["lon"] = r.llh.lonDeg;
  out["lat"] = r.llh.latDeg;
  out["heightM"] = r.llh.h;
  out["kind"] = (r.kind == PickHitKind::Tileset) ? "tileset"
              : (r.kind == PickHitKind::Dem) ? "dem"
              : (r.kind == PickHitKind::Ellipsoid) ? "ellipsoid" : "none";
  out["ecef"] = Json::array({r.ecef.x, r.ecef.y, r.ecef.z});
  return out;
}

} // namespace geo
