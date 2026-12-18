#pragma once
#include "../terrain/terrain_provider.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace imagery {

enum class TileScheme : unsigned char {
  Xyz = 0, // OSM / Google / Esri MapServer tile row (y=0 at north)
  Tms = 1  // OSGeo TMS (y=0 at south)
};

struct TileId {
  int z = 0;
  int x = 0;
  int y = 0; // scheme-native y
};

inline int tileGridSize(int z){
  if (z < 0) return 0;
  if (z >= 30) return 1 << 30;
  return 1 << z;
}

inline int xyzToTmsY(int z, int yXyz){
  return tileGridSize(z) - 1 - yXyz;
}

inline int tmsToXyzY(int z, int yTms){
  return tileGridSize(z) - 1 - yTms;
}

inline int schemeToXyzY(TileScheme scheme, int z, int y){
  return scheme == TileScheme::Tms ? tmsToXyzY(z, y) : y;
}

inline int xyzToSchemeY(TileScheme scheme, int z, int yXyz){
  return scheme == TileScheme::Tms ? xyzToTmsY(z, yXyz) : yXyz;
}

// Web Mercator 奇点处钳制纬度。
inline double clampMercatorLat(double latDeg){
  constexpr double kMax = 85.05112878;
  return std::min(std::max(latDeg, -kMax), kMax);
}

inline TileId lonLatToTileXyz(double lonDeg, double latDeg, int z){
  TileId t;
  t.z = z;
  const int n = tileGridSize(z);
  if (n <= 0) return t;
  double lon = lonDeg;
  while (lon < -180.0) lon += 360.0;
  while (lon >= 180.0) lon -= 360.0;
  const double lat = clampMercatorLat(latDeg);
  t.x = static_cast<int>(std::floor((lon + 180.0) / 360.0 * n));
  const double latRad = lat * 0.017453292519943295769;
  const double mercY = std::log(std::tan(latRad) + 1.0 / std::cos(latRad));
  t.y = static_cast<int>(std::floor((1.0 - mercY / 3.14159265358979323846) / 2.0 * n));
  t.x = std::min(std::max(t.x, 0), n - 1);
  t.y = std::min(std::max(t.y, 0), n - 1);
  return t;
}

inline TileId lonLatToTile(double lonDeg, double latDeg, int z, TileScheme scheme){
  TileId t = lonLatToTileXyz(lonDeg, latDeg, z);
  t.y = xyzToSchemeY(scheme, z, t.y);
  return t;
}

// 覆盖经纬的 XYZ 瓦片内 [0,tileSize) 小数像素坐标。
inline void lonLatToTilePixelXyz(double lonDeg, double latDeg, int z, int tileSize,
                                 int& tileX, int& tileY, double& px, double& py){
  const int n = tileGridSize(z);
  double lon = lonDeg;
  while (lon < -180.0) lon += 360.0;
  while (lon >= 180.0) lon -= 360.0;
  const double lat = clampMercatorLat(latDeg);
  const double x = (lon + 180.0) / 360.0 * n;
  const double latRad = lat * 0.017453292519943295769;
  const double mercY = std::log(std::tan(latRad) + 1.0 / std::cos(latRad));
  const double y = (1.0 - mercY / 3.14159265358979323846) / 2.0 * n;
  tileX = static_cast<int>(std::floor(x));
  tileY = static_cast<int>(std::floor(y));
  tileX = std::min(std::max(tileX, 0), n - 1);
  tileY = std::min(std::max(tileY, 0), n - 1);
  px = (x - tileX) * tileSize;
  py = (y - tileY) * tileSize;
  px = std::min(std::max(px, 0.0), static_cast<double>(tileSize - 1));
  py = std::min(std::max(py, 0.0), static_cast<double>(tileSize - 1));
}

inline terrain::LonLatBounds tileBoundsXyz(int z, int x, int y){
  const int n = tileGridSize(z);
  terrain::LonLatBounds b;
  if (n <= 0) return b;
  b.westDeg = x / static_cast<double>(n) * 360.0 - 180.0;
  b.eastDeg = (x + 1) / static_cast<double>(n) * 360.0 - 180.0;
  auto latOf = [&](double ty){
    const double merc = 3.14159265358979323846 * (1.0 - 2.0 * ty / n);
    return std::atan(std::sinh(merc)) * 57.295779513082320876;
  };
  b.northDeg = latOf(y);
  b.southDeg = latOf(y + 1);
  return b;
}

inline double approxTileMeters(int z, double latDeg, int tileSize = 256){
  const double lat = clampMercatorLat(latDeg) * 0.017453292519943295769;
  const double earthCirc = 40075016.68557849 * std::cos(lat);
  const int n = tileGridSize(z);
  if (n <= 0 || tileSize <= 0) return 0;
  return earthCirc / (static_cast<double>(n) * tileSize);
}

inline std::string formatTilePath(const std::string& tmpl, int z, int x, int y){
  // 替换 {z}/{x}/{y}（及 ArcGIS {level}/{row}/{col}、WMTS 名）。
  auto replaceAll = [](std::string s, const std::string& a, const std::string& b){
    size_t pos = 0;
    while ((pos = s.find(a, pos)) != std::string::npos) {
      s.replace(pos, a.size(), b);
      pos += b.size();
    }
    return s;
  };
  std::string out = tmpl;
  const std::string zs = std::to_string(z);
  const std::string xs = std::to_string(x);
  const std::string ys = std::to_string(y);
  out = replaceAll(out, "{TileMatrix}", zs);
  out = replaceAll(out, "{TileCol}", xs);
  out = replaceAll(out, "{TileRow}", ys);
  out = replaceAll(out, "{level}", zs);
  out = replaceAll(out, "{row}", ys);
  out = replaceAll(out, "{col}", xs);
  out = replaceAll(out, "{z}", zs);
  out = replaceAll(out, "{x}", xs);
  out = replaceAll(out, "{y}", ys);
  return out;
}

} // namespace imagery
