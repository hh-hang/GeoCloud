#include "vector/clamp.h"
#include "vector/geojson.h"
#include "vector/polygon_fill.h"
#include "vector/vector_vsg.h"
#include "geo/camera_relative_origin.h"
#include "terrain/csv_height_grid.h"
#include "terrain/terrain_engine.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

static int gFails = 0;
static void expect(bool ok, const char* name){
  if (!ok) { std::printf("[FAIL] %s\n", name); ++gFails; }
  else std::printf("[PASS] %s\n", name);
}

static std::string findAsset(const char* argv0, const char* relUnderAssets){
  namespace fs = std::filesystem;
  std::vector<fs::path> candidates;
  if (argv0) {
    fs::path base = fs::absolute(fs::path(argv0)).parent_path();
    candidates.push_back(base / ".." / ".." / "assets" / relUnderAssets);
  }
  candidates.push_back(fs::current_path() / "assets" / relUnderAssets);
  for (const auto& c : candidates) {
    std::error_code ec;
    auto canon = fs::weakly_canonical(c, ec);
    if (!ec && fs::exists(canon)) return canon.string();
  }
  return {};
}

int main(int argc, char** argv){
  using namespace vector;
  using namespace terrain;

  const char* argv0 = argc > 0 ? argv[0] : nullptr;
  const std::string demPath = findAsset(argv0, "demo/dem.csv");
  const std::string gjPath = findAsset(argv0, "demo/vectors/demo.geojson");
  expect(!demPath.empty(), "dem-csv-found");
  expect(!gjPath.empty(), "geojson-found");
  if (demPath.empty() || gjPath.empty()) {
    std::printf("[GEOCLOUD VECTOR] FAIL (missing fixtures)\n");
    return 1;
  }

  LonLatBounds demB{112.937, 28.227, 112.943, 28.233};
  auto dem = std::make_shared<CsvHeightGrid>(CsvHeightGrid::loadFile(demPath, demB, "geocloud-demo-dem"));
  TerrainEngine terrain;
  terrain.addProvider(dem);

  GeoJsonLoadResult loaded;
  try {
    loaded = loadGeoJsonFile(gjPath);
  } catch (const std::exception& e) {
    std::printf("[FAIL] geojson-parse: %s\n", e.what());
    std::printf("[GEOCLOUD VECTOR] FAIL\n");
    return 1;
  }
  expect(loaded.features.size() >= 3, "features-ge3");
  expect(loaded.skipped == 0, "skipped-zero");

  size_t nPoint = 0, nLine = 0, nPoly = 0;
  for (const auto& f : loaded.features) {
    if (f.kind == GeomKind::Point) ++nPoint;
    else if (f.kind == GeomKind::LineString) ++nLine;
    else if (f.kind == GeomKind::Polygon) ++nPoly;
  }
  expect(nPoint >= 1 && nLine >= 1 && nPoly >= 1, "kinds-point-line-poly");

  ClampOptions copt;
  copt.densifyM = 25.0;
  copt.liftM = 1.0;
  const auto clamped = clampToTerrain(loaded.features, terrain, copt);
  expect(clamped.features.size() == loaded.features.size(), "clamp-count");
  expect(clamped.fallbackVertices == 0, "clamp-no-fallback");

  // Known center point [112.940, 28.230] → DEM ~32 m + lift 1.
  const auto demCenter = terrain.sampleHeight(112.940, 28.230);
  expect(demCenter.status == HeightStatus::Ok, "dem-center-ok");
  bool pointHeightOk = false;
  for (const auto& f : clamped.features) {
    if (f.kind != GeomKind::Point || f.rings.empty() || f.rings[0].empty()) continue;
    const auto& p = f.rings[0][0];
    if (std::fabs(p.lonDeg - 112.940) < 1e-9 && std::fabs(p.latDeg - 28.230) < 1e-9) {
      pointHeightOk = std::fabs(p.h - (demCenter.heightM + copt.liftM)) < 1e-6;
      std::printf("[INFO] point h=%.6f dem+lift=%.6f\n", p.h, demCenter.heightM + copt.liftM);
      break;
    }
  }
  expect(pointHeightOk, "point-clamped-dem-plus-lift");

  // Line densify should add vertices beyond the 2 endpoints.
  bool lineDensified = false;
  for (const auto& f : clamped.features) {
    if (f.kind != GeomKind::LineString || f.rings.empty()) continue;
    lineDensified = f.rings[0].size() > 2;
    std::printf("[INFO] line verts=%zu\n", f.rings[0].size());
    break;
  }
  expect(lineDensified, "line-densified");

  // E5 polygon fill (earcut) with hole: triangles > 0 and area < solid outer.
  {
    const ClampedFeature* poly = nullptr;
    for (const auto& f : clamped.features) {
      if (f.kind == GeomKind::Polygon && f.rings.size() >= 2) { poly = &f; break; }
    }
    expect(poly != nullptr, "poly-with-hole");
    if (poly) {
      const auto filled = triangulatePolygonFill(*poly);
      expect(filled.indices.size() >= 3, "fill-tris");
      expect(filled.areaM2 > 1000.0, "fill-area-gt1000");
      auto solidRings = poly->rings;
      solidRings.resize(1);
      const auto solid = triangulatePolygonFill(solidRings);
      std::printf("[INFO] fill area=%.1f solid=%.1f tris=%zu\n",
                  filled.areaM2, solid.areaM2, filled.indices.size() / 3);
      expect(solid.areaM2 > filled.areaM2 + 100.0, "hole-reduces-area");
    }
  }

  geo::CameraRelativeOrigin origin;
  origin.setFromLonLatHeight({112.940, 28.230, demCenter.heightM});
  auto root = buildVectorVsgNode(clamped.features, origin);
  expect(!!root, "vsg-root-nonnull");
  if (root) {
    auto* g = dynamic_cast<vsg::Group*>(root.get());
    expect(g && !g->children.empty(), "vsg-children-nonempty");
  }

  // RTC 精度校验：即使地球原点在 (0°, 0°) 距要素上万公里，顶点仍应落在各要素 MatrixTransform 局部原点附近。
  {
    geo::CameraRelativeOrigin farOrigin;
    farOrigin.setFromLonLatHeight({0.0, 0.0, 0.0});
    auto farRoot = buildVectorVsgNode(clamped.features, farOrigin);
    auto* g = dynamic_cast<vsg::Group*>(farRoot.get());
    expect(g && !g->children.empty(), "rtc-children-nonempty");
    if (g) {
      bool allRtc = true;
      for (const auto& child : g->children) {
        auto* mt = dynamic_cast<vsg::MatrixTransform*>(child.get());
        if (!mt) { allRtc = false; break; }
        const vsg::dvec3 t{mt->matrix[3][0], mt->matrix[3][1], mt->matrix[3][2]};
        if (vsg::length(t) < 1.0e6) { allRtc = false; break; }
        vsg::ComputeBounds localBounds;
        for (const auto& inner : mt->children) inner->accept(localBounds);
        if (!localBounds.bounds.valid()) { allRtc = false; break; }
        const vsg::dvec3 localCenter = (localBounds.bounds.min + localBounds.bounds.max) * 0.5;
        if (vsg::length(localCenter) > 5.0e4) { allRtc = false; break; }
      }
      expect(allRtc, "rtc-double-xform-and-small-local-verts");
    }
  }

  {
    const char* raw = R"({
      "type":"FeatureCollection",
      "features":[
        {"type":"Feature","id":"z","properties":{"name":"设备","count":2,"ok":true},
         "geometry":{"type":"Point","coordinates":[112.94,28.23,41.5]}},
        {"type":"Feature","id":"multi","properties":{"name":"parts"},
         "geometry":{"type":"MultiPolygon","coordinates":[
           [[[112.93,28.22],[112.94,28.22],[112.94,28.23],[112.93,28.22]]],
           [[[113.0,28.3],[113.1,28.3],[113.1,28.4],[113.0,28.3]]]
         ]}},
        {"type":"Feature","id":"hole","properties":{"code":"A"},
         "geometry":{"type":"Polygon","coordinates":[
           [[112.9,28.2],[113.0,28.2],[113.0,28.3],[112.9,28.2]],
           [[112.94,28.24],[112.96,28.24],[112.96,28.26],[112.94,28.24]]
         ]}},
        {"type":"Feature","id":"empty","properties":{},"geometry":null},
        {"type":"Feature","id":"bad","properties":{},"geometry":{"type":"Point","coordinates":[999,28]}}
      ]
    })";
    auto loadedMore = loadGeoJsonString(raw);
    const VectorFeature* z = nullptr;
    int parts = 0;
    const VectorFeature* hole = nullptr;
    for (const auto& f : loadedMore.features) {
      if (f.featureId == "z") z = &f;
      if (f.featureId == "multi") ++parts;
      if (f.featureId == "hole") hole = &f;
    }
    expect(z && z->rings[0][0].h == 41.5, "geojson-keeps-z");
    expect(z && z->properties.value("count", 0) == 2 && z->properties.value("ok", false) == true, "geojson-typed-properties");
    expect(parts == 2, "geojson-multipolygon-parts");
    expect(hole && hole->rings.size() == 2, "geojson-keeps-hole");
    bool sawNull = false, sawInvalid = false;
    for (const auto& d : loadedMore.diagnostics) {
      if (d.code == "null-geometry") sawNull = true;
      if (d.code == "invalid-coordinates") sawInvalid = true;
    }
    expect(sawNull && sawInvalid, "geojson-diagnostics");
    expect(loadedMore.skipped >= 2, "geojson-skip-count");
  }

  if (gFails) {
    std::printf("[GEOCLOUD VECTOR] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD VECTOR] PASS\n");
  return 0;
}
