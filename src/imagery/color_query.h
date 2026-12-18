#pragma once
#include "../geo/coordinate_system.h"
#include <cstdint>
#include <string>

namespace imagery {

enum class ColorStatus : unsigned char {
  Ok = 0,
  OutOfBounds,
  NoData,
  Unavailable
};

enum class ColorSourceKind : unsigned char {
  Unknown = 0,
  GeoTiff,       // GDAL raster sample (bilinear)
  TileXyz,       // slippy XYZ / Esri REST MapServer tiles
  TileTms,       // OSGeo TMS (Y flipped)
  Wmts,          // WMTS tile template (e.g. Esri GoogleMapsCompatible)
  SolidFallback  // configured solid RGBA when no coverage
};

struct Rgba8 {
  std::uint8_t r = 0, g = 0, b = 0, a = 255;
};

struct ColorQueryResult {
  ColorStatus status = ColorStatus::Unavailable;
  ColorSourceKind source = ColorSourceKind::Unknown;
  Rgba8 rgba{};
  double resolutionM = 0;
  std::string datasetId;
  geo::HorizontalCrs crs = geo::HorizontalCrs::Unknown;
};

struct ImageryResolutionInfo {
  bool ok = false;
  double cellSizeLonDeg = 0;
  double cellSizeLatDeg = 0;
  double approxMeters = 0;
  std::string datasetId;
};

} // namespace imagery
