#pragma once
#include "globe_tile.h"
#include <cmath>

namespace globe {

// Conservative ellipsoidal horizon test (spherical occluder approximation).
// If unsure, returns false (do NOT cull) — prefer false negatives over holes.

inline bool pointVisibleOverSphere(const geo::Ecef& eye,
                                   const geo::Ecef& p,
                                   double occluderRadius){
  const double eyeMag2 = eye.x * eye.x + eye.y * eye.y + eye.z * eye.z;
  const double R2 = occluderRadius * occluderRadius;
  if (eyeMag2 <= R2 * 1.0001) {
    // Camera inside/near surface: never horizon-cull.
    return true;
  }
  // For |P|~R, P is on the visible side of the limb if eye·P >= R^2.
  const double ep = eye.x * p.x + eye.y * p.y + eye.z * p.z;
  return ep >= R2;
}

// 仅当整瓦片安全位于地平线下时为真。
inline bool shouldHorizonCull(const GlobeTile& t,
                              const geo::Ecef& eye,
                              const geo::Ellipsoid& ell = geo::kWgs84){
  // Shrink occluder slightly so we keep borderline tiles (conservative).
  const double R = ell.a * 0.992;
  const double samples[5][2] = {
    {t.westDeg, t.southDeg},
    {t.eastDeg, t.southDeg},
    {t.westDeg, t.northDeg},
    {t.eastDeg, t.northDeg},
    {t.midLonDeg(), t.midLatDeg()}
  };
  for (const auto& s : samples) {
    const geo::Ecef p = surfacePoint(s[0], s[1], ell);
    if (pointVisibleOverSphere(eye, p, R)) {
      return false; // at least one sample visible -> keep
    }
  }
  // Also keep if eye is very close to the tile (near-ground).
  const geo::Ecef c = tileCenterEcef(t, ell);
  const double dx = c.x - eye.x, dy = c.y - eye.y, dz = c.z - eye.z;
  const double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
  if (dist < geometricErrorMeters(t, ell) * 2.0 + 5000.0) {
    return false;
  }
  return true;
}

} // namespace globe
