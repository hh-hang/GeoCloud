#pragma once
#include "globe_tile.h"
#include "horizon_culling.h"
#include "../geo/camera_relative_origin.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace globe {

struct GlobeView {
  geo::Ecef eyeEcef{};
  int heightPx = 720;
  int widthPx = 1280;
  double vfovDeg = 60;
  double sseThreshold = 16; // 像素
  int maxLevel = 12;
  int maxTiles = 256;
};

inline double screenSpaceError(double geometricErrorM, double distanceM, const GlobeView& v){
  if (distanceM <= 1e-3) return 1e12;
  const double vfov = geo::degToRad(v.vfovDeg);
  return geometricErrorM * static_cast<double>(v.heightPx) /
         (distanceM * 2.0 * std::tan(vfov * 0.5));
}

struct GlobeSelectResult {
  std::vector<GlobeTile> visible;
  int visited = 0;
  int horizonCulled = 0;
  int refined = 0;
};

// 椭球面地球选择（无 DEM）。地理四叉树 + SSE + 保守地平线剔除。
inline GlobeSelectResult selectGlobeTiles(const GlobeView& view,
                                          const geo::Ellipsoid& ell = geo::kWgs84){
  GlobeSelectResult out;
  std::vector<GlobeTile> stack;
  stack.push_back(rootTile());

  while (!stack.empty() && static_cast<int>(out.visible.size()) < view.maxTiles) {
    GlobeTile t = stack.back();
    stack.pop_back();
    ++out.visited;

    if (shouldHorizonCull(t, view.eyeEcef, ell)) {
      ++out.horizonCulled;
      continue;
    }

    const geo::Ecef c = tileCenterEcef(t, ell);
    const double dx = c.x - view.eyeEcef.x;
    const double dy = c.y - view.eyeEcef.y;
    const double dz = c.z - view.eyeEcef.z;
    double dist = std::sqrt(dx * dx + dy * dy + dz * dz);
    dist = std::max(1.0, dist - tileBoundRadiusMeters(t, ell) * 0.25);

    const double ge = geometricErrorMeters(t, ell);
    const double sse = screenSpaceError(ge, dist, view);
    const bool canRefine = t.id.level < view.maxLevel;

    if (sse > view.sseThreshold && canRefine) {
      std::vector<GlobeTile> kids;
      childrenOf(t, kids);
      // 逆序压栈使西南先处理（较稳定）。
      for (int i = static_cast<int>(kids.size()) - 1; i >= 0; --i) {
        stack.push_back(kids[static_cast<size_t>(i)]);
      }
      ++out.refined;
    } else {
      out.visible.push_back(t);
    }
  }

  return out;
}

inline GlobeView viewFromLonLatHeight(const geo::LonLatHeight& eye,
                                      int heightPx = 720,
                                      double sseThreshold = 16){
  GlobeView v;
  v.eyeEcef = geo::lonLatHeightToEcef(eye);
  v.heightPx = heightPx;
  v.sseThreshold = sseThreshold;
  return v;
}

} // namespace globe
