#pragma once
#include <cmath>

namespace geo {

// 参考椭球。仅 double 精度。
// WGS84 = EPSG:7030。CGCS2000 用 GRS80（EPSG:7019）：a=6378137，
// f=1/298.257222101。地理经纬 CRS：EPSG:4326（WGS84）、
// EPSG:4490（CGCS2000）。完整基准格网变换后续需 PROJ。
struct Ellipsoid {
  double a = 6378137.0;                 // 长半轴（米）
  double f = 1.0 / 298.257223563;       // 扁率
  double b() const { return a * (1.0 - f); }
  double e2() const { return f * (2.0 - f); } // 第一偏心率平方
};

inline constexpr Ellipsoid kWgs84{6378137.0, 1.0 / 298.257223563};
inline constexpr Ellipsoid kGrs80{6378137.0, 1.0 / 298.257222101};
inline constexpr Ellipsoid kCgcs2000 = kGrs80;

} // namespace geo
