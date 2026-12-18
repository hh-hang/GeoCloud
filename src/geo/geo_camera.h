#pragma once
#include "camera_relative_origin.h"
#include "geo_transform.h"
#include <algorithm>
#include <cmath>
#include <cstdint>

namespace geo {

// 椭球感知轨道相机（目标 lon/lat/h + range/yaw/pitch）。
// Pitch = 地平仰角（弧度），与 SceneRenderer::elevation 一致。
struct GeoCameraController {
  LonLatHeight target{};
  double rangeM = 1500;
  double yawRad = 0.7;
  double pitchRad = 0.45;
  double minRangeM = 5.0;
  double maxRangeM = 2.0e7;
  double minPitch = -1.4;
  double maxPitch = 1.4;

  void lookAt(const LonLatHeight& t){ target = t; }

  void flyTo(const LonLatHeight& t, double range){
    target = t;
    rangeM = std::clamp(range, minRangeM, maxRangeM);
  }

  void orbit(double dYaw, double dPitch){
    yawRad = std::remainder(yawRad + dYaw, 6.283185307179586);
    pitchRad = std::clamp(pitchRad + dPitch, minPitch, maxPitch);
  }

  void zoom(double factor){
    if (!(factor > 0) || !std::isfinite(factor)) return;
    rangeM = std::clamp(rangeM * factor, minRangeM, maxRangeM);
  }

  // 在当前目标经纬处用本地 ENU 米平移目标。
  void panEnu(double eastM, double northM){
    const Ecef c = lonLatHeightToEcef(target);
    const Ecef d = enuToEcefDelta({eastM, northM, 0.0}, target.lonDeg, target.latDeg);
    target = ecefToLonLatHeight({c.x + d.x, c.y + d.y, c.z + d.z});
  }

  Ecef centerEcef(const Ellipsoid& ell = kWgs84) const {
    return lonLatHeightToEcef(target, ell);
  }

  // ECEF 眼点：由轨道 yaw/pitch/range 得 ENU 偏移 (e,n,u)。
  Ecef eyeEcef(const Ellipsoid& ell = kWgs84) const {
    const double cp = std::cos(pitchRad), sp = std::sin(pitchRad);
    const double cy = std::cos(yawRad), sy = std::sin(yawRad);
    // 匹配 SceneRenderer XY 轨道 Z-up，映射到 ENU (E=X', N=Y', U=Z')。
    const Enu off{ rangeM * cp * cy, rangeM * cp * sy, rangeM * sp };
    const Ecef c = centerEcef(ell);
    const Ecef d = enuToEcefDelta(off, target.lonDeg, target.latDeg);
    return { c.x + d.x, c.y + d.y, c.z + d.z };
  }

  Ecef upEcef() const {
    return enuToEcefDelta({0, 0, 1}, target.lonDeg, target.latDeg);
  }

  // VSG LookAt 用相机相对 eye/center（float 安全）。
  void toRelativeLookAt(const CameraRelativeOrigin& origin,
                        double& eyeX, double& eyeY, double& eyeZ,
                        double& cenX, double& cenY, double& cenZ,
                        const Ellipsoid& ell = kWgs84) const {
    const Vec3f e = toCameraRelativeFloat(eyeEcef(ell), origin);
    const Vec3f c = toCameraRelativeFloat(centerEcef(ell), origin);
    eyeX = e.x; eyeY = e.y; eyeZ = e.z;
    cenX = c.x; cenY = c.y; cenZ = c.z;
  }
};

struct GeoCameraSnapshot {
  std::uint64_t presentedFrameId = 0;
  LonLatHeight target{};
  double rangeM = 0;
  double yawRad = 0;
  double pitchRad = 0;
  int widthPx = 1280;
  int heightPx = 720;
  double vfovDeg = 45;
  Ecef eyeEcef{};
  Ecef centerEcef{};
  Ecef upEcef{};
};

inline GeoCameraSnapshot makeSnapshot(const GeoCameraController& cam,
                                      std::uint64_t presentedFrameId,
                                      int widthPx = 1280,
                                      int heightPx = 720,
                                      double vfovDeg = 45,
                                      const Ellipsoid& ell = kWgs84){
  GeoCameraSnapshot s;
  s.presentedFrameId = presentedFrameId;
  s.target = cam.target;
  s.rangeM = cam.rangeM;
  s.yawRad = cam.yawRad;
  s.pitchRad = cam.pitchRad;
  s.widthPx = widthPx;
  s.heightPx = heightPx;
  s.vfovDeg = vfovDeg;
  s.eyeEcef = cam.eyeEcef(ell);
  s.centerEcef = cam.centerEcef(ell);
  s.upEcef = cam.upEcef();
  return s;
}

} // namespace geo
