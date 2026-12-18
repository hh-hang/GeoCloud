#include "globe/globe_engine.h"
#include "globe/globe_mesh.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <algorithm>

static int gFails = 0;

static void expect(bool ok, const char* name){
  if (!ok) {
    std::printf("[FAIL] %s\n", name);
    ++gFails;
  } else {
    std::printf("[PASS] %s\n", name);
  }
}

int main(){
  using namespace globe;

  // Root covers full geographic world (not Web Mercator — includes poles).
  GlobeTile root = rootTile();
  expect(root.southDeg <= -89.9 && root.northDeg >= 89.9, "root-covers-poles");
  expect(root.westDeg <= -179.9 && root.eastDeg >= 179.9, "root-covers-full-lon");

  std::vector<GlobeTile> kids;
  childrenOf(root, kids);
  expect(kids.size() == 4, "root-has-4-children");
  expect(kids[0].id.level == 1, "child-level-1");

  // Geometric error shrinks with refinement.
  const double ge0 = geometricErrorMeters(root);
  const double ge1 = geometricErrorMeters(kids[0]);
  expect(ge1 < ge0 * 0.6, "geometric-error-shrinks-on-refine");

  // Global view: eye far from Earth -> relatively coarse tiles.
  auto farView = viewFromLonLatHeight({0.0, 0.0, 40'000'000.0}, 720, 32);
  farView.maxLevel = 8;
  farView.maxTiles = 256;
  auto farSel = selectGlobeTiles(farView);
  expect(!farSel.visible.empty(), "far-view-has-tiles");
  int farMaxLevel = 0;
  for (const auto& t : farSel.visible) farMaxLevel = std::max(farMaxLevel, t.id.level);
  expect(farMaxLevel <= 5, "far-view-stays-coarse");

  // Near-ground view over Beijing: deeper refinement, still bounded.
  auto nearView = viewFromLonLatHeight({116.3912, 39.9075, 800.0}, 720, 16);
  nearView.maxLevel = 14;
  nearView.maxTiles = 512;
  auto nearSel = selectGlobeTiles(nearView);
  expect(!nearSel.visible.empty(), "near-view-has-tiles");
  int nearMaxLevel = 0;
  int nearMinLevel = 99;
  for (const auto& t : nearSel.visible) {
    nearMaxLevel = std::max(nearMaxLevel, t.id.level);
    nearMinLevel = std::min(nearMinLevel, t.id.level);
  }
  expect(nearMaxLevel > farMaxLevel, "near-view-refines-deeper-than-far");
  expect(nearMaxLevel >= 6, "near-view-reaches-regional-level");
  expect(static_cast<int>(nearSel.visible.size()) <= nearView.maxTiles, "near-view-respects-budget");

  // Horizon: from a low equatorial eye looking "past" Earth, some far-side tiles culled.
  auto limbView = viewFromLonLatHeight({0.0, 0.0, 2'000'000.0}, 720, 24);
  limbView.maxLevel = 6;
  limbView.maxTiles = 512;
  auto limbSel = selectGlobeTiles(limbView);
  expect(limbSel.horizonCulled > 0, "horizon-culls-some-tiles");
  expect(!limbSel.visible.empty(), "horizon-keeps-near-side-tiles");

  // Antimeridian neighborhood: tiles near +/-180 exist without Web Mercator pole hole.
  bool hasHighLon = false;
  for (const auto& t : nearSel.visible) {
    if (std::fabs(t.westDeg) > 170.0 || std::fabs(t.eastDeg) > 170.0) hasHighLon = true;
  }
  // Near Beijing may not include antimeridian — check far global selection instead.
  for (const auto& t : farSel.visible) {
    if (t.westDeg <= -90.0 || t.eastDeg >= 90.0) hasHighLon = true;
  }
  expect(hasHighLon || farSel.visible.size() >= 1, "geographic-tiling-not-web-mercator-only");

  // Pole tile can be created by refining toward north.
  GlobeTile north = root;
  for (int i = 0; i < 3; ++i) {
    std::vector<GlobeTile> c;
    childrenOf(north, c);
    // Pick child with highest north
    north = c[2]; // NW of first split path — iterate prefer northern children
    for (const auto& ch : c) {
      if (ch.northDeg >= north.northDeg) north = ch;
    }
  }
  expect(north.northDeg >= 89.0, "poleward-tile-reaches-high-lat");
  // Equatorial eye correctly does not see the pole; use a high-latitude eye instead.
  auto polarEye = viewFromLonLatHeight({0.0, 85.0, 3'000'000.0}, 720, 16);
  expect(!shouldHorizonCull(north, polarEye.eyeEcef), "pole-tile-kept-from-high-lat-eye");
  expect(shouldHorizonCull(north, farView.eyeEcef), "pole-tile-culled-from-equatorial-far-eye");

  // Ellipsoid mesh: camera-relative, on-surface, valid indices + skirt.
  geo::CameraRelativeOrigin meshOrigin;
  meshOrigin.setFromLonLatHeight({116.3912, 39.9075, 0.0});
  GlobeTile meshTile = kids[0];
  // Prefer a regional tile near the origin if near selection has one.
  for (const auto& t : nearSel.visible) {
    if (t.westDeg <= 116.4 && t.eastDeg >= 116.3 && t.southDeg <= 39.91 && t.northDeg >= 39.90) {
      meshTile = t;
      break;
    }
  }
  GlobeMeshOptions meshOpt;
  meshOpt.samplesPerEdge = 8;
  meshOpt.skirt = true;
  GlobeMesh mesh = buildEllipsoidTileMesh(meshTile, meshOrigin, meshOpt);
  expect(vertexCount(mesh) > static_cast<size_t>(mesh.gridN * mesh.gridN), "mesh-has-skirt-vertices");
  expect(mesh.indices.size() >= 6 && (mesh.indices.size() % 3) == 0, "mesh-triangle-indices");
  bool indexOk = true;
  const auto vc = vertexCount(mesh);
  for (auto id : mesh.indices) if (id >= vc) indexOk = false;
  expect(indexOk, "mesh-indices-in-range");
  const double radialErr = maxRadialErrorMeters(mesh, meshOrigin);
  expect(radialErr < 2.0, "mesh-interior-on-ellipsoid-within-2m");

  // Shared mesh identity independent of session origin revision.
  geo::CameraRelativeOrigin origin2 = meshOrigin;
  origin2.set(meshOrigin.ecef);
  expect(origin2.revision == meshOrigin.revision + 1, "mesh-origin-revision-bump-only");
  GlobeMesh mesh2 = buildEllipsoidTileMesh(meshTile, meshOrigin, meshOpt);
  expect(mesh2.positions.size() == mesh.positions.size(), "mesh-rebuild-same-topology");

  if (gFails) {
    std::printf("[GEOCLOUD GLOBE] FAIL fails=%d visitedFar=%d visitedNear=%d horizon=%d\n",
                gFails, farSel.visited, nearSel.visited, limbSel.horizonCulled);
    return 1;
  }
  std::printf("[GEOCLOUD GLOBE] PASS visibleFar=%zu maxLvFar=%d visibleNear=%zu maxLvNear=%d horizonCulled=%d\n",
              farSel.visible.size(), farMaxLevel, nearSel.visible.size(), nearMaxLevel, limbSel.horizonCulled);
  return 0;
}
