#pragma once
#include "ellipsoid.h"
#include <cmath>

namespace geo {

struct LonLatHeight {
  double lonDeg = 0; // 经度（度）[-180,180]
  double latDeg = 0; // 纬度（度）[-90,90]
  double h = 0;      // 椭球高（米）
};

struct Ecef {
  double x = 0, y = 0, z = 0; // 米
};

struct Enu {
  double e = 0, n = 0, u = 0; // 米
};

inline double degToRad(double d){ return d * 0.017453292519943295769; }
inline double radToDeg(double r){ return r * 57.295779513082320876; }

// 经纬高（度，椭球高）-> ECEF。WGS84 标准闭式。
inline Ecef lonLatHeightToEcef(const LonLatHeight& llh, const Ellipsoid& ell = kWgs84){
  const double lat = degToRad(llh.latDeg);
  const double lon = degToRad(llh.lonDeg);
  const double sL = std::sin(lat), cL = std::cos(lat);
  const double sO = std::sin(lon), cO = std::cos(lon);
  const double e2 = ell.e2();
  const double N = ell.a / std::sqrt(1.0 - e2 * sL * sL);
  return {
    (N + llh.h) * cL * cO,
    (N + llh.h) * cL * sO,
    (N * (1.0 - e2) + llh.h) * sL
  };
}

// ECEF -> 经纬高。Bowring 迭代（满足阶段 A 单元测试）。
inline LonLatHeight ecefToLonLatHeight(const Ecef& p, const Ellipsoid& ell = kWgs84){
  const double e2 = ell.e2();
  const double a = ell.a;
  const double b = ell.b();
  const double lon = std::atan2(p.y, p.x);
  const double pXY = std::sqrt(p.x * p.x + p.y * p.y);
  if (pXY < 1e-12) {
    // 极点
    LonLatHeight out;
    out.lonDeg = radToDeg(lon);
    out.latDeg = (p.z >= 0) ? 90.0 : -90.0;
    out.h = std::fabs(p.z) - b;
    return out;
  }
  double lat = std::atan2(p.z, pXY * (1.0 - e2));
  for (int i = 0; i < 8; ++i) {
    const double sL = std::sin(lat);
    const double N = a / std::sqrt(1.0 - e2 * sL * sL);
    const double h = pXY / std::cos(lat) - N;
    const double lat2 = std::atan2(p.z, pXY * (1.0 - e2 * N / (N + h)));
    if (std::fabs(lat2 - lat) < 1e-12) { lat = lat2; break; }
    lat = lat2;
  }
  const double sL = std::sin(lat);
  const double N = a / std::sqrt(1.0 - e2 * sL * sL);
  const double h = pXY / std::cos(lat) - N;
  return { radToDeg(lon), radToDeg(lat), h };
}

// ECEF 增量 -> 原点经纬（度）处 ENU。构造轴时忽略原点高程。
inline Enu ecefDeltaToEnu(const Ecef& delta, double lonDeg, double latDeg){
  const double lat = degToRad(latDeg);
  const double lon = degToRad(lonDeg);
  const double sL = std::sin(lat), cL = std::cos(lat);
  const double sO = std::sin(lon), cO = std::cos(lon);
  // 东
  const double e = -sO * delta.x + cO * delta.y;
  // 北
  const double n = -sL * cO * delta.x - sL * sO * delta.y + cL * delta.z;
  // 天
  const double u =  cL * cO * delta.x + cL * sO * delta.y + sL * delta.z;
  return { e, n, u };
}

inline Ecef enuToEcefDelta(const Enu& enu, double lonDeg, double latDeg){
  const double lat = degToRad(latDeg);
  const double lon = degToRad(lonDeg);
  const double sL = std::sin(lat), cL = std::cos(lat);
  const double sO = std::sin(lon), cO = std::cos(lon);
  return {
    -sO * enu.e - sL * cO * enu.n + cL * cO * enu.u,
     cO * enu.e - sL * sO * enu.n + cL * sO * enu.u,
                  cL * enu.n + sL * enu.u
  };
}

} // namespace geo
