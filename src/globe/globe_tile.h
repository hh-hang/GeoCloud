#pragma once
#include "../geo/ellipsoid.h"
#include "../geo/geo_transform.h"
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace globe {

// Geographic (geodetic) quadtree tile — NOT Web Mercator.
// Covers poles; lon spans may cross the antimeridian only via west>east encoding (unsupported:
// we keep west < east and split roots so no tile crosses +/-180).

struct GlobeTileId {
  int level = 0;
  int x = 0;
  int y = 0;
  bool operator==(const GlobeTileId& o) const {
    return level == o.level && x == o.x && y == o.y;
  }
};

struct GlobeTile {
  GlobeTileId id{};
  double westDeg = -180;  // inclusive
  double southDeg = -90;
  double eastDeg = 180;   // exclusive at root children convention; treat as span edge
  double northDeg = 90;

  double lonSpanDeg() const { return eastDeg - westDeg; }
  double latSpanDeg() const { return northDeg - southDeg; }
  double midLonDeg() const { return 0.5 * (westDeg + eastDeg); }
  double midLatDeg() const { return 0.5 * (southDeg + northDeg); }

  std::string key() const {
    return std::to_string(id.level) + "/" + std::to_string(id.x) + "/" + std::to_string(id.y);
  }
};

inline GlobeTile rootTile(){
  GlobeTile t;
  t.id = {0, 0, 0};
  t.westDeg = -180; t.southDeg = -90; t.eastDeg = 180; t.northDeg = 90;
  return t;
}

// 近似表面几何误差（米）：WGS84 上最大边弧长。
inline double geometricErrorMeters(const GlobeTile& t, const geo::Ellipsoid& ell = geo::kWgs84){
  const double latMid = geo::degToRad(t.midLatDeg());
  const double mPerDegLat = ell.a * (1.0 - ell.e2()) /
    std::pow(1.0 - ell.e2() * std::sin(latMid) * std::sin(latMid), 1.5) *
    0.017453292519943295769;
  const double mPerDegLon = ell.a * std::cos(latMid) /
    std::sqrt(1.0 - ell.e2() * std::sin(latMid) * std::sin(latMid)) *
    0.017453292519943295769;
  const double eLon = std::fabs(t.lonSpanDeg()) * mPerDegLon;
  const double eLat = std::fabs(t.latSpanDeg()) * mPerDegLat;
  return eLon > eLat ? eLon : eLat;
}

inline geo::Ecef surfacePoint(double lonDeg, double latDeg, const geo::Ellipsoid& ell = geo::kWgs84){
  return geo::lonLatHeightToEcef({lonDeg, latDeg, 0.0}, ell);
}

inline geo::Ecef tileCenterEcef(const GlobeTile& t, const geo::Ellipsoid& ell = geo::kWgs84){
  return surfacePoint(t.midLonDeg(), t.midLatDeg(), ell);
}

// Bounding-sphere radius (meters) from center to farthest corner on ellipsoid surface.
inline double tileBoundRadiusMeters(const GlobeTile& t, const geo::Ellipsoid& ell = geo::kWgs84){
  const geo::Ecef c = tileCenterEcef(t, ell);
  const double corners[4][2] = {
    {t.westDeg, t.southDeg}, {t.eastDeg, t.southDeg},
    {t.westDeg, t.northDeg}, {t.eastDeg, t.northDeg}
  };
  double r2 = 0;
  for (const auto& cnr : corners) {
    const geo::Ecef p = surfacePoint(cnr[0], cnr[1], ell);
    const double dx = p.x - c.x, dy = p.y - c.y, dz = p.z - c.z;
    const double d2 = dx * dx + dy * dy + dz * dz;
    if (d2 > r2) r2 = d2;
  }
  return std::sqrt(r2);
}

inline void childrenOf(const GlobeTile& t, std::vector<GlobeTile>& out){
  out.clear();
  const double midLon = t.midLonDeg();
  const double midLat = t.midLatDeg();
  const int L = t.id.level + 1;
  const int x2 = t.id.x * 2;
  const int y2 = t.id.y * 2;
  // SW, SE, NW, NE
  out.push_back({{L, x2,     y2    }, t.westDeg, t.southDeg, midLon,    midLat});
  out.push_back({{L, x2 + 1, y2    }, midLon,    t.southDeg, t.eastDeg, midLat});
  out.push_back({{L, x2,     y2 + 1}, t.westDeg, midLat,     midLon,    t.northDeg});
  out.push_back({{L, x2 + 1, y2 + 1}, midLon,    midLat,     t.eastDeg, t.northDeg});
}

} // namespace globe
