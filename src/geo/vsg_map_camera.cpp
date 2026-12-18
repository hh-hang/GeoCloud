#include "vsg_map_camera.h"
#include "geo_pick.h"
#include "../terrain/terrain_engine.h"

#include <nlohmann/json.hpp>
#include <vsg/maths/common.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>

namespace geo {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kHalfPi = 0.5 * kPi;

// 对齐 CesiumJS ScreenSpaceCameraController 内部常量
constexpr double kInertiaMaxClickTimeThreshold = 0.4;
constexpr double kMaximumRotateRate = 1.77;
constexpr double kMinimumRotateRate = 1.0 / 5000.0;
constexpr double kMinimumZoomRate = 20.0;
constexpr double kMaximumZoomRate = 5906376272000.0;
constexpr double kMinimumPickingTerrainDistanceWithInertia = 4000.0;

struct Vec2d {
  double x = 0.0;
  double y = 0.0;
};

struct Hpr {
  double heading = 0.0;
  double pitch = 0.0;
  double roll = 0.0;
};

struct LocalFrame {
  Ecef origin{};
  Ecef xAxis{1.0, 0.0, 0.0};
  Ecef yAxis{0.0, 1.0, 0.0};
  Ecef zAxis{0.0, 0.0, 1.0};
};

Ecef addEcef(const Ecef& a, const Ecef& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
Ecef subEcef(const Ecef& a, const Ecef& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
Ecef scaleEcef(const Ecef& v, double s) { return {v.x * s, v.y * s, v.z * s}; }
double lenSqEcef(const Ecef& v) { return v.x * v.x + v.y * v.y + v.z * v.z; }
double lenEcef(const Ecef& v) { return std::sqrt(lenSqEcef(v)); }

double zeroToTwoPi(double angle) {
  double mod = std::fmod(angle, kTwoPi);
  if (mod < 0.0) mod += kTwoPi;
  return mod;
}

double acosClamped(double v) {
  return std::acos(std::clamp(v, -1.0, 1.0));
}

bool equalsEpsilon(double a, double b, double eps) {
  return std::abs(a - b) <= eps;
}

bool equalsEpsilonVec(const Ecef& a, const Ecef& b, double eps) {
  return std::abs(a.x - b.x) <= eps &&
         std::abs(a.y - b.y) <= eps &&
         std::abs(a.z - b.z) <= eps;
}

Ecef geodeticNormal(const Ecef& p, const Ellipsoid& ell = kWgs84) {
  const double a2 = ell.a * ell.a;
  const double b = ell.b();
  const double b2 = b * b;
  return normalizeEcef({p.x / a2, p.y / a2, p.z / b2});
}

Ecef rotateAxisAngle(const Ecef& v, const Ecef& unitAxis, double angleRad) {
  if (std::abs(angleRad) < 1e-14) return v;
  const double c = std::cos(angleRad);
  const double s = std::sin(angleRad);
  const double d = dotEcef(unitAxis, v);
  const Ecef cr = crossEcef(unitAxis, v);
  return {
    v.x * c + cr.x * s + unitAxis.x * d * (1.0 - c),
    v.y * c + cr.y * s + unitAxis.y * d * (1.0 - c),
    v.z * c + cr.z * s + unitAxis.z * d * (1.0 - c),
  };
}

// 对齐 CesiumJS Transforms.eastNorthUpToFixedFrame
LocalFrame eastNorthUpFrame(const Ecef& origin, const Ellipsoid& ell = kWgs84) {
  LocalFrame frame;
  frame.origin = origin;
  frame.zAxis = geodeticNormal(origin, ell);
  Ecef east = crossEcef({0.0, 0.0, 1.0}, frame.zAxis);
  if (lenEcef(east) < 1e-10) {
    east = {0.0, 1.0, 0.0};
  } else {
    east = normalizeEcef(east);
  }
  frame.xAxis = east;
  frame.yAxis = normalizeEcef(crossEcef(frame.zAxis, frame.xAxis));
  return frame;
}

Ecef worldToLocalPoint(const LocalFrame& f, const Ecef& p) {
  const Ecef d = subEcef(p, f.origin);
  return {dotEcef(d, f.xAxis), dotEcef(d, f.yAxis), dotEcef(d, f.zAxis)};
}

Ecef worldToLocalVector(const LocalFrame& f, const Ecef& v) {
  return {dotEcef(v, f.xAxis), dotEcef(v, f.yAxis), dotEcef(v, f.zAxis)};
}

Ecef localToWorldPoint(const LocalFrame& f, const Ecef& p) {
  return {
    f.origin.x + f.xAxis.x * p.x + f.yAxis.x * p.y + f.zAxis.x * p.z,
    f.origin.y + f.xAxis.y * p.x + f.yAxis.y * p.y + f.zAxis.y * p.z,
    f.origin.z + f.xAxis.z * p.x + f.yAxis.z * p.y + f.zAxis.z * p.z,
  };
}

Ecef localToWorldVector(const LocalFrame& f, const Ecef& v) {
  return {
    f.xAxis.x * v.x + f.yAxis.x * v.y + f.zAxis.x * v.z,
    f.xAxis.y * v.x + f.yAxis.y * v.y + f.zAxis.y * v.z,
    f.xAxis.z * v.x + f.yAxis.z * v.y + f.zAxis.z * v.z,
  };
}

// 对齐 CesiumJS ScreenSpaceCameraController.decay(time, coefficient)
double cesiumDecay(double timeSec, double coefficient) {
  if (timeSec < 0.0) return 0.0;
  const double tau = (1.0 - coefficient) * 25.0;
  return std::exp(-tau * timeSec);
}

std::optional<double> intersectSphereT(const PickRay& ray, double radius) {
  const double b = dotEcef(ray.origin, ray.dir);
  const double c = dotEcef(ray.origin, ray.origin) - radius * radius;
  const double disc = b * b - c;
  if (disc < 0.0) return std::nullopt;
  const double s = std::sqrt(disc);
  const double t0 = -b - s;
  const double t1 = -b + s;
  if (t0 > 1e-3) return t0;
  if (t1 > 1e-3) return t1;
  return std::nullopt;
}

double number(const nlohmann::json& command, const char* key, double fallback) {
  if (!command.contains(key) || command[key].is_null()) return fallback;
  const auto value = command.at(key).get<double>();
  if (!std::isfinite(value)) throw std::invalid_argument(key);
  return value;
}

} // namespace

struct VsgMapCamera::Impl {
  int width = 1280;
  int height = 720;
  double vfovDeg = 45.0;

  // 相机 ECEF 正交基与位置。
  Ecef eye{kWgs84.a + 1.6e7, 0.0, 0.0};
  Ecef forward{-1.0, 0.0, 0.0};
  Ecef up{0.0, 0.0, 1.0};
  double fallbackRangeM = 1.6e7;

  // 概览复位与 flight 目标。
  LonLatHeight overviewTarget{};
  double overviewRangeM = 1.6e7;
  double lastAzimuth = -0.5 * kPi - 0.7;
  double lastPitch = -1.25;

  // CesiumJS ScreenSpaceCameraController 对齐参数。
  struct Config {
    bool enableInputs = true;
    bool enableCollisionDetection = true;
    double inertiaSpin = 0.9;
    double inertiaZoom = 0.8;
    double minimumZoomDistance = 1.0;
    double maximumZoomDistance = std::numeric_limits<double>::infinity();
    double minimumPickingTerrainHeight = 150000.0;
    double minimumCollisionTerrainHeight = 15000.0;
    double minimumTrackBallHeight = 7500000.0;
    double maximumMovementRatio = 0.1;
    double zoomFactor = 5.0;
  } config;

  const terrain::TerrainEngine* terrain = nullptr;
  GlobeSurfaceQuery surfaceQuery;

  // 当前活动手势状态。
  enum class DragMode { None, Rotate, Zoom, Tilt, Look, Pinch };
  DragMode dragMode = DragMode::None;
  Vec2d dragStartPx{};
  Vec2d lastPx{};
  Vec2d lastMoveStartPx{};
  Vec2d lastMoveEndPx{};
  vsg::time_point pressTime{};
  vsg::time_point lastMoveTime{};
  bool hasMoveSample = false;

  // 对齐 CesiumJS spin3D 状态。
  bool spinInitialized = false;
  bool spinLooking = false;
  bool spinRotating = false;
  bool spinStrafing = false;
  double panSphereR = kWgs84.a;
  Ecef rotateStartPosition{};
  Ecef strafeStartPosition{};

  // 对齐 CesiumJS zoom3D / handleZoom 状态。
  bool zoomStateValid = false;
  Vec2d zoomMouseStart{-1.0, -1.0};
  Ecef zoomWorldPosition{};
  bool useZoomWorldPosition = false;
  bool zoomingOnVector = false;
  bool rotatingZoom = false;
  double preIntersectionDistance = 0.0;

  // 对齐 CesiumJS tilt3D 状态。
  bool tiltOnEllipsoid = false;
  bool tiltLooking = false;
  bool tiltCenterValid = false;
  Vec2d tiltCenterMousePosition{-1.0, -1.0};
  Ecef tiltCenter{};

  // 对齐 CesiumJS maintainInertia 的三路惯性通道（Spin / Zoom / Tilt）
  struct InertiaState {
    bool active = false;
    Vec2d startPx{};
    Vec2d lastStartPx{};
    Vec2d motionPx{}; // 0.5 * (end - start)
    vsg::time_point releaseTime{};
  };
  InertiaState spinInertia;
  InertiaState zoomInertia;
  InertiaState tiltInertia;

  vsg::time_point lastTickTime{};
  bool hasLastTick = false;

  struct FlightState {
    bool active = false;
    vsg::time_point startTime{};
    double durationSec = 0.0;
    double startLon = 0.0, startLat = 0.0, startH = 0.0, startRange = 0.0;
    double startAzim = 0.0, startPitch = 0.0;
    double endLon = 0.0, endLat = 0.0, endH = 0.0, endRange = 0.0;
    double endAzim = 0.0, endPitch = 0.0;
    std::int64_t requestId = 0;
  } flight;
  std::vector<VsgMapCamera::FlightNotice> flightNotices;

  void endFlight(bool completed) {
    if (flight.requestId != 0) {
      flightNotices.push_back(VsgMapCamera::FlightNotice{flight.requestId, !completed});
      flight.requestId = 0;
    }
    flight.active = false;
  }

  void orthonormalize() {
    forward = normalizeEcef(forward);
    Ecef right = crossEcef(forward, up);
    if (lenEcef(right) < 1e-10) {
      Ecef ref = std::abs(forward.z) < 0.9 ? Ecef{0.0, 0.0, 1.0} : Ecef{1.0, 0.0, 0.0};
      right = crossEcef(forward, ref);
    }
    right = normalizeEcef(right);
    up = normalizeEcef(crossEcef(right, forward));
  }

  Ecef rightVector() const {
    return normalizeEcef(crossEcef(forward, up));
  }

  double groundHeightAt(double lonDeg, double latDeg) const {
    double best = 0.0;
    bool hasValue = false;
    if (surfaceQuery.sampleHeight) {
      if (auto h = surfaceQuery.sampleHeight(lonDeg, latDeg); h && std::isfinite(*h)) {
        best = *h;
        hasValue = true;
      }
    }
    if (terrain && terrain->providerCount() > 0) {
      const auto res = terrain->sampleHeight(lonDeg, latDeg);
      if (res.status == terrain::HeightStatus::Ok && std::isfinite(res.heightM)) {
        best = hasValue ? std::max(best, res.heightM) : res.heightM;
        hasValue = true;
      }
    }
    return hasValue ? best : 0.0;
  }

  bool clampCollision() {
    if (!config.enableCollisionDetection) return false;
    auto llh = ecefToLonLatHeight(eye);
    if (llh.h >= config.minimumCollisionTerrainHeight) return false;
    const double groundH = groundHeightAt(llh.lonDeg, llh.latDeg);
    const double minEyeH = groundH + std::max(0.5, config.minimumZoomDistance);
    if (llh.h < minEyeH) {
      llh.h = minEyeH;
      eye = lonLatHeightToEcef(llh);
      return true;
    }
    return false;
  }

  GeoCameraSnapshot buildSnapshot(std::uint64_t frameId) const {
    GeoCameraSnapshot frame;
    frame.presentedFrameId = frameId;
    frame.widthPx = width;
    frame.heightPx = height;
    frame.vfovDeg = vfovDeg;
    frame.eyeEcef = eye;
    frame.upEcef = up;

    const PickRay centerRay{eye, forward};
    const auto tHit = intersectEllipsoidT(centerRay, kWgs84);
    if (tHit && *tHit > 0.0) {
      frame.rangeM = *tHit;
      frame.centerEcef = addEcef(eye, scaleEcef(forward, *tHit));
    } else {
      const double alt = std::max(1.0, ecefToLonLatHeight(eye).h);
      frame.rangeM = std::max(alt, fallbackRangeM);
      frame.centerEcef = addEcef(eye, scaleEcef(forward, frame.rangeM));
    }
    frame.target = ecefToLonLatHeight(frame.centerEcef);
    return frame;
  }

  PickRay pixelToWorldRay(const Vec2d& px) const {
    const double w = std::max(1.0, double(width));
    const double h = std::max(1.0, double(height));
    const double ndcX = (px.x / w) * 2.0 - 1.0;
    const double ndcY = 1.0 - (px.y / h) * 2.0;
    const double aspect = w / h;
    const double tanHalf = std::tan(degToRad(vfovDeg) * 0.5);
    const double cx = ndcX * aspect * tanHalf;
    const double cy = ndcY * tanHalf;
    const Ecef r = rightVector();
    const Ecef u = crossEcef(r, forward);
    const Ecef dir = normalizeEcef({
      r.x * cx + u.x * cy + forward.x,
      r.y * cx + u.y * cy + forward.y,
      r.z * cx + u.z * cy + forward.z,
    });
    return {eye, dir};
  }

  // 对齐 CesiumJS SceneTransforms.worldToWindowCoordinates
  std::optional<Vec2d> worldToPixel(const Ecef& worldPt) const {
    const Ecef rel = subEcef(worldPt, eye);
    const double zFwd = dotEcef(rel, forward);
    if (zFwd <= 1e-6) return std::nullopt;
    const Ecef r = rightVector();
    const Ecef u = crossEcef(r, forward);
    const double xCam = dotEcef(rel, r);
    const double yCam = dotEcef(rel, u);
    const double w = std::max(1.0, double(width));
    const double h = std::max(1.0, double(height));
    const double aspect = w / h;
    const double tanHalf = std::tan(degToRad(vfovDeg) * 0.5);
    const double ndcX = xCam / (zFwd * aspect * tanHalf);
    const double ndcY = yCam / (zFwd * tanHalf);
    if (!std::isfinite(ndcX) || !std::isfinite(ndcY)) return std::nullopt;
    return Vec2d{(ndcX * 0.5 + 0.5) * w, (0.5 - ndcY * 0.5) * h};
  }

  std::optional<Ecef> pickEllipsoidPx(const Vec2d& px, const Ellipsoid& ell = kWgs84) const {
    const PickRay ray = pixelToWorldRay(px);
    const auto tHit = intersectEllipsoidT(ray, ell);
    if (!tHit) return std::nullopt;
    return addEcef(ray.origin, scaleEcef(ray.dir, *tHit));
  }

  std::optional<Ecef> pickSpherePx(const Vec2d& px, double radius) const {
    const PickRay ray = pixelToWorldRay(px);
    const auto tHit = intersectSphereT(ray, radius);
    if (!tHit) return std::nullopt;
    return addEcef(ray.origin, scaleEcef(ray.dir, *tHit));
  }

  // 对齐 CesiumJS pickPosition：高于 minimumPickingTerrainHeight 直接走解析椭球，低空才拾取地形/3D Tiles。
  std::optional<Ecef> pickPositionPx(const Vec2d& px, bool allowTerrain) const {
    const PickRay ray = pixelToWorldRay(px);
    if (allowTerrain && surfaceQuery.raycast) {
      if (auto hit = surfaceQuery.raycast(ray.origin, ray.dir)) {
        return hit;
      }
    }
    const auto tHit = intersectEllipsoidT(ray, kWgs84);
    if (!tHit) return std::nullopt;
    Ecef pt = addEcef(ray.origin, scaleEcef(ray.dir, *tHit));
    if (allowTerrain && terrain && terrain->providerCount() > 0) {
      auto llh = ecefToLonLatHeight(pt);
      llh.h = groundHeightAt(llh.lonDeg, llh.latDeg);
      pt = lonLatHeightToEcef(llh);
    }
    return pt;
  }

  // 对齐 CesiumJS Camera.heading / pitch / roll（在相机当前位置的 ENU 局部坐标系下计算）
  Hpr getCameraHpr() const {
    const LocalFrame enu = eastNorthUpFrame(eye);
    const Ecef dirL = normalizeEcef(worldToLocalVector(enu, forward));
    const Ecef upL = normalizeEcef(worldToLocalVector(enu, up));
    const Ecef rightL = normalizeEcef(crossEcef(dirL, upL));

    double heading = 0.0;
    if (!equalsEpsilon(std::abs(dirL.z), 1.0, 1e-3)) {
      heading = std::atan2(dirL.y, dirL.x) - kHalfPi;
    } else {
      heading = std::atan2(upL.y, upL.x) - kHalfPi;
    }
    heading = kTwoPi - zeroToTwoPi(heading);
    const double pitch = kHalfPi - acosClamped(dirL.z);
    double roll = 0.0;
    if (!equalsEpsilon(std::abs(dirL.z), 1.0, 1e-3)) {
      roll = std::atan2(-rightL.z, upL.z);
      roll = zeroToTwoPi(roll + kTwoPi);
    }
    return {heading, pitch, roll};
  }

  // 对齐 CesiumJS Camera.setView3D({ orientation: { heading, pitch, roll } })
  // Quaternion.fromHeadingPitchRoll = R_z(-h) * R_y(-p) * R_x(+r)，其中 h = heading - pi/2
  void setCameraOrientationHpr(const Hpr& hpr) {
    const LocalFrame enu = eastNorthUpFrame(eye);
    const double h = hpr.heading - kHalfPi;
    const double p = hpr.pitch;
    const double r = hpr.roll;

    auto applyHprLocal = [&](Ecef v) {
      v = rotateAxisAngle(v, {1.0, 0.0, 0.0}, r);
      v = rotateAxisAngle(v, {0.0, 1.0, 0.0}, -p);
      v = rotateAxisAngle(v, {0.0, 0.0, 1.0}, -h);
      return v;
    };

    const Ecef dirLocal = applyHprLocal({1.0, 0.0, 0.0});
    const Ecef upLocal = applyHprLocal({0.0, 0.0, 1.0});
    forward = normalizeEcef(localToWorldVector(enu, dirLocal));
    up = normalizeEcef(localToWorldVector(enu, upLocal));
    orthonormalize();
  }

  // 对齐 CesiumJS Camera.prototype.rotate(axis, angle)：绕 axis 旋转 -angle
  void cameraRotate(const Ecef& axis, double angle) {
    const double aLen = lenEcef(axis);
    if (aLen < 1e-12 || std::abs(angle) < 1e-14) return;
    const Ecef unitAxis = scaleEcef(axis, 1.0 / aLen);
    eye = rotateAxisAngle(eye, unitAxis, -angle);
    forward = rotateAxisAngle(forward, unitAxis, -angle);
    up = rotateAxisAngle(up, unitAxis, -angle);
    orthonormalize();
  }

  // 对齐 CesiumJS Camera.prototype.look(axis, angle)：定点绕 axis 旋转 -angle
  void cameraLook(const Ecef& axis, double angle) {
    const double aLen = lenEcef(axis);
    if (aLen < 1e-12 || std::abs(angle) < 1e-14) return;
    const Ecef unitAxis = scaleEcef(axis, 1.0 / aLen);
    forward = rotateAxisAngle(forward, unitAxis, -angle);
    up = rotateAxisAngle(up, unitAxis, -angle);
    orthonormalize();
  }

  // 对齐 CesiumJS Camera.rotateHorizontal / rotateRight
  void cameraRotateRight(double angle, const std::optional<Ecef>& constrainedAxis) {
    const double turn = -angle;
    if (constrainedAxis) {
      cameraRotate(*constrainedAxis, turn);
    } else {
      cameraRotate(up, turn);
    }
  }

  // 对齐 CesiumJS Camera.rotateVertical / rotateUp
  void cameraRotateUp(double angle, const std::optional<Ecef>& constrainedAxis) {
    double turn = -angle;
    if (constrainedAxis && !equalsEpsilonVec(eye, {0.0, 0.0, 0.0}, 1e-2)) {
      const Ecef p = normalizeEcef(eye);
      const Ecef axis = normalizeEcef(*constrainedAxis);
      const Ecef negAxis = scaleEcef(axis, -1.0);
      const bool northParallel = equalsEpsilonVec(p, axis, 1e-2);
      const bool southParallel = equalsEpsilonVec(p, negAxis, 1e-2);
      if (!northParallel && !southParallel) {
        double dot = dotEcef(p, axis);
        double angleToAxis = acosClamped(dot);
        if (turn > 0.0 && turn > angleToAxis) {
          turn = angleToAxis - 1e-4;
        }
        dot = dotEcef(p, negAxis);
        angleToAxis = acosClamped(dot);
        if (turn < 0.0 && -turn > angleToAxis) {
          turn = -angleToAxis + 1e-4;
        }
        const Ecef tangent = crossEcef(axis, p);
        cameraRotate(tangent, turn);
      } else if ((northParallel && turn < 0.0) || (southParallel && turn > 0.0)) {
        cameraRotate(rightVector(), turn);
      }
    } else {
      cameraRotate(rightVector(), turn);
    }
  }

  // 在局部参考系内执行旋转（等价于 CesiumJS camera._setTransform(frame) -> rotate3D -> restore）
  void rotateInLocalFrame(const LocalFrame& frame, const Vec2d& startPx, const Vec2d& endPx,
                          bool useConstrainedZ, bool rotateOnlyVertical, bool rotateOnlyHorizontal) {
    Ecef localPos = worldToLocalPoint(frame, eye);
    Ecef localFwd = normalizeEcef(worldToLocalVector(frame, forward));
    Ecef localUp = normalizeEcef(worldToLocalVector(frame, up));
    auto localRight = [&]() { return normalizeEcef(crossEcef(localFwd, localUp)); };

    auto rotLocal = [&](const Ecef& axis, double angle) {
      const double aLen = lenEcef(axis);
      if (aLen < 1e-12 || std::abs(angle) < 1e-14) return;
      const Ecef uAxis = scaleEcef(axis, 1.0 / aLen);
      localPos = rotateAxisAngle(localPos, uAxis, -angle);
      localFwd = rotateAxisAngle(localFwd, uAxis, -angle);
      localUp = rotateAxisAngle(localUp, uAxis, -angle);
      localFwd = normalizeEcef(localFwd);
      const Ecef r = normalizeEcef(crossEcef(localFwd, localUp));
      localUp = normalizeEcef(crossEcef(r, localFwd));
    };

    const double rho = lenEcef(localPos);
    const double rotateRate = std::clamp(rho - 1.0, kMinimumRotateRate, kMaximumRotateRate);
    const double w = std::max(1.0, double(width));
    const double h = std::max(1.0, double(height));
    const double phiWindowRatio = std::clamp((startPx.x - endPx.x) / w, -config.maximumMovementRatio, config.maximumMovementRatio);
    const double thetaWindowRatio = std::clamp((startPx.y - endPx.y) / h, -config.maximumMovementRatio, config.maximumMovementRatio);

    const double deltaPhi = rotateRate * phiWindowRatio * kTwoPi;
    double deltaTheta = rotateRate * thetaWindowRatio * kPi;

    // 防止俯仰翻转穿透局部地平面（elevation 限制在 [0.02, pi/2 - 0.001]）
    if (!rotateOnlyHorizontal && rho > 1e-3) {
      const Ecef p = scaleEcef(localPos, 1.0 / rho);
      const double polar = acosClamped(p.z); // 0 = 天顶, pi/2 = 地平线
      const double maxPolar = kHalfPi - 0.02;
      const double nextPolar = polar + deltaTheta;
      if (nextPolar > maxPolar && deltaTheta > 0.0) {
        deltaTheta = std::max(0.0, maxPolar - polar);
      }
    }

    if (!rotateOnlyVertical) {
      if (useConstrainedZ) {
        rotLocal({0.0, 0.0, 1.0}, -deltaPhi);
      } else {
        rotLocal(localUp, -deltaPhi);
      }
    }
    if (!rotateOnlyHorizontal) {
      double turn = -deltaTheta;
      if (useConstrainedZ && !equalsEpsilonVec(localPos, {0.0, 0.0, 0.0}, 1e-2)) {
        const Ecef p = normalizeEcef(localPos);
        const Ecef axis{0.0, 0.0, 1.0};
        const Ecef negAxis{0.0, 0.0, -1.0};
        const bool northParallel = equalsEpsilonVec(p, axis, 1e-2);
        const bool southParallel = equalsEpsilonVec(p, negAxis, 1e-2);
        if (!northParallel && !southParallel) {
          double angleToAxis = acosClamped(dotEcef(p, axis));
          if (turn > 0.0 && turn > angleToAxis) turn = angleToAxis - 1e-4;
          angleToAxis = acosClamped(dotEcef(p, negAxis));
          if (turn < 0.0 && -turn > angleToAxis) turn = -angleToAxis + 1e-4;
          rotLocal(crossEcef(axis, p), turn);
        } else if ((northParallel && turn < 0.0) || (southParallel && turn > 0.0)) {
          rotLocal(localRight(), turn);
        }
      } else {
        rotLocal(localRight(), turn);
      }
    }

    eye = localToWorldPoint(frame, localPos);
    forward = normalizeEcef(localToWorldVector(frame, localFwd));
    up = normalizeEcef(localToWorldVector(frame, localUp));
    orthonormalize();
  }

  void clearInertia() {
    spinInertia = {};
    zoomInertia = {};
    tiltInertia = {};
  }

  void cancelInput() {
    endFlight(false);
    dragMode = DragMode::None;
    hasMoveSample = false;
    spinInitialized = false;
    spinLooking = false;
    spinRotating = false;
    spinStrafing = false;
    zoomStateValid = false;
    tiltOnEllipsoid = false;
    tiltLooking = false;
    tiltCenterValid = false;
    clearInertia();
  }

  void setPoseFromEnu(double lonDeg, double latDeg, double heightM,
                      double azimuthRad, double pitchRad, double rangeM) {
    const Ecef pivot = lonLatHeightToEcef({lonDeg, latDeg, heightM});
    const double clampedElev = std::clamp(-pitchRad, 0.02, kPi * 0.5 + 0.05);
    const double hx = std::sin(azimuthRad);
    const double hy = std::cos(azimuthRad);
    const double cElev = std::cos(clampedElev);
    const double sElev = std::sin(clampedElev);

    const Enu fwdEnu{hx * cElev, hy * cElev, -sElev};
    const Enu upEnu{hx * sElev, hy * sElev, cElev};
    forward = normalizeEcef(enuToEcefDelta(fwdEnu, lonDeg, latDeg));
    up = normalizeEcef(enuToEcefDelta(upEnu, lonDeg, latDeg));
    eye = subEcef(pivot, scaleEcef(forward, rangeM));
    fallbackRangeM = rangeM;
    orthonormalize();
    clampCollision();
  }

  // 对齐 CesiumJS rotate3D（球面轨道球旋转；默认 constrainedAxis = undefined）
  void rotate3DGlobe(const Vec2d& startPx, const Vec2d& endPx) {
    const double rho = lenEcef(eye);
    const double rotateRate = std::clamp((1.0 / kWgs84.a) * (rho - kWgs84.a),
                                         kMinimumRotateRate, kMaximumRotateRate);
    const double w = std::max(1.0, double(width));
    const double h = std::max(1.0, double(height));
    const double phiWindowRatio = std::clamp((startPx.x - endPx.x) / w, -config.maximumMovementRatio, config.maximumMovementRatio);
    const double thetaWindowRatio = std::clamp((startPx.y - endPx.y) / h, -config.maximumMovementRatio, config.maximumMovementRatio);
    const double deltaPhi = rotateRate * phiWindowRatio * kTwoPi;
    const double deltaTheta = rotateRate * thetaWindowRatio * kPi;
    cameraRotateRight(deltaPhi, std::nullopt);
    cameraRotateUp(deltaTheta, std::nullopt);
  }

  // 对齐 CesiumJS strafe（低空山谷/切线拾取时的屏幕平面平移）
  void strafe3D(const Vec2d& startPx, const Vec2d& endPx, bool isContinue) {
    const PickRay endRay = pixelToWorldRay(endPx);
    if (isContinue) {
      const PickRay startRay = pixelToWorldRay(startPx);
      const double denom0 = dotEcef(startRay.dir, forward);
      if (std::abs(denom0) > 1e-8) {
        const double t0 = dotEcef(subEcef(strafeStartPosition, startRay.origin), forward) / denom0;
        if (t0 > 1e-3) {
          strafeStartPosition = addEcef(startRay.origin, scaleEcef(startRay.dir, t0));
        }
      }
    }
    const double denom = dotEcef(endRay.dir, forward);
    if (std::abs(denom) < 1e-8) return;
    const double t = dotEcef(subEcef(strafeStartPosition, endRay.origin), forward) / denom;
    if (t <= 1e-3) return;
    const Ecef intersection = addEcef(endRay.origin, scaleEcef(endRay.dir, t));
    eye = addEcef(eye, subEcef(strafeStartPosition, intersection));
    clampCollision();
  }

  // 对齐 CesiumJS pan3D（3D 默认 constrainedAxis = undefined：同半径球面求交 + 绕 cross(u0, u1) 精确旋转，光标 1:1 锁定地表）
  void pan3D(const Vec2d& startPx, const Vec2d& endPx) {
    std::optional<Ecef> p0 = pickSpherePx(startPx, panSphereR);
    std::optional<Ecef> p1 = pickSpherePx(endPx, panSphereR);
    if (!p0 || !p1) {
      spinRotating = true;
      rotate3DGlobe(startPx, endPx);
      return;
    }

    const Ecef u0 = normalizeEcef(*p0);
    const Ecef u1 = normalizeEcef(*p1);
    const double dot = dotEcef(u0, u1);
    const Ecef axis = crossEcef(u0, u1);
    if (dot < 1.0 && lenEcef(axis) > 1e-14) {
      const double angle = acosClamped(dot);
      cameraRotate(axis, angle);
      clampCollision();
    }
  }

  // 对齐 CesiumJS look3D（精确像素射线夹角 + 极点防翻转）
  void look3D(const Vec2d& startPx, const Vec2d& endPx, const std::optional<Ecef>& rotationAxis) {
    // 水平偏航
    {
      const PickRay r0 = pixelToWorldRay({startPx.x, 0.0});
      const PickRay r1 = pixelToWorldRay({endPx.x, 0.0});
      double angle = 0.0;
      const double d = dotEcef(r0.dir, r1.dir);
      if (d < 1.0) angle = acosClamped(d);
      if (startPx.x > endPx.x) angle = -angle;
      if (rotationAxis) cameraLook(*rotationAxis, -angle);
      else cameraLook(up, angle);
    }
    // 垂直俯仰
    {
      const PickRay r0 = pixelToWorldRay({0.0, startPx.y});
      const PickRay r1 = pixelToWorldRay({0.0, endPx.y});
      double angle = 0.0;
      const double d = dotEcef(r0.dir, r1.dir);
      if (d < 1.0) angle = acosClamped(d);
      if (startPx.y > endPx.y) angle = -angle;

      if (rotationAxis) {
        const Ecef axis = normalizeEcef(*rotationAxis);
        const Ecef negAxis = scaleEcef(axis, -1.0);
        const bool northParallel = equalsEpsilonVec(forward, axis, 1e-2);
        const bool southParallel = equalsEpsilonVec(forward, negAxis, 1e-2);
        if (!northParallel && !southParallel) {
          double angleToAxis = acosClamped(dotEcef(forward, axis));
          if (angle > 0.0 && angle > angleToAxis) angle = angleToAxis - 1e-4;
          angleToAxis = acosClamped(dotEcef(forward, negAxis));
          if (angle < 0.0 && -angle > angleToAxis) angle = -angleToAxis + 1e-4;
          cameraLook(crossEcef(axis, forward), angle);
        } else if ((northParallel && angle < 0.0) || (southParallel && angle > 0.0)) {
          cameraLook(rightVector(), -angle);
        }
      } else {
        cameraLook(rightVector(), -angle);
      }
    }
  }

  // 对齐 CesiumJS spin3D（pan3D / strafe / rotate3D / look3D 四态自动分流）
  void spin3D(const Vec2d& startPx, const Vec2d& endPx, bool isInertia) {
    if (std::hypot(endPx.x - startPx.x, endPx.y - startPx.y) < 1e-9) return;
    const Ecef upGeo = geodeticNormal(eye);
    if (spinInitialized) {
      if (spinLooking) {
        look3D(startPx, endPx, upGeo);
      } else if (spinRotating) {
        rotate3DGlobe(startPx, endPx);
      } else if (spinStrafing) {
        strafe3D(startPx, endPx, true);
      } else {
        if (lenEcef(eye) < panSphereR) {
          return;
        }
        pan3D(startPx, endPx);
      }
      return;
    }

    spinInitialized = true;
    spinLooking = false;
    spinRotating = false;
    spinStrafing = false;

    const double eyeHeight = ecefToLonLatHeight(eye).h;
    if (!isInertia && eyeHeight < config.minimumPickingTerrainHeight) {
      if (auto mousePos = pickPositionPx(startPx, true)) {
        const PickRay ray = pixelToWorldRay(startPx);
        const Ecef normal = geodeticNormal(*mousePos);
        const bool tangentPick = std::abs(dotEcef(ray.dir, normal)) < 0.05;
        const bool strafing = tangentPick || (lenEcef(eye) < lenEcef(*mousePos));
        if (strafing) {
          spinStrafing = true;
          strafeStartPosition = *mousePos;
          strafe3D(startPx, endPx, false);
        } else {
          rotateStartPosition = *mousePos;
          panSphereR = lenEcef(*mousePos);
          pan3D(startPx, endPx);
        }
      } else {
        spinLooking = true;
        look3D(startPx, endPx, upGeo);
      }
    } else if (auto ellHit = pickEllipsoidPx(startPx, kWgs84)) {
      rotateStartPosition = *ellHit;
      panSphereR = lenEcef(*ellHit);
      pan3D(startPx, endPx);
    } else if (eyeHeight > config.minimumTrackBallHeight) {
      spinRotating = true;
      rotate3DGlobe(startPx, endPx);
    } else {
      spinLooking = true;
      look3D(startPx, endPx, upGeo);
    }
  }

  // 对齐 CesiumJS zoom3D + handleZoom（三段式无滚转缩放，彻底消除缩放绕屏心旋转）
  void zoom3D(const Vec2d& startPx, double diffPx, bool isInertia) {
    if (!std::isfinite(diffPx) || std::abs(diffPx) < 1e-12) return;

    const Vec2d centerPx{0.5 * double(width), 0.5 * double(height)};
    const double eyeHeight = ecefToLonLatHeight(eye).h;
    const bool approachingCollision =
        std::abs(preIntersectionDistance) < kMinimumPickingTerrainDistanceWithInertia;
    const bool needPickGlobe = isInertia
        ? approachingCollision
        : (eyeHeight < config.minimumPickingTerrainHeight);

    double distanceMeasure = 0.0;
    bool hasDistance = false;
    if (needPickGlobe) {
      if (auto hit = pickPositionPx(centerPx, true)) {
        distanceMeasure = lenEcef(subEcef(*hit, eye));
        preIntersectionDistance = distanceMeasure;
        hasDistance = true;
      }
    }
    if (!hasDistance) {
      distanceMeasure = std::max(1.0, eyeHeight);
    }

    const Ecef unitPos = normalizeEcef(eye);
    const double unitPosDotDir = dotEcef(unitPos, forward);
    const double percentage = std::clamp(std::abs(unitPosDotDir), 0.25, 1.0);
    const bool approachingSurface = diffPx > 0.0;
    const double minHeight = approachingSurface ? (config.minimumZoomDistance * percentage) : 0.0;
    const double maxHeight = config.maximumZoomDistance;

    const double minDistance = distanceMeasure - minHeight;
    const double zoomRate = std::clamp(config.zoomFactor * minDistance, kMinimumZoomRate, kMaximumZoomRate);
    double rangeWindowRatio = diffPx / std::max(1.0, double(height));
    rangeWindowRatio = std::min(rangeWindowRatio, config.maximumMovementRatio);
    rangeWindowRatio = std::max(rangeWindowRatio, -0.5);
    double distance = zoomRate * rangeWindowRatio;

    if (config.enableCollisionDetection || config.minimumZoomDistance == 0.0) {
      if (distance > 0.0 && std::abs(distanceMeasure - minHeight) < 1.0) return;
      if (distance < 0.0 && std::abs(distanceMeasure - maxHeight) < 1.0) return;
      if (distanceMeasure - distance < minHeight) {
        distance = distanceMeasure - minHeight - 1.0;
      } else if (distanceMeasure - distance > maxHeight) {
        distance = distanceMeasure - maxHeight;
      }
    }

    const Hpr savedOrientation = getCameraHpr();
    const bool sameStartPosition =
        isInertia || (zoomStateValid && std::hypot(startPx.x - zoomMouseStart.x, startPx.y - zoomMouseStart.y) < 1.0);

    if (!sameStartPosition) {
      zoomMouseStart = startPx;
      zoomStateValid = true;
      const auto picked = pickPositionPx(startPx, eyeHeight < config.minimumPickingTerrainHeight);
      if (picked) {
        useZoomWorldPosition = true;
        zoomWorldPosition = *picked;
      } else {
        useZoomWorldPosition = false;
      }
      zoomingOnVector = false;
      rotatingZoom = false;
    }

    auto finalizeZoom = [&]() {
      clampCollision();
      fallbackRangeM = std::max(1.0, distanceMeasure - distance);
    };

    if (!useZoomWorldPosition) {
      eye = addEcef(eye, scaleEcef(forward, distance));
      finalizeZoom();
      return;
    }

    bool zoomOnVector = false;
    if (eyeHeight < 2000000.0) {
      rotatingZoom = true;
    }

    if (!sameStartPosition || rotatingZoom) {
      const Ecef cameraPositionNormal = normalizeEcef(eye);
      if (eyeHeight < 3000.0 && std::abs(dotEcef(forward, cameraPositionNormal)) < 0.6) {
        zoomOnVector = true;
      } else {
        const auto centerPosition = pickPositionPx(centerPx, eyeHeight < config.minimumPickingTerrainHeight);
        if (!centerPosition) {
          zoomOnVector = true;
        } else if (eyeHeight < 1000000.0) {
          if (dotEcef(forward, cameraPositionNormal) >= -0.5) {
            zoomOnVector = true;
          } else {
            // 中低空俯视：CesiumJS 球面三角缩放 + 锁定原有 heading/pitch/roll（零绕屏心旋转）
            Ecef cameraPosition = eye;
            const Ecef target = zoomWorldPosition;
            const Ecef targetNormal = normalizeEcef(target);
            if (dotEcef(targetNormal, cameraPositionNormal) < 0.0) return;

            const Ecef positionToTarget = subEcef(target, cameraPosition);
            const double positionToTargetDistance = lenEcef(positionToTarget);
            if (positionToTargetDistance < 1e-6) return;
            const Ecef positionToTargetNormal = scaleEcef(positionToTarget, 1.0 / positionToTargetDistance);

            const double alphaDot = dotEcef(cameraPositionNormal, positionToTargetNormal);
            if (alphaDot >= 0.0) {
              zoomStateValid = false;
              return;
            }
            const double alpha = acosClamped(-alphaDot);
            const double cameraDistance = lenEcef(cameraPosition);
            const double targetDistance = lenEcef(target);
            const double remainingDistance = std::max(1.0, cameraDistance - distance);

            const Ecef upTmp = normalizeEcef(cameraPosition);
            const Ecef rightRaw = crossEcef(positionToTargetNormal, upTmp);
            const double rightLen = lenEcef(rightRaw);
            if (alpha < 1e-8 || rightLen < 1e-10) {
              eye = scaleEcef(upTmp, remainingDistance);
              setCameraOrientationHpr(savedOrientation);
              finalizeZoom();
              return;
            }

            const double gamma = std::asin(std::clamp((positionToTargetDistance / targetDistance) * std::sin(alpha), -1.0, 1.0));
            const double delta = std::asin(std::clamp((remainingDistance / targetDistance) * std::sin(alpha), -1.0, 1.0));
            const double beta = gamma - delta + alpha;

            const Ecef rightTmp = scaleEcef(rightRaw, 1.0 / rightLen);
            const Ecef fwdTmp = normalizeEcef(crossEcef(upTmp, rightTmp));

            cameraPosition = scaleEcef(upTmp, remainingDistance);
            const Ecef pMid = scaleEcef(
                addEcef(scaleEcef(upTmp, std::cos(beta) - 1.0), scaleEcef(fwdTmp, std::sin(beta))),
                remainingDistance);
            eye = addEcef(cameraPosition, pMid);
            setCameraOrientationHpr(savedOrientation);
            finalizeZoom();
            return;
          }
        } else {
          // 高空（>= 1000 km）：绕地心把相机平滑转向鼠标目标，再沿视线 zoomIn
          const Ecef positionNormal = normalizeEcef(*centerPosition);
          const Ecef pickedNormal = normalizeEcef(zoomWorldPosition);
          const double dotProduct = dotEcef(pickedNormal, positionNormal);
          if (dotProduct > 0.0 && dotProduct < 1.0) {
            const double angle = acosClamped(dotProduct);
            const Ecef axis = crossEcef(pickedNormal, positionNormal);
            const double denom = (std::abs(angle) > degToRad(20.0))
                ? (eyeHeight * 0.75)
                : (eyeHeight - distance);
            if (std::abs(denom) > 1e-3 && lenEcef(axis) > 1e-12) {
              const double scalar = distance / denom;
              cameraRotate(axis, angle * scalar);
            }
          }
        }
      }
      rotatingZoom = !zoomOnVector;
    }

    if ((!sameStartPosition && zoomOnVector) || zoomingOnVector) {
      std::optional<Vec2d> projected;
      if (sameStartPosition) {
        projected = worldToPixel(zoomWorldPosition);
      }
      const PickRay ray = pixelToWorldRay(projected ? *projected : startPx);
      eye = addEcef(eye, scaleEcef(ray.dir, distance));
      zoomingOnVector = true;
    } else {
      eye = addEcef(eye, scaleEcef(forward, distance));
    }
    finalizeZoom();
  }

  // 对齐 CesiumJS tilt3D（高空绕屏幕中心椭球，低空绕鼠标地形锚点）
  void tilt3D(const Vec2d& gestureStartPx, const Vec2d& startPx, const Vec2d& endPx) {
    if (std::hypot(endPx.x - startPx.x, endPx.y - startPx.y) < 1e-9) return;
    const bool sameGesture =
        tiltCenterValid && std::hypot(gestureStartPx.x - tiltCenterMousePosition.x,
                                      gestureStartPx.y - tiltCenterMousePosition.y) < 1.0;
    if (!sameGesture) {
      tiltOnEllipsoid = false;
      tiltLooking = false;
    }
    if (tiltLooking) {
      look3D(startPx, endPx, geodeticNormal(eye));
      return;
    }

    const double eyeHeight = ecefToLonLatHeight(eye).h;
    if (tiltOnEllipsoid || eyeHeight > config.minimumCollisionTerrainHeight) {
      tiltOnEllipsoid = true;
      const double minHeight = config.minimumZoomDistance * 0.25;
      if (eyeHeight - minHeight - 1.0 < 1e-3 && (endPx.y - startPx.y) < 0.0) return;

      const Vec2d centerPx{0.5 * double(width), 0.5 * double(height)};
      const auto centerHit = pickEllipsoidPx(centerPx, kWgs84);
      if (!centerHit) {
        if (eyeHeight <= config.minimumTrackBallHeight) {
          tiltLooking = true;
          tiltCenterMousePosition = gestureStartPx;
          tiltCenterValid = true;
          look3D(startPx, endPx, geodeticNormal(eye));
        }
        return;
      }
      const LocalFrame enu = eastNorthUpFrame(*centerHit, kWgs84);
      rotateInLocalFrame(enu, startPx, endPx, true, false, false);
      tiltCenterMousePosition = gestureStartPx;
      tiltCenterValid = true;
      fallbackRangeM = lenEcef(subEcef(eye, *centerHit));
      clampCollision();
      return;
    }

    // 低空 <= 15 km：tilt3DOnTerrain
    Ecef center{};
    if (sameGesture) {
      center = tiltCenter;
    } else {
      auto picked = pickPositionPx(gestureStartPx, true);
      if (!picked) {
        if (eyeHeight <= config.minimumTrackBallHeight) {
          tiltLooking = true;
          tiltCenterMousePosition = gestureStartPx;
          tiltCenterValid = true;
          look3D(startPx, endPx, geodeticNormal(eye));
        }
        return;
      }
      center = *picked;
      tiltCenter = center;
      tiltCenterMousePosition = gestureStartPx;
      tiltCenterValid = true;
    }

    const double mag = lenEcef(center);
    const Vec2d vertPx{0.5 * double(width), tiltCenterMousePosition.y};
    const auto verticalCenterOpt = pickSpherePx(vertPx, mag);
    const Ecef verticalCenter = verticalCenterOpt.value_or(center);

    const Ellipsoid sphereEll{mag, 0.0};
    const LocalFrame transform = eastNorthUpFrame(center, kWgs84);
    const LocalFrame verticalTransform = eastNorthUpFrame(verticalCenter, sphereEll);

    // 先绕 verticalTransform 做垂直俯仰
    const Ecef tangent = crossEcef(verticalCenter, eye);
    const double dotSide = dotEcef(rightVector(), tangent);
    bool useVerticalConstrainedZ = true;
    if (dotSide < 0.0 && (startPx.y - endPx.y) > 0.0) {
      useVerticalConstrainedZ = false;
    }
    rotateInLocalFrame(verticalTransform, startPx, endPx, useVerticalConstrainedZ, true, false);
    // 再绕 tiltCenter 的 ENU 垂直轴做水平环绕
    rotateInLocalFrame(transform, startPx, endPx, true, false, true);

    // 消除倾斜过程中可能残留的微小滚转（对齐 CesiumJS tilt3DOnTerrain:2673-2692）
    const Ecef upAtCenter = transform.zAxis;
    Ecef levelRight = crossEcef(forward, upAtCenter);
    if (lenEcef(levelRight) > 1e-6) {
      if (dotEcef(levelRight, rightVector()) < 0.0) levelRight = scaleEcef(levelRight, -1.0);
      levelRight = normalizeEcef(levelRight);
      up = normalizeEcef(crossEcef(levelRight, forward));
    }

    // 若低空俯仰触发防钻地抬升，绕 verticalCenter 同步修正视线方向（对齐 CesiumJS:2707-2741）
    const Ecef originalPos = eye;
    if (clampCollision() && !equalsEpsilonVec(eye, originalPos, 1e-6)) {
      const Ecef origLocal = worldToLocalPoint(verticalTransform, originalPos);
      Ecef curLocal = worldToLocalPoint(verticalTransform, eye);
      const double magSqrd = lenSqEcef(origLocal);
      if (lenSqEcef(curLocal) > magSqrd && magSqrd > 1e-6) {
        curLocal = scaleEcef(normalizeEcef(curLocal), std::sqrt(magSqrd));
        eye = localToWorldPoint(verticalTransform, curLocal);
      }
      const Ecef u0 = normalizeEcef(origLocal);
      const Ecef u1 = normalizeEcef(curLocal);
      const Ecef axisLocal = crossEcef(u0, u1);
      if (lenEcef(axisLocal) > 1e-10) {
        const double angle = acosClamped(dotEcef(u0, u1));
        const Ecef axisWorld = normalizeEcef(localToWorldVector(verticalTransform, axisLocal));
        forward = rotateAxisAngle(forward, axisWorld, angle);
        up = rotateAxisAngle(up, axisWorld, angle);
        orthonormalize();
      }
    }
    fallbackRangeM = lenEcef(subEcef(eye, center));
  }
};

VsgMapCamera::VsgMapCamera() = default;
VsgMapCamera::~VsgMapCamera() = default;

void VsgMapCamera::bindScene(vsg::ref_ptr<vsg::Node>, const CameraRelativeOrigin&) {
  impl_ = std::make_unique<Impl>();
  resetToOverview();
}

void VsgMapCamera::setTerrain(const terrain::TerrainEngine* terrain) {
  if (!impl_) return;
  impl_->terrain = terrain;
}

void VsgMapCamera::setSurfaceQuery(GlobeSurfaceQuery query) {
  if (!impl_) return;
  impl_->surfaceQuery = std::move(query);
}

void VsgMapCamera::resize(int width, int height, double vfovDeg) {
  if (!impl_ || width <= 0 || height <= 0 || !(vfovDeg > 1.0 && vfovDeg < 179.0)) return;
  impl_->width = width;
  impl_->height = height;
  impl_->vfovDeg = vfovDeg;
}

void VsgMapCamera::setOverview(double lon, double lat, double rangeM) {
  if (!impl_) return;
  impl_->overviewTarget = {std::remainder(lon, 360.0), std::clamp(lat, -90.0, 90.0), 0.0};
  impl_->overviewRangeM = rangeM;
  resetToOverview();
}

void VsgMapCamera::resetToOverview() {
  if (!impl_) return;
  impl_->cancelInput();
  const auto& target = impl_->overviewTarget;
  const Ecef pivot = lonLatHeightToEcef(target);
  const double radialLatitude = std::atan2(pivot.z, std::hypot(pivot.x, pivot.y));
  const double pitch = degToRad(target.latDeg) - radialLatitude - kPi * 0.5;

  const double aspect = impl_->height > 0 ? double(impl_->width) / double(impl_->height) : (16.0 / 9.0);
  const double tanHalfFov = std::tan(degToRad(impl_->vfovDeg) * 0.5);
  const double tanLimbLimit = 0.9 * tanHalfFov * std::min(1.0, aspect);
  const double minimumEyeDistance = kWgs84.a * std::hypot(1.0, tanLimbLimit) / tanLimbLimit;
  const double range = std::max(impl_->overviewRangeM, minimumEyeDistance - lenEcef(pivot));
  impl_->lastAzimuth = 0.0;
  impl_->lastPitch = pitch;
  impl_->setPoseFromEnu(target.lonDeg, target.latDeg, target.h, 0.0, pitch, range);
}

void VsgMapCamera::place(double lon, double lat, double rangeM, double yawRad, double pitchRad) {
  placePose(lon, lat, 0.0, rangeM, -kPi * 0.5 - yawRad, -pitchRad, 0.0);
}

void VsgMapCamera::placePose(double lon, double lat, double heightM, double rangeM,
                             double azimuthRad, double pitchRad, double durationSec,
                             vsg::time_point now, std::int64_t flightRequestId) {
  if (!impl_) return;
  const double targetLon = std::remainder(lon, 360.0);
  const double targetLat = std::clamp(lat, -90.0, 90.0);
  const double targetH = std::clamp(heightM, -100000.0, 1.0e8);
  const double targetRange = std::clamp(rangeM, std::max(0.5, impl_->config.minimumZoomDistance), 2.0e8);
  const double targetAzim = std::remainder(azimuthRad, kTwoPi);
  const double targetPitch = std::clamp(pitchRad, -kHalfPi - 0.05, -0.02);

  if (durationSec > 0.0) {
    const auto curSnap = impl_->buildSnapshot(0);
    impl_->cancelInput();
    impl_->flight = {
      true, now, std::min(durationSec, 30.0),
      curSnap.target.lonDeg, curSnap.target.latDeg, curSnap.target.h, curSnap.rangeM,
      impl_->lastAzimuth, impl_->lastPitch,
      targetLon, targetLat, targetH, targetRange,
      targetAzim, targetPitch,
      flightRequestId,
    };
    return;
  }

  impl_->cancelInput();
  impl_->lastAzimuth = targetAzim;
  impl_->lastPitch = targetPitch;
  impl_->setPoseFromEnu(targetLon, targetLat, targetH, targetAzim, targetPitch, targetRange);
  impl_->lastTickTime = now;
  impl_->hasLastTick = true;
}

bool VsgMapCamera::apply(const nlohmann::json& command, std::string& error, vsg::time_point now) {
  if (!impl_) {
    error = "uninitialized";
    return false;
  }
  try {
    const auto op = command.value("operation", "");
    if (op == "flyTo" || op == "setView" || op == "lookAt") {
      const double lon = number(command, "lon", 0);
      const double lat = number(command, "lat", 0);
      const double heightM = number(command, "heightM", 0);
      const double curRange = impl_->buildSnapshot(0).rangeM;
      const double defaultRange = op == "lookAt" ? curRange : 1.6e7;
      const double rangeM = number(command, "rangeM", defaultRange);
      const double azimuth = command.contains("heading")
          ? -number(command, "heading", 0.0)
          : (-kHalfPi - 0.7);
      const double pitch = command.contains("pitch")
          ? number(command, "pitch", -1.25)
          : -1.25;
      const double duration = (op == "setView" || op == "lookAt")
          ? 0.0
          : number(command, "duration", 0.0);
      std::int64_t flightRequest = 0;
      if (op == "flyTo" && duration > 0.0 && command.contains("requestId") && command["requestId"].is_number()) {
        const double id = command["requestId"].get<double>();
        if (std::isfinite(id) && id > 0.0 && id < 9.0e15) flightRequest = static_cast<std::int64_t>(id);
      }
      placePose(lon, lat, heightM, rangeM, azimuth, pitch, duration, now, flightRequest);
    } else if (op == "orbit") {
      const double yaw = number(command, "dYaw", 0);
      const double pitch = number(command, "dPitch", 0);
      impl_->cancelInput();
      const auto cur = impl_->buildSnapshot(0);
      const Ecef anchor = cur.centerEcef;
      Ecef rel = subEcef(impl_->eye, anchor);
      const Ecef upLocal = geodeticNormal(anchor);
      rel = rotateAxisAngle(rel, upLocal, yaw);
      impl_->forward = rotateAxisAngle(impl_->forward, upLocal, yaw);
      impl_->up = rotateAxisAngle(impl_->up, upLocal, yaw);
      impl_->orthonormalize();
      const Ecef right = impl_->rightVector();
      rel = rotateAxisAngle(rel, right, pitch);
      impl_->forward = rotateAxisAngle(impl_->forward, right, pitch);
      impl_->up = rotateAxisAngle(impl_->up, right, pitch);
      impl_->eye = addEcef(anchor, rel);
      impl_->orthonormalize();
      impl_->clampCollision();
    } else if (op == "zoom") {
      const double factor = number(command, "factor", 1);
      if (factor <= 0) throw std::invalid_argument("factor");
      impl_->cancelInput();
      const auto cur = impl_->buildSnapshot(0);
      const double targetRange = std::clamp(cur.rangeM * factor,
          std::max(0.5, impl_->config.minimumZoomDistance),
          std::isfinite(impl_->config.maximumZoomDistance) ? impl_->config.maximumZoomDistance : (100.0 * kWgs84.a));
      impl_->eye = addEcef(impl_->eye, scaleEcef(impl_->forward, cur.rangeM - targetRange));
      impl_->clampCollision();
      impl_->fallbackRangeM = targetRange;
    } else if (op == "pan") {
      const auto cur = impl_->buildSnapshot(0);
      const Ecef center = cur.centerEcef;
      const auto llh = cur.target;
      const double east = std::clamp(number(command, "eastM", 0), -kWgs84.a, kWgs84.a);
      const double north = std::clamp(number(command, "northM", 0), -kWgs84.a, kWgs84.a);
      const Ecef delta = enuToEcefDelta({east, north, 0.0}, llh.lonDeg, llh.latDeg);
      auto targetLlh = ecefToLonLatHeight(addEcef(center, delta));
      targetLlh.h = llh.h;
      const Ecef newCenter = lonLatHeightToEcef(targetLlh);
      const Ecef u0 = normalizeEcef(center);
      const Ecef u1 = normalizeEcef(newCenter);
      const Ecef cr = crossEcef(u0, u1);
      const double sinA = lenEcef(cr);
      const double cosA = std::clamp(dotEcef(u0, u1), -1.0, 1.0);
      const double angle = std::atan2(sinA, cosA);
      impl_->cancelInput();
      if (sinA > 1e-12 && angle > 1e-12) {
        const Ecef axis = scaleEcef(cr, 1.0 / sinA);
        impl_->eye = rotateAxisAngle(impl_->eye, axis, angle);
        impl_->forward = rotateAxisAngle(impl_->forward, axis, angle);
        impl_->up = rotateAxisAngle(impl_->up, axis, angle);
        impl_->orthonormalize();
        impl_->clampCollision();
      }
    } else if (op == "overview") {
      resetToOverview();
    } else if (op == "controllerConfig") {
      if (command.contains("enableInputs") && command["enableInputs"].is_boolean()) {
        impl_->config.enableInputs = command["enableInputs"].get<bool>();
        if (!impl_->config.enableInputs) impl_->cancelInput();
      }
      if (command.contains("enableCollisionDetection") && command["enableCollisionDetection"].is_boolean()) {
        impl_->config.enableCollisionDetection = command["enableCollisionDetection"].get<bool>();
      }
      impl_->config.inertiaSpin = std::clamp(number(command, "inertiaSpin", impl_->config.inertiaSpin), 0.0, 0.999);
      impl_->config.inertiaZoom = std::clamp(number(command, "inertiaZoom", impl_->config.inertiaZoom), 0.0, 0.999);
      impl_->config.minimumZoomDistance = std::max(0.0, number(command, "minimumZoomDistance", impl_->config.minimumZoomDistance));
      if (command.contains("maximumZoomDistance")) {
        if (command["maximumZoomDistance"].is_null()) {
          impl_->config.maximumZoomDistance = std::numeric_limits<double>::infinity();
        } else {
          const double v = number(command, "maximumZoomDistance", impl_->config.maximumZoomDistance);
          if (v <= 0.0) throw std::invalid_argument("maximumZoomDistance");
          impl_->config.maximumZoomDistance = v;
        }
      }
      impl_->config.minimumPickingTerrainHeight = std::max(0.0, number(command, "minimumPickingTerrainHeight", impl_->config.minimumPickingTerrainHeight));
      impl_->config.minimumCollisionTerrainHeight = std::max(0.0, number(command, "minimumCollisionTerrainHeight", impl_->config.minimumCollisionTerrainHeight));
      impl_->config.minimumTrackBallHeight = std::max(0.0, number(command, "minimumTrackBallHeight", impl_->config.minimumTrackBallHeight));
      const double ratio = number(command, "maximumMovementRatio", impl_->config.maximumMovementRatio);
      if (ratio <= 0.0) throw std::invalid_argument("maximumMovementRatio");
      impl_->config.maximumMovementRatio = ratio;
      const double zf = number(command, "zoomFactor", impl_->config.zoomFactor);
      if (zf <= 0.0) throw std::invalid_argument("zoomFactor");
      impl_->config.zoomFactor = zf;
      impl_->clampCollision();
    } else if (op == "controller") {
      if (!impl_->config.enableInputs) return false;
      const auto action = command.value("action", "");
      const auto phase = command.value("phase", "");
      const double nx = std::clamp(number(command, "nx", 0.5), -1.0, 2.0);
      const double ny = std::clamp(number(command, "ny", 0.5), -1.0, 2.0);
      const Vec2d curPx{nx * double(impl_->width), ny * double(impl_->height)};

      if (phase == "start") {
        impl_->cancelInput();
        impl_->dragStartPx = curPx;
        impl_->lastPx = curPx;
        impl_->lastMoveStartPx = curPx;
        impl_->lastMoveEndPx = curPx;
        impl_->pressTime = now;
        impl_->lastMoveTime = now;
        impl_->hasMoveSample = false;
        if (action == "rotate") impl_->dragMode = Impl::DragMode::Rotate;
        else if (action == "zoom") impl_->dragMode = Impl::DragMode::Zoom;
        else if (action == "tilt") impl_->dragMode = Impl::DragMode::Tilt;
        else if (action == "look") impl_->dragMode = Impl::DragMode::Look;
        else if (action == "pinch") impl_->dragMode = Impl::DragMode::Pinch;
        else {
          error = "unknown-controller-action";
          return false;
        }
      } else if (phase == "move") {
        if (impl_->dragMode == Impl::DragMode::None) return false;
        const Vec2d prevPx = (command.contains("prevNx") || command.contains("prevNy"))
            ? Vec2d{
                std::clamp(number(command, "prevNx", impl_->lastPx.x / std::max(1, impl_->width)), -1.0, 2.0) * double(impl_->width),
                std::clamp(number(command, "prevNy", impl_->lastPx.y / std::max(1, impl_->height)), -1.0, 2.0) * double(impl_->height),
              }
            : impl_->lastPx;
        impl_->lastPx = curPx;
        impl_->lastMoveStartPx = prevPx;
        impl_->lastMoveEndPx = curPx;
        impl_->lastMoveTime = now;
        impl_->hasMoveSample = true;

        if (impl_->dragMode == Impl::DragMode::Rotate) {
          impl_->spin3D(prevPx, curPx, false);
        } else if (impl_->dragMode == Impl::DragMode::Zoom) {
          // 右键向上拖（end.y < start.y）放大，向下拖缩小
          const double diffPx = -(curPx.y - prevPx.y);
          impl_->zoom3D(impl_->dragStartPx, diffPx, false);
        } else if (impl_->dragMode == Impl::DragMode::Tilt) {
          impl_->tilt3D(impl_->dragStartPx, prevPx, curPx);
        } else if (impl_->dragMode == Impl::DragMode::Look) {
          impl_->look3D(prevPx, curPx, geodeticNormal(impl_->eye));
        }
        impl_->lastTickTime = now;
        impl_->hasLastTick = true;
      } else if (phase == "pinch") {
        const double delta = number(command, "delta", 0.0);
        const double tiltDelta = number(command, "tiltDelta", 0.0);
        impl_->lastMoveTime = now;
        impl_->hasMoveSample = true;
        if (std::abs(delta) > 1e-10) {
          impl_->zoom3D(curPx, delta * double(impl_->height) * 0.25, false);
        }
        if (std::abs(tiltDelta) > 1e-10) {
          const Vec2d prevTiltPx{curPx.x, curPx.y - tiltDelta * double(impl_->height)};
          impl_->tilt3D(impl_->dragStartPx, prevTiltPx, curPx);
        }
        impl_->lastTickTime = now;
        impl_->hasLastTick = true;
      } else if (phase == "end") {
        const bool cancelled = command.value("cancelled", false);
        const double pressToReleaseSec = std::chrono::duration<double>(now - impl_->pressTime).count();
        const double staleSec = std::chrono::duration<double>(now - impl_->lastMoveTime).count();
        // 对齐 CesiumJS maintainInertia：按压时长 < 0.4s 且松手前未明显停顿才触发惯性滑行
        const bool allowInertia =
            !cancelled && impl_->hasMoveSample &&
            pressToReleaseSec < kInertiaMaxClickTimeThreshold &&
            staleSec <= 0.1;

        const Vec2d motionPx{
          0.5 * (impl_->lastMoveEndPx.x - impl_->lastMoveStartPx.x),
          0.5 * (impl_->lastMoveEndPx.y - impl_->lastMoveStartPx.y),
        };
        const double motionLen = std::hypot(motionPx.x, motionPx.y);

        if (!allowInertia || motionLen < 0.5) {
          impl_->clearInertia();
        } else if (impl_->dragMode == Impl::DragMode::Rotate && impl_->config.inertiaSpin > 0.0) {
          impl_->spinInertia = {true, impl_->dragStartPx, impl_->lastMoveStartPx, motionPx, now};
        } else if (impl_->dragMode == Impl::DragMode::Tilt && impl_->config.inertiaSpin > 0.0) {
          impl_->spinInertia.active = false;
          impl_->tiltInertia = {true, impl_->dragStartPx, impl_->lastMoveStartPx, motionPx, now};
        } else if (impl_->dragMode == Impl::DragMode::Zoom && impl_->config.inertiaZoom > 0.0) {
          impl_->spinInertia.active = false;
          impl_->tiltInertia.active = false;
          impl_->zoomInertia = {true, impl_->dragStartPx, impl_->lastMoveStartPx, {0.0, -motionPx.y}, now};
        } else {
          impl_->clearInertia();
        }

        impl_->dragMode = Impl::DragMode::None;
        impl_->hasMoveSample = false;
        impl_->lastTickTime = now;
        impl_->hasLastTick = true;
      } else if (phase == "wheel") {
        // 对齐 CesiumJS CameraEventAggregator.listenToWheel + handleZoom + maintainInertia
        const double delta = number(command, "delta", 0.0);
        double arcLengthPx = 0.0;
        if (command.contains("arcLengthPx") && command["arcLengthPx"].is_number()) {
          const double clientH = std::max(1.0, number(command, "height", double(impl_->height)));
          arcLengthPx = number(command, "arcLengthPx", 0.0) * (double(impl_->height) / clientH);
        } else {
          arcLengthPx = delta * double(impl_->height);
        }
        if (std::abs(arcLengthPx) < 1e-12) return false;

        impl_->endFlight(false);
        impl_->dragMode = Impl::DragMode::None;
        // 对齐 CesiumJS _inertiaDisablers._lastInertiaZoomMovement
        impl_->spinInertia.active = false;
        impl_->tiltInertia.active = false;

        if (action == "tilt") {
          const Vec2d endTiltPx{curPx.x, curPx.y - arcLengthPx};
          impl_->tilt3D(curPx, curPx, endTiltPx);
          return true;
        }

        // 首帧执行一次 zoom3D（与 CesiumJS 一致：首帧只走一小步，大头交由 exp(-tau*t) 惯性平滑滑行）
        impl_->zoom3D(curPx, arcLengthPx, false);
        if (impl_->config.inertiaZoom > 0.0 && impl_->config.inertiaZoom < 1.0) {
          impl_->zoomInertia = {
            true,
            curPx,
            {0.0, 0.0},
            {0.0, 0.5 * arcLengthPx},
            now,
          };
        } else {
          impl_->zoomInertia = {};
        }
        impl_->lastTickTime = now;
        impl_->hasLastTick = true;
      } else {
        error = "unknown-controller-phase";
        return false;
      }
    } else {
      error = "unknown-operation";
      return false;
    }
    return true;
  } catch (const std::exception& ex) {
    error = ex.what();
    return false;
  }
}

bool VsgMapCamera::tick(vsg::time_point now) {
  if (!impl_) return false;
  const Ecef prevEye = impl_->eye;
  const Ecef prevForward = impl_->forward;
  const Ecef prevUp = impl_->up;

  if (impl_->flight.active) {
    const auto& f = impl_->flight;
    const double elapsed = std::chrono::duration<double>(now - f.startTime).count();
    const double rawT = f.durationSec > 0.0 ? std::clamp(elapsed / f.durationSec, 0.0, 1.0) : 1.0;
    const double s = rawT * rawT * (3.0 - 2.0 * rawT);
    const double lonDelta = std::remainder(f.endLon - f.startLon, 360.0);
    const double lon = std::remainder(f.startLon + lonDelta * s, 360.0);
    const double lat = f.startLat + (f.endLat - f.startLat) * s;
    const double h = f.startH + (f.endH - f.startH) * s;
    const double range = f.startRange + (f.endRange - f.startRange) * s;
    const double azimDelta = std::remainder(f.endAzim - f.startAzim, kTwoPi);
    const double azim = std::remainder(f.startAzim + azimDelta * s, kTwoPi);
    const double pitch = f.startPitch + (f.endPitch - f.startPitch) * s;
    impl_->lastAzimuth = azim;
    impl_->lastPitch = pitch;
    impl_->setPoseFromEnu(lon, lat, h, azim, pitch, range);
    if (rawT >= 1.0) impl_->endFlight(true);
  } else if (impl_->dragMode == Impl::DragMode::None) {
    const double dt = impl_->hasLastTick
        ? std::clamp(std::chrono::duration<double>(now - impl_->lastTickTime).count(), 0.0, 0.25)
        : 0.0;
    if (dt > 0.0) {
      // 30/60 FPS 帧率无关缩放（60 Hz 下严格为 1.0，与 CesiumJS maintainInertia 逐帧表现一致）
      const double dtFrames = std::clamp(dt * 60.0, 0.25, 4.0);

      if (impl_->spinInertia.active) {
        const double fromNow = std::chrono::duration<double>(now - impl_->spinInertia.releaseTime).count();
        const double d = cesiumDecay(fromNow, impl_->config.inertiaSpin);
        const Vec2d curDelta{impl_->spinInertia.motionPx.x * d, impl_->spinInertia.motionPx.y * d};
        if (!std::isfinite(curDelta.x) || !std::isfinite(curDelta.y) ||
            std::hypot(curDelta.x, curDelta.y) < 0.5) {
          impl_->spinInertia.active = false;
        } else {
          const Vec2d stepEnd{
            impl_->spinInertia.lastStartPx.x + curDelta.x * dtFrames,
            impl_->spinInertia.lastStartPx.y + curDelta.y * dtFrames,
          };
          impl_->spin3D(impl_->spinInertia.lastStartPx, stepEnd, true);
        }
      }

      if (impl_->tiltInertia.active) {
        const double fromNow = std::chrono::duration<double>(now - impl_->tiltInertia.releaseTime).count();
        const double d = cesiumDecay(fromNow, impl_->config.inertiaSpin);
        const Vec2d curDelta{impl_->tiltInertia.motionPx.x * d, impl_->tiltInertia.motionPx.y * d};
        if (!std::isfinite(curDelta.x) || !std::isfinite(curDelta.y) ||
            std::hypot(curDelta.x, curDelta.y) < 0.5) {
          impl_->tiltInertia.active = false;
        } else {
          const Vec2d stepEnd{
            impl_->tiltInertia.lastStartPx.x + curDelta.x * dtFrames,
            impl_->tiltInertia.lastStartPx.y + curDelta.y * dtFrames,
          };
          impl_->tilt3D(impl_->tiltInertia.startPx, impl_->tiltInertia.lastStartPx, stepEnd);
        }
      }

      if (impl_->zoomInertia.active) {
        const double fromNow = std::chrono::duration<double>(now - impl_->zoomInertia.releaseTime).count();
        const double d = cesiumDecay(fromNow, impl_->config.inertiaZoom);
        const double curDiff = impl_->zoomInertia.motionPx.y * d;
        if (!std::isfinite(curDiff) || std::abs(curDiff) < 0.5) {
          impl_->zoomInertia.active = false;
        } else {
          impl_->zoom3D(impl_->zoomInertia.startPx, curDiff * dtFrames, true);
        }
      }
    }
  }

  impl_->clampCollision();
  impl_->lastTickTime = now;
  impl_->hasLastTick = true;
  return lenEcef(subEcef(impl_->eye, prevEye)) > 1e-9 ||
         lenEcef(subEcef(impl_->forward, prevForward)) > 1e-12 ||
         lenEcef(subEcef(impl_->up, prevUp)) > 1e-12;
}

GeoCameraSnapshot VsgMapCamera::snapshot(std::uint64_t frameId) const {
  if (!impl_) return GeoCameraSnapshot{};
  return impl_->buildSnapshot(frameId);
}

std::vector<VsgMapCamera::FlightNotice> VsgMapCamera::consumeFlightNotices() {
  if (!impl_) return {};
  std::vector<FlightNotice> out;
  out.swap(impl_->flightNotices);
  return out;
}

} // namespace geo
