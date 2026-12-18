#pragma once
#include "../geo/camera_relative_origin.h"
#include "tileset_types.h"
#include <vsg/all.h>
#include <array>
#include <cmath>

namespace tileset {

// 3D Tiles column-major 4x4 -> vsg::dmat4 (also column-major).
inline vsg::dmat4 columnMajorToDmat4(const std::array<double, 16>& m){
  return vsg::dmat4(
    m[0], m[1], m[2], m[3],
    m[4], m[5], m[6], m[7],
    m[8], m[9], m[10], m[11],
    m[12], m[13], m[14], m[15]
  );
}

// 映射 tileset 局部（ENU / glTF）-> 相机相对米：
//   p_rel = (p_ecef - origin) = T(-origin) * rootTransform * p_local
inline vsg::dmat4 tilesetRootToCameraRelative(const std::array<double, 16>& rootTransform,
                                              const geo::Ecef& origin){
  const vsg::dmat4 toEcef = columnMajorToDmat4(rootTransform);
  const vsg::dmat4 toRel = vsg::translate(-origin.x, -origin.y, -origin.z);
  return toRel * toEcef;
}

inline geo::Ecef tilesetRootEcef(const Tileset& ts){
  if (!ts.hasRootTransform) return {};
  return { ts.rootTransform[12], ts.rootTransform[13], ts.rootTransform[14] };
}

inline double ecefDistance(const geo::Ecef& a, const geo::Ecef& b){
  const double dx = a.x - b.x, dy = a.y - b.y, dz = a.z - b.z;
  return std::sqrt(dx * dx + dy * dy + dz * dz);
}

} // namespace tileset
