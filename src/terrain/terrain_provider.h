#pragma once
#include "height_query.h"
#include <string>

namespace terrain {

struct LonLatBounds {
  double westDeg = 0, southDeg = 0, eastDeg = 0, northDeg = 0;
  bool valid() const { return westDeg < eastDeg && southDeg < northDeg; }
  bool contains(double lonDeg, double latDeg) const {
    return lonDeg >= westDeg && lonDeg <= eastDeg && latDeg >= southDeg && latDeg <= northDeg;
  }
};

class TerrainProvider {
public:
  virtual ~TerrainProvider() = default;
  virtual std::string datasetId() const = 0;
  virtual LonLatBounds bounds() const = 0;
  virtual HeightQueryResult sampleHeight(double lonDeg, double latDeg) const = 0;
  virtual TerrainResolutionInfo queryResolution(double lonDeg, double latDeg) const = 0;
};

} // namespace terrain
