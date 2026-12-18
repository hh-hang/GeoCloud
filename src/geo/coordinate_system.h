#pragma once
#include <cstdint>
#include <string>

namespace geo {

// 内部约定（阶段 A）：
// - API 中经纬顺序：先经度后纬度（默认度）。
// - 仅三角辅助函数内使用弧度。
// - 长度单位为米。
// - ECEF：X 过格林尼治赤道，Z 指北极（类 ITRS/WGS84）。
// - ENU：椭球局部原点处的东/北/天。
// - 高程：椭球高 h，除非 VerticalDatum 另有说明。
// - 缺失 CRS 不得默认 WGS84；标 Unknown 并要求配置。
// - 人工垂向偏移标为 Offset，非 VerticalDatum::Orthometric。

enum class HorizontalCrs : std::uint8_t {
  Unknown = 0,
  Wgs84Geographic,   // EPSG:4326 经纬度
  Wgs84Ecef,         // EPSG:4978
  WebMercator,       // EPSG:3857（极地不安全）
  Cgcs2000Geographic,// EPSG:4490 — 基准用 ProjCrsTransform；无 PROJ 时仅椭球
  EpsgOther,
  Wkt
};

enum class VerticalDatum : std::uint8_t {
  Unknown = 0,
  Ellipsoidal,   // 椭球面以上高程
  Orthometric,   // 应用大地水准面模型时的正高
  Offset         // 显式人工偏差；非大地水准面变换
};

struct CrsDescriptor {
  HorizontalCrs horizontal = HorizontalCrs::Unknown;
  VerticalDatum vertical = VerticalDatum::Unknown;
  int epsg = 0;                 // 非 EPSG 键时为 0
  std::string wkt;              // 可选
  double verticalOffsetM = 0;   // 仅 vertical==Offset 时有意义
  bool hasHorizontal() const { return horizontal != HorizontalCrs::Unknown; }
};

} // namespace geo
