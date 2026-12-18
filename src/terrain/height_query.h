#pragma once
#include "../geo/coordinate_system.h"
#include <string>

namespace terrain {

// 精度标签：仅算法/采样类 — 非测量级声称。
enum class HeightStatus : unsigned char {
  Ok = 0,
  OutOfBounds,
  NoData,
  Unavailable
};

enum class HeightSourceKind : unsigned char {
  Unknown = 0,
  EllipsoidFallback,   // h=0 on reference ellipsoid (or configured offset)
  GridCell,            // nearest grid sample (CSV/raster cell)
  GridBilinear,        // bilinear from DEM/grid (NOT native DEM "exact")
  QuantizedMesh,       // reserved
  GeoTiff              // reserved (GDAL)
};

struct HeightQueryResult {
  HeightStatus status = HeightStatus::Unavailable;
  HeightSourceKind source = HeightSourceKind::Unknown;
  double heightM = 0;                 // ellipsoidal height unless vertical says otherwise
  geo::VerticalDatum vertical = geo::VerticalDatum::Ellipsoidal;
  double resolutionM = 0;             // approx source spacing at sample (0 if unknown)
  std::string datasetId;
};

struct TerrainResolutionInfo {
  bool ok = false;
  double cellSizeLonDeg = 0;
  double cellSizeLatDeg = 0;
  double approxMeters = 0;
  std::string datasetId;
};

} // namespace terrain
