#pragma once
#include "color_query.h"
#include "../terrain/terrain_provider.h"
#include <string>

namespace imagery {

using LonLatBounds = terrain::LonLatBounds;

class ImageryProvider {
public:
  virtual ~ImageryProvider() = default;
  virtual std::string datasetId() const = 0;
  virtual LonLatBounds bounds() const = 0;
  virtual ColorQueryResult sampleColor(double lonDeg, double latDeg) const = 0;
  virtual ImageryResolutionInfo queryResolution(double lonDeg, double latDeg) const = 0;
};

} // namespace imagery
