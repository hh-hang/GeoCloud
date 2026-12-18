#include "../src/tileset/tileset_json.h"
#include "../src/tileset/sse_selector.h"
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <unordered_set>

// Prove SW vs NE vs midpoint travel eyes change demand set on the operator tileset.
int main(){
  const char* path = std::getenv("GEOCLOUD_TILESET");
  if (!path || !*path) {
    std::cout << "[PHASED TRAVEL SELECT] SKIP: set GEOCLOUD_TILESET to an operator tileset\n";
    return 77;
  }
  if (!std::filesystem::is_regular_file(path)) {
    std::cerr << "[PHASED TRAVEL SELECT] FAIL: configured tileset does not exist\n";
    return 1;
  }
  tileset::LoadOptions opt; opt.maxNodes = 5000; opt.maxExternalDepth = 1; opt.expandExternal = true;
  auto ts = tileset::loadTilesetJson(path, opt);
  tileset::ViewParams sw; sw.eye = {-250, -430, 80}; sw.forward = {0.55, 0.83, -0.08};
  sw.widthPx = 1280; sw.heightPx = 720; sw.vfovDeg = 45; sw.sseThreshold = 16; sw.maxInterestDistance = 320;
  tileset::ViewParams ne = sw; ne.eye = {220, 410, 80}; ne.forward = {-0.55, -0.83, -0.08};
  tileset::ViewParams mid = sw; mid.eye = {-15, -10, 80}; mid.forward = {0, 1, -0.05};
  // Orbit-like eye near SW content center (what remounted bbox orbit used to produce).
  tileset::ViewParams orbit = sw; orbit.eye = {-246, -174, 120}; orbit.forward = {0.2, 0.2, -1};

  std::unordered_set<std::string> ready;
  auto keys = [&](const tileset::SelectResult& s) {
    std::unordered_set<std::string> out;
    for (auto& d : s.demand) if (d && !d->contentUri.empty()) out.insert(d->contentUri);
    return out;
  };
  auto a = tileset::selectTiles(ts, sw, ready);
  auto b = tileset::selectTiles(ts, ne, ready);
  auto m = tileset::selectTiles(ts, mid, ready);
  auto o = tileset::selectTiles(ts, orbit, ready);
  auto ka = keys(a), kb = keys(b), km = keys(m), ko = keys(o);
  std::cout << "[PHASED TRAVEL SELECT] swDemand=" << a.demand.size()
            << " neDemand=" << b.demand.size()
            << " midDemand=" << m.demand.size()
            << " orbitDemand=" << o.demand.size() << "\n";
  if (ka == kb) {
    std::cerr << "FAIL SW and NE demand sets identical\n";
    return 1;
  }
  if (a.demand.size() <= 1 || b.demand.size() <= 1) {
    std::cerr << "FAIL expected exploratory eyes to demand >1 tiles\n";
    return 1;
  }
  // Midpoint / travel should not be identical to both poles.
  if (km == ka && km == kb) {
    std::cerr << "FAIL midpoint demand collapsed to both poles\n";
    return 1;
  }
  std::cout << "[PHASED TRAVEL SELECT] PASS diverge sw/ne/mid orbitDemand=" << o.demand.size() << "\n";
  return 0;
}
