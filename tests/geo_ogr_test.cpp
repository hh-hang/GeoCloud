#include "vector/clamp.h"
#include "vector/ogr_load.h"
#include "terrain/csv_height_grid.h"
#include "terrain/terrain_engine.h"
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
#if !defined(GEOCLOUD_HAS_GDAL) || !GEOCLOUD_HAS_GDAL
  std::printf("[SKIP] GEOCLOUD_HAS_GDAL not set\n");
  std::printf("[GEOCLOUD OGR] PASS (skipped-no-gdal)\n");
  return 0;
#else
  using namespace vector;
  using namespace terrain;

  const char* argv0 = argc > 0 ? argv[0] : nullptr;
  const std::string demPath = findAsset(argv0, "demo/dem.csv");
  expect(!demPath.empty(), "dem-found");

  // Prefer GPKG; else shapefile dir (merge 3 layers); else OGR-written GeoJSON.
  const std::string gpkg = findAsset(argv0, "demo/vectors/demo.gpkg");
  const std::string shpPts = findAsset(argv0, "demo/vectors/demo_ogr/points.shp");
  const std::string ogrGj = findAsset(argv0, "demo/vectors/demo_ogr.geojson");
  expect(!gpkg.empty() || !shpPts.empty() || !ogrGj.empty(), "ogr-fixture-found");
  if (demPath.empty() || (gpkg.empty() && shpPts.empty() && ogrGj.empty())) {
    std::printf("[GEOCLOUD OGR] FAIL (missing fixtures)\n");
    return 1;
  }

  GeoJsonLoadResult loaded;
  try {
    if (!gpkg.empty()) {
      std::printf("[INFO] fixture=%s\n", gpkg.c_str());
      loaded = loadOgrVector(gpkg);
    } else if (!shpPts.empty()) {
      namespace fs = std::filesystem;
      const fs::path dir = fs::path(shpPts).parent_path();
      std::printf("[INFO] fixture-dir=%s\n", dir.string().c_str());
      for (const char* name : {"points.shp", "lines.shp", "polys.shp"}) {
        auto part = loadOgrVector((dir / name).string());
        loaded.skipped += part.skipped;
        for (auto& f : part.features) loaded.features.push_back(std::move(f));
      }
    } else {
      std::printf("[INFO] fixture=%s\n", ogrGj.c_str());
      loaded = loadOgrVector(ogrGj);
    }
  } catch (const std::exception& e) {
    std::printf("[FAIL] ogr-load: %s\n", e.what());
    std::printf("[GEOCLOUD OGR] FAIL\n");
    return 1;
  }

  expect(loaded.features.size() >= 3, "features-ge3");
  expect(loaded.skipped == 0, "skipped-zero");
  size_t nP = 0, nL = 0, nY = 0;
  for (const auto& f : loaded.features) {
    if (f.kind == GeomKind::Point) ++nP;
    else if (f.kind == GeomKind::LineString) ++nL;
    else if (f.kind == GeomKind::Polygon) ++nY;
  }
  expect(nP >= 1 && nL >= 1 && nY >= 1, "kinds-all");
  bool named = false;
  for (const auto& f : loaded.features) if (f.name.find("ogr-") == 0) named = true;
  expect(named, "name-field");

  LonLatBounds demB{112.937, 28.227, 112.943, 28.233};
  auto dem = std::make_shared<CsvHeightGrid>(CsvHeightGrid::loadFile(demPath, demB, "geocloud-demo-dem"));
  TerrainEngine terrain;
  terrain.addProvider(dem);
  const auto clamped = clampToTerrain(loaded.features, terrain, {});
  expect(clamped.fallbackVertices == 0, "clamp-no-fallback");
  expect(!clamped.features.empty() && clamped.features[0].rings[0][0].h > 20.0, "clamp-height");

  if (gFails) {
    std::printf("[GEOCLOUD OGR] FAIL (%d)\n", gFails);
    return 1;
  }
  std::printf("[GEOCLOUD OGR] PASS\n");
  return 0;
#endif
}
