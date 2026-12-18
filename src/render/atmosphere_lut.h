#pragma once
#include "atmosphere.h"

namespace geocloud {

inline constexpr double kAtmPi = 3.14159265358979323846;
inline constexpr double kAtmRBottom = 6371000.0;
inline constexpr double kAtmRTop = 6471000.0;
inline constexpr double kAtmWgsA = 6378137.0;
inline constexpr double kAtmWgsB = 6356752.314245179;

struct AtmVec3d {
  double x = 0.0, y = 0.0, z = 0.0;
};

const vsg::ref_ptr<vsg::vec4Array2D>& cachedTransmittanceLut();
const vsg::ref_ptr<vsg::vec4Array2D>& cachedMultiScatLut();
const vsg::ref_ptr<vsg::ubyteArray3D>& cachedCloudNoise();
const vsg::ref_ptr<vsg::ubvec4Array2D>& cachedCloudWeather2D();
AtmVec3d lookupTransmittance(const vsg::vec4Array2D& lut, double r, double mu);

} // namespace geocloud
