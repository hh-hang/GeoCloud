#pragma once
#include "geo_camera.h"
#include "presented_frame_camera.h"
#include "../terrain/terrain_engine.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <string>

namespace geo {

enum class PickHitKind : unsigned char {
  None = 0,
  Ellipsoid,
  Dem,
  Tileset // D1+：融合 tileset AABB
};

struct PickRay {
  Ecef origin{};
  Ecef dir{}; // 单位向量
};

// ECEF 米制轴对齐包围盒（D1+ tileset 拾取）。
struct WorldAabb {
  Ecef min{};
  Ecef max{};
  bool valid = false;
};

struct GeoPickResult {
  bool ok = false;
  PickHitKind kind = PickHitKind::None;
  LonLatHeight llh{};
  Ecef ecef{};
  double t = 0; // 射线参数（米）
  std::string error;
  std::uint64_t presentedFrameId = 0;
};

inline Ecef normalizeEcef(const Ecef& v){
  const double len = std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
  if (len < 1e-12) return {0, 0, 1};
  return { v.x / len, v.y / len, v.z / len };
}

inline Ecef crossEcef(const Ecef& a, const Ecef& b){
  return {
    a.y * b.z - a.z * b.y,
    a.z * b.x - a.x * b.z,
    a.x * b.y - a.y * b.x
  };
}

inline double dotEcef(const Ecef& a, const Ecef& b){
  return a.x * b.x + a.y * b.y + a.z * b.z;
}

// 由 [0,1] 归一化屏幕坐标（原点左上）构建世界射线。
inline PickRay screenToWorldRay(const GeoCameraSnapshot& cam,
                                double normalizedScreenX,
                                double normalizedScreenY){
  const double nx = std::clamp(normalizedScreenX, 0.0, 1.0);
  const double ny = std::clamp(normalizedScreenY, 0.0, 1.0);
  const double ndcX = nx * 2.0 - 1.0;
  const double ndcY = 1.0 - ny * 2.0; // 左上 -> NDC 中 +Y 向上
  const double aspect = (cam.heightPx > 0)
    ? static_cast<double>(cam.widthPx) / static_cast<double>(cam.heightPx)
    : (16.0 / 9.0);
  const double tanHalf = std::tan(degToRad(cam.vfovDeg) * 0.5);
  // 相机空间：+X 右，+Y 上，-Z 前向。
  const double cx = ndcX * aspect * tanHalf;
  const double cy = ndcY * tanHalf;
  const double cz = -1.0;

  Ecef forward{
    cam.centerEcef.x - cam.eyeEcef.x,
    cam.centerEcef.y - cam.eyeEcef.y,
    cam.centerEcef.z - cam.eyeEcef.z
  };
  forward = normalizeEcef(forward);
  Ecef right = normalizeEcef(crossEcef(forward, cam.upEcef));
  Ecef up = crossEcef(right, forward); // 重新正交化

  // dir = right*cx + up*cy + forward*(-cz)，cz=-1 即沿 +forward
  Ecef dir{
    right.x * cx + up.x * cy + forward.x * (-cz),
    right.y * cx + up.y * cy + forward.y * (-cz),
    right.z * cx + up.z * cy + forward.z * (-cz)
  };
  dir = normalizeEcef(dir);
  return { cam.eyeEcef, dir };
}

struct WindowCoordinate {
  double x = 0;
  double y = 0;
};

// 把 ECEF 点投到该呈现帧的像素。点在相机后方时没有结果。
// 像素属于快照里的画面尺寸，不读取之后移动过的相机。
inline std::optional<WindowCoordinate> worldToWindow(const GeoCameraSnapshot& cam, const Ecef& world) {
  Ecef forward{
    cam.centerEcef.x - cam.eyeEcef.x,
    cam.centerEcef.y - cam.eyeEcef.y,
    cam.centerEcef.z - cam.eyeEcef.z
  };
  const double forwardLen = std::sqrt(dotEcef(forward, forward));
  if (forwardLen < 1e-6 || cam.widthPx <= 0 || cam.heightPx <= 0) return std::nullopt;
  forward = {forward.x / forwardLen, forward.y / forwardLen, forward.z / forwardLen};
  Ecef right = normalizeEcef(crossEcef(forward, cam.upEcef));
  if (dotEcef(right, right) < 1e-12) return std::nullopt;
  const Ecef up = crossEcef(right, forward);
  const Ecef rel{
    world.x - cam.eyeEcef.x,
    world.y - cam.eyeEcef.y,
    world.z - cam.eyeEcef.z
  };
  const double depth = dotEcef(rel, forward);
  if (depth <= 1e-6) return std::nullopt;
  const double xCam = dotEcef(rel, right);
  const double yCam = dotEcef(rel, up);
  const double width = static_cast<double>(cam.widthPx);
  const double height = static_cast<double>(cam.heightPx);
  const double tanHalf = std::tan(degToRad(cam.vfovDeg) * 0.5);
  if (!(tanHalf > 0.0)) return std::nullopt;
  const double ndcX = xCam / (depth * (width / height) * tanHalf);
  const double ndcY = yCam / (depth * tanHalf);
  if (!std::isfinite(ndcX) || !std::isfinite(ndcY)) return std::nullopt;
  return WindowCoordinate{(ndcX * 0.5 + 0.5) * width, (0.5 - ndcY * 0.5) * height};
}

// 射线与 WGS84 椭球（表面 h=0）：x^2/a^2 + y^2/a^2 + z^2/b^2 = 1。
inline std::optional<double> intersectEllipsoidT(const PickRay& ray,
                                                 const Ellipsoid& ell = kWgs84){
  const double a = ell.a;
  const double b = ell.b();
  const double invA2 = 1.0 / (a * a);
  const double invB2 = 1.0 / (b * b);
  const Ecef& o = ray.origin;
  const Ecef& d = ray.dir;
  const double A = (d.x * d.x + d.y * d.y) * invA2 + (d.z * d.z) * invB2;
  const double B = 2.0 * ((o.x * d.x + o.y * d.y) * invA2 + (o.z * d.z) * invB2);
  const double C = (o.x * o.x + o.y * o.y) * invA2 + (o.z * o.z) * invB2 - 1.0;
  const double disc = B * B - 4.0 * A * C;
  if (disc < 0 || A == 0) return std::nullopt;
  const double s = std::sqrt(disc);
  const double t0 = (-B - s) / (2.0 * A);
  const double t1 = (-B + s) / (2.0 * A);
  double t = -1;
  if (t0 > 1e-3) t = t0;
  else if (t1 > 1e-3) t = t1;
  if (t < 0) return std::nullopt;
  return t;
}

inline GeoPickResult pickEllipsoid(const GeoCameraSnapshot& cam,
                                   double normalizedScreenX,
                                   double normalizedScreenY,
                                   const Ellipsoid& ell = kWgs84){
  GeoPickResult r;
  r.presentedFrameId = cam.presentedFrameId;
  const PickRay ray = screenToWorldRay(cam, normalizedScreenX, normalizedScreenY);
  const auto tOpt = intersectEllipsoidT(ray, ell);
  if (!tOpt) {
    r.error = "no-ellipsoid-hit";
    return r;
  }
  r.t = *tOpt;
  r.ecef = {
    ray.origin.x + ray.dir.x * r.t,
    ray.origin.y + ray.dir.y * r.t,
    ray.origin.z + ray.dir.z * r.t
  };
  r.llh = ecefToLonLatHeight(r.ecef, ell);
  r.kind = PickHitKind::Ellipsoid;
  r.ok = true;
  return r;
}

// 先椭球命中，再以 lon/lat 处 DEM 采样替换高程（贴地桩）。
inline GeoPickResult pickWithOptionalDem(const GeoCameraSnapshot& cam,
                                         double normalizedScreenX,
                                         double normalizedScreenY,
                                         const terrain::TerrainEngine* terrain,
                                         const Ellipsoid& ell = kWgs84){
  auto r = pickEllipsoid(cam, normalizedScreenX, normalizedScreenY, ell);
  if (!r.ok || !terrain) return r;
  const auto h = terrain->sampleHeight(r.llh.lonDeg, r.llh.latDeg);
  if (h.status != terrain::HeightStatus::Ok) return r;
  r.llh.h = h.heightM;
  r.ecef = lonLatHeightToEcef(r.llh, ell);
  r.kind = PickHitKind::Dem;
  // 沿射线重投影 t，便于与 tileset AABB 公平比较最近命中。
  const PickRay ray = screenToWorldRay(cam, normalizedScreenX, normalizedScreenY);
  r.t = dotEcef(Ecef{r.ecef.x - ray.origin.x, r.ecef.y - ray.origin.y, r.ecef.z - ray.origin.z}, ray.dir);
  return r;
}

// 射线与 AABB（slab）。返回最近正 t。
inline std::optional<double> intersectAabbT(const PickRay& ray, const WorldAabb& box){
  if (!box.valid) return std::nullopt;
  double tMin = 1e-3;
  double tMax = 1e12;
  const double o[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
  const double d[3] = {ray.dir.x, ray.dir.y, ray.dir.z};
  const double bmin[3] = {box.min.x, box.min.y, box.min.z};
  const double bmax[3] = {box.max.x, box.max.y, box.max.z};
  for (int i = 0; i < 3; ++i) {
    if (std::fabs(d[i]) < 1e-15) {
      if (o[i] < bmin[i] || o[i] > bmax[i]) return std::nullopt;
      continue;
    }
    double t0 = (bmin[i] - o[i]) / d[i];
    double t1 = (bmax[i] - o[i]) / d[i];
    if (t0 > t1) std::swap(t0, t1);
    tMin = std::max(tMin, t0);
    tMax = std::min(tMax, t1);
    if (tMin > tMax) return std::nullopt;
  }
  if (tMin <= tMax && tMin < 1e12) return tMin;
  return std::nullopt;
}

// 经列主序 4x4 rootTransform 后，由 3D Tiles OBB（12 个 double）展开 ECEF AABB。
inline WorldAabb tilesetObbToEcefAabb(const std::array<double, 12>& box,
                                      const std::array<double, 16>& rootTransform){
  WorldAabb out;
  const double cx = box[0], cy = box[1], cz = box[2];
  const double ax[3] = {box[3], box[4], box[5]};
  const double ay[3] = {box[6], box[7], box[8]};
  const double az[3] = {box[9], box[10], box[11]};
  bool first = true;
  for (int sx = -1; sx <= 1; sx += 2) {
    for (int sy = -1; sy <= 1; sy += 2) {
      for (int sz = -1; sz <= 1; sz += 2) {
        const double lx = cx + sx * ax[0] + sy * ay[0] + sz * az[0];
        const double ly = cy + sx * ax[1] + sy * ay[1] + sz * az[1];
        const double lz = cz + sx * ax[2] + sy * ay[2] + sz * az[2];
        // 列主序：p' = M * [lx,ly,lz,1]
        const auto& m = rootTransform;
        const double wx = m[0] * lx + m[4] * ly + m[8] * lz + m[12];
        const double wy = m[1] * lx + m[5] * ly + m[9] * lz + m[13];
        const double wz = m[2] * lx + m[6] * ly + m[10] * lz + m[14];
        if (first) {
          out.min = {wx, wy, wz};
          out.max = {wx, wy, wz};
          first = false;
        } else {
          out.min.x = std::min(out.min.x, wx); out.min.y = std::min(out.min.y, wy); out.min.z = std::min(out.min.z, wz);
          out.max.x = std::max(out.max.x, wx); out.max.y = std::max(out.max.y, wy); out.max.z = std::max(out.max.z, wz);
        }
      }
    }
  }
  out.valid = !first;
  return out;
}

inline GeoPickResult pickTilesetAabbs(const GeoCameraSnapshot& cam,
                                      double normalizedScreenX,
                                      double normalizedScreenY,
                                      const WorldAabb* aabbs,
                                      size_t aabbCount,
                                      const Ellipsoid& ell = kWgs84){
  GeoPickResult best;
  best.presentedFrameId = cam.presentedFrameId;
  if (!aabbs || aabbCount == 0) return best;
  const PickRay ray = screenToWorldRay(cam, normalizedScreenX, normalizedScreenY);
  for (size_t i = 0; i < aabbCount; ++i) {
    const auto tOpt = intersectAabbT(ray, aabbs[i]);
    if (!tOpt) continue;
    if (best.ok && *tOpt >= best.t) continue;
    best.t = *tOpt;
    best.ecef = {
      ray.origin.x + ray.dir.x * best.t,
      ray.origin.y + ray.dir.y * best.t,
      ray.origin.z + ray.dir.z * best.t
    };
    best.llh = ecefToLonLatHeight(best.ecef, ell);
    best.kind = PickHitKind::Tileset;
    best.ok = true;
  }
  if (!best.ok) best.error = "no-tileset-aabb-hit";
  return best;
}

// 地面（DEM/椭球）+ 可选 tileset AABB；最近正 t 胜出。
inline GeoPickResult pickWithTilesetAabbs(const GeoCameraSnapshot& cam,
                                         double normalizedScreenX,
                                         double normalizedScreenY,
                                         const terrain::TerrainEngine* terrain,
                                         const WorldAabb* aabbs,
                                         size_t aabbCount,
                                         const Ellipsoid& ell = kWgs84){
  auto ground = pickWithOptionalDem(cam, normalizedScreenX, normalizedScreenY, terrain, ell);
  auto tile = pickTilesetAabbs(cam, normalizedScreenX, normalizedScreenY, aabbs, aabbCount, ell);
  if (tile.ok && (!ground.ok || tile.t < ground.t)) return tile;
  return ground;
}

// 拾取绑定 presented frame 环（D0 / D1+ 硬规则）。
inline GeoPickResult pickPresented(const PresentedFrameCameraRing& ring,
                                   std::uint64_t presentedFrameId,
                                   double normalizedScreenX,
                                   double normalizedScreenY,
                                   const terrain::TerrainEngine* terrain = nullptr,
                                   const WorldAabb* aabbs = nullptr,
                                   size_t aabbCount = 0,
                                   const Ellipsoid& ell = kWgs84){
  GeoPickResult r;
  r.presentedFrameId = presentedFrameId;
  auto cam = ring.lookup(presentedFrameId);
  if (!cam) {
    r.error = "unknown-presentedFrameId";
    return r;
  }
  return pickWithTilesetAabbs(*cam, normalizedScreenX, normalizedScreenY, terrain, aabbs, aabbCount, ell);
}

} // namespace geo
