#pragma once

// 轻量天文星历模块（基于 Jean Meeus《Astronomical Algorithms》与 USNO 低精度太阳/月球解析公式）
// 统一输入 UTC Unix 秒数，输出 WGS84 ECEF 单位方向向量与格林威治平恒星时（GMST，弧度）。

#include <array>
#include <cmath>

namespace geo {

struct CelestialState {
  std::array<double, 3> sunEcef{0.48, 0.42, 0.77};
  std::array<double, 3> moonEcef{-0.48, -0.42, -0.77};
  double gmstRad = 0.0;
  double julianDate = 2451545.0;
};

namespace detail {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;
constexpr double kDegToRad = kPi / 180.0;

inline double wrapDegrees(double deg) {
  double r = std::fmod(deg, 360.0);
  if (r < 0.0) r += 360.0;
  return r;
}

inline double wrapRadians(double rad) {
  double r = std::fmod(rad, kTwoPi);
  if (r < 0.0) r += kTwoPi;
  return r;
}

inline std::array<double, 3> normalize3(const std::array<double, 3>& v) {
  const double len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
  if (len <= 1e-12) return {1.0, 0.0, 0.0};
  return {v[0] / len, v[1] / len, v[2] / len};
}

inline std::array<double, 3> eciToEcef(const std::array<double, 3>& eci, double gmstRad) {
  const double c = std::cos(gmstRad);
  const double s = std::sin(gmstRad);
  // 地球相对惯性天球绕 +Z 轴自西向东旋转 gmstRad，故 ECI -> ECEF 为绕 +Z 旋转 -gmstRad
  return normalize3({
      c * eci[0] + s * eci[1],
      -s * eci[0] + c * eci[1],
      eci[2],
  });
}

} // namespace detail

inline double julianDateFromUnixSeconds(double unixSeconds) {
  return 2440587.5 + unixSeconds / 86400.0;
}

inline double gmstRadiansFromJulianDate(double julianDate) {
  const double d = julianDate - 2451545.0;
  const double t = d / 36525.0;
  const double deg = detail::wrapDegrees(
      280.46061837 + 360.98564736629 * d + 0.000387933 * t * t - (t * t * t) / 38710000.0);
  return deg * detail::kDegToRad;
}

inline CelestialState computeCelestialState(double unixSeconds) {
  CelestialState out{};
  out.julianDate = julianDateFromUnixSeconds(unixSeconds);
  const double d = out.julianDate - 2451545.0;
  out.gmstRad = gmstRadiansFromJulianDate(out.julianDate);

  // 1. 太阳地心黄道坐标 -> 赤道惯性系（ECI）-> WGS84 ECEF（精度约 0.01°）
  const double sunL = detail::wrapDegrees(280.460 + 0.9856474 * d);
  const double sunG = detail::wrapDegrees(357.528 + 0.9856003 * d) * detail::kDegToRad;
  const double sunLambda = (sunL + 1.915 * std::sin(sunG) + 0.020 * std::sin(2.0 * sunG)) * detail::kDegToRad;
  const double eps = (23.439 - 0.0000004 * d) * detail::kDegToRad;

  const std::array<double, 3> sunEci{
      std::cos(sunLambda),
      std::cos(eps) * std::sin(sunLambda),
      std::sin(eps) * std::sin(sunLambda),
  };
  out.sunEcef = detail::eciToEcef(sunEci, out.gmstRad);

  // 2. 月球低精度地心黄道坐标（Meeus / Paul Schlyter 简化项，精度约 0.3°）-> ECI -> ECEF
  const double moonL = detail::wrapDegrees(218.316 + 13.176396 * d);
  const double moonM = detail::wrapDegrees(134.963 + 13.064993 * d) * detail::kDegToRad;
  const double moonF = detail::wrapDegrees(93.272 + 13.229350 * d) * detail::kDegToRad;
  const double moonD = detail::wrapDegrees(297.850 + 12.190749 * d) * detail::kDegToRad;

  const double moonLon = (moonL + 6.289 * std::sin(moonM)
      + 1.274 * std::sin(2.0 * moonD - moonM)
      + 0.658 * std::sin(2.0 * moonD)
      + 0.214 * std::sin(2.0 * moonM)
      - 0.186 * std::sin(sunG)) * detail::kDegToRad;
  const double moonLat = (5.128 * std::sin(moonF)
      + 0.281 * std::sin(moonM + moonF)
      + 0.278 * std::sin(moonM - moonF)) * detail::kDegToRad;

  const double cosLat = std::cos(moonLat);
  const double xEcl = cosLat * std::cos(moonLon);
  const double yEcl = cosLat * std::sin(moonLon);
  const double zEcl = std::sin(moonLat);
  const std::array<double, 3> moonEci{
      xEcl,
      yEcl * std::cos(eps) - zEcl * std::sin(eps),
      yEcl * std::sin(eps) + zEcl * std::cos(eps),
  };
  out.moonEcef = detail::eciToEcef(moonEci, out.gmstRad);

  return out;
}

} // namespace geo
