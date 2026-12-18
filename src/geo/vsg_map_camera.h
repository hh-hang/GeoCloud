#pragma once

#include "geo_camera.h"

#include <nlohmann/json_fwd.hpp>
#include <vsg/nodes/Node.h>
#include <vsg/ui/UIEvent.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace terrain {
class TerrainEngine;
}

namespace geo {

// 可选在线地形/3D Tiles 表面查询（与 CesiumGlobe 解耦）。
struct GlobeSurfaceQuery {
  std::function<std::optional<Ecef>(const Ecef& origin, const Ecef& dir)> raycast;
  std::function<std::optional<double>(double lonDeg, double latDeg)> sampleHeight;
};

// CesiumJS 风格 ECEF 三维地球相机控制器，负责屏幕空间交互解算、惯性阻尼与防钻地。
class VsgMapCamera {
public:
  VsgMapCamera();
  ~VsgMapCamera();

  void bindScene(vsg::ref_ptr<vsg::Node> scene, const CameraRelativeOrigin& origin);
  void setTerrain(const terrain::TerrainEngine* terrain);
  void setSurfaceQuery(GlobeSurfaceQuery query);
  void resize(int width, int height, double vfovDeg);
  void setOverview(double lon, double lat, double rangeM);
  void resetToOverview();
  void place(double lon, double lat, double rangeM, double yawRad, double pitchRad);
  void placePose(double lon, double lat, double heightM, double rangeM,
                 double azimuthRad, double pitchRad, double durationSec = 0.0,
                 vsg::time_point now = vsg::clock::now(),
                 std::int64_t flightRequestId = 0);
  bool apply(const nlohmann::json& command, std::string& error, vsg::time_point now = vsg::clock::now());
  bool tick(vsg::time_point now = vsg::clock::now());
  GeoCameraSnapshot snapshot(std::uint64_t frameId) const;

  struct FlightNotice {
    std::int64_t requestId = 0;
    bool cancelled = false;
  };
  std::vector<FlightNotice> consumeFlightNotices();

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

} // namespace geo
